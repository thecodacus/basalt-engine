// The `Test` module, docs/design/09-Scripting.md section 9.6.20, and the yield
// protocol section 9.8.2 step 3's runner reads.
//
// Two things are worth proving here. The first is the boundary: `Test` is a global
// of every session, so a session that is not a test run has to say so rather than
// let a script write to a run nobody is keeping. The second is the yields, which
// are the module's only real interface with the runner: a C function cannot return
// from inside a coroutine, so each wait has to hand the runner a marker that says
// what to do, and a marker the runner cannot read is a test that hangs.

#include "Basalt/Scripting/ScriptTest.h"

#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <string>
#include <utility>
#include <vector>

namespace
{
	using Basalt::Input;
	using Basalt::KeyCode;
	using Basalt::MouseButton;
	using Basalt::Scripting::ClassifyTestYield;
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptSessionSettings;
	using Basalt::Scripting::TestStatus;
	using Basalt::Scripting::TestWait;
	using Basalt::Scripting::TestYield;

	// What a chunk came back with, or what it raised.
	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return value.is_null() ? "null" : "<not a string>";
	}

	// Runs `body` inside a coroutine of its own and classifies what it yielded, the
	// way section 9.8.2 step 3's runner does. A coroutine started by Lua is as
	// yieldable as the one a runner creates, so this is the same protocol the runner
	// will use, and a marker that reads wrong here reads wrong there.
	//
	// Anything other than a yield -- the call raised, or it returned -- leaves the
	// kind at `TestWait::None`, which is also what the runner sees.
	TestYield YieldOf(ScriptEngine& engine, const std::string& body)
	{
		lua_State* const state = engine.GetState();
		REQUIRE(state != nullptr);
		const int base = lua_gettop(state);
		const std::string source = "return function() " + body + " end";
		std::string outcome = "no yield";
		TestYield yield;
		if (luaL_loadbuffer(state, source.data(), source.size(), "=yield") == LUA_OK && lua_pcall(state, 0, 1, 0) == LUA_OK)
		{
			const int function = lua_absindex(state, -1);
			// The function has to travel to the coroutine, and `lua_xmove` moves the top
			// of the stack -- which once the coroutine exists is the coroutine itself. So
			// the coroutine is pushed down out of the way, the function moved across, and
			// the coroutine left where the stack was found.
			lua_State* const thread = lua_newthread(state);
			lua_insert(state, function);
			lua_xmove(state, thread, 1);
			lua_pop(state, 1);
			// `lua_resume` answers how many values came back through a pointer it does not
			// check: passing nothing here writes the count to a null pointer.
			int returned = 0;
			const int status = lua_resume(thread, state, 0, &returned);
			if (status == LUA_YIELD)
			{
				// A yield leaves its values at the TOP of the coroutine's stack, below which
				// sits whatever the function had already pushed -- ScriptCoroutines::Resume
				// reads them the same way.
				const int first = lua_gettop(thread) - returned + 1;
				yield = ClassifyTestYield(thread, first, returned);
				outcome = "yielded";
			}
			else if (lua_gettop(thread) > 0 && lua_tostring(thread, -1) != nullptr)
			{
				outcome = lua_tostring(thread, -1);
			}
		}
		else if (lua_gettop(state) > 0 && lua_tostring(state, -1) != nullptr)
		{
			outcome = lua_tostring(state, -1);
		}
		if (outcome != "yielded") INFO("the coroutine " << outcome);
		// The thread and the function both go with the stack the call started from.
		lua_settop(state, base);
		return yield;
	}

	// A session, in either of the two states this module cares about.
	struct Fixture
	{
		// The log capture outlives the session, so an error it logs is still one the
		// case can see when the session is gone.
		Basalt::Testing::TestEnvironment Environment;
		ScriptEngine Engine;

		void Start(const bool testMode)
		{
			ScriptSessionSettings settings;
			settings.TestMode = testMode;
			const Basalt::Result<void> started = Engine.BeginSession(settings);
			REQUIRE_MESSAGE(started.IsOk(), "the session starts");
		}
	};

	// Every call of section 9.6.20, as a script would write it.
	const std::vector<std::string> EveryCall{ "Test.Assert(true)", "Test.AssertEqual(1, 1)", "Test.AssertNear(1, 1, 0.1)", "Test.Fail('x')",
		"Test.Pass()", "Test.Log('x')", "Test.WaitFrames(1)", "Test.WaitSeconds(1)", "Test.WaitUntil(function() end)",
		"Test.PressKey('Space')", "Test.SetKey('Space', true)", "Test.PressAction('Jump')", "Test.SetAction('Jump', 1)",
		"Test.MouseMove(1, 2)", "Test.MouseClick('Left', 1, 2)", "Test.Screenshot('shot')" };
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: test api")
	{
		SUBCASE("a session that is not a test run says so")
		{
			Fixture fixture;
			fixture.Start(false);
			for (const std::string& call : EveryCall)
			{
				INFO(call);
				CHECK_MESSAGE(Run(fixture.Engine, call.c_str()) == "Test API is only available in test runs", "the call raises");
			}
			// The module is still there, which is what makes the message above the
			// one a script gets rather than "attempt to index a nil value".
			CHECK_MESSAGE(Run(fixture.Engine, "return type(Test)") == "table", "`Test` is a global");
			CHECK_MESSAGE(Run(fixture.Engine, "return type(Test.WaitFrames)") == "function", "and it is bound");
		}

		SUBCASE("an assertion decides the run")
		{
			Fixture fixture;
			fixture.Start(true);
			Basalt::Scripting::TestRun& run = fixture.Engine.GetTestRun();

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Assert(1 == 1)") == "null", "a truthy condition passes");
			CHECK(run.Status == TestStatus::Running);

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Assert(1 == 2, 'the world is wrong')") == "the world is wrong",
				"a falsy one "
				"fails with its "
				"message");
			CHECK(run.Status == TestStatus::Failed);
			CHECK_MESSAGE(run.Message == "the world is wrong", "and the first failure is the one kept");

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Assert(nil)") == "Test.Assert", "and without a message it is the assertion");
			CHECK_MESSAGE(run.Message == "the world is wrong", "a later failure does not replace it");

			// Section 9.8.2 step 5: the first failure wins, so a test that failed has
			// to stop failing on the next run rather than inherit this one.
			run = Basalt::Scripting::TestRun{};
			CHECK(run.Status == TestStatus::Running);
			CHECK_MESSAGE(Run(fixture.Engine, "Test.Assert(true) Test.Assert(false) return 'reached the end'") == "Test.Assert",
				"the raise ends the function where the assertion failed");
			CHECK(run.Status == TestStatus::Failed);
		}

		SUBCASE("equality is exact, deep and by key")
		{
			Fixture fixture;
			fixture.Start(true);
			Basalt::Scripting::TestRun& run = fixture.Engine.GetTestRun();

			CHECK_MESSAGE(
				Run(fixture.Engine, "Test.AssertEqual(1, 1) Test.AssertEqual(0.5, 0.5) return 'equal'") == "equal", "numbers are exact");
			CHECK_MESSAGE(
				Run(fixture.Engine, "Test.AssertEqual(Vec3(1, 2, 3), Vec3(1, 2, 3)) return 'equal'") == "equal", "and so are value types");
			CHECK_MESSAGE(
				Run(fixture.Engine, "Test.AssertEqual({ A = 1, B = { C = 2 } }, { A = 1, B = { C = 2 } }) return 'equal'") == "equal",
				"a table is compared key by key, at any depth");
			CHECK_MESSAGE(Run(fixture.Engine, "Test.AssertEqual(1, '1') return 'equal'") == "actual 1, expected '1'",
				"a number is not the string that spells it");
			CHECK(run.Status == TestStatus::Failed);

			run = Basalt::Scripting::TestRun{};
			CHECK_MESSAGE(Run(fixture.Engine, "Test.AssertEqual({ A = 1, B = 2 }, { A = 1, B = 3 }, 'board is wrong')") ==
					"board is wrong: key 'B': actual 2, expected 3",
				"the failure names the key that differs");
			CHECK(run.Message == "board is wrong: key 'B': actual 2, expected 3");

			run = Basalt::Scripting::TestRun{};
			// A table's walk order is Lua's own, so only the shape of the message is checked.
			const std::string shapes = Run(fixture.Engine, "Test.AssertEqual({ A = 1 }, { A = 1, B = 2 })");
			CHECK_MESSAGE(shapes.find("the two tables do not have the same keys") == 0, "and when the shapes differ it says so");
			CHECK_MESSAGE(shapes.find("'B' = 2") != std::string::npos, "naming the key one of them does not have");
			CHECK(run.Message == shapes);

			run = Basalt::Scripting::TestRun{};
			CHECK_MESSAGE(Run(fixture.Engine, "Test.AssertEqual({ A = 2 }, { B = 2 })") == "key 'A' is missing",
				"a key one table has and the other does not");
			CHECK(run.Message == "key 'A' is missing");
		}

		SUBCASE("nearness is a distance")
		{
			Fixture fixture;
			fixture.Start(true);
			Basalt::Scripting::TestRun& run = fixture.Engine.GetTestRun();

			CHECK_MESSAGE(Run(fixture.Engine,
							  "Test.AssertNear(1.0, 1.00001, 1e-4) Test.AssertNear(Vec3(1, 2, 3), Vec3(1, 2, 3.00001), 1e-4) "
							  "return 'near'") == "near",
				"a number and a value type both compare by distance");
			CHECK(run.Status == TestStatus::Running);

			CHECK_MESSAGE(Run(fixture.Engine, "Test.AssertNear(1.0, 1.1, 1e-4)") == "actual 1, expected 1.1 (off by 0.1, epsilon 0.0001)",
				"and beyond it the failure carries both numbers");
			CHECK(run.Status == TestStatus::Failed);

			run = Basalt::Scripting::TestRun{};
			CHECK_MESSAGE(Run(fixture.Engine, "Test.AssertNear('a', 'b', 0.1)") == "cannot compare 'a' with 'b'",
				"two things that are not numbers or value types cannot be near");
			CHECK(run.Message == "cannot compare 'a' with 'b'");
		}

		SUBCASE("a test logs, passes, fails and asks for a screenshot")
		{
			Fixture fixture;
			fixture.Start(true);
			Basalt::Scripting::TestRun& run = fixture.Engine.GetTestRun();

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Log('one') Test.Log(2) Test.Log(Vec3(1, 2, 3))") == "null", "Log takes any value");
			CHECK(run.Logs.size() == 3);
			CHECK_MESSAGE(run.Logs[0] == "'one'", "a string is quoted, so it is not mistaken for a number");
			CHECK_MESSAGE(run.Logs[1] == "2", "a number loses its Lua 5.4 tail");
			CHECK_MESSAGE(run.Logs[2] == "Vec3(1, 2, 3)", "and a value type spells its components");

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Screenshot('after_clear-1')") == "null", "a name of the allowed shape is kept");
			CHECK(run.Screenshots.size() == 1);
			CHECK_MESSAGE(run.Screenshots[0] == "after_clear-1", "as the runner will find it");

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Screenshot('a bad name')") ==
					"Test.Screenshot: expects a name of 1-64 letters, digits, '-' or '_', got 'a bad name'",
				"anything else raises");
			CHECK_MESSAGE(
				Run(fixture.Engine, "Test.Screenshot()") == "Test.Screenshot: expects a name, got no value", "and so does nothing");
			CHECK_MESSAGE(run.Screenshots.size() == 1, "which records nothing");

			CHECK_MESSAGE(Run(fixture.Engine, "Test.Pass() return 'reached the end'") == "Test.Pass", "Pass ends the function");
			CHECK(run.Status == TestStatus::Passed);
		}

		SUBCASE("the waits yield what the runner acts on")
		{
			Fixture fixture;
			fixture.Start(true);

			const TestYield frames = YieldOf(fixture.Engine, "Test.WaitFrames(3)");
			CHECK_MESSAGE(frames.Kind == TestWait::Frames, "WaitFrames yields frames");
			CHECK(frames.Frames == 3);

			const TestYield seconds = YieldOf(fixture.Engine, "Test.WaitSeconds(0.5)");
			CHECK_MESSAGE(seconds.Kind == TestWait::Seconds, "WaitSeconds yields seconds");
			CHECK_MESSAGE(seconds.Seconds == doctest::Approx(0.5), "as many as it was given");

			const TestYield until = YieldOf(fixture.Engine, "Test.WaitUntil(function() return true end, 300)");
			CHECK_MESSAGE(until.Kind == TestWait::Until, "WaitUntil yields a predicate");
			CHECK(until.TimeoutFrames == 300);

			CHECK_MESSAGE(YieldOf(fixture.Engine, "Test.WaitUntil(function() return true end)").TimeoutFrames == 600,
				"and 600 frames when it is not given one");

			const TestYield press = YieldOf(fixture.Engine, "Test.PressKey(Key.Space, 2)");
			CHECK_MESSAGE(press.Kind == TestWait::KeyPress, "PressKey yields the key and how long it is held");
			CHECK(press.Key == KeyCode::Space);
			CHECK(press.Frames == 2);

			CHECK_MESSAGE(YieldOf(fixture.Engine, "Test.PressKey('A')").Frames == 1, "and one frame when it is not given");

			const TestYield action = YieldOf(fixture.Engine, "Test.PressAction('HardDrop', 3)");
			CHECK_MESSAGE(action.Kind == TestWait::ActionPress, "PressAction yields the action name");
			CHECK_MESSAGE(action.Action == "HardDrop", "as a string");
			CHECK(action.Frames == 3);

			const TestYield click = YieldOf(fixture.Engine, "Test.MouseClick(Mouse.Right, 12, 34)");
			CHECK_MESSAGE(click.Kind == TestWait::MouseClick, "MouseClick yields the button and the position");
			CHECK(click.Button == MouseButton::Right);
			CHECK_MESSAGE(click.X == doctest::Approx(12.0f), "x");
			CHECK_MESSAGE(click.Y == doctest::Approx(34.0f), "y");

			// A yield the module did not produce is not a wait, which is what keeps a
			// runner that cannot read a marker from holding a test forever.
			CHECK_MESSAGE(YieldOf(fixture.Engine, "coroutine.yield()").Kind == TestWait::None, "a bare coroutine.yield is not a wait");
		}

		SUBCASE("a wait outside the test's coroutine raises")
		{
			Fixture fixture;
			fixture.Start(true);
			// The call and the name that raised, which is not always the whole call.
			for (const std::pair call : {
					 std::pair{ "Test.WaitFrames(1)",             "Test.WaitFrames"  },
                     std::pair{ "Test.WaitSeconds(1)",            "Test.WaitSeconds" },
					 std::pair{ "Test.WaitUntil(function() end)", "Test.WaitUntil"   },
					 std::pair{ "Test.PressKey('Space')",         "Test.PressKey"    },
                     std::pair{ "Test.PressAction('Jump')",       "Test.PressAction" },
					 std::pair{ "Test.MouseClick('Left', 1, 2)",  "Test.MouseClick"  }
            })
			{
				INFO(call.first);
				const std::string expected = std::string(call.second) + ": can only be called from the test's Run function";
				CHECK_MESSAGE(Run(fixture.Engine, call.first) == expected, "the call says where it may run");
			}

			// Inside a coroutine of its own the same calls get as far as their arguments.
			const std::string frames =
				Run(fixture.Engine, "local c = coroutine.create(function() Test.WaitFrames(0) end) return select(2, coroutine.resume(c))");
			CHECK_MESSAGE(
				frames.find("Test.WaitFrames: expects a whole number of frames") != std::string::npos, "a frame count below 1 raises");
		}

		SUBCASE("a bad argument is named by the call that took it")
		{
			Fixture fixture;
			fixture.Start(true);
			CHECK_MESSAGE(Run(fixture.Engine, "Test.SetKey('NotAKey', true)") == "Test.SetKey: unknown key 'NotAKey'", "a key");
			CHECK_MESSAGE(Run(fixture.Engine, "Test.SetKey('A', 'yes')") == "null", "and the down flag is any value");
			CHECK_MESSAGE(Run(fixture.Engine, "Test.SetAction('Jump', 2)") == "Test.SetAction: expects a value from -1 to 1, got 2",
				"an action value");
			CHECK_MESSAGE(
				Run(fixture.Engine, "Test.SetAction(1, 0.5)") == "Test.SetAction: expects an action name, got number", "an action name");
			CHECK_MESSAGE(Run(fixture.Engine, "Test.MouseMove(1, nil)") == "Test.MouseMove: expects a number, got nil", "a position");
			CHECK_MESSAGE(Run(fixture.Engine, "Test.AssertEqual(1, 1, 2)") == "Test.AssertEqual: expects a message string, got number",
				"and an assertion message");
		}

		SUBCASE("the input calls reach the input system")
		{
			Fixture fixture;
			fixture.Start(true);
			Input::ClearInjected();
			Input::SetViewport(glm::vec2(0.0f, 0.0f), glm::vec2(1280.0f, 720.0f), true);
			Input::SetContentScale(glm::vec2(1.0f, 1.0f));

			CHECK_MESSAGE(Run(fixture.Engine, "Test.SetKey(Key.Space, true) Test.SetKey(Key.A, true)") == "null", "two keys held");
			Input::BeginFrame();
			CHECK_MESSAGE(Input::IsKeyDown(KeyCode::Space), "the first is down");
			CHECK_MESSAGE(Input::IsKeyDown(KeyCode::A), "and so is the second");

			// An injected event takes effect at the next BeginFrame, which is the "next
			// frame" section 9.6.20 promises.
			CHECK_MESSAGE(Run(fixture.Engine, "Test.SetKey(Key.Space, false)") == "null", "and released again");
			Input::BeginFrame();
			CHECK_MESSAGE(!Input::IsKeyDown(KeyCode::Space), "the release took");
			CHECK_MESSAGE(Input::IsKeyReleased(KeyCode::Space), "as an observable edge");

			CHECK_MESSAGE(Run(fixture.Engine, "Test.MouseMove(640, 360)") == "null", "a move");
			Input::BeginFrame();
			CHECK_MESSAGE(Input::GetMousePosition().x == doctest::Approx(640.0f), "the position arrives in framebuffer pixels");
			CHECK_MESSAGE(Input::GetMousePosition().y == doctest::Approx(360.0f), "both of them");

			Input::ClearInjected();
		}
	}
} // namespace
