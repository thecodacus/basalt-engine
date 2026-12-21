#pragma once

// The component set (05-ECS-Scene.md section 5.2). Every component is a plain struct in
// namespace Basalt; component flags, field flags, ranges and units live in the reflection
// metadata (Scene/ComponentRegistration.cpp), never on the struct. Data members are exactly
// the fields of the spec tables, in table order.
//
// Unit and validation notes are comments on the fields they describe. Dependent-range
// rules ("FarClip > NearClip", SpotLight's angle pair, ...), the Transform write fix-ups
// and the Tag/Materials/Text length limits are fix-up behaviour, not field metadata, and
// land with the systems that own them (see the NOTEs below).

#include <Basalt/Asset/AssetTypes.h>
#include <Basalt/Core/UUID.h>
#include <Basalt/Reflection/ReflectMacros.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Basalt
{
	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.2: core components
	// ---------------------------------------------------------------------------

	struct IDComponent
	{
		// UUID()'s default constructor draws a fresh random value (UUID.h), so it
		// cannot stand for "no id yet" here either: an entity whose id was never set
		// has to say so with an invalid one rather than look like a real entity.
		UUID ID = UUID::Invalid();

		// Set by Scene::CreateEntity before the first component is added; never serialized.
		// Not reflected (05-ECS-Scene.md section 5.2.7). The same width as the
		// scene's counter (section 5.2.1): a narrower field makes the aggregate
		// initialisation in Scene::CreateEntity a narrowing conversion, which
		// MSVC rejects and EnTT's emplace performs.
		uint64_t CreationIndex = 0;
	};

	struct NameComponent
	{
		// Sanitized through Scene/NameRules.cpp; the default matches the spec table.
		std::string Name = "Entity";
	};

	struct TagComponent
	{
		// Max 64 bytes, trimmed like Name (enforced by the editor's field metadata).
		std::string Tag;
	};

	struct TransformComponent
	{
		// Metres. The editor drags this with a 0.1 drag speed.
		glm::vec3 Translation{ 0.0f, 0.0f, 0.0f };
		// A unit quaternion; normalized on write. A zero-length value logs a warning and
		// becomes the identity. EulerAngles is a computed view, not a field.
		glm::quat Rotation = glm::quat{ 1.0f, 0.0f, 0.0f, 0.0f };
		// No unit (the spec table leaves it blank). A negative component mirrors the
		// entity along that axis. The OnChanged fix-up (M3.8) clamps any component with
		// |s| < 1e-4 to +/-1e-4, keeping the sign. Drag speed 0.01.
		glm::vec3 Scale{ 1.0f, 1.0f, 1.0f };
	};

	struct RelationshipComponent
	{
		// Serialized and read-only; the hierarchy functions (M3.3) keep it consistent.
		UUID Parent = UUID::Invalid();
		// Read-only, not serialized; rebuilt from the Parent field of every entity.
		std::vector<UUID> Children;
	};

	struct InactiveTag
	{
		// Presence only: the entity is skipped by UpdateSystem and the renderer.
	};

	struct WorldTransformComponent
	{
		// Cached by TransformSystem::Update; never written by game code. Not
		// reflected (05-ECS-Scene.md section 5.2.7).
		glm::mat4 Matrix = glm::mat4{ 1.0f };
	};

	struct PendingDestroyTag
	{
		// Set by Scene::DestroyEntity and cleared by the deferred-destroy pass.
		// Not registered with the reflection system (05-ECS-Scene.md section 5.2.1).
	};

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.3: camera, post-processing, mesh
	// ---------------------------------------------------------------------------

	// The projection of a camera.
	enum class ProjectionType : uint8_t
	{
		Perspective,
		Orthographic
	};
	BS_REFLECT_ENUM(ProjectionType, "Perspective", "Orthographic")

	struct CameraComponent
	{
		ProjectionType Projection = ProjectionType::Perspective;
		// Degrees, vertical field of view.
		float FieldOfView = 60.0f;
		// Metres; the visible vertical extent in an orthographic projection.
		float OrthographicSize = 10.0f;
		// Metres. Must stay below FarClip (fix-up: M3.3+); the editor shows a spinner.
		float NearClip = 0.1f;
		// Metres. The editor shows a log-scale slider.
		float FarClip = 1000.0f;
		// Only the first camera in the scene renders; setting this on a second camera
		// logs a warning and is ignored (OnChanged hook, M3.3+).
		bool Primary = true;
		// Linear RGB, each component in [0, 1]. Used only when no SkyLight shows a skybox.
		glm::vec4 ClearColor{ 0.1f, 0.1f, 0.1f, 1.0f };
	};

	// How the exposure is chosen.
	enum class ExposureMode : uint8_t
	{
		Auto,
		Manual
	};
	BS_REFLECT_ENUM(ExposureMode, "Auto", "Manual")

	// The tonemapping curve applied after exposure.
	enum class TonemapperType : uint8_t
	{
		ACES,
		AgX,
		KhronosNeutral,
		Linear
	};
	BS_REFLECT_ENUM(TonemapperType, "ACES", "AgX", "KhronosNeutral", "Linear")

	// The anti-aliasing mode. Values are fixed (05-ECS-Scene.md section 5.2.3).
	enum class AntiAliasingMode : uint8_t
	{
		FXAA,
		None
	};
	BS_REFLECT_ENUM(AntiAliasingMode, "FXAA", "None")

	struct PostProcessComponent
	{
		ExposureMode Exposure = ExposureMode::Auto;
		// EV, in [-10, 10].
		float ExposureCompensation = 0.0f;
		// EV, in [-16, 16]; used when Exposure is Manual.
		float ManualExposure = 0.0f;
		// 1/s; how fast the adaptation converges.
		float AdaptationSpeed = 1.5f;
		bool Bloom = true;
		// Linear gain in [0, 1].
		float BloomIntensity = 0.04f;
		bool AmbientOcclusion = true;
		// Metres.
		float AORadius = 0.5f;
		// Linear intensity in [0, 4].
		float AOIntensity = 1.0f;
		TonemapperType Tonemapper = TonemapperType::ACES;
		AntiAliasingMode AntiAliasing = AntiAliasingMode::FXAA;
		// Linear gain in [0, 1].
		float Vignette = 0.0f;
	};

	struct MeshComponent
	{
		// The mesh asset; the invalid handle renders nothing.
		UUID Mesh = UUID::Invalid();
		// Material asset handles; at most 256 entries (editor limit). The first is the
		// primary material.
		std::vector<UUID> Materials;
		bool CastShadows = true;
		bool ReceiveShadows = true;
	};

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.4: lights and text
	// ---------------------------------------------------------------------------

	struct DirectionalLightComponent
	{
		// Linear RGB, each component in [0, 1].
		glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
		// Artist units (radiance = Color x Intensity), in [0, 100000].
		float Intensity = 3.0f;
		bool CastShadows = true;
		// Metres.
		float ShadowDistance = 100.0f;
		// Cascades, in [1, 4].
		uint32_t CascadeCount = 4;
		// Degrees; the angular size of the sun disc, used for soft shadows.
		float LightSize = 1.0f;
		// Normalized light-space depth of the cascade, in [0, 0.01].
		float ShadowBias = 0.0005f;
		// Shadow-map texels, in [0, 10].
		float NormalBias = 0.5f;
	};

	struct PointLightComponent
	{
		// Linear RGB, each component in [0, 1].
		glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
		// Artist units (radiance = Color x Intensity), in [0, 100000].
		float Intensity = 10.0f;
		// Metres; the light reaches zero at this distance.
		float Range = 10.0f;
		// Metres; the radius of the emitting sphere, used for soft shadows.
		float SourceRadius = 0.05f;
		bool CastShadows = false;
	};

	struct SpotLightComponent
	{
		// Linear RGB, each component in [0, 1].
		glm::vec3 Color{ 1.0f, 1.0f, 1.0f };
		// Artist units (radiance = Color x Intensity), in [0, 100000].
		float Intensity = 10.0f;
		// Metres.
		float Range = 10.0f;
		// Degrees; the full-cone angle, always below OuterAngle (fix-up: M3.3+).
		float InnerAngle = 20.0f;
		// Degrees; the cutoff angle.
		float OuterAngle = 30.0f;
		// Metres.
		float SourceRadius = 0.05f;
		bool CastShadows = false;
	};

	struct SkyLightComponent
	{
		// The EnvironmentMap asset; the invalid handle means no IBL.
		UUID Environment = UUID::Invalid();
		// Multiplier on the radiance of the environment map.
		float Intensity = 1.0f;
		// Degrees, yaw about +Y; any value, wrapped to [0, 360) (fix-up: M3.3+).
		float Rotation = 0.0f;
		bool ShowSkybox = true;
		// Linear [0, 1]; blurs the skybox for a stylized look.
		float SkyboxBlur = 0.0f;
	};

	// Where a text entity is positioned.
	enum class TextSpace : uint8_t
	{
		Screen,
		World
	};
	BS_REFLECT_ENUM(TextSpace, "Screen", "World")

	// The anchor of a text entity within its space.
	enum class TextAnchor : uint8_t
	{
		TopLeft,
		Top,
		TopRight,
		Left,
		Center,
		Right,
		BottomLeft,
		Bottom,
		BottomRight
	};
	BS_REFLECT_ENUM(TextAnchor, "TopLeft", "Top", "TopRight", "Left", "Center", "Right", "BottomLeft", "Bottom", "BottomRight")

	// The horizontal alignment of the text lines.
	enum class TextAlignment : uint8_t
	{
		Left,
		Center,
		Right
	};
	BS_REFLECT_ENUM(TextAlignment, "Left", "Center", "Right")

	struct TextComponent
	{
		// UTF-8; at most 4096 bytes (editor limit). Empty renders nothing.
		std::string Text;
		// The Font asset; the invalid handle falls back to the engine's DefaultFont.
		UUID Font = UUID::Invalid();
		// Logical pixels, in [1, 512].
		float Size = 32.0f;
		// Metres; the world-space height of one line.
		float WorldSize = 0.5f;
		// Linear RGBA, each component in [0, 1].
		glm::vec4 Color{ 1.0f, 1.0f, 1.0f, 1.0f };
		TextSpace Space = TextSpace::Screen;
		TextAnchor Anchor = TextAnchor::TopLeft;
		TextAlignment Alignment = TextAlignment::Left;
		// Logical pixels of offset from the anchor, each in [-100000, 100000].
		glm::vec2 Offset{ 0.0f, 0.0f };
		bool Billboard = true;
	};

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.5: physics
	// ---------------------------------------------------------------------------

	// How a body responds to forces.
	enum class BodyType : uint8_t
	{
		Static,
		Dynamic,
		Kinematic
	};
	BS_REFLECT_ENUM(BodyType, "Static", "Dynamic", "Kinematic")

	struct RigidBodyComponent
	{
		BodyType Type = BodyType::Dynamic;
		// Kilograms, in [0.001, 100000].
		float Mass = 1.0f;
		// 1/s, in [0, 100].
		float LinearDamping = 0.05f;
		// 1/s, in [0, 100].
		float AngularDamping = 0.05f;
		// Multiplier on gravity, in [-10, 10].
		float GravityFactor = 1.0f;
		bool IsTrigger = false;
		bool ContinuousDetection = false;
		// Per-axis locks. The physics system refuses to add a second RigidBody on an
		// entity that has one (CanAdd hook, M11).
		glm::bvec3 LockTranslation{ false };
		glm::bvec3 LockRotation{ false };
		// Must name a layer (editor validation; the physics filter uses it, M11).
		std::string Layer = "Default";
		// Metres per second, each component in [-10000, 10000].
		glm::vec3 InitialLinearVelocity{ 0.0f, 0.0f, 0.0f };
		// Degrees per second, each component in [-36000, 36000].
		glm::vec3 InitialAngularVelocity{ 0.0f, 0.0f, 0.0f };
	};

	struct BoxColliderComponent
	{
		// Metres, half-extents along each local axis, each in [0.001, 10000].
		glm::vec3 HalfExtents{ 0.5f, 0.5f, 0.5f };
		// Metres, offset from the entity origin, each in [-10000, 10000].
		glm::vec3 Offset{ 0.0f, 0.0f, 0.0f };
		// Coulomb friction, in [0, 10].
		float Friction = 0.5f;
		// Bounciness, in [0, 1].
		float Restitution = 0.0f;
		// Kilograms per cubic metre, in [0.001, 100000].
		float Density = 1000.0f;
	};

	struct SphereColliderComponent
	{
		// Metres, in [0.001, 10000].
		float Radius = 0.5f;
		// Metres, offset from the entity origin, each in [-10000, 10000].
		glm::vec3 Offset{ 0.0f, 0.0f, 0.0f };
		// Coulomb friction, in [0, 10].
		float Friction = 0.5f;
		// Bounciness, in [0, 1].
		float Restitution = 0.0f;
		// Kilograms per cubic metre, in [0.001, 100000].
		float Density = 1000.0f;
	};

	struct CapsuleColliderComponent
	{
		// Metres, in [0.001, 10000].
		float Radius = 0.5f;
		// Metres; the half-length of the cylindrical part along the local Y axis.
		float HalfHeight = 0.5f;
		// Metres, offset from the entity origin, each in [-10000, 10000].
		glm::vec3 Offset{ 0.0f, 0.0f, 0.0f };
		// Coulomb friction, in [0, 10].
		float Friction = 0.5f;
		// Bounciness, in [0, 1].
		float Restitution = 0.0f;
		// Kilograms per cubic metre, in [0.001, 100000].
		float Density = 1000.0f;
	};

	struct MeshColliderComponent
	{
		// The Mesh asset used for the shape; the invalid handle means the mesh from the
		// Mesh component of the same entity.
		UUID Mesh = UUID::Invalid();
		bool Convex = true;
		// Coulomb friction, in [0, 10].
		float Friction = 0.5f;
		// Bounciness, in [0, 1].
		float Restitution = 0.0f;
		// Kilograms per cubic metre, in [0.001, 100000].
		float Density = 1000.0f;
	};

	struct CharacterControllerComponent
	{
		// Metres, in [0.1, 100].
		float Height = 1.8f;
		// Metres, in [0.01, 50].
		float Radius = 0.3f;
		// Degrees, in [0, 89].
		float MaxSlopeAngle = 45.0f;
		// Metres, in [0, 5].
		float StepHeight = 0.3f;
		// Must name a layer (editor validation; M11 collision filtering).
		std::string Layer = "Default";
		// Multiplier on gravity, in [-10, 10].
		float GravityFactor = 1.0f;
	};

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.6: scripting, audio, prefabs
	// ---------------------------------------------------------------------------

	struct ScriptComponent
	{
		// The Script asset; the invalid handle means no instance.
		UUID Script = UUID::Invalid();
		// Name -> value pairs exposed to the script instance. The field is reflected as
		// Custom because it is a map, not a fixed field type.
		std::map<std::string, nlohmann::ordered_json> Properties;
	};

	// The audio bus a source plays on.
	enum class AudioGroup : uint8_t
	{
		Master,
		Music,
		SFX
	};
	BS_REFLECT_ENUM(AudioGroup, "Master", "Music", "SFX")

	struct AudioSourceComponent
	{
		// The AudioClip asset; the invalid handle plays silence.
		UUID Clip = UUID::Invalid();
		// Linear gain, in [0, 2].
		float Volume = 1.0f;
		// Playback rate, in [0.1, 4].
		float Pitch = 1.0f;
		bool Loop = false;
		bool PlayOnStart = false;
		bool Spatial = true;
		// Metres; the distance below which the source is not attenuated.
		float MinDistance = 1.0f;
		// Metres; must be at least 2x MinDistance (fix-up: M12).
		float MaxDistance = 50.0f;
		// Rolloff factor, in [0, 10].
		float Rolloff = 1.0f;
		AudioGroup Group = AudioGroup::SFX;
	};

	struct AudioListenerComponent
	{
		// Exactly one listener per scene; setting a second one logs a warning and is
		// ignored (OnChanged hook, M12).
		bool Active = true;
	};

	struct PrefabComponent
	{
		// The Prefab asset; the invalid handle means this entity is not an override.
		UUID Prefab = UUID::Invalid();
		// The entity this override applies to; read-only, not remapped.
		UUID SourceEntity = UUID::Invalid();
		// Prefab-relative paths of the overridden fields; sorted and unique (the editor
		// maintains both, 05-ECS-Scene.md section 5.6.4). Read-only, not remapped.
		std::vector<std::string> Overrides;
	};
}
