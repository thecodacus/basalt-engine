// The `job` RPC commands, Editor/Source/Editor/Rpc/Handlers/JobCommands.h.

#include "JobCommands.h"

#include "../../EditorContext.h"
#include "../../Jobs/JobManager.h"
#include "../CommandRegistry.h"
#include "../SchemaBuilder.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <chrono>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.21's status object as a JSON Schema, which `job.status`,
		// `job.wait` and `job.list` all answer with.
		Json::Document JobStatusSchema()
		{
			Json::Document schema = Json::Document::object();
			schema["type"] = "object";
			schema["properties"] = Json::Document::object();
			schema["properties"]["JobID"] = Schema::Uuid();
			schema["properties"]["Kind"] = Schema::Enum({ "Import", "Reimport", "TestRun", "Export" });
			schema["properties"]["State"] = Schema::Enum({ "Queued", "Running", "Succeeded", "Failed", "Cancelled" });
			schema["properties"]["Progress"] = Schema::Number(0.0, 1.0);
			schema["properties"]["Phase"] = Schema::String();
			schema["properties"]["Result"] = Schema::Nullable(Schema::FreeFormObject());
			schema["properties"]["Error"] = Schema::Nullable(Schema::FreeFormObject());
			schema["properties"]["StartTime"] = Schema::String();
			schema["properties"]["EndTime"] = Schema::Nullable(Schema::String());
			return schema;
		}

		// Section 11.4.21's status object. `withResult` false leaves `Result` and
		// `Error` out, which is what `job.list` returns.
		Json::Document JobToJson(const JobRecord& record, const bool withResult)
		{
			Json::Document status = Json::Document::object();
			status["JobID"] = record.Id.ToString();
			status["Kind"] = ToString(record.Kind);
			status["State"] = ToString(record.State);
			status["Progress"] = Json::FromFloat(record.Progress);
			status["Phase"] = record.Phase;
			if (withResult)
			{
				status["Result"] = record.Result.is_null() ? Json::Document() : record.Result;
				status["Error"] = record.State == JobState::Failed ? Json::Document(ToJson(record.Error)) : Json::Document();
			}
			status["StartTime"] = record.StartTime;
			status["EndTime"] = record.EndTime.empty() ? Json::Document() : Json::Document(record.EndTime);
			return status;
		}

		// The `JobID` of `params` as a UUID. The params schema has already checked
		// that it is sixteen hex digits, so a failure here is a bug rather than bad
		// input, and it is answered as one.
		bool ReadJobId(const Json::Document& params, UUID& out)
		{
			const Result<UUID> parsed = UUID::FromString(params.at("JobID").get<std::string>());
			if (parsed.IsError()) return false;
			out = parsed.GetValue();
			return true;
		}

		// Section 11.4.21: `job.wait` on a finished job. A job that succeeded answers
		// its status; one that failed answers JobFailed carrying the log, because an
		// agent that polls a status document cannot tell success from failure without
		// reading a field it may have forgotten to look at.
		ContinuationAnswer WaitResult(const JobRecord& record)
		{
			if (record.State == JobState::Failed)
			{
				RpcErrorObject error = MakeRpcError(RpcErrorCode::JobFailed, "the job failed");
				error.Data["JobID"] = record.Id.ToString();
				error.Data["State"] = ToString(record.State);
				error.Data["Log"] = record.Error.Message;
				return ContinuationAnswer::FailedAnswer(std::move(error));
			}
			return ContinuationAnswer::ValueAnswer(JobToJson(record, true));
		}

		RpcHandlerResult JobStatus(EditorContext& context, const Json::Document& params)
		{
			UUID id;
			if (!ReadJobId(params, id)) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidArgument, "the JobID is not a UUID"));
			const JobRecord* record = context.GetJobs().Find(id);
			if (record == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Job", params.at("JobID").get<std::string>()));
			return RpcHandlerResult::Ok(JobToJson(*record, true));
		}

		RpcHandlerResult JobCancel(EditorContext& context, const Json::Document& params)
		{
			UUID id;
			if (!ReadJobId(params, id)) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidArgument, "the JobID is not a UUID"));
			if (!context.GetJobs().Cancel(id))
				return RpcHandlerResult::FailedWith(RpcNotFound("Job", params.at("JobID").get<std::string>()));

			Json::Document result = Json::Document::object();
			const JobRecord* record = context.GetJobs().Find(id);
			// Section 11.6: a cancelled job is kept like any other, so its state is
			// read back rather than assumed.
			result["State"] = record != nullptr ? ToString(record->State) : "Cancelled";
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult JobList(EditorContext& context, const Json::Document& params)
		{
			const bool includeFinished = params.contains("IncludeFinished") ? params.at("IncludeFinished").get<bool>() : true;
			Json::Document jobs = Json::Document::array();
			for (const JobRecord* record : context.GetJobs().List(includeFinished))
				jobs.push_back(JobToJson(*record, false));

			Json::Document result = Json::Document::object();
			result["Jobs"] = std::move(jobs);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.21: `job.wait` answers once the job is finished. A job that is
		// still running registers a continuation the dispatcher calls every frame, so
		// the editor keeps drawing and importing while the agent waits.
		RpcHandlerResult JobWait(EditorContext& context, const Json::Document& params)
		{
			UUID id;
			if (!ReadJobId(params, id)) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidArgument, "the JobID is not a UUID"));
			const JobRecord* record = context.GetJobs().Find(id);
			if (record == nullptr) return RpcHandlerResult::FailedWith(RpcNotFound("Job", params.at("JobID").get<std::string>()));

			const int32_t timeoutMs = params.contains("TimeoutMs") ? params.at("TimeoutMs").get<int32_t>() : 600000;
			if (record->IsFinished()) return RpcHandlerResult::Continue(WaitResult(*record));

			const auto started = std::chrono::steady_clock::now();
			return RpcHandlerResult::Deferred(
				[id, timeoutMs, started](EditorContext& waiting) -> ContinuationAnswer
				{
					const JobRecord* current = waiting.GetJobs().Find(id);
					if (current == nullptr)
					{
						// The job went with the project that started it.
						return ContinuationAnswer::FailedAnswer(RpcNotFound("Job", id.ToString()));
					}
					if (current->IsFinished()) return WaitResult(*current);

					const auto elapsedMs =
						std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
					if (elapsedMs > timeoutMs)
					{
						// Section 11.4.21: a wait that runs out answers Timeout with the
						// state the job is still in, so the agent can wait again.
						RpcErrorObject error = RpcTimeout(fmt::format("the job did not finish within {} ms", timeoutMs));
						error.Data["State"] = ToString(current->State);
						error.Data["JobID"] = id.ToString();
						return ContinuationAnswer::FailedAnswer(std::move(error));
					}
					return ContinuationAnswer::PendingAnswer();
				});
		}
	} // namespace

	void RegisterJobCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "job.status";
		info.Description = "One job's state, progress and result.";
		info.Flags = static_cast<RpcCommandFlags>(0);
		info.ParamsSchema = ParamsSchemaBuilder().Add("JobID", Schema::Uuid(), true).Build();
		info.Example = Json::Document::object();
		info.Example["JobID"] = "8b8b8b8b8b8b8b8b8b8b8b8b8b8b8b8b";
		Json::Document statusSchema = JobStatusSchema();
		info.ResultSchema = std::move(statusSchema);
		registry.Register(info, &JobStatus);

		info = RpcCommandInfo{};
		info.Method = "job.wait";
		info.Description = "Waits for a job to finish and answers with its status. Spans frames.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::FrameSpanning);
		info.ParamsSchema = ParamsSchemaBuilder().Add("JobID", Schema::Uuid(), true).Integer("TimeoutMs", 0, 3600000).Build();
		info.Example = Json::Document::object();
		info.Example["JobID"] = "6c1d2e3f4a5b6c7d";
		Json::Document waitSchema = Json::Document::object();
		waitSchema["type"] = "object";
		waitSchema["properties"] = JobStatusSchema()["properties"];
		info.ResultSchema = std::move(waitSchema);
		registry.Register(info, &JobWait);

		info = RpcCommandInfo{};
		info.Method = "job.cancel";
		info.Description = "Cancels a job: a queued one at once, a running one between its steps.";
		info.Flags = static_cast<RpcCommandFlags>(0);
		info.ParamsSchema = ParamsSchemaBuilder().Add("JobID", Schema::Uuid(), true).Build();
		info.Example = Json::Document::object();
		info.Example["JobID"] = "6c1d2e3f4a5b6c7d";
		Json::Document cancelResult = Json::Document::object();
		cancelResult["type"] = "object";
		cancelResult["properties"] = Json::Document::object();
		cancelResult["properties"]["State"] = Schema::String();
		info.ResultSchema = std::move(cancelResult);
		registry.Register(info, &JobCancel);

		info = RpcCommandInfo{};
		info.Method = "job.list";
		info.Description = "The running jobs and, unless asked not to, the last hundred finished ones.";
		info.Flags = static_cast<RpcCommandFlags>(0);
		info.ParamsSchema = ParamsSchemaBuilder().Boolean("IncludeFinished").Build();
		info.Example = Json::Document::object();
		info.Example["IncludeFinished"] = false;
		// Section 11.4.21: a listed job is a status object without its `Result` --
		// a hundred retained jobs with their results would be a large reply for a
		// question as small as "what is running".
		Json::Document entrySchema = Json::Document::object();
		entrySchema["type"] = "object";
		entrySchema["properties"] = JobStatusSchema()["properties"];
		entrySchema["properties"].erase("Result");
		entrySchema["properties"].erase("Error");
		Json::Document listResult = Json::Document::object();
		listResult["type"] = "object";
		listResult["properties"] = Json::Document::object();
		listResult["properties"]["Jobs"] = Schema::List(std::move(entrySchema));
		info.ResultSchema = std::move(listResult);
		registry.Register(info, &JobList);
	}
} // namespace Basalt::Editor
