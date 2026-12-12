// Basalt clock interface, docs/design/03-CoreSystems.md section 3.7.
//
// IClock is the injectable time source. Code that measures elapsed real time
// takes an IClock& instead of reading std::chrono directly, so tests can
// substitute the FakeClock of 13-Testing.md section 13.2.5. The rest of the
// Time system (Timestep, Timer, TimeState, deterministic mode) arrives in
// milestone M1.8; this header carries only the interface the FakeClock of
// M1.3 already needs, which is why it lands here rather than with M1.8.

#pragma once

namespace Basalt
{
	// A monotonic time source (03 section 3.7).
	class IClock
	{
	public:
		virtual ~IClock() = default;

		// Monotonic time in seconds from an arbitrary origin. Implementations
		// must be thread-safe.
		virtual double Now() const = 0;

		// The process-wide default implementation, backed by
		// std::chrono::steady_clock.
		static IClock& GetSteadyClock();
	};
}
