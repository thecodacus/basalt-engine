// Timestep, Timer and TimeState implementation, docs/design/03-CoreSystems.md
// section 3.7.

#include "Basalt/Core/Time.h"

#include <algorithm>

namespace Basalt
{
	Timer::Timer(const IClock& clock) : m_Clock(clock)
	{
		Reset();
	}

	void Timer::Reset()
	{
		m_StartTime = m_Clock.Now();
	}

	float Timer::Elapsed() const
	{
		return static_cast<float>(m_Clock.Now() - m_StartTime);
	}

	float Timer::ElapsedMillis() const
	{
		return static_cast<float>(m_Clock.Now() - m_StartTime) * 1000.0f;
	}

	void TimeState::Update(Timestep realDelta)
	{
		// 03 section 3.7: the clamp (or the fixed step in deterministic
		// mode), the scale, and the accumulating sums.
		UnscaledDeltaTime = Deterministic ? FixedDeltaTime : std::min(static_cast<float>(realDelta), MaxDeltaTime);
		DeltaTime = UnscaledDeltaTime * TimeScale;
		TimeSinceStart += DeltaTime;
		UnscaledTimeSinceStart += UnscaledDeltaTime;
		++FrameCount;
	}
}
