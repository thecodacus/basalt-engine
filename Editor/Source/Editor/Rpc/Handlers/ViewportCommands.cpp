// Section 11.4.12's viewport camera commands,
// Editor/Source/Editor/Rpc/Handlers/ViewportCommands.h.

#include "ViewportCommands.h"

#include "../../EditorCamera.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Panels/ViewportPanel.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "EntityRef.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace Basalt::Editor
{
	namespace
	{
		// Section 6.17's views, named the way the rest of the engine names them: the
		// reflection traits are what the toolbar combo and this answer share.
		std::string_view DebugViewName(DebugViewMode mode)
		{
			return Reflection::EnumName(mode);
		}

		std::vector<std::string> DebugViewNames()
		{
			std::vector<std::string> names;
			for (const std::string_view& name : Reflection::EnumTraits<DebugViewMode>::Names)
			{
				names.emplace_back(name);
			}
			return names;
		}

		// Section 11.4.12: the camera the viewport is looking through, which is the
		// editor's own unless a session is playing with Simulate off -- the same
		// condition ViewportPanel renders with.
		std::string ViewportCameraMode(EditorContext& context)
		{
			return context.IsPlaying() && !context.GetPlayOptions().Simulate ? "Primary" : "Editor";
		}

		RpcHandlerResult GetCamera(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			EditorContext& context = layer.GetContext();
			const EditorCamera& camera = context.GetCamera();

			Json::Document result = Json::Document::object();
			result["Mode"] = ViewportCameraMode(context);
			result["Position"] = Json::Document::array({ camera.GetPosition().x, camera.GetPosition().y, camera.GetPosition().z });
			result["Rotation"] =
				Json::Document::array({ static_cast<double>(camera.GetPitch()), static_cast<double>(camera.GetYaw()), 0.0 });
			result["FocalDistance"] = static_cast<double>(camera.GetFocalDistance());
			result["Target"] = Json::Document::array({ camera.GetFocalPoint().x, camera.GetFocalPoint().y, camera.GetFocalPoint().z });
			result["FieldOfView"] = static_cast<double>(camera.GetSettings().FieldOfView);
			result["NearClip"] = static_cast<double>(camera.GetSettings().NearClip);
			result["FarClip"] = static_cast<double>(camera.GetSettings().FarClip);
			const ViewportPanel* viewport = layer.GetViewportPanel();
			result["DebugView"] = viewport != nullptr ? std::string(DebugViewName(viewport->GetDebugView())) : "Lit";
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SetCamera(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			EditorCamera& camera = context.GetCamera();

			const glm::vec3 position =
				params.contains("Position") ? Json::ToVec3(params.at("Position"), "Position").GetValue() : camera.GetPosition();
			const float pitch =
				params.contains("Pitch") ? static_cast<float>(Json::ToFloat(params.at("Pitch"), "Pitch").GetValue()) : camera.GetPitch();
			const float yaw =
				params.contains("Yaw") ? static_cast<float>(Json::ToFloat(params.at("Yaw"), "Yaw").GetValue()) : camera.GetYaw();
			float focalDistance = params.contains("FocalDistance")
				? static_cast<float>(Json::ToFloat(params.at("FocalDistance"), "FocalDistance").GetValue())
				: camera.GetFocalDistance();

			if (params.contains("Target"))
			{
				// Section 11.4.12: a target places the camera so it looks at the point.
				// The camera keeps its orientation, so this moves the eye along the
				// focal ray rather than turning it, and a focal distance is the only way
				// to say how far back from the point the eye stands.
				const glm::vec3 target = Json::ToVec3(params.at("Target"), "Target").GetValue();
				const glm::vec3 forward = camera.GetForward();
				camera.SetPose(target - forward * focalDistance, pitch, yaw, focalDistance);
			}
			else
			{
				camera.SetPose(position, pitch, yaw, focalDistance);
			}

			const EditorCamera& applied = context.GetCamera();
			Json::Document result = Json::Document::object();
			result["Position"] = Json::Document::array({ applied.GetPosition().x, applied.GetPosition().y, applied.GetPosition().z });
			result["FocalDistance"] = static_cast<double>(applied.GetFocalDistance());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult Focus(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			Scene* scene = context.GetActiveScene();
			if (scene == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "there is no scene to focus in"));
			}
			const EntityRefResult resolved = ResolveEntityRef(*scene, params.at("Entity"));
			if (!resolved.Ok())
			{
				return RpcHandlerResult::FailedWith(resolved.Error);
			}

			// Section 11.4.12's `Padding` grows the box the camera frames. An entity
			// with no mesh has a box of a point, which the camera turns into a metre
			// around its centre (10-Editor.md section 10.3.13).
			Basalt::AABB bounds = layer.GetEntityBounds(resolved.Resolved);
			const glm::vec3 grow{ static_cast<float>(
				params.contains("Padding") ? Json::ToFloat(params.at("Padding"), "Padding").GetValue() : 0.1f) };
			bounds.Min -= grow;
			bounds.Max += grow;
			context.GetCamera().Focus(bounds);

			const glm::vec3 target = (bounds.Min + bounds.Max) * 0.5f;
			Json::Document result = Json::Document::object();
			result["Target"] = Json::Document::array({ target.x, target.y, target.z });
			result["FocalDistance"] = static_cast<double>(context.GetCamera().GetFocalDistance());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SetDebugView(EditorLayer& layer, const Json::Document& params)
		{
			ViewportPanel* viewport = layer.GetViewportPanel();
			if (viewport == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "the viewport panel has not been created"));
			}

			const std::string mode = params.at("Mode").get<std::string>();
			for (uint32_t value = 0; value <= static_cast<uint32_t>(DebugViewMode::Wireframe); ++value)
			{
				if (DebugViewName(static_cast<DebugViewMode>(value)) == mode)
				{
					viewport->SetDebugView(static_cast<DebugViewMode>(value));
					Json::Document result = Json::Document::object();
					result["Mode"] = mode;
					return RpcHandlerResult::Ok(std::move(result));
				}
			}
			return RpcHandlerResult::FailedWith(
				MakeRpcError(RpcErrorCode::ValidationFailed, "Mode must be one of section 6.17's debug views"));
		}
	} // namespace

	void RegisterViewportCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		RpcCommandInfo info;

		info.Method = "viewport.getCamera";
		info.Description = "The camera the viewport is looking through.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document cameraSchema = Json::Document::object();
		cameraSchema["properties"] = Json::Document::object();
		cameraSchema["properties"]["Mode"] = Schema::Enum({ "Editor", "Primary" });
		cameraSchema["properties"]["Position"] = Schema::Vector(3);
		cameraSchema["properties"]["Rotation"] = Schema::Vector(3);
		cameraSchema["properties"]["FocalDistance"] = Schema::Number(0.0, 1e6);
		cameraSchema["properties"]["Target"] = Schema::Vector(3);
		cameraSchema["properties"]["FieldOfView"] = Schema::Number(1.0, 179.0);
		cameraSchema["properties"]["DebugView"] = Schema::String();
		info.ResultSchema = cameraSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return GetCamera(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.setCamera";
		info.Description = "Places the editor camera.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Position", Schema::Vector(3))
								.Number("Pitch", -89.0, 89.0)
								.Number("Yaw", -360.0, 360.0)
								.Number("FocalDistance", 0.05, 100000.0)
								.Add("Target", Schema::Vector(3))
								.Build();
		info.Example = Json::Document::object();
		Json::Document setSchema = Json::Document::object();
		setSchema["properties"] = Json::Document::object();
		setSchema["properties"]["Position"] = Schema::Vector(3);
		setSchema["properties"]["FocalDistance"] = Schema::Number(0.0, 1e6);
		info.ResultSchema = setSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SetCamera(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.focus";
		info.Description = "Frames an entity in the viewport.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::Undoable));
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).Number("Padding", 0.0, 1000.0).Build();
		info.Example = Json::Document::object();
		Json::Document focusSchema = Json::Document::object();
		focusSchema["properties"] = Json::Document::object();
		focusSchema["properties"]["Target"] = Schema::Vector(3);
		focusSchema["properties"]["FocalDistance"] = Schema::Number(0.0, 1e6);
		info.ResultSchema = focusSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return Focus(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.setDebugView";
		info.Description = "Chooses the viewport's debug view (section 6.17).";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Enum("Mode", DebugViewNames(), true).Build();
		info.Example = Json::Document::object();
		info.Example["Mode"] = "Overdraw";
		Json::Document debugSchema = Json::Document::object();
		debugSchema["properties"] = Json::Document::object();
		debugSchema["properties"]["Mode"] = Schema::String();
		info.ResultSchema = debugSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SetDebugView(layer, params); });
	}
} // namespace Basalt::Editor
