// Timestep and Timer, docs/design/03-CoreSystems.md section 3.7.
//
// NOTE (M1.8): the rest of the Time system (TimeState, deterministic mode,
// the fixed-step loop) arrives with M1.8; Timestep and Timer land here
// because the M1.5 Application loop and Layer::OnUpdate need them, which is
// why they are pulled forward rather than waiting for M1.8. IClock itself
// lives in Core/Clock.h (pulled forward with M1.3).

#pragma once

#include "Basalt/Core/Clock.h"

namespace Basalt
{
	// A float number of seconds; implicitly convertible to and from float
	// (03 section 3.7).
	class Timestep
	{
	public:
		constexpr Timestep(float seconds = 0.0f) : m_Seconds(seconds) {}

		constexpr operator float() const { return m_Seconds; }

		constexpr float GetSeconds() const { return m_Seconds; }
		constexpr float GetMilliseconds() const { return m_Seconds * 1000.0f; }

	private:
		float m_Seconds = 0.0f;
	};

	// Measures elapsed time on an IClock (03 section 3.7). The clock object
	// must outlive the timer.
	class Timer
	{
	public:
		explicit Timer(const IClock& clock = IClock::GetSteadyClock());

		// Records the start time as "now".
		void Reset();

		// Seconds since Reset (or construction).
		float Elapsed() const;
		float ElapsedMillis() const;

	private:
		const IClock& m_Clock;
		double m_StartTime = 0.0;
	};
}
