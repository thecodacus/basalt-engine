// The `export` RPC namespace, Editor/Source/Editor/Rpc/Handlers/ExportCommands.h:
// section 11.4.20's `export.validate`.
//
// Validation is the whole of what an agent needs before it asks for an export, and
// the answer is the section's own messages rather than a summary: an E-code stops
// the pipeline, so the list the agent reads here is the list the pipeline would have
// stopped on.

#include "ExportCommands.h"

#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Export/Exporter.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/FileSystem/FileSystem.h"

#include <memory>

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
	}
} // namespace Basalt::Editor
