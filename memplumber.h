#pragma once

#include <string>
#include <new>
#include <cstdint>

// Prototypes
void* operator new(std::size_t size, const char* file, int line);
void* operator new[](std::size_t size, const char* file, int line);
void operator delete(void* pointer, const char* file, int line);
void operator delete[](void* pointer, const char* file, int line);

// required for Windows compilers only
#if defined(_WIN32) || defined(WIN32) || defined(_WIN64) || defined(WIN64)
void operator delete[](void* pointer);
void operator delete(void* pointer, std::size_t size);
void operator delete[](void* pointer, std::size_t size);
#endif

namespace memplumber
{
	namespace internal
	{
		/// @brief Signal that the program has started (used for static variable tracking)
		void signalProgramStarted();
	}  // namespace internal

	/// @brief Configure the logging options of MemPlumber allocations
	/// @param[in] verbose If true, the runtime will log each memory allocation and deallocation
	/// @param[in] fileDumperName The name of the file to which the logging information will be dumped. If an empty,
	/// stdout will be used instead.
	/// @param[in] append Controls if the logging information will be appended to the file (if it already exists) or if
	/// the file will be overridden.
	void configureLogging(bool verbose, const char* fileDumperName = "", bool append = false);

	/// @brief Start tracking new memory allocations
	void startTracking();

	/// @brief Stop tracking new memory allocations
	///
	/// @note Previously tracked memory allocations will still be tracked.
	void stopTracking();

	/// @brief Drops all current runtime tracking data.
	void dropTrackingData();

	struct MemoryState
	{
		/// @brief The number of active allocations
		size_t activeUserAllocations = 0;

		/// @brief The total size of active allocations
		size_t activeUserAllocatedMemorySize = 0;

		/// @brief The number of active allocations by the MemPlumber library itself (overhead)
		size_t activeOverheadAllocations = 0;

		/// @brief The total size of active allocations by the MemPlumber library itself (overhead)
		size_t activeOverheadAllocatedMemorySize = 0;
	};

	/// @brief Get the current memory state as tracked by MemPlumber
	/// @return A MemoryState structure containing information about active allocations
	MemoryState getMemoryState();

	/// @brief Get the current memory state of static variables as tracked by MemPlumber
	/// @return A MemoryState structure containing information about static variable allocations
	MemoryState getStaticMemoryState();

	/// @brief Dump the current memory state to a file.
	/// 
	/// The function can print a verbose output of all active allocations or just a summary.
	/// 
	/// @param verbose If true, the runtime will log each memory allocation and deallocation
	/// @param file The name of the file to which the memory state will be dumped.
	///   If an empty string or nullptr, stdout will be used instead.
	/// @param append Controls if the file will be appended to (if it already exists) or overridden.
	///   Has no effect on stdout.
	MemoryState dumpMemoryState(bool verbose, const char* file = "", bool append = false);
	MemoryState dumpStaticMemoryState(bool verbose, const char* file = "", bool append = false);
}  // namespace memplumber

/**
 * @class MemPlumber
 * The main interface for MemPlumber. Contains the different methods for start & stop debugging, dump memory leaks and
 * so on
 */
class MemPlumber
{
private:
	MemPlumber();

	// disable copy c'tor
	MemPlumber(const MemPlumber& other);

public:
	/**
	 * Start collecting information about memory allocations. Note that before calling this method no information is
	 * collected.
	 * @param[in] verbose A flag indicating whether to dump information on each memory allocation and deallocation. The
	 * default value is false
	 * @param[in] fileDumperName If the "verbose" flag is set to true, it is possible to dump the verbose information to
	 * a file. If this parameter is set to an empty string (which is also the default value), the verbose information
	 * will be dumped to stdout
	 * @param[in] append If the "verbose" flag is set to true and "fileDumperName" is a non-empty string and if this
	 * file already exists on disk, this parameter indicates whether to append the verbose information to the existing
	 * file or start writing from scratch
	 */
	static void start(bool verbose = false, const char* fileDumperName = "", bool append = false)
	{
		memplumber::configureLogging(verbose, fileDumperName, append);
		memplumber::startTracking();
	}

	/**
	 * Stop collecting information about memory allocations.
	 */
	static void stop()
	{
		memplumber::stopTracking();
	}

	/**
	 * Stop collecting information about memory allocations and also free all the memory that was already allocated and
	 * collected.
	 */
	static void stopAndFreeAllMemory()
	{
		memplumber::stopTracking();
		memplumber::dropTrackingData();
	}

	/**
	 * Present information about memory allocations that were not yet freed.
	 * @param[out] memLeakCount The number of memory allocations that were not yet freed
	 * @param[out] memLeakSize The total amount of memory that was allocated but not yet freed
	 * @param[in] verbose A flag indicating whether to dump information on all memory allocations that were not yet
	 * freed. The default value is false
	 * @param[in] fileDumperName If the "verbose" flag is set to true, it is possible to dump the verbose information to
	 * a file. If this parameter is set to an empty string (which is also the default value), the verbose information
	 * will be dumped to stdout
	 * @param[in] append If the "verbose" flag is set to true and "fileDumperName" is a non-empty string and if this
	 * file already exists on disk, this parameter indicates whether to append the verbose information to the existing
	 * file or start writing from scratch
	 */
	static void memLeakCheck(size_t& memLeakCount, uint64_t& memLeakSize, bool verbose = false,
	                         const char* fileDumperName = "", bool append = false)
	{
		auto state = memplumber::dumpMemoryState(verbose, fileDumperName, append);
		memLeakCount = state.activeUserAllocations;
		memLeakSize = state.activeUserAllocatedMemorySize;
	}

	/**
	 * Present information about memory allocations of static variables. This information is available only if the
	 * library was compiled with the -DCOLLECT_STATIC_VAR_DATA flag and if the main method of the application was
	 * renamed and replaced by calling MEMPLUMBER_MAIN(<renamed_original_main_method>);
	 * @param[out] memCount The number of static memory allocations
	 * @param[out] memSize The total amount of memory that was allocated in static variables
	 * @param[in] verbose A flag indicating whether to dump information on all static memory allocations. The default
	 * value is false
	 * @param[in] fileDumperName If the "verbose" flag is set to true, it is possible to dump the verbose information to
	 * a file. If this parameter is set to an empty string (which is also the default value), the verbose information
	 * will be dumped to stdout
	 * @param[in] append If the "verbose" flag is set to true and "fileDumperName" is a non-empty string and if this
	 * file already exists on disk, this parameter indicates whether to append the verbose information to the existing
	 * file or start writing from scratch
	 */
	static void staticMemCheck(size_t& memCount, uint64_t& memSize, bool verbose = false,
	                           const char* fileDumperName = "", bool append = false)
	{
		auto state = memplumber::dumpStaticMemoryState(verbose, fileDumperName, append);
		memCount = state.activeUserAllocations;
		memSize = state.activeUserAllocatedMemorySize;
	}
};

#ifdef MEMPLUMBER_COLLECT_STATIC_VAR_DATA

#	define MEMPLUMBER_MAIN(programMain)                                                                               \
		int main(int argc, char* argv[])                                                                               \
		{                                                                                                              \
			memplumber::internal::signalProgramStarted();                                                                \
			return programMain(argc, argv);                                                                            \
		}

#endif  // MEMPLUMBER_COLLECT_STATIC_VAR_DATA
