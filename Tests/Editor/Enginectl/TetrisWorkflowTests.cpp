// 11-AgentControl.md section 11.8's reference workflow, run through the agent
// interface against a real headless editor, and 13-Testing.md's [Slow] row
// "Enginectl: tetris workflow".
//
// The point of the section is that it is the acceptance test for milestone M17:
// the sequence an agent follows when nobody helps it. M17.1 proved a *model* can
// follow it. This case proves the sequence itself still works -- that every call
// in it is registered, accepts the section's own JSON, and leads somewhere -- so
// that when one stops working the repository says so before a human or a model
// finds out the hard way.
//
// The sources are the Tetris sample's own, read off disk rather than duplicated
// here: a workflow test with its own copy of the game would keep passing when the
// sample broke, which is the one thing it must not do.
//
// Section 11.8's steps 3 and 4 (one material per piece colour, and a Block prefab)
// are not run. They belong to a Tetris drawn with meshes; the sample draws itself
// with the immediate-mode overlay, so its script needs neither and creating assets
// it would never read would only add files to the export. Everything else in the
// sequence runs, including the export at the end.

#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Common/ExportTestHelpers.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"

#include <doctest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

#ifndef BS_TEST_DATA_DIR
#error "BasaltEditorTests must be compiled with BS_TEST_DATA_DIR"
#endif

namespace
{
	// Reads one of the sample's files whole. A `std::istreambuf_iterator` is what
	// one writes by instinct and what GCC's -Wnull-dereference reports against
	// inside <streambuf>, so the loop says so.
	std::string ReadWholeFile(const std::filesystem::path& path)
	{
		std::FILE* const file = std::fopen(FileSystem::ToUtf8(path).c_str(), "rb");
		if (file == nullptr) return {};
		std::string text;
		char buffer[8192];
		for (;;)
		{
			const std::size_t got = std::fread(buffer, 1, sizeof(buffer), file);
			text.append(buffer, got);
			if (got < sizeof(buffer)) break;
		}
		const bool ok = std::ferror(file) == 0;
		std::fclose(file);
		return ok ? text : std::string{};
	}

	void TickUntilIdle(HeadlessEditorFixture& fixture)
	{
		for (int frame = 0; frame < 600 && !fixture.GetAssets().IsIdle(); ++frame)
			fixture.Tick(1);
	}

	// Calls a command and requires that it worked, printing the answer when it did
	// not. Every step of section 11.8 is one of these, so one helper stands in for
	// the ten copies of "status 200, otherwise show me the body".
	Json::Document CallOk(HeadlessEditorFixture& fixture, const std::string& method, const Json::Document& params, const std::string& step)
	{
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call(method, &params);
		if (reply.Status != 200) CAPTURE(reply.Body);
		// An error answer arrives with status 200 too, so the body is what says
		// whether the step worked.
		const bool answered = reply.ResultJson().is_object();
		if (!answered)
			std::fprintf(stderr, "%s -> status %d body [%s] error [%s]\n", method.c_str(), reply.Status, reply.Body.c_str(),
				reply.ErrorJson().dump().c_str());
		REQUIRE_MESSAGE(answered, step);
		return reply.ResultJson();
	}
} // namespace

// Its own suite for the same reason ExportBuildTests.cpp has one: doctest turns a
// suite name into a CTest label, and a real cook plus a real run of the packaged
// game is twenty seconds no ordinary editor run should pay.
TEST_SUITE("Slow")
{
	TEST_CASE("Enginectl: tetris workflow")
	{
		const std::filesystem::path sample = FileSystem::FromUtf8(BS_TEST_DATA_DIR).parent_path() / "Projects" / "Samples" / "Tetris";
		const std::string boardSource = ReadWholeFile(sample / "Assets" / "Scripts" / "Tetris.lua");
		const std::string testSource = ReadWholeFile(sample / "Tests" / "Tetris.test.lua");
		REQUIRE_MESSAGE(!boardSource.empty(), "the Tetris sample's script is readable at " << FileSystem::ToUtf8(sample));
		REQUIRE_MESSAGE(!testSource.empty(), "and so is its test");

		// Step 1: the project. `EditorTemplate::Empty` is the `project.new` skeleton
		// of 10-Editor.md section 10.2.3 -- the same files the section's command makes
		// -- so the case starts where step 1 ends rather than making it again.
		HeadlessEditorFixture fixture;
		fixture.Start();
		REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");

		// Step 2: the window and the six input actions. The `Actions` array is replaced
		// whole, which is what the section means by "merge patch".
		{
			// A declaration is a name and a nullptr-terminated list of keys, held in arrays
			// with static storage. It is *not* a `std::initializer_list`: one holds a pointer
			// to the temporary array the braced list made, whose lifetime ends with the
			// initialiser that created it, so an array of pairs of them is an array of
			// dangling ranges. Reading one back is undefined, and it read as garbage under
			// GCC 13's -O2 -- the case segfaulted inside `binding["Key"] = key`.
			struct ActionDeclaration
			{
				const char* Name;
				const char* const* Keys;
			};

			static constexpr const char* const MoveLeft[] = { "Left", "A", nullptr };
			static constexpr const char* const MoveRight[] = { "Right", "D", nullptr };
			static constexpr const char* const SoftDrop[] = { "Down", "S", nullptr };
			static constexpr const char* const RotateCW[] = { "Up", "X", nullptr };
			static constexpr const char* const RotateCCW[] = { "Z", nullptr };
			static constexpr const char* const HardDrop[] = { "Space", nullptr };
			static constexpr const char* const Restart[] = { "R", nullptr };
			static constexpr const char* const Pause[] = { "Escape", nullptr };

			static constexpr ActionDeclaration ActionsToDeclare[] = {
				{ "MoveLeft",  MoveLeft  },
				{ "MoveRight", MoveRight },
				{ "SoftDrop",  SoftDrop  },
				{ "RotateCW",  RotateCW  },
				{ "RotateCCW", RotateCCW },
				{ "HardDrop",  HardDrop  },
				{ "Restart",   Restart   },
				{ "Pause",     Pause     },
			};

			Json::Document actions = Json::Document::array();
			for (const ActionDeclaration& declaration : ActionsToDeclare)
			{
				Json::Document action = Json::Document::object();
				action["Name"] = declaration.Name;
				Json::Document bindings = Json::Document::array();
				for (const char* const* key = declaration.Keys; *key != nullptr; ++key)
				{
					Json::Document binding = Json::Document::object();
					binding["Type"] = "Key";
					binding["Key"] = *key;
					bindings.push_back(std::move(binding));
				}
				action["Bindings"] = std::move(bindings);
				actions.push_back(std::move(action));
			}

			Json::Document input = Json::Document::object();
			input["Actions"] = std::move(actions);
			Json::Document window = Json::Document::object();
			window["Title"] = "Tetris";
			window["Width"] = 720;
			window["Height"] = 900;
			window["Resizable"] = false;
			Json::Document settings = Json::Document::object();
			settings["Window"] = std::move(window);
			settings["Input"] = std::move(input);
			Json::Document patch = Json::Document::object();
			patch["Settings"] = std::move(settings);
			Json::Document params = Json::Document::object();
			params["Patch"] = std::move(patch);

			const Json::Document result = CallOk(fixture, "project.setSettings", params, "step 2 sets the window and the actions");
			CHECK(result.contains("UndoIndex"));
		}

		// Step 6: the board script. Section 11.8 asks the agent to write the game
		// itself; here the game is the sample's, and what is being checked is that the
		// call an agent makes takes the section's shape and produces a script asset.
		const std::string handle = [&]
		{
			Json::Document params = Json::Document::object();
			params["Path"] = "Scripts/Tetris.lua";
			params["Source"] = boardSource;
			const Json::Document written = CallOk(fixture, "script.write", params, "step 6 writes the board script");
			CHECK_MESSAGE(written.at("Ok").get<bool>(), "the script has no syntax errors");
			CHECK(written.at("Errors").size() == 0);
			TickUntilIdle(fixture);
			return written.at("Handle").get<std::string>();
		}();
		REQUIRE_MESSAGE(handle.size() == 16, "the script became an asset with a handle");

		// Step 7: the one entity the game needs. Section 11.8 makes a frame, a board
		// and a score entity because its Tetris is drawn with meshes; the sample's is
		// not, and its own script says so.
		{
			Json::Document script = Json::Document::object();
			script["Script"] = handle;
			Json::Document components = Json::Document::object();
			components["Transform"] = Json::Document::object();
			components["Script"] = std::move(script);
			Json::Document params = Json::Document::object();
			params["Name"] = "Game";
			params["Components"] = std::move(components);
			const Json::Document created = CallOk(fixture, "entity.create", params, "step 7 creates the game entity");
			CHECK(created.at("Path").get<std::string>() == "Game");
		}
		TickUntilIdle(fixture);

		// The play session and the test run both load the scene from disk, so an
		// entity that only exists in the edit scene is invisible to both. Section
		// 11.8 leaves this step implicit; the sample project is committed with its
		// scene saved, which is why a model following the section does not hit it.
		CallOk(fixture, "scene.save", Json::Document::object(), "the scene is saved so the play session can load it");

		// Step 8: play it and look. A deterministic session, so what the screenshot
		// shows does not depend on how fast the machine was.
		{
			Json::Document params = Json::Document::object();
			params["Deterministic"] = true;
			CallOk(fixture, "play.start", params, "step 8 starts the play session");

			Json::Document frames = Json::Document::object();
			frames["Frames"] = 30;
			CallOk(fixture, "play.runFrames", frames, "and runs thirty of them");

			Json::Document screenshot = Json::Document::object();
			screenshot["Camera"] = "Game";
			const Basalt::Testing::RpcConnection::Reply shot = fixture.Call("viewport.screenshot", &screenshot);
			CHECK_MESSAGE(shot.Status == 200, "the viewport answers for a screenshot");

			CallOk(fixture, "play.stop", Json::Document::object(), "and stops the session");
		}

		// Step 9: the game's own tests. `test.write` overwrites the template
		// `test.create` leaves behind, which is what an agent replacing a stub does.
		{
			Json::Document created = Json::Document::object();
			created["Name"] = "Tetris";
			created["Scene"] = "Scenes/Main.scene";
			CallOk(fixture, "test.create", created, "step 9 creates the test file");

			Json::Document written = Json::Document::object();
			written["Name"] = "Tetris";
			written["Source"] = testSource;
			CallOk(fixture, "test.write", written, "and writes the sample's tests into it");
			TickUntilIdle(fixture);

			// `test.run` answers a job id and advances one test frame per editor frame,
			// so the run is polled a frame at a time: a test that waits for a frame has
			// to be given one.
			Json::Document run = Json::Document::object();
			// Section 11.4.19: the filter is a glob over the test *cases*, not over files, so
			// the whole project runs -- which in a project this fresh is the Tetris tests.
			run["Filter"] = "*";
			const Json::Document submitted = CallOk(fixture, "test.run", run, "step 9 submits the test run");
			CAPTURE(submitted.dump());
			REQUIRE_MESSAGE(submitted.contains("JobID"), submitted.dump());
			const std::string jobId = submitted.at("JobID").get<std::string>();

			Json::Document status = Json::Document::object();
			bool finished = false;
			std::string body;
			for (std::uint32_t frame = 0; frame < 3600 && !finished; ++frame)
			{
				fixture.Tick(1);
				status = Json::Document::object();
				status["JobID"] = jobId;
				const Basalt::Testing::RpcConnection::Reply polled = fixture.Call("job.status", &status);
				if (polled.Status != 200) continue;
				body = polled.Body;
				const std::string state = polled.ResultJson().at("State").get<std::string>();
				if (state == "Succeeded" || state == "Failed" || state == "Cancelled") finished = true;
			}
			CAPTURE(body);
			REQUIRE_MESSAGE(finished, "the test run finished");
			// The result is the section's: how many passed, and which failed.
			// `job.status` carries the finished job's result; `job.result` is for the
			// kinds of job that answer separately.
			const Json::Document job = Json::Parse(body, "the job status").GetValue();
			CAPTURE(body);
			const Json::Document result = job.at("result").at("Result");
			CHECK_MESSAGE(result.at("Failed").get<int>() == 0, "every test in the run passed");
			CHECK_MESSAGE(result.at("Passed").get<int>() >= 5, "and all five of the game's tests ran");
		}

		// Step 10: export it, and let the packaged game run. This is the step that
		// turns the whole sequence from "the calls worked" into "a game exists".
		{
			const std::filesystem::path runtime = fixture.GetTempDirectory() / "runtime";
			REQUIRE_MESSAGE(Testing::StageRuntime(runtime), "a BasaltRuntime is staged beside the test binary");
			Testing::WriteRuntimeManifest(runtime);

			ExportOptions options;
			options.OutputDirectory = fixture.GetTempDirectory() / "Build";
			options.RuntimeDirectory = runtime;
			// Section 12.6's default is three hundred frames for a game of any size;
			// the sample's smoke run is short enough to keep the case inside a
			// reasonable time and still runs the same code path.
			options.SmokeTestFrames = 120;

			ExportResult result;
			std::string failure;
			const bool exported = Testing::RunExport(fixture.GetEditorLayer(), options, result, failure);
			CHECK_MESSAGE(exported, failure);
			if (!exported) return;

			CHECK(result.AssetCount > 0);
			CHECK(result.SmokeTest.Ran);
			CHECK_MESSAGE(result.SmokeTest.Passed, result.SmokeTest.Summary);
			CHECK(result.SmokeTest.ExitCode == 0);
		}
	}
}
