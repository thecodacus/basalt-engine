// The `test` RPC namespace, Editor/Source/Editor/Rpc/Handlers/TestCommands.h:
// section 11.4.19's `test.list`, `test.create`, `test.read`, `test.write` and
// `test.run`.
//
// A test file is a Lua file rather than an asset, so the authoring commands read and
// write it directly. `test.run` hands the selection to the same driver
// `--run-tests` uses, a frame at a time inside a `test.run` job, because a batch is
// longer than a frame and owns the play machinery while it goes.

#include "TestCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Jobs/JobManager.h"
#include "../../Project/Project.h"
#include "../../Testing/ScriptTestBatch.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "AssetRef.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptTestRunner.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.19: a test is named `^[A-Za-z][A-Za-z0-9_]{0,63}$`, which is what
		// makes `<Project>/Tests/<Name>.test.lua` a path and not a traversal.
		constexpr std::string_view TestNamePattern = "^[A-Za-z][A-Za-z0-9_]{0,63}$";
		// Section 11.4.19's `Source` bound. Checked here rather than as a JSON Schema
		// `maxLength` because the limit is bytes of source, not characters of text, and
		// the answer is the same either way.
		constexpr std::uint64_t MaxSourceBytes = 4ULL * 1024 * 1024;

		// Section 11.4.19's `Name` schema: the pattern above, so an invalid name is a
		// ValidationFailed at the door rather than a file nobody asked for.
		Json::Document TestNameSchema()
		{
			Json::Document schema = Schema::String();
			schema["pattern"] = TestNamePattern;
			return schema;
		}

		// Section 11.4.19's project-relative spelling of a test's path. `Name` has already
		// been through the pattern above, so the string is a file name and nothing else.
		std::string TestRelativePath(std::string_view name)
		{
			return "Tests/" + std::string(name) + ".test.lua";
		}

		std::filesystem::path TestPath(const Project& project, std::string_view name)
		{
			return project.GetDirectory() / "Tests" / (std::string(name) + ".test.lua");
		}

		// The template of section 11.4.19's `test.create`: the scene's assets-relative
		// path, the default timeout of section 9.8.1, and a `Run` that waits a frame and
		// passes -- a test that runs and is valid the moment it is written.
		std::string TestTemplate(std::string_view scenePath)
		{
			return std::string("return {\n\tScene = \"") + std::string(scenePath) +
				"\",\n\tTimeoutFrames = 3600,\n\tRun = function()\n\t\tTest.WaitFrames(1)\n\t\tTest.Pass()\n\tend,\n}\n";
		}

		// Section 11.3.5's NotFound for a test that is not there, with the `What` the
		// section asks `test.read` to answer.
		RpcErrorObject RpcTestNotFound(std::string_view name)
		{
			RpcErrorObject error = RpcNotFound("Test", std::string(name) + ".test.lua");
			error.Message = "there is no test '" + std::string(name) + "'";
			return error;
		}

		RpcHandlerResult TestList(EditorContext& context, const Json::Document&)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			Json::Document tests = Json::Document::array();
			for (const Scripting::ScriptTestFile& file : Scripting::ReadScriptTestFiles(project->GetDirectory()))
			{
				// Section 11.4.19: a file with `Tests = { ... }` contributes one entry per
				// case, and an invalid file is listed too -- with no tags and an Error to
				// come when it is run.
				for (const std::string& name : file.TestNames())
				{
					Json::Document entry = Json::Document::object();
					entry["Name"] = name;
					entry["Path"] = file.Path;
					Json::Document tags = Json::Document::array();
					for (const std::string& tag : file.Tags)
						tags.push_back(tag);
					entry["Tags"] = std::move(tags);
					tests.push_back(std::move(entry));
				}
			}
			std::sort(tests.begin(), tests.end(), [](const Json::Document& left, const Json::Document& right)
				{ return left.at("Name").get<std::string>() < right.at("Name").get<std::string>(); });

			Json::Document result = Json::Document::object();
			result["Tests"] = std::move(tests);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// The assets-relative path of a scene asset: what a test file's `Scene` holds.
		Result<std::string> ScenePath(EditorContext& context, const AssetHandle scene)
		{
			const AssetMetadata* metadata = context.GetAssetManager()->GetMetadata(scene);
			if (metadata == nullptr) return MakeError(ErrorCode::NotFound, "the scene is not in this project");
			return metadata->Path;
		}

		RpcHandlerResult TestCreate(EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr || context.GetAssetManager() == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string name = params.at("Name").get<std::string>();
			const bool overwrite = params.contains("Overwrite") ? params.at("Overwrite").get<bool>() : false;

			// Section 11.4.19: `Scene` is an AssetRef defaulting to the project's startup
			// scene. Both ways end in an assets-relative path, which is all a test file
			// can name a scene by.
			AssetHandle scene = project->GetFile().StartupScene;
			if (params.contains("Scene"))
			{
				const Result<AssetHandle> resolved =
					ResolveAssetRef(*context.GetAssetManager(), params.at("Scene").get<std::string>(), "Scene");
				if (resolved.IsError()) return RpcHandlerResult::Failed(resolved.GetError());
				scene = resolved.GetValue();
			}
			// A project with no startup scene and no `Scene` has nothing to name: the
			// test would load nothing, which section 9.8.1 makes an invalid file.
			if (!params.contains("Scene") && !scene.IsValid())
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "the project has no startup scene; pass Scene"));
			const Result<std::string> scenePath = ScenePath(context, scene);
			if (scenePath.IsError()) return RpcHandlerResult::Failed(scenePath.GetError());

			const std::filesystem::path path = TestPath(*project, name);
			if (!overwrite && std::filesystem::exists(path))
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "'{}' already exists; pass Overwrite",
					FileSystem::ToUtf8(std::filesystem::relative(path, project->GetDirectory()))));
			}

			const std::string source = TestTemplate(scenePath.GetValue());
			if (const Result<void> written = FileSystem::WriteText(path, source); written.IsError())
				return RpcHandlerResult::Failed(MakeError(written.GetError().Code, "could not write '{}'", FileSystem::ToUtf8(path)));

			Json::Document result = Json::Document::object();
			result["Name"] = name;
			result["Path"] = TestRelativePath(name);
			result["Source"] = source;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult TestRead(EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string name = params.at("Name").get<std::string>();
			const std::filesystem::path path = TestPath(*project, name);
			const Result<std::string> source = FileSystem::ReadText(path);
			if (source.IsError())
			{
				// Section 11.4.19: a test that is not there is a NotFound naming the test,
				// not an IO failure -- the file simply does not exist.
				if (source.GetError().Code == ErrorCode::FileNotFound || source.GetError().Code == ErrorCode::NotFound)
					return RpcHandlerResult::FailedWith(RpcTestNotFound(name));
				return RpcHandlerResult::Failed(source.GetError());
			}

			Json::Document result = Json::Document::object();
			result["Name"] = name;
			result["Path"] = TestRelativePath(name);
			result["Source"] = source.GetValue();
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult TestWrite(EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string name = params.at("Name").get<std::string>();
			const std::string source = params.at("Source").get<std::string>();
			if (source.size() > MaxSourceBytes)
			{
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "Source is larger than {} bytes", MaxSourceBytes));
			}

			// Section 11.4.19: the file is written first and validated afterwards, so a
			// test that does not compile still lands on disk for its author to fix, and
			// the answer says what is wrong with it.
			const std::filesystem::path path = TestPath(*project, name);
			if (const Result<void> created = FileSystem::CreateDirectories(path.parent_path()); created.IsError())
				return RpcHandlerResult::Failed(
					MakeError(created.GetError().Code, "could not create '{}'", FileSystem::ToUtf8(path.parent_path())));
			if (const Result<void> written = FileSystem::WriteText(path, source); written.IsError())
				return RpcHandlerResult::Failed(MakeError(written.GetError().Code, "could not write '{}'", FileSystem::ToUtf8(path)));

			// The same check `test.run` makes before it runs the file: read it back and ask
			// whether it is a test at all. The checker reports a line and not a column, so
			// `Column` is 0.
			std::vector<ScriptError> errors;
			for (const Scripting::ScriptTestFile& file : Scripting::ReadScriptTestFiles(project->GetDirectory()))
			{
				if (file.Path == TestRelativePath(name))
				{
					errors = file.Errors;
					break;
				}
			}

			Json::Document result = Json::Document::object();
			result["Name"] = name;
			result["Path"] = TestRelativePath(name);
			result["Ok"] = errors.empty();
			Json::Document errorList = Json::Document::array();
			for (const ScriptError& error : errors)
			{
				Json::Document entry = Json::Document::object();
				entry["Line"] = error.Line;
				entry["Column"] = 0;
				entry["Message"] = error.Message;
				errorList.push_back(std::move(entry));
			}
			result["Errors"] = std::move(errorList);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.19's per-test entry of `test.run`'s job result. A test that passed
		// carries no log: the section says the log is there for the failures.
		Json::Document TestResultJson(const Scripting::ScriptTestResult& result)
		{
			Json::Document json = Json::Document::object();
			json["Name"] = result.Name;
			json["Path"] = result.Path;
			json["Status"] = result.Status == Scripting::ScriptTestResult::Outcome::Passed
				? "Passed"
				: (result.Status == Scripting::ScriptTestResult::Outcome::Failed ? "Failed" : "Error");
			json["Frames"] = result.Frames;
			json["DurationSeconds"] = result.DurationSeconds;
			json["Message"] = result.Message.empty() ? Json::Document() : Json::Document(result.Message);
			json["File"] = result.File.empty() ? Json::Document() : Json::Document(result.File);
			json["Line"] = result.Line;

			Json::Document screenshots = Json::Document::array();
			for (const std::string& screenshot : result.Screenshots)
				screenshots.push_back(screenshot);
			json["Screenshots"] = std::move(screenshots);

			Json::Document log = Json::Document::array();
			if (result.Status != Scripting::ScriptTestResult::Outcome::Passed)
			{
				// The last 50 records, whatever the length of the run's capture.
				const std::size_t first = result.Log.size() > 50 ? result.Log.size() - 50 : 0;
				for (std::size_t index = first; index < result.Log.size(); ++index)
					log.push_back(result.Log[index]);
			}
			json["Log"] = std::move(log);
			return json;
		}

		// What the step reports into the job's progress: the manager it reports to and the
		// job's own id. The id is not known until `Submit` answers, and the step is part of
		// the spec `Submit` is given, so the two arrive here afterwards.
		struct TestRunProgress
		{
			JobManager* Jobs = nullptr;
			UUID Id = UUID::Invalid();
		};

		RpcHandlerResult TestRun(EditorLayer& layer, EditorContext& context, const Json::Document& params)
		{
			const Project* project = context.GetActiveProject();
			if (project == nullptr) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			TestBatchOptions options;
			options.Filter = params.contains("Filter") ? params.at("Filter").get<std::string>() : std::string{ "*" };
			options.StopOnFailure = params.contains("StopOnFailure") ? params.at("StopOnFailure").get<bool>() : false;
			options.Coverage = params.contains("Coverage") ? params.at("Coverage").get<bool>() : false;
			if (params.contains("JUnitPath"))
			{
				const std::string report = params.at("JUnitPath").get<std::string>();
				const std::filesystem::path path = FileSystem::FromUtf8(report);
				// Section 11.4.19: project-relative or absolute.
				options.ReportPath = path.is_absolute() ? path : project->GetDirectory() / path;
			}
			else
			{
				options.ReportPath = project->GetDirectory() / ".basalt" / "test-results" / "junit.xml";
			}

			// Selecting is done here rather than in the job: "no test matched" is an
			// immediate ValidationFailed the caller hears about now, not a job that fails a
			// frame later.
			auto run = std::make_shared<ScriptTestRun>(layer);
			const Result<void> begun = run->Begin(options);
			if (begun.IsError()) return RpcHandlerResult::Failed(begun.GetError());

			const auto started = std::chrono::steady_clock::now();
			const bool coverage = options.Coverage;
			const std::filesystem::path reportPath = options.ReportPath;
			auto progress = std::make_shared<TestRunProgress>();

			JobSpec spec;
			spec.Kind = JobKind::TestRun;
			spec.TotalSteps = static_cast<int>(run->SelectedCount());
			spec.Phase = "Test";
			spec.Step = [run, progress, started, coverage, reportPath, &layer]() -> std::optional<JobOutcome>
			{
				// Section 11.6: a cancel is checked between steps, so a cancelled run stops
				// the session it owns and says so rather than finishing a selection nobody
				// is waiting for.
				if (progress->Jobs != nullptr && progress->Jobs->IsCancelRequested(progress->Id))
				{
					layer.EndTestRun();
					run->Abort();
					JobOutcome cancelled;
					// Section 11.6's `Cancelled`, and 11.5.2's error for a job that was
					// cancelled: the caller that was waiting on it hears why.
					cancelled.Cancelled = true;
					RpcErrorObject cancelledError = MakeRpcError(RpcErrorCode::JobFailed, "the test run was cancelled");
					cancelledError.Data["ErrorCode"] = "Cancelled";
					cancelled.Error = std::move(cancelledError);
					return cancelled;
				}

				if (progress->Jobs != nullptr)
				{
					// Section 11.6's `Progress` and `Phase`: which test the run is on, and
					// how far through the selection it has got.
					progress->Jobs->SetStepsDone(progress->Id, static_cast<int>(run->DoneCount()));
					progress->Jobs->SetPhase(progress->Id, run->CurrentTest().empty() ? "Test" : run->CurrentTest());
				}

				JobOutcome outcome;
				if (!run->IsFinished())
				{
					run->Step();
					return std::nullopt;
				}

				layer.EndTestRun();
				// Section 9.8.2 step 6's report, which the `JUnitPath` param names. A run
				// whose report could not be written has not produced what it was asked
				// for, so the job says so rather than answering with a path to nothing.
				const Result<void> reported = run->Finish();
				if (reported.IsError())
				{
					JobOutcome failed;
					failed.Error = MakeRpcError(RpcErrorCode::IoError, reported.GetError().Message);
					return failed;
				}

				const TestBatchSummary& summary = run->GetSummary();
				const auto elapsedMilliseconds =
					std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
				const double elapsedSeconds = static_cast<double>(elapsedMilliseconds) / 1000.0;

				Json::Document result = Json::Document::object();
				result["Passed"] = summary.Passed();
				result["Failed"] = summary.Failed();
				result["Errored"] = summary.Errored();
				result["DurationSeconds"] = elapsedSeconds;
				result["JUnitPath"] = FileSystem::ToUtf8(reportPath);
				Json::Document results = Json::Document::array();
				for (const Scripting::ScriptTestResult& test : summary.Results)
					results.push_back(TestResultJson(test));
				result["Results"] = std::move(results);

				if (coverage)
				{
					const CoverageReport report = CollectCoverageReport();
					Json::Document coverageJson = Json::Document::object();
					coverageJson["Covered"] = report.Covered;
					coverageJson["Total"] = report.Total;
					// Built once: the gate branch below answers with the same list, and
					// moving it into the result would leave the error carrying nothing.
					Json::Document uncovered = Json::Document::array();
					for (const std::string& entry : report.Missing)
						uncovered.push_back(entry);
					coverageJson["Uncovered"] = uncovered;
					result["Coverage"] = std::move(coverageJson);

					// Section 11.4.19: with `Coverage`, the run counts as failed when an
					// entry was never called -- the same gate `--coverage` applies to the
					// exit status of a command line run. The numbers stay reachable in the
					// error, because a failed job's result is not read.
					const std::string gate = FormatCoverageGate(report);
					if (!gate.empty())
					{
						outcome.Error = MakeRpcError(RpcErrorCode::JobFailed, gate.substr(0, gate.find('\n')));
						outcome.Error.Data["Covered"] = report.Covered;
						outcome.Error.Data["Total"] = report.Total;
						outcome.Error.Data["Uncovered"] = uncovered;
						return outcome;
					}
				}
				else
				{
					result["Coverage"] = Json::Document();
				}

				// Section 11.4.19: the job succeeds even when tests fail -- a failing test
				// is a result the caller reads, not a failure of the run.
				outcome.Succeeded = true;
				outcome.Result = std::move(result);
				return outcome;
			};

			const UUID id = context.GetJobs().Submit(spec);
			progress->Jobs = &context.GetJobs();
			progress->Id = id;
			layer.StartTestRun(run, id);

			Json::Document result = Json::Document::object();
			result["JobID"] = id.ToString();
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterTestCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		const auto projectBound = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		RpcCommandInfo info;

		info.Method = "test.list";
		info.Description = "Lists the project's script tests, one entry per case, sorted by name.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document listSchema = Json::Document::object();
		Json::Document entrySchema = Json::Document::object();
		entrySchema["properties"]["Name"] = Schema::String();
		entrySchema["properties"]["Path"] = Schema::String();
		entrySchema["properties"]["Tags"] = Schema::List(Schema::String());
		listSchema["properties"]["Tests"] = Schema::List(entrySchema);
		info.ResultSchema = std::move(listSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return TestList(context, params); });

		info = RpcCommandInfo{};
		info.Method = "test.create";
		info.Description = "Writes a new test file that waits one frame and passes.";
		info.Flags = projectBound;
		info.ParamsSchema = ParamsSchemaBuilder().Add("Name", TestNameSchema(), true).Asset("Scene").Boolean("Overwrite").Build();
		info.Example = Json::Document::object();
		info.Example["Name"] = "Movement";
		info.ResultSchema = ResultSchemaBuilder().String("Name").String("Path").String("Source").Build();
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return TestCreate(context, params); });

		info = RpcCommandInfo{};
		info.Method = "test.read";
		info.Description = "Reads a test file's source.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Add("Name", TestNameSchema(), true).Build();
		info.Example = Json::Document::object();
		info.Example["Name"] = "Movement";
		info.ResultSchema = ResultSchemaBuilder().String("Name").String("Path").String("Source").Build();
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return TestRead(context, params); });

		info = RpcCommandInfo{};
		info.Method = "test.write";
		info.Description = "Writes a test file, then says whether it is a valid test.";
		info.Flags = projectBound;
		info.ParamsSchema = ParamsSchemaBuilder().Add("Name", TestNameSchema(), true).String("Source", true).Build();
		info.Example = Json::Document::object();
		info.Example["Name"] = "LineClear";
		info.Example["Source"] = "return { Scene = \"Scenes/Main.scene\", Run = function() Test.Pass() end }";
		Json::Document writeSchema = Json::Document::object();
		Json::Document errorSchema = Json::Document::object();
		errorSchema["properties"]["Line"] = Schema::Integer(0, 1000000);
		errorSchema["properties"]["Column"] = Schema::Integer(0, 1000000);
		errorSchema["properties"]["Message"] = Schema::String();
		writeSchema["properties"]["Name"] = Schema::String();
		writeSchema["properties"]["Path"] = Schema::String();
		writeSchema["properties"]["Ok"] = Schema::Boolean();
		writeSchema["properties"]["Errors"] = Schema::List(errorSchema);
		info.ResultSchema = std::move(writeSchema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return TestWrite(context, params); });

		info = RpcCommandInfo{};
		info.Method = "test.run";
		info.Description = "Runs the project's script tests as a job. The play machinery is busy while it runs.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly) |
			static_cast<uint32_t>(RpcCommandFlag::ReturnsJob));
		info.ParamsSchema = ParamsSchemaBuilder().String("Filter").Boolean("StopOnFailure").Boolean("Coverage").String("JUnitPath").Build();
		info.Example = Json::Document::object();
		info.Example["Filter"] = "*";
		Json::Document runSchema = Json::Document::object();
		runSchema["properties"]["JobID"] = Schema::Uuid();
		info.ResultSchema = std::move(runSchema);
		registry.Register(info, [&layer](EditorContext& context, const Json::Document& params) { return TestRun(layer, context, params); });
	}
} // namespace Basalt::Editor
