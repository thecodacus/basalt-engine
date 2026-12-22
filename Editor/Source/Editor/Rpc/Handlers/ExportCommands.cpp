// The `export` RPC namespace, Editor/Source/Editor/Rpc/Handlers/ExportCommands.h:
// section 11.4.20's `export.validate` and `export.build`.
//
// Validation is the whole of what an agent needs before it asks for an export, and
// the answer is the section's own messages rather than a summary: an E-code stops
// the pipeline, so the list the agent reads here is the list the pipeline would have
// stopped on.
//
// A build is a job rather than a call, because it cooks and then runs the packaged
// game -- neither of which belongs inside one frame (section 11.2.4's flag J).

#include "ExportCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Export/Exporter.h"
#include "../../Jobs/JobManager.h"
#include "../../Project/Project.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// One frame of validation per continuation call, so a project with a scene per
		// core answers rather than holding the frame for every load test at once.
		void Advance(const std::shared_ptr<Exporter>& exporter)
		{
			exporter->RunPhase();
		}

		RpcHandlerResult ExportValidate(EditorLayer& layer, EditorContext& context)
		{
			if (context.GetActiveProject() == nullptr || context.GetAssetManager() == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			// Held by a shared pointer because the dispatcher keeps the continuation in a
			// `std::function`, which has to be copy-constructible.
			const auto exporter = std::make_shared<Exporter>(context, layer);
			return RpcHandlerResult::Deferred(
				[exporter](EditorContext&) -> ContinuationAnswer
				{
					// One phase per frame, which is what section 11.2.4's flag F promises:
					// the load test of E008 steps a scene rather than blocking a frame.
					Advance(exporter);
					if (!exporter->IsFinished()) return ContinuationAnswer::PendingAnswer();

					Json::Document result = Json::Document::object();
					result["Ok"] = !exporter->HasErrors();
					Json::Document errors = Json::Document::array();
					Json::Document warnings = Json::Document::array();
					for (const ExportMessage& message : exporter->Messages())
					{
						if (message.Code.starts_with('E'))
							errors.push_back(message.ToJson());
						else
							warnings.push_back(message.ToJson());
					}
					result["Errors"] = std::move(errors);
					result["Warnings"] = std::move(warnings);
					return ContinuationAnswer::ValueAnswer(std::move(result));
				});
		}

		// Section 11.4.20: `SmokeTestFrames` 0 skips the run, and the runtime of a
		// package that never runs cannot be checked, so the ceiling is the same one
		// the runtime's own option carries.
		ExportOptions ReadBuildOptions(EditorContext& context, const Json::Document& params)
		{
			ExportOptions options;
			Editor::Project* project = context.GetActiveProject();
			if (project == nullptr) return options;

			const std::string outputDir = params.contains("OutputDir") ? params.at("OutputDir").get<std::string>() : std::string{};
			if (!outputDir.empty())
			{
				std::filesystem::path output = FileSystem::FromUtf8(outputDir);
				// Section 11.4.20: absolute or project-relative.
				if (output.is_relative()) output = project->GetDirectory() / output;
				options.OutputDirectory = std::filesystem::absolute(output);
			}

			if (params.contains("Config"))
				options.Config = params.at("Config").get<std::string>() == "Release" ? ExportConfig::Release : ExportConfig::Dist;
			options.SmokeTestFrames = params.contains("SmokeTestFrames") ? params.at("SmokeTestFrames").get<uint32_t>() : 300;

			const std::string runtimeDirectory =
				params.contains("RuntimeDirectory") ? params.at("RuntimeDirectory").get<std::string>() : std::string{};
			if (!runtimeDirectory.empty())
			{
				std::filesystem::path runtime = FileSystem::FromUtf8(runtimeDirectory);
				if (runtime.is_relative()) runtime = project->GetDirectory() / runtime;
				options.RuntimeDirectory = std::filesystem::absolute(runtime);
			}
			return options;
		}

		RpcHandlerResult ExportBuild(EditorLayer& layer, EditorContext& context, const Json::Document& params)
		{
			if (context.GetActiveProject() == nullptr || context.GetAssetManager() == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			// Section 11.4.20: `Busy` now rather than a job that waits, because an agent
			// that asked for an export and got a queue position cannot tell what it is
			// waiting for.
			for (const JobRecord* record : context.GetJobs().List(false))
			{
				if (record->Kind != JobKind::Export || record->IsFinished()) continue;
				return RpcHandlerResult::FailedWith(RpcBusy("an export is already running", FileSystem::ToUtf8(record->Id.ToString())));
			}

			const ExportOptions options = ReadBuildOptions(context, params);
			// Held by a shared pointer because the job's step is a `std::function`, which
			// has to be copy-constructible, and because the export outlives the reply.
			const auto exporter = std::make_shared<Exporter>(context, layer);
			// The job id is not known while the step is written, so the step reads it
			// through a shared cell that the submission below fills in.
			const auto jobId = std::make_shared<UUID>();
			// Section 11.4.20's flag J: the command answers now. Validation and the cook
			// are the job's first step rather than part of the call, so no caller holds a
			// request open across a fifteen-second cook.
			//
			// A shared cell rather than a local the step captures by reference: the step
			// outlives this function, and a reference into its frame would dangle the
			// moment it returned.
			const auto begun = std::make_shared<bool>(false);

			JobSpec spec;
			spec.Kind = JobKind::Export;
			// Zero steps: the pipeline says where it is rather than how far through a
			// known count it has got, and `Progress` stays 0 until it succeeds.
			spec.TotalSteps = 0;
			spec.Phase = "Validate";
			// The layer, not the context: the layer owns the context, so this cannot
			// outlive it the way a reference into the project could.
			spec.Step = [exporter, &layer, jobId, begun, options]() -> std::optional<JobOutcome>
			{
				if (!*begun)
				{
					*begun = true;
					// A `false` here leaves the build inactive with a failure recorded,
					// which the check below answers on this same tick.
					exporter->StartBuild(options);
				}
				exporter->TickBuild();
				layer.GetContext().GetJobs().SetPhase(*jobId, exporter->GetBuildPhase());

				if (exporter->IsBuilding()) return std::nullopt;

				JobOutcome outcome;
				const Error* failure = exporter->GetBuildFailure();
				if (failure != nullptr)
				{
					// Section 11.4.20's three failure cases. A failed validation carries the
					// `ExportMessage` list, and a failed smoke test carries the whole
					// `ExportResult`, because the package is still there to be inspected.
					outcome.Error = FromEngineError(*failure);
					Json::Document messages = Json::Document::array();
					for (const ExportMessage& message : exporter->Messages())
						messages.push_back(message.ToJson());
					outcome.Error.Data["Messages"] = std::move(messages);
					outcome.Error.Data["ExportResult"] = exporter->GetBuildResult().ToJson();
					outcome.Succeeded = false;
					return outcome;
				}

				outcome.Succeeded = true;
				outcome.Result = exporter->GetBuildResult().ToJson();
				return outcome;
			};

			const UUID id = layer.GetContext().GetJobs().Submit(spec);
			*jobId = id;

			BS_CORE_INFO("Export job {} started: {} frames of smoke test into {}", id.ToString(), options.SmokeTestFrames,
				options.OutputDirectory.empty() ? "the project's Build directory" : FileSystem::ToUtf8(options.OutputDirectory));

			Json::Document result = Json::Document::object();
			result["JobID"] = id.ToString();
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterExportCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		const RpcCommandFlags flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject) |
			static_cast<uint32_t>(RpcCommandFlag::EditOnly) | static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));

		RpcCommandInfo info;
		info.Method = "export.validate";
		info.Description = "Runs the export validation rules and lists every message they produced.";
		info.Flags = flags;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();

		Json::Document messageSchema = Json::Document::object();
		messageSchema["properties"] = Json::Document::object();
		messageSchema["properties"]["Code"] = Schema::String();
		messageSchema["properties"]["Message"] = Schema::String();
		messageSchema["properties"]["AssetPath"] = Schema::String();
		messageSchema["properties"]["Line"] = Schema::Integer(0, 1000000);
		Json::Document resultSchema = Json::Document::object();
		resultSchema["properties"] = Json::Document::object();
		resultSchema["properties"]["Ok"] = Schema::Boolean();
		resultSchema["properties"]["Errors"] = Schema::List(messageSchema);
		resultSchema["properties"]["Warnings"] = Schema::List(messageSchema);
		info.ResultSchema = std::move(resultSchema);

		registry.Register(info, [&layer](EditorContext& context, const Json::Document&) { return ExportValidate(layer, context); });

		// Section 11.4.20: mutating, project-bound, edit-only, and it answers a job id.
		const RpcCommandFlags buildFlags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::EditOnly) |
			static_cast<uint32_t>(RpcCommandFlag::ReturnsJob));

		info = RpcCommandInfo{};
		info.Method = "export.build";
		info.Description = "Exports the project as a playable package and smoke tests it. Answers a JobID; "
						   "`job.wait` on it answers the ExportResult.";
		info.Flags = buildFlags;
		info.ParamsSchema = ParamsSchemaBuilder()
								.String("OutputDir")
								.Enum("Config", { "Dist", "Release" })
								.Integer("SmokeTestFrames", 0, 100000)
								.String("RuntimeDirectory")
								.Build();
		info.Example = Json::Document::object();
		info.Example["SmokeTestFrames"] = 300;

		info.ResultSchema = Json::Document::object();
		info.ResultSchema["type"] = "object";
		info.ResultSchema["properties"] = Json::Document::object();
		info.ResultSchema["properties"]["JobID"] = Schema::Uuid();
		registry.Register(
			info, [&layer](EditorContext& context, const Json::Document& params) { return ExportBuild(layer, context, params); });
	}
} // namespace Basalt::Editor
