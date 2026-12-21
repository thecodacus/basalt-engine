// Scene, docs/design/05-ECS-Scene.md section 5.1.2.
//
// The scene owns the EnTT registry (all component data), the UUID map, the
// root list and the creation counter. It is not copyable; scenes are owned
// by Ref<Scene> (the editor holds the edit scene and the play copy).
//
#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/Time.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Basalt
{
	class AssetManagerBase;
	// Owned by a running scene (section 7.2.2): a scene creates it in
	// OnRuntimeStart and destroys it in OnRuntimeStop. Nothing outside the scene
	// owns one, which is why it is only declared here.
	class PhysicsSystem;
	// Owned by a running scene (08-Audio.md section 8.4): one per entity that had
	// an AudioSourceComponent at runtime start. Declared here, defined under
	// Basalt/Source/Basalt/Audio/.
	class AudioSourceInstance;
	// Declared in Reflection/ComponentRegistry.h; only referenced by pointer here.
	struct ComponentDescriptor;

	// The per-scene values of section 5.1.2, saved in the scene file's `Settings`
	// object (section 5.5.1). A null `FixedDeltaTime` means the project's
	// `1 / Settings.Physics.FixedRate` applies; the ranges are the section's.
	//
	// NOTE (M12.7): `Gravity` overrides the physics system's gravity for as long as
	// the scene runs (section 7.2.2's constructor argument), and `FixedDeltaTime` is
	// the fixed step section 5.8.1 step 3.1 feeds the loop. Ambient light waits for
	// the subsystem that has a SkyLight.
	struct SceneSettings
	{
		// m/s^2, each component [-1000, 1000]. Overrides the project's gravity while
		// the scene runs; a null gravity lets the project's `Settings.Physics.Gravity`
		// (section 7.9) apply, the same way a null `FixedDeltaTime` lets the project's
		// fixed rate apply.
		std::optional<glm::vec3> Gravity;
		// Linear RGB, each [0, 100]. The constant ambient used when the scene has no
		// SkyLight.
		glm::vec3 AmbientColor{ 0.0f, 0.0f, 0.0f };
		// Seconds in [1/240, 1/20]; null is the project's fixed rate.
		std::optional<float> FixedDeltaTime;

		// True when every value is the section's default, which is when the serializer
		// leaves the `Settings` object out (section 5.5.1: omitted keys are defaults).
		[[nodiscard]] bool IsDefault() const
		{
			return !Gravity.has_value() && AmbientColor == glm::vec3(0.0f, 0.0f, 0.0f) && !FixedDeltaTime.has_value();
		}
	};

	// Section 5.5.1's `Settings` object and section 5.1.2's values, in both
	// directions. The scene file's loader and the RPC of 11-AgentControl.md
	// section 11.4.4 hold the same three values, so the ranges are checked here once
	// rather than twice.
	//
	// `SettingsToJson` writes only the keys the scene overrides, which is what section
	// 5.5.1's "omitted keys are defaults" means, and is also what makes a merge patch
	// over the settings read the way section 11.4.4 describes: a key that is not
	// there is a value the scene never overrode.
	[[nodiscard]] Result<void> SettingsFromJson(const Json::Document& document, SceneSettings& out);
	// Section 5.1.2's ranges, for a caller that holds values rather than a document.
	[[nodiscard]] Result<void> CheckSceneSettings(const SceneSettings& settings);
	[[nodiscard]] Json::Document SettingsToJson(const SceneSettings& settings);

	// The state a scene is in (section 5.1.2). Only a Running or Paused scene
	// owns runtime state: physics bodies, audio instances, accumulated time.
	enum class SceneState : uint8_t
	{
		Edit = 0,
		Running = 1,
		Paused = 2
	};

	class Scene
	{
	public:
		// The name defaults to "Untitled" (section 5.1.2).
		explicit Scene(std::string name = "Untitled");

		Scene(const Scene&) = delete;
		Scene& operator=(const Scene&) = delete;

		// Stops the scene first when it is Running or Paused (section 5.1.2),
		// so a session that forgets to stop its scene still tears it down.
		~Scene();

		// --- Creation (section 5.7.1) ---

		// Creates an entity with a new random UUID, adds the always-present
		// components (section 5.2.1) and wires it under `parent`, or to the
		// roots when `parent` is invalid. Creation is immediate: the entity
		// exists and can be queried as soon as the call returns.
		Entity CreateEntity(std::string_view name = "Entity", Entity parent = {});

		// As CreateEntity, with a caller-chosen UUID; asserts the UUID is
		// non-zero and unused (section 5.1.2).
		Entity CreateEntityWithUUID(UUID uuid, std::string_view name = "Entity", Entity parent = {});

		// --- Copy and duplicate (section 5.4) ---

		// A deep copy for play mode (section 5.4.1): the same entities with the
		// same UUIDs, names, hierarchy and component values, so that
		// SceneSerializer::Serialize of the copy equals the source's byte for
		// byte. The source is left untouched, and section 5.4.1 requires it to
		// be in Edit: a copy of a running scene would carry its runtime state
		// into a scene that never asked for it.
		[[nodiscard]] static Ref<Scene> Copy(const Ref<Scene>& source);

		// A deep copy of `entity`'s subtree with its internal entity references
		// remapped to the new UUIDs, inserted as the sibling directly after the
		// original and named by the section 5.4.2 step 6 rule. `forcedIds` are
		// the pre-order UUIDs to give the created entities, so that redoing a
		// command recreates the same IDs; an invalid entity when the copy failed.
		Entity DuplicateEntity(Entity entity, std::span<const UUID> forcedIds = {});

		// --- Prefabs (section 5.6) ---

		// The optional per-root values of section 5.6.3 step 4; a field that is not
		// set leaves the prefab root's own value in place.
		struct PrefabSpawnParams
		{
			std::optional<glm::vec3> Translation;
			std::optional<glm::quat> Rotation;
			std::optional<glm::vec3> Scale;
			Entity Parent; // invalid: the prefab root stays at the scene root
			std::optional<std::string> Name;
		};

		// Section 5.6.3: turns a Prefab asset into a subtree of this scene, with the
		// prefab-local UUIDs remapped to fresh ones -- or to `forcedIds`, the
		// pre-order IDs a command recorded so a redo recreates the same entities.
		// Invalid when the prefab cannot load or deserialize; the failure is logged
		// once and not thrown.
		Entity InstantiatePrefab(AssetHandle prefab, const PrefabSpawnParams& params = {}, std::span<const UUID> forcedIds = {});

		// The edit-state runtime context: a scene that never runs still resolves
		// prefabs and scripts through an asset manager (section 5.6.3 step 1), and
		// the editor hands its own over when it opens a project. OnRuntimeStart
		// replaces it with the session's.
		void SetRuntimeContext(const RuntimeContext& context) { m_RuntimeContext = context; }

		// --- Runtime component hooks (section 5.7.1) ---

		// The OnAdded and OnRemoved hook bodies of a component added or removed on a
		// running or paused scene. Both act only while the scene is Running or
		// Paused; Entity::AddComponent and RemoveComponent call them, and prefab
		// instantiation and duplication call the added phase per new entity
		// (sections 5.6.3 step 5 and 5.4.2 step 8).
		void HandleComponentAdded(const ComponentDescriptor& descriptor, Entity entity);
		void HandleComponentRemoved(const ComponentDescriptor& descriptor, Entity entity);

		// --- Queries (section 5.1.2) ---

		// Invalid if not found.
		Entity FindEntityByUUID(UUID uuid) const;

		// The first match in pre-order from the roots; invalid if none.
		Entity FindEntityByName(std::string_view name);

		// Every match, in pre-order (section 5.1.2).
		std::vector<Entity> FindEntitiesByName(std::string_view name);
		std::vector<Entity> FindEntitiesByTag(std::string_view tag);

		const std::vector<UUID>& GetRootEntities() const; // in root order

		// Every entity ordered by IDComponent::CreationIndex (section 5.8.2):
		// the deterministic order the engine iterates in. Unlike a raw EnTT view
		// this one is stable across component additions.
		std::vector<Entity> GetEntitiesInCreationOrder();

		// Section 6.4.4 step 1's choice: the first active entity in creation order
		// carrying a `CameraComponent` marked `Primary`, invalid if there is none.
		// Three things ask this question -- the extraction, the editor's viewport and
		// section 9.6.8's `Scene.GetPrimaryCamera` -- so the rule lives here.
		Entity FindPrimaryCamera();

		uint32_t GetEntityCount() const;

		const std::string& GetName() const;
		void SetName(std::string_view name);

		// Section 5.1.2's per-scene values. Writable, because the inspector and
		// section 11.4.4's scene.setSettings both write them; the editor goes through an
		// EditorCommand so the write is undoable (10-Editor.md section 10.4.1).
		const SceneSettings& GetSettings() const { return m_Settings; }
		void SetSettings(const SceneSettings& settings) { m_Settings = settings; }

		// --- Hierarchy and transforms (section 5.3) ---

		// Reparents `child` under `newParent`; an invalid `newParent` makes the
		// child a root. With `keepWorldTransform` the child's local transform is
		// re-solved (section 5.3.2 step 3) so its world pose is unchanged. An
		// invalid child, a parent from another scene, self-parenting and
		// parenting under one's own descendant return ValidationFailed.
		Result<void> SetParent(Entity child, Entity newParent, bool keepWorldTransform = true);

		// Moves `entity` within its parent's Children, or within the root list,
		// to `index` (section 5.3.2). An index past the end means last.
		Result<void> SetSiblingIndex(Entity entity, uint32_t index);

		// The world matrix, multiplying the local matrices up the parent chain
		// (section 5.3.4); always current between TransformSystem::Update passes.
		// Asserts the entity belongs to this scene.
		glm::mat4 GetWorldTransform(Entity entity);

		// Called by every code path that writes a TransformComponent from
		// outside physics (section 5.3.5). In Edit this does nothing; when
		// Running or Paused it forwards to PhysicsSystem::NotifyTransformChanged.
		void NotifyTransformChanged(Entity entity);

		// --- Runtime (sections 5.7.4, 5.8) ---

		// Starts the scene running, in the order physics bodies, audio sources,
		// scripts (section 5.7.4). Asserts the scene is in Edit: a play session
		// copies the edit scene first (section 5.4.1) and never starts it twice.
		// An error in the preload, physics or audio stages is logged and the
		// scene still starts; only an assertion stops it.
		Result<void> OnRuntimeStart(const RuntimeContext& context);

		// Stops the scene in the reverse order, scripts, audio, physics
		// (section 5.7.5), and destroys whatever the destroy queue still holds
		// without running any callback. Does nothing in Edit, so the destructor
		// can call it unconditionally.
		void OnRuntimeStop();

		// One runtime frame, in the fixed stage order of section 5.8.1. The
		// stages that belong to scripting, physics and audio are empty until
		// those subsystems exist.
		void OnUpdateRuntime(Timestep ts);

		// The editor's per-frame call: it runs TransformSystem::Update and
		// nothing else (section 5.1.2), so the viewport shows moves the editor
		// itself makes without simulating the game.
		void OnUpdateEditor(Timestep ts);

		// Extraction: fills `out` with everything the passes need this frame
		// (06-Renderer.md section 6.4.4). It runs after TransformSystem::Update,
		// so WorldTransformComponent is current.
		//
		// `assets` resolves every handle the scene mentions; null leaves every
		// asset pointer in `out` null. It is a parameter rather than read from the
		// runtime context because the editor's viewports extract an edit scene,
		// which has no runtime context, through the editor's asset manager.
		//
		// `outputWidth` and `outputHeight` are the viewport that will show the
		// scene; the projection's aspect is their ratio (section 6.4.4 step 1).
		//
		// `out` is cleared first, so a caller that keeps one RenderScene and calls
		// this every frame reuses its capacity. The pointers in `out` are
		// non-owning and valid while the assets stay loaded; the asset manager's
		// cache owns them (04-AssetSystem.md section 4.3).
		void BuildRenderScene(RenderScene& out, AssetManagerBase* assets, uint32_t outputWidth, uint32_t outputHeight);

		// Puts one entity's camera into an already extracted RenderScene
		// (docs/design/11-AgentControl.md section 11.4.12: a frame from a named
		// camera rather than from the scene's primary one). That entity's post-process
		// chain comes with it, because both live on one entity and a frame lit for one
		// camera and graded for another is not a frame anybody asked for.
		//
		// False, leaving `out` untouched, when the entity is gone, inactive or has no
		// CameraComponent. The projection keeps `out`'s aspect: the size of the target
		// is not the camera's business.
		bool SetRenderCamera(RenderScene& out, Entity camera);

		// Running <-> Paused (section 5.1.2). A paused scene still runs its
		// frame, with DeltaTime frozen to 0 and only the PausedUpdate scripts
		// called (section 5.8.1 step 2); an Edit scene has nothing to pause.
		void SetPaused(bool paused);

		// Runs exactly `frames` runtime updates while Paused, each with the
		// fixed delta time, ignoring the pause (section 5.1.2). Asserts the
		// scene is Paused: stepping a running scene would hide a stall.
		void Step(uint32_t frames = 1);

		// Records the scene a Scene.Load request wants (section 5.8.1). The
		// play session consumes it after the frame; Consume returns 0 when no
		// request is pending.
		void RequestLoadScene(UUID scene);
		UUID ConsumePendingSceneLoad();

		// The running scene's physics (section 7.2.2), or null in Edit state and
		// whenever the system could not be initialised (section 7.2.3). A caller that
		// wants to ask physics something tests for this first.
		[[nodiscard]] PhysicsSystem* GetPhysics() const { return m_Physics.get(); }

		// The running scene's audio source for an entity (08-Audio.md section 8.4
		// step 2), or null when the scene is not running or the entity has no source.
		// The component's OnChanged hook applies live edits through it.
		[[nodiscard]] AudioSourceInstance* GetAudioSource(Entity entity) const;

		SceneState GetState() const;
		bool IsRunning() const;

		const TimeState& GetTime() const;
		TimeState& GetTime();

		// The context of the current or last run; all its pointers are null
		// until the scene has started.
		const RuntimeContext& GetRuntimeContext() const;

		// The ordered stages of one runtime frame (section 5.8.1). They are
		// named because the stage order is part of the contract and has to be
		// observable before the subsystems those stages call exist.
		enum class RuntimeStage : uint8_t
		{
			Time,
			PausedScripts,
			FixedUpdate,
			PhysicsStep,
			ContactEvents,
			Update,
			LateUpdate,
			Transforms,
			Destroy,
			Audio,
			Overlay
		};

		// One trace entry: a stage entry with an invalid entity, or a stage
		// entry followed by one per entity that stage visited. Every record is
		// built with both fields; the initializer only makes the type
		// default-constructible.
		struct RuntimeStageRecord
		{
			RuntimeStage Stage = RuntimeStage::Time;
			// Not `Entity`: a member of that name would change the meaning of the
			// type name inside the struct.
			Entity Visited;
		};

		// Recording is off by default, so a frame that nobody watches stores
		// nothing. While it is on, every runtime frame clears the trace and
		// fills it in order, which is how section 5.8.1's order and the
		// section 5.7.3 rule that inactive entities get no updates are asserted
		// (13-Testing.md section 13.2.5).
		void SetRuntimeStageTracing(bool enabled);
		std::span<const RuntimeStageRecord> GetRuntimeStageTrace() const;
		void ClearRuntimeStageTrace();

		// --- Destruction (section 5.7.2) ---

		// Marks `entity` and every descendant with PendingDestroyTag, so
		// IsValid() turns false at once and the flush removes the whole
		// subtree, then queues the entity's UUID for FlushDestroyQueue. In Edit
		// the subtree is removed straight away instead (section 5.7.2).
		// Destroying an entity that is invalid or already pending does nothing
		// and logs one Warn.
		void DestroyEntity(Entity entity);

		// Removes every entity queued by DestroyEntity, descendants included,
		// from its parent's Children (or the root list), the UUID map and the
		// registry.
		// Drains in rounds of at most 16 (section 5.7.2), so a callback that
		// destroys further entities is handled in the next round and a cascade
		// that never settles is logged and finished without callbacks.
		// NOTE (M11-M13): the spec's fixed per-entity order -- coroutines,
		// OnDisable, OnDestroy, physics body, audio -- is empty until those
		// subsystems exist.
		void FlushDestroyQueue();

	private:
		friend class Entity;

		// Walks the hierarchy in pre-order from the roots, root order then
		// child order, and calls `visit` per entity; stops the whole walk
		// when `visit` returns false. UUIDs the map no longer resolves are
		// skipped (the destroy flow keeps them consistent, section 5.7.2).
		void ForEachPreOrder(const std::function<bool(const Entity&)>& visit);

		// Removes `root` and its whole subtree from the parent's Children (or
		// the root list), the UUID map and the registry, deepest entity first.
		void RemoveSubtree(entt::entity root);

	public:
		// Section 5.7.3: the effective active state of `entity` or of something
		// below it just changed. Tells every scripted entity in that subtree the
		// state it now has, in pre-order. Public because Entity::SetActive is where
		// the change happens, and Entity is a friend rather than a caller.
		void NotifyActiveChanged(const Entity& entity);

	private:
		// Moves `duplicate` in its parent's Children, or in the root list, so
		// that it sits directly after `after` (section 5.4.2 step 5). Does
		// nothing when `after` is no longer a sibling.
		void PlaceAfter(Entity duplicate, Entity after);

		// Section 5.5.1's child order: removes `uuid` from `order` and puts it at
		// `index`, clamped to the end. `order` is the parent's Children or the
		// root list.
		Result<void> ReorderSibling(std::vector<UUID>& order, UUID uuid, uint32_t index);

		// The section 5.4.2 step 6 name for a copy of `original`: its own name
		// with a trailing " (<n>)" stripped, plus the smallest " (<k>)", k >= 2,
		// that no sibling already uses. The original counts as a sibling of its
		// own copy, so duplicating "Box (2)" never produces "Box (2)" again.
		std::string DuplicateName(Entity original);

		entt::registry m_Registry;
		std::unordered_map<UUID, entt::entity> m_UUIDMap;
		std::vector<UUID> m_RootOrder;
		std::vector<UUID> m_DestroyQueue; // UUIDs pending destroy (section 5.7.2)
		uint64_t m_NextCreationIndex = 1; // starts at 1, never reused (section 5.1.2)
		std::string m_Name;
		SceneSettings m_Settings;

		// What the last load did not recognise, per entity (section 5.5.3):
		// component name -> its raw value for a component this build does not
		// know, or component name -> object of field name -> raw value for a
		// field the component does not have. Loading moves those items out of
		// the document and saving writes them back unchanged. The serializer is
		// the only reader and writer, which is why it is a friend instead.
		std::unordered_map<UUID, Json::Document> m_UnknownEntityData;

		// Records the trace entry `record` when tracing is on.
		void RecordStage(const RuntimeStageRecord& record);

		// Section 5.8.1 step 3: one fixed step of the simulation.
		void RunFixedStep(float fixedDt);

		// Section 9.3.5's runtime creation: the entities that gained a
		// ScriptComponent this frame and have no instance yet.
		void ReconcileInstances();

		// Section 5.7.1's dispatch bodies: one new entity's runtime state, in
		// pre-order, by component name. The Script component queues instead of
		// creating while section 5.6.3 step 3 raised the deferred-create depth.
		void CreateRuntimeStateFor(Entity entity);
		void DestroyRuntimeStateFor(Entity entity);
		void CreateRuntimeAudioSource(Entity entity);

		// Section 5.6.3 steps 3 and 6: the deferred-script-create depth and list.
		void BeginDeferredScriptCreate() { ++m_DeferredScriptCreateDepth; }
		void EndDeferredScriptCreate();
		uint32_t m_DeferredScriptCreateDepth = 0;
		std::vector<Entity> m_DeferredScriptCreates;

		// Set while a subtree is being deserialized (InstantiatePrefab, DuplicateEntity).
		// Deserialization adds components through the registry, which routes through
		// Entity::AddComponent; without this the section 5.7.1 hooks would build
		// runtime state for a half-built entity. The callers create the runtime state
		// themselves once the subtree is complete (section 5.6.3 step 5, section 5.4.2
		// step 8). Scene loading deserializes in Edit state, where the hooks are inert.
		bool m_SuppressRuntimeHooks = false;

		// One of the stages that iterate the scene rather than a single entity.
		// Each records its own name and then every entity it would touch: an
		// entity in creation order whose effective activity is true, the order
		// and the filter section 5.8.2 rule 1 and section 5.7.3 fix.
		// One stage of section 5.8.1. `deltaTime` is the frame's delta, or the
		// fixed step for FixedUpdate; the script stages pass it on.
		void RunEntityStage(RuntimeStage stage, float deltaTime = 0.0f);

		// 08-Audio.md section 8.4: the listener and every source follow the scene
		// once per frame, after the Audio stage's scripts have run.
		void UpdateAudio();

		SceneState m_State = SceneState::Edit;
		RuntimeContext m_RuntimeContext;
		// Section 7.2.2: created in OnRuntimeStart, shut down and destroyed in
		// OnRuntimeStop once the scripts have had OnDestroy. Unique because the scene
		// is the only owner and play mode copies the whole scene.
		std::unique_ptr<PhysicsSystem> m_Physics;
		// One per AudioSource entity that existed at runtime start, in creation
		// order (08-Audio.md section 8.4 step 2). The scene owns them for the length
		// of the run and destroys them in OnRuntimeStop (08 section 8.1.4 step 3).
		std::vector<std::pair<Entity, std::unique_ptr<AudioSourceInstance>>> m_AudioSources;
		TimeState m_Time;
		float m_FixedStepAccumulator = 0.0f; // seconds (section 5.8.1 step 3)
		// Section 6.4.4 step 1 warns about a missing camera once per scene, not
		// once per frame, so the flag lives as long as the scene.
		bool m_NoCameraWarned = false;
		// 0 = none. UUID() draws a random value, so "no request" has to be
		// spelled out (section 5.1.2).
		UUID m_PendingSceneLoad = UUID(0);
		bool m_Stepping = false;          // inside Step(), so the pause does not apply
		double m_LastBehindWarning = 0.0; // wall seconds of the last "falling behind"

		bool m_StageTracing = false;
		std::vector<RuntimeStageRecord> m_StageTrace;

		friend class SceneSerializer;
		// Prefab propagation creates entities the way instantiation does (section
		// 5.6.5 step 3.3): the component hooks are suppressed while the subtree is
		// built and the runtime state is built once, here in Scene/ where both are
		// reachable.
		friend class PrefabSystem;
	};
}

// The templated member functions of Entity reach into the scene's registry,
// so they are defined once Scene is complete (Entity.h explains why).
#include "Basalt/Scene/EntityInl.h"
