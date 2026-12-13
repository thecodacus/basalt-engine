// Timestep and Timer implementation, docs/design/03-CoreSystems.md
// section 3.7.

#include "Basalt/Core/Time.h"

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
}
