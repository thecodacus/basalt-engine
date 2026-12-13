// Linear allocator tests, docs/design/13-Testing.md section 13.3.2 (Core
// table): 'Core: linear allocator reset and growth'.

#include "Basalt/Core/LinearAllocator.h"

#include <doctest.h>

#include <cstdint>

TEST_SUITE("Unit")
{
	TEST_CASE("Core: linear allocator reset and growth")
	{
		Basalt::LinearAllocator allocator(1024 * 1024);

		// The very first allocation sits at the first block's base.
		void* firstPointer = allocator.Allocate(1024, 1);
		REQUIRE(firstPointer != nullptr);

		// Allocations with various alignments that exceed 1 MB in total;
		// every one is aligned as requested.
		for (size_t alignment :
			{ size_t{ 1 }, size_t{ 2 }, size_t{ 4 }, size_t{ 8 }, size_t{ 16 }, size_t{ 32 }, size_t{ 64 }, size_t{ 128 }, size_t{ 256 } })
		{
			for (int i = 0; i < 150; ++i)
			{
				void* pointer = allocator.Allocate(1024, alignment);
				REQUIRE(pointer != nullptr);
				CHECK(reinterpret_cast<uintptr_t>(pointer) % alignment == 0);
			}
		}

		// The total exceeded 1 MB, so a second block is chained.
		CHECK(allocator.GetUsedBytes() > 1024 * 1024);
		CHECK(allocator.GetCapacityBytes() > 1024 * 1024);

		// After Reset the used bytes rewind, the blocks are kept, and the
		// first block is reused.
		const size_t capacityAfterGrowth = allocator.GetCapacityBytes();
		allocator.Reset();
		CHECK(allocator.GetUsedBytes() == 0);
		CHECK(allocator.GetCapacityBytes() == capacityAfterGrowth);

		void* reused = allocator.Allocate(1024, 1);
		CHECK(reused == firstPointer);
	}

	TEST_CASE("Core: linear allocator typed helpers and trim")
	{
		// New<T> constructs in place and AllocateArray value-initialises; both
		// honour the type's alignment, and Trim frees all blocks except the
		// first (03 section 3.4.1). The named reset-and-growth test does not
		// cover these paths.
		Basalt::LinearAllocator allocator(4096);

		struct Trivial
		{
			int X;
			float Y;
			Trivial(int x, float y) : X(x), Y(y) {}
		};

		Trivial* item = allocator.New<Trivial>(42, 1.5f);
		REQUIRE(item != nullptr);
		CHECK(item->X == 42);
		CHECK(item->Y == doctest::Approx(1.5f));
		CHECK(reinterpret_cast<uintptr_t>(item) % alignof(Trivial) == 0);

		std::span<int> values = allocator.AllocateArray<int>(16);
		REQUIRE(values.size() == 16);
		for (int value : values)
			CHECK(value == 0); // value-initialised

		// Only the first block exists so far.
		const size_t firstBlockCapacity = allocator.GetCapacityBytes();

		// An allocation larger than the block chains a second one.
		allocator.Allocate(8192, 1);
		CHECK(allocator.GetCapacityBytes() > firstBlockCapacity);

		// Trim frees all blocks except the first, and it stays usable.
		allocator.Trim();
		CHECK(allocator.GetCapacityBytes() == firstBlockCapacity);
		void* afterTrim = allocator.Allocate(16, 16);
		CHECK(afterTrim != nullptr);
	}
}
