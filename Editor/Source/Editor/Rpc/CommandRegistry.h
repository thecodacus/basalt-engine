// The command registry, docs/design/11-AgentControl.md section 11.2.1.
//
// One registry feeds all three front-ends -- the HTTP server, the generated
// `Docs/AgentCommands.md` and the MCP tool list -- so they cannot drift. Every
// command is registered once at start-up and the registry is immutable after
// that, which is what lets the HTTP worker threads validate params against the
// schemas without a lock (section 11.2.1).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "RpcError.h"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	class EditorContext;

	// Section 11.2.1's bit set. The single letters of section 11.3.6 are these.
	enum class RpcCommandFlag : uint32_t
	{
		None = 0,
		Mutating = 1u << 0,             // M
		Undoable = 1u << 1,             // U
		RequiresProject = 1u << 2,      // P
		EditOnly = 1u << 3,             // E
		RequiresPlay = 1u << 4,         // R
		FrameSpanning = 1u << 5,        // F
		ReturnsJob = 1u << 6,           // J
		AllowedInAtomicBatch = 1u << 7, // A
	};

	// The flags of one command as a plain mask. A bit set rather than an
	// enum class so a command can be declared with `M | P` and so the mask can
	// be stored and compared without wrapping it.
	using RpcCommandFlags = uint32_t;

	[[nodiscard]] constexpr RpcCommandFlags operator|(RpcCommandFlags left, RpcCommandFlag right)
	{
		return left | static_cast<RpcCommandFlags>(right);
	}
	[[nodiscard]] constexpr RpcCommandFlags operator|(RpcCommandFlag left, RpcCommandFlag right)
	{
		return static_cast<RpcCommandFlags>(left) | static_cast<RpcCommandFlags>(right);
	}
	[[nodiscard]] constexpr RpcCommandFlags operator&(RpcCommandFlags left, RpcCommandFlag right)
	{
		return left & static_cast<RpcCommandFlags>(right);
	}
	[[nodiscard]] constexpr bool HasFlag(RpcCommandFlags flags, RpcCommandFlag flag)
	{
		return (flags & static_cast<RpcCommandFlags>(flag)) != 0;
	}

	// What a frame-spanning handler answers on each of its continuation calls
	// (section 11.2.4 flag F). A job that has not finished answers Pending and the
	// dispatcher calls again next frame; a finished job answers its document, and a
	// failed job or a wait that ran out answers a wire error -- `JobFailed` and
	// `Timeout` (section 11.4.21) have no engine ErrorCode behind them, which is why
	// the object travels here rather than an Error.
	struct ContinuationAnswer
	{
		enum class Kind
		{
			Pending,
			Value,
			Error
		};

		Kind Which = Kind::Pending;
		Json::Document Value;
		RpcErrorObject Error;

		[[nodiscard]] static ContinuationAnswer PendingAnswer() { return ContinuationAnswer{}; }

		[[nodiscard]] static ContinuationAnswer ValueAnswer(Json::Document document)
		{
			ContinuationAnswer answer;
			answer.Which = Kind::Value;
			answer.Value = std::move(document);
			return answer;
		}

		[[nodiscard]] static ContinuationAnswer FailedAnswer(RpcErrorObject error)
		{
			ContinuationAnswer answer;
			answer.Which = Kind::Error;
			answer.Error = std::move(error);
			return answer;
		}
	};

	// `FrameContinuation` rather than `Continuation`: the dispatcher has a struct of
	// that name for the pending call it holds.
	using FrameContinuation = std::function<ContinuationAnswer(EditorContext&)>;

	// Section 11.2.1's RpcHandlerResult. A handler either finishes now, with a
	// value or an error, or returns Pending with a continuation the dispatcher
	// calls once per frame until it produces an answer.
	enum class RpcStatus : uint8_t
	{
		Completed = 0,
		Pending,
	};

	struct RpcHandlerResult
	{
		RpcStatus Status = RpcStatus::Completed;
		// The result, or the error. Read when `Status` is Completed.
		//
		// Default-constructed holding an error, because Result<T> has no default
		// constructor: a handler that reported Completed without a value would
		// otherwise read a value that was never written, and -32603 with this
		// message is the honest answer to that bug.
		Result<Json::Document> Value{ MakeError(ErrorCode::Unknown, "handler returned no result") };
		// Called once per frame while Pending. A Pending answer means "still not
		// done"; the other two complete the request.
		FrameContinuation Frame;
		// A wire error the handler named itself, sent instead of one mapped from
		// `Value`'s error. Section 11.3.2's Ambiguous has to carry
		// `data.Candidates`, and the engine's Error has no room for data by design
		// (03 section 3.1.3: a code and a message).
		std::optional<RpcErrorObject> WireError;

		// The ways a handler answers. Written out here so a handler reads as
		// `return RpcHandlerResult::Failed(...);`.
		[[nodiscard]] static RpcHandlerResult Ok(Json::Document value);
		// Takes the engine error by reference: a handler has one and copies it into the
		// result, so a by-value parameter would move it in and copy it again, and the
		// analyser reads that copy out of `Result`'s variant as an uninitialised code.
		[[nodiscard]] static RpcHandlerResult Failed(const Error& error);
		// A failure whose wire form is not the mapping of an engine code: a code
		// that exists only on the wire, or one that carries data of its own.
		[[nodiscard]] static RpcHandlerResult FailedWith(RpcErrorObject error);
		[[nodiscard]] static RpcHandlerResult Deferred(FrameContinuation continuation);

		// A deferred handler's own answer: the request stays open, and the answer says
		// whether the work is done yet.
		[[nodiscard]] static RpcHandlerResult Continue(ContinuationAnswer answer);
	};

	// Section 11.2.1's handler: params are already schema-validated and have had
	// their reserved `_timeoutMs` stripped.
	using RpcHandler = std::function<RpcHandlerResult(EditorContext&, const Json::Document&)>;

	// Section 11.2.1's RpcCommandInfo. The three schemas are JSON Schema draft
	// 2020-12 objects; `Example` is required, because it is what the generated
	// reference shows and an example nobody wrote is an example nobody checked.
	struct RpcCommandInfo
	{
		std::string Method;
		std::string Description;
		Json::Document ParamsSchema = Json::Document::object();
		Json::Document ResultSchema = Json::Document::object();
		Json::Document Example = Json::Document::object();
		RpcCommandFlags Flags = 0;
	};

	// All commands, registered at start-up (section 10.1.1 step 2) and read from
	// any thread afterwards.
	class CommandRegistry
	{
	public:
		// Start-up only. A duplicate method is a programming error and fails the
		// verify: two handlers for one name would make the registry's answer
		// depend on registration order.
		void Register(RpcCommandInfo info, RpcHandler handler);

		// Null when the method is not registered. The pointers stay valid for the
		// life of the registry, which is the point of registering at start-up.
		[[nodiscard]] const RpcCommandInfo* Find(std::string_view method) const;
		[[nodiscard]] const RpcHandler* FindHandler(std::string_view method) const;

		// Sorted by method. `nameSpace` is the part before the first dot
		// ("entity"); empty lists every command.
		[[nodiscard]] std::vector<const RpcCommandInfo*> List(std::string_view nameSpace = {}) const;

		[[nodiscard]] size_t GetCount() const { return m_Commands.size(); }

		// Section 11.2.1's per-method counters, which the coverage gate of
		// section 13.6 reads. The dispatcher records once a request has been
		// answered, whether it was answered now or over a frame continuation.
		void RecordCall(std::string_view method, bool success);
		struct CallCount
		{
			uint64_t Calls = 0;
			uint64_t Failures = 0;
		};
		[[nodiscard]] CallCount GetCallCount(std::string_view method) const;
		// Methods with no call recorded, in registration order. The coverage gate
		// fails on a non-empty list.
		[[nodiscard]] std::vector<std::string> GetUncalledMethods() const;

		// Whether this registry contributes to the process-wide coverage gate of
		// 13-Testing.md section 13.6.3. On by default: the gate is about the commands
		// the editor serves, and a test that builds a registry of its own to exercise
		// the dispatcher's queue, its busy check or its frame continuations invents
		// commands no agent can ever call. Such a test turns this off rather than
		// inventing calls for its own scaffolding.
		void SetCoverageTracked(bool tracked) { m_CoverageTracked = tracked; }
		[[nodiscard]] bool IsCoverageTracked() const { return m_CoverageTracked; }

		// Section 11.2.3: up to three registered methods within edit distance 3 of
		// a method that does not exist, so "entiy.create" still tells the agent
		// what it meant.
		[[nodiscard]] std::vector<std::string> Suggest(std::string_view method) const;

	private:
		struct Entry
		{
			RpcCommandInfo Info;
			RpcHandler Handler;
		};

		// Ordered by method, so List is sorted without a second sort and the
		// generated docs come out in the order the reference lists them.
		std::map<std::string, Entry> m_Commands;
		std::map<std::string, CallCount> m_Calls;
		bool m_CoverageTracked = true;
	};
} // namespace Basalt::Editor
