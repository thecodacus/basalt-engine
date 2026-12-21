// The `--run-batch` file and runner, docs/design/10-Editor.md section 10.1.4.2,
// with the `$ref` grammar of 11-AgentControl.md section 11.4.22 that the file
// shares with the `batch` command.
//
// Two things are under test. The file's shape is a contract with whoever writes
// the file, so a document that is not one is refused with a message that names
// what is wrong. And the run is a run through the dispatcher, which in a test
// means one request per frame: the runner is driven by ticking the editor, and
// a job command's run is only finished when the test sees the job's result.

#include "Editor/Rpc/BatchFile.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorLayer.h"

#include <doctest.h>

#include <fstream>
#include <utility>

using namespace Basalt;
using namespace Basalt::Editor;

namespace
{
	Json::Document ParseOrFail(std::string_view text)
	{
		const Result<Json::Document> document = Json::Parse(text, "test");
		if (document.IsError()) INFO("parse failed: " << document.GetError().Message);
		REQUIRE_MESSAGE(document.IsOk(), "the test document is JSON");
		return std::move(document).GetValue();
	}

	// Writes `text` where the editor can read it and returns the path.
	std::filesystem::path WriteBatchFile(
		const Basalt::Testing::TestEnvironment& environment, const std::string& name, std::string_view text)
	{
		const std::filesystem::path path = environment.GetTempDirectory() / name;
		std::ofstream stream(path, std::ios::binary);
		stream << text;
		return path;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: batch file parses")
	{
		const std::string good = R"({
	  "Format": "Batch",
	  "Version": 1,
	  "StopOnError": false,
	  "Requests": [
	    { "Method": "project.new", "Params": { "Directory": "/tmp/Games/Demo", "Name": "Demo" } },
	    { "Method": "entity.create", "Params": { "Name": "Floor" } },
	    { "Method": "scene.save" }
	  ]
	})";

		SUBCASE("a well-formed file keeps its requests in order")
		{
			const Result<BatchSpecification> specification = ParseBatchDocument(ParseOrFail(good), "test");
			if (specification.IsError()) INFO("load failed: " << specification.GetError().Message);
			REQUIRE_MESSAGE(specification.IsOk(), "the file parses");
			const BatchSpecification& batch = std::move(specification).GetValue();
			CHECK_FALSE(batch.StopOnError);
			REQUIRE_MESSAGE(batch.Requests.size() == 3, "three requests");
			CHECK(batch.Requests[0].Method == "project.new");
			CHECK(batch.Requests[1].Params.at("Name") == "Floor");
			// A request with no `Params` runs with none rather than failing.
			CHECK(batch.Requests[2].Method == "scene.save");
			CHECK(batch.Requests[2].Params.is_object());
			CHECK(batch.Requests[2].Params.empty());
		}

		SUBCASE("StopOnError defaults to true")
		{
			const Result<BatchSpecification> specification =
				ParseBatchDocument(ParseOrFail(R"({"Format":"Batch","Version":1,"Requests":[]})"), "test");
			REQUIRE_MESSAGE(specification.IsOk(), "an empty batch is well formed");
			CHECK(std::move(specification).GetValue().StopOnError);
		}

		SUBCASE("a file that is not a batch is refused, and the message says why")
		{
			const std::pair<std::string, std::string> cases[] = {
				{ R"({"Format":"Scene","Version":1,"Requests":[]})",                          "'Format' is 'Scene'"            },
				{ R"({"Version":1,"Requests":[]})",                                           "'Format' is missing"            },
				{ R"({"Format":"Batch","Version":2,"Requests":[]})",                          "version 2 is not supported"     },
				{ R"({"Format":"Batch","Requests":[]})",                                      "'Version' is missing"           },
				{ R"({"Format":"Batch","Version":1})",                                        "'Requests' is missing"          },
				{ R"({"Format":"Batch","Version":1,"Requests":[{}]})",                        "'Method' is missing"            },
				{ R"({"Format":"Batch","Version":1,"Requests":[{"Method":"x","Params":1}]})", "'Params' is not an object"      },
				{ R"({"Format":"Batch","Version":1,"StopOnError":"yes","Requests":[]})",      "'StopOnError' is not a boolean" }
			};

			for (const auto& [document, expected] : cases)
			{
				const Result<BatchSpecification> specification = ParseBatchDocument(ParseOrFail(document), "batch.json");
				INFO("document: " << document);
				CHECK_MESSAGE(specification.IsError(), "the document is refused");
				if (specification.IsError())
				{
					CHECK(std::string::npos != std::string(specification.GetError().Message.c_str()).find(expected));
				}
			}
		}

		SUBCASE("the file on disk is read and named in the error")
		{
			const Basalt::Testing::TestEnvironment environment;
			const std::filesystem::path path = WriteBatchFile(environment, "batch.json", good);
			const Result<BatchSpecification> specification = LoadBatchFile(path);
			if (specification.IsError()) INFO("load failed: " << specification.GetError().Message);
			REQUIRE_MESSAGE(specification.IsOk(), "the file parses");
			CHECK(std::move(specification).GetValue().Requests.size() == 3);

			const Result<BatchSpecification> missing = LoadBatchFile(environment.GetTempDirectory() / "nope.json");
			CHECK_MESSAGE(missing.IsError(), "a file that is not there is an error");

			const std::filesystem::path broken = WriteBatchFile(environment, "broken.json", "{ not json");
			const Result<BatchSpecification> unparsable = LoadBatchFile(broken);
			CHECK_MESSAGE(unparsable.IsError(), "a file that does not parse is an error");
		}

		SUBCASE("the result document is the shape section 10.1.4.2 shows")
		{
			BatchResultEntry succeeded;
			succeeded.Index = 0;
			succeeded.Method = "entity.create";
			succeeded.Ok = true;
			succeeded.Result["ID"] = "4f0c2a9b8d7e6f51";

			BatchResultEntry failed;
			failed.Index = 1;
			failed.Method = "component.set";
			failed.Ok = false;
			failed.Error["code"] = -32003;
			failed.Error["message"] = "Field 'Scale' expects Vec3";

			const Json::Document document = BuildBatchResult({ succeeded, failed }, false);
			CHECK(document.at("Format") == "BatchResult");
			CHECK(document.at("Version") == 1);
			CHECK_FALSE(document.at("Ok").get<bool>());

			const Json::Document& results = document.at("Results");
			REQUIRE_MESSAGE(results.size() == 2, "both entries are reported, failure or not");
			CHECK(results[0].at("Method") == "entity.create");
			CHECK(results[0].at("Ok").get<bool>());
			CHECK_FALSE(results[0].contains("Error"));
			CHECK(results[1].at("Error").at("code") == -32003);
			CHECK_FALSE(results[1].contains("Result"));

			CHECK(BuildBatchResult({ succeeded }, true).at("Ok").get<bool>());
		}
	}

	TEST_CASE("Editor: run-batch runs requests in order")
	{
		Basalt::Testing::HeadlessEditorFixture fixture;
		fixture.Start();
		REQUIRE_MESSAGE(fixture.IsRunning(), "the headless editor is running");

		// The run is driven by frames: one request per slice, and a job command's run
		// finishes when its job does. `Ticks` runs frames until the run is over.
		const auto Run = [&](const BatchSpecification& specification)
		{
			Basalt::Editor::EditorLayer::BatchOptions options;
			options.Requested = true;
			options.Specification = specification;
			fixture.GetEditorLayer().SetBatchOptions(options);

			// The layer starts the batch on its next update, so a loop that only waits
			// for it to *stop* can leave before the run began and report no result at
			// all. Wait for the run to be going, then for it to be over.
			for (int frame = 0; frame < 300 && !fixture.GetEditorLayer().IsBatchRunning(); ++frame)
				fixture.Tick(1);
			for (int frame = 0; frame < 3000 && fixture.GetEditorLayer().IsBatchRunning(); ++frame)
				fixture.Tick(1);
			fixture.Tick(2);
			return fixture.GetEditorLayer().GetBatchResult();
		};

		SUBCASE("requests run in order and a later one refers to an earlier result")
		{
			BatchSpecification specification;
			specification.StopOnError = true;
			specification.Requests.push_back({ "entity.create", ParseOrFail(R"({"Name":"First"})") });
			specification.Requests.push_back({ "entity.create", ParseOrFail(R"({"Name":"Second"})") });
			// Section 10.1.4.2's example: `$ref` names an earlier request in this file.
			Json::Document params = ParseOrFail(R"({"Component":"Transform"})");
			params["Entity"] = ParseOrFail(R"({"$ref":"0.ID"})");
			params["Fields"] = ParseOrFail(R"({"Scale":[2,1,2]})");
			specification.Requests.push_back({ "component.set", std::move(params) });

			const Json::Document* result = Run(specification);
			REQUIRE_MESSAGE(result != nullptr, "the run finished");
			CHECK(result->at("Ok").get<bool>());

			const Json::Document& results = result->at("Results");
			REQUIRE_MESSAGE(results.size() == 3, "every request is reported");
			CHECK(results[0].at("Method") == "entity.create");
			CHECK(results[1].at("Ok").get<bool>());
			CHECK(results[2].at("Ok").get<bool>());

			// The `$ref` resolved: the component landed on the first entity.
			const Result<UUID> parsed = UUID::FromString(results[0].at("Result").at("ID").get<std::string>());
			REQUIRE_MESSAGE(parsed.IsOk(), "the first request answered with an entity id");
			const Scene* scene = fixture.GetEditorLayer().GetContext().GetEditScene();
			REQUIRE_MESSAGE(scene != nullptr, "the editor has an edit scene");
			CHECK(scene->FindEntityByUUID(parsed.GetValue()).HasComponent<TransformComponent>());
		}

		SUBCASE("StopOnError stops the run and the entry says why")
		{
			BatchSpecification specification;
			specification.StopOnError = true;
			specification.Requests.push_back({ "entity.create", ParseOrFail(R"({"Name":"Kept"})") });
			specification.Requests.push_back({ "entity.get", ParseOrFail(R"({"Entity":"not-a-uuid"})") });
			specification.Requests.push_back({ "entity.create", ParseOrFail(R"({"Name":"Never"})") });

			const Json::Document* result = Run(specification);
			REQUIRE_MESSAGE(result != nullptr, "the run finished");
			CHECK_FALSE(result->at("Ok").get<bool>());

			const Json::Document& results = result->at("Results");
			REQUIRE_MESSAGE(results.size() == 2, "the run stopped at the failure");
			CHECK(results[1].at("Ok").get<bool>() == false);
			CHECK(results[1].at("Error").at("code") == -32003);
			CHECK(results[1].at("Error").at("data").at("Name") == "ValidationFailed");
		}

		SUBCASE("StopOnError false runs every request")
		{
			BatchSpecification specification;
			specification.StopOnError = false;
			specification.Requests.push_back({ "entity.create", ParseOrFail(R"({"Name":"One"})") });
			specification.Requests.push_back({ "entity.get", ParseOrFail(R"({"Entity":"not-a-uuid"})") });
			specification.Requests.push_back({ "entity.create", ParseOrFail(R"({"Name":"Two"})") });

			const Json::Document* result = Run(specification);
			REQUIRE_MESSAGE(result != nullptr, "the run finished");
			CHECK_FALSE(result->at("Ok").get<bool>());
			CHECK(result->at("Results").size() == 3);
			CHECK(result->at("Results")[2].at("Ok").get<bool>());
		}

		SUBCASE("a job command's request finishes when its job does")
		{
			// `asset.import` returns a job (section 11.4.7), so the run is only over when
			// the job is. `Destination` is a folder and the file keeps its source's name.
			const std::filesystem::path source = FileSystem::ToUtf8(fixture.GetProjectDirectory().parent_path() / "batch-script.lua");
			{
				// A script asset must return its class table (04-AssetSystem.md section
				// 4.4.8), and the file is closed before the run: the importer reads it.
				std::ofstream stream(source, std::ios::binary);
				stream << "local Batch = {}\nreturn Batch\n";
			}

			BatchSpecification specification;
			specification.StopOnError = true;
			Json::Document params = Json::Document::object();
			params["SourcePath"] = source;
			params["Destination"] = "Scripts";
			specification.Requests.push_back({ "asset.import", std::move(params) });

			const Json::Document* result = Run(specification);
			REQUIRE_MESSAGE(result != nullptr, "the run finished");
			const Json::Document& entry = result->at("Results")[0];
			INFO("entry: " << entry.dump());
			REQUIRE_MESSAGE(entry.at("Ok").get<bool>(), "the import's job succeeded");
			// The waited answer is the job's own status, not the handle the request
			// answered with: `State` says what happened and `Result` is what it produced.
			CHECK(entry.at("Result").at("State") == "Succeeded");
			CHECK(entry.at("Result").contains("Result"));
		}

		SUBCASE("a request that names a method that does not exist fails without running")
		{
			BatchSpecification specification;
			specification.StopOnError = false;
			specification.Requests.push_back({ "entity.nope", Json::Document::object() });

			const Json::Document* result = Run(specification);
			REQUIRE_MESSAGE(result != nullptr, "the run finished");
			CHECK_FALSE(result->at("Ok").get<bool>());
			CHECK(result->at("Results")[0].at("Error").at("code") == -32601);
		}

		fixture.Stop();
	}
}
