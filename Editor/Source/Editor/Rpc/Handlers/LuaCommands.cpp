// The `lua` RPC namespace, Editor/Source/Editor/Rpc/Handlers/LuaCommands.h:
// section 11.4.15's `lua.eval`.
//
// The chunk is compiled, watched and converted by section 9.7.3's `Evaluate`, which
// the session owns; what happens here is the section 11.3.4 context rules around
// it, the `Logs` the chunk printed, and the section 11.3.5 `ScriptError` the
// failure turns into.

#include "LuaCommands.h"

#include "../../EditorContext.h"
#include "../../Project/Project.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Basalt/Scripting/ScriptEval.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.15's bound on a chunk.
		constexpr std::uint64_t MaxCodeBytes = 1ULL * 1024 * 1024;
		// The chunk name section 9.7.3 step 1 compiles under.
		constexpr std::string_view EvalChunkName = "eval";

		RpcHandlerResult LuaEval(EditorContext& context, const Json::Document& params)
		{
			if (context.GetActiveProject() == nullptr)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "no project is open"));

			const std::string code = params.at("Code").get<std::string>();
			if (code.size() > MaxCodeBytes)
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "Code is larger than {} bytes", MaxCodeBytes));

			// Section 11.3.4: `Play` while the editor is playing, `Edit` otherwise.
			const bool playing = context.IsPlaying();
			std::string requestedContext = playing ? "Play" : "Edit";
			if (params.contains("Context")) requestedContext = params.at("Context").get<std::string>();

			if (requestedContext == "Edit")
			{
				// NOTE (X685): section 9.7.3's last paragraph asks for a temporary
				// read-only VM bound to the edit scene, in which every setter, `Create*`,
				// `Destroy`, `Instantiate`, `Load`, physics, audio and input call raises
				// "read-only in Edit context". That VM does not exist: it needs a session
				// VM with the engine API bound and every mutating entry point wrapped, and
				// until it does, answering InvalidState names the gap instead of pretending
				// the chunk ran. An agent reads the edit scene through `scene.*`,
				// `entity.*` and `component.get`, which are undoable by construction.
				return RpcHandlerResult::FailedWith(
					RpcInvalidState("Edit", "the read-only Edit context is not implemented; play the game and pass Context \"Play\""));
			}

			RuntimeSession* const session = context.GetSession();
			if (session == nullptr || !playing)
				return RpcHandlerResult::FailedWith(RpcInvalidState("Edit", "Context \"Play\" needs a running session"));

			// Section 11.4.15's `Logs`: everything the chunk printed. The engine's log
			// ring is what a script line lands in, so the run is bracketed with the
			// sequence it starts after and the script records after that are the chunk's
			// own -- nothing else can write a script record while the handler holds the
			// main thread.
			const uint64_t before = Basalt::Log::GetLatestSequence();

			Scripting::ScriptEvalFailure failure;
			const Result<Json::Document> evaluated = session->Evaluate(code, &failure);

			Json::Document logs = Json::Document::array();
			for (const LogRecord& record : Basalt::Log::Query(before, LogLevel::Trace, 5000).Records)
			{
				if (record.Source != LogSource::Script) continue;
				logs.push_back(record.Message);
			}

			if (evaluated.IsError())
			{
				// Section 11.3.5's `ScriptError`: the file is the chunk name of section
				// 9.7.3 step 1, and the traceback is the one the VM rendered.
				RpcErrorObject error = MakeRpcError(RpcErrorCode::ScriptError, failure.Message);
				error.Data["File"] = std::string(EvalChunkName);
				error.Data["Line"] = static_cast<int>(failure.Line);
				error.Data["Traceback"] = failure.Traceback;
				return RpcHandlerResult::FailedWith(std::move(error));
			}

			Json::Document result = Json::Document::object();
			result["Result"] = evaluated.GetValue();
			result["Logs"] = std::move(logs);
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterLuaCommands(CommandRegistry& registry)
	{
		RpcCommandInfo info;
		info.Method = "lua.eval";
		info.Description = "Runs a Lua chunk in the session's VM and returns what it gave back.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().String("Code", true).Enum("Context", { "Edit", "Play" }).Build();
		info.Example = Json::Document::object();
		info.Example["Code"] = "return Scene.FindByName('Board') ~= nil";
		Json::Document schema = Json::Document::object();
		// Whatever a chunk returns, so the honest description is section 9.7.3's own
		// conversion table: any JSON value, or none.
		schema["properties"]["Result"] = Schema::Nullable(
			Schema::AnyOf({ Schema::String(), Schema::Number(-1e308, 1e308), Schema::Boolean(), Schema::FreeFormObject() }));
		schema["properties"]["Logs"] = Schema::List(Schema::String());
		info.ResultSchema = std::move(schema);
		registry.Register(info, [](EditorContext& context, const Json::Document& params) { return LuaEval(context, params); });
	}
} // namespace Basalt::Editor
