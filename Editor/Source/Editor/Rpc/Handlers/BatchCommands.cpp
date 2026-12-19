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

		// The `$ref` grammar of section 11.4.22: a 0-based index into the earlier
		// requests, then object keys and array indices. A segment that is all digits
		// indexes an array; otherwise it is a key.
		bool IsArrayIndex(const std::string& segment)
		{
			return !segment.empty() && segment.find_first_not_of("0123456789") == std::string::npos;
		}

		// Section 11.4.22: a JSON object with exactly one key, `$ref`. Returns null
		// when `value` is not one.
		const Json::Document* RefTarget(const Json::Document& value)
		{
			if (!value.is_object() || value.size() != 1) return nullptr;
			const auto member = value.find("$ref");
			if (member == value.end() || !member->is_string()) return nullptr;
			return &value;
		}

		struct ResolveResult
		{
			Json::Document Value = Json::Document(nullptr);
			bool Ok = true;
			std::string Message;
		};

		ResolveResult ResolveRef(const std::string& reference, const std::vector<Json::Document>& results)
		{
			ResolveResult resolved;
			const std::size_t dot = reference.find('.');
			const std::string index = reference.substr(0, dot);
			if (index.empty() || index.find_first_not_of("0123456789") != std::string::npos)
			{
				resolved.Ok = false;
				resolved.Message = "a reference starts with the index of an earlier request";
				return resolved;
			}
			const std::size_t position = std::stoul(index);
			if (position >= results.size())
			{
				resolved.Ok = false;
				resolved.Message = "the reference names a request that has not run yet";
				return resolved;
			}

			Json::Document current = results[position];
			const std::string rest = dot == std::string::npos ? "" : reference.substr(dot + 1);
			std::size_t cursor = 0;
			while (cursor < rest.size())
			{
				const std::size_t next = rest.find('.', cursor);
				const std::string segment = rest.substr(cursor, next == std::string::npos ? std::string::npos : next - cursor);
				cursor = next == std::string::npos ? rest.size() : next + 1;

				if (segment.empty())
				{
					resolved.Ok = false;
					resolved.Message = "a reference has an empty path segment";
					return resolved;
				}

				if (current.is_array())
				{
					if (!IsArrayIndex(segment))
					{
						resolved.Ok = false;
						resolved.Message = "the value at this point is an array";
						return resolved;
					}
					const std::size_t element = std::stoul(segment);
					if (element >= static_cast<std::size_t>(current.size()))
					{
						resolved.Ok = false;
						resolved.Message = "the array has no such element";
						return resolved;
					}
					current = current[element];
					continue;
				}

				if (!current.is_object())
				{
					resolved.Ok = false;
					resolved.Message = "the value at this point is neither an object nor an array";
					return resolved;
				}
				const auto member = current.find(segment);
				if (member == current.end())
				{
					resolved.Ok = false;
					resolved.Message = "the value has no key '" + segment + "'";
					return resolved;
				}
				current = *member;
			}

			resolved.Value = current;
			return resolved;
		}

		// Section 11.4.22: replaces every single-key `$ref` object anywhere in
		// `value`. The substitution happens before the inner schema is checked, so a
		// reference is what makes a request's params valid in the first place.
		//
		// A substituted document is returned rather than written in place: the params
		// come from a const request the caller still owns, and a copy is the only
		// place a reference can be replaced without touching it.
		Json::Document SubstituteDocument(
			const Json::Document& value, const std::vector<Json::Document>& results, ResolveResult& outProblem)
		{
			if (const Json::Document* reference = RefTarget(value))
			{
				const std::string name = reference->at("$ref").get<std::string>();
				const ResolveResult resolved = ResolveRef(name, results);
				if (!resolved.Ok)
				{
					outProblem.Message = "{\"$ref\": \"" + name + "\"}: " + resolved.Message;
					return Json::Document(nullptr);
				}
				return resolved.Value;
			}

			if (value.is_object())
			{
				Json::Document copy = Json::Document::object();
				for (auto it = value.begin(); it != value.end(); ++it)
				{
					Json::Document substituted = SubstituteDocument(it.value(), results, outProblem);
					if (!outProblem.Ok) return Json::Document(nullptr);
					copy[it.key()] = std::move(substituted);
				}
				return copy;
			}

			if (value.is_array())
			{
				Json::Document copy = Json::Document::array();
				for (const Json::Document& element : value)
				{
					Json::Document substituted = SubstituteDocument(element, results, outProblem);
					if (!outProblem.Ok) return Json::Document(nullptr);
					copy.push_back(std::move(substituted));
				}
				return copy;
			}

			return value;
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
					ResolveResult problem;
					const Json::Document substituted = SubstituteDocument(parsed[index].Params, results, problem);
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
