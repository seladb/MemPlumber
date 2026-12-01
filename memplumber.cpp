#include "memplumber.h"

#include <new>
#include <array>
#include <memory>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cassert>
#include <atomic>
#include <stdexcept>
#include <type_traits>
#include <thread>
#include <mutex>

#ifndef MEMPLUMBER_FILENAME_LEN
#	define MEMPLUMBER_FILENAME_LEN 100
#endif

#ifndef _THROW_BAD_ALLOC
#	define _THROW_BAD_ALLOC
#endif

#ifndef _NOEXCEPT
#	define _NOEXCEPT noexcept
#endif

namespace
{
#if defined _MSC_VER || defined _WIN32 || defined __ANDROID__ || defined MUSL || defined DISABLE_BACKTRACE
	// TODO: backtrace() is not supported on Windows and Android.
	// On Windows we can use dbghelp but it's not supported on MinGW. Need to figure out a way to solve it on all
	// platforms
	const char* getCaller()
	{
		return "Unknown";
	}
#elif defined(__has_include) && __has_include(<execinfo.h>)
// Check if execinfo.h is available (glibc systems)
#	include <execinfo.h>
	const char* getCaller()
	{
		void* backtraceArr[3];
		size_t backtraceArrSize;

		// get void*'s for all entries on the stack
		backtraceArrSize = backtrace(backtraceArr, 3);

		if (backtraceArrSize < 3)
		{
			return "Unknown";
		}

		// get the symbols
		char** backtraceSymbols = backtrace_symbols(backtraceArr, backtraceArrSize);

		// the caller is second in the backtrace
		return backtraceSymbols[2];
	}
#else
	// Systems without execinfo.h (e.g., Alpine Linux with musl libc)
	const char* getCaller()
	{
		return "Unknown";
	}
#endif

	struct FileCloseDeleter
	{
		void operator()(FILE* file) const noexcept
		{
			// std::unique_ptr will not call the deleter for nullptr
			fflush(file);
			fclose(file);
		}
	};

	std::unique_ptr<FILE, FileCloseDeleter> openFile(char const* fileName, bool append)
	{
		const char* mode = append ? "at" : "wt";
		auto file = std::unique_ptr<FILE, FileCloseDeleter>(fopen(fileName, mode));

		if (!file)
		{
			fprintf(stderr, "WARNING: couldn't open file `%s`\n", fileName);
			return nullptr;
		}

		return file;
	}
}  // namespace

namespace memplumber
{
	namespace
	{
		using FilenameBuffer = std::array<char, MEMPLUMBER_FILENAME_LEN>;
		static_assert(FilenameBuffer{}.size() > 0, "FilenameBuffer must have a positive size");

		struct Logger
		{
			FILE* fd = nullptr;    // File descriptor for logging, non-owned
			bool verbose = false;  // Flag indicating whether to log verbose information

			template <typename... Args> void logError(const char* format, Args&&... args)
			{
				if (fd != nullptr)
				{
					fprintf(fd, format, std::forward<Args>(args)...);
				}
				else
				{
					fprintf(stderr, format, std::forward<Args>(args)...);
				}
			}

			template <typename... Args> void logInfo(const char* format, Args&&... args)
			{
				if (fd != nullptr)
				{
					fprintf(fd, format, std::forward<Args>(args)...);
				}
			}
			template <typename... Args> void logVerbose(const char* format, Args&&... args)
			{
				if (fd != nullptr && verbose)
				{
					fprintf(fd, format, std::forward<Args>(args)...);
				}
			}

			/// @brief Helper method to always log to either the logger, or stderr directly if logger is nullptr.
			template <typename... Args> static void staticLogError(Logger* logger, const char* format, Args&&... args)
			{
				Logger errLogger{ stderr, true };
				if (logger != nullptr)
				{
					logger = &errLogger;
				}
				logger->logError(format, std::forward<Args>(args)...);
			}
		};

		class AllocationManager;

		enum class MagicAllocationState : uint32_t
		{
			Valid = 0xDEADBEEF,
			Invalid = 0xBADF00D
		};

		/// @brief Inline allocation record structure, that is prepended to each allocation block.
		struct AllocRecord
		{
			// @brief Pointer to the allocation manager that owns this record
			//
			// Pointer should be accessed through aquire / release semantics.
			std::atomic<AllocationManager*> manager{ nullptr };
			/// @brief Pointer to the next allocation record in a forward linked list
			AllocRecord* next = nullptr;
			/// @brief Pointer to the previous allocation record in a backward linked list
			AllocRecord* prev = nullptr;

			/// @brief The size of the user allocation
			size_t size = 0;
			FilenameBuffer filename{};
			int line = 0;
			MagicAllocationState magicSignature = MagicAllocationState::Valid;

			size_t getTotalSize() const
			{
				return sizeof(AllocRecord) + size;
			}

			void* getDataPtr()
			{
				return reinterpret_cast<void*>(this + 1);
			}

			static AllocRecord* fromDataPtr(void* dataPtr)
			{
				return reinterpret_cast<AllocRecord*>(dataPtr) - 1;
			}
		};
		static_assert(std::is_nothrow_constructible<AllocRecord>::value, "AllocRecord must be nothrow constructible");
		static_assert(std::is_trivially_destructible<AllocRecord>::value, "AllocRecord must be trivially destructible");
		// Compile-time checked to skip alignment checks of `ptr + AllocRecord` being aligned on an 8 byte boundary.
		static_assert(sizeof(AllocRecord) % 8 == 0, "AllocRecord end must be aligned with 8-byte boundary");

		class AllocationManager
		{
		public:
			/// @brief Creates a new allocation manager.
			///
			/// @param name The name of the allocation manager, used for logging and debugging purposes. If nullptr, no
			/// name is assigned.
			/// @warning The name is not copied, so it must remain valid for the lifetime of the allocation manager.
			explicit AllocationManager(const char* name = nullptr) : m_Name(name)
			{}

			const char* getName() const
			{
				return m_Name;
			}

			void beginTracking(AllocRecord& record)
			{
				if (record.manager != nullptr)
				{
					// The record is already being tracked by another manager
					// Handle this case as needed (e.g., log a warning, throw an exception, etc.)
					throw std::runtime_error("Allocation record is already being tracked by another manager");
				}

				// Begin critical section to modify the allocation list
				LockGuard lock(m_Mtx);
				record.manager = this;

				// Insert the record at the head of the linked list
				record.next = m_AllocationList.head;
				if (m_AllocationList.head != nullptr)
				{
					m_AllocationList.head->prev = &record;
				}

				m_AllocationList.head = &record;
				if (m_AllocationList.tail == nullptr)
				{
					m_AllocationList.tail = &record;
				}
			}

			bool tryEndTracking(AllocRecord& record) noexcept
			{
				// Begin critical section to modify the allocation list
				LockGuard lock(m_Mtx);

				// Record already detached by concurrent operation (e.g another thread calling dropTrackingData)
				if (record.manager.load(std::memory_order_relaxed) != this)
				{
					return false;
				}

				// Unlink the record from the linked list
				if (record.next != nullptr)
				{
					record.next->prev = record.prev;
				}
				if (record.prev != nullptr)
				{
					record.prev->next = record.next;
				}

				// Update head and tail pointers if necessary
				if (m_AllocationList.head == &record)
				{
					m_AllocationList.head = record.next;
				}
				if (m_AllocationList.tail == &record)
				{
					m_AllocationList.tail = record.prev;
				}

				// Detach the record from the list.
				record.next = nullptr;
				record.prev = nullptr;

				// Publish "detached" record.
				record.manager.store(nullptr, std::memory_order_release);
				return true;
			}

			void dropTrackingData()
			{
				// Begin critical section to modify the allocation list
				LockGuard lock(m_Mtx);

				for (AllocRecord* record = m_AllocationList.head; record != nullptr;)
				{
					AllocRecord* nextRecord = record->next;
					record->next = nullptr;
					record->prev = nullptr;

					// Publish "detached" record
					record->manager.store(nullptr, std::memory_order_release);
					record = nextRecord;
				}

				m_AllocationList.head = nullptr;
				m_AllocationList.tail = nullptr;
			}

			/// @brief Get the current memory state as tracked by this manager
			/// @param logger An optional logger to which to dump detailed information about the memory state.
			/// @return A MemoryState structure containing information about active allocations
			MemoryState getMemoryState(Logger* logger = nullptr) const
			{
				// Begin critical section to read the allocation list
				LockGuard lock(m_Mtx);

				MemoryState state{};
				for (AllocRecord* record = m_AllocationList.head; record != nullptr; record = record->next)
				{
					state.activeUserAllocations++;
					state.activeUserAllocatedMemorySize += record->size;

					if (logger != nullptr)
					{
						logger->logVerbose("[%s] Active object at 0x%p (size %zu[bytes]) allocated in: %s:%d\n",
						                   m_Name != nullptr ? m_Name : "Unnamed Manager", record->getDataPtr(),
						                   record->size, record->filename.data(), record->line);
					}
				}
				return state;
			}

		private:
			struct LinkedList
			{
				AllocRecord* head = nullptr;
				AllocRecord* tail = nullptr;
			};

			const char* m_Name = nullptr;
			LinkedList m_AllocationList;
			mutable std::recursive_mutex m_Mtx;
			using LockGuard = std::lock_guard<std::recursive_mutex>;
		};

		/// @brief Allocates a memory block and associates it with the provided manager.
		/// @param
		/// @param[in] manager Optional manager to associate with the allocation. If nullptr, the allocation will not be
		/// tracked.
		/// @param[in] size The size of the memory block to allocate
		/// @param[in] fileName The name of the file where the allocation was requested
		/// @param[in] line The line number in the file where the allocation was requested
		/// @param[in] logger Optional logger to log allocation details. If nullptr, no logging will be performed.
		/// @return A pointer to the allocated memory block, or nullptr if allocation failed
		void* allocateMemory(std::nothrow_t, AllocationManager* manager, std::size_t size, char const* fileName = "N/A",
		                     int line = -1, Logger* logger = nullptr) noexcept
		{
			// TODO: Allignment concerns for overaligned types?

			// Allocate the requested memory + allocation record size
			auto* allocRecordStorage = static_cast<AllocRecord*>(malloc(sizeof(AllocRecord) + size));
			if (allocRecordStorage == nullptr)
			{
				return nullptr;  // Allocation failed
			}

			// Placement new to begin the lifetime of the allocation record in the allocated memory
			auto* allocRecord = ::new (allocRecordStorage) AllocRecord();
			allocRecord->size = size;
			allocRecord->line = line;
			if (fileName != nullptr)
			{
				strncpy(allocRecord->filename.data(), fileName, allocRecord->filename.size() - 1);
				allocRecord->filename[allocRecord->filename.size() - 1] = '\0';  // Ensure null-termination
			}

			// If a manager is provided, begin tracking this allocation.
			// If the manager is nullptr, the allocation will not be tracked.
			if (manager != nullptr)
			{
				manager->beginTracking(*allocRecord);
			}
			else
			{
				allocRecord->manager = nullptr;  // Not tracked
			}

			if (logger != nullptr)
			{
				logger->logVerbose("[%s] Allocated object at 0x%p (size %zu[bytes]) in: %s:%d\n",
				                   manager != nullptr ? manager->getName() : "Untracked", allocRecord->getDataPtr(),
				                   size, allocRecord->filename.data(), line);
			}

			// Return a pointer to the memory after the allocation record
			return allocRecord->getDataPtr();
		}

		/// @brief Allocates a memory block and associates it with the provided manager.
		/// @param
		/// @param[in] manager Optional manager to associate with the allocation. If nullptr, the allocation will not be
		/// tracked.
		/// @param[in] size The size of the memory block to allocate
		/// @param[in] fileName The name of the file where the allocation was requested
		/// @param[in] line The line number in the file where the allocation was requested
		/// @param[in] logger Optional logger to log allocation details. If nullptr, no logging will be performed.
		/// @return A pointer to the allocated memory block, or nullptr if allocation failed
		/// @throws std::bad_alloc if allocation fails
		void* allocateMemory(AllocationManager* manager, std::size_t size, char const* fileName = "N/A", int line = -1,
		                     Logger* logger = nullptr)
		{
			auto alloc = allocateMemory(std::nothrow, manager, size, fileName, line, logger);
			if (alloc == nullptr)
			{
				throw std::bad_alloc();  // Allocation failed, throw exception
			}
			return alloc;
		}

		/// @brief Deallocate a memory block that was allocated with allocateMemory.
		/// @param
		/// @param[in] pointer A pointer to the memory block to deallocate. If nullptr, the function does nothing.
		/// @param[in] logger Optional logger to log deallocation details. If nullptr, no logging will be performed.
		void deallocateMemory(std::nothrow_t, void* pointer, Logger* logger = nullptr) noexcept
		{
			if (pointer == nullptr)
			{
				return;  // Nothing to deallocate
			}

			// Get the allocation record preceding the user pointer
			auto* record = AllocRecord::fromDataPtr(pointer);
			if (record->magicSignature != MagicAllocationState::Valid)
			{
				Logger::staticLogError(logger, "[ERROR] Attempting to double-free record at 0x%p!!!",
				                       record->getDataPtr());
				return;  // Invalid record, do not proceed with deallocation
			}

			// If the allocation was tracked, notify the manager to stop tracking it
			// If the manager is nullptr, the allocation was not tracked, and we can skip this step
			auto* manager = record->manager.load(std::memory_order_acquire);
			const char* managerName = "Untracked";
			if (manager != nullptr)
			{
				managerName = manager->getName();
				manager->tryEndTracking(*record);
			}

			if (logger != nullptr)
			{
				logger->logVerbose("[%s] Deallocated object at 0x%p (size %zu[bytes]) allocated in: %s:%d\n",
				                   managerName, record->getDataPtr(), record->size, record->filename.data(),
				                   record->line);
			}

			record->magicSignature = MagicAllocationState::Invalid;  // Mark the record as invalid
			// Free the entire allocation block
			free(record);
		}
	}  // namespace

	namespace
	{
		struct GlobalLogger
		{
			std::unique_ptr<FILE, FileCloseDeleter> fileDesc;
			Logger logger{ stdout };
		};

		bool g_TrackingEnabled = false;
#ifdef MEMPLUMBER_COLLECT_STATIC_VAR_DATA
		bool g_ProgramStarted = false;
#else
		bool g_ProgramStarted = true;  // If static variable data collection is not enabled, we consider the program as
		                               // started from the beginning
#endif  // MEMPLUMBER_COLLECT_STATIC_VAR_DATA

		GlobalLogger globalLogger{};
		AllocationManager runtimeAllocManager{ "Runtime Allocation Manager" };
#ifdef MEMPLUMBER_COLLECT_STATIC_VAR_DATA
		AllocationManager staticAllocManager{ "Static Allocation Manager" };
#endif  // MEMPLUMBER_COLLECT_STATIC_VAR_DATA

		AllocationManager* getCurrentAllocationManager()
		{
			if (g_ProgramStarted)
			{
				return &runtimeAllocManager;
			}

#ifdef MEMPLUMBER_COLLECT_STATIC_VAR_DATA
			return &staticAllocManager;
#else
			return nullptr;
#endif  // MEMPLUMBER_COLLECT_STATIC_VAR_DATA
		}
	}  // namespace

	namespace internal
	{
		void signalProgramStarted()
		{
			g_ProgramStarted = true;
		}
	}  // namespace internal

	void configureLogging(bool verbose, const char* fileDumperName, bool append)
	{
		// If not verbose, disable logging
		if (!verbose)
		{
			// Close any previously opened file and reset to stdout
			globalLogger.fileDesc.reset();
			globalLogger.logger.fd = stdout;
			globalLogger.logger.verbose = false;
			return;
		}

		if (fileDumperName != nullptr && strncmp(fileDumperName, "", 1000) != 0)
		{
			auto newFileDesc = openFile(fileDumperName, append);
			if (newFileDesc == nullptr)
			{
				// Maybe throw?
				return;  // Failed to open file, cancel logging configuration
			}

			// Use the newly opened file
			globalLogger.fileDesc = std::move(newFileDesc);
			globalLogger.logger.fd = globalLogger.fileDesc.get();
		}
		else
		{
			// Close any previously opened file and reset to stdout
			globalLogger.fileDesc.reset();
			globalLogger.logger.fd = stdout;
		}
		globalLogger.logger.verbose = true;
	}

	void startTracking()
	{
		g_TrackingEnabled = true;
	}

	void stopTracking()
	{
		g_TrackingEnabled = false;
	}

	void dropTrackingData()
	{
		runtimeAllocManager.dropTrackingData();
	}

	MemoryState getMemoryState()
	{
		return runtimeAllocManager.getMemoryState();
	}

	MemoryState getStaticMemoryState()
	{
#ifdef COLLECT_STATIC_VAR_DATA
		return staticAllocManager.getMemoryState();
#else
		return MemoryState{ 0, 0, 0, 0 };
#endif  // COLLECT_STATIC_VAR_DATA
	}

	MemoryState dumpMemoryState(bool verbose, const char* file, bool append)
	{
		std::unique_ptr<FILE, FileCloseDeleter> fileDesc;

		// Default to stdout
		Logger logger{ stdout, verbose };

		if (file != nullptr && strncmp(file, "", 1000) != 0)
		{
			fileDesc = openFile(file, append);
			if (fileDesc == nullptr)
			{
				throw std::runtime_error("Failed to open file for dumping memory state");
			}

			// Use the opened file
			logger.fd = fileDesc.get();
		}

		// Dump the memory state to the logger.
		auto state = runtimeAllocManager.getMemoryState(&logger);

		logger.logInfo("Summary:\n"
		               " - Allocator name: %s\n"
		               " - Total active user allocations: %zu\n"
		               " - Total active user allocations size: %zu[bytes]\n"
		               " - Total tracking allocations (overhead): %zu\n"
		               " - Total tracking allocations size (overhead): %zu[bytes]\n",
		               runtimeAllocManager.getName(), state.activeUserAllocations, state.activeUserAllocatedMemorySize,
		               state.activeOverheadAllocations, state.activeOverheadAllocatedMemorySize);

		return state;
	}

	MemoryState dumpStaticMemoryState(bool verbose, const char* file, bool append)
	{
		std::unique_ptr<FILE, FileCloseDeleter> fileDesc;
		// Default to stdout
		Logger logger{ stdout, verbose };
		if (file != nullptr && strncmp(file, "", 1000) != 0)
		{
			fileDesc = openFile(file, append);
			if (fileDesc == nullptr)
			{
				throw std::runtime_error("Failed to open file for dumping static memory state");
			}
			// Use the opened file
			logger.fd = fileDesc.get();
		}

#ifdef MEMPLUMBER_COLLECT_STATIC_VAR_DATA
		// Dump the memory state to the logger.
		auto state = staticAllocManager.getMemoryState(&logger);
		logger.logInfo("Summary:\n"
		               " - Allocator name: %s\n"
		               " - Total active user allocations: %zu\n"
		               " - Total active user allocations size: %zu[bytes]\n"
		               " - Total tracking allocations (overhead): %zu\n"
		               " - Total tracking allocations size (overhead): %zu[bytes]\n",
		               runtimeAllocManager.getName(), state.activeUserAllocations, state.activeUserAllocatedMemorySize,
		               state.activeOverheadAllocations, state.activeOverheadAllocatedMemorySize);
#else
		// If static variable data collection is not enabled, return an empty state
		MemoryState state{ 0, 0, 0, 0 };
		logger.logInfo("Static variable data collection is not enabled. No static memory state to report.\n");
#endif  // MEMPLUMBER_COLLECT_STATIC_VAR_DATA
		return state;
	}

}  // namespace memplumber

// Throwing versions
void* operator new(std::size_t size, const char* file, int line)
{
	return memplumber::allocateMemory(memplumber::getCurrentAllocationManager(), size, file, line,
	                                &memplumber::globalLogger.logger);
}

void* operator new[](std::size_t size, const char* file, int line)
{
	return operator new(size, file, line);
}

// Non-throwing versions
void* operator new(std::size_t size, const char* file, int line, std::nothrow_t) noexcept
{
	return memplumber::allocateMemory(std::nothrow, memplumber::getCurrentAllocationManager(), size, file, line,
	                                &memplumber::globalLogger.logger);
}

void* operator new[](std::size_t size, const char* file, int line, std::nothrow_t) noexcept
{
	return operator new(size, file, line, std::nothrow);
}

// Deallocation versions
void operator delete(void* pointer, const char* file, int line)
{
	memplumber::deallocateMemory(std::nothrow, pointer, &memplumber::globalLogger.logger);
}

// Standard replaceable global new/delete operators
void* operator new[](size_t size)
{
	return operator new(size, getCaller(), 0);
}

void* operator new(size_t size)
{
	return operator new(size, getCaller(), 0);
}

void* operator new(size_t size, const std::nothrow_t&) noexcept
{
	return operator new(size, getCaller(), 0);
}

void* operator new[](size_t size, const std::nothrow_t&) noexcept
{
	return operator new[](size, getCaller(), 0);
}

void operator delete(void* pointer)
{
	operator delete(pointer, __FILE__, __LINE__);
}

void operator delete(void* pointer, std::size_t size)
{
	operator delete(pointer, __FILE__, __LINE__);
}

void operator delete[](void* pointer) noexcept
{
	operator delete(pointer, __FILE__, __LINE__);
}

void operator delete[](void* pointer, std::size_t size)
{
	operator delete(pointer, __FILE__, __LINE__);
}

void operator delete[](void* pointer, const char* file, int line)
{
	operator delete(pointer, file, line);
}

// TODO: Validate these calls?
void operator delete(void* pointer, const std::nothrow_t&) noexcept
{
	operator delete(pointer);
}

void operator delete[](void* pointer, const std::nothrow_t&) noexcept
{
	operator delete(pointer, std::nothrow);
}
