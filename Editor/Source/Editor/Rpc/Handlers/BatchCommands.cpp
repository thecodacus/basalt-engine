// Section 11.4.22's `batch`, Editor/Source/Editor/Rpc/Handlers/BatchCommands.h.

#include "BatchCommands.h"

#include "../../Commands/UndoStack.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../RpcProtocol.h"
#include "../SchemaBuilder.h"
#include "../SchemaValidator.h"
#include "Basalt/Core/Log.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		constexpr int64_t MaxInt = std::numeric_limits<std::int64_t>::max();

		struct BatchRequest
		{
			std::string Method;
			Json::Document Params = Json::Document::object();
		};

		// Section 11.4.22's rollback: back to the index the batch started at, which
		// stops at the first entry that refuses to undo. A failure is logged rather
		// than answered, because the answer is already the inner error that got here.
		void UndoBatch(EditorContext& context, uint64_t startIndex)
		{
			const Result<void> undone = context.GetUndoStack().UndoTo(startIndex, context);
			if (undone.IsError()) BS_CORE_WARN_TAG("Editor", "a failed batch could not be undone: {}", undone.GetError().Message);
		}

		// Section 11.4.22's flag rules. A batch never nests, and a frame-spanning or
		// job request cannot run inside one at all: neither has an answer by the time
		// the next request would run.
		std::string BatchBlockReason(const RpcCommandInfo& info, bool atomic)
		{
			if (info.Method == "batch") return "a batch cannot contain a batch";
			const bool spanning = (static_cast<uint32_t>(info.Flags) & static_cast<uint32_t>(RpcCommandFlag::FrameSpanning)) != 0;
			const bool job = (static_cast<uint32_t>(info.Flags) & static_cast<uint32_t>(RpcCommandFlag::ReturnsJob)) != 0;
			if (spanning) return "a frame-spanning method cannot run inside a batch";
			if (job) return "a method that returns a job cannot run inside a batch";
			if (atomic)
			{
				const bool allowed = (static_cast<uint32_t>(info.Flags) & static_cast<uint32_t>(RpcCommandFlag::AllowedInAtomicBatch)) != 0;
				if (!allowed) return "an atomic batch may only contain methods flagged A";
			}
			return {};
		}

		// Section 11.4.22's params: 1-1000 requests, each a method and its params.
		Json::Document BatchParamsSchema()
		{
			Json::Document request = Json::Document::object();
			request["type"] = "object";
			request["properties"] = Json::Document::object();
			request["properties"]["Method"] = Schema::String();
			request["properties"]["Params"] = Schema::FreeFormObject();
			request["required"] = Json::Document::array({ "Method" });
			request["additionalProperties"] = false;

			return ParamsSchemaBuilder().Add("Requests", Schema::ArrayRange(1, 1000, request), true).Boolean("Atomic").Build();
		}
	} // namespace

	void RegisterBatchCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		RpcCommandInfo info;
		info.Method = "batch";
		info.Description = "Runs several requests in order, in one frame, and undoes them together if one fails.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = BatchParamsSchema();
		info.Example = Json::Document::object();
		info.Example["Requests"] = Json::Document::array({ Json::Document::object() });
		Json::Document resultSchema = Json::Document::object();
		resultSchema["properties"] = Json::Document::object();
		resultSchema["properties"]["Results"] = Schema::List(Schema::FreeFormObject());
		resultSchema["properties"]["UndoIndex"] = Schema::Integer(0, MaxInt);
		info.ResultSchema = resultSchema;

		registry.Register(info,
			[&layer](EditorContext& context, const Json::Document& params)
			{
				const bool atomic = !params.contains("Atomic") || params.at("Atomic").get<bool>();
				const Json::Document& requests = params.at("Requests");

				std::vector<BatchRequest> parsed;
				parsed.reserve(requests.size());
				for (const Json::Document& entry : requests)
				{
					BatchRequest request;
					request.Method = entry.at("Method").get<std::string>();
					if (entry.contains("Params") && entry.at("Params").is_object())
					{
						request.Params = entry.at("Params");
					}
					parsed.push_back(std::move(request));
				}

				// Section 11.4.22: the flags are checked for every request before
				// anything runs, so an atomic batch that cannot be atomic fails whole.
				for (std::size_t index = 0; index < parsed.size(); ++index)
				{
					const RpcCommandInfo* inner = layer.GetCommandRegistry().Find(parsed[index].Method);
					if (inner == nullptr)
					{
						return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::ValidationFailed,
							"Requests[" + std::to_string(index) + "]: unknown method '" + parsed[index].Method + "'"));
					}
					const std::string reason = BatchBlockReason(*inner, atomic);
					if (!reason.empty())
					{
						return RpcHandlerResult::FailedWith(
							MakeRpcError(RpcErrorCode::ValidationFailed, "Requests[" + std::to_string(index) + "]: " + reason));
					}
				}

				const uint64_t startIndex = context.GetUndoStack().GetCurrentIndex();
				std::vector<Json::Document> results;
				Json::Document answers = Json::Document::array();

				for (std::size_t index = 0; index < parsed.size(); ++index)
				{
					// Step 1: `$ref` substitution, before the inner schema is checked,
					// because a reference is what makes the params valid in the first place.
					RefResolution problem;
					const Json::Document substituted = SubstituteRefs(parsed[index].Params, results, problem);
					if (!problem.Ok)
					{
						std::vector<std::pair<std::string, std::string>> details;
						details.emplace_back("Requests[" + std::to_string(index) + "].Params", problem.Message);
						return RpcHandlerResult::FailedWith(RpcValidationFailed(details));
					}

					const RpcCommandInfo* inner = layer.GetCommandRegistry().Find(parsed[index].Method);
					const RpcHandler* handler = layer.GetCommandRegistry().FindHandler(parsed[index].Method);
					if (inner == nullptr || handler == nullptr || !*handler)
					{
						return RpcHandlerResult::FailedWith(
							MakeRpcError(RpcErrorCode::InternalError, "a batch request lost its method between validation and running"));
					}

					// Step 2: the inner params are validated exactly as a top-level
					// request's would be.
					const std::vector<RpcValidationError> problems = ValidateParams(substituted, inner->ParamsSchema);
					if (!problems.empty())
					{
						std::vector<std::pair<std::string, std::string>> details;
						details.reserve(problems.size());
						for (const RpcValidationError& issue : problems)
						{
							details.emplace_back("Requests[" + std::to_string(index) + "]." + issue.Path, issue.Message);
						}
						if (atomic)
						{
							UndoBatch(context, startIndex);
						}
						return RpcHandlerResult::FailedWith(RpcValidationFailed(details));
					}

					// Step 3: run it. A batch never contains a frame-spanning or a job
					// method, so every answer is here and now.
					RpcHandlerResult answer;
					try
					{
						answer = (*handler)(context, substituted);
					}
					catch (const std::exception& exception)
					{
						if (atomic) UndoBatch(context, startIndex);
						return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InternalError, exception.what()));
					}

					if (answer.Status == RpcStatus::Pending)
					{
						if (atomic) UndoBatch(context, startIndex);
						return RpcHandlerResult::FailedWith(
							MakeRpcError(RpcErrorCode::InvalidState, parsed[index].Method + " did not answer immediately"));
					}

					if (answer.Value.IsOk())
					{
						results.push_back(answer.Value.GetValue());
						if (atomic)
						{
							answers.push_back(answer.Value.GetValue());
							continue;
						}
						Json::Document entry = Json::Document::object();
						entry["Ok"] = true;
						entry["Result"] = answer.Value.GetValue();
						answers.push_back(entry);
						continue;
					}

					const RpcErrorObject error =
						answer.WireError.has_value() ? *answer.WireError : FromEngineError(answer.Value.GetError());
					if (atomic)
					{
						// Section 11.4.22: requests 0..k-1 are undone, and the inner
						// error is the answer with the request that failed named in it.
						UndoBatch(context, startIndex);
						RpcErrorObject failed = MakeRpcError(error.Code, error.Message);
						failed.Data["Name"] = parsed[index].Method;
						failed.Data["FailedIndex"] = static_cast<int64_t>(index);
						failed.Data["Inner"] = ToJson(error);
						return RpcHandlerResult::FailedWith(failed);
					}

					answers.emplace_back(Json::Document::object());
					answers.back()["Ok"] = false;
					answers.back()["Error"] = ToJson(error);
					results.emplace_back(nullptr);
				}

				Json::Document result = Json::Document::object();
				result["Results"] = answers;
				// Section 11.4.22: where the batch's changes sit. A non-atomic batch that
				// failed part-way has no single index to name, so it answers with the
				// index the stack is at.
				result["UndoIndex"] = static_cast<int64_t>(context.GetUndoStack().GetCurrentIndex());
				return RpcHandlerResult::Ok(std::move(result));
			});
	}
} // namespace Basalt::Editor
