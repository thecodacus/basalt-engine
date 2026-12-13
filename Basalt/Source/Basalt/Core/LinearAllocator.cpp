// LinearAllocator implementation, docs/design/03-CoreSystems.md
// section 3.4.1.

#include "Basalt/Core/LinearAllocator.h"

#include "Basalt/Core/Assert.h"

#include <algorithm>
#include <cstdint>

namespace Basalt
{
	// The largest alignment Allocate accepts (03 section 3.4.1); block data
	// is aligned to it so every allowed alignment is satisfiable.
	static constexpr size_t MaximumAlignment = 256;

	void LinearAllocator::InitBlock(Block& block, size_t blockSize)
	{
		// Over-allocate by MaximumAlignment so Data can be aligned to it; any
		// power-of-two alignment up to 256 that Allocate allows is then
		// satisfiable from a fresh block. std::align does the alignment
		// without an integer-to-pointer cast and reports the usable space.
		block.Raw = std::make_unique<uint8_t[]>(blockSize + MaximumAlignment);
		void* dataPointer = block.Raw.get();
		size_t space = blockSize + MaximumAlignment;
		// std::align runs unconditionally (its side effects must survive Dist,
		// where the assert compiles out); alignedPointer feeds Data in every
		// configuration, so it is never unused.
		void* alignedPointer = std::align(MaximumAlignment, 1, dataPointer, space);
		BS_CORE_ASSERT(alignedPointer != nullptr, "LinearAllocator: block alignment failed");
		block.Data = static_cast<uint8_t*>(alignedPointer);
		block.Capacity = space;
		block.Used = 0;
	}

	LinearAllocator::LinearAllocator(size_t blockSize) : m_BlockSize(blockSize)
	{
		m_Blocks.push_back(Block{});
		InitBlock(m_Blocks.back(), blockSize);
		m_CurrentBlock = 0;
	}

	size_t LinearAllocator::AlignUp(size_t value, size_t alignment)
	{
		// alignment is asserted to be a power of two.
		return (value + alignment - 1) & ~(alignment - 1);
	}

	void* LinearAllocator::Allocate(size_t size, size_t alignment)
	{
		BS_CORE_ASSERT(alignment > 0 && (alignment & (alignment - 1)) == 0 && alignment <= MaximumAlignment,
			"LinearAllocator::Allocate: alignment must be a power of two <= 256");

		// Try the current block, then the kept blocks after it (03 section
		// 3.4.1: "moves to the next kept block").
		for (size_t index = m_CurrentBlock; index < m_Blocks.size(); ++index)
		{
			Block& block = m_Blocks[index];
			const size_t alignedOffset = AlignUp(block.Used, alignment);
			if (alignedOffset + size <= block.Capacity)
			{
				m_UsedBytes += alignedOffset + size - block.Used;
				block.Used = alignedOffset + size;
				m_CurrentBlock = index;
				return block.Data + alignedOffset;
			}
		}

		// No kept block fits: allocate a new one of max(blockSize,
		// size + alignment) bytes. A fresh block starts aligned, so no
		// padding is counted.
		const size_t newBlockSize = std::max(m_BlockSize, size + alignment);
		m_Blocks.push_back(Block{});
		InitBlock(m_Blocks.back(), newBlockSize);
		m_Blocks.back().Used = size;
		m_UsedBytes += size;
		m_CurrentBlock = m_Blocks.size() - 1;
		return m_Blocks.back().Data;
	}

	void LinearAllocator::Reset()
	{
		for (Block& block : m_Blocks)
			block.Used = 0;
		m_CurrentBlock = 0;
		m_UsedBytes = 0;
	}

	void LinearAllocator::Trim()
	{
		// Free all blocks except the first.
		if (m_Blocks.size() > 1) m_Blocks.erase(m_Blocks.begin() + 1, m_Blocks.end());
		m_CurrentBlock = 0;
	}

	size_t LinearAllocator::GetCapacityBytes() const
	{
		size_t capacity = 0;
		for (const Block& block : m_Blocks)
			capacity += block.Capacity;
		return capacity;
	}
}
