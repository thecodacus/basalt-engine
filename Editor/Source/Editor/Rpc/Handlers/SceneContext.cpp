// The `Context` resolution of section 11.3.4, Editor/Source/Editor/Rpc/Handlers/SceneContext.h.

#include "SceneContext.h"

#include "../../EditorContext.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"

namespace Basalt::Editor
{
	Result<ResolvedSceneContext> ResolveSceneContext(EditorContext& context, const Json::Document& params, const bool mutating)
	{
		SceneContext chosen = context.IsPlaying() ? SceneContext::Play : SceneContext::Edit;
		if (const Json::Document* asked = Json::FindMember(params, "Context"))
		{
			const Result<std::string> name = Json::ToString(*asked, "Context");
			if (name.IsError())
			{
				return MakeError(ErrorCode::ValidationFailed, "{}", name.GetError().Message);
			}
			const std::string& asked4name = name.GetValue();
			if (asked4name == "Edit")
			{
				chosen = SceneContext::Edit;
			}
			else if (asked4name == "Play")
			{
				chosen = SceneContext::Play;
			}
			else
			{
				return MakeError(ErrorCode::ValidationFailed, "Context is 'Edit' or 'Play', not '{}'", asked4name);
			}
		}

		if (chosen == SceneContext::Play && !context.IsPlaying())
		{
			// §11.3.4: there is nothing to read in play mode when the editor is not
			// in it. An agent that asked for Play in Edit made a mistake, not a
			// request the editor could half-honour.
			return MakeError(ErrorCode::InvalidState, "the editor is in Edit; Context Play needs play mode");
		}

		if (mutating && chosen == SceneContext::Edit && context.IsPlaying())
		{
			return MakeError(ErrorCode::InvalidState, "stop play mode first, or write with Context Play");
		}

		Scene* scene = context.GetScene(chosen);
		if (scene == nullptr)
		{
			if (chosen == SceneContext::Play) return MakeError(ErrorCode::InvalidState, "play mode has no scene");
			return MakeError(ErrorCode::InvalidState, "no scene is open");
		}

		return ResolvedSceneContext{ scene, chosen };
	}

	Json::Document ContextParamSchema()
	{
		Json::Document schema = Schema::Enum({ "Edit", "Play" });
		schema["description"] = "Which scene to act on. Default: Play while playing, otherwise Edit (§11.3.4).";
		return schema;
	}
} // namespace Basalt::Editor
