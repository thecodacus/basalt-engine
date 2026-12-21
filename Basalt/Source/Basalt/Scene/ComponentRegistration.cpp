// The engine component registration, docs/design/05-ECS-Scene.md section 5.2.7 and
// 03-CoreSystems.md section 3.10.4: one BS_REFLECT_COMPONENT per component, in the row
// order of section 5.2.1, plus RegisterEngineComponents().
//
// Field metadata follows the tables of section 5.2.2-5.2.6 exactly: Range and Units come
// from the Range and Unit columns, Step from the Drag speeds of the Widget column,
// Tooltip from the Meaning column, and DisplayName from the default split with the two
// explicit overrides of section 5.2.7. Where a table states a range that depends on
// another field, the Range here is the fixed outer bound and the dependent rule belongs
// to the OnChanged hook (see the NOTE at the bottom of this file).

#include "Basalt/Scene/ComponentRegistration.h"

#include "Basalt/Audio/AudioSourceInstance.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"

#include <span>
#include <string>

namespace Basalt
{
	namespace
	{
		// Section 5.3.5: every write to a transform, from any path -- a script, the
		// inspector, an RPC, a prefab -- goes through the component's OnChanged hook,
		// and the hook is the one thing that tells the scene. `Scene::
		// NotifyTransformChanged` does nothing in Edit and queues a teleport when the
		// scene is running, so a hook on a component that has no body costs nothing.
		void TransformChanged(Scene& scene, Entity entity, [[maybe_unused]] std::span<const std::string> changedFields)
		{
			scene.NotifyTransformChanged(entity);
		}

		// AudioSource's OnChanged (05-ECS-Scene.md section 5.2.7, 08-Audio.md
		// section 8.3.2): a running scene applies the edit to the live sound, one bit
		// per changed field. Without a running scene the component edit is all there
		// is and the hook has nothing to do.
		void AudioSourceChanged(Scene& scene, Entity entity, std::span<const std::string> changedFields)
		{
			AudioSourceInstance* instance = scene.GetAudioSource(entity);
			if (instance == nullptr)
			{
				return;
			}
			const AudioSourceComponent* component = entity.TryGetComponent<AudioSourceComponent>();
			if (component == nullptr)
			{
				return;
			}
			uint32_t change = 0;
			for (const std::string& field : changedFields)
			{
				if (field == "Clip")
					change |= static_cast<uint32_t>(AudioSourceChange::Clip);
				else if (field == "Volume")
					change |= static_cast<uint32_t>(AudioSourceChange::Volume);
				else if (field == "Pitch")
					change |= static_cast<uint32_t>(AudioSourceChange::Pitch);
				else if (field == "Loop")
					change |= static_cast<uint32_t>(AudioSourceChange::Loop);
				else if (field == "Spatial")
					change |= static_cast<uint32_t>(AudioSourceChange::Spatial);
				else if (field == "MinDistance")
					change |= static_cast<uint32_t>(AudioSourceChange::MinDistance);
				else if (field == "MaxDistance")
					change |= static_cast<uint32_t>(AudioSourceChange::MaxDistance);
				else if (field == "Rolloff")
					change |= static_cast<uint32_t>(AudioSourceChange::Rolloff);
				else if (field == "Group")
					change |= static_cast<uint32_t>(AudioSourceChange::Group);
			}
			if (change == 0)
			{
				return;
			}
			instance->ApplyComponent(*component, static_cast<AudioSourceChange>(change));
		}

		// The Custom field callbacks of ScriptComponent.Properties; they take the
		// member's address (03-CoreSystems.md section 3.10.4). The map is serialized as
		// a JSON object, so the member never leaves the engine as a fixed type.
		nlohmann::ordered_json SerializeScriptProperties(void* member)
		{
			const auto& properties = *static_cast<std::map<std::string, nlohmann::ordered_json>*>(member);
			nlohmann::ordered_json result = nlohmann::ordered_json::object();
			for (const auto& [name, value] : properties)
				result[name] = value;
			return result;
		}

		Result<void> DeserializeScriptProperties(void* member, const nlohmann::ordered_json& value)
		{
			if (!value.is_object()) return MakeError(ErrorCode::ValidationFailed, "Properties must be an object");
			auto& properties = *static_cast<std::map<std::string, nlohmann::ordered_json>*>(member);
			properties.clear();
			for (const auto& [name, entry] : value.items())
				properties[name] = entry;
			return {};
		}

		bool ScriptPropertiesIsDefault(const void* member)
		{
			return static_cast<const std::map<std::string, nlohmann::ordered_json>*>(member)->empty();
		}

		// The Custom field callbacks of PrefabComponent.Overrides: a sorted, unique
		// string list (05-ECS-Scene.md section 5.6.4); the editor maintains the order.
		nlohmann::ordered_json SerializePrefabOverrides(void* member)
		{
			const auto& overrides = *static_cast<std::vector<std::string>*>(member);
			nlohmann::ordered_json result = nlohmann::ordered_json::array();
			for (const std::string& path : overrides)
				result.push_back(path);
			return result;
		}

		Result<void> DeserializePrefabOverrides(void* member, const nlohmann::ordered_json& value)
		{
			if (!value.is_array()) return MakeError(ErrorCode::ValidationFailed, "Overrides must be an array of strings");
			auto& overrides = *static_cast<std::vector<std::string>*>(member);
			overrides.clear();
			for (const nlohmann::ordered_json& element : value)
			{
				if (!element.is_string()) return MakeError(ErrorCode::ValidationFailed, "Overrides must contain only strings");
				overrides.push_back(element.get<std::string>());
			}
			return {};
		}

		bool PrefabOverridesIsDefault(const void* member)
		{
			return static_cast<const std::vector<std::string>*>(member)->empty();
		}
	}

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.2: core components
	// ---------------------------------------------------------------------------

	// CreationIndex is not reflected. The ID field is serialized, read-only and
	// script-readable; the widget is read-only text, so it stays editor-visible.
	BS_REFLECT_COMPONENT(IDComponent, "ID", ComponentFlags::Required | ComponentFlags::HeaderField,
		BS_FIELD(ID, FieldFlags::Serialize | FieldFlags::EditorVisible | FieldFlags::ReadOnly | FieldFlags::ScriptReadable));

	BS_REFLECT_COMPONENT(
		NameComponent, "Name", ComponentFlags::Required | ComponentFlags::HeaderField, BS_FIELD(Name, FieldFlags::Default));

	BS_REFLECT_COMPONENT(TagComponent, "Tag", ComponentFlags::None, BS_FIELD(Tag, FieldFlags::Default));

	// EulerAngles is a computed Lua/RPC property (section 5.3.1), not a field. The
	// Rotation fix-ups (normalisation, zero-length identity) and the Scale magnitude
	// fix-up are OnChanged hooks, deferred with the NOTE at the bottom of this file.
	//
	// The three fields are the only ones carrying ScriptReadable and ScriptWritable
	// so far: 09 section 9.5.3 step 2 exposes a field to a script only when it says
	// so, so a field of a component whose flags are not filled in yet is not
	// installed and reads as "no field or method" rather than as a silent nil.
	// They are filled in as each module's Lua surface lands (09 section 9.5.5).
	BS_REFLECT_COMPONENT(TransformComponent, "Transform", ComponentFlags::Required,
		BS_FIELD(Translation, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable,
			Reflection::Range{ -1000000.0, 1000000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.1 }),
		BS_FIELD(Rotation, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable),
		BS_FIELD(Scale, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable,
			Reflection::Range{ -10000.0, 10000.0 }, Reflection::Step{ 0.01 }));

	// Parent is serialized and read-only; Children is read-only and not serialized
	// (rebuilt from the file order on load).
	BS_REFLECT_COMPONENT(RelationshipComponent, "Relationship",
		ComponentFlags::Required | ComponentFlags::Internal | ComponentFlags::HeaderField,
		BS_FIELD(Parent, FieldFlags::Serialize | FieldFlags::ReadOnly), BS_FIELD(Children, FieldFlags::ReadOnly));

	// Written as the header "Active": false (section 5.2.7).
	BS_REFLECT_COMPONENT(InactiveTag, "Inactive", ComponentFlags::Internal | ComponentFlags::HeaderField);

	// Matrix is not reflected; the field set is empty because the cache is runtime-only.
	BS_REFLECT_COMPONENT(WorldTransformComponent, "WorldTransform", ComponentFlags::Internal | ComponentFlags::RuntimeOnly);

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.3: camera and post-processing
	// ---------------------------------------------------------------------------

	// The FarClip fix-up (FarClip <= NearClip) is an OnChanged hook, deferred.
	BS_REFLECT_COMPONENT(CameraComponent, "Camera", ComponentFlags::None, BS_FIELD(Projection, FieldFlags::Default),
		BS_FIELD(FieldOfView, FieldFlags::Default, Reflection::Range{ 1.0, 179.0 }, Reflection::Units{ "degrees (vertical)" }),
		BS_FIELD(OrthographicSize, FieldFlags::Default, Reflection::Range{ 0.01, 100000.0 }, Reflection::Units{ "m (full height)" },
			Reflection::Step{ 0.1 }),
		BS_FIELD(NearClip, FieldFlags::Default, Reflection::Range{ 0.001, 100000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(FarClip, FieldFlags::Default, Reflection::Range{ 0.01, 1000000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 1.0 }),
		BS_FIELD(Primary, FieldFlags::Default),
		BS_COLOR_FIELD(ClearColor, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }, Reflection::Units{ "linear RGBA" }));

	BS_REFLECT_COMPONENT(PostProcessComponent, "PostProcess", ComponentFlags::None, BS_FIELD(Exposure, FieldFlags::Default),
		BS_FIELD(ExposureCompensation, FieldFlags::Default, Reflection::Range{ -10.0, 10.0 }, Reflection::Units{ "EV" },
			Reflection::Step{ 0.1 }, Reflection::Tooltip{ "added in both modes; +1 = twice as bright" }),
		BS_FIELD(ManualExposure, FieldFlags::Default, Reflection::Range{ -16.0, 16.0 }, Reflection::Units{ "EV" }, Reflection::Step{ 0.1 },
			Reflection::Tooltip{ "Manual only: scene radiance × 2^(ExposureCompensation − ManualExposure)" }),
		BS_FIELD(AdaptationSpeed, FieldFlags::Default, Reflection::Range{ 0.01, 20.0 }, Reflection::Units{ "1/s" }, Reflection::Step{ 0.1 },
			Reflection::Tooltip{ "Auto only" }),
		BS_FIELD(Bloom, FieldFlags::Default), BS_FIELD(BloomIntensity, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }),
		BS_FIELD(AmbientOcclusion, FieldFlags::Default, Reflection::Tooltip{ "GTAO on or off (also off on the Low preset)" }),
		BS_FIELD(AORadius, FieldFlags::Default, Reflection::Range{ 0.05, 5.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 },
			Reflection::DisplayName{ "AO Radius" }),
		BS_FIELD(AOIntensity, FieldFlags::Default, Reflection::Range{ 0.0, 4.0 }, Reflection::DisplayName{ "AO Intensity" }),
		BS_FIELD(Tonemapper, FieldFlags::Default), BS_FIELD(AntiAliasing, FieldFlags::Default),
		BS_FIELD(Vignette, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }, Reflection::Tooltip{ "0 = off" }));

	// The Materials limit (256 entries) and the wrong-type handling are editor and load
	// time rules, not field metadata.
	BS_REFLECT_COMPONENT(MeshComponent, "Mesh", ComponentFlags::None,
		BS_ASSET_FIELD(Mesh, static_cast<uint32_t>(AssetType::Mesh), FieldFlags::Default),
		BS_ASSET_FIELD(Materials, static_cast<uint32_t>(AssetType::Material), FieldFlags::Default),
		BS_FIELD(CastShadows, FieldFlags::Default), BS_FIELD(ReceiveShadows, FieldFlags::Default));

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.4: rendering components
	// ---------------------------------------------------------------------------

	// The "only the first shadow-casting directional light casts" rule is a scene rule
	// (M6+), not field metadata.
	BS_REFLECT_COMPONENT(DirectionalLightComponent, "DirectionalLight", ComponentFlags::None,
		BS_COLOR_FIELD(Color, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }, Reflection::Units{ "linear RGB" }),
		BS_FIELD(Intensity, FieldFlags::Default, Reflection::Range{ 0.0, 100000.0 },
			Reflection::Units{ "artist units (radiance = Color × Intensity)" }, Reflection::Step{ 0.1 }),
		BS_FIELD(CastShadows, FieldFlags::Default),
		BS_FIELD(ShadowDistance, FieldFlags::Default, Reflection::Range{ 1.0, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 1.0 }),
		BS_FIELD(CascadeCount, FieldFlags::Default, Reflection::Range{ 1.0, 4.0 }),
		BS_FIELD(LightSize, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 },
			Reflection::Units{ "degrees (angular diameter; the sun ≈ 0.53)" }, Reflection::Step{ 0.05 }),
		BS_FIELD(ShadowBias, FieldFlags::Default, Reflection::Range{ 0.0, 0.01 },
			Reflection::Units{ "normalised light-space depth of the cascade" }, Reflection::Step{ 0.0001 }),
		BS_FIELD(NormalBias, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Units{ "shadow-map texels" },
			Reflection::Step{ 0.05 }));

	// The shadowed-light caps (4 point, 16 spot per view) are renderer rules (06
	// section 6.8), not field metadata.
	BS_REFLECT_COMPONENT(PointLightComponent, "PointLight", ComponentFlags::None,
		BS_COLOR_FIELD(Color, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }, Reflection::Units{ "linear RGB" }),
		BS_FIELD(Intensity, FieldFlags::Default, Reflection::Range{ 0.0, 100000.0 }, Reflection::Units{ "artist units" },
			Reflection::Step{ 0.1 }),
		BS_FIELD(Range, FieldFlags::Default, Reflection::Range{ 0.01, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.1 }),
		BS_FIELD(SourceRadius, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(CastShadows, FieldFlags::Default));

	// The InnerAngle <= OuterAngle - 0.5 rule is an OnChanged hook, deferred; the Range
	// below is the fixed outer bound of the table.
	BS_REFLECT_COMPONENT(SpotLightComponent, "SpotLight", ComponentFlags::None,
		BS_COLOR_FIELD(Color, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }, Reflection::Units{ "linear RGB" }),
		BS_FIELD(Intensity, FieldFlags::Default, Reflection::Range{ 0.0, 100000.0 }, Reflection::Units{ "artist units" },
			Reflection::Step{ 0.1 }),
		BS_FIELD(Range, FieldFlags::Default, Reflection::Range{ 0.01, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.1 }),
		BS_FIELD(InnerAngle, FieldFlags::Default, Reflection::Range{ 0.0, 79.5 }, Reflection::Units{ "degrees, half-angle from the axis" }),
		BS_FIELD(OuterAngle, FieldFlags::Default, Reflection::Range{ 1.0, 80.0 }, Reflection::Units{ "degrees, half-angle" }),
		BS_FIELD(SourceRadius, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(CastShadows, FieldFlags::Default));

	// The Rotation wrap into [0, 360) is an OnChanged hook, deferred; the field has no
	// Range because any value is valid.
	BS_REFLECT_COMPONENT(SkyLightComponent, "SkyLight", ComponentFlags::None,
		BS_ASSET_FIELD(Environment, static_cast<uint32_t>(AssetType::EnvironmentMap), FieldFlags::Default),
		BS_FIELD(Intensity, FieldFlags::Default, Reflection::Range{ 0.0, 100.0 }, Reflection::Step{ 0.01 }),
		BS_FIELD(Rotation, FieldFlags::Default, Reflection::Units{ "degrees, yaw about +Y" }, Reflection::Step{ 1.0 }),
		BS_FIELD(ShowSkybox, FieldFlags::Default), BS_FIELD(SkyboxBlur, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }));

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.5: physics components
	// ---------------------------------------------------------------------------

	// The Mass "Dynamic only" rule and the all-axes-locked creation rule are physics
	// rules (07-Physics.md section 7.3.4), not field metadata.
	BS_REFLECT_COMPONENT(RigidBodyComponent, "RigidBody", ComponentFlags::None, BS_FIELD(Type, FieldFlags::Default),
		BS_FIELD(Mass, FieldFlags::Default, Reflection::Range{ 0.001, 100000.0 }, Reflection::Units{ "kg" }, Reflection::Step{ 0.1 }),
		BS_FIELD(LinearDamping, FieldFlags::Default, Reflection::Range{ 0.0, 100.0 }, Reflection::Units{ "1/s" }, Reflection::Step{ 0.01 }),
		BS_FIELD(
			AngularDamping, FieldFlags::Default, Reflection::Range{ 0.0, 100.0 }, Reflection::Units{ "1/s" }, Reflection::Step{ 0.01 }),
		BS_FIELD(GravityFactor, FieldFlags::Default, Reflection::Range{ -10.0, 10.0 }, Reflection::Step{ 0.1 }),
		BS_FIELD(IsTrigger, FieldFlags::Default), BS_FIELD(ContinuousDetection, FieldFlags::Default),
		BS_FIELD(LockTranslation, FieldFlags::Default, Reflection::Units{ "per world axis X, Y, Z" }),
		BS_FIELD(LockRotation, FieldFlags::Default, Reflection::Units{ "per world axis X, Y, Z" }), BS_FIELD(Layer, FieldFlags::Default),
		BS_FIELD(InitialLinearVelocity, FieldFlags::Default, Reflection::Range{ -10000.0, 10000.0 }, Reflection::Units{ "m/s" },
			Reflection::Step{ 0.1 }),
		BS_FIELD(InitialAngularVelocity, FieldFlags::Default, Reflection::Range{ -36000.0, 36000.0 }, Reflection::Units{ "degrees/s" },
			Reflection::Step{ 1.0 }));

	// Half of Transform above: a script that builds a physics body by hand sets
	// these five, so they carry the two script flags (09 section 9.5.3 step 2).
	BS_REFLECT_COMPONENT(BoxColliderComponent, "BoxCollider", ComponentFlags::None,
		BS_FIELD(HalfExtents, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable,
			Reflection::Range{ 0.001, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(Offset, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable,
			Reflection::Range{ -10000.0, 10000.0 }, Reflection::Units{ "m (local)" }, Reflection::Step{ 0.01 }),
		BS_FIELD(Friction, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable, Reflection::Range{ 0.0, 10.0 },
			Reflection::Step{ 0.01 }),
		BS_FIELD(Restitution, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable, Reflection::Range{ 0.0, 1.0 }),
		BS_FIELD(Density, FieldFlags::Default | FieldFlags::ScriptReadable | FieldFlags::ScriptWritable,
			Reflection::Range{ 0.001, 100000.0 }, Reflection::Units{ "kg/m³" }, Reflection::Step{ 10.0 }));

	BS_REFLECT_COMPONENT(SphereColliderComponent, "SphereCollider", ComponentFlags::None,
		BS_FIELD(Radius, FieldFlags::Default, Reflection::Range{ 0.001, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(Offset, FieldFlags::Default, Reflection::Range{ -10000.0, 10000.0 }, Reflection::Units{ "m (local)" },
			Reflection::Step{ 0.01 }),
		BS_FIELD(Friction, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Step{ 0.01 }),
		BS_FIELD(Restitution, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }),
		BS_FIELD(
			Density, FieldFlags::Default, Reflection::Range{ 0.001, 100000.0 }, Reflection::Units{ "kg/m³" }, Reflection::Step{ 10.0 }));

	BS_REFLECT_COMPONENT(CapsuleColliderComponent, "CapsuleCollider", ComponentFlags::None,
		BS_FIELD(Radius, FieldFlags::Default, Reflection::Range{ 0.001, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(HalfHeight, FieldFlags::Default, Reflection::Range{ 0.0, 10000.0 },
			Reflection::Units{ "m (half-length of the cylinder part along local Y)" }, Reflection::Step{ 0.01 }),
		BS_FIELD(Offset, FieldFlags::Default, Reflection::Range{ -10000.0, 10000.0 }, Reflection::Units{ "m (local)" },
			Reflection::Step{ 0.01 }),
		BS_FIELD(Friction, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Step{ 0.01 }),
		BS_FIELD(Restitution, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }),
		BS_FIELD(
			Density, FieldFlags::Default, Reflection::Range{ 0.001, 100000.0 }, Reflection::Units{ "kg/m³" }, Reflection::Step{ 10.0 }));

	// "If both are 0 -> no shape, Warn" is a load-time rule, not field metadata.
	BS_REFLECT_COMPONENT(MeshColliderComponent, "MeshCollider", ComponentFlags::None,
		BS_ASSET_FIELD(Mesh, static_cast<uint32_t>(AssetType::Mesh), FieldFlags::Default), BS_FIELD(Convex, FieldFlags::Default),
		BS_FIELD(Friction, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Step{ 0.01 }),
		BS_FIELD(Restitution, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }),
		BS_FIELD(
			Density, FieldFlags::Default, Reflection::Range{ 0.001, 100000.0 }, Reflection::Units{ "kg/m³" }, Reflection::Step{ 10.0 }));

	// The Height > 2 x Radius fix-up is an OnChanged hook, deferred; the Range below is
	// the fixed outer bound of the table.
	BS_REFLECT_COMPONENT(CharacterControllerComponent, "CharacterController", ComponentFlags::None,
		BS_FIELD(Height, FieldFlags::Default, Reflection::Range{ 0.1, 100.0 }, Reflection::Units{ "m (total, including the caps)" },
			Reflection::Step{ 0.01 }),
		BS_FIELD(Radius, FieldFlags::Default, Reflection::Range{ 0.01, 50.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(MaxSlopeAngle, FieldFlags::Default, Reflection::Range{ 0.0, 89.0 }, Reflection::Units{ "degrees" }),
		BS_FIELD(StepHeight, FieldFlags::Default, Reflection::Range{ 0.0, 5.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_FIELD(Layer, FieldFlags::Default),
		BS_FIELD(GravityFactor, FieldFlags::Default, Reflection::Range{ -10.0, 10.0 }, Reflection::Step{ 0.1 }));

	// ---------------------------------------------------------------------------
	// 05-ECS-Scene.md section 5.2.6: scripting, audio and prefab components
	// ---------------------------------------------------------------------------

	// The Properties schema validation (section 5.2.6) runs on load and script reload
	// (M11+); the field itself is Custom because it is a name -> value map.
	BS_REFLECT_COMPONENT(ScriptComponent, "Script", ComponentFlags::None,
		BS_ASSET_FIELD(Script, static_cast<uint32_t>(AssetType::Script), FieldFlags::Default),
		BS_CUSTOM_FIELD(Properties, FieldFlags::Default, SerializeScriptProperties, DeserializeScriptProperties, ScriptPropertiesIsDefault,
			Reflection::TestValue{ R"({"Test": 1})" }));

	// The MaxDistance > MinDistance fix-up is an OnChanged hook, deferred; the Range
	// below is the fixed outer bound of the table.
	BS_REFLECT_COMPONENT(AudioSourceComponent, "AudioSource", ComponentFlags::None,
		BS_ASSET_FIELD(Clip, static_cast<uint32_t>(AssetType::AudioClip), FieldFlags::Default),
		BS_FIELD(Volume, FieldFlags::Default, Reflection::Range{ 0.0, 2.0 }, Reflection::Units{ "linear gain" }),
		BS_FIELD(Pitch, FieldFlags::Default, Reflection::Range{ 0.1, 4.0 }, Reflection::Units{ "playback-rate multiplier" }),
		BS_FIELD(Loop, FieldFlags::Default), BS_FIELD(PlayOnStart, FieldFlags::Default), BS_FIELD(Spatial, FieldFlags::Default),
		BS_FIELD(MinDistance, FieldFlags::Default, Reflection::Range{ 0.01, 10000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.1 }),
		BS_FIELD(MaxDistance, FieldFlags::Default, Reflection::Range{ 0.02, 100000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 1.0 }),
		BS_FIELD(Rolloff, FieldFlags::Default, Reflection::Range{ 0.0, 10.0 }, Reflection::Step{ 0.05 }),
		BS_FIELD(Group, FieldFlags::Default));

	// The listener selection rule (first active, else the active camera's entity) is a
	// scene rule (M12), not field metadata.
	BS_REFLECT_COMPONENT(AudioListenerComponent, "AudioListener", ComponentFlags::None, BS_FIELD(Active, FieldFlags::Default));

	// The Text length limit (4096 bytes) and the missing-glyph rule are editor and
	// renderer rules, not field metadata.
	BS_REFLECT_COMPONENT(TextComponent, "Text", ComponentFlags::None, BS_FIELD(Text, FieldFlags::Default),
		BS_ASSET_FIELD(Font, static_cast<uint32_t>(AssetType::Font), FieldFlags::Default),
		BS_FIELD(Size, FieldFlags::Default, Reflection::Range{ 1.0, 512.0 },
			Reflection::Units{ "logical px (framebuffer px ÷ window content scale)" }, Reflection::Step{ 1.0 }),
		BS_FIELD(WorldSize, FieldFlags::Default, Reflection::Range{ 0.001, 1000.0 }, Reflection::Units{ "m" }, Reflection::Step{ 0.01 }),
		BS_COLOR_FIELD(Color, FieldFlags::Default, Reflection::Range{ 0.0, 1.0 }, Reflection::Units{ "linear RGBA" }),
		BS_FIELD(Space, FieldFlags::Default), BS_FIELD(Anchor, FieldFlags::Default), BS_FIELD(Alignment, FieldFlags::Default),
		BS_FIELD(Offset, FieldFlags::Default, Reflection::Range{ -100000.0, 100000.0 },
			Reflection::Units{ "logical px (framebuffer px ÷ window content scale), +x right, +y down" }, Reflection::Step{ 1.0 }),
		BS_FIELD(Billboard, FieldFlags::Default));

	// All three fields are read-only; the component is script-visible read-only
	// (section 5.2.1). SourceEntity is an entity reference that is not remapped by
	// duplication or instantiation (sections 5.4.2, 5.6.3).
	BS_REFLECT_COMPONENT(PrefabComponent, "Prefab", ComponentFlags::None,
		BS_ASSET_FIELD(Prefab, static_cast<uint32_t>(AssetType::Prefab),
			FieldFlags::Serialize | FieldFlags::EditorVisible | FieldFlags::ReadOnly | FieldFlags::ScriptReadable),
		BS_FIELD(SourceEntity, FieldFlags::Serialize | FieldFlags::EditorVisible | FieldFlags::ReadOnly | FieldFlags::ScriptReadable),
		BS_CUSTOM_FIELD(Overrides, FieldFlags::Serialize | FieldFlags::EditorVisible | FieldFlags::ReadOnly | FieldFlags::ScriptReadable,
			SerializePrefabOverrides, DeserializePrefabOverrides, PrefabOverridesIsDefault,
			Reflection::TestValue{ R"(["Transform.Translation"])" }));

	void RegisterEngineComponents()
	{
		// The row order of 05-ECS-Scene.md section 5.2.1; PendingDestroyTag is not
		// registered. This order is also the order of components in saved files and in
		// the inspector.
		ComponentRegistry::Register<IDComponent>();
		ComponentRegistry::Register<NameComponent>();
		ComponentRegistry::Register<TagComponent>();
		ComponentRegistry::Register<TransformComponent>();
		// Section 5.2.7's hook list: a transform write of any kind tells the scene,
		// which forwards it to the physics system. Without it a script that moves a
		// dynamic body is overwritten by the next pull, because the body never heard
		// about the write (section 7.4.2 step 2).
		ComponentRegistry::SetOnChanged<TransformComponent>(&TransformChanged);
		ComponentRegistry::Register<RelationshipComponent>();
		ComponentRegistry::Register<InactiveTag>();
		ComponentRegistry::Register<WorldTransformComponent>();
		ComponentRegistry::Register<CameraComponent>();
		ComponentRegistry::Register<PostProcessComponent>();
		ComponentRegistry::Register<MeshComponent>();
		ComponentRegistry::Register<DirectionalLightComponent>();
		ComponentRegistry::Register<PointLightComponent>();
		ComponentRegistry::Register<SpotLightComponent>();
		ComponentRegistry::Register<SkyLightComponent>();
		ComponentRegistry::Register<RigidBodyComponent>();
		ComponentRegistry::Register<BoxColliderComponent>();
		ComponentRegistry::Register<SphereColliderComponent>();
		ComponentRegistry::Register<CapsuleColliderComponent>();
		ComponentRegistry::Register<MeshColliderComponent>();
		ComponentRegistry::Register<CharacterControllerComponent>();
		ComponentRegistry::Register<ScriptComponent>();
		ComponentRegistry::Register<AudioSourceComponent>();
		ComponentRegistry::Register<AudioListenerComponent>();
		ComponentRegistry::Register<TextComponent>();
		ComponentRegistry::Register<PrefabComponent>();

		// NOTE (M3.3/M3.8/M11/M12/M13): the descriptor hooks of 05-ECS-Scene.md
		// section 5.2.7 are not set here yet:
		// - CanAdd on RigidBody and CharacterController (the mutual-exclusion rule);
		// - OnAdded, OnRemoved and OnChanged for the physics components and Script;
		// - the dependent-range OnChanged fix-ups for Camera, SpotLight and
		//   CharacterController (FarClip > NearClip, InnerAngle <= OuterAngle - 0.5,
		//   Height > 2 x Radius, the Transform.Scale magnitude rule).
		// Transform's OnChanged is installed above: it is the Scene::
		// NotifyTransformChanged call of section 5.3.5, and physics could not see a
		// script's write without it. AudioSource's is installed below: a running
		// scene applies a field edit to the live sound (08-Audio.md section 8.3.2),
		// and its MaxDistance rule is enforced inside AudioSourceInstance itself.
		ComponentRegistry::SetOnChanged<AudioSourceComponent>(&AudioSourceChanged);
	}
}
