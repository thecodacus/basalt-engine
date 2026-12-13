// LinearAllocator, docs/design/03-CoreSystems.md section 3.4.1.
//
// A bump allocator over a list of heap blocks. It is non-copyable and never
// runs destructors, so it only holds trivially destructible types (the typed
// helpers enforce this with a static_assert). Not thread-safe; main thread
// only. Application owns one per frame in flight and Reset()s it in
// GraphicsDevice::BeginFrame.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace Basalt
{
	class LinearAllocator
	{
	public:
		// Allocates the first block of blockSize bytes.
		// The default block size is 1 MB; the operands are size_t so the
		// multiplication does not widen from int (bugprone check).
		explicit LinearAllocator(size_t blockSize = size_t{ 1024 } * 1024);
		~LinearAllocator() = default;

		LinearAllocator(const LinearAllocator&) = delete;
		void operator=(const LinearAllocator&) = delete;

		// Memory aligned to alignment (a power of two, <= 256; asserted).
		// Never returns nullptr: when the current block is full it moves to
		// the next kept block or allocates a new one of max(blockSize,
		// size + alignment) bytes (03 section 3.4.1).
		void* Allocate(size_t size, size_t alignment = alignof(std::max_align_t));

		// Allocate(sizeof(T), alignof(T)) then constructs T there in place
		// with the forwarded arguments.
		template<typename T, typename... Args>
		T* New(Args&&... args)
		{
			static_assert(std::is_trivially_destructible_v<T>, "LinearAllocator never runs destructors; only trivially destructible types");
			T* memory = static_cast<T*>(Allocate(sizeof(T), alignof(T)));
			return ::new (static_cast<void*>(memory)) T(std::forward<Args>(args)...);
		}

		// count value-initialised T's.
		template<typename T>
		std::span<T> AllocateArray(size_t count)
		{
			static_assert(std::is_trivially_destructible_v<T>, "LinearAllocator never runs destructors; only trivially destructible types");
			T* memory = static_cast<T*>(Allocate(sizeof(T) * count, alignof(T)));
			for (size_t index = 0; index < count; ++index)
				::new (static_cast<void*>(&memory[index])) T();
			return std::span<T>(memory, count);
		}

		// O(blocks): rewinds to the first block and keeps every block for
		// reuse.
		void Reset();

		// Frees all blocks except the first.
		void Trim();

		// Bytes handed out since the last Reset (alignment padding included).
		size_t GetUsedBytes() const { return m_UsedBytes; }

		// Sum of all block sizes.
		size_t GetCapacityBytes() const;

	private:
		struct Block
		{
			// The raw allocation; Data points into it, aligned to 256 so any
			// power-of-two alignment up to 256 that Allocate allows is
			// satisfiable from a fresh block.
			std::unique_ptr<uint8_t[]> Raw;
			uint8_t* Data = nullptr;
			size_t Capacity = 0;
			size_t Used = 0;
		};

		// Allocates blockSize (+ alignment slack) bytes and aligns Data to
		// 256.
		static void InitBlock(Block& block, size_t blockSize);

		// Rounds value up to a multiple of alignment (a power of two).
		static size_t AlignUp(size_t value, size_t alignment);

		size_t m_BlockSize = 0;
		std::vector<Block> m_Blocks;
		size_t m_CurrentBlock = 0;
		size_t m_UsedBytes = 0;
	};
}
