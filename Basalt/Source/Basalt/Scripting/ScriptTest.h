// The `Test` module, 09-Scripting.md section 9.6.20: the sixteen calls a script
// test makes, and the state of the run they write to.
//
// A test run is a play session with `TestMode` on whose `Run` function the engine
// drives as a coroutine (section 9.8.2). This module is the script's half of that
// arrangement: what the test calls, and what it leaves behind for the runner to
// read. The waits are the interesting half. A C function that returns from inside a
// coroutine does not suspend it, so every one of them yields a marker the same way
// section 9.6.14's waits do, and the runner -- which resumes the test coroutine once
// a frame -- reads that marker to know what to do before the next resume. The
// marker is a light userdata whose address names the wait, so nothing is parsed out
// of a string and no record has to be found by identity.
//
// Three of the waits are not simply "hold for a while": `PressKey`, `PressAction`
// and `MouseClick` inject input, wait, and release. They cannot be two C functions
// with a yield between them, because the code after a yield never runs again, so
// they yield one marker each that says what to inject and for how long, and the
// runner does the injecting. Section 9.6.20's frame counts are honoured there: the
// key is down for `frames` frames from the next frame, released for one frame the
// test can observe, and only then does the call return.
//
// `Test` is a global of every session, test run or not: section 9.6.20 asks for a
// specific message out of a session that is not a test run rather than "attempt to
// index a nil value", so the module is bound always and every function raises
// "Test API is only available in test runs" when there is no run to write to.
//
// The header names no Lua type beyond `lua_State` as a pointer, as everywhere in
// this folder (09 section 9.1).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

#include <cstdint>
#include <regex>
#include <string>
#include <vector>

struct lua_State;

namespace Basalt::Scripting
{
	// Describes the sixteen entries of section 9.6.20, so that the reference and the
	// stubs carry them without a session (section 9.5.1).
	void DescribeScriptTest(ScriptApiRegistry& registry);

	enum class TestStatus : std::uint8_t
	{
		// Nothing has decided yet: the test's function is still running and no
		// assertion has failed.
		Running = 0,
		Passed,
		Failed,
	};

	// What one test run holds. The runner owns one for the length of a run and
	// reads it afterwards; `Status` is decided by the first failure and never
	// changes again (section 9.8.2 step 5).
	// One `Test.ExpectLogError` declaration of section 9.8.2 step 5's "any Error/
	// Critical log record": the records a case said it would produce. The pattern is
	// matched against "<Tag>: <Message>" the way the C++ harness matches one, and the
	// regex is compiled when the declaration is made so a bad pattern is a script
	// error at the call rather than an exception at the end of the test.
	struct ExpectedLogError
	{
		std::string Pattern;
		std::regex Regex;
		// How many records the case declared. The test fails when fewer arrived.
		std::int64_t Count = 1;
		// How many of the run's records the declaration has claimed so far.
		std::int64_t Matched = 0;
	};

	struct TestRun
	{
		TestStatus Status = TestStatus::Running;
		// The first failure's message. Empty while nothing has failed.
		std::string Message;
		// The `Test.Log` lines, in order, for the report.
		std::vector<std::string> Logs;
		// The names `Test.Screenshot` asked for since the runner last drained them,
		// which it does at the end of every frame (section 9.6.20).
		std::vector<std::string> Screenshots;
		// The error records the case declared with `Test.ExpectLogError`, in declaration
		// order. A record that matches the first declaration that has not reached its
		// count is expected; one that matches none fails the case, and so does a
		// declaration that never saw its records.
		std::vector<ExpectedLogError> ExpectedErrors;
	};

	// What a test coroutine yielded: what section 9.6.20's six suspending calls
	// ask of the runner.
	enum class TestWait : std::uint8_t
	{
		// Nothing to hold off for: a bare `coroutine.yield` the test wrote itself,
		// or a marker with its payload missing.
		None = 0,
		// Hold for `Frames` frames.
		Frames,
		// Hold for `Seconds` simulated seconds.
		Seconds,
		// Hold until the predicate at `first + 1` is truthy, failing the test once
		// `TimeoutFrames` frames have gone.
		Until,
		// Inject `Key` down for `Frames` frames from the next frame, release it, and
		// resume one frame after the release.
		KeyPress,
		// Hold the action named by the string at `first + 1` at value 1 for `Frames`
		// frames, as `KeyPress` does for a key.
		ActionPress,
		// Move to `Position`, press `Button` for one frame, release it, and resume
		// two frames after the move.
		MouseClick,
	};

	// What a yield asked for. Every payload this module pushes is one of these
	// fields' worth, so the runner reads them by name rather than by position; the
	// `Until` predicate is the one thing that stays on the stack, at `first + 1`.
	struct TestYield
	{
		TestWait Kind = TestWait::None;
		std::int64_t Frames = 0;
		double Seconds = 0.0;
		// Section 9.6.20's default, so a runner that reads it before the payload
		// arrived holds a test for the time the section gives rather than for none.
		std::int64_t TimeoutFrames = 600;
		KeyCode Key = KeyCode::Space;
		MouseButton Button = MouseButton::Left;
		std::string Action;
		float X = 0.0f;
		float Y = 0.0f;
	};

	// Reads what the test coroutine yielded off the values `lua_resume` left behind.
	// `first` is the index of the first returned value and `count` how many there
	// are; a marker with the wrong payload beside it is `TestWait::None`, because
	// one of the calls failed to deliver what section 9.6.20 says it does.
	[[nodiscard]] TestYield ClassifyTestYield(lua_State* state, int first, int count);

	// Installs `Test` on `state`, counting every call against `registry`, which may
	// be null to bind without counting as elsewhere in this folder. `run` is the
	// state of the run this session is driving, or null in a session that is not a
	// test run.
	void BindScriptTest(lua_State* state, ScriptApiRegistry* registry, TestRun* run);
} // namespace Basalt::Scripting
