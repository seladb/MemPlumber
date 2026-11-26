#define MEM_CHECK_VERBOSE
#include "test-macros.h"
#include "test-lib/test-lib.h"
#include "memplumber.h"
#include <string.h>
#include <stdlib.h>
#include <thread>
#include <random>
#include <chrono>

struct SimpleStruct
{
	int x;
	int y;
};

class SimpleClass
{
private:
	double m_DoubleMember;

public:
	SimpleClass()
	{
		m_DoubleMember = 1.1;
	}
};

class InheritedClass : public SimpleClass
{
private:
	int* m_IntPtr;

public:
	InheritedClass() : SimpleClass()
	{
		m_IntPtr = new int(10000);
	}

	~InheritedClass()
	{
		delete m_IntPtr;
	}
};

class ClassWithMemAllocations
{
private:
	int* m_IntPtr;
	char* m_String;
	float* m_FloatArr;

public:
	ClassWithMemAllocations()
	{
		m_IntPtr = new int(1000);
		m_String = new char[12];
		m_FloatArr = new float[20];
		strcpy(m_String, "Hello World");
	}

	~ClassWithMemAllocations()
	{
		delete m_IntPtr;
		delete[] m_String;
		delete[] m_FloatArr;
	}
};

class ComplexClass
{
private:
	SimpleStruct* m_MemberArr1;
	SimpleClass* m_MemberPtr2;
	ClassWithMemAllocations* m_MemberPtr3;
	LibClass* m_MemberPtr4;

public:
	ComplexClass()
	{
		m_MemberArr1 = new SimpleStruct[10];
		m_MemberPtr2 = new SimpleClass();
		m_MemberPtr3 = new ClassWithMemAllocations();
		m_MemberPtr4 = new LibClass();
	}

	~ComplexClass()
	{
		delete[] m_MemberArr1;
		delete m_MemberPtr2;
		delete m_MemberPtr3;
		delete m_MemberPtr4;
	}
};

template <typename T> void allocateObjects(T** arr, size_t numObjects)
{
	for (size_t i = 0; i < numObjects; ++i)
	{
		arr[i] = new T();
	}
}

template <typename T> void deallocateObjects(T** arr, size_t numObjects)
{
	for (size_t i = 0; i < numObjects; ++i)
	{
		delete arr[i];
	}
}

constexpr size_t NUM_OF_THREADS = 4;
constexpr size_t NUM_OF_OBJECTS_PER_THREAD = 10000;

namespace
{
	// Static variables are used to avoid using the heap and overflowing the stack in heavy load tests.
	namespace AllocateMultithreadStatics
	{
		constexpr size_t totalObjects = NUM_OF_THREADS * NUM_OF_OBJECTS_PER_THREAD;

		SimpleStruct* simpleStructArr[totalObjects];
		SimpleClass* simpleClassArr[totalObjects];
		InheritedClass* inheritedClassArr[totalObjects];
		ClassWithMemAllocations* classWithMemAllocationsArr[totalObjects];
		LibClass* libClassArr[totalObjects];
		ComplexClass* complexClassArr[totalObjects];
	}  // namespace AllocateMultithreadStatics

}  // namespace

TEST_CASE(AllocateMultithread)
{
	START_TEST;

	size_t sizeOfSimpleStruct = sizeof(SimpleStruct);
	size_t sizeOfSimpleClass = sizeof(SimpleClass);
	size_t sizeOfInheritedClass = sizeof(InheritedClass) + sizeof(int);
	size_t sizeOfClassWithMemAllocations =
	    sizeof(ClassWithMemAllocations) + sizeof(int) + 12 * sizeof(char) + 20 * sizeof(float);
	size_t sizeOfLibClass = sizeof(LibClass) + sizeof(double) + LibClass::getSizeOfInternalClass();
	size_t sizeOfComplexClass = sizeof(ComplexClass) + 10 * sizeOfSimpleStruct + sizeOfSimpleClass +
	                            sizeOfClassWithMemAllocations + sizeOfLibClass;

	using namespace AllocateMultithreadStatics;

	std::thread threads[NUM_OF_THREADS];
	for (size_t i = 0; i < NUM_OF_THREADS; i++)
	{
		threads[i] = std::thread([&, i]() {
			size_t startIdx = i * NUM_OF_OBJECTS_PER_THREAD;
			allocateObjects(&simpleStructArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			allocateObjects(&simpleClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			allocateObjects(&inheritedClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			allocateObjects(&classWithMemAllocationsArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			allocateObjects(&libClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			allocateObjects(&complexClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
		});
	}

	for (size_t i = 0; i < NUM_OF_THREADS; i++)
	{
		threads[i].join();
	}

#if !defined _MSC_VER || !defined _DEBUG
	CHECK_MEM_LEAK(totalObjects * 23,
	               totalObjects * (sizeOfSimpleStruct + sizeOfSimpleClass + sizeOfInheritedClass +
	                               sizeOfClassWithMemAllocations + sizeOfLibClass + sizeOfComplexClass));
#endif

	for (size_t i = 0; i < NUM_OF_THREADS; i++)
	{
		threads[i] = std::thread([&, i]() {
			size_t startIdx = i * NUM_OF_OBJECTS_PER_THREAD;
			deallocateObjects(&simpleStructArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			deallocateObjects(&simpleClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			deallocateObjects(&inheritedClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			deallocateObjects(&classWithMemAllocationsArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			deallocateObjects(&libClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
			deallocateObjects(&complexClassArr[startIdx], NUM_OF_OBJECTS_PER_THREAD);
		});
	}

	for (size_t i = 0; i < NUM_OF_THREADS; i++)
	{
		threads[i].join();
	}

	CHECK_MEM_LEAK_V2(0, 0);

	STOP_TEST;
}

namespace
{
	namespace AllocateLongRunningMultithreadStatics
	{
		constexpr size_t totalObjects = NUM_OF_THREADS * NUM_OF_OBJECTS_PER_THREAD;

		SimpleStruct* simpleStructArr[totalObjects];
		SimpleClass* simpleClassArr[totalObjects];
		InheritedClass* inheritedClassArr[totalObjects];
		ClassWithMemAllocations* classWithMemAllocationsArr[totalObjects];
		LibClass* libClassArr[totalObjects];
		ComplexClass* complexClassArr[totalObjects];

		template <typename T> void performActions(T*& obj, int action)
		{
			switch (action)
			{
			case 0:
				// Allocate
				if (obj == nullptr)
				{
					obj = new T();
				}
				break;
			case 1:
				// Deallocate
				delete obj;
				obj = nullptr;
				break;
			case 2:
				// Reallocate
				delete obj;
				obj = new T();
				break;
			}
		}

		void worker(size_t i, int workSeconds, int seed)
		{
			size_t startIdx = i * NUM_OF_OBJECTS_PER_THREAD;
			std::mt19937 rng(seed);

			std::uniform_int_distribution<int> objectDist(0, 5);  // Array of 6 types of objects
			std::uniform_int_distribution<int> actionDist(0, 2);  // 0 for allocate, 1 for deallocate, 2 for reallocate
			std::uniform_int_distribution<int> objectIndexDist(0, NUM_OF_OBJECTS_PER_THREAD - 1);

			auto startTime = std::chrono::steady_clock::now();
			auto endTime = startTime + std::chrono::seconds(workSeconds);

			while (std::chrono::steady_clock::now() < endTime)
			{
				auto objectType = objectDist(rng);
				auto index = startIdx + objectIndexDist(rng);
				auto action = actionDist(rng);

				switch (objectType)
				{
				case 0:
					performActions(simpleStructArr[index], action);
					break;
				case 1:
					performActions(simpleClassArr[index], action);
					break;
				case 2:
					performActions(inheritedClassArr[index], action);
					break;
				case 3:
					performActions(classWithMemAllocationsArr[index], action);
					break;
				case 4:
					performActions(libClassArr[index], action);
					break;
				case 5:
					performActions(complexClassArr[index], action);
					break;
				}
			}

			// Clean up any remaining allocated objects
			for (size_t j = startIdx; j < startIdx + NUM_OF_OBJECTS_PER_THREAD; ++j)
			{
				delete simpleStructArr[j];
				simpleStructArr[j] = nullptr;
				delete simpleClassArr[j];
				simpleClassArr[j] = nullptr;
				delete inheritedClassArr[j];
				inheritedClassArr[j] = nullptr;
				delete classWithMemAllocationsArr[j];
				classWithMemAllocationsArr[j] = nullptr;
				delete libClassArr[j];
				libClassArr[j] = nullptr;
				delete complexClassArr[j];
				complexClassArr[j] = nullptr;
			}
		}
	}  // namespace AllocateLongRunningMultithreadStatics
}  // namespace

TEST_CASE(AllocateLongRunningMultithread)
{
	START_TEST;

	using namespace AllocateLongRunningMultithreadStatics;

	for (size_t i = 0; i < totalObjects; i++)
	{
		AllocateLongRunningMultithreadStatics::simpleStructArr[i] = nullptr;
		AllocateLongRunningMultithreadStatics::simpleClassArr[i] = nullptr;
		AllocateLongRunningMultithreadStatics::inheritedClassArr[i] = nullptr;
		AllocateLongRunningMultithreadStatics::classWithMemAllocationsArr[i] = nullptr;
		AllocateLongRunningMultithreadStatics::libClassArr[i] = nullptr;
		AllocateLongRunningMultithreadStatics::complexClassArr[i] = nullptr;
	}

	std::thread threads[NUM_OF_THREADS];
	for (size_t i = 0; i < NUM_OF_THREADS; i++)
	{
		threads[i] = std::thread([&, i]() {
			worker(i, 20, 420 * i % 100);  // Each thread will run for 20 seconds
		});
	}

	for (size_t i = 0; i < NUM_OF_THREADS; i++)
	{
		threads[i].join();
	}

	CHECK_MEM_LEAK_V2(0, 0);

	STOP_TEST;
}

#ifdef COLLECT_STATIC_VAR_DATA
#	define MAIN tests_main
#else
#	define MAIN main
#endif

int MAIN(int argc, char* argv[])
{

	START_RUNNING_TESTS;

	RUN_TEST(AllocateMultithread);
	RUN_TEST(AllocateLongRunningMultithread);

	END_RUNNING_TESTS;
}

#ifdef COLLECT_STATIC_VAR_DATA
MEMPLUMBER_MAIN(tests_main);
#endif
