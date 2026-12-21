// The physics subsystem, 07-Physics.md section 7.2.
//
// One `PhysicsSystem` belongs to one running scene: `Scene` owns it and it
// owns every Jolt object it makes. No entity, component or script holds a Jolt
// pointer, and no header outside this folder names a Jolt type.
//
// Jolt's process-wide state is the one exception. `InitializeGlobal` and
// `ShutdownGlobal` bracket the whole process (01-Architecture.md section 1.6's
// startup and shutdown sequences) because Jolt's allocator, type factory and
// assert hook are globals, and a `PhysicsSystem` that outlives them would hand
// Jolt a freed factory.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Physics/PhysicsBody.h"
#include "Basalt/Physics/PhysicsContacts.h"
#include "Basalt/Physics/PhysicsQueries.h"
#include "Basalt/Scene/Components.h"
#include "glm/glm.hpp"
#include "glm/gtc/quaternion.hpp"

#include <entt/entt.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Jolt is declared here rather than included, so that a header the rest of
// the engine may see never pulls a Jolt header in (07-Physics.md). The
// definitions are only needed where these pointers are constructed or
// destroyed, which is this class's implementation file.
namespace JPH
{
	class PhysicsSystem;
	class TempAllocatorImpl;
	class JobSystemThreadPool;
	class BroadPhaseLayerInterface;
	class ObjectVsBroadPhaseLayerFilter;
	class ObjectLayerPairFilter;
} // namespace JPH

namespace Basalt
{
	class Scene;
	class AssetManagerBase;
	// Section 7.4.4's listener. Declared here and defined in the implementation's
	// own header, so a header the rest of the engine sees names no Jolt type.
	class JoltContactListener;
	// Section 7.5.1's record, which holds a `JPH::CharacterVirtual` and so lives
	// in the implementation file. Only ever held through a `Scope` here, and the
	// map that holds it is destroyed where the type is complete.
	struct CharacterRecord;

	// Section 7.4.4 step 5's sort key of one pending contact event.
	struct ContactEventOrder
	{
		// `min(creationIndexA, creationIndexB)`, then `max(...)`.
		uint64_t PairFirst = 0;
		uint64_t PairSecond = 0;
		// 0 for an Enter and 1 for an Exit, so an Enter precedes an Exit of the
		// same pair whatever the event type.
		uint8_t EnterFirst = 0;
		// The receiver's creation index, so the event addressed to the entity
		// created first is delivered first.
		uint64_t Receiver = 0;

		auto operator<=>(const ContactEventOrder&) const = default;
	};

	// The clamped, scene-ready settings of section 7.2.2. Built from the
	// project's `Settings.Physics` (section 7.9) with the scene's own overrides
	// applied, and handed to the `PhysicsSystem` constructor.
	struct PhysicsSettings
	{
		// m/s^2, each component [-1000, 1000].
		glm::vec3 Gravity{ 0.0f, -9.81f, 0.0f };
		// Hz, [30, 240].
		uint32_t FixedRate = 60;
		// [1, 16].
		uint32_t MaxFixedStepsPerFrame = 5;
		// Index is the layer index; `[0]` is "Default" and `[1]` is "Static".
		std::vector<std::string> Layers{ "Default", "Static" };
		// Bit `j` of `CollisionMask[i]` is layer `i` colliding with layer `j`.
		// Symmetric: if `i` lists `j` or `j` lists `i`, both bits are set. The
		// default is section 7.2.2's all-colliding matrix, so a `PhysicsSettings`
		// built by hand rather than read from a project collides like one that
		// says nothing about collisions.
		std::array<uint16_t, 16> CollisionMask = MakeFullCollisionMask();
		// [1024, 1048576].
		uint32_t MaxBodies = 65536;
		uint32_t MaxBodyPairs = 65536;
		uint32_t MaxContactConstraints = 10240;
		// MiB, [4, 512].
		uint32_t TempAllocatorMB = 16;
		// -1 is max(1, hardware_concurrency - 1); otherwise [1, 64].
		int32_t WorkerThreads = -1;

		// The all-colliding matrix section 7.2.2 gives as the default, which is
		// also what a layer missing from `Collisions` gets.
		[[nodiscard]] static std::array<uint16_t, 16> MakeFullCollisionMask();
	};

	// Section 7.7's four ways of pushing a body.
	enum class ForceMode : uint8_t
	{
		Force = 0,
		Impulse = 1,
		VelocityChange = 2,
		Acceleration = 3,
	};

	// A flag set of what changed on a body (section 7.3.6).
	enum class BodyChange : uint8_t
	{
		None = 0,
		Recreate = 1u << 0,
		Properties = 1u << 1,
	};
	BS_DEFINE_ENUM_FLAG_OPERATORS(BodyChange)

	// One running scene's physics. Section 7.2.2's table is the contract; the
	// operations that need bodies, characters or queries arrive with the
	// milestones that own them.
	//
	// Non-copyable, and every member function is main-thread only.
	class PhysicsSystem
	{
	public:
		// Section 7.2.1: Jolt's global state. `Application` calls these once per
		// process, and `PhysicsSystem::Initialize` brings them up itself when nobody
		// has -- a harness with no Application still gets a working simulation, the
		// way `Application::IsMainThread` answers yes for it. Both are idempotent, so
		// a second `InitializeGlobal` and a `ShutdownGlobal` after the state is gone
		// do nothing; the shutdown asserts if a `PhysicsSystem` is still alive.
		static void InitializeGlobal();
		static void ShutdownGlobal();

		// Stores the arguments and nothing else (section 7.2.2). The destructor
		// calls `Shutdown` if the system is still initialised.
		PhysicsSystem(Scene* scene, const PhysicsSettings& settings);
		~PhysicsSystem();

		PhysicsSystem(const PhysicsSystem&) = delete;
		PhysicsSystem& operator=(const PhysicsSystem&) = delete;

		// Section 7.2.3: clamps the settings, then builds Jolt's allocator, job
		// system, three layer objects, physics system and contact listener.
		// Fails only if an allocation throws, which leaves the system unusable
		// and every later call answering "physics unavailable".
		[[nodiscard]] Result<void> Initialize();

		// Section 7.2.5, in its order. Idempotent.
		void Shutdown();

		// --- Bodies (sections 7.3.1, 7.3.3, 7.3.4, 7.3.5, 7.3.6) ---

		// Section 7.3.1's sweep: every eligible entity in the scene, in the
		// creation order section 5.8.2 gives.
		void CreateBodiesForScene();

		// Section 7.3.4's single body. An entity that is not eligible (section
		// 7.3.1) is a no-op with the warning that section lists; the reason for
		// every other failure has been logged by the time this returns.
		void CreateBody(Entity entity);

		// Section 7.3.5. A body whose entity went inactive is already out of the
		// simulation, so it is destroyed without being removed again.
		void DestroyBody(Entity entity);

		// Section 7.3.6: the flags merge per entity and are applied at the start
		// of the next fixed step.
		void MarkBodyChanged(Entity entity, BodyChange flags);

		// Section 7.2's record for an entity, or null when it has no body.
		// Section 7.2.2's operation table does not list a reader, but §7.3.7,
		// §7.4.2 and the collider debug draw all need one, and a test cannot
		// assert a body's motion type any other way; recorded in the M12.2 plan
		// row.
		[[nodiscard]] const PhysicsBodyRecord* FindBodyRecord(Entity entity) const;

		// Section 7.3.3's mesh collider reads the mesh through the asset manager.
		// The system is constructed with the scene and the settings only
		// (section 7.3), and the assets belong to the session that borrows the
		// scene (05 section 5.1.2), so they are handed over by the session.
		void SetAssetManager(AssetManagerBase* assets) { m_Assets = assets; }

		// --- Synchronisation (sections 7.3.7, 7.4) ---

		// Section 7.4.2's seven steps in their order: changes, teleports,
		// kinematic targets, characters, the step itself, the pull and the
		// contacts.
		//
		// Every loop in a step that reads an entity skips one that reports itself
		// invalid: 05-ECS-Scene.md section 5.7.2 step 2 makes an entity invalid the
		// moment it is destroyed, while its body stays in the simulation until the
		// flush's step 4 removes it. Physics keeps simulating such a body for the
		// rest of the frame, which is what section 5.7.2 asks of every subsystem,
		// but it never reads the entity again: reading its components or writing
		// its transform through an invalid `Entity` is a programmer error the
		// entity did not commit.
		void FixedStep(float fixedDeltaTime);

		// Section 7.2.2: the events of the last `FixedStep`, moved out. An empty
		// list is what a step that produced nothing answers.
		[[nodiscard]] std::vector<PhysicsContactEvent> ConsumeContactEvents();

		// Section 7.4.1: a transform write from outside physics. Queues the
		// entity and the static descendants of its subtree for the next step's
		// teleports; dynamic and kinematic descendants are not queued.
		void NotifyTransformChanged(Entity entity);

		// --- Characters (section 7.5) ---
		//
		// A character is not a body: it is a `JPH::CharacterVirtual` moved by hand
		// once per fixed step (section 7.4.2 step 4), with a kinematic inner body
		// so that queries, triggers and contacts can find it. Every one of these
		// fails with `PhysicsNoBody` when the entity has no character, which is
		// what section 7.7's table gives for the rows that need one.

		// Section 7.5.1: build the character of an entity that has a
		// `CharacterController`. An entity without one is a no-op.
		void CreateCharacter(Entity entity);
		// Section 7.5.1's counterpart: the inner body goes with it.
		void DestroyCharacter(Entity entity);

		// The desired *horizontal* velocity, m/s; y is ignored and persists until
		// changed.
		[[nodiscard]] Result<void> CharacterMove(Entity entity, const glm::vec3& horizontalVelocity);
		// Section 7.7: stores the speed and answers whether the character is
		// grounded now, which is what the caller reports back to the script.
		[[nodiscard]] Result<bool> CharacterJump(Entity entity, float speed);
		// Section 7.7: overrides the whole velocity once at the next step.
		[[nodiscard]] Result<void> CharacterSetVelocity(Entity entity, const glm::vec3& velocity);

		[[nodiscard]] Result<bool> CharacterIsGrounded(Entity entity) const;
		// A zero vector when the character is not supported.
		[[nodiscard]] Result<glm::vec3> CharacterGetGroundNormal(Entity entity) const;
		[[nodiscard]] Result<glm::vec3> CharacterGetVelocity(Entity entity) const;

		// --- Queries (section 7.6) ---
		//
		// All of them run on the main thread against the state after the last
		// completed step, and all of them see a character's inner body as the
		// character's entity. `layerMask` is the OR of the named layers' bits and
		// `includeTriggers` is false by default, which leaves a sensor out. A
		// zero-length direction is a caller error: it logs `Error` and answers an
		// empty result rather than dividing by the length.

		[[nodiscard]] std::optional<RaycastHit> Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
			uint32_t layerMask = PhysicsAllLayers, bool includeTriggers = false) const;
		// One hit per body, the closest per body, by distance and then by the
		// hit entity's creation index.
		[[nodiscard]] std::vector<RaycastHit> RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
			uint32_t layerMask = PhysicsAllLayers, bool includeTriggers = false) const;
		[[nodiscard]] std::optional<RaycastHit> SphereCast(const glm::vec3& origin, float radius, const glm::vec3& direction,
			float maxDistance, uint32_t layerMask = PhysicsAllLayers, bool includeTriggers = false) const;
		// Unique entities, in creation order.
		[[nodiscard]] std::vector<Entity> OverlapSphere(
			const glm::vec3& center, float radius, uint32_t layerMask = PhysicsAllLayers, bool includeTriggers = false) const;
		[[nodiscard]] std::vector<Entity> OverlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation,
			uint32_t layerMask = PhysicsAllLayers, bool includeTriggers = false) const;

		// Section 7.3.7: the entity's effective activity changed. Becoming
		// inactive removes the body from the simulation and keeps it; becoming
		// active adds it back with the velocities it was saved with, or creates a
		// body that never existed.
		void OnEntityActiveChanged(Entity entity, bool active);

		// --- Body operations (section 7.7) ---
		//
		// Every one of these fails with `PhysicsNoBody` when the entity has no
		// body and with `PhysicsWrongMotionType` when the operation does not apply
		// to the body's motion type, which is what section 7.7's table says for
		// each row. Angular velocity is degrees per second at this boundary and
		// radians per second inside Jolt.

		[[nodiscard]] Result<void> AddForce(Entity entity, const glm::vec3& value, ForceMode mode);
		[[nodiscard]] Result<void> AddForceAtPosition(Entity entity, const glm::vec3& value, const glm::vec3& position, ForceMode mode);
		// Torque takes `Force` and `Impulse` only (section 7.7).
		[[nodiscard]] Result<void> AddTorque(Entity entity, const glm::vec3& value, ForceMode mode);

		// A Static body reads (0, 0, 0); setting one on a Static body fails.
		[[nodiscard]] Result<glm::vec3> GetLinearVelocity(Entity entity) const;
		[[nodiscard]] Result<void> SetLinearVelocity(Entity entity, const glm::vec3& velocity);
		// Degrees per second.
		[[nodiscard]] Result<glm::vec3> GetAngularVelocity(Entity entity) const;
		[[nodiscard]] Result<void> SetAngularVelocity(Entity entity, const glm::vec3& velocity);

		// Kinematic only. Stored as the next fixed step's target and consumed by
		// it (section 7.4.2 step 3).
		[[nodiscard]] Result<void> MovePosition(Entity entity, const glm::vec3& position);
		[[nodiscard]] Result<void> MoveRotation(Entity entity, const glm::quat& rotation);

		// Section 7.7: `!IsActive`, so a Static body is always asleep.
		[[nodiscard]] bool IsSleeping(Entity entity) const;
		[[nodiscard]] Result<void> WakeUp(Entity entity);
		[[nodiscard]] Result<void> Sleep(Entity entity);

		// Kilograms. `SetMass` also writes `RigidBody.Mass`, so the inspector and
		// the body agree afterwards.
		[[nodiscard]] Result<float> GetMass(Entity entity) const;
		[[nodiscard]] Result<void> SetMass(Entity entity, float mass);

		// --- Layers and settings (sections 7.2.2, 7.2.4) ---

		[[nodiscard]] const PhysicsSettings& GetSettings() const { return m_Settings; }

		// -1 when the name is not a layer.
		[[nodiscard]] int32_t GetLayerIndex(std::string_view name) const;

		// The OR of the named layers' bits. An unknown name logs `Error` and its
		// bit is skipped, so a typo in a query mask is visible and the query
		// still runs.
		[[nodiscard]] uint32_t GetLayerMask(std::span<const std::string_view> names) const;

		[[nodiscard]] glm::vec3 GetGravity() const { return m_Settings.Gravity; }
		void SetGravity(const glm::vec3& gravity);

		// The number of body records. Zero until bodies exist (section 7.3).
		[[nodiscard]] uint32_t GetBodyCount() const;
		[[nodiscard]] bool HasBody(Entity entity) const;
		// Section 7.5's character counterpart of HasBody. The runtime component
		// hooks (05-ECS-Scene.md section 5.7.1) need it to tell "already has a
		// body/character" from "create one".
		[[nodiscard]] bool HasCharacter(Entity entity) const;

	private:
		// Section 7.4.2's steps, in the order the section lists them.
		void ApplyBodyChanges();
		void ApplyTeleports();
		void ApplyKinematicTargets(float fixedDeltaTime);
		// Section 7.4.2 step 4, which is section 7.5.2: every character whose
		// entity is active, in creation order.
		void UpdateCharacters(float fixedDeltaTime);
		void UpdateCharacter(Entity entity, CharacterRecord& record, float fixedDeltaTime);
		// Section 7.5.2 step 9's one event of a character contact, which is
		// always addressed to the character.
		void AppendCharacterContactEvent(Entity entity, CharacterRecord& record, BodyId otherBodyId, bool enter);
		// Section 7.5.1's record of an entity, or null. A character whose entity
		// went inactive still answers: section 7.3.7 keeps it resolvable.
		[[nodiscard]] const CharacterRecord* FindCharacter(Entity entity) const;
		[[nodiscard]] CharacterRecord* FindCharacter(Entity entity);
		// Section 7.6: the entity a hit body belongs to, invalid for a body with no
		// record of its own. The record carries the entity's UUID, which is how the
		// engine refers to an entity across frames.
		[[nodiscard]] Entity EntityOfBody(BodyId bodyId) const;
		// The same record's creation index, which is what section 7.6's two orderings
		// sort by, and 0 for a body with no record.
		[[nodiscard]] uint64_t CreationIndexOfBody(BodyId bodyId) const;
		// The same record for the six public operations, or the error that says why
		// there is none. An entity that does not exist is answered before `GetName`
		// is called, because `GetName` asserts on it -- which is why this exists and
		// `ResolveBody` answers the same way.
		[[nodiscard]] Result<CharacterRecord*> FindCharacterRecord(Entity entity);
		[[nodiscard]] Result<const CharacterRecord*> FindCharacterRecord(Entity entity) const;
		void StepPhysics(float fixedDeltaTime);
		void PullDynamicBodies();

		// Section 7.4.2 step 6 and section 7.5.2 step 8: a physics-owned world
		// pose written into the entity's local transform without notifying, against
		// its parent's current world transform. `fallbackScale` is what a collapsed
		// world transform leaves the local matrix with.
		void WriteWorldPoseToEntity(
			Entity entity, const glm::vec3& worldPosition, const glm::quat& worldRotation, const glm::vec3& fallbackScale);

		// Section 7.4.1's queue insert, deduplicated and in first-insertion
		// order. Called for the entity and for each static descendant.
		void QueueTeleport(Entity entity);

		// Section 7.4.2 step 7: drain the listener, fold the raw contacts through
		// the pair reference counts and build the events.
		void DispatchContacts();

		// One event and its order key, appended together.
		void AppendContactEvent(const PhysicsContactEvent& event, const ContactEventOrder& order);

		// The record of a body, or null when the body is gone. Contacts are keyed by
		// body id, so this is how a raw contact reaches an entity.
		[[nodiscard]] const PhysicsBodyRecord* RecordOfBody(BodyId bodyId) const;

		// Whether Jolt has taken a body out of the active list, which is what it does
		// to a body that has come to rest (section 7.4.4 step 2's exception). A body
		// that left the active list has its contacts dropped, and that is not the pair
		// separating.
		[[nodiscard]] bool IsAsleep(const PhysicsBodyRecord& record) const;

		// Section 7.3.5 step 2's one Exit, addressed to the surviving entity.
		void AppendExitEvent(const PhysicsBodyRecord& receiver, const PhysicsBodyRecord& other);

		// Section 7.3.5 step 2 and 7.3.7: the Exit events of every pair this
		// body takes part in, for the *other* entity only, and the pairs erased.
		// Called by `DestroyBody` and by deactivation, both of which end a contact
		// without Jolt reporting it.
		void AppendPairExitEvents(Entity entity);

		// Section 7.4.2 step 1's recreate, which step 2's scale change also
		// needs: the body is destroyed and built again from the components, and a
		// dynamic body's velocity is restored when both the old and the new body
		// are dynamic.
		void RecreateBody(Entity entity);

		// Section 7.4.2 step 1's Properties branch.
		void ApplyProperties(Entity entity, const PhysicsBodyRecord& record);

		// Section 7.4.2 step 2's one `Error` per entity.
		bool ReportNonFiniteTransformOnce(Entity entity);

		// Section 7.7's mass, read through Jolt under a read lock. Zero when the
		// body has none, which a force then scales to nothing.
		[[nodiscard]] float MassOf(Entity entity) const;

		// Section 7.7's first two rows: the packed body id of an entity whose
		// body's motion type is one of `motionTypes` and that is in the simulation,
		// or the code the table gives when it is not. An empty `motionTypes` means
		// any motion type. Records with `InSimulation == false` answer
		// `PhysicsNoBody`, which is what section 7.3.7's last bullet asks for.
		[[nodiscard]] Result<BodyId> ResolveBody(Entity entity, std::initializer_list<uint8_t> motionTypes) const;

		// The two pieces of process state section 7.2.1 asserts on: whether the
		// globals are live, and how many instances are.
		static inline bool s_GlobalInitialized = false;
		static inline int32_t s_LiveInstances = 0;

		Scene* m_Scene = nullptr;
		PhysicsSettings m_Settings;
		// Section 7.2's private state. Section 7.2.2's table keys `m_Bodies` by
		// `entt::entity` and stores a `JPH::BodyID` in the record; the integral
		// value and Jolt's packed id are used instead because this folder keeps
		// Jolt out of its headers and `entt::entity` has no `std::hash`.
		std::unordered_map<uint32_t, PhysicsBodyRecord> m_Bodies;
		std::unordered_map<uint32_t, uint32_t> m_BodyToEntity;
		// Section 7.2's `m_Characters`, keyed by the entity's entt integral value
		// for the same reason `m_Bodies` is: the record holds a Jolt type.
		std::unordered_map<uint32_t, Scope<CharacterRecord>> m_Characters;
		std::vector<std::pair<Entity, BodyChange>> m_ChangeQueue;
		// Section 7.4.1's teleport queue, in first-insertion order, and the set
		// that keeps it free of duplicates. Both queues hold entities rather than
		// the entt handles the section's private state names, because
		// `PhysicsSystem` cannot rebuild an `Entity` from a handle -- that
		// constructor is `Scene`'s -- and the queues are consumed by code that has
		// to hand the entity back to the scene.
		std::vector<Entity> m_TeleportQueue;
		std::unordered_set<uint32_t> m_TeleportQueued;
		AssetManagerBase* m_Assets = nullptr;
		// Section 7.3.4 step 5 reports the body limit once per session.
		bool m_BodyLimitReported = false;
		// Section 7.4.2 step 5's capacity `Warn`s, one bit per flag, also once per
		// session.
		uint8_t m_CapacityReported = 0;
		// The entities whose non-finite transform has already been reported
		// (section 7.4.2 step 2: once per entity, not once per write).
		std::unordered_set<uint32_t> m_NonFiniteReported;
		// Section 7.4.4: how many sub-shape contacts each body pair has, so a pair
		// touching through two compound children is one Enter and one Exit. A
		// `std::map` because the events are dispatched in a fixed order and
		// unordered iteration must never produce one (05-ECS-Scene.md 5.8.2).
		std::map<BodyPairKey, uint32_t> m_PairRefCounts;
		// The pairs whose Exit was held back because Jolt put one of their bodies to
		// sleep rather than the bodies separating (section 7.4.4 step 2). Their count
		// still stands, and the next Added for the pair reopens the touch instead of
		// counting it a second time.
		std::set<BodyPairKey> m_SleptPairs;
		// Section 7.4.2 step 7's output, moved out by `ConsumeContactEvents`.
		std::vector<PhysicsContactEvent> m_PendingEvents;
		// The order keys of `m_PendingEvents`, one per event, appended by the same
		// helper that appends the event so the two cannot drift apart. Section
		// 7.4.4 step 5's sort needs the creation indices of both entities of a
		// pair, and by dispatch time the record of a destroyed one is gone -- the
		// event itself carries UUIDs, which say nothing about order.
		std::vector<ContactEventOrder> m_PendingEventOrders;

		Scope<JPH::TempAllocatorImpl> m_TempAllocator;
		Scope<JPH::JobSystemThreadPool> m_JobSystem;
		Scope<JPH::BroadPhaseLayerInterface> m_BroadPhaseLayers;
		Scope<JPH::ObjectVsBroadPhaseLayerFilter> m_ObjectVsBroadPhaseFilter;
		Scope<JPH::ObjectLayerPairFilter> m_ObjectLayerPairFilter;
		Scope<JoltContactListener> m_ContactListener;
		Scope<JPH::PhysicsSystem> m_JoltSystem;
	};
} // namespace Basalt
