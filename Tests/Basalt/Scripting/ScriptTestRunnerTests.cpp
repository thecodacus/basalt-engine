// The script test runner, docs/design/09-Scripting.md section 9.8.
//
// What is proved here is the runner's own contract: what a declaration reads as
// (§9.8.1), and what §9.8.2 step 5 turns each kind of ending into. The waits are
// the part with arithmetic in them, so each of the six gets its frames counted
// rather than merely "it finished".

#include "Basalt/Scripting/ScriptTestRunner.h"

#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using Basalt::DirectoryEntry;
	using Basalt::FileSystem;
	using Basalt::InjectedEvent;
	using Basalt::Input;
	using Basalt::KeyCode;
	using Basalt::LogLevel;
	using Basalt::Scripting::ReadScriptTestFiles;
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptSessionSettings;
	using Basalt::Scripting::ScriptTestFile;
	using Basalt::Scripting::ScriptTestResult;
	using Basalt::Scripting::ScriptTestRunner;
	using Basalt::Scripting::ScriptTestRunOptions;

	// A session with a test run in it, the only thing a runner needs: the scene and
	// the rendering are the caller's, and §9.8.2 step 2 is a test of the session, not
	// of this file.
	struct Fixture
	{
		Basalt::Testing::TestEnvironment Environment;
		ScriptEngine Engine;
		std::filesystem::path Project;

		void Start(const bool testMode = true)
		{
			ScriptSessionSettings settings;
			settings.TestMode = testMode;
			const Basalt::Result<void> started = Engine.BeginSession(settings);
			REQUIRE_MESSAGE(started.IsOk(), "the session starts");

			// Injected input outlives a test otherwise, and the presses a wait injects
			// are exactly the sort that would show up in the next one.
			Input::ClearInjected();
		}

		// A project of this one's own, with the `Tests` directory section 9.8.1 names.
		void MakeProject()
		{
			Project = Environment.GetTempDirectory() / "Project";
			std::filesystem::create_directories(Project / "Tests");
		}

		void WriteTest(const std::string& name, const std::string& source)
		{
			const Basalt::Result<void> written = FileSystem::WriteText(Project / "Tests" / (name + ".test.lua"), source);
			REQUIRE_MESSAGE(written.IsOk(), "the test file is written");
		}
	};

	// One frame of the loop §9.8.2 step 3 describes: the input state is taken first,
	// as `Application::Frame` takes it before the layers update, so a press a wait
	// injected on an earlier frame is the one the test sees.
	void Step(ScriptTestRunner& runner, const float seconds = 1.0f / 60.0f)
	{
		Input::BeginFrame();
		runner.Step(Basalt::Timestep{ seconds });
	}

	std::string FirstError(const ScriptTestFile& file)
	{
		return file.Errors.empty() ? std::string{} : file.Errors.front().Message;
	}

	// The file of that name, or a failure that says which names there were. A case
	// asks for a file by name rather than by position: the sort is the reader's, and
	// the file system's directory order is not.
	const ScriptTestFile& Find(const std::vector<ScriptTestFile>& files, std::string_view name)
	{
		static const ScriptTestFile Missing{};
		for (const ScriptTestFile& file : files)
		{
			if (file.Name == name) return file;
		}
		INFO("found:");
		for (const ScriptTestFile& file : files)
			INFO(file.Name);
		return Missing;
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: test runner")
	{
		SUBCASE("a declaration reads without a session")
		{
			Fixture fixture;
			fixture.Start(false);
			fixture.MakeProject();
			fixture.WriteTest("Alpha",
				"return { Scene = 'Scenes/Main.scene', TimeoutFrames = 120, Deterministic = false, Tags = { 'Gameplay' }, "
				"Run = function() end }");
			fixture.WriteTest("Beta", "return { Scene = 'Scenes/Main.scene', Tests = { Two = function() end, One = function() end } }");
			// A file that is not a test is not a test, and a file with no name rule to
			// obey is not one either.
			fixture.WriteTest("Notes", "return { Scene = 'x', Run = function() end }");
			std::filesystem::rename(fixture.Project / "Tests" / "Notes.test.lua", fixture.Project / "Tests" / "Notes.lua");

			const std::vector<ScriptTestFile> files = ReadScriptTestFiles(fixture.Project);
			REQUIRE_MESSAGE(files.size() == 2, "the two *.test.lua files are found");
			const bool Sorted = files[0].Name == "Alpha" && files[1].Name == "Beta";
			CHECK_MESSAGE(Sorted, "and they come back sorted by name");

			CHECK(files[0].Path == "Tests/Alpha.test.lua");
			CHECK(files[0].Scene == "Scenes/Main.scene");
			CHECK(files[0].TimeoutFrames == 120);
			CHECK_FALSE(files[0].Deterministic);
			CHECK(files[0].Tags == std::vector<std::string>{ "Gameplay" });
			CHECK(files[0].IsValid());
			CHECK(files[0].TestNames() == std::vector<std::string>{ "Alpha" });

			// The section's default, which is what a file that says nothing gets.
			CHECK(files[1].TimeoutFrames == 3600);
			CHECK(files[1].Deterministic);
			const std::vector<std::string> BetaNames{ "Beta/One", "Beta/Two" };
			CHECK_MESSAGE(files[1].TestNames() == BetaNames, "and each case is a test of its own");
		}

		SUBCASE("a file that breaks the section's rules says why")
		{
			Fixture fixture;
			fixture.Start(false);
			fixture.MakeProject();
			fixture.WriteTest("NoScene", "return { Run = function() end }");
			fixture.WriteTest("BadScene", "return { Scene = 4, Run = function() end }");
			fixture.WriteTest("Both", "return { Scene = 'x', Run = function() end, Tests = { A = function() end } }");
			fixture.WriteTest("Neither", "return { Scene = 'x' }");
			fixture.WriteTest("RunValue", "return { Scene = 'x', Run = 5 }");
			fixture.WriteTest("CaseValue", "return { Scene = 'x', Tests = { A = 5 } }");
			fixture.WriteTest("Timeout", "return { Scene = 'x', TimeoutFrames = 0, Run = function() end }");
			fixture.WriteTest("Broken", "return { Scene = 'x', Run = function() end");

			const std::vector<ScriptTestFile> files = ReadScriptTestFiles(fixture.Project);
			const bool AllListed = files.size() == 8;
			CHECK_MESSAGE(AllListed, "every file is listed, valid or not");

			// The section's rules, in the order it states them, one reason per file.
			CHECK_MESSAGE(FirstError(Find(files, "NoScene")) == "the test file must declare a Scene", "no Scene at all");
			CHECK_MESSAGE(FirstError(Find(files, "BadScene")) == "the test file's Scene must be a string", "a Scene that is not a string");
			CHECK_MESSAGE(FirstError(Find(files, "Both")) == "the test file must define exactly one of Run or Tests", "both of them");
			CHECK_MESSAGE(FirstError(Find(files, "Neither")) == "the test file must define exactly one of Run or Tests", "neither of them");
			CHECK_MESSAGE(FirstError(Find(files, "RunValue")) == "the test file's Run must be a function", "a Run that is not a function");
			CHECK_MESSAGE(
				FirstError(Find(files, "CaseValue")) == "the test file's Tests.A must be a function", "a case that is not a function");
			CHECK(Find(files, "CaseValue").Cases.empty());
			CHECK_MESSAGE(FirstError(Find(files, "Timeout")) == "the test file's TimeoutFrames must be an integer in [1, 1000000]",
				"a timeout out of range");

			// A file that does not parse is still a test: it is an `Error` result and not
			// a hole in the listing (11-AgentControl.md section 11.4.19).
			const ScriptTestFile& broken = Find(files, "Broken");
			CHECK_FALSE(broken.IsValid());
			CHECK_FALSE(broken.Errors.empty());
			const std::vector<std::string> BrokenNames{ "Broken" };
			CHECK_MESSAGE(broken.TestNames() == BrokenNames, "and it still names itself");
		}

		SUBCASE("a project with no tests has none")
		{
			Fixture fixture;
			fixture.Start(false);
			CHECK(ReadScriptTestFiles(fixture.Environment.GetTempDirectory()).empty());
		}

		SUBCASE("a test that returns passes")
		{
			Fixture fixture;
			fixture.Start();
			ScriptTestRunOptions options;
			options.Name = "Passing";
			options.Path = "Tests/Passing.test.lua";
			ScriptTestRunner runner(fixture.Engine, options);

			const Basalt::Result<void> begun =
				runner.Begin("return { Scene = 'Scenes/Main.scene', Run = function() Test.Log('hello') end }", "@test");
			REQUIRE_MESSAGE(begun.IsOk(), "the file starts");
			// §9.8.2 step 4: the function returned, so the test is over on its first
			// frame -- which is the frame `Begin` resumed it on.
			CHECK_MESSAGE(runner.IsFinished(), "the test is finished");
			CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Passed);
			CHECK(runner.GetResult().Frames == 1);
			CHECK(runner.GetResult().Message.empty());
			CHECK(fixture.Engine.GetTestRun().Logs.size() == 1);

			// A runner that is finished does not keep stepping.
			runner.Step(Basalt::Timestep{ 1.0f / 60.0f });
			CHECK(runner.GetResult().Frames == 1);
		}

		SUBCASE("the first failure is the one kept")
		{
			Fixture fixture;
			fixture.Start();

			ScriptTestRunOptions options;
			options.Name = "Failing";
			ScriptTestRunner runner(fixture.Engine, options);
			REQUIRE(runner.Begin("return { Scene = 'x', Run = function() Test.Assert(1 == 2, 'the world is wrong') end }", "@test").IsOk());
			CHECK(runner.IsFinished());
			CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Failed);
			CHECK_MESSAGE(runner.GetResult().Message == "the world is wrong", "the assertion's message");

			ScriptTestRunner raised(fixture.Engine, options);
			REQUIRE(raised.Begin("return { Scene = 'x', Run = function() error('boom') end }", "@test").IsOk());
			CHECK(raised.GetResult().Status == ScriptTestResult::Outcome::Failed);
			CHECK_MESSAGE(raised.GetResult().Message.find("boom") != std::string::npos, "the raise's own message");
			CHECK_FALSE(raised.GetResult().TimedOut);
		}

		SUBCASE("an engine error during the frame fails the test")
		{
			Fixture fixture;
			fixture.Start();
			// Section 9.8.2 step 5 fails a test on any Error record of the run, and a
			// Vulkan validation error arrives as one like any other. The environment
			// expects it so the case as a whole stays green.
			fixture.Environment.ExpectLogError("Runner", "the renderer said no");

			ScriptTestRunOptions options;
			options.Name = "Logged";
			ScriptTestRunner runner(fixture.Engine, options);
			REQUIRE(runner.Begin("return { Scene = 'x', Run = function() Test.WaitFrames(4) end }", "@test").IsOk());
			CHECK_FALSE(runner.IsFinished());

			// The record lands between two frames, which is where a subsystem reports
			// during a play session.
			Basalt::Log::Write(LogLevel::Error, "Runner", "the renderer said no");
			Step(runner);
			CHECK(runner.IsFinished());
			CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Failed);
			CHECK_MESSAGE(runner.GetResult().Message == "the renderer said no", "the record's message");
			// And the report carries what the game was doing, not only that it failed.
			CHECK_FALSE(runner.GetResult().Log.empty());
		}

		SUBCASE("frames run out")
		{
			Fixture fixture;
			fixture.Start();
			ScriptTestRunOptions options;
			options.Name = "Slow";
			options.TimeoutFrames = 3;
			ScriptTestRunner runner(fixture.Engine, options);
			REQUIRE(runner.Begin("return { Scene = 'x', Run = function() Test.WaitFrames(100) end }", "@test").IsOk());
			CHECK_FALSE(runner.IsFinished());
			for (int frame = 0; frame < 3; ++frame)
				Step(runner);
			CHECK_MESSAGE(runner.IsFinished(), "the run's own budget ends it");
			CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Failed);
			CHECK_MESSAGE(runner.GetResult().Message == "timed out after 3 frames", "the message names the budget");
			CHECK(runner.GetResult().Frames == 3);
			// 13-Testing.md section 13.4.4 prints a run that used its frames on its own
			// line, so the result says which of the two failures it is.
			CHECK(runner.GetResult().TimedOut);
		}

		SUBCASE("each wait costs the frames section 9.6.20 gives it")
		{
			SUBCASE("WaitFrames")
			{
				Fixture fixture;
				fixture.Start();
				ScriptTestRunner runner(fixture.Engine, ScriptTestRunOptions{});
				REQUIRE(runner.Begin("return { Scene = 'x', Run = function() Test.WaitFrames(3) return 'back' end }", "@test").IsOk());
				CHECK_FALSE(runner.IsFinished());
				Step(runner);
				CHECK_FALSE(runner.IsFinished());
				Step(runner);
				CHECK_FALSE(runner.IsFinished());
				// Three frames later the coroutine resumes on the frame that ends the
				// third, so the wait has cost exactly three.
				Step(runner);
				CHECK_MESSAGE(runner.IsFinished(), "the wait is over");
				CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Passed);
				CHECK(runner.GetResult().Frames == 4);
			}

			SUBCASE("WaitSeconds counts simulated seconds")
			{
				Fixture fixture;
				fixture.Start();
				ScriptTestRunner runner(fixture.Engine, ScriptTestRunOptions{});
				REQUIRE(runner.Begin("return { Scene = 'x', Run = function() Test.WaitSeconds(1.5) end }", "@test").IsOk());
				Step(runner, 0.5f);
				CHECK_FALSE(runner.IsFinished());
				Step(runner, 0.5f);
				CHECK_FALSE(runner.IsFinished());
				Step(runner, 0.5f);
				CHECK_MESSAGE(runner.IsFinished(), "1.5 seconds of simulated time");
			}

			SUBCASE("WaitUntil calls the predicate every frame")
			{
				Fixture fixture;
				fixture.Start();
				ScriptTestRunner runner(fixture.Engine, ScriptTestRunOptions{});
				// The predicate reads the input state, which is what a game test waits for
				// and what the C++ side of this case can change between frames.
				REQUIRE(
					runner
						.Begin(
							"return { Scene = 'x', Run = function() Test.WaitUntil(function() return Input.IsKeyDown('Space') end, 10) end }",
							"@test")
						.IsOk());
				CHECK_FALSE(runner.IsFinished());
				Step(runner);
				CHECK_FALSE(runner.IsFinished());

				InjectedEvent press;
				press.Type = InjectedEvent::Kind::KeyDown;
				press.Key = KeyCode::Space;
				Input::Inject(press);
				Step(runner);
				CHECK_MESSAGE(runner.IsFinished(), "the predicate came true");
				CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Passed);
			}

			SUBCASE("WaitUntil gives up")
			{
				Fixture fixture;
				fixture.Start();
				ScriptTestRunner runner(fixture.Engine, ScriptTestRunOptions{});
				REQUIRE(runner.Begin("return { Scene = 'x', Run = function() Test.WaitUntil(function() return false end, 4) end }", "@test")
							.IsOk());
				for (int frame = 0; frame < 5 && !runner.IsFinished(); ++frame)
					Step(runner);
				CHECK_MESSAGE(runner.IsFinished(), "the predicate's own timeout ends it");
				CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Failed);
				CHECK_MESSAGE(runner.GetResult().Message == "Test.WaitUntil: timed out after 4 frames", "which it names");
			}

			SUBCASE("PressKey holds the key and comes back after the release")
			{
				Fixture fixture;
				fixture.Start();
				ScriptTestRunner runner(fixture.Engine, ScriptTestRunOptions{});
				REQUIRE(runner
							.Begin("return { Scene = 'x', Run = function() Test.PressKey('Space', 1) "
								   "Test.Assert(Input.IsKeyReleased('Space')) end }",
								"@test")
							.IsOk());
				// The press is injected on the frame the wait yielded, and takes
				// effect from the next one: one frame down, then the release.
				Step(runner);
				CHECK_MESSAGE(Input::IsKeyDown(KeyCode::Space), "the key is down on the first frame");
				CHECK_FALSE(runner.IsFinished());
				Step(runner);
				CHECK_MESSAGE(Input::IsKeyReleased(KeyCode::Space), "and released on the second");
				CHECK_MESSAGE(runner.IsFinished(), "the test resumes after the release");
				CHECK(runner.GetResult().Status == ScriptTestResult::Outcome::Passed);
			}

			SUBCASE("Screenshot is handed to the caller")
			{
				Fixture fixture;
				fixture.Start();
				std::vector<std::string> captured;
				ScriptTestRunOptions options;
				options.CaptureScreenshot = [&captured](const std::string& name) { captured.push_back(name); };
				ScriptTestRunner runner(fixture.Engine, options);
				REQUIRE(runner
							.Begin("return { Scene = 'x', Run = function() Test.Screenshot('begin') "
								   "Test.WaitFrames(1) Test.Screenshot('end') end }",
								"@test")
							.IsOk());
				CHECK_FALSE(runner.IsFinished());
				const std::vector<std::string> First{ "begin" };
				CHECK_MESSAGE(captured == First, "the picture is taken at the end of that frame");
				Step(runner);
				CHECK_MESSAGE(runner.IsFinished(), "the second screenshot is asked for on the last frame");
				const std::vector<std::string> Both{ "begin", "end" };
				CHECK_MESSAGE(captured == Both, "in the order they were asked for");
				const std::vector<std::string> Recorded{ "begin", "end" };
				CHECK_MESSAGE(runner.GetResult().Screenshots == Recorded, "and the result names them");
			}
		}

		SUBCASE("a file with cases runs one case per runner")
		{
			Fixture fixture;
			fixture.Start();
			const std::string source = "return { Scene = 'x', Tests = { Alpha = function() end, Beta = function() "
									   "Test.Fail('beta') end } }";

			ScriptTestRunOptions options;
			options.Name = "Cases/Alpha";
			options.Path = "Tests/Cases.test.lua";
			ScriptTestRunner alpha(fixture.Engine, options);
			REQUIRE(alpha.Begin(source, "@test", "Alpha").IsOk());
			CHECK(alpha.GetResult().Status == ScriptTestResult::Outcome::Passed);

			ScriptTestRunOptions betaOptions;
			betaOptions.Name = "Cases/Beta";
			betaOptions.Path = "Tests/Cases.test.lua";
			ScriptTestRunner beta(fixture.Engine, betaOptions);
			REQUIRE(beta.Begin(source, "@test", "Beta").IsOk());
			CHECK(beta.GetResult().Status == ScriptTestResult::Outcome::Failed);
			CHECK(beta.GetResult().Message == "beta");

			ScriptTestRunner missing(fixture.Engine, ScriptTestRunOptions{});
			const Basalt::Result<void> begun = missing.Begin(source, "@test", "Gamma");
			CHECK(begun.IsError());
			CHECK_MESSAGE(missing.IsFinished(), "a runner that could not start is finished");
		}

		SUBCASE("a file that does not declare a run is an error result")
		{
			Fixture fixture;
			fixture.Start();
			ScriptTestRunner runner(fixture.Engine, ScriptTestRunOptions{});
			const Basalt::Result<void> begun = runner.Begin("return { Scene = 'x' }", "@test");
			CHECK(begun.IsError());
			CHECK_MESSAGE(runner.IsFinished(), "and the runner has nothing to drive");
		}
	}
}
