// RenderScene, docs/design/06-Renderer.md section 6.4.3.
//
// The extraction output: everything the passes need, as plain data, gathered
// once per frame on the main thread by Scene::BuildRenderScene (section
// 6.4.4) and read by SceneRenderer (section 6.6.1).
//
// Every pointer here is NON-OWNING and valid for the frame only. The caller
// that fills the scene holds the Refs; SceneRenderer keeps them alive for as
// long as the scene it was handed (section 6.1.6). Nothing in this header
// reaches into the ECS, which is why the renderer never has to (section 6.1.6).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Scene/Components.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt
{
	class Font;
	class Material;
	class Mesh;

	// What the passes draw instead of the lit result (section 6.17). The
	// values are part of the shader contract: ViewConstants.DebugView.
	enum class DebugViewMode : uint32_t
	{
		Lit = 0,
		Normals = 1,
		AmbientOcclusion = 2,
		ShadowCascades = 3,
		Overdraw = 4,
		Wireframe = 5
	};
	// The names are the goldens' and the RPC's, not the shader's: the enum values
	// are what the shader contract fixes, and `Renderer: golden coverage` builds
	// the name of every view's golden from this table.
	BS_REFLECT_ENUM(DebugViewMode, "Lit", "Normals", "AmbientOcclusion", "ShadowCascades", "Overdraw", "Wireframe")

	// One camera the frame is rendered from (section 6.4.3).
	struct RenderCamera
	{
		glm::mat4 View{ 1.0f };
		// Built with Math::*ReversedZ (section 6.1.2), so depth runs 1 at the
		// near plane to 0 at the far plane.
		//
		// Extraction always replaces it. The identity default is only a starting
		// value: its frustum is degenerate, so a RenderScene that never saw a
		// camera culls everything rather than drawing it from nowhere.
		glm::mat4 Projection{ 1.0f };
		glm::vec3 Position{ 0.0f, 0.0f, 0.0f };
		// World, unit length.
		glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
		bool IsOrthographic = false;
		// Radians.
		float VerticalFov = 1.0471976f;
		// Metres; the visible vertical extent.
		float OrthographicHeight = 10.0f;
		float NearClip = 0.1f;
		float FarClip = 1000.0f;
		float AspectRatio = 16.0f / 9.0f;
		// Linear; used when there is no skybox.
		glm::vec4 ClearColor{ 0.1f, 0.1f, 0.1f, 1.0f };
	};

	// The per-item flags of section 6.4.3, a uint8 bit set.
	namespace MeshItemFlags
	{
		constexpr uint8_t CastShadows = 1 << 0;
		constexpr uint8_t ReceiveShadows = 1 << 1;
		// Set when determinant(mat3(World)) < 0: the item's winding is flipped
		// and it is drawn with a mirrored pipeline variant (section 6.4.6).
		constexpr uint8_t Mirrored = 1 << 2;

		// The default of RenderMeshItem::Flags.
		constexpr uint8_t Default = CastShadows | ReceiveShadows;
	}

	// One submesh of one entity (section 6.4.3).
	struct RenderMeshItem
	{
		const Mesh* MeshAsset = nullptr;
		uint32_t SubmeshIndex = 0;
		// Never null after extraction: it is always the slot material, the
		// mesh's default or the built-in DefaultLit (section 6.4.4 step 2).
		const Material* MaterialAsset = nullptr;
		glm::mat4 World{ 1.0f };
		// Frame-local id; 0 means the entity is not pickable.
		uint32_t PickId = 0;
		uint8_t Flags = MeshItemFlags::Default;
	};

	// Section 6.4.3. Every field is always written by extraction, so a pass
	// never has to test for "unset".
	struct RenderDirectionalLight
	{
		// Normalised, world. Points from the scene towards the sun.
		glm::vec3 DirectionToLight{ 0.0f, 0.0f, 1.0f };
		// Linear.
		glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
		float Intensity = 0.0f;
		bool CastShadows = false;
		// Metres, 1..1000.
		float ShadowDistance = 100.0f;
		// 1..4. The first light with CastShadows owns the cascades.
		uint32_t CascadeCount = 4;
		// Radians, from DirectionalLightComponent::LightSize in degrees;
		// 0 means hard shadows.
		float AngularDiameter = 0.0f;
		// Normalised light-space depth of the cascade.
		float ShadowBias = 0.0f;
		// Shadow-map texels.
		float NormalBias = 0.0f;
	};

	struct RenderPointLight
	{
		glm::vec3 Position{ 0.0f, 0.0f, 0.0f };
		glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
		float Intensity = 0.0f;
		float Range = 0.0f;
		float SourceRadius = 0.0f;
		bool CastShadows = false;
	};

	struct RenderSpotLight
	{
		glm::vec3 Position{ 0.0f, 0.0f, 0.0f };
		// World, unit.
		glm::vec3 Direction{ 0.0f, 0.0f, -1.0f };
		glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
		float Intensity = 0.0f;
		float Range = 0.0f;
		// Radians, half-angles.
		float InnerAngle = 0.0f;
		float OuterAngle = 0.0f;
		float SourceRadius = 0.0f;
		bool CastShadows = false;
	};

	// Section 6.4.3.
	struct RenderEnvironment
	{
		// Null means no sky, so ambient comes from AmbientColor.
		const class EnvironmentMap* Map = nullptr;
		float Intensity = 1.0f;
		// Radians, yaw.
		float Rotation = 0.0f;
		bool ShowSkybox = true;
		// 0..1.
		float SkyboxBlur = 0.0f;
		// SceneSettings.AmbientColor, linear.
		glm::vec3 AmbientColor{ 0.0f, 0.0f, 0.0f };
	};

	// PostProcessComponent with its units converted (section 6.4.3).
	struct RenderPostProcess
	{
		ExposureMode Exposure = ExposureMode::Auto;
		float ExposureCompensation = 0.0f;
		float ManualExposure = 0.0f;
		float AdaptationSpeed = 1.5f;
		bool Bloom = true;
		float BloomIntensity = 0.04f;
		bool AmbientOcclusion = true;
		float AORadius = 0.5f;
		float AOIntensity = 1.0f;
		TonemapperType ToneMapper = TonemapperType::ACES;
		AntiAliasingMode AA = AntiAliasingMode::FXAA;
		float Vignette = 0.0f;
	};

	// Section 6.4.3.
	struct RenderWorldText
	{
		const Font* FontAsset = nullptr;
		// UTF-8.
		std::string Text;
		glm::mat4 World{ 1.0f };
		// Metres, the line height.
		float WorldSize = 0.5f;
		bool Billboard = true;
		glm::vec4 Color{ 1.0f, 1.0f, 1.0f, 1.0f };
		TextAnchor Anchor = TextAnchor::TopLeft;
		TextAlignment Alignment = TextAlignment::Left;
		uint32_t PickId = 0;
	};

	// Section 6.13.3's screen-space text: a TextComponent whose Space is Screen.
	// The SceneRenderer submits these to the OverlayRenderer in entity creation
	// order, before the Lua UI calls of the same frame.
	struct RenderScreenText
	{
		const Font* FontAsset = nullptr;
		// UTF-8.
		std::string Text;
		// Logical pixels (section 6.13).
		float Size = 32.0f;
		glm::vec4 Color{ 1.0f, 1.0f, 1.0f, 1.0f };
		TextAnchor Anchor = TextAnchor::TopLeft;
		TextAlignment Alignment = TextAlignment::Left;
		glm::vec2 Offset{ 0.0f, 0.0f };
		// Entity creation index, so two components do not swap places between
		// frames when the scene's iteration order does.
		uint64_t CreationIndex = 0;
	};

	// The whole frame's input, section 6.4.3.
	struct RenderScene
	{
		RenderCamera Camera;
		std::vector<RenderMeshItem> Meshes;
		// At most 4 are used; the first with CastShadows owns the cascades.
		std::vector<RenderDirectionalLight> DirectionalLights;
		std::vector<RenderPointLight> PointLights;
		std::vector<RenderSpotLight> SpotLights;
		RenderEnvironment Environment;
		RenderPostProcess PostProcess;
		std::vector<RenderWorldText> WorldTexts;
		std::vector<RenderScreenText> ScreenTexts;
		// Pick id to entity. Index 0 is invalid, so a PickId of 0 means "not
		// pickable" and the first entity is id 1.
		std::vector<UUID> PickIdToEntity;
		DebugViewMode DebugView = DebugViewMode::Lit;
		// Unscaled seconds: exposure adaptation and debug line lifetimes.
		float DeltaTime = 0.0f;
		double Time = 0.0;
		// True on scene start or a camera cut: auto exposure snaps
		// (section 6.10.3).
		bool ResetTemporalState = false;

		// Clears every vector and keeps its capacity, so a steady frame count
		// does not reallocate.
		void Clear()
		{
			Camera = RenderCamera{};
			Meshes.clear();
			DirectionalLights.clear();
			PointLights.clear();
			SpotLights.clear();
			Environment = RenderEnvironment{};
			PostProcess = RenderPostProcess{};
			WorldTexts.clear();
			PickIdToEntity.clear();
			DebugView = DebugViewMode::Lit;
			DeltaTime = 0.0f;
			Time = 0.0;
			ResetTemporalState = false;
		}
	};
}
