// FakeClock, docs/design/13-Testing.md section 13.2.5.
//
// An IClock whose Now() returns a time the test controls. The file watcher,
// Timer, the editor autosave timer and the RPC frame-slice timer each take an
// IClock&; the default is the real steady clock, and tests pass a FakeClock so
// they never sleep on wall time (13-Testing.md section 13.1.1).

#pragma once

#include "Basalt/Core/Clock.h"

#include <atomic>

namespace Basalt::Testing
{
	class FakeClock final : public IClock
	{
	public:
		// Monotonic time in seconds; starts at 0. Thread-safe like every other
		// IClock implementation (03 section 3.7).
		double Now() const override { return m_Time.load(std::memory_order_relaxed); }

		// Moves the clock forward by the given number of seconds. A
		// compare-and-swap loop rather than fetch_add, because floating-point
		// fetch_add is not standard C++20 (it is a libstdc++ extension the MSVC
		// STL does not provide).
		void Advance(double seconds)
		{
			double expected = m_Time.load(std::memory_order_relaxed);
			while (!m_Time.compare_exchange_weak(expected, expected + seconds, std::memory_order_relaxed))
			{
			}
		}

		// Sets the clock to an absolute time.
		void Set(double seconds) { m_Time.store(seconds, std::memory_order_relaxed); }

	private:
		std::atomic<double> m_Time{ 0.0 };
	};
}
