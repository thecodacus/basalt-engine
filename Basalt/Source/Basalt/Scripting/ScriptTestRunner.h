// The script test runner: docs/design/09-Scripting.md section 9.8, the half that
// reads a `<Project>/Tests/*.test.lua` file and drives one test to a result.
//
// A test file is a Lua chunk that returns a declaration (§9.8.1) and a test is a
// play session whose `Run` function the engine drives as a coroutine (§9.8.2).
// This file holds both halves of the machinery that does not belong to whoever
// asked for the run: reading a declaration without a session, and stepping one
// test to a pass, a failure or an error.
//
// It lives here rather than in the editor because it drives a coroutine inside the
// session VM, and 09-Scripting.md section 9.3.1 keeps the Lua types out of the
// editor's include path. What the runner does *not* own is everything around a
// run: which files there are, the scene each test loads, where the report goes and
// who takes the screenshots. Those are the caller's, and the one thing it hands
// over is `Options::CaptureScreenshot`, called at the end of the frame in which
// `Test.Screenshot` asked for a picture (§9.6.20's "at the end of this frame").
//
// The frame order is the caller's to keep. §9.8.2 step 3 resumes the test
// coroutine "after `OnLateUpdate` and the coroutine resumes", so a driver steps a
// frame like this:
//
//     session.Update(ts);   // the scene's stages, then the script coroutines
//     runner.Step(ts);      // the test coroutine, then whatever it yielded
//
// Everything here is main-thread only, like the rest of Scripting/.

#pragma once

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Scripting/ScriptTest.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// The VM this runner drives. Forward declared rather than included because
// 09-Scripting.md section 9.3.1 keeps the Lua types inside Scripting/: the runner is
// driven by the editor's test batch, which drives a test but never the machine it runs
// on, and it has no Lua on its include path at all.
struct lua_State;

namespace Basalt::Scripting
{
	class ScriptEngine;

	// One `<Project>/Tests/<Name>.test.lua` file as §9.8.1 declares it. A file that
	// cannot be read or that breaks the section's rules is a declaration carrying
	// its reasons in `Errors` rather than a missing entry: `test.list` lists it with
	// no tags and `test.run` reports it as an error result (11-AgentControl.md
	// section 11.4.19).
	struct ScriptTestFile
	{
		// The file stem, which is also the name of the test a `Run` file contributes.
		std::string Name;
		// Project-relative, as `test.list` reports it: "Tests/LineClear.test.lua".
		std::string Path;
		// Assets-relative scene path of the `Scene` key.
		std::string Scene;
		std::int64_t TimeoutFrames = 3600;
		bool Deterministic = true;
		std::vector<std::string> Tags;
		// The case names of a `Tests = { ... }` file, in name order, each of which is
		// a test of its own named `<stem>/<case>`. Empty for a `Run` file.
		std::vector<std::string> Cases;
		// What is wrong with the file, one entry per reason. Empty means §9.8.1's
		// rules hold.
		std::vector<ScriptError> Errors;

		[[nodiscard]] bool IsValid() const { return Errors.empty(); }
		// The names this file contributes: one for a `Run` file, one per case of a
		// `Tests` file, and the stem alone for a file that declares neither, so a
		// listing still shows it.
		[[nodiscard]] std::vector<std::string> TestNames() const;
	};

	// Reads and validates every `<project>/Tests/*.test.lua`, sorted by name (§9.8.1).
	// A `Tests` directory that is not there gives an empty list rather than an error:
	// a project need not have tests.
	//
	// The declaration is read through a scratch state rather than a session. A
	// function has no JSON form, but the key that holds it survives the conversion,
	// which is exactly what "exactly one of `Run` or `Tests`" has to ask; the file is
	// then run again in the session that plays its scene, where the functions are
	// worth something.
	[[nodiscard]] std::vector<ScriptTestFile> ReadScriptTestFiles(const std::filesystem::path& projectDirectory);

	// One test's outcome, §9.8.2 step 6 and 11-AgentControl.md section 11.4.19's
	// `Results` entry.
	struct ScriptTestResult
	{
		// The outcome of one test. Named `Outcome` rather than `Status` because the
		// result's own field of that name would hide the type from
		// `ScriptTestResult::Status`.
		enum class Outcome : std::uint8_t
		{
			Passed,
			Failed,
			// The test file itself is invalid (§9.8.1), so no session ran.
			Error,
		};

		std::string Name;
		std::string Path;
		Outcome Status = Outcome::Passed;
		std::int64_t Frames = 0;
		double DurationSeconds = 0.0;
		// The first failure's message, empty for a test that passed.
		std::string Message;
		// Where the failure came from, when it came from a script record: the chunk
		// and the line of the log record or of the raise that ended the test.
		std::string File;
		std::uint32_t Line = 0;
		// §9.8.2 step 5's last rule ran out: the outcome is `Failed` and the message says
		// how many frames the test used, but a caller printing a result has to tell a test
		// that ran out of frames from one that failed an assertion (13-Testing.md
		// section 13.4.4's separate `TIME` line), and the message is not how it asks.
		bool TimedOut = false;
		// The names `Test.Screenshot` asked for, in order.
		std::vector<std::string> Screenshots;
		// The last 50 log records of a test that did not pass, failures only.
		std::vector<std::string> Log;
		// §9.8.1's reasons, for an `Error` result.
		std::vector<ScriptError> Errors;
	};

	// What one test run asks of the runner.
	struct ScriptTestRunOptions
	{
		// §9.8.2 step 5's last rule: the number of frames after which the test fails.
		std::int64_t TimeoutFrames = 3600;
		std::string Name;
		std::string Path;
		// The watchdog budget of every call into the test, which is the session's own
		// budget: a test that spins is failed by the watchdog like any other script.
		std::chrono::milliseconds TimeBudget{ 2000 };
		// Takes the picture `Test.Screenshot` asked for, at the end of the frame that
		// asked for it. Null records the name and takes nothing.
		std::function<void(const std::string& name)> CaptureScreenshot;
	};

	// Drives one test in a session that is already begun, with `TestMode` on and its
	// scene started. Not copyable and not movable: it holds a coroutine reference
	// into the session's VM, which moves with the state.
	//
	// One runner is one test. A file with several cases runs each case in a session
	// of its own (§9.8.1), so a driver builds one runner per case.
	class ScriptTestRunner
	{
	public:
		ScriptTestRunner(ScriptEngine& engine, const ScriptTestRunOptions& options);
		~ScriptTestRunner();

		ScriptTestRunner(const ScriptTestRunner&) = delete;
		ScriptTestRunner& operator=(const ScriptTestRunner&) = delete;
		ScriptTestRunner(ScriptTestRunner&&) = delete;
		ScriptTestRunner& operator=(ScriptTestRunner&&) = delete;

		// Compiles `source` in the session VM under the name `chunkName`, reads the
		// declaration it returns and builds the coroutine for `testCase` -- empty for
		// the file's own `Run`, otherwise the named case of its `Tests` table. The
		// coroutine is resumed once here, which is §9.8.2 step 3's first frame, so a
		// driver that starts one has already run the test up to its first wait.
		//
		// Fails when the file does not compile or does not return the table §9.8.1
		// describes; that is the `Error` result, and no session is driven.
		[[nodiscard]] Result<void> Begin(std::string_view source, std::string_view chunkName, std::string_view testCase = {});

		// One frame, after the scene ran. Resumes the test coroutine once unless it
		// is waiting, acts on what it yielded, counts the frame and applies §9.8.2
		// step 5's rules. Does nothing once the test is over.
		void Step(Timestep ts);

		// True when the test decided its own outcome, whether it passed, failed or
		// ran out of frames. A runner that failed to `Begin` is finished too.
		[[nodiscard]] bool IsFinished() const;

		// The outcome. Meaningful once `IsFinished` is true, and while it is not, a
		// result with the frames and duration so far.
		[[nodiscard]] const ScriptTestResult& GetResult() const { return m_Result; }

	private:
		// What the test is holding off for, and how long. `Test` module markers only
		// (§9.6.20's six waits); anything else the coroutine yielded is a bare yield
		// and holds nothing.
		enum class Waiting : std::uint8_t
		{
			// Running: the coroutine is resumable on the next frame.
			None = 0,
			// `Test.WaitFrames` / `Test.PressKey` / `Test.PressAction`: `FramesLeft`
			// frames to go.
			Frames,
			// `Test.WaitSeconds`: `SecondsLeft` simulated seconds to go.
			Seconds,
			// `Test.WaitUntil`: the predicate runs every frame until it is truthy.
			Until,
			// `Test.PressKey` / `Test.PressAction` / `Test.MouseClick`: the schedule
			// of section 9.6.20's "down from the next frame, released, and then back".
			Press,
			MousePress,
		};

		// `Begin` without the finished-on-failure half of it.
		Result<void> StartTest(std::string_view source, std::string_view chunkName, std::string_view testCase);

		// §9.8.2 step 5, in the order the section lists them. The first rule that
		// fires decides the test and the rest are not looked at.
		void ApplyFailures();
		// Resumes the test coroutine and reads what it yielded. Returns false when
		// the coroutine ended, which is §9.8.2 step 4's pass unless a failure was
		// recorded first.
		bool ResumeTest();
		// Acts on what the coroutine yielded: `first` is the index of its first yielded
		// value on `thread`'s stack, which is where a wait's predicate sits.
		void ApplyWait(lua_State* thread, int first, const TestYield& yielded);
		// Advances the wait by one frame. Returns true while the test is still
		// holding off.
		bool AdvanceWait(Timestep ts);
		// `Test.WaitUntil`'s predicate, run on the session VM. Returns false both when
		// the predicate said no and when it raised, because a raise ends the wait.
		bool PredicateIsTruthy();
		void ReleasePredicate();
		// The press schedules of §9.6.20, injected rather than simulated so a test sees
		// the same `Input` a player's key would reach.
		static void InjectKey(KeyCode key, bool down);
		static void InjectMouse(float x, float y, MouseButton button, bool down);
		// Takes back the press the wait started: a key by hand, a mouse button by hand,
		// an action because `Input::InjectAction` releases it by itself.
		void ReleasePress();
		// `Test.Screenshot` requests since the last frame, taken here so the caller
		// has already rendered this frame.
		void DrainScreenshots();
		// The last 50 records of a test that did not pass, for the report.
		void CollectLog();
		void Finish(const ScriptTestResult::Outcome status, std::string message);
		// Fails the run through the `Test` module's own state, so the message and the
		// first-failure-wins rule of §9.8.2 step 5 live in one place.
		void Fail(const std::string& message);

		ScriptEngine* m_Engine;
		TestRun* m_Run;
		ScriptTestRunOptions m_Options;
		ScriptTestResult m_Result;

		// The test's coroutine, held as an index into the VM's registry rather than a
		// `sol::thread`: the state outlives the runner only as long as the session,
		// and an index cannot dangle with it. No reference when there is none, which
		// the constructor spells with Lua's own `LUA_NOREF` -- this header does not
		// include it.
		lua_State* m_State = nullptr;
		int m_ThreadRef;
		bool m_Finished = false;
		bool m_Beginned = false;

		Waiting m_Waiting = Waiting::None;
		std::int64_t m_FramesLeft = 0;
		double m_SecondsLeft = 0.0;
		// The frames a press schedule still has to run for, and whether the release
		// has gone out: section 9.6.20 wants the key down from the next frame for
		// `frames` frames, released for one the test can observe, and only then the
		// test resumed.
		std::int64_t m_PressFrames = 0;
		bool m_Released = false;
		// What was pressed, so the release can be the same key, button or position.
		bool m_IsAction = false;
		bool m_IsMouse = false;
		KeyCode m_Key = KeyCode::Space;
		MouseButton m_MouseButton = MouseButton::Left;
		float m_MouseX = 0.0f;
		float m_MouseY = 0.0f;
		std::string m_Action;
		// The frames `Test.WaitUntil` allows, which is not the run's own budget (§9.6.20
		// gives the predicate a timeout of its own, 600 frames by default).
		std::int64_t m_UntilTimeout = 600;
		// The `Test.WaitUntil` predicate, in the registry for the same reason as the
		// coroutine. No reference when it is not waiting on one.
		int m_PredicateRef;
		std::chrono::steady_clock::time_point m_StartedAt{};
		std::uint32_t m_StartErrorCount = 0;
		std::uint64_t m_StartSequence = 0;
	};
} // namespace Basalt::Scripting
