// Time tests, docs/design/13-Testing.md section 13.3.2 (Core table):
// 'Core: timestep clamps and scales'. The Timer and Timestep have no named
// test of their own; the Timer is covered here with the FakeClock of
// 13-Testing.md section 13.2.5 so it never sleeps on wall time.

#include "Basalt/Core/Time.h"

#include "Common/FakeClock.h"

#include <doctest.h>

TEST_SUITE("Unit")
{
	TEST_CASE("Core: timestep clamps and scales")
	{
		// A real frame delta of 0.5 s; the timestep is computed with time
		// scale 1, then 0.5, then in deterministic mode. Delta time is 0.1
		// (the clamp), then 0.05, then exactly FixedDeltaTime (13 section
		// 13.3.2, Core table; 03 section 3.7).
		Basalt::TimeState time;

		// Time scale 1: the 0.5 s delta clamps to MaxDeltaTime (0.1 s).
		time.Update(Basalt::Timestep(0.5f));
		CHECK(time.UnscaledDeltaTime == doctest::Approx(0.1f));
		CHECK(time.DeltaTime == doctest::Approx(0.1f));
		CHECK(time.TimeSinceStart == doctest::Approx(0.1));
		CHECK(time.UnscaledTimeSinceStart == doctest::Approx(0.1));
		CHECK(time.FrameCount == 1);

		// Time scale 0.5: DeltaTime scales; the sums keep accumulating.
		time.TimeScale = 0.5f;
		time.Update(Basalt::Timestep(0.5f));
		CHECK(time.UnscaledDeltaTime == doctest::Approx(0.1f));
		CHECK(time.DeltaTime == doctest::Approx(0.05f));
		CHECK(time.TimeSinceStart == doctest::Approx(0.15));
		CHECK(time.UnscaledTimeSinceStart == doctest::Approx(0.2));
		CHECK(time.FrameCount == 2);

		// Deterministic mode: DeltaTime is exactly FixedDeltaTime *
		// TimeScale (03 section 3.7.1); with TimeScale 1 that is exactly
		// FixedDeltaTime.
		time.TimeScale = 1.0f;
		time.Deterministic = true;
		time.Update(Basalt::Timestep(0.5f));
		CHECK(time.UnscaledDeltaTime == time.FixedDeltaTime);
		CHECK(time.DeltaTime == time.FixedDeltaTime);
		CHECK(time.FrameCount == 3);

		// A delta below the clamp passes through unclamped.
		Basalt::TimeState small;
		small.Update(Basalt::Timestep(0.02f));
		CHECK(small.UnscaledDeltaTime == doctest::Approx(0.02f));
		CHECK(small.DeltaTime == doctest::Approx(0.02f));

		// Time scale 0 freezes DeltaTime (physics not stepped, 03 section
		// 3.7).
		Basalt::TimeState frozen;
		frozen.TimeScale = 0.0f;
		frozen.Update(Basalt::Timestep(0.5f));
		CHECK(frozen.DeltaTime == doctest::Approx(0.0f));
		CHECK(frozen.UnscaledDeltaTime == doctest::Approx(0.1f));
		CHECK(frozen.TimeSinceStart == doctest::Approx(0.0));
	}

	TEST_CASE("Core: timer measures elapsed time on a fake clock")
	{
		// The Timer measures on an injected IClock (03 section 3.7); the
		// FakeClock keeps the test off wall time (13 section 13.2.5).
		Basalt::Testing::FakeClock clock;
		Basalt::Timer timer(clock);

		CHECK(timer.Elapsed() == doctest::Approx(0.0f));
		clock.Advance(0.25);
		CHECK(timer.Elapsed() == doctest::Approx(0.25f));
		CHECK(timer.ElapsedMillis() == doctest::Approx(250.0f));

		// Reset records the start time as "now".
		timer.Reset();
		CHECK(timer.Elapsed() == doctest::Approx(0.0f));
		clock.Advance(1.5);
		CHECK(timer.Elapsed() == doctest::Approx(1.5f));
		CHECK(timer.ElapsedMillis() == doctest::Approx(1500.0f));
	}

	TEST_CASE("Core: timestep converts between seconds and milliseconds")
	{
		// Timestep wraps a float and converts both ways (03 section 3.7).
		const Basalt::Timestep step(0.25f);
		CHECK(step.GetSeconds() == doctest::Approx(0.25f));
		CHECK(step.GetMilliseconds() == doctest::Approx(250.0f));
		CHECK(static_cast<float>(step) == doctest::Approx(0.25f));

		// A float converts to it implicitly.
		Basalt::Timestep fromFloat = 2.0f;
		CHECK(fromFloat.GetSeconds() == doctest::Approx(2.0f));
	}
}
