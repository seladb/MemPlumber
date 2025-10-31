#include "memplumber.h"

#include <new>
#include <array>
#include <memory>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef MEMPLUMBER_FILENAME_LEN
#	define MEMPLUMBER_FILENAME_LEN 100
#endif

#ifndef MEMPLUMBER_HASHTABLE_SIZE
#	define MEMPLUMBER_HASHTABLE_SIZE 16384
#endif

#ifndef MEMPLUMBER_HASH
#	define MEMPLUMBER_HASH(p) (((uintptr_t)(p) >> 8) % MEMPLUMBER_HASHTABLE_SIZE)
#endif

#ifndef _THROW_BAD_ALLOC
#	define _THROW_BAD_ALLOC
#endif

#ifndef _NOEXCEPT
#	define _NOEXCEPT noexcept
#endif

namespace memplumb
{
	namespace
	{
		/// @brief A deleter that uses free() to deallocate memory allocated with malloc()
		/// @tparam T The type of the object to delete
		template <typename T> struct MallocFreeDeleter
		{
			void operator()(T* ptr) const noexcept
			{
				if (ptr == nullptr)
				{
					return;
				}

				ptr->~T();
				free(ptr);
			}
		};

		/// @brief A unique_ptr that uses malloc/free for memory management
		/// @tparam T The type of the object being managed
		template <typename T> using MallocUPtr = std::unique_ptr<T, MallocFreeDeleter<T>>;

		/// @brief Creates a unique_ptr that uses malloc/free for memory management
		/// @tparam T The type of the object to create
		/// @tparam ...Args The types of the constructor arguments
		/// @param ...args The constructor arguments
		/// @return A MallocUPtr managing the newly created object
		template <typename T, typename... Args> MallocUPtr<T> make_malloc_unique(Args&&... args)
		{
			T* ptr = static_cast<T*>(malloc(sizeof(T)));
			if (!ptr)
			{
				throw std::bad_alloc();
			}

			// Construct the object in the allocated memory via placement new
			try
			{
				new (ptr) T(std::forward<Args>(args)...);
			}
			catch (...)
			{
				// If construction throws, free the allocated memory and rethrow the exception
				free(ptr);
				throw;
			}

			return MallocUPtr<T>(ptr);
		}

		struct LogConfig
		{
			bool verbose = false;
			bool append = false;
			FILE* fd = nullptr;
		};

		using FilenameBuffer = std::array<char, MEMPLUMBER_FILENAME_LEN>;

		/// @brief A chunk of allocation records to reduce allocation overhead
		struct AllocRecordChunk
		{
			/// @brief The maximum number of records per chunk
			static constexpr std::size_t RECORDS_PER_CHUNK = 16;

			/// @brief The next chunk in the linked list
			MallocUPtr<AllocRecordChunk> next = nullptr;

			/// @brief The number of used slots in this chunk
			size_t usedSlots = 0;
			std::array<void*, RECORDS_PER_CHUNK> pointers{};
			std::array<std::size_t, RECORDS_PER_CHUNK> sizes{};
			/// @brief This array holds indices into the fileNamesStrings array.
			/// @remarks Each value should point to a unique slot. No sharing is allowed.
			std::array<size_t, RECORDS_PER_CHUNK> fileNameIndices{};
			std::array<int, RECORDS_PER_CHUNK> lines{};

			/// @brief This array holds the actual file name string.
			///   It is separate to avoid moving large strings around when records are removed.
			///   Index via fileIndices array.
			std::array<FilenameBuffer, RECORDS_PER_CHUNK> fileNamesStrings{};

			bool addRecord(void* pointer, std::size_t size, const char* file, int line)
			{
				if (usedSlots >= RECORDS_PER_CHUNK)
				{
					return false;
				}

				pointers[usedSlots] = pointer;
				sizes[usedSlots] = size;

				// Find a slot to copy the file name into
				size_t fileSlotIndex = 0;
				for (; fileSlotIndex < fileNamesStrings.size(); ++fileSlotIndex)
				{
					if (fileNamesStrings[fileSlotIndex][0] == '\0')
					{
						break;
					}
				}

				// Copy the file name into the slot
				auto& fileNameBuf = fileNamesStrings[fileSlotIndex];
				std::strncpy(fileNameBuf.data(), file, fileNameBuf.size() - 1);
				fileNameBuf[fileNameBuf.size() - 1] = '\0';

				// Record the file name index
				fileNameIndices[usedSlots] = fileSlotIndex;
				lines[usedSlots] = line;
				++usedSlots;
				return true;
			}

			void removeRecord(std::size_t index)
			{
				if (index >= usedSlots)
				{
					return;
				}

				// Zero out the file name string for this record
				// Note: Sinse the files are in C-string format, we can just set the first character to '\0'
				fileNamesStrings[fileNameIndices[index]][0] = '\0';

				// Move the last record to the removed spot to keep the array compact
				pointers[index] = pointers[usedSlots - 1];
				sizes[index] = sizes[usedSlots - 1];
				fileNameIndices[index] = fileNameIndices[usedSlots - 1];
				lines[index] = lines[usedSlots - 1];

				// Clear the last slot (which is now a duplicate)
				// Mostly to help with debugging, as it's not strictly necessary if proper access is maintained
				pointers[usedSlots - 1] = nullptr;
				sizes[usedSlots - 1] = 0;
				fileNameIndices[usedSlots - 1] = 0;
				lines[usedSlots - 1] = 0;

				// Decrement the used slots count
				--usedSlots;
			}

			/// @brief Get the file name for a given record index
			/// @param index The index of the record
			/// @return A pointer to the file name string
			const char* getFileName(std::size_t index) const
			{
				if (index >= usedSlots)
				{
					return "N/A";
				}
				size_t fileSlotIndex = fileNameIndices[index];
				return fileNamesStrings[fileSlotIndex].data();
			}
		};

		class AllocationManager
		{
		public:
			void setTrackingEnabled(bool enabled)
			{
				m_TrackingEnabled = enabled;
			}

			bool isTrackingEnabled() const
			{
				return m_TrackingEnabled;
			}

			/// @brief Allocate memory and record the allocation
			/// @param[in] size The size of the memory to allocate
			/// @param[in] fileName A pointer to the name of the file where the allocation was requested
			/// @param[in] line The line number in the file where the allocation was requested
			/// @return A pointer to the allocated memory
			void* allocate(std::size_t size, char const* fileName = "N/A", int line = 0)
			{
				// Allocate the requested memory
				void* userPointer = malloc(size);
				if (isTrackingEnabled())
				{
					recordAllocation(userPointer, size, fileName, line);
				}
				return userPointer;
			}

			/// @brief Deallocate memory and drop the allocation record
			/// @param[in] pointer A pointer to the memory to deallocate
			/// @param[in] fileName A pointer to the name of the file where the deallocation was requested
			/// @param[in] line The line number in the file where the deallocation was requested
			void deallocate(void* pointer, char const* fileName = "N/A", int line = 0)
			{
				if (isTrackingEnabled())
				{
					dropAllocationRecord(pointer);
				}
				free(pointer);
			}

			/// @brief Get the current memory state as tracked by this manager
			/// @param fd An optional file descriptor to which to dump detailed information about the memory state.
			/// @return A MemoryState structure containing information about active allocations
			MemoryState getMemoryState(FILE* fd = nullptr) const
			{
				MemoryState state{};

				// Iterate over all buckets in the hash table
				for (const auto& bucket : m_HashTable)
				{
					// Iterate over all chunks in the bucket
					for (AllocRecordChunk* chunk = bucket.chunkHead.get(); chunk != nullptr; chunk = chunk->next.get())
					{
						// Each chunk represents an overhead allocation
						state.activeOverheadAllocations++;

						// Add the number of used slots and their sizes
						state.activeUserAllocations += chunk->usedSlots;
						for (std::size_t i = 0; i < chunk->usedSlots; ++i)
						{
							state.activeUserAllocatedMemorySize += chunk->sizes[i];

							// Dump individual allocation info
							if (fd != nullptr)
							{
								fprintf(fd, "Active object at 0x%p (size %zu[bytes]) allocated in: %s:%d\n",
								        chunk->pointers[i], chunk->sizes[i], chunk->getFileName(i), chunk->lines[i]);
							}
						}
					}
				}

				// Calculate the total chunk overhead.
				state.activeOverheadAllocatedMemorySize = state.activeOverheadAllocations * sizeof(AllocRecordChunk);

				// Dump summary if a file descriptor is provided
				if (fd != nullptr)
				{
					fprintf(fd,
					        "Summary:\n"
					        " - Total active user allocations: %zu\n"
					        " - Total active user allocations size: %zu[bytes]\n"
					        " - Total tracking allocations (overhead): %zu\n"
					        " - Total tracking allocations size (overhead): %zu[bytes]\n",
					        state.activeUserAllocations, state.activeUserAllocatedMemorySize,
					        state.activeOverheadAllocations, state.activeOverheadAllocatedMemorySize);
				}

				return state;
			}

		private:
			/// @brief A bucket in the static hash table
			struct HashTableBucket
			{
				MallocUPtr<AllocRecordChunk> chunkHead = nullptr;
			};

			/// @brief Record a new allocation in the manager
			/// @param pointer A pointer to the allocated memory block
			/// @param size The size of the allocated memory block
			/// @param file A pointer to the name of the file where the allocation was requested
			/// @param line The line number in the file where the allocation was requested
			void recordAllocation(void* pointer, std::size_t size, const char* file, int line)
			{
				// Get the appropriate bucket for the pointer
				auto& bucket = getBucket(pointer);

				// If the bucket has no chunks yet, create the first chunk
				if (bucket.chunkHead == nullptr)
				{
					bucket.chunkHead = make_malloc_unique<AllocRecordChunk>();
				}

				// Try to add the record to existing chunks first
				AllocRecordChunk* chunk = bucket.chunkHead.get();
				while (true)
				{
					if (chunk->addRecord(pointer, size, file, line))
					{
						return;  // Successfully added
					}

					// If we're at the last chunk, break to create a new one
					if (chunk->next == nullptr)
					{
						break;
					}

					// Move to the next chunk
					chunk = chunk->next.get();
				}

				// If we reach here, all existing chunks are full;
				// Create a new chunk, store the record, and link it
				auto newChunk = make_malloc_unique<AllocRecordChunk>();
				newChunk->addRecord(pointer, size, file, line);
				chunk->next = std::move(newChunk);
			}

			/// @brief Drop the allocation record for a given pointer
			/// @param pointer A pointer to the memory block whose allocation record should be dropped
			void dropAllocationRecord(void* pointer)
			{
				auto& bucket = getBucket(pointer);
				for (AllocRecordChunk* chunk = bucket.chunkHead.get(); chunk != nullptr; chunk = chunk->next.get())
				{
					// std::find has SIMD optimizations in many standard library implementations
					// for contiguous sequences of trivial types like 'void*'.
					auto it = std::find(chunk->pointers.begin(), chunk->pointers.begin() + chunk->usedSlots, pointer);
					if (it != chunk->pointers.end())
					{
						size_t index = std::distance(chunk->pointers.begin(), it);
						chunk->removeRecord(index);
						return;
					}
				}
			}

			HashTableBucket& getBucket(void* pointer)
			{
				const size_t bucketIndex = MEMPLUMBER_HASH(pointer);
				return m_HashTable[bucketIndex];
			}

			/// @brief Hash table to store allocation records
			std::array<HashTableBucket, MEMPLUMBER_HASHTABLE_SIZE> m_HashTable{};
			bool m_TrackingEnabled = true;
		};

		enum class TrackingPhase
		{
			Disabled,
			StaticTracking,
			RuntimeTracking,
		};

		/// @brief Gets the initial tracking phase based on compile-time flags.
		///
		/// Used control if tracking is enabled for static variables at startup.
		/// @return The initial TrackingPhase at program startup.
		constexpr TrackingPhase getInitialTrackingPhase()
		{
#ifdef COLLECT_STATIC_VAR_DATA
			return TrackingPhase::StaticTracking;
#else
			return TrackingPhase::Disabled;
#endif  // COLLECT_STATIC_VAR_DATA
		}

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

	// Global state
	namespace
	{
		LogConfig logConfig{};

		AllocationManager runtimeAllocManager{};
		AllocationManager staticAllocManager{};

		TrackingPhase trackingPhase = getInitialTrackingPhase();
	}  // namespace

	namespace internal
	{
		void signalProgramStarted()
		{
			// Switch to runtime tracking phase
			trackingPhase = TrackingPhase::RuntimeTracking;

			// Legacy support
			__program_started();
		}
	}  // namespace internal

	void configureLogging(bool verbose, const char* fileDumperName, bool append)
	{
		logConfig.verbose = verbose;
		// logConfig.fileDumperName = fileDumperName;
		logConfig.append = append;

		// Close any previously opened file
		// Open the file if needed
	}

	void startTracking()
	{
		runtimeAllocManager.setTrackingEnabled(true);
	}

	void stopTracking()
	{
		runtimeAllocManager.setTrackingEnabled(false);
	}

	void stopTrackingAndFreeAllMemory()
	{
		stopTracking();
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
		return MemoryState{ 0, 0 };
#endif  // COLLECT_STATIC_VAR_DATA
	}

	void dumpMemoryState(const char* file, bool append)
	{
		std::unique_ptr<FILE, FileCloseDeleter> fileDesc;
		FILE* fd = stdout;

		if (file != nullptr && strncmp(file, "", 1000) != 0)
		{
			fileDesc = openFile(file, append);
			if (fileDesc == nullptr)
			{
				return;  // Failed to open file
			}

			fd = fileDesc.get();
		}

		runtimeAllocManager.getMemoryState(fd);
	}
}  // namespace memplumb

class MemPlumberInternal
{
private:
	struct new_ptr_list_t
	{
		new_ptr_list_t* next;
		char file[MEMPLUMBER_FILENAME_LEN];
		int line;
		size_t size;
	};

	new_ptr_list_t* m_PointerListHashtable[MEMPLUMBER_HASHTABLE_SIZE];
	new_ptr_list_t* m_StaticPointerListHashtable[MEMPLUMBER_HASHTABLE_SIZE];

	bool m_Started;
	int m_ProgramStarted;
	bool m_Verbose;
	FILE* m_Dumper;

	// private c'tor
	MemPlumberInternal()
	{
		m_Started = false;
		m_Verbose = false;

		// zero the hashtables
		for (int i = 0; i < MEMPLUMBER_HASHTABLE_SIZE; i++)
		{
			m_PointerListHashtable[i] = NULL;
			m_StaticPointerListHashtable[i] = NULL;
		}

#ifdef COLLECT_STATIC_VAR_DATA
		m_ProgramStarted = 0;
#else
		m_ProgramStarted = -1;
#endif  // COLLECT_STATIC_VAR_DATA
	}

	FILE* openFile(const char* fileName, bool append)
	{
		if (strncmp(fileName, "", 1000) == 0)
		{  // dump to stdout
			return stdout;
		}
		else
		{  // dump to file
			FILE* file = NULL;
			if (!append)
			{  // override the file
				file = fopen(fileName, "wt");
			}
			else
			{                                  // append the file
				file = fopen(fileName, "at");  // try append
				if (!file)
				{  // if append failed, create a new file
					file = fopen(fileName, "wt");
				}
			}

			if (!file)
			{
				fprintf(stderr, "WARNING: couldn't open file `%s`\n", fileName);
			}

			return file;
		}
	}

	void closeFile(FILE* file)
	{
		if (file)
		{
			fflush(file);
			if (file != stdout)
			{
				fclose(file);
			}
		}
	}

	bool isVerbose()
	{
		return m_Verbose && m_Dumper != NULL;
	}

public:
	static MemPlumberInternal& getInstance()
	{
		static MemPlumberInternal instance;
		return instance;
	}

	void* allocateMemory(std::size_t size, const char* file, int line)
	{

		// if not started, allocate memory and exit
		if (m_ProgramStarted != 0 && !m_Started)
		{
			if (isVerbose())
			{
				fprintf(m_Dumper, "Request for memory allocation before program started\n");
			}
			return malloc(size);
		}

		// total memory to allocated is the requested size + metadata size
		size_t totalSizeToAllocate = size + sizeof(new_ptr_list_t);

		// allocated memory
		new_ptr_list_t* pointerMetaDataRecord = (new_ptr_list_t*)malloc(totalSizeToAllocate);
		memset(pointerMetaDataRecord, 0, sizeof(new_ptr_list_t));

		// if cannot allocate, return NULL
		if (pointerMetaDataRecord == NULL)
			return pointerMetaDataRecord;

		// calculate the actual pointer to provide to the user
		void* actualPointer = (char*)pointerMetaDataRecord + sizeof(new_ptr_list_t);

		// find the hash index for this pointer
		size_t hashIndex = MEMPLUMBER_HASH(actualPointer);

		new_ptr_list_t** hashtable = (m_ProgramStarted == 0 ? m_StaticPointerListHashtable : m_PointerListHashtable);

		// chain this metadata to the linked list of the specific bucket
		pointerMetaDataRecord->next = hashtable[hashIndex];

		// fill in the metadata
		pointerMetaDataRecord->line = line;
		pointerMetaDataRecord->size = size;
		strncpy(pointerMetaDataRecord->file, file, MEMPLUMBER_FILENAME_LEN - 1);
		pointerMetaDataRecord->file[MEMPLUMBER_FILENAME_LEN - 1] = '\0';

		// put this metadata in the head of the list
		hashtable[hashIndex] = pointerMetaDataRecord;

		if (isVerbose())
		{
			if (m_ProgramStarted == 0)
			{
				fprintf(m_Dumper, "Allocate static variable: %d[bytes] in 0x%p in %s:%d\n", (int)size, actualPointer,
				        file, line);
			}
			else
			{
				fprintf(m_Dumper, "Allocate: %d[bytes] in 0x%p in %s:%d\n", (int)size, actualPointer, file, line);
			}
		}

		return actualPointer;
	}

	void freeMemory(void* pointer, const char* file, int line)
	{

		if (pointer == NULL)
		{
			return;
		}

		// find the metadata record bucket in the hash table
		size_t hashIndex = MEMPLUMBER_HASH(pointer);
		new_ptr_list_t* metaDataBucketLinkedListElement = m_PointerListHashtable[hashIndex];
		new_ptr_list_t* metaDataBucketLinkedListPrevElement = NULL;

		// inside the bucket, go over the linked list until you find the specific pointer
		while (metaDataBucketLinkedListElement != NULL)
		{

			// get the actual pointer from the record
			void* actualPointerInRecord = (char*)metaDataBucketLinkedListElement + sizeof(new_ptr_list_t);

			// if this is not the pointer we're looking for - continue the search
			if (actualPointerInRecord != pointer)
			{
				metaDataBucketLinkedListPrevElement = metaDataBucketLinkedListElement;
				metaDataBucketLinkedListElement = metaDataBucketLinkedListElement->next;
				continue;
			}
			else
			{  // this is the pointer we're looking for

				// remove the current element from the linked list
				if (metaDataBucketLinkedListPrevElement == NULL)
				{  // this is the first item in the list
					m_PointerListHashtable[hashIndex] = metaDataBucketLinkedListElement->next;
				}
				else
				{  // this is not the first item in the list
					metaDataBucketLinkedListPrevElement->next = metaDataBucketLinkedListElement->next;
				}

				if (isVerbose())
				{
					fprintf(m_Dumper, "Free: 0x%p (size %d[bytes]) allocated in: %s:%d\n", pointer,
					        (int)metaDataBucketLinkedListElement->size, metaDataBucketLinkedListElement->file,
					        metaDataBucketLinkedListElement->line);
				}

				// free the memory of the current item
				free(metaDataBucketLinkedListElement);

				return;
			}
		}

		// if got to here it means memory was allocated before monitoring started. Simply free the memory and return
		if (isVerbose())
		{
			fprintf(m_Dumper, "Pointer 0x%p wasn't found\n", pointer);
		}

		free(pointer);
	}

	void programStarted()
	{
		m_ProgramStarted = 1;
	}

	void start(bool verbose, const char* fileDumperName, bool append)
	{
		m_Started = true;
		m_Verbose = verbose;
		m_Dumper = openFile(fileDumperName, append);
	}

	void stop(bool closeDumper = true)
	{
		m_Started = false;
		if (closeDumper)
		{
			closeFile(m_Dumper);
			m_Dumper = NULL;
		}
	}

	void checkLeaks(size_t& memLeakCount, uint64_t& memLeakSize, bool verbose, const char* fileDumperName, bool append)
	{

		memLeakCount = 0;
		memLeakSize = 0;

		FILE* dumper = NULL;
		if (verbose)
		{
			dumper = openFile(fileDumperName, append);
		}

		// go over all buckets in the hashmap
		for (int index = 0; index < MEMPLUMBER_HASHTABLE_SIZE; ++index)
		{
			new_ptr_list_t* metaDataBucketLinkedListElement = m_PointerListHashtable[index];

			// if bucket is empty - continue
			if (metaDataBucketLinkedListElement == NULL)
			{
				continue;
			}

			// go over all of the elements in the link list in this bucket
			while (metaDataBucketLinkedListElement != NULL)
			{

				memLeakCount++;
				memLeakSize += (uint64_t)metaDataBucketLinkedListElement->size;

				if (verbose)
				{
					fprintf(dumper, "Found leaked object at 0x%p (size %d[bytes]) allocated in: %s:%d\n",
					        (char*)metaDataBucketLinkedListElement + sizeof(new_ptr_list_t),
					        (int)metaDataBucketLinkedListElement->size, metaDataBucketLinkedListElement->file,
					        metaDataBucketLinkedListElement->line);
				}

				// go to the next item on the list
				metaDataBucketLinkedListElement = metaDataBucketLinkedListElement->next;
			}
		}

		closeFile(dumper);
	}

	void staticMemAllocation(size_t& memCount, uint64_t& memSize, bool verbose, const char* fileDumperName, bool append)
	{
		memCount = 0;
		memSize = 0;

		FILE* dumper = NULL;
		if (verbose)
		{
			dumper = openFile(fileDumperName, append);
		}

		for (int index = 0; index < MEMPLUMBER_HASHTABLE_SIZE; ++index)
		{
			new_ptr_list_t* metaDataBucketLinkedListElement = m_StaticPointerListHashtable[index];

			// if bucket is empty - continue
			if (metaDataBucketLinkedListElement == NULL)
			{
				continue;
			}

			// go over all of the elements in the link list in this bucket
			while (metaDataBucketLinkedListElement != NULL)
			{

				if (verbose)
				{
					fprintf(dumper, "Static object allocated at 0x%p (size %d[bytes]) allocated in: %s:%d\n",
					        (char*)metaDataBucketLinkedListElement + sizeof(new_ptr_list_t),
					        (int)metaDataBucketLinkedListElement->size, metaDataBucketLinkedListElement->file,
					        metaDataBucketLinkedListElement->line);
				}

				memCount++;
				memSize += (uint64_t)metaDataBucketLinkedListElement->size;

				// go to the next item on the list
				metaDataBucketLinkedListElement = metaDataBucketLinkedListElement->next;
			}
		}

		closeFile(dumper);
	}

	void freeAllMemory()
	{
		for (int index = 0; index < MEMPLUMBER_HASHTABLE_SIZE; ++index)
		{
			new_ptr_list_t* metaDataBucketLinkedListElement = m_PointerListHashtable[index];

			// if bucket is empty - continue
			if (metaDataBucketLinkedListElement == NULL)
			{
				continue;
			}

			// go over all of the elements in the link list in this bucket
			while (metaDataBucketLinkedListElement != NULL)
			{
				new_ptr_list_t* next = metaDataBucketLinkedListElement->next;

				void* actualPointerInRecord = (char*)metaDataBucketLinkedListElement + sizeof(new_ptr_list_t);

				if (isVerbose())
				{
					fprintf(m_Dumper, "FreeAllMem: freeing 0x%p (size %d[bytes]) allocated in %s:%d\n",
					        actualPointerInRecord, (int)metaDataBucketLinkedListElement->size,
					        metaDataBucketLinkedListElement->file, metaDataBucketLinkedListElement->line);
				}

				// free the current element
				free(metaDataBucketLinkedListElement);

				// go to the next item on the list
				metaDataBucketLinkedListElement = next;
			}

			// done freeing all elements in the linked list, set the hashtable bucket to null
			m_PointerListHashtable[index] = NULL;
		}

		closeFile(m_Dumper);
		m_Dumper = NULL;
	}
};

#if defined _MSC_VER || defined _WIN32 || defined __ANDROID__ || defined MUSL || defined DISABLE_BACKTRACE
// TODO: backtrace() is not supported on Windows and Android.
// On Windows we can use dbghelp but it's not supported on MinGW. Need to figure out a way to solve it on all platforms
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

void* operator new(std::size_t size, const char* file, int line)
{
	return MemPlumberInternal::getInstance().allocateMemory(size, file, line);
}

void* operator new[](std::size_t size, const char* file, int line)
{
	return operator new(size, file, line);
}

void* operator new[](size_t size) _THROW_BAD_ALLOC
{
	return operator new(size, getCaller(), 0);
}

void* operator new(size_t size) _THROW_BAD_ALLOC
{
	return operator new(size, getCaller(), 0);
}

void* operator new(size_t size, const std::nothrow_t&) _NOEXCEPT
{
	return operator new(size, getCaller(), 0);
}

void* operator new[](size_t size, const std::nothrow_t&) _NOEXCEPT
{
	return operator new[](size, getCaller(), 0);
}

void operator delete(void* pointer, const char* file, int line)
{
	MemPlumberInternal::getInstance().freeMemory(pointer, file, line);
}

void operator delete(void* pointer) throw()
{
	operator delete(pointer, __FILE__, __LINE__);
}

void operator delete(void* pointer, std::size_t size)
{
	operator delete(pointer, __FILE__, __LINE__);
}

void operator delete[](void* pointer) _NOEXCEPT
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

void operator delete(void* pointer, const std::nothrow_t&) throw()
{
	operator delete(pointer);
}

void operator delete[](void* pointer, const std::nothrow_t&) throw()
{
	operator delete(pointer, std::nothrow);
}

void __mem_leak_check(size_t& memLeakCount, uint64_t& memLeakSize, bool verbose, const char* fileDumperName,
                      bool append)
{
	MemPlumberInternal::getInstance().checkLeaks(memLeakCount, memLeakSize, verbose, fileDumperName, append);
}

void __static_mem_check(size_t& memCount, uint64_t& memSize, bool verbose, const char* fileDumperName, bool append)
{
	MemPlumberInternal::getInstance().staticMemAllocation(memCount, memSize, verbose, fileDumperName, append);
}

void __start(bool verbose, const char* fileDumperName, bool append)
{
	MemPlumberInternal::getInstance().start(verbose, fileDumperName, append);
}

void __stop()
{
	MemPlumberInternal::getInstance().stop();
}

void __stop_and_free_all_mem()
{
	MemPlumberInternal::getInstance().stop(false);
	MemPlumberInternal::getInstance().freeAllMemory();
}

void __program_started()
{
	MemPlumberInternal::getInstance().programStarted();
}
