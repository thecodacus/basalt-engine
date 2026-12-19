// The `editor.*` commands, Editor/Source/Editor/Rpc/Handlers/EditorCommands.h.

#include "EditorCommands.h"

#include "../../Commands/UndoStack.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Selection.h"
#include "../CommandRegistry.h"
#include "../RpcDispatcher.h"
#include "../RpcProtocol.h"
#include "../SchemaBuilder.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Scene.h"

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.2's Time: second-resolution UTC, the spelling every Time on
		// the wire shares except engine.ping's.
		std::string TimeOf(const std::chrono::system_clock::time_point time)
		{
			return FormatUtcTime(time);
		}

		// The description of the entry at `position`, which is what section 11.4.2
		// reports: the entry an undo took back or a redo re-applied, not the one the
		// cursor landed on. Read before the operation moves the cursor.
		std::string DescriptionAt(const UndoStack& undo, size_t position)
		{
			const std::deque<UndoEntry>& entries = undo.GetEntries();
			if (position >= entries.size()) return std::string();
			const UndoEntry& entry = entries[position];
			return entry.Command != nullptr ? entry.Command->GetDescription() : std::string();
		}

		RpcHandlerResult EditorUndo(EditorContext& context, const Json::Document& params)
		{
			(void)params;
			UndoStack& undo = context.GetUndoStack();
			if (!undo.CanUndo()) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "nothing to undo"));

			const std::string description = DescriptionAt(undo, undo.GetCursor() - 1);
			const Result<uint64_t> index = undo.Undo(context);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = index.GetValue();
			result["Description"] = description;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EditorRedo(EditorContext& context, const Json::Document& params)
		{
			(void)params;
			UndoStack& undo = context.GetUndoStack();
			if (!undo.CanRedo()) return RpcHandlerResult::Failed(MakeError(ErrorCode::InvalidState, "nothing to redo"));

			// The entry about to be re-applied sits at the cursor.
			const std::string description = DescriptionAt(undo, undo.GetCursor());
			const Result<uint64_t> index = undo.Redo(context);
			if (index.IsError()) return RpcHandlerResult::Failed(index.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = index.GetValue();
			result["Description"] = description;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EditorUndoTo(EditorContext& context, const Json::Document& params)
		{
			UndoStack& undo = context.GetUndoStack();
			const uint64_t requested = params.at("UndoIndex").get<std::uint64_t>();
			const uint64_t before = undo.GetCurrentIndex();
			const Result<void> done = undo.UndoTo(requested, context);
			if (done.IsError()) return RpcHandlerResult::Failed(done.GetError());

			Json::Document result = Json::Document::object();
			result["UndoIndex"] = undo.GetCurrentIndex();
			// Saturating: UndoTo never walks upwards, so this cannot go negative.
			result["Undone"] = before > undo.GetCurrentIndex() ? before - undo.GetCurrentIndex() : 0;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EditorHistory(EditorContext& context, const Json::Document& params)
		{
			const size_t limit = params.contains("Limit") ? params.at("Limit").get<size_t>() : 50;
			const std::deque<UndoEntry>& entries = context.GetUndoStack().GetEntries();
			const size_t cursor = context.GetUndoStack().GetCursor();

			Json::Document list = Json::Document::array();
			// Newest first, from the top of the stack down (section 11.4.2's example:
			// Current 41 with entry 42 listed above it as Applied false). The entries
			// at and above the cursor are redoable, and `Applied` is what says so.
			size_t taken = 0;
			for (size_t position = entries.size(); position > 0 && taken < limit; --position)
			{
				const UndoEntry& entry = entries[position - 1];
				Json::Document row = Json::Document::object();
				row["Index"] = entry.Index;
				row["Description"] = entry.Command != nullptr ? entry.Command->GetDescription() : std::string();
				row["Source"] = CommandSourceToString(entry.Source);
				row["Time"] = TimeOf(entry.WallTime);
				row["Applied"] = position <= cursor;
				list.push_back(std::move(row));
				++taken;
			}

			Json::Document result = Json::Document::object();
			result["Current"] = context.GetUndoStack().GetCurrentIndex();
			result["Base"] = context.GetUndoStack().GetBaseIndex();
			result["Entries"] = std::move(list);
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EditorQuit(EditorLayer& layer, const Json::Document& params)
		{
			const bool force = params.contains("Force") && params.at("Force").is_boolean() && params.at("Force").get<bool>();
			// Section 11.4.2: the reply is what the caller waits for, and the close
			// happens at the end of the frame -- the dispatcher is still answering
			// requests on this very thread, so it cannot be stopped from inside a
			// handler.
			const Result<void> quit = layer.RequestQuit(force);
			if (quit.IsError()) return RpcHandlerResult::Failed(quit.GetError());

			Json::Document result = Json::Document::object();
			result["Queued"] = true;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EditorSetLogLevel(EditorContext& context, const Json::Document& params)
		{
			(void)context;
			const std::string name = params.at("Level").get<std::string>();
			LogLevel level = LogLevel::Info;
			if (name == "Trace")
				level = LogLevel::Trace;
			else if (name == "Warn")
				level = LogLevel::Warn;
			else if (name == "Error")
				level = LogLevel::Error;
			else if (name != "Info")
				// The schema refuses anything else before a handler runs, so this is
				// a schema that drifted from the code -- which is worth an error rather
				// than a silent Info.
				return RpcHandlerResult::Failed(MakeError(ErrorCode::ValidationFailed, "unknown log level '{}'", name));

			const std::string previous = LogLevelToString(Log::GetLevel());
			Log::SetLevel(level);
			Json::Document result = Json::Document::object();
			result["Previous"] = previous;
			result["Level"] = name;
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult EditorGetState(EditorLayer& layer, EditorContext& context, const Json::Document& params)
		{
			(void)params;
			Json::Document scene = Json::Document();
			if (context.GetEditScene() != nullptr)
			{
				scene = Json::Document::object();
				const AssetHandle handle = context.GetEditSceneHandle();
				scene["Handle"] = handle.IsValid() ? handle.ToString() : Json::Document();
				const std::filesystem::path& path = context.GetEditScenePath();
				scene["Path"] = path.empty() ? Json::Document() : Json::Document(FileSystem::ToUtf8(path));
				scene["Dirty"] = context.GetUndoStack().IsDirty();
			}

			Json::Document selection = Json::Document::array();
			for (const UUID& id : context.GetSelection().GetAll())
				selection.push_back(id.ToString());

			Json::Document result = Json::Document::object();
			result["PlayState"] = std::string(PlayStateToString(context.GetPlayState()));
			result["Scene"] = std::move(scene);
			result["Selection"] = std::move(selection);
			// Section 11.6's jobs do not exist until M10.5, and an agent reading a
			// number that is always zero is better off than reading a field that is
			// missing.
			result["RunningJobs"] = 0;
			RpcDispatcher* dispatcher = layer.GetRpcDispatcher();
			result["AgentPaused"] = dispatcher != nullptr && dispatcher->IsPaused();
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterEditorCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		// Section 11.4.2: M, P and E. Not U -- undoing an undo is not undoable.
		const auto editOnly = RpcCommandFlag::Mutating | RpcCommandFlag::RequiresProject | RpcCommandFlag::EditOnly;

		RpcCommandInfo info;
		info.Method = "editor.undo";
		info.Description = "Undoes the last edit and reports the undo index it landed on.";
		info.Flags = editOnly;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document undoResult = Json::Document::object();
		undoResult["type"] = "object";
		undoResult["properties"] = Json::Document::object();
		undoResult["properties"]["UndoIndex"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		undoResult["properties"]["Description"] = Schema::String();
		info.ResultSchema = undoResult;
		registry.Register(std::move(info), &EditorUndo);

		info = RpcCommandInfo{};
		info.Method = "editor.redo";
		info.Description = "Re-applies the last undone edit.";
		info.Flags = editOnly;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		info.ResultSchema = undoResult;
		registry.Register(std::move(info), &EditorRedo);

		info = RpcCommandInfo{};
		info.Method = "editor.undoTo";
		info.Description = "Undoes back to an undo index.";
		info.Flags = editOnly;
		info.ParamsSchema = ParamsSchemaBuilder().Integer("UndoIndex", 0, std::numeric_limits<std::int64_t>::max(), true).Build();
		info.Example = Json::Document::object();
		info.Example["UndoIndex"] = 30;
		Json::Document undoToResult = Json::Document::object();
		undoToResult["type"] = "object";
		undoToResult["properties"] = Json::Document::object();
		undoToResult["properties"]["UndoIndex"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		undoToResult["properties"]["Undone"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		info.ResultSchema = std::move(undoToResult);
		registry.Register(info, &EditorUndoTo);

		info = RpcCommandInfo{};
		info.Method = "editor.history";
		info.Description = "The undo history, newest first.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::RequiresProject);
		info.ParamsSchema = ParamsSchemaBuilder().Integer("Limit", 1, 500).Build();
		info.Example = Json::Document::object();
		info.Example["Limit"] = 2;
		Json::Document entrySchema = Json::Document::object();
		entrySchema["type"] = "object";
		entrySchema["properties"] = Json::Document::object();
		entrySchema["properties"]["Index"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		entrySchema["properties"]["Description"] = Schema::String();
		entrySchema["properties"]["Source"] = Schema::Enum({ "UI", "Rpc", "Internal" });
		entrySchema["properties"]["Time"] = Schema::String();
		entrySchema["properties"]["Applied"] = Schema::Boolean();
		Json::Document historyResult = Json::Document::object();
		historyResult["type"] = "object";
		historyResult["properties"] = Json::Document::object();
		historyResult["properties"]["Current"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		historyResult["properties"]["Base"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		historyResult["properties"]["Entries"] = Schema::List(std::move(entrySchema));
		info.ResultSchema = std::move(historyResult);
		registry.Register(info, &EditorHistory);

		info = RpcCommandInfo{};
		info.Method = "editor.quit";
		info.Description = "Closes the editor at the end of the frame.";
		info.Flags = static_cast<RpcCommandFlags>(RpcCommandFlag::Mutating);
		info.ParamsSchema = ParamsSchemaBuilder().Boolean("Force").Build();
		info.Example = Json::Document::object();
		info.Example["Force"] = true;
		Json::Document quitResult = Json::Document::object();
		quitResult["type"] = "object";
		quitResult["properties"] = Json::Document::object();
		quitResult["properties"]["Queued"] = Schema::Boolean();
		info.ResultSchema = std::move(quitResult);
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return EditorQuit(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "editor.setLogLevel";
		info.Description = "Sets the minimum level the console and the log file keep.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().Enum("Level", { "Trace", "Info", "Warn", "Error" }, true).Build();
		info.Example = Json::Document::object();
		info.Example["Level"] = "Trace";
		Json::Document levelResult = Json::Document::object();
		levelResult["type"] = "object";
		levelResult["properties"] = Json::Document::object();
		levelResult["properties"]["Previous"] = Schema::String();
		levelResult["properties"]["Level"] = Schema::String();
		info.ResultSchema = std::move(levelResult);
		registry.Register(info, &EditorSetLogLevel);

		info = RpcCommandInfo{};
		info.Method = "editor.getState";
		info.Description = "Play state, the open scene, the selection and whether the agent interface is paused.";
		info.Flags = 0;
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document sceneSchema = Json::Document::object();
		sceneSchema["type"] = "object";
		sceneSchema["properties"] = Json::Document::object();
		sceneSchema["properties"]["Handle"] = Schema::Uuid();
		sceneSchema["properties"]["Path"] = Schema::AssetsPath();
		sceneSchema["properties"]["Dirty"] = Schema::Boolean();
		Json::Document stateResult = Json::Document::object();
		stateResult["type"] = "object";
		stateResult["properties"] = Json::Document::object();
		stateResult["properties"]["PlayState"] = Schema::Enum({ "Edit", "Playing", "Paused" });
		stateResult["properties"]["Scene"] = Schema::Nullable(Schema::FreeFormObject());
		stateResult["properties"]["Selection"] = Schema::List(Schema::Uuid());
		stateResult["properties"]["RunningJobs"] = Schema::Integer(0, std::numeric_limits<std::int64_t>::max());
		stateResult["properties"]["AgentPaused"] = Schema::Boolean();
		info.ResultSchema = std::move(stateResult);
		registry.Register(
			info, [&layer](EditorContext& context, const Json::Document& params) { return EditorGetState(layer, context, params); });
	}
} // namespace Basalt::Editor
