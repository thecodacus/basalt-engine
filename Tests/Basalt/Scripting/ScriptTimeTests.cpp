// The `Time` module, docs/design/09-Scripting.md section 9.6.13.
//
// The module holds no clock of its own, so what this checks is the wiring: that
// a read is the scene's TimeState and not a copy taken when the session began,
// and that a `TimeScale` a script writes reaches the scene rather than a
// variable nobody steps.

#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace
{
	using Basalt::Scene;
	using Basalt::Scripting::ScriptEngine;

	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return std::string("<raised> ") + result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	// Section 9.3.5 step 2's half of a scene start: the session takes the scene,
	// which is the only thing that gives it a clock. The scene has no scripted
	// entity, so no instance is created and no callback runs.
	void StartScene(ScriptEngine& engine, Scene& scene)
	{
		engine.OnSceneStart(scene);
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: time")
	{
		Basalt::Testing::TestEnvironment env;
		Scene scene("TimeTest");
		ScriptEngine engine;
		REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");

		// Before a scene starts there is no clock, and every field reads the zero
		// TimeState rather than raising: a script that asks how long it has been
		// running before the scene has run has not done anything wrong.
		CHECK(Run(engine, "return tostring(Time.DeltaTime)") == "0.0");
		CHECK(Run(engine, "return tostring(Time.FrameCount)") == "0");
		CHECK(Run(engine, "Time.TimeScale = 1") == "<raised> Time.TimeScale: there is no scene running");

		StartScene(engine, scene);

		scene.GetTime().DeltaTime = 0.25f;
		scene.GetTime().UnscaledDeltaTime = 0.5f;
		scene.GetTime().FixedDeltaTime = 1.0f / 30.0f;
		scene.GetTime().TimeSinceStart = 12.5;
		scene.GetTime().FrameCount = 42;

		SUBCASE("every field is the scene's clock")
		{
			// A read taken after the scene started, so a binding that cached the
			// TimeState when the session began would answer zero here.
			CHECK(Run(engine, "return tostring(Time.DeltaTime)") == "0.25");
			CHECK(Run(engine, "return tostring(Time.UnscaledDeltaTime)") == "0.5");
			// The fixed step is a division the scene did, so it is compared rather
			// than spelled out: what matters is that the read is the scene's value.
			CHECK(Run(engine, "return tostring(math.abs(Time.FixedDeltaTime - 1 / 30) < 1e-7)") == "true");
			CHECK(Run(engine, "return tostring(Time.TimeSinceStart)") == "12.5");
			CHECK(Run(engine, "return tostring(Time.FrameCount)") == "42");
			CHECK(Run(engine, "return math.type(Time.FrameCount)") == "integer");
			// The frame count and the seconds are different Lua types, which is what
			// lets a script use one as a loop counter and the other as a duration.
			// A float 1 prints as 1.0: TimeScale is a number, not a count.
			CHECK(Run(engine, "return tostring(Time.TimeScale)") == "1.0");
		}

		SUBCASE("TimeScale is the one writable field and it is clamped")
		{
			CHECK(Run(engine, "Time.TimeScale = 0.5\nreturn tostring(Time.TimeScale)") == "0.5");
			CHECK_MESSAGE(scene.GetTime().TimeScale == 0.5f, "the write reached the scene's clock");

			// Section 9.6.13's range. A script that sets 1000 has slowed nothing down
			// by a thousand and is not entitled to a clock that runs backwards.
			CHECK(Run(engine, "Time.TimeScale = 1000\nreturn tostring(Time.TimeScale)") == "100.0");
			CHECK(Run(engine, "Time.TimeScale = -5\nreturn tostring(Time.TimeScale)") == "0.0");
			CHECK_MESSAGE(scene.GetTime().TimeScale == 0.0f, "the low end of the range is clamped");
			CHECK(Run(engine, "Time.TimeScale = 1\nreturn tostring(Time.TimeScale)") == "1.0");

			// A read-only field raises rather than being ignored: a script that
			// thinks it has paused the game and has not is worse than one that was
			// told.
			const std::string readOnly = Run(engine,
				"local ok, err = pcall(function() Time.DeltaTime = 1 end)\n"
				"return ok and \"<no raise>\" or tostring(err):gsub(\"^.*:%d+: \", \"\")");
			CHECK_MESSAGE(readOnly == "Time: DeltaTime is read-only", "a read-only field raises");

			const std::string unknown = Run(engine,
				"local ok, err = pcall(function() Time.Nope = 1 end)\n"
				"return ok and \"<no raise>\" or tostring(err):gsub(\"^.*:%d+: \", \"\")");
			CHECK_MESSAGE(unknown == "Time: unknown property 'Nope'", "an unknown field raises");

			// A field the module does not have is nil on a read, the way a value
			// type answers a constant it does not have.
			CHECK(Run(engine, "return tostring(Time.Nope)") == "nil");
			CHECK(Run(engine, "return tostring(Time[1])") == "nil");
		}

		SUBCASE("every field counted")
		{
			Basalt::Scripting::ScriptApiRegistry& api = engine.GetApiRegistry();
			const bool coverageWasOn = api.IsCoverageEnabled();
			api.SetCoverageEnabled(true);

			CHECK(Run(engine,
					  "local a = Time.DeltaTime\nlocal b = Time.UnscaledDeltaTime\nlocal c = Time.FixedDeltaTime\n"
					  "local d = Time.TimeSinceStart\nlocal e = Time.FrameCount\nTime.TimeScale = 1\n"
					  "local f = Time.TimeScale\nreturn tostring(a ~= nil and f ~= nil)") == "true");

			const std::vector<const char*> read{ "DeltaTime", "UnscaledDeltaTime", "FixedDeltaTime", "TimeSinceStart", "FrameCount" };
			std::string offenders;
			for (const char* name : read)
			{
				const auto id = api.FindID("Time", name, Basalt::Scripting::ScriptApiKind::PropertyRead);
				if (api.GetEntries()[id].CallCount == 1) continue;
				offenders.append(name).append(" was counted ").append(std::to_string(api.GetEntries()[id].CallCount)).append(" times; ");
			}
			// A property read is counted by the read, not by the call, which is why
			// the count is one and not zero.
			CHECK_MESSAGE(offenders.empty(), offenders);

			const auto readScale = api.FindID("Time", "TimeScale", Basalt::Scripting::ScriptApiKind::PropertyRead);
			const auto writeScale = api.FindID("Time", "TimeScale", Basalt::Scripting::ScriptApiKind::PropertyWrite);
			CHECK_MESSAGE(api.GetEntries()[readScale].CallCount == 1, "the read of the writable field counted");
			CHECK_MESSAGE(api.GetEntries()[writeScale].CallCount == 1, "the write of the writable field counted");

			api.SetCoverageEnabled(coverageWasOn);
		}

		SUBCASE("the described list is the readable list")
		{
			// The reference is generated from the registry, so a field the table
			// answers but nothing describes would be missing from every document the
			// agent reads.
			Basalt::Scripting::ScriptApiRegistry& api = engine.GetApiRegistry();
			std::string described;
			int reads = 0;
			for (const Basalt::Scripting::ScriptApiEntry& entry : api.GetEntries())
			{
				if (entry.Module != "Time") continue;
				if (entry.Kind == Basalt::Scripting::ScriptApiKind::PropertyRead) ++reads;
				described.append(entry.Name).append(" ");
			}
			CHECK_MESSAGE(reads == 6, "six readable fields");
			CHECK_MESSAGE(described.find("TimeScale") != std::string::npos, "the writable one is described too");
		}
	}
} // namespace
