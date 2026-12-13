// Timestep, Timer and TimeState, docs/design/03-CoreSystems.md section 3.7.
//
// NOTE (M1.8): the deterministic-mode Lua PRNG reseeding of section 3.7.1
// arrives with the scripting engine (M9); Timestep, Timer and TimeState
// land here because the M1.5 Application loop, Layer::OnUpdate and the
// M3 scenes need them, which is why they are pulled forward rather than
// waiting for M1.8. IClock itself lives in Core/Clock.h (pulled forward
// with M1.3).

#pragma once

#include "Basalt/Core/Clock.h"

#include <cstdint>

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

	// The per-scene time state (03 section 3.7). Each running Scene owns one
	// and updates it every frame from OnUpdateRuntime (M3).
	struct TimeState
	{
		// Seconds, scaled and clamped.
		float DeltaTime = 0.0f;
		// Seconds, clamped, not scaled.
		float UnscaledDeltaTime = 0.0f;
		// 1 / Settings.Physics.FixedRate; range 1/240 .. 1/30, validated at
		// project load (10 section 10.2).
		float FixedDeltaTime = 1.0f / 60.0f;
		// Sum of DeltaTime since OnRuntimeStart.
		double TimeSinceStart = 0.0;
		// Sum of UnscaledDeltaTime.
		double UnscaledTimeSinceStart = 0.0;
		// Frames simulated since OnRuntimeStart; the first update makes it 1.
		uint64_t FrameCount = 0;
		// [0, 100]; 0 freezes DeltaTime (physics not stepped).
		float TimeScale = 1.0f;
		// Clamp that prevents a spiral of death after a stall.
		float MaxDeltaTime = 0.1f;
		// 03 section 3.7.1.
		bool Deterministic = false;

		// Applies one frame's update (03 section 3.7):
		//   UnscaledDeltaTime = Deterministic ? FixedDeltaTime
		//                                     : min(realDelta, MaxDeltaTime)
		//   DeltaTime         = UnscaledDeltaTime * TimeScale
		// and accumulates the sums and the frame count.
		void Update(Timestep realDelta);
	};
}
