// The script test runner: docs/design/09-Scripting.md section 9.8.
//
// Two things happen here. A declaration is read out of a `*.test.lua` file without
// a session (§9.8.1), through the scratch state the importer already uses; and one
// test is driven to a result inside a session that is already running its scene
// (§9.8.2). Everything else a run needs -- which files there are, the scene each
// one loads, the report, the screenshots -- belongs to whoever asked for it.

#include "Basalt/Scripting/ScriptTestRunner.h"

#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptScratch.h"
#include "Basalt/Scripting/ScriptVM.h"

#include <lauxlib.h>
#include <lua.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <regex>

namespace Basalt::Scripting
{
	namespace
	{
		// §9.8.1's rules, in the order they are checked. The wording is the report's:
		// a test that does not parse is an `Error` result with the reason and nothing
		// else to read (11-AgentControl.md section 11.4.19).
		constexpr std::string_view ReasonNotATable = "the test file must return a table";
		constexpr std::string_view ReasonNoScene = "the test file must declare a Scene";
		constexpr std::string_view ReasonSceneNotAString = "the test file's Scene must be a string";
		constexpr std::string_view ReasonNotExactlyOne = "the test file must define exactly one of Run or Tests";
		constexpr std::string_view ReasonRunNotAFunction = "the test file's Run must be a function";
		constexpr std::string_view ReasonTestsNotATable = "the test file's Tests must be a table of functions";

		// `*.test.lua`, the extension of section 9.8.1.
		constexpr std::string_view TestExtension = ".test.lua";

		// One reason of §9.8.1, for a result's `Errors`.
		ScriptError Reason(std::string message)
		{
			return ScriptError{ 0, std::move(message) };
		}

		std::string ReadString(lua_State* state, int index)
		{
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			return text != nullptr ? std::string(text, length) : std::string{};
		}

		// The section's "at least one" for a frame count a script may omit: a wait of
		// zero frames would resume the test in the frame that started it, which is
		// what a bare yield does, and the section gives the waits n >= 1.
		std::int64_t AtLeastOne(std::int64_t value)
		{
			return value < 1 ? 1 : value;
		}
	} // namespace

	std::vector<std::string> ScriptTestFile::TestNames() const
	{
		std::vector<std::string> names;
		if (Cases.empty())
		{
			names.push_back(Name);
			return names;
		}
		for (const std::string& testCase : Cases)
		{
			names.push_back(Name + "/" + testCase);
		}
		return names;
	}

	std::vector<ScriptTestFile> ReadScriptTestFiles(const std::filesystem::path& projectDirectory)
	{
		// A project need not have tests, and a `Tests` directory that cannot be read
		// is the same as one that is not there: the caller reports "no test matched".
		const std::filesystem::path directory = projectDirectory / "Tests";
		const Result<std::vector<DirectoryEntry>> listing = FileSystem::ListDirectory(directory, false);
		if (listing.IsError()) return {};

		std::vector<ScriptTestFile> files;
		for (const DirectoryEntry& entry : listing.GetValue())
		{
			if (entry.IsDirectory) continue;
			const std::string name = FileSystem::ToUtf8(entry.Path.filename());
			if (name.size() <= TestExtension.size() || !std::equal(TestExtension.rbegin(), TestExtension.rend(), name.rbegin()))
			{
				continue;
			}

			ScriptTestFile file;
			file.Name = name.substr(0, name.size() - TestExtension.size());
			// Reported the way section 11.4.19 asks for it: project-relative.
			file.Path = "Tests/" + name;

			const Result<std::string> source = FileSystem::ReadText(entry.Path);
			if (source.IsError())
			{
				file.Errors.push_back(Reason(source.GetError().Message));
				files.push_back(std::move(file));
				continue;
			}

			ScratchState scratch;
			const ScratchResult parsed = scratch.Evaluate(source.GetValue(), "=@" + file.Path);
			for (const ScriptError& error : parsed.Errors)
				file.Errors.push_back(error);
			if (!parsed.IsTable)
			{
				file.Errors.push_back(Reason(std::string{ ReasonNotATable }));
				files.push_back(std::move(file));
				continue;
			}

			const Json::Document& declaration = parsed.Returned;
			if (!declaration.contains("Scene"))
			{
				file.Errors.push_back(Reason(std::string{ ReasonNoScene }));
			}
			else if (!declaration["Scene"].is_string())
			{
				file.Errors.push_back(Reason(std::string{ ReasonSceneNotAString }));
			}
			else
			{
				file.Scene = declaration["Scene"].get<std::string>();
			}

			const bool hasRun = declaration.contains("Run");
			const bool hasTests = declaration.contains("Tests");
			if (hasRun != hasTests)
			{
				// A function has no JSON form, so it arrives as null under the key
				// that holds it: present and null is a function, present and anything
				// else is the wrong type.
				if (hasRun)
				{
					if (!declaration["Run"].is_null()) file.Errors.push_back(Reason(std::string{ ReasonRunNotAFunction }));
				}
				else if (!declaration["Tests"].is_object())
				{
					file.Errors.push_back(Reason(std::string{ ReasonTestsNotATable }));
				}
				else
				{
					for (const auto& testCase : declaration["Tests"].items())
					{
						if (testCase.value().is_null())
						{
							file.Cases.push_back(testCase.key());
						}
						else
						{
							file.Errors.push_back(Reason("the test file's Tests." + testCase.key() + " must be a function"));
						}
					}
					std::sort(file.Cases.begin(), file.Cases.end());
				}
			}
			else
			{
				file.Errors.push_back(Reason(std::string{ ReasonNotExactlyOne }));
			}

			if (const auto timeout = declaration.find("TimeoutFrames"); timeout != declaration.end())
			{
				const bool whole =
					timeout->is_number_integer() && timeout->get<std::int64_t>() >= 1 && timeout->get<std::int64_t>() <= 1000000;
				if (!whole)
				{
					file.Errors.push_back(Reason("the test file's TimeoutFrames must be an integer in [1, 1000000]"));
				}
				else
				{
					file.TimeoutFrames = timeout->get<std::int64_t>();
				}
			}
			if (const auto deterministic = declaration.find("Deterministic"); deterministic != declaration.end())
			{
				if (!deterministic->is_boolean())
				{
					file.Errors.push_back(Reason("the test file's Deterministic must be a boolean"));
				}
				else
				{
					file.Deterministic = deterministic->get<bool>();
				}
			}
			if (const auto tags = declaration.find("Tags"); tags != declaration.end())
			{
				if (!tags->is_array())
				{
					file.Errors.push_back(Reason("the test file's Tags must be an array of strings"));
				}
				else
				{
					for (const Json::Document& tag : *tags)
					{
						if (!tag.is_string())
						{
							file.Errors.push_back(Reason("the test file's Tags must be an array of strings"));
							break;
						}
						file.Tags.push_back(tag.get<std::string>());
					}
				}
			}

			files.push_back(std::move(file));
		}

		// `test.list` reports them sorted by name, so the runner reads them sorted
		// rather than in directory order, which is the file system's to choose.
		std::sort(
			files.begin(), files.end(), [](const ScriptTestFile& left, const ScriptTestFile& right) { return left.Name < right.Name; });
		return files;
	}

	ScriptTestRunner::ScriptTestRunner(ScriptEngine& engine, const ScriptTestRunOptions& options)
		: m_Engine(&engine),
		  m_Run(nullptr),
		  m_Options(options),
		  // Both are registry references and neither is taken until Begin takes one.
		  m_ThreadRef(LUA_NOREF),
		  m_PredicateRef(LUA_NOREF)
	{
		m_Result.Name = options.Name;
		m_Result.Path = options.Path;
	}

	ScriptTestRunner::~ScriptTestRunner()
	{
		if (m_State == nullptr) return;
		if (m_ThreadRef != LUA_NOREF) luaL_unref(m_State, LUA_REGISTRYINDEX, m_ThreadRef);
		if (m_PredicateRef != LUA_NOREF) luaL_unref(m_State, LUA_REGISTRYINDEX, m_PredicateRef);
	}

	Result<void> ScriptTestRunner::Begin(std::string_view source, std::string_view chunkName, std::string_view testCase)
	{
		const Result<void> begun = StartTest(source, chunkName, testCase);
		// A file that does not compile or does not declare what §9.8.1 asks for has no
		// test to drive: the caller reads the error as its `Error` result and the
		// runner is over, `Step` on it doing nothing.
		if (begun.IsError()) m_Finished = true;
		return begun;
	}

	Result<void> ScriptTestRunner::StartTest(std::string_view source, std::string_view chunkName, std::string_view testCase)
	{
		m_State = m_Engine->GetState();
		if (m_State == nullptr) return MakeError(ErrorCode::InvalidState, "a test run needs a session");
		m_Run = &m_Engine->GetTestRun();
		// One runner is one test, so the run it writes to starts empty. The session
		// reset it when it began, but a driver that runs several tests in one session
		// -- which §9.8.1 does not do, and which would otherwise hand the second test
		// the first one's failure -- has to be able to rely on that too.
		*m_Run = TestRun{};

		// Section 9.8.2 step 5's rules are measured from here: the errors and the log
		// records that belong to the scene's start are not the test's to answer for.
		m_Beginned = true;
		m_Result.Status = ScriptTestResult::Outcome::Passed;
		// The resume below is the test's first frame (section 9.8.2 step 3).
		m_Result.Frames = 1;
		m_Result.Screenshots.clear();
		m_Result.Log.clear();
		m_StartErrorCount = m_Engine->GetErrorCount();
		m_StartSequence = Log::GetLatestSequence();
		m_StartedAt = std::chrono::steady_clock::now();
		m_ThreadRef = LUA_NOREF;
		m_PredicateRef = LUA_NOREF;

		const std::string chunk = chunkName.empty() ? ("=@" + m_Result.Path) : std::string{ chunkName };
		if (luaL_loadbuffer(m_State, source.data(), source.size(), chunk.c_str()) != LUA_OK)
		{
			const std::string message = ReadString(m_State, -1);
			lua_pop(m_State, 1);
			return MakeError(ErrorCode::ValidationFailed, "{}", message);
		}
		if (lua_pcall(m_State, 0, 1, 0) != LUA_OK)
		{
			const std::string message = ReadString(m_State, -1);
			lua_pop(m_State, 1);
			return MakeError(ErrorCode::ValidationFailed, "{}", message);
		}

		// The declaration is on the stack and what the runner drives out of it is one
		// function: the file's `Run`, or the named case of its `Tests` table.
		if (testCase.empty())
		{
			lua_getfield(m_State, -1, "Run");
			if (!lua_isfunction(m_State, -1))
			{
				lua_pop(m_State, 2);
				return MakeError(ErrorCode::ValidationFailed, "{}", ReasonRunNotAFunction);
			}
		}
		else
		{
			lua_getfield(m_State, -1, "Tests");
			if (!lua_istable(m_State, -1))
			{
				lua_pop(m_State, 2);
				return MakeError(ErrorCode::ValidationFailed, "the test file has no Tests table");
			}
			const int table = lua_absindex(m_State, -1);
			lua_getfield(m_State, table, std::string{ testCase }.c_str());
			if (!lua_isfunction(m_State, -1))
			{
				lua_pop(m_State, 3);
				return MakeError(ErrorCode::ValidationFailed, "the test file has no case '{}'", testCase);
			}
			lua_remove(m_State, -2);
		}
		lua_remove(m_State, -2); // the declaration; the function stays on top

		// Section 9.8.2 step 3 drives the test as a coroutine, so a wait is a yield
		// and the code after one runs on a later frame. `coroutine.create` is the
		// sandbox's own, so the run keeps the session's watchdog and memory limit.
		lua_getglobal(m_State, "coroutine");
		lua_getfield(m_State, -1, "create");
		lua_remove(m_State, -2);
		lua_pushvalue(m_State, -2);
		if (lua_pcall(m_State, 1, 1, 0) != LUA_OK)
		{
			const std::string message = ReadString(m_State, -1);
			lua_pop(m_State, 1);
			return MakeError(ErrorCode::ValidationFailed, "the test's function could not be started: {}", message);
		}
		m_ThreadRef = luaL_ref(m_State, LUA_REGISTRYINDEX);
		lua_pop(m_State, 1); // the function itself, which the coroutine holds now

		ResumeTest();
		// The first frame is a frame like any other: a `Test.Screenshot` asked for in
		// the function's first lines, or an error the scene start left behind, is
		// answered for here rather than on the next `Step`.
		ApplyFailures();
		DrainScreenshots();
		return {};
	}

	void ScriptTestRunner::Step(Timestep ts)
	{
		if (m_Finished) return;
		++m_Result.Frames;

		// Section 9.8.2 step 5's last rule, before anything else runs: a test that has
		// used its frames does not get another.
		if (m_Result.Frames >= m_Options.TimeoutFrames)
		{
			Fail(fmt::format("timed out after {} frames", m_Options.TimeoutFrames));
			m_Result.TimedOut = true;
			return;
		}

		const bool stillWaiting = m_Waiting != Waiting::None && AdvanceWait(ts);
		if (!stillWaiting && !m_Finished) ResumeTest();
		ApplyFailures();
		DrainScreenshots();
	}

	bool ScriptTestRunner::IsFinished() const
	{
		return m_Finished || !m_Beginned;
	}

	void ScriptTestRunner::ApplyFailures()
	{
		// Section 9.8.2 step 5, in the section's order. The `Test` module's own verdict
		// comes first, because a failed assertion both records itself and raises, and
		// the raise is not a second failure.
		if (m_Run->Status == TestStatus::Passed)
		{
			Finish(ScriptTestResult::Outcome::Passed, std::string{});
			return;
		}
		if (m_Run->Status == TestStatus::Failed)
		{
			Finish(ScriptTestResult::Outcome::Failed, m_Run->Message);
			return;
		}

		// "Any script error in any instance": the count is the engine's and the record
		// it produced carries the message and the place. A Vulkan validation error is
		// an Error record like any other, which is why this is a query and not a hook.
		// A record the case declared with `Test.ExpectLogError` is not one of them; the
		// first declaration that has not reached its count claims it, as the C++
		// harness claims one (13-Testing.md section 13.2.1 check 1).
		const LogQueryResult records = Log::Query(m_StartSequence, LogLevel::Error, 50);
		for (const LogRecord& record : records.Records)
		{
			const std::string combined = std::string{ record.Tag } + ": " + record.Message;
			bool expected = false;
			for (ExpectedLogError& declaration : m_Run->ExpectedErrors)
			{
				if (declaration.Matched >= declaration.Count) continue;
				if (!std::regex_search(combined, declaration.Regex)) continue;
				++declaration.Matched;
				expected = true;
				break;
			}
			if (expected) continue;
			m_Result.File = record.File;
			m_Result.Line = record.Line;
			Fail(record.Message);
			return;
		}
		// A declaration that never saw its records is a failure of its own: the case
		// asked for an error that never came, which is the same lie in the other
		// direction.
		for (const ExpectedLogError& declaration : m_Run->ExpectedErrors)
		{
			if (declaration.Matched >= declaration.Count) continue;
			Fail(
				fmt::format("expected {} error log(s) matching /{}/, saw {}", declaration.Count, declaration.Pattern, declaration.Matched));
			return;
		}

		if (m_Engine->GetErrorCount() != m_StartErrorCount) Fail("a script error was logged with no record");
	}

	bool ScriptTestRunner::ResumeTest()
	{
		if (m_Finished) return false;
		if (m_ThreadRef == LUA_NOREF)
		{
			m_Finished = true;
			return false;
		}

		lua_rawgeti(m_State, LUA_REGISTRYINDEX, m_ThreadRef);
		lua_State* const thread = lua_tothread(m_State, -1);
		if (thread == nullptr)
		{
			lua_pop(m_State, 1);
			Fail("the test's function ended its coroutine");
			return false;
		}

		int returns = 0;
		int status = LUA_OK;
		{
			// A resume is a call into the script, so it carries the watchdog budget
			// like every other call of the session (section 9.3.3).
			const ScriptCallScope callScope(m_Options.TimeBudget);
			status = lua_resume(thread, m_State, 0, &returns);
		}
		const int first = lua_gettop(thread) - returns + 1;
		lua_pop(m_State, 1); // the thread; the runner holds it by reference

		if (status == LUA_YIELD)
		{
			ApplyWait(thread, first, ClassifyTestYield(thread, first, returns));
			return true;
		}
		if (status == LUA_OK)
		{
			// Section 9.8.2 step 4: the function returned, so the test passed unless
			// something else had already decided otherwise.
			Finish(ScriptTestResult::Outcome::Passed, std::string{});
			return false;
		}

		const std::string message = ReadString(thread, -1);
		Fail(message.empty() ? std::string{ "the test's function raised with no message" } : message);
		return false;
	}

	void ScriptTestRunner::ApplyWait(lua_State* thread, const int first, const TestYield& yielded)
	{
		m_Waiting = Waiting::None;
		m_FramesLeft = 0;
		m_SecondsLeft = 0.0;
		m_Released = false;

		switch (yielded.Kind)
		{
			case TestWait::None:
				// A bare `coroutine.yield`: the test is resumed on the next frame.
				break;
			case TestWait::Frames:
				m_Waiting = Waiting::Frames;
				m_FramesLeft = AtLeastOne(yielded.Frames);
				break;
			case TestWait::Seconds:
				m_Waiting = Waiting::Seconds;
				m_SecondsLeft = yielded.Seconds;
				break;
			case TestWait::Until:
				// The predicate is the value beside the marker. It moves to a
				// reference of the runner's own rather than being read off the
				// suspended thread every frame, because a resume leaves whatever it
				// likes on that stack.
				m_Waiting = Waiting::Until;
				m_UntilTimeout = AtLeastOne(yielded.TimeoutFrames);
				m_FramesLeft = m_UntilTimeout;
				lua_pushvalue(thread, first + 1);
				lua_xmove(thread, m_State, 1);
				m_PredicateRef = luaL_ref(m_State, LUA_REGISTRYINDEX);
				break;
			case TestWait::KeyPress:
				m_Waiting = Waiting::Press;
				m_PressFrames = AtLeastOne(yielded.Frames);
				m_IsAction = false;
				m_IsMouse = false;
				m_Key = yielded.Key;
				InjectKey(yielded.Key, true);
				break;
			case TestWait::ActionPress:
				m_Waiting = Waiting::Press;
				m_PressFrames = AtLeastOne(yielded.Frames);
				m_IsAction = true;
				m_IsMouse = false;
				m_Action = yielded.Action;
				// The action releases itself: `Input::InjectAction` holds it for the
				// frames it is given and lets go afterwards (section 9.6.20).
				Input::InjectAction(m_Action, 1.0f, static_cast<std::uint32_t>(m_PressFrames));
				break;
			case TestWait::MouseClick:
				m_Waiting = Waiting::MousePress;
				m_PressFrames = 1;
				m_IsAction = false;
				m_IsMouse = true;
				m_MouseButton = yielded.Button;
				m_MouseX = yielded.X;
				m_MouseY = yielded.Y;
				InjectMouse(yielded.X, yielded.Y, yielded.Button, true);
				break;
		}
	}

	bool ScriptTestRunner::AdvanceWait(Timestep ts)
	{
		switch (m_Waiting)
		{
			case Waiting::None:
				return false;
			case Waiting::Frames:
				if (--m_FramesLeft > 0) return true;
				m_Waiting = Waiting::None;
				return false;
			case Waiting::Seconds:
				m_SecondsLeft -= static_cast<double>(ts.GetSeconds());
				if (m_SecondsLeft > 0.0) return true;
				m_Waiting = Waiting::None;
				return false;
			case Waiting::Until:
			{
				// The predicate is called every frame the wait lasts, which is what
				// makes "when the score is 3" a test and not a race.
				if (PredicateIsTruthy())
				{
					ReleasePredicate();
					m_Waiting = Waiting::None;
					return false;
				}
				if (--m_FramesLeft > 0) return true;
				ReleasePredicate();
				Fail(fmt::format("Test.WaitUntil: timed out after {} frames", m_UntilTimeout));
				return false;
			}
			case Waiting::Press:
			case Waiting::MousePress:
			{
				// Section 9.6.20's schedule: the press is down from the next frame,
				// held for the frames asked for, released for one frame the test can
				// observe, and only then is the test resumed.
				if (m_Released)
				{
					m_Waiting = Waiting::None;
					return false;
				}
				if (--m_PressFrames > 0) return true;
				ReleasePress();
				m_Released = true;
				return true;
			}
		}
		return false;
	}

	bool ScriptTestRunner::PredicateIsTruthy()
	{
		if (m_PredicateRef == LUA_NOREF) return true;
		lua_rawgeti(m_State, LUA_REGISTRYINDEX, m_PredicateRef);
		const ScriptCallScope callScope(m_Options.TimeBudget);
		if (lua_pcall(m_State, 0, 1, 0) != LUA_OK)
		{
			// A predicate that raises is a script error in the test, and the raise
			// carries where it happened.
			const std::string message = ReadString(m_State, -1);
			lua_pop(m_State, 1);
			Fail(fmt::format("Test.WaitUntil: {}", message));
			return false;
		}
		const bool truthy = lua_toboolean(m_State, -1) != 0;
		lua_pop(m_State, 1);
		return truthy;
	}

	void ScriptTestRunner::ReleasePredicate()
	{
		if (m_State == nullptr || m_PredicateRef == LUA_NOREF) return;
		luaL_unref(m_State, LUA_REGISTRYINDEX, m_PredicateRef);
		m_PredicateRef = LUA_NOREF;
	}

	void ScriptTestRunner::InjectKey(const KeyCode key, const bool down)
	{
		InjectedEvent event;
		event.Type = down ? InjectedEvent::Kind::KeyDown : InjectedEvent::Kind::KeyUp;
		event.Key = key;
		Input::Inject(event);
	}

	void ScriptTestRunner::InjectMouse(const float x, const float y, const MouseButton button, const bool down)
	{
		InjectedEvent move;
		move.Type = InjectedEvent::Kind::MouseMove;
		move.Vector = { x, y };
		Input::Inject(move);

		InjectedEvent press;
		press.Type = down ? InjectedEvent::Kind::MouseDown : InjectedEvent::Kind::MouseUp;
		press.Mouse = button;
		press.Vector = { x, y };
		Input::Inject(press);
	}

	void ScriptTestRunner::ReleasePress()
	{
		if (m_IsMouse)
		{
			InjectMouse(m_MouseX, m_MouseY, m_MouseButton, false);
			return;
		}
		// An action releases itself, so a key press is the only thing left to take
		// back by hand.
		if (!m_IsAction) InjectKey(m_Key, false);
	}

	void ScriptTestRunner::DrainScreenshots()
	{
		if (m_Run == nullptr || m_Run->Screenshots.empty()) return;
		for (const std::string& name : m_Run->Screenshots)
		{
			m_Result.Screenshots.push_back(name);
			if (m_Options.CaptureScreenshot) m_Options.CaptureScreenshot(name);
		}
		m_Run->Screenshots.clear();
	}

	void ScriptTestRunner::CollectLog()
	{
		// The last 50 records of the run, whatever their level: a failure that says
		// nothing about what the game was doing is not much of a report.
		const LogQueryResult records = Log::Query(m_StartSequence, LogLevel::Info, 1000);
		const std::size_t first = records.Records.size() > 50 ? records.Records.size() - 50 : 0;
		for (std::size_t index = first; index < records.Records.size(); ++index)
		{
			const LogRecord& record = records.Records[index];
			m_Result.Log.push_back(fmt::format("[{}] {}: {}", LogLevelToString(record.Level), record.Tag, record.Message));
		}
	}

	void ScriptTestRunner::Finish(const ScriptTestResult::Outcome status, std::string message)
	{
		if (m_Finished) return;
		m_Finished = true;
		// The expectations this case pushed are popped with it: the next case in the
		// same session declares its own, and a pattern left behind would excuse an
		// error nobody asked for.
		if (m_Run != nullptr)
		{
			for (std::size_t index = 0; index < m_Run->ExpectedErrors.size(); ++index)
				Log::PopExpectedError();
		}
		m_Result.Status = status;
		m_Result.Message = std::move(message);
		m_Result.DurationSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_StartedAt).count();
		if (status != ScriptTestResult::Outcome::Passed) CollectLog();

		// The coroutine and its predicate die with the run: a test that raised or ran
		// out of frames has nothing left to resume, and the references would keep the
		// thread alive in a VM the session is about to end.
		if (m_State != nullptr && m_ThreadRef != LUA_NOREF)
		{
			luaL_unref(m_State, LUA_REGISTRYINDEX, m_ThreadRef);
			m_ThreadRef = LUA_NOREF;
		}
		if (m_State != nullptr && m_PredicateRef != LUA_NOREF)
		{
			luaL_unref(m_State, LUA_REGISTRYINDEX, m_PredicateRef);
			m_PredicateRef = LUA_NOREF;
		}
	}

	void ScriptTestRunner::Fail(const std::string& message)
	{
		// The first failure is the one that is kept (section 9.8.2 step 5), so a test
		// whose outcome the `Test` module already decided is left alone.
		if (m_Run != nullptr && m_Run->Status != TestStatus::Running) return;
		Finish(ScriptTestResult::Outcome::Failed, message);
	}
} // namespace Basalt::Scripting
