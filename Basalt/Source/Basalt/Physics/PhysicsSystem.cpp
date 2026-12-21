#include "PhysicsSystem.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Math.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "ColliderOutlines.h"
#include "JoltContactListener.h"
#include "JoltLayers.h"
#include "JoltUtils.h"
#include "PhysicsSettingsJson.h"
#include "PhysicsShapes.h"

// Jolt's own umbrella header comes first: it defines the macros and core types
// every other Jolt header assumes.
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/EPhysicsUpdateError.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numeric>
#include <set>
#include <thread>

namespace Basalt
{
	std::array<uint16_t, 16> PhysicsSettings::MakeFullCollisionMask()
	{
		std::array<uint16_t, 16> mask{};
		mask.fill(0xFFFF);
		return mask;
	}

	// Section 7.5.1's record. Defined here rather than in `PhysicsSystem.h`
	// because it holds a Jolt type, which no header outside this folder may name.
	struct CharacterRecord
	{
		explicit CharacterRecord(JPH::Ref<JPH::CharacterVirtual> character) : Character(std::move(character)) {}

		JPH::Ref<JPH::CharacterVirtual> Character;
		// Section 7.5.1's table, field for field.
		glm::vec3 DesiredHorizontalVelocity{ 0.0f };
		std::optional<float> PendingJumpSpeed;
		std::optional<glm::vec3> PendingSetVelocity;
		std::set<uint32_t> PreviousContacts;
		uint64_t CreationIndex = 0;
		// Three more the table does not list. Section 7.5.2 step 9 addresses an
		// event by the entity's UUID, the update's filters are built from the
		// object layer its named layer maps to, and section 7.3.7 has to know
		// whether the inner body is in the simulation at all.
		UUID Uuid{};
		JPH::ObjectLayer ObjectLayer = 0;
		bool InSimulation = true;
	};

	namespace
	{
		// Section 7.2.1 step 2: Jolt's printf-style trace goes to the engine log.
		void JoltTraceCallback(const char* inFormat, ...)
		{
			char buffer[1024];
			va_list args;
			va_start(args, inFormat);
			vsnprintf(buffer, sizeof(buffer), inFormat, args);
			va_end(args);
			BS_CORE_TRACE_TAG("Physics", "{}", buffer);
		}

		// Section 7.2.1 step 3: a Jolt assert is Critical here, and it breaks into
		// a debugger when one is attached rather than ending the process.
#if defined(JPH_ENABLE_ASSERTS)
		bool JoltAssertCallback(const char* inExpression, const char* inMessage, const char* inFile, uint32_t inLine)
		{
			BS_CORE_CRITICAL_TAG(
				"Physics", "Jolt assertion '{}' failed at {}:{}: {}", inExpression, inFile, inLine, inMessage ? inMessage : "");
			// Section 7.2.1 step 3: break into the debugger when one is attached,
			// and end the process when there is none to break into.
			if (PlatformUtils::IsDebuggerAttached()) return true;
			std::abort();
		}
#endif

		// Clamps one integer setting and logs the one `Warn` section 7.2.3 step 1
		// asks for when it does.
		uint32_t ClampSetting(uint32_t value, uint32_t low, uint32_t high, std::string_view name)
		{
			if (value >= low && value <= high) return value;
			const uint32_t clamped = std::clamp(value, low, high);
			BS_CORE_WARN_TAG("Physics", "Physics setting '{}' out of range, clamped to {}", name, clamped);
			return clamped;
		}

		float ClampGravityComponent(float value, std::string_view axis)
		{
			if (value >= -1000.0f && value <= 1000.0f) return value;
			const float clamped = std::clamp(value, -1000.0f, 1000.0f);
			BS_CORE_WARN_TAG("Physics", "Physics setting 'Gravity.{}' out of range, clamped to {}", axis, clamped);
			return clamped;
		}

		// Jolt's packed id, which is the `BodyId` every record holds.
		uint32_t BodyIdOf(const JPH::BodyID& id)
		{
			return id.GetIndexAndSequenceNumber();
		}

		// Section 7.4.2 step 2: a transform with a NaN or an infinity in it has no
		// pose to teleport to.
		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool IsFinite(const glm::quat& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
		}
	} // namespace

	void PhysicsSystem::InitializeGlobal()
	{
		BS_CORE_ASSERT(Application::IsMainThread(), "physics globals are process-wide and main-thread only");

		// Idempotent, the way ScriptEngine::InitializeGlobal is (9.5.1): a scene
		// started by a harness with no Application brings the globals up itself, and
		// the first Application -- or the next case's guard -- to ask again is told
		// nothing new. Jolt's state is process-wide, so the second call has nothing
		// to do and doing it again would register the types twice.
		if (s_GlobalInitialized) return;

		// No live-instance assertion here, although section 7.2.1 asks for one on
		// the way down: the instance that reaches this line is the one bringing the
		// globals up, and a `PhysicsSystem` built before an Application exists has
		// nobody else to ask.

		JPH::RegisterDefaultAllocator();
		JPH::Trace = JoltTraceCallback;
#if defined(JPH_ENABLE_ASSERTS)
		JPH::AssertFailed = JoltAssertCallback;
#endif

		// Section 7.2.1 step 4: Jolt's factory is a global pointer the type
		// registration writes through, so the engine owns the object and hands Jolt
		// the address. This is one of the two sanctioned uses of `new` in the
		// physics folder; `ShutdownGlobal` deletes it.
		JPH::Factory::sInstance = new JPH::Factory();
		BS_CORE_VERIFY(JPH::Factory::sInstance != nullptr, "the Jolt factory could not be allocated");
		JPH::RegisterTypes();

		s_GlobalInitialized = true;
	}

	void PhysicsSystem::ShutdownGlobal()
	{
		// Nothing to reverse when InitializeGlobal never ran: a harness may have
		// started a scene and stopped it without an Application ever bracketing the
		// process, and the second shutdown is then a no-op rather than a bug.
		if (!s_GlobalInitialized) return;

		BS_CORE_ASSERT(s_LiveInstances == 0, "physics globals are shut down while {} PhysicsSystem instances are alive", s_LiveInstances);

		JPH::UnregisterTypes();
		delete JPH::Factory::sInstance;
		JPH::Factory::sInstance = nullptr;

		s_GlobalInitialized = false;
	}

	PhysicsSystem::PhysicsSystem(Scene* scene, const PhysicsSettings& settings) : m_Scene(scene), m_Settings(settings)
	{
		++s_LiveInstances;
	}

	PhysicsSystem::~PhysicsSystem()
	{
		Shutdown();
		--s_LiveInstances;
	}

	Result<void> PhysicsSystem::Initialize()
	{
		if (m_JoltSystem != nullptr) return {};

		BS_CORE_ASSERT(Application::IsMainThread(), "PhysicsSystem is main-thread only");

		// Section 7.2.1 hands the process globals to `Application`, which is the
		// owner in a game. A harness that drives the engine library directly has no
		// Application -- the reason `Application::IsMainThread` answers yes for one
		// -- and Jolt's factory is a global pointer `RegisterTypes` writes through, so
		// a system that assumed someone else had set it up would dereference a null
		// factory. Ensuring them here costs one branch and makes a bare `Scene` a
		// complete owner of its own physics.
		InitializeGlobal();

		try
		{
			// Section 7.2.3 step 1: clamp, with one warning per value.
			m_Settings.Gravity.x = ClampGravityComponent(m_Settings.Gravity.x, "X");
			m_Settings.Gravity.y = ClampGravityComponent(m_Settings.Gravity.y, "Y");
			m_Settings.Gravity.z = ClampGravityComponent(m_Settings.Gravity.z, "Z");
			m_Settings.FixedRate = ClampSetting(m_Settings.FixedRate, 30, 240, "FixedRate");
			m_Settings.MaxFixedStepsPerFrame = ClampSetting(m_Settings.MaxFixedStepsPerFrame, 1, 16, "MaxFixedStepsPerFrame");
			m_Settings.MaxBodies = ClampSetting(m_Settings.MaxBodies, 1024, 1048576, "MaxBodies");
			m_Settings.MaxBodyPairs = ClampSetting(m_Settings.MaxBodyPairs, 1024, 1048576, "MaxBodyPairs");
			m_Settings.MaxContactConstraints = ClampSetting(m_Settings.MaxContactConstraints, 1024, 1048576, "MaxContactConstraints");
			m_Settings.TempAllocatorMB = ClampSetting(m_Settings.TempAllocatorMB, 4, 512, "TempAllocatorMB");
			if (m_Settings.WorkerThreads < -1 || m_Settings.WorkerThreads > 64)
			{
				const int32_t clamped = std::clamp(m_Settings.WorkerThreads, -1, 64);
				BS_CORE_WARN_TAG("Physics", "Physics setting 'WorkerThreads' out of range, clamped to {}", clamped);
				m_Settings.WorkerThreads = clamped;
			}
			if (m_Settings.Layers.size() > 16)
			{
				BS_CORE_ERROR_TAG("Physics", "{} physics layers were declared; at most 16 are used", m_Settings.Layers.size());
				m_Settings.Layers.resize(16);
			}

			// Step 2 and 3: Jolt's allocator and job system.
			m_TempAllocator = CreateScope<JPH::TempAllocatorImpl>(static_cast<size_t>(m_Settings.TempAllocatorMB) * 1024 * 1024);
			const int32_t workers = m_Settings.WorkerThreads >= 1
				? m_Settings.WorkerThreads
				: std::max<int32_t>(1, static_cast<int32_t>(std::thread::hardware_concurrency()) - 1);
			m_JobSystem = CreateScope<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, workers);

			// Step 4: the three layer objects of section 7.2.4.
			m_BroadPhaseLayers = CreateScope<BroadPhaseLayerMapping>();
			m_ObjectVsBroadPhaseFilter = CreateScope<ObjectVsBroadPhaseFilter>();
			m_ObjectLayerPairFilter = CreateScope<ObjectLayerPairFilterImpl>(m_Settings.CollisionMask);

			// Step 5: the physics system. The body-mutex count is Jolt's default.
			m_JoltSystem = CreateScope<JPH::PhysicsSystem>();
			m_JoltSystem->Init(m_Settings.MaxBodies, 0, m_Settings.MaxBodyPairs, m_Settings.MaxContactConstraints, *m_BroadPhaseLayers,
				*m_ObjectVsBroadPhaseFilter, *m_ObjectLayerPairFilter);

			// Steps 6 and 7: gravity and the contact listener.
			m_JoltSystem->SetGravity(ToJolt(m_Settings.Gravity));
			m_ContactListener = CreateScope<JoltContactListener>();
			m_JoltSystem->SetContactListener(m_ContactListener.get());
		}
		catch (const std::bad_alloc&)
		{
			// Section 7.2.3: the only failure this boundary reports. The scene
			// starts without physics rather than half-initialised.
			Shutdown();
			return MakeError(ErrorCode::PhysicsInitFailed, "physics could not allocate {} MiB for Jolt", m_Settings.TempAllocatorMB);
		}

		return {};
	}

	void PhysicsSystem::Shutdown()
	{
		// Section 7.2.5 step 1: the characters go first, in reverse creation
		// order, and before the physics system -- a `CharacterVirtual` removes and
		// destroys its inner body through the system it was made with.
		std::vector<std::pair<uint64_t, uint32_t>> byCreation;
		byCreation.reserve(m_Characters.size());
		for (const auto& entry : m_Characters)
			byCreation.emplace_back(entry.second->CreationIndex, entry.first);
		std::stable_sort(
			byCreation.begin(), byCreation.end(), [](const auto& left, const auto& right) { return left.first > right.first; });
		for (const auto& entry : byCreation)
		{
			const auto character = m_Characters.find(entry.second);
			if (character == m_Characters.end()) continue;
			const BodyId innerBody = BodyIdOf(character->second->Character->GetInnerBodyID());
			character->second.reset();
			m_BodyToEntity.erase(innerBody);
		}
		m_Characters.clear();

		// The rest of section 7.2.5, in its order. Bodies do not exist until
		// section 7.3, so there is nothing to remove from the simulation yet.
		m_JoltSystem.reset();
		m_ContactListener.reset();
		m_ObjectLayerPairFilter.reset();
		m_ObjectVsBroadPhaseFilter.reset();
		m_BroadPhaseLayers.reset();
		m_JobSystem.reset();
		m_TempAllocator.reset();
	}

	int32_t PhysicsSystem::GetLayerIndex(std::string_view name) const
	{
		for (size_t i = 0; i < m_Settings.Layers.size(); ++i)
		{
			if (m_Settings.Layers[i] == name) return static_cast<int32_t>(i);
		}
		return -1;
	}

	uint32_t PhysicsSystem::GetLayerMask(std::span<const std::string_view> names) const
	{
		uint32_t mask = 0;
		for (const std::string_view name : names)
		{
			const int32_t index = GetLayerIndex(name);
			if (index < 0)
			{
				BS_CORE_ERROR_TAG("Physics", "'{}' is not a physics layer", name);
				continue;
			}
			mask |= 1u << static_cast<uint32_t>(index);
		}
		return mask;
	}

	void PhysicsSystem::SetGravity(const glm::vec3& gravity)
	{
		m_Settings.Gravity = gravity;
		if (m_JoltSystem != nullptr) m_JoltSystem->SetGravity(ToJolt(gravity));
	}

	// --- Bodies (07-Physics.md sections 7.3.1, 7.3.3, 7.3.4) ---

	namespace
	{
		// Section 7.3.4 step 3's motion type mapping.
		JPH::EMotionType MotionTypeFor(BodyType type)
		{
			switch (type)
			{
				case BodyType::Static:
					return JPH::EMotionType::Static;
				case BodyType::Kinematic:
					return JPH::EMotionType::Kinematic;
				case BodyType::Dynamic:
					return JPH::EMotionType::Dynamic;
			}
			return JPH::EMotionType::Dynamic;
		}

		// Section 7.2.4's encoding, which puts a static body and a moving body on
		// the same named layer into different object layers.
		JPH::ObjectLayer ObjectLayerFor(
			const PhysicsSettings& settings, const std::string& layerName, JPH::EMotionType motionType, std::string_view entityName)
		{
			int32_t index = -1;
			for (size_t i = 0; i < settings.Layers.size(); ++i)
			{
				if (settings.Layers[i] == layerName)
				{
					index = static_cast<int32_t>(i);
					break;
				}
			}
			if (index < 0)
			{
				index = 0;
				BS_CORE_WARN_TAG("Physics", "Unknown physics layer '{}' on '{}'; using Default", layerName, entityName);
			}
			return static_cast<JPH::ObjectLayer>(
				MakePhysicsObjectLayer(static_cast<uint32_t>(index), motionType != JPH::EMotionType::Static));
		}

		// The four collider components an entity can have, in section 7.3.3's
		// fixed order. A null pointer is "this collider is absent".
		struct EntityColliders
		{
			const BoxColliderComponent* Box = nullptr;
			const SphereColliderComponent* Sphere = nullptr;
			const CapsuleColliderComponent* Capsule = nullptr;
			const MeshColliderComponent* Mesh = nullptr;
			int Count = 0;
		};

		EntityColliders CollectColliders(Entity entity)
		{
			EntityColliders colliders;
			if (const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>())
			{
				colliders.Box = box;
				++colliders.Count;
			}
			if (const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>())
			{
				colliders.Sphere = sphere;
				++colliders.Count;
			}
			if (const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>())
			{
				colliders.Capsule = capsule;
				++colliders.Count;
			}
			if (const MeshColliderComponent* mesh = entity.TryGetComponent<MeshColliderComponent>())
			{
				colliders.Mesh = mesh;
				++colliders.Count;
			}
			return colliders;
		}

		// One body waiting to be handed to Jolt. `Shape` keeps the shape alive
		// beside the settings that point at it: a `BodyCreationSettings` holds a
		// *shape pointer*, not a reference.
		struct PendingBody
		{
			JPH::BodyCreationSettings Settings;
			JPH::Ref<JPH::Shape> Shape;
			PhysicsBodyRecord Record;
			// Section 7.3.4 step 6: a static body is added without activation.
			bool Activated = false;
		};

		uint32_t EntityKey(Entity entity)
		{
			return static_cast<uint32_t>(entity.GetHandle());
		}

		JPH::BodyID ToJoltBodyId(BodyId bodyId)
		{
			// Jolt's packed id is its own `BodyID`: index below bit 23, sequence
			// number above.
			return JPH::BodyID{ bodyId };
		}

		// Section 7.3.3's mesh source: the collider's own mesh, else the entity's
		// mesh component. No asset manager means no mesh, which the shape factory
		// turns into its own warning.
		Ref<Mesh> ResolveMesh(AssetManagerBase* assets, Entity entity, const MeshColliderComponent& collider)
		{
			UUID handle = collider.Mesh;
			if (!handle.IsValid())
			{
				if (const MeshComponent* mesh = entity.TryGetComponent<MeshComponent>()) handle = mesh->Mesh;
			}
			if (assets == nullptr || !handle.IsValid()) return nullptr;
			return assets->GetAsset<Mesh>(handle);
		}

		// Section 7.3.3's four rows in its order, into one compound (or a single
		// shape when there is one collider), plus the material numbers of the
		// first collider that produced a shape.
		bool BuildBody(Scene& scene, AssetManagerBase* assets, const PhysicsSettings& settings, Entity entity,
			const RigidBodyComponent& body, std::string_view bodyName, const EntityColliders& colliders, PendingBody& outPending)
		{
			// Section 7.3.2: the world transform is current at the call, and
			// physics uses its nearest TRS whatever the decomposition found.
			const glm::mat4 world = scene.GetWorldTransform(entity);
			glm::vec3 translation{ 0.0f };
			glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 worldScale{ 1.0f };
			// A collapsed transform -- a zero scale anywhere in the chain -- has
			// no direction to recover, so section 3.15 says the rotation is
			// identity and the scale holds the measured lengths. Physics goes on
			// with those lengths and says why.
			if (!Math::DecomposeTransform(world, translation, rotation, worldScale))
			{
				BS_CORE_WARN_TAG("Physics", "'{}' has a collapsed world transform; physics uses its measured axis lengths", bodyName);
			}

			const bool isDynamic = body.Type == BodyType::Dynamic;

			std::vector<JPH::Ref<JPH::Shape>> children;
			children.reserve(colliders.Count);
			ColliderShape first;
			const auto remember = [&first](const ColliderShape& built)
			{
				if (!first.HasShape()) first = built;
			};

			if (colliders.Box != nullptr)
			{
				const ColliderShape built = BuildBoxColliderShape(*colliders.Box, worldScale, bodyName);
				remember(built);
				children.push_back(built.Shape);
			}
			if (colliders.Sphere != nullptr)
			{
				const ColliderShape built = BuildSphereColliderShape(*colliders.Sphere, worldScale, bodyName);
				remember(built);
				children.push_back(built.Shape);
			}
			if (colliders.Capsule != nullptr)
			{
				const ColliderShape built = BuildCapsuleColliderShape(*colliders.Capsule, worldScale, bodyName);
				remember(built);
				children.push_back(built.Shape);
			}
			if (colliders.Mesh != nullptr)
			{
				const ColliderShape built = BuildMeshColliderShape(
					*colliders.Mesh, ResolveMesh(assets, entity, *colliders.Mesh).get(), worldScale, isDynamic, bodyName);
				remember(built);
				children.push_back(built.Shape);
			}

			const JPH::Ref<JPH::Shape> shape = MakeCompoundShape(std::move(children), bodyName);
			// Section 7.3.3: a shape Jolt refused is an absent collider, and a
			// body with no shape has nothing to be.
			if (shape == nullptr) return false;

			JPH::EAllowedDOFs allowedDOFs = JPH::EAllowedDOFs::All;
			if (body.LockTranslation.x) allowedDOFs &= ~JPH::EAllowedDOFs::TranslationX;
			if (body.LockTranslation.y) allowedDOFs &= ~JPH::EAllowedDOFs::TranslationY;
			if (body.LockTranslation.z) allowedDOFs &= ~JPH::EAllowedDOFs::TranslationZ;
			if (body.LockRotation.x) allowedDOFs &= ~JPH::EAllowedDOFs::RotationX;
			if (body.LockRotation.y) allowedDOFs &= ~JPH::EAllowedDOFs::RotationY;
			if (body.LockRotation.z) allowedDOFs &= ~JPH::EAllowedDOFs::RotationZ;

			JPH::EMotionType motionType = MotionTypeFor(body.Type);
			// Jolt requires a dynamic body to have at least one free DOF.
			if (isDynamic && allowedDOFs == JPH::EAllowedDOFs::None)
			{
				BS_CORE_WARN_TAG("Physics", "All degrees of freedom locked on '{}'; body created as Kinematic", bodyName);
				motionType = JPH::EMotionType::Kinematic;
			}

			PendingBody pending;
			pending.Shape = shape;
			pending.Settings.SetShape(shape.GetPtr());
			pending.Settings.mPosition = JPH::RVec3{ translation.x, translation.y, translation.z };
			pending.Settings.mRotation = JPH::Quat{ rotation.x, rotation.y, rotation.z, rotation.w };
			pending.Settings.mMotionType = motionType;
			pending.Settings.mObjectLayer = ObjectLayerFor(settings, body.Layer, motionType, bodyName);
			// Section 7.3.4 step 4's table.
			pending.Settings.mFriction = first.Friction;
			pending.Settings.mRestitution = first.Restitution;
			pending.Settings.mLinearDamping = body.LinearDamping;
			pending.Settings.mAngularDamping = body.AngularDamping;
			pending.Settings.mGravityFactor = body.GravityFactor;
			pending.Settings.mIsSensor = body.IsTrigger;
			pending.Settings.mCollideKinematicVsNonDynamic = body.IsTrigger;
			pending.Settings.mMotionQuality = body.ContinuousDetection ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
			pending.Settings.mAllowedDOFs = allowedDOFs;
			pending.Settings.mAllowSleeping = true;
			pending.Settings.mUserData = EntityKey(entity);

			if (motionType == JPH::EMotionType::Dynamic)
			{
				// Jolt computes the inertia from the shape and the collider
				// density and scales it to `Mass`, so `Mass` is always the total.
				pending.Settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
				pending.Settings.mMassPropertiesOverride.mMass = body.Mass;
				// Creation only: a recreation must not reset a velocity a force
				// has already changed.
				pending.Settings.mLinearVelocity = ToJolt(body.InitialLinearVelocity);
				pending.Settings.mAngularVelocity = ToJolt(glm::radians(body.InitialAngularVelocity));
			}

			pending.Record.MotionType = static_cast<uint8_t>(motionType);
			pending.Record.IsSensor = body.IsTrigger;
			pending.Record.Uuid = entity.GetUUID();
			pending.Record.Restitution = first.Restitution;
			pending.Record.InSimulation = true;
			pending.Record.BuiltScale = worldScale;
			if (const IDComponent* id = entity.TryGetComponent<IDComponent>()) pending.Record.CreationIndex = id->CreationIndex;
			pending.Activated = motionType != JPH::EMotionType::Static;

			outPending = std::move(pending);
			return true;
		}

		// Section 7.3.4 step 5's one `Error` per session: a full body budget is
		// not something to repeat per entity.
		void ReportBodyLimit(const PhysicsSettings& settings, bool& reported, std::string_view entityName)
		{
			if (reported) return;
			reported = true;
			BS_CORE_ERROR_TAG("Physics", "Physics body limit ({}) reached; '{}' has no body", settings.MaxBodies, entityName);
		}

		// Section 7.3.1: a collider with no `RigidBody` gets a Static body on the
		// Static layer that is never a trigger, whatever the colliders say.
		RigidBodyComponent MakeImplicitStaticBody(const PhysicsSettings& settings)
		{
			RigidBodyComponent body;
			body.Type = BodyType::Static;
			body.IsTrigger = false;
			body.Layer = settings.Layers.size() > 1 ? settings.Layers[1] : "Static";
			return body;
		}

		// Section 7.3.1's answer to "does this entity get a body, and with what
		// description": null when it does not, the `RigidBody` to build with
		// otherwise.
		const RigidBodyComponent* BodyDescriptionFor(
			Entity entity, const EntityColliders& colliders, const PhysicsSettings& settings, std::string_view bodyName)
		{
			if (colliders.Count == 0)
			{
				// Section 7.3.1's special case, and the only one `Warn`s.
				if (entity.HasComponent<RigidBodyComponent>())
				{
					BS_CORE_WARN_TAG("Physics", "RigidBody on '{}' has no collider component; no body created", bodyName);
				}
				return nullptr;
			}

			// Section 7.3.1's character rule: a character is section 7.5's, and
			// the `RigidBody` beside it is ignored.
			if (entity.HasComponent<CharacterControllerComponent>())
			{
				if (entity.HasComponent<RigidBodyComponent>())
				{
					BS_CORE_ERROR_TAG("Physics",
						"'{}' has a CharacterController and a RigidBody; the character is created and the body is ignored", bodyName);
				}
				return nullptr;
			}

			const RigidBodyComponent* body = entity.TryGetComponent<RigidBodyComponent>();
			if (body != nullptr) return body;

			// The implicit static body lives in a `static` so the pointer handed
			// back out stays valid for the length of one call.
			static RigidBodyComponent implicitBody;
			implicitBody = MakeImplicitStaticBody(settings);
			return &implicitBody;
		}
	} // namespace

	void PhysicsSystem::CreateBody(Entity entity)
	{
		if (m_JoltSystem == nullptr || m_Scene == nullptr) return;
		if (!entity.IsValid()) return;

		// Section 7.3.1: a character is section 7.5's and never a body, so the two
		// never share an entity's slot.
		if (entity.HasComponent<CharacterControllerComponent>())
		{
			CreateCharacter(entity);
			return;
		}

		// Section 7.3.1: an inactive entity has no body until it becomes active,
		// and becoming active is §7.3.7's business, not this one's.
		if (!entity.IsActive()) return;

		const EntityColliders colliders = CollectColliders(entity);
		const RigidBodyComponent* description = BodyDescriptionFor(entity, colliders, m_Settings, entity.GetName());
		if (description == nullptr) return;

		PendingBody pending;
		if (!BuildBody(*m_Scene, m_Assets, m_Settings, entity, *description, entity.GetName(), colliders, pending)) return;

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		JPH::Body* created = bodies.CreateBody(pending.Settings);
		if (created == nullptr)
		{
			ReportBodyLimit(m_Settings, m_BodyLimitReported, entity.GetName());
			return;
		}

		const JPH::BodyID id = created->GetID();
		// Section 7.3.4 step 6: a static body sleeps the moment it is added.
		bodies.AddBody(id, pending.Activated ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);

		// Section 7.3.4 step 7.
		const uint32_t key = EntityKey(entity);
		pending.Record.JoltBodyId = BodyIdOf(id);
		m_Bodies[key] = std::move(pending.Record);
		m_BodyToEntity[pending.Record.JoltBodyId] = key;
	}

	void PhysicsSystem::CreateBodiesForScene()
	{
		if (m_JoltSystem == nullptr || m_Scene == nullptr) return;

		// Section 7.3.1's sweep, in the deterministic order section 5.8.2 gives.
		std::vector<PendingBody> pending;
		std::vector<uint32_t> keys;
		for (Entity entity : m_Scene->GetEntitiesInCreationOrder())
		{
			// An inactive entity has no body until it becomes active.
			if (!entity.IsActive()) continue;

			const EntityColliders colliders = CollectColliders(entity);
			const RigidBodyComponent* description = BodyDescriptionFor(entity, colliders, m_Settings, entity.GetName());
			if (description == nullptr) continue;

			PendingBody built;
			if (!BuildBody(*m_Scene, m_Assets, m_Settings, entity, *description, entity.GetName(), colliders, built)) continue;
			pending.push_back(std::move(built));
			keys.push_back(EntityKey(entity));
		}
		if (pending.empty()) return;

		// Section 7.3.4 step 6: the scene path batches the adds. Jolt adds a
		// batch with one activation mode, so there are two of them -- the bodies
		// that start awake and the ones that start asleep.
		std::vector<JPH::BodyID> awake;
		std::vector<JPH::BodyID> asleep;
		awake.reserve(pending.size());
		asleep.reserve(pending.size());

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		for (PendingBody& candidate : pending)
		{
			JPH::Body* created = bodies.CreateBody(candidate.Settings);
			if (created == nullptr)
			{
				ReportBodyLimit(m_Settings, m_BodyLimitReported, std::string{});
				continue;
			}
			const JPH::BodyID id = created->GetID();
			candidate.Record.JoltBodyId = BodyIdOf(id);
			(candidate.Activated ? awake : asleep).push_back(id);
		}

		const auto addBatch = [&bodies](std::vector<JPH::BodyID>& ids, JPH::EActivation activation)
		{
			if (ids.empty()) return;
			const auto state = bodies.AddBodiesPrepare(ids.data(), static_cast<int>(ids.size()));
			bodies.AddBodiesFinalize(ids.data(), static_cast<int>(ids.size()), state, activation);
		};
		addBatch(asleep, JPH::EActivation::DontActivate);
		addBatch(awake, JPH::EActivation::Activate);

		// Section 7.3.4 step 7: the bodies that were created are the ones that
		// are recorded, and only those.
		for (size_t i = 0; i < pending.size(); ++i)
		{
			if (pending[i].Record.JoltBodyId == 0) continue;
			m_Bodies[keys[i]] = std::move(pending[i].Record);
			m_BodyToEntity[pending[i].Record.JoltBodyId] = keys[i];
		}

		// Section 7.5.1: the characters come after the bodies, in creation order.
		// They are made one at a time because each one makes its own inner body.
		for (const Entity entity : m_Scene->GetEntitiesInCreationOrder())
		{
			if (!entity.HasComponent<CharacterControllerComponent>()) continue;
			CreateCharacter(entity);
		}
	}

	void PhysicsSystem::DestroyBody(Entity entity)
	{
		// Section 7.3.1: a character takes the place a body would, so it is
		// destroyed the same way -- section 7.4.2 step 1 recreates both through
		// these two.
		if (entity.IsValid() && entity.HasComponent<CharacterControllerComponent>())
		{
			DestroyCharacter(entity);
			return;
		}

		const auto record = m_Bodies.find(EntityKey(entity));
		if (record == m_Bodies.end()) return;
		const uint32_t bodyId = record->second.JoltBodyId;

		// Section 7.3.5 step 2: the pairs this body takes part in end here, and
		// they are reported before the record is erased, because the events are
		// addressed by the UUID the record carries.
		AppendPairExitEvents(entity);

		if (m_JoltSystem != nullptr)
		{
			JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
			const JPH::BodyID id = ToJoltBodyId(bodyId);
			// Section 7.3.7: a body whose entity went inactive is already out of
			// the simulation, so it is destroyed without being removed again.
			if (record->second.InSimulation) bodies.RemoveBody(id);
			bodies.DestroyBody(id);
		}

		const uint32_t key = EntityKey(entity);
		m_Bodies.erase(record);
		m_BodyToEntity.erase(bodyId);
		// Section 7.3.5 step 4: a queued change or teleport for a body that no
		// longer exists would rebuild or move nothing.
		std::erase_if(m_ChangeQueue, [key](const auto& queued) { return EntityKey(queued.first) == key; });
		std::erase_if(m_TeleportQueue, [key](const Entity& queued) { return EntityKey(queued) == key; });
		m_TeleportQueued.erase(key);
	}

	void PhysicsSystem::MarkBodyChanged(Entity entity, BodyChange flags)
	{
		if (flags == BodyChange::None) return;
		const uint32_t key = EntityKey(entity);
		for (auto& queued : m_ChangeQueue)
		{
			if (EntityKey(queued.first) != key) continue;
			// Section 7.3.6: the flags merge per entity.
			queued.second = queued.second | flags;
			return;
		}
		m_ChangeQueue.emplace_back(entity, flags);
	}

	const PhysicsBodyRecord* PhysicsSystem::FindBodyRecord(Entity entity) const
	{
		const auto record = m_Bodies.find(EntityKey(entity));
		return record == m_Bodies.end() ? nullptr : &record->second;
	}

	std::string BodyIdToString(BodyId bodyId)
	{
		// The two halves Jolt's own id is made of -- the index and the sequence
		// number above it -- so a log line can be read back into a `BodyID`.
		return std::to_string(bodyId & 0x7FFFFFu) + ":" + std::to_string(bodyId >> 23);
	}

	BodyPairKey MakeBodyPairKey(BodyId first, BodyId second)
	{
		return first <= second ? BodyPairKey{ first, second } : BodyPairKey{ second, first };
	}

	uint32_t PhysicsSystem::GetBodyCount() const
	{
		return static_cast<uint32_t>(m_Bodies.size());
	}

	bool PhysicsSystem::HasBody(Entity entity) const
	{
		return m_Bodies.count(EntityKey(entity)) != 0;
	}

	bool PhysicsSystem::HasCharacter(Entity entity) const
	{
		if (!entity.IsValid()) return false;
		return m_Characters.count(static_cast<uint32_t>(entity.GetHandle())) != 0;
	}

	// --- Characters (07-Physics.md section 7.5) ---

	namespace
	{
		// Section 7.5.1 step 4: a character never tilts, so the rotation Jolt
		// gets is the entity's yaw alone. Looking straight up or down leaves the
		// yaw undefined, and then the character keeps facing +Z.
		JPH::Quat YawOnlyOf(const glm::quat& worldRotation)
		{
			const glm::vec3 forward = worldRotation * glm::vec3(0.0f, 0.0f, 1.0f);
			const glm::vec3 flat(forward.x, 0.0f, forward.z);
			if (glm::length(flat) < 1.0e-4f) return JPH::Quat::sIdentity();
			return ToJolt(glm::angleAxis(std::atan2(flat.x, flat.z), glm::vec3(0.0f, 1.0f, 0.0f)));
		}

	} // namespace

	const CharacterRecord* PhysicsSystem::FindCharacter(Entity entity) const
	{
		if (!entity.IsValid()) return nullptr;
		const auto record = m_Characters.find(static_cast<uint32_t>(entity.GetHandle()));
		return record == m_Characters.end() ? nullptr : record->second.get();
	}

	CharacterRecord* PhysicsSystem::FindCharacter(Entity entity)
	{
		if (!entity.IsValid()) return nullptr;
		const auto record = m_Characters.find(static_cast<uint32_t>(entity.GetHandle()));
		return record == m_Characters.end() ? nullptr : record->second.get();
	}

	Result<CharacterRecord*> PhysicsSystem::FindCharacterRecord(Entity entity)
	{
		if (!entity.IsValid()) return MakeError(ErrorCode::PhysicsNoBody, "an entity that does not exist has no character");
		CharacterRecord* record = FindCharacter(entity);
		if (record == nullptr) return MakeError(ErrorCode::PhysicsNoBody, "'{}' has no character controller", entity.GetName());
		return record;
	}

	Result<const CharacterRecord*> PhysicsSystem::FindCharacterRecord(Entity entity) const
	{
		if (!entity.IsValid()) return MakeError(ErrorCode::PhysicsNoBody, "an entity that does not exist has no character");
		const CharacterRecord* record = FindCharacter(entity);
		if (record == nullptr) return MakeError(ErrorCode::PhysicsNoBody, "'{}' has no character controller", entity.GetName());
		return record;
	}

	void PhysicsSystem::CreateCharacter(Entity entity)
	{
		if (!entity.IsValid() || m_JoltSystem == nullptr || m_Scene == nullptr) return;
		const CharacterControllerComponent* controller = entity.TryGetComponent<CharacterControllerComponent>();
		if (controller == nullptr) return;
		// Section 7.3.1: an inactive entity has nothing until it becomes active,
		// and becoming active is section 7.3.7's business.
		if (!entity.IsActive()) return;

		const std::string name = entity.GetName();
		const uint32_t key = EntityKey(entity);
		// A recreate (section 7.4.2 step 1) comes through here with the old
		// character still in the map.
		DestroyCharacter(entity);

		float height = controller->Height;
		const float radius = controller->Radius;
		if (height < 2.0f * radius)
		{
			BS_CORE_WARN_TAG("Physics", "Character on '{}' is shorter than its diameter; Height raised to {}", name, 2.0f * radius);
			height = 2.0f * radius;
		}

		glm::vec3 position{ 0.0f };
		glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 worldScale{ 1.0f };
		if (!Math::DecomposeTransform(m_Scene->GetWorldTransform(entity), position, rotation, worldScale))
		{
			BS_CORE_WARN_TAG("Physics", "'{}' has a collapsed world transform; the character keeps its measured axis lengths", name);
		}
		// Section 7.5.1 step 2: the scale is ignored, but a silent one is a bug in
		// the scene rather than a feature, so it is said.
		if (worldScale != glm::vec3(1.0f))
		{
			BS_CORE_WARN_TAG("Physics", "Character on '{}' has a world scale of {}, {}, {}; it is built unscaled", name, worldScale.x,
				worldScale.y, worldScale.z);
		}

		// Section 7.5.1 step 2's shape, centred on the entity's origin: the feet
		// are half a height below it. A height of exactly two radii is a sphere.
		// The dimensions come from the same function the editor's collider outline
		// draws (ColliderOutlines.h), so the gizmo and the character cannot
		// disagree about the capsule's size.
		const float halfHeightCyl = MakeCharacterCapsule(height, radius).HalfHeight;
		JPH::CapsuleShapeSettings capsule(halfHeightCyl, radius);
		JPH::SphereShapeSettings sphere(radius);
		const JPH::ShapeSettings* shapeSettings =
			halfHeightCyl > 0.0f ? static_cast<const JPH::ShapeSettings*>(&capsule) : static_cast<const JPH::ShapeSettings*>(&sphere);
		const JPH::ShapeSettings::ShapeResult built = shapeSettings->Create();
		if (built.HasError())
		{
			BS_CORE_ERROR_TAG("Physics", "Failed to create the character shape on '{}': {}", name, built.GetError().c_str());
			return;
		}

		JPH::CharacterVirtualSettings settings;
		settings.mShape = built.Get();
		settings.mUp = JPH::Vec3::sAxisY();
		settings.mMaxSlopeAngle = glm::radians(controller->MaxSlopeAngle);
		settings.mMaxStrength = 100.0f;
		settings.mCharacterPadding = 0.02f;
		settings.mPenetrationRecoverySpeed = 1.0f;
		settings.mPredictiveContactDistance = 0.1f;
		// The plane through the centre of the bottom hemisphere: a contact below
		// it is not support.
		settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), halfHeightCyl);
		settings.mEnhancedInternalEdgeRemoval = true;
		settings.mInnerBodyShape = built.Get();
		// Section 7.2.4: a character moves, so its inner body is on the moving
		// object layer of the named layer.
		settings.mInnerBodyLayer = ObjectLayerFor(m_Settings, controller->Layer, JPH::EMotionType::Kinematic, name);

		// Section 7.5.1 step 4. Jolt's intrusive reference count deletes the
		// character when the last `Ref` goes; the constructor copies what it needs
		// out of `settings`, which is why this one is a local.
		JPH::Ref<JPH::CharacterVirtual> character = new JPH::CharacterVirtual(
			&settings, JPH::RVec3{ position.x, position.y, position.z }, YawOnlyOf(rotation), key, m_JoltSystem.get());

		Scope<CharacterRecord> record = CreateScope<CharacterRecord>(std::move(character));

		// Section 7.5.1 step 5: the inner body is what queries and contacts find.
		// It is read before the record is moved into the map, because moving a
		// `Scope` leaves the local holding nothing.
		const BodyId innerBody = BodyIdOf(record->Character->GetInnerBodyID());

		if (const IDComponent* id = entity.TryGetComponent<IDComponent>())
		{
			record->CreationIndex = id->CreationIndex;
			record->Uuid = id->ID;
		}
		record->ObjectLayer = settings.mInnerBodyLayer;
		m_Characters[key] = std::move(record);
		m_BodyToEntity[innerBody] = key;
	}

	void PhysicsSystem::DestroyCharacter(Entity entity)
	{
		if (!entity.IsValid()) return;
		const auto record = m_Characters.find(EntityKey(entity));
		if (record == m_Characters.end()) return;

		// The destructor removes and destroys the inner body itself, so the id has
		// to be read before it runs.
		const BodyId innerBody = BodyIdOf(record->second->Character->GetInnerBodyID());
		record->second.reset();
		m_Characters.erase(record);
		m_BodyToEntity.erase(innerBody);
	}

	Result<void> PhysicsSystem::CharacterMove(Entity entity, const glm::vec3& horizontalVelocity)
	{
		const Result<CharacterRecord*> found = FindCharacterRecord(entity);
		if (found.IsError()) return found.GetError();
		CharacterRecord* const record = found.GetValue();
		// Section 7.5.1: y is ignored -- a character's vertical speed is the
		// simulation's, not the caller's.
		record->DesiredHorizontalVelocity = glm::vec3(horizontalVelocity.x, 0.0f, horizontalVelocity.z);
		return {};
	}

	Result<bool> PhysicsSystem::CharacterJump(Entity entity, const float speed)
	{
		if (!std::isfinite(speed))
			return MakeError(ErrorCode::InvalidArgument, "the jump speed of '{}' is not a finite number", entity.GetName());
		const Result<CharacterRecord*> found = FindCharacterRecord(entity);
		if (found.IsError()) return found.GetError();
		CharacterRecord* const record = found.GetValue();

		// Section 7.7: the answer is whether the character is grounded *now*; the
		// jump itself waits for the next fixed step and is dropped if it is not.
		record->PendingJumpSpeed = speed;
		return record->Character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
	}

	Result<void> PhysicsSystem::CharacterSetVelocity(Entity entity, const glm::vec3& velocity)
	{
		if (!IsFinite(velocity))
		{
			return MakeError(ErrorCode::InvalidArgument, "the velocity of '{}' is not finite", entity.GetName());
		}
		const Result<CharacterRecord*> found = FindCharacterRecord(entity);
		if (found.IsError()) return found.GetError();
		CharacterRecord* const record = found.GetValue();
		record->PendingSetVelocity = velocity;
		return {};
	}

	Result<bool> PhysicsSystem::CharacterIsGrounded(Entity entity) const
	{
		const Result<const CharacterRecord*> found = FindCharacterRecord(entity);
		if (found.IsError()) return found.GetError();
		return found.GetValue()->Character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
	}

	Result<glm::vec3> PhysicsSystem::CharacterGetGroundNormal(Entity entity) const
	{
		const Result<const CharacterRecord*> found = FindCharacterRecord(entity);
		if (found.IsError()) return found.GetError();
		// Section 7.5.2: a zero vector when the character is not supported.
		const JPH::Ref<JPH::CharacterVirtual>& character = found.GetValue()->Character;
		const JPH::Vec3 normal = character->IsSupported() ? character->GetGroundNormal() : JPH::Vec3::sZero();
		return ToGlm(normal);
	}

	Result<glm::vec3> PhysicsSystem::CharacterGetVelocity(Entity entity) const
	{
		const Result<const CharacterRecord*> found = FindCharacterRecord(entity);
		if (found.IsError()) return found.GetError();
		return ToGlm(found.GetValue()->Character->GetLinearVelocity());
	}

	// Section 7.5.2 step 9's one event of a character contact. A character is
	// always the receiver: Jolt's character collision reports what the character
	// touched, and the entity on the other side is named rather than addressed.
	void PhysicsSystem::AppendCharacterContactEvent(Entity entity, CharacterRecord& record, const BodyId otherBodyId, const bool enter)
	{
		const PhysicsBodyRecord* other = RecordOfBody(otherBodyId);
		// Section 7.4.4 step 2's rule: a body that is already gone is not reported
		// on. For a character that is also every body without a record of its own,
		// which is another character's inner body.
		if (other == nullptr) return;

		PhysicsContactEvent event;
		// A sensor on the other side makes it a trigger contact. Section 7.5.2 step 9
		// reads the contact's `mIsSensorB` for an Enter and the record's `IsSensor`
		// for an Exit; the two always agree, and only the record is reachable from a
		// body id.
		if (other->IsSensor)
		{
			event.Type = enter ? PhysicsContactEvent::EventType::TriggerEnter : PhysicsContactEvent::EventType::TriggerExit;
		}
		else
		{
			event.Type = enter ? PhysicsContactEvent::EventType::CollisionEnter : PhysicsContactEvent::EventType::CollisionExit;
		}
		event.EntityA = record.Uuid;
		event.EntityB = other->Uuid;
		// No impulse: section 7.4.4 step 3's estimate is built from a mass, and a
		// `CharacterVirtual` has none -- its own mass is how hard it pushes other
		// bodies, not something it can be pushed by.

		ContactEventOrder order{ std::min(record.CreationIndex, other->CreationIndex), std::max(record.CreationIndex, other->CreationIndex),
			enter ? static_cast<uint8_t>(0) : static_cast<uint8_t>(1), record.CreationIndex };
		AppendContactEvent(event, order);
	}

	// Section 7.5.2, one character. Kept beside `UpdateCharacters` because the
	// two are one algorithm: the loop is the creation order and this is the body.
	void PhysicsSystem::UpdateCharacter(Entity entity, CharacterRecord& record, const float fixedDeltaTime)
	{
		JPH::CharacterVirtual& character = *record.Character;

		// The character's own gravity, which is the project's scaled by the
		// component's factor (section 7.3.6: a factor change needs no recreate).
		const float gravityFactor =
			entity.HasComponent<CharacterControllerComponent>() ? entity.GetComponent<CharacterControllerComponent>().GravityFactor : 1.0f;
		const JPH::Vec3 gravity = ToJolt(m_Settings.Gravity * gravityFactor);

		glm::vec3 position{ 0.0f };
		glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 worldScale{ 1.0f };
		const glm::mat4 world = m_Scene->GetWorldTransform(entity);
		const bool hasTransform = Math::DecomposeTransform(world, position, rotation, worldScale);
		if (hasTransform && (!IsFinite(position) || !IsFinite(rotation)))
		{
			ReportNonFiniteTransformOnce(entity);
			return;
		}

		// Step 1: what the last update left.
		const JPH::Vec3 groundVelocity = character.GetGroundVelocity();
		const bool onGround = character.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;

		JPH::Vec3 velocity;
		if (record.PendingSetVelocity.has_value())
		{
			// Step 2: a knockback replaces the whole velocity, once.
			velocity = ToJolt(*record.PendingSetVelocity);
			record.PendingSetVelocity.reset();
			record.PendingJumpSpeed.reset();
		}
		else
		{
			float vertical = character.GetLinearVelocity().GetY();
			// Step 3: standing on the ground, the vertical speed is the ground's,
			// so a moving platform carries the character rather than detaching it.
			if (onGround && vertical <= 0.0f)
			{
				vertical = groundVelocity.GetY();
			}
			else
			{
				vertical += gravity.GetY() * fixedDeltaTime;
			}

			// Step 4: the jump, which only a grounded character gets.
			if (record.PendingJumpSpeed.has_value())
			{
				if (onGround) vertical = *record.PendingJumpSpeed;
				record.PendingJumpSpeed.reset();
			}

			// Step 5: the horizontal speed is the desired one, plus the ground's
			// own movement on the XZ plane.
			glm::vec3 horizontal = record.DesiredHorizontalVelocity;
			if (onGround) horizontal += glm::vec3(groundVelocity.GetX(), 0.0f, groundVelocity.GetZ());
			velocity = ToJolt(horizontal) + JPH::Vec3{ 0.0f, vertical, 0.0f };
		}

		// Step 6.
		character.SetLinearVelocity(velocity);
		if (hasTransform) character.SetRotation(YawOnlyOf(rotation));

		// Step 7: Jolt's own step-up, stick-to-floor and stair walk.
		const float stepHeight =
			entity.HasComponent<CharacterControllerComponent>() ? entity.GetComponent<CharacterControllerComponent>().StepHeight : 0.0f;
		JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings;
		updateSettings.mStickToFloorStepDown = JPH::Vec3{ 0.0f, -0.5f, 0.0f };
		updateSettings.mWalkStairsStepUp = JPH::Vec3{ 0.0f, stepHeight, 0.0f };
		updateSettings.mWalkStairsMinStepForward = 0.02f;
		updateSettings.mWalkStairsStepForwardTest = 0.15f;
		updateSettings.mWalkStairsCosAngleForwardContact = std::cos(glm::radians(75.0f));
		updateSettings.mWalkStairsStepDownExtra = JPH::Vec3::sZero();

		JPH::DefaultBroadPhaseLayerFilter broadPhaseFilter(m_JoltSystem->GetDefaultBroadPhaseLayerFilter(record.ObjectLayer));
		JPH::DefaultObjectLayerFilter objectLayerFilter(m_JoltSystem->GetDefaultLayerFilter(record.ObjectLayer));
		JPH::IgnoreSingleBodyFilter innerBodyFilter(character.GetInnerBodyID());
		JPH::ShapeFilter shapeFilter;
		character.ExtendedUpdate(
			fixedDeltaTime, gravity, updateSettings, broadPhaseFilter, objectLayerFilter, innerBodyFilter, shapeFilter, *m_TempAllocator);
		// Step 8: the pose belongs to the character now.
		const JPH::RVec3 characterPosition = character.GetPosition();
		WriteWorldPoseToEntity(entity, glm::vec3(characterPosition.GetX(), characterPosition.GetY(), characterPosition.GetZ()),
			hasTransform ? rotation : glm::quat{ 1.0f, 0.0f, 0.0f, 0.0f }, worldScale);

		// Step 9: what the character touched this step, against what it touched
		// the last one.
		std::set<uint32_t> current;
		for (const JPH::CharacterContact& contact : character.GetActiveContacts())
		{
			// A predictive contact that never became one is not a contact.
			if (!contact.mHadCollision) continue;
			current.insert(contact.mBodyB.GetIndexAndSequenceNumber());
		}

		// Section 7.4.4 step 5's order asks for the Enter before the Exit of one
		// pair, so the two sets are appended in that order rather than as they are
		// discovered. Both are already ascending: a `std::set` iterates in order.
		for (const uint32_t bodyId : current)
		{
			if (record.PreviousContacts.count(bodyId) != 0) continue;
			AppendCharacterContactEvent(entity, record, bodyId, true);
		}
		for (const uint32_t bodyId : record.PreviousContacts)
		{
			if (current.count(bodyId) != 0) continue;
			AppendCharacterContactEvent(entity, record, bodyId, false);
		}
		record.PreviousContacts = std::move(current);
	}

	void PhysicsSystem::UpdateCharacters(float fixedDeltaTime)
	{
		if (m_Scene == nullptr || m_Characters.empty()) return;

		// Section 7.4.2 step 4: in creation order, which is the order the scene
		// hands its entities out in and the only way back from a record to the
		// `Entity` it belongs to.
		for (const Entity entity : m_Scene->GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid()) continue;
			const auto record = m_Characters.find(EntityKey(entity));
			// Section 7.3.7: a character whose entity is inactive is skipped, its
			// inner body already out of the simulation.
			if (record == m_Characters.end() || !record->second->InSimulation) continue;
			UpdateCharacter(entity, *record->second, fixedDeltaTime);
		}
	}

	// --- Synchronisation (07-Physics.md sections 7.3.7, 7.4) ---

	namespace
	{
		// Section 7.7's mass range, which is `RigidBody.Mass`'s own.
		constexpr float MinMass = 0.001f;
		constexpr float MaxMass = 1000000.0f;

		// Section 7.7: angular velocity is degrees per second at this boundary and
		// radians per second inside Jolt.
		JPH::Vec3 ToJoltDegrees(const glm::vec3& degreesPerSecond)
		{
			return ToJolt(glm::radians(degreesPerSecond));
		}

		glm::vec3 FromJoltDegrees(const JPH::Vec3& radiansPerSecond)
		{
			return glm::degrees(ToGlm(radiansPerSecond));
		}

		// Section 7.4.2 step 5: one `Warn` per flag, naming the setting that
		// would raise the limit.
		const char* CapacitySettingName(JPH::EPhysicsUpdateError flag)
		{
			switch (flag)
			{
				case JPH::EPhysicsUpdateError::ManifoldCacheFull:
					return "MaxContactConstraints";
				case JPH::EPhysicsUpdateError::BodyPairCacheFull:
					return "MaxBodyPairs";
				case JPH::EPhysicsUpdateError::ContactConstraintsFull:
					return "MaxContactConstraints";
				default:
					return nullptr;
			}
		}
	} // namespace

	void PhysicsSystem::FixedStep(float fixedDeltaTime)
	{
		if (m_JoltSystem == nullptr || m_Scene == nullptr) return;
		// A step of zero or less moves nothing and Jolt would divide by it.
		if (!(fixedDeltaTime > 0.0f)) return;

		ApplyBodyChanges();
		ApplyTeleports();
		ApplyKinematicTargets(fixedDeltaTime);
		// Section 7.4.2 step 4: section 7.5.2.
		UpdateCharacters(fixedDeltaTime);
		StepPhysics(fixedDeltaTime);
		PullDynamicBodies();
		DispatchContacts();
	}

	void PhysicsSystem::OnEntityActiveChanged(Entity entity, bool active)
	{
		if (m_JoltSystem == nullptr || m_Scene == nullptr) return;
		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();

		// Section 7.3.7's character rule: the inner body leaves the simulation and
		// the character is skipped by section 7.5.2 while the entity is inactive.
		// What the character did while it was out is dropped rather than reported,
		// so its contacts start empty.
		const auto character = m_Characters.find(EntityKey(entity));
		if (character != m_Characters.end())
		{
			// Already in the state that was asked for.
			if (character->second->InSimulation == active) return;
			JPH::CharacterVirtual& virtualCharacter = *character->second->Character;
			const JPH::BodyID innerBody = virtualCharacter.GetInnerBodyID();
			if (!active)
			{
				bodies.RemoveBody(innerBody);
				character->second->PreviousContacts.clear();
				character->second->InSimulation = false;
				return;
			}
			// Becoming active puts the character where the entity is now: the
			// entity may well have moved while nothing moved it.
			glm::vec3 position{ 0.0f };
			glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 scale{ 1.0f };
			if (Math::DecomposeTransform(m_Scene->GetWorldTransform(entity), position, rotation, scale))
			{
				virtualCharacter.SetPosition(ToJolt(position));
				virtualCharacter.SetRotation(YawOnlyOf(rotation));
			}
			bodies.AddBody(innerBody, JPH::EActivation::Activate);
			character->second->InSimulation = true;
			return;
		}

		const auto record = m_Bodies.find(EntityKey(entity));
		const auto motionType =
			record == m_Bodies.end() ? JPH::EMotionType::Static : static_cast<JPH::EMotionType>(record->second.MotionType);

		if (!active)
		{
			if (record == m_Bodies.end() || !record->second.InSimulation) return;

			// Step 1: the pairs this body takes part in end here, and Jolt is never
			// asked -- `RemoveBody` reports nothing.
			AppendPairExitEvents(entity);

			// Step 2: a body that goes out of the simulation keeps the velocity it
			// had, so coming back does not restart it from rest.
			if (motionType == JPH::EMotionType::Dynamic)
			{
				const JPH::BodyID id = ToJoltBodyId(record->second.JoltBodyId);
				record->second.SavedLinearVelocity = ToGlm(bodies.GetLinearVelocity(id));
				record->second.SavedAngularVelocity = ToGlm(bodies.GetAngularVelocity(id));
			}

			// Step 3: out of the simulation, still resolvable.
			bodies.RemoveBody(ToJoltBodyId(record->second.JoltBodyId));
			record->second.InSimulation = false;
			return;
		}

		// Becoming active with no record: the entity was inactive when its bodies
		// were built, so it gets one now.
		if (record == m_Bodies.end())
		{
			CreateBody(entity);
			return;
		}
		if (record->second.InSimulation) return;

		const glm::mat4 world = m_Scene->GetWorldTransform(entity);
		glm::vec3 position{ 0.0f };
		glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 scale{ 1.0f };
		if (!Math::DecomposeTransform(world, position, rotation, scale)) return;
		if (!IsFinite(position) || !IsFinite(rotation))
		{
			BS_CORE_ERROR_TAG("Physics", "Non-finite transform on '{}'; body not re-added to the simulation", entity.GetName());
			return;
		}

		// The scale changed while the entity was inactive, so the shape is wrong
		// and the body is built again instead.
		if (scale != record->second.BuiltScale)
		{
			RecreateBody(entity);
			return;
		}

		const JPH::BodyID id = ToJoltBodyId(record->second.JoltBodyId);
		bodies.SetPositionAndRotation(id, ToJolt(position), ToJolt(rotation), JPH::EActivation::DontActivate);
		bodies.AddBody(id, motionType == JPH::EMotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);

		// Step 3: the saved velocities, a dynamic body's alone.
		if (motionType == JPH::EMotionType::Dynamic)
		{
			bodies.SetLinearVelocity(id, ToJolt(record->second.SavedLinearVelocity));
			bodies.SetAngularVelocity(id, ToJoltDegrees(record->second.SavedAngularVelocity));
		}
		record->second.InSimulation = true;
	}

	// Section 7.4.4 step 1's order: the raw queue is folded in a fixed order, so
	// two runs of the same scene pair the same bodies in the same sequence no
	// matter which worker thread reported what.
	bool RawContactBefore(const RawContact& left, const RawContact& right)
	{
		const uint32_t leftFirst = left.First.GetIndexAndSequenceNumber();
		const uint32_t rightFirst = right.First.GetIndexAndSequenceNumber();
		if (leftFirst != rightFirst) return leftFirst < rightFirst;
		const uint32_t leftSecond = left.Second.GetIndexAndSequenceNumber();
		const uint32_t rightSecond = right.Second.GetIndexAndSequenceNumber();
		if (leftSecond != rightSecond) return leftSecond < rightSecond;
		if (left.FirstSubShape.GetValue() != right.FirstSubShape.GetValue())
		{
			return left.FirstSubShape.GetValue() < right.FirstSubShape.GetValue();
		}
		if (left.SecondSubShape.GetValue() != right.SecondSubShape.GetValue())
		{
			return left.SecondSubShape.GetValue() < right.SecondSubShape.GetValue();
		}
		return static_cast<uint8_t>(left.Type) < static_cast<uint8_t>(right.Type);
	}

	// Section 7.4.4 step 5's order.
	bool ContactEventOrderBefore(const ContactEventOrder& left, const ContactEventOrder& right)
	{
		if (left.PairFirst != right.PairFirst) return left.PairFirst < right.PairFirst;
		if (left.PairSecond != right.PairSecond) return left.PairSecond < right.PairSecond;
		if (left.EnterFirst != right.EnterFirst) return left.EnterFirst < right.EnterFirst;
		return left.Receiver < right.Receiver;
	}

	void PhysicsSystem::AppendContactEvent(const PhysicsContactEvent& event, const ContactEventOrder& order)
	{
		m_PendingEvents.push_back(event);
		m_PendingEventOrders.push_back(order);
	}

	const PhysicsBodyRecord* PhysicsSystem::RecordOfBody(BodyId bodyId) const
	{
		const auto owner = m_BodyToEntity.find(bodyId);
		if (owner == m_BodyToEntity.end()) return nullptr;
		const auto record = m_Bodies.find(owner->second);
		return record == m_Bodies.end() ? nullptr : &record->second;
	}

	bool PhysicsSystem::IsAsleep(const PhysicsBodyRecord& record) const
	{
		if (m_JoltSystem == nullptr) return false;
		// A static body never joins the active list, so asking Jolt would call every
		// static body asleep and swallow every exit that names one.
		if (static_cast<JPH::EMotionType>(record.MotionType) == JPH::EMotionType::Static) return false;
		const JPH::BodyID id = ToJoltBodyId(record.JoltBodyId);
		// The record is the caller's proof that the body exists, so the id is current
		// and its sequence number matches; a body destroyed this frame has no record
		// left to ask about.
		if (id.IsInvalid()) return false;
		return !m_JoltSystem->GetBodyInterface().IsActive(id);
	}

	void PhysicsSystem::AppendExitEvent(const PhysicsBodyRecord& receiver, const PhysicsBodyRecord& other)
	{
		// Section 7.4.4 step 3: a sensor on either side of the pair makes the event
		// a trigger event. An Exit carries no point, normal or impulse.
		PhysicsContactEvent event;
		event.Type = receiver.IsSensor || other.IsSensor ? PhysicsContactEvent::EventType::TriggerExit
														 : PhysicsContactEvent::EventType::CollisionExit;
		event.EntityA = receiver.Uuid;
		event.EntityB = other.Uuid;

		ContactEventOrder order{ std::min(receiver.CreationIndex, other.CreationIndex),
			std::max(receiver.CreationIndex, other.CreationIndex), 1, receiver.CreationIndex };
		AppendContactEvent(event, order);
	}

	void PhysicsSystem::AppendPairExitEvents(Entity entity)
	{
		const auto record = m_Bodies.find(EntityKey(entity));
		if (record == m_Bodies.end()) return;
		const BodyId bodyId = record->second.JoltBodyId;

		for (auto pair = m_PairRefCounts.begin(); pair != m_PairRefCounts.end();)
		{
			BodyId otherId = 0;
			bool isPair = false;
			if (pair->first.First == bodyId)
			{
				otherId = pair->first.Second;
				isPair = true;
			}
			else if (pair->first.Second == bodyId)
			{
				otherId = pair->first.First;
				isPair = true;
			}
			if (!isPair)
			{
				++pair;
				continue;
			}

			const PhysicsBodyRecord* other = RecordOfBody(otherId);
			// Section 7.4.4 step 2: a pair whose other body is already gone was
			// reported when that body went. The exit is addressed to the *other*
			// entity -- the one that survived -- and names the body that went.
			if (other != nullptr) AppendExitEvent(*other, record->second);
			// A held-back pair goes with the body: its mark would otherwise survive a
			// body id Jolt hands to somebody else.
			m_SleptPairs.erase(pair->first);
			pair = m_PairRefCounts.erase(pair);
		}
	}

	void PhysicsSystem::DispatchContacts()
	{
		if (m_ContactListener == nullptr) return;
		std::vector<RawContact> raw = m_ContactListener->Drain();
		std::stable_sort(raw.begin(), raw.end(), RawContactBefore);

		for (const RawContact& contact : raw)
		{
			const BodyId firstId = contact.First.GetIndexAndSequenceNumber();
			const BodyId secondId = contact.Second.GetIndexAndSequenceNumber();
			const PhysicsBodyRecord* first = RecordOfBody(firstId);
			const PhysicsBodyRecord* second = RecordOfBody(secondId);
			// Section 7.4.4 step 2: a body destroyed this frame is not reported on.
			// `OnContactRemoved` still arrives for its pairs; the pair was already
			// erased when the body went, so the record is simply gone.
			if (first == nullptr || second == nullptr) continue;

			const BodyPairKey key = MakeBodyPairKey(firstId, secondId);
			if (contact.Type == RawContact::Kind::Added)
			{
				// A pair Jolt took to sleep and then woke is the same touch as before,
				// not a new one: the exit was held back when the body slept, so the
				// count stays where it was and no second Enter is reported.
				if (m_SleptPairs.erase(key) > 0) continue;

				const uint32_t count = ++m_PairRefCounts[key];
				// A pair touching through two compound children is one Enter: the
				// first sub-shape contact opens it and the rest do not.
				if (count != 1) continue;

				// Section 7.4.4 step 3's impulse estimate. Jolt does not expose the
				// solved impulse when the contact is added, so the closing speed
				// along the normal times the reduced mass is what the game gets.
				const glm::vec3 normal = contact.Normal;
				const float restitution = std::max(first->Restitution, second->Restitution);
				const float impulse = std::abs(glm::dot(contact.RelativeVelocity, normal)) * contact.CombinedMass * (1.0f + restitution);
				const glm::vec3 point = contact.Point;

				// Two events, one per entity, each with the normal pointing from the
				// other one towards the receiver. Section 7.4.4's `RawContact`
				// carries one point -- the manifold's first point on body 1 -- so
				// both events name it, which for the second receiver is the point on
				// the body it is touching rather than on itself.
				const auto typeFor = [sensor = contact.AnySensor](bool entering)
				{
					return sensor
						? (entering ? PhysicsContactEvent::EventType::TriggerEnter : PhysicsContactEvent::EventType::TriggerExit)
						: (entering ? PhysicsContactEvent::EventType::CollisionEnter : PhysicsContactEvent::EventType::CollisionExit);
				};

				// Step 5's key: the younger entity's creation index, then the elder's,
				// then -- by the receiver set below -- the elder first.
				const uint64_t firstIndex = first->CreationIndex;
				const uint64_t secondIndex = second->CreationIndex;
				ContactEventOrder order{ std::min(firstIndex, secondIndex), std::max(firstIndex, secondIndex), 0, 0 };

				PhysicsContactEvent forFirst;
				forFirst.Type = typeFor(true);
				forFirst.EntityA = first->Uuid;
				forFirst.EntityB = second->Uuid;
				forFirst.Point = point;
				forFirst.Normal = -normal;
				forFirst.Impulse = impulse;
				order.Receiver = firstIndex;
				AppendContactEvent(forFirst, order);

				PhysicsContactEvent forSecond;
				forSecond.Type = typeFor(true);
				forSecond.EntityA = second->Uuid;
				forSecond.EntityB = first->Uuid;
				forSecond.Point = point;
				forSecond.Normal = normal;
				forSecond.Impulse = impulse;
				order.Receiver = secondIndex;
				AppendContactEvent(forSecond, order);
				continue;
			}

			const auto count = m_PairRefCounts.find(key);
			// Section 7.4.4 step 2: an absent key means `DestroyBody` or the
			// deactivation already reported this pair's exit.
			if (count == m_PairRefCounts.end()) continue;
			if (count->second > 1)
			{
				--count->second;
				continue;
			}
			// Section 7.4.4 step 2's exception. Jolt puts a body that has come to rest
			// out of the active list, and a body that left it has its contacts dropped,
			// so `OnContactRemoved` arrives for a pair that is still touching. That is
			// not a separation: the pair keeps its count. Waking the body makes Jolt
			// add the contacts again, which the mark above turns into the same touch
			// rather than a second Enter.
			if (IsAsleep(*first) || IsAsleep(*second))
			{
				m_SleptPairs.insert(key);
				continue;
			}

			// A separation while both bodies are awake ends the touch for good, so a
			// mark an earlier sleep left behind goes with it.
			m_SleptPairs.erase(key);
			m_PairRefCounts.erase(count);
			AppendExitEvent(*first, *second);
			AppendExitEvent(*second, *first);
		}

		// Section 7.4.4 step 5: the events are dispatched in the fixed order, and
		// the exits `DestroyBody` and the deactivation synthesised since the last
		// drain are part of the same list.
		std::vector<PhysicsContactEvent> events;
		events.swap(m_PendingEvents);
		std::vector<ContactEventOrder> orders;
		orders.swap(m_PendingEventOrders);

		// The two lists are one list seen twice, so a permutation of the indices sorts
		// both at once and a stable sort keeps the order of two events with the same
		// key -- which is what makes a run reproducible.
		std::vector<size_t> sorted(orders.size());
		std::iota(sorted.begin(), sorted.end(), size_t{ 0 });
		std::stable_sort(sorted.begin(), sorted.end(),
			[&orders](size_t left, size_t right) { return ContactEventOrderBefore(orders[left], orders[right]); });

		m_PendingEvents.reserve(sorted.size());
		for (const size_t index : sorted)
			m_PendingEvents.push_back(std::move(events[index]));
		m_PendingEventOrders.reserve(sorted.size());
		for (const size_t index : sorted)
			m_PendingEventOrders.push_back(std::move(orders[index]));
	}

	std::vector<PhysicsContactEvent> PhysicsSystem::ConsumeContactEvents()
	{
		std::vector<PhysicsContactEvent> events;
		events.swap(m_PendingEvents);
		std::vector<ContactEventOrder>().swap(m_PendingEventOrders);
		return events;
	}

	void PhysicsSystem::QueueTeleport(Entity entity)
	{
		const uint32_t key = EntityKey(entity);
		if (!m_TeleportQueued.insert(key).second) return;
		m_TeleportQueue.push_back(entity);
	}

	void PhysicsSystem::NotifyTransformChanged(Entity entity)
	{
		if (m_JoltSystem == nullptr || m_Scene == nullptr) return;
		if (!entity.IsValid()) return;

		// Section 7.4.1: the entity itself, then every descendant that has a
		// Static body. Dynamic descendants are physics' to place and kinematic
		// ones are driven every step, so neither is queued.
		std::vector<Entity> subtree{ entity };
		for (size_t i = 0; i < subtree.size(); ++i)
		{
			const RelationshipComponent* relation = subtree[i].TryGetComponent<RelationshipComponent>();
			if (relation == nullptr) continue;
			for (const UUID& childId : relation->Children)
			{
				const Entity child = m_Scene->FindEntityByUUID(childId);
				if (child.IsValid()) subtree.push_back(child);
			}
		}

		// The entity the write was for is queued whatever it has, so a body
		// created later still sees the write; a descendant is queued only when it
		// has a static body, which is the only kind a teleport moves.
		QueueTeleport(entity);
		for (size_t i = 1; i < subtree.size(); ++i)
		{
			const auto record = m_Bodies.find(EntityKey(subtree[i]));
			if (record != m_Bodies.end() && record->second.MotionType == static_cast<uint8_t>(JPH::EMotionType::Static))
			{
				QueueTeleport(subtree[i]);
			}
		}
	}

	bool PhysicsSystem::ReportNonFiniteTransformOnce(Entity entity)
	{
		const uint32_t key = EntityKey(entity);
		if (!m_NonFiniteReported.insert(key).second) return false;
		BS_CORE_ERROR_TAG("Physics", "Non-finite transform on '{}'; physics teleport skipped", entity.GetName());
		return true;
	}

	void PhysicsSystem::RecreateBody(Entity entity)
	{
		// Step 1: the velocity a dynamic body has is kept across the recreate.
		glm::vec3 savedLinear{ 0.0f };
		glm::vec3 savedAngular{ 0.0f };
		bool wasDynamic = false;
		const auto old = m_Bodies.find(EntityKey(entity));
		if (old != m_Bodies.end() && old->second.MotionType == static_cast<uint8_t>(JPH::EMotionType::Dynamic) && old->second.InSimulation)
		{
			wasDynamic = true;
			const JPH::BodyID id = ToJoltBodyId(old->second.JoltBodyId);
			savedLinear = ToGlm(m_JoltSystem->GetBodyInterface().GetLinearVelocity(id));
			savedAngular = ToGlm(m_JoltSystem->GetBodyInterface().GetAngularVelocity(id));
		}

		DestroyBody(entity);
		CreateBody(entity);

		const auto created = m_Bodies.find(EntityKey(entity));
		if (!wasDynamic || created == m_Bodies.end()) return;
		if (created->second.MotionType != static_cast<uint8_t>(JPH::EMotionType::Dynamic)) return;

		// Step 4: both bodies dynamic, so the velocity survives the shape change.
		const JPH::BodyID id = ToJoltBodyId(created->second.JoltBodyId);
		m_JoltSystem->GetBodyInterface().SetLinearVelocity(id, ToJolt(savedLinear));
		m_JoltSystem->GetBodyInterface().SetAngularVelocity(id, ToJoltDegrees(savedAngular));
	}

	void PhysicsSystem::ApplyProperties(Entity entity, const PhysicsBodyRecord& record)
	{
		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		const JPH::BodyID id = ToJoltBodyId(record.JoltBodyId);
		const auto motionType = static_cast<JPH::EMotionType>(record.MotionType);
		if (motionType == JPH::EMotionType::Static) return;

		const RigidBodyComponent* body = entity.TryGetComponent<RigidBodyComponent>();
		if (body != nullptr)
		{
			bodies.SetGravityFactor(id, body->GravityFactor);
			bodies.SetObjectLayer(id, ObjectLayerFor(m_Settings, body->Layer, motionType, entity.GetName()));
			bodies.SetMotionQuality(id, body->ContinuousDetection ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete);
		}

		// Section 7.3.6: a collider's friction and restitution are applied
		// without a recreate, so they are read off the first collider in section
		// 7.3.3's order -- the one that gave the body its material at creation.
		const EntityColliders colliders = CollectColliders(entity);
		if (const BoxColliderComponent* box = colliders.Box)
		{
			bodies.SetFriction(id, box->Friction);
			bodies.SetRestitution(id, box->Restitution);
		}
		else if (const SphereColliderComponent* sphere = colliders.Sphere)
		{
			bodies.SetFriction(id, sphere->Friction);
			bodies.SetRestitution(id, sphere->Restitution);
		}
		else if (const CapsuleColliderComponent* capsule = colliders.Capsule)
		{
			bodies.SetFriction(id, capsule->Friction);
			bodies.SetRestitution(id, capsule->Restitution);
		}
		else if (const MeshColliderComponent* mesh = colliders.Mesh)
		{
			bodies.SetFriction(id, mesh->Friction);
			bodies.SetRestitution(id, mesh->Restitution);
		}

		// The sensor flag, the kinematic rule that goes with it, the damping and
		// the mass all need the write lock.
		JPH::BodyLockWrite lock(m_JoltSystem->GetBodyLockInterface(), id);
		if (!lock.Succeeded()) return;
		JPH::Body& joltBody = lock.GetBody();
		if (body != nullptr)
		{
			joltBody.SetIsSensor(body->IsTrigger);
			joltBody.SetCollideKinematicVsNonDynamic(body->IsTrigger);
		}
		if (JPH::MotionProperties* properties = joltBody.GetMotionPropertiesUnchecked())
		{
			if (body != nullptr)
			{
				properties->SetLinearDamping(body->LinearDamping);
				properties->SetAngularDamping(body->AngularDamping);
				if (motionType == JPH::EMotionType::Dynamic) properties->ScaleToMass(body->Mass);
			}
		}
	}

	void PhysicsSystem::ApplyBodyChanges()
	{
		if (m_ChangeQueue.empty()) return;

		// Section 7.4.2 step 1: the queue is processed in insertion order and
		// emptied, so a change made while it is applied waits for the next step.
		const auto queued = m_ChangeQueue;
		m_ChangeQueue.clear();
		for (const auto& [entity, flags] : queued)
		{
			if (!entity.IsValid()) continue;
			const bool recreate = (flags & BodyChange::Recreate) != BodyChange::None;
			if (recreate)
			{
				RecreateBody(entity);
				continue;
			}
			if ((flags & BodyChange::Properties) == BodyChange::None) continue;
			const auto record = m_Bodies.find(EntityKey(entity));
			if (record == m_Bodies.end() || !record->second.InSimulation) continue;
			ApplyProperties(entity, record->second);
		}
	}

	void PhysicsSystem::ApplyTeleports()
	{
		if (m_TeleportQueue.empty()) return;

		const auto queue = std::move(m_TeleportQueue);
		m_TeleportQueue.clear();
		m_TeleportQueued.clear();

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		for (const Entity entity : queue)
		{
			// Destroyed this frame: its body goes with the flush, and the entity's
			// transform is not readable any more.
			if (!entity.IsValid()) continue;

			// Section 7.5.1: a character is moved by its position alone -- its
			// rotation comes from the entity every step and its shape ignores the
			// scale.
			const auto character = m_Characters.find(EntityKey(entity));
			if (character != m_Characters.end())
			{
				glm::vec3 teleported{ 0.0f };
				glm::quat teleportRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
				glm::vec3 teleportScale{ 1.0f };
				if (!Math::DecomposeTransform(m_Scene->GetWorldTransform(entity), teleported, teleportRotation, teleportScale)) continue;
				if (!IsFinite(teleported))
				{
					ReportNonFiniteTransformOnce(entity);
					continue;
				}
				if (character->second->InSimulation) character->second->Character->SetPosition(ToJolt(teleported));
				continue;
			}

			const auto record = m_Bodies.find(EntityKey(entity));
			if (record == m_Bodies.end() || !record->second.InSimulation) continue;
			// Step 3 moves a kinematic body; teleporting one would fight it.
			if (record->second.MotionType == static_cast<uint8_t>(JPH::EMotionType::Kinematic)) continue;

			const glm::mat4 world = m_Scene->GetWorldTransform(entity);
			glm::vec3 position{ 0.0f };
			glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 scale{ 1.0f };
			if (!Math::DecomposeTransform(world, position, rotation, scale)) continue;
			if (!IsFinite(position) || !IsFinite(rotation))
			{
				ReportNonFiniteTransformOnce(entity);
				continue;
			}

			// Step 2's last bullet: a world scale that changed cannot be applied
			// to a shape that was already built, so the body is rebuilt now.
			if (scale != record->second.BuiltScale)
			{
				RecreateBody(entity);
				continue;
			}

			bodies.SetPositionAndRotation(
				ToJoltBodyId(record->second.JoltBodyId), ToJolt(position), ToJolt(rotation), JPH::EActivation::Activate);
		}
	}

	void PhysicsSystem::ApplyKinematicTargets(float fixedDeltaTime)
	{
		if (m_Scene == nullptr) return;

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		// Section 7.4.2 step 3: in creation order, so a platform that pushes
		// another pushes them in the order the scene was built in.
		for (const Entity entity : m_Scene->GetEntitiesInCreationOrder())
		{
			if (!entity.IsValid()) continue;
			const auto record = m_Bodies.find(EntityKey(entity));
			if (record == m_Bodies.end() || !record->second.InSimulation) continue;
			if (record->second.MotionType != static_cast<uint8_t>(JPH::EMotionType::Kinematic)) continue;

			// The pending targets, consumed; the entity's current pose otherwise.
			glm::vec3 targetPosition{ 0.0f };
			glm::quat targetRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			const bool hasPosition = record->second.PendingMovePosition.has_value();
			const bool hasRotation = record->second.PendingMoveRotation.has_value();
			if (hasPosition) targetPosition = *record->second.PendingMovePosition;
			if (hasRotation) targetRotation = *record->second.PendingMoveRotation;
			record->second.PendingMovePosition.reset();
			record->second.PendingMoveRotation.reset();

			if (!hasPosition || !hasRotation)
			{
				const glm::mat4 world = m_Scene->GetWorldTransform(entity);
				glm::vec3 position{ 0.0f };
				glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
				glm::vec3 scale{ 1.0f };
				if (Math::DecomposeTransform(world, position, rotation, scale))
				{
					if (!hasPosition) targetPosition = position;
					if (!hasRotation) targetRotation = rotation;
				}
			}

			if (!IsFinite(targetPosition) || !IsFinite(targetRotation))
			{
				ReportNonFiniteTransformOnce(entity);
				continue;
			}

			bodies.MoveKinematic(ToJoltBodyId(record->second.JoltBodyId), ToJolt(targetPosition), ToJolt(targetRotation), fixedDeltaTime);
		}
	}

	void PhysicsSystem::StepPhysics(float fixedDeltaTime)
	{
		// Section 7.4.2 step 5: one collision step per fixed step.
		const JPH::EPhysicsUpdateError error = m_JoltSystem->Update(fixedDeltaTime, 1, m_TempAllocator.get(), m_JobSystem.get());

		for (const JPH::EPhysicsUpdateError flag : { JPH::EPhysicsUpdateError::ManifoldCacheFull,
				 JPH::EPhysicsUpdateError::BodyPairCacheFull, JPH::EPhysicsUpdateError::ContactConstraintsFull })
		{
			if ((error & flag) == JPH::EPhysicsUpdateError::None) continue;
			const uint8_t bit = static_cast<uint8_t>(1u << static_cast<uint32_t>(flag == JPH::EPhysicsUpdateError::ManifoldCacheFull ? 0
															 : flag == JPH::EPhysicsUpdateError::BodyPairCacheFull                   ? 1
																																	 : 2));
			if ((m_CapacityReported & bit) != 0) continue;
			m_CapacityReported = static_cast<uint8_t>(m_CapacityReported | bit);
			BS_CORE_WARN_TAG(
				"Physics", "Physics capacity exceeded: {}; increase Physics.{}", static_cast<uint32_t>(flag), CapacitySettingName(flag));
		}
	}

	// --- Queries (section 7.6) ---

	namespace
	{
		// Section 7.6: a zero-length direction is a caller error rather than a divide
		// by zero, and a NaN direction is the same mistake wearing a hat.
		bool IsUsableDirection(const glm::vec3& direction)
		{
			return std::isfinite(direction.x) && std::isfinite(direction.y) && std::isfinite(direction.z) && glm::length(direction) > 0.0f;
		}

		// Section 7.6's two filters. The object layer filter is the named-layer mask;
		// the body filter is the trigger rule.
		struct QueryFilters
		{
			LayerMaskObjectFilter Layers;
			TriggerBodyFilter Triggers;

			QueryFilters(uint32_t layerMask, bool includeTriggers) : Layers(layerMask), Triggers(includeTriggers) {}
		};

		// Section 7.6's ordering: by distance, then by the hit entity's creation index.
		// An overlap has no distance, so it is ordered by creation index alone.
		struct QueryHit
		{
			RaycastHit Hit;
			uint64_t CreationIndex = 0;
		};

		bool ByDistanceThenCreation(const QueryHit& lhs, const QueryHit& rhs)
		{
			if (lhs.Hit.Distance != rhs.Hit.Distance) return lhs.Hit.Distance < rhs.Hit.Distance;
			return lhs.CreationIndex < rhs.CreationIndex;
		}

		// The hit body's surface normal, or `fallback` when the body cannot be locked.
		glm::vec3 SurfaceNormalOf(const JPH::BodyLockInterface& lockInterface, const JPH::BodyID& bodyId, const JPH::SubShapeID& subShapeId,
			const JPH::Vec3& point, const glm::vec3& fallback)
		{
			JPH::BodyLockRead lock(lockInterface, bodyId);
			if (!lock.Succeeded()) return fallback;
			return ToGlm(lock.GetBody().GetWorldSpaceSurfaceNormal(subShapeId, point));
		}

		// Section 7.6's overlap: every body the shape touches, as unique entities in
		// creation order. `owner` turns a body into the entity and its creation index,
		// which only the physics system knows.
		template<class Owner>
		std::vector<Entity> CollectOverlap(const JPH::NarrowPhaseQuery& query, const JPH::Shape* shape, const JPH::RMat44& transform,
			uint32_t layerMask, bool includeTriggers, Owner&& owner)
		{
			JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
			const QueryFilters filters(layerMask, includeTriggers);
			query.CollideShape(shape, JPH::Vec3::sOne(), transform, JPH::CollideShapeSettings{}, transform.GetTranslation(), collector,
				JPH::BroadPhaseLayerFilter{}, filters.Layers, filters.Triggers);

			std::unordered_set<uint32_t> seen;
			std::vector<QueryHit> hits;
			for (const JPH::CollideShapeResult& result : collector.mHits)
			{
				const uint32_t body = result.mBodyID2.GetIndexAndSequenceNumber();
				if (!seen.insert(body).second) continue;
				const auto pair = owner(body);
				hits.push_back(QueryHit{ RaycastHit{ pair.first }, pair.second });
			}
			std::sort(hits.begin(), hits.end(), ByDistanceThenCreation);

			std::vector<Entity> entities;
			entities.reserve(hits.size());
			for (const QueryHit& hit : hits)
				entities.push_back(hit.Hit.HitEntity);
			return entities;
		}
	} // namespace

	// Section 7.6: the entity a hit body belongs to, through the record's UUID, which
	// is how the engine refers to an entity across frames. A character's inner body
	// answers with the character's entity, as the section requires.
	Entity PhysicsSystem::EntityOfBody(BodyId bodyId) const
	{
		// Both maps are keyed by the entity, so the body is looked up first.
		const auto owner = m_BodyToEntity.find(bodyId);
		if (owner == m_BodyToEntity.end()) return {};

		const UUID* uuid = nullptr;
		if (const auto record = m_Bodies.find(owner->second); record != m_Bodies.end())
			uuid = &record->second.Uuid;
		else if (const auto character = m_Characters.find(owner->second); character != m_Characters.end())
			uuid = &character->second->Uuid;

		if (uuid == nullptr || !uuid->IsValid() || m_Scene == nullptr) return {};
		return m_Scene->FindEntityByUUID(*uuid);
	}

	uint64_t PhysicsSystem::CreationIndexOfBody(BodyId bodyId) const
	{
		const auto owner = m_BodyToEntity.find(bodyId);
		if (owner == m_BodyToEntity.end()) return 0;

		if (const auto record = m_Bodies.find(owner->second); record != m_Bodies.end()) return record->second.CreationIndex;
		if (const auto character = m_Characters.find(owner->second); character != m_Characters.end())
			return character->second->CreationIndex;
		return 0;
	}

	std::optional<RaycastHit> PhysicsSystem::Raycast(
		const glm::vec3& origin, const glm::vec3& direction, float maxDistance, uint32_t layerMask, bool includeTriggers) const
	{
		if (m_JoltSystem == nullptr) return std::nullopt;
		if (!IsUsableDirection(direction))
		{
			BS_CORE_ERROR_TAG("Physics", "Raycast with a zero-length direction");
			return std::nullopt;
		}

		const glm::vec3 unit = direction / glm::length(direction);
		const JPH::RVec3 start(ToJolt(origin));
		// Jolt takes the direction *with its length*: a hit past it is not reported
		// (section 7.6).
		const JPH::Vec3 end(ToJolt(unit * maxDistance));

		JPH::RayCastResult hit;
		const QueryFilters filters(layerMask, includeTriggers);
		const bool any = m_JoltSystem->GetNarrowPhaseQuery().CastRay(
			JPH::RRayCast(start, end), hit, JPH::BroadPhaseLayerFilter{}, filters.Layers, filters.Triggers);
		if (!any) return std::nullopt;

		const JPH::Vec3 point = start + end * hit.mFraction;
		RaycastHit result;
		result.HitEntity = EntityOfBody(hit.mBodyID.GetIndexAndSequenceNumber());
		result.Distance = maxDistance * hit.mFraction;
		result.Point = ToGlm(point);
		// A ray that starts inside a convex shape hits at distance 0, and the normal
		// section 7.6 wants there is the direction back out of the shape.
		result.Normal = result.Distance > 0.0f
			? SurfaceNormalOf(m_JoltSystem->GetBodyLockInterface(), hit.mBodyID, hit.mSubShapeID2, point, -unit)
			: -unit;
		return result;
	}

	std::vector<RaycastHit> PhysicsSystem::RaycastAll(
		const glm::vec3& origin, const glm::vec3& direction, float maxDistance, uint32_t layerMask, bool includeTriggers) const
	{
		std::vector<RaycastHit> hits;
		if (m_JoltSystem == nullptr) return hits;
		if (!IsUsableDirection(direction))
		{
			BS_CORE_ERROR_TAG("Physics", "RaycastAll with a zero-length direction");
			return hits;
		}

		const glm::vec3 unit = direction / glm::length(direction);
		const JPH::RVec3 start(ToJolt(origin));
		const JPH::Vec3 end(ToJolt(unit * maxDistance));

		// Section 7.6: a convex shape is solid, so a ray that starts inside one hits at
		// distance 0 instead of leaving through the far face.
		JPH::RayCastSettings settings;
		settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;
		settings.mTreatConvexAsSolid = true;

		JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
		const QueryFilters filters(layerMask, includeTriggers);
		m_JoltSystem->GetNarrowPhaseQuery().CastRay(
			JPH::RRayCast(start, end), settings, collector, JPH::BroadPhaseLayerFilter{}, filters.Layers, filters.Triggers);

		// One hit per body, and the closest one of it.
		std::vector<QueryHit> found;
		std::unordered_map<uint32_t, size_t> closest;
		for (const JPH::RayCastResult& result : collector.mHits)
		{
			const uint32_t body = result.mBodyID.GetIndexAndSequenceNumber();
			const JPH::Vec3 point = start + end * result.mFraction;

			QueryHit hit;
			hit.CreationIndex = CreationIndexOfBody(body);
			hit.Hit.HitEntity = EntityOfBody(body);
			hit.Hit.Distance = maxDistance * result.mFraction;
			hit.Hit.Point = ToGlm(point);
			hit.Hit.Normal = result.mFraction > 0.0f
				? SurfaceNormalOf(m_JoltSystem->GetBodyLockInterface(), result.mBodyID, result.mSubShapeID2, point, -unit)
				: -unit;

			const auto entry = closest.find(body);
			if (entry == closest.end())
			{
				closest[body] = found.size();
				found.push_back(hit);
			}
			else if (found[entry->second].Hit.Distance > hit.Hit.Distance)
				found[entry->second] = hit;
		}

		std::sort(found.begin(), found.end(), ByDistanceThenCreation);
		hits.reserve(found.size());
		for (const QueryHit& queryHit : found)
			hits.push_back(queryHit.Hit);
		return hits;
	}

	std::optional<RaycastHit> PhysicsSystem::SphereCast(const glm::vec3& origin, float radius, const glm::vec3& direction,
		float maxDistance, uint32_t layerMask, bool includeTriggers) const
	{
		if (m_JoltSystem == nullptr || radius <= 0.0f) return std::nullopt;
		if (!IsUsableDirection(direction))
		{
			BS_CORE_ERROR_TAG("Physics", "SphereCast with a zero-length direction");
			return std::nullopt;
		}

		const glm::vec3 unit = direction / glm::length(direction);
		const JPH::RVec3 start(ToJolt(origin));
		const JPH::Vec3 end(ToJolt(unit * maxDistance));

		JPH::SphereShape sphere(radius);
		const JPH::RShapeCast cast =
			JPH::RShapeCast::sFromWorldTransform(&sphere, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(start), end);

		JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
		const QueryFilters filters(layerMask, includeTriggers);
		m_JoltSystem->GetNarrowPhaseQuery().CastShape(
			cast, JPH::ShapeCastSettings{}, start, collector, JPH::BroadPhaseLayerFilter{}, filters.Layers, filters.Triggers);
		if (!collector.HadHit()) return std::nullopt;

		const JPH::ShapeCastResult& result = collector.mHit;
		RaycastHit hit;
		hit.HitEntity = EntityOfBody(result.mBodyID2.GetIndexAndSequenceNumber());
		hit.Distance = maxDistance * result.mFraction;
		hit.Point = ToGlm(result.mContactPointOn2);
		hit.Normal = result.mPenetrationDepth > 0.0f ? -ToGlm(result.mPenetrationAxis.Normalized()) : -unit;
		return hit;
	}

	std::vector<Entity> PhysicsSystem::OverlapSphere(const glm::vec3& center, float radius, uint32_t layerMask, bool includeTriggers) const
	{
		if (m_JoltSystem == nullptr || radius <= 0.0f) return {};
		JPH::SphereShape sphere(radius);
		return CollectOverlap(m_JoltSystem->GetNarrowPhaseQuery(), &sphere, JPH::RMat44::sTranslation(ToJolt(center)), layerMask,
			includeTriggers, [this](uint32_t body) { return std::pair{ EntityOfBody(body), CreationIndexOfBody(body) }; });
	}

	std::vector<Entity> PhysicsSystem::OverlapBox(
		const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation, uint32_t layerMask, bool includeTriggers) const
	{
		if (m_JoltSystem == nullptr) return {};
		// A flat box has no volume to overlap with.
		if (halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f) return {};
		const JPH::Vec3 half(ToJolt(halfExtents));
		JPH::BoxShape box(half);
		// Section 7.6's box overlap: the rotation is about the box's own centre.
		const JPH::RMat44 transform = JPH::RMat44::sRotationTranslation(JPH::Quat(ToJolt(rotation)), JPH::RVec3(ToJolt(center)));
		return CollectOverlap(m_JoltSystem->GetNarrowPhaseQuery(), &box, transform, layerMask, includeTriggers,
			[this](uint32_t body) { return std::pair{ EntityOfBody(body), CreationIndexOfBody(body) }; });
	}

	// Section 7.4.2 step 6 and section 7.5.2 step 8's write-back: a pose physics
	// owns becomes the entity's local transform, against its parent's current
	// world transform (section 7.4.5) and without notifying, because a pull that
	// notified would teleport the body straight back. The local scale is never
	// written -- it is what the shape is measured against.
	void PhysicsSystem::WriteWorldPoseToEntity(
		Entity entity, const glm::vec3& worldPosition, const glm::quat& worldRotation, const glm::vec3& fallbackScale)
	{
		if (m_Scene == nullptr) return;

		glm::vec3 worldScale{ 1.0f };
		glm::vec3 discardedPosition{ 0.0f };
		glm::quat discardedRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		if (!Math::DecomposeTransform(m_Scene->GetWorldTransform(entity), discardedPosition, discardedRotation, worldScale))
		{
			worldScale = fallbackScale;
		}

		glm::mat4 parentWorld{ 1.0f };
		const RelationshipComponent* relation = entity.TryGetComponent<RelationshipComponent>();
		if (relation != nullptr && relation->Parent.IsValid())
		{
			const Entity parent = m_Scene->FindEntityByUUID(relation->Parent);
			if (parent.IsValid()) parentWorld = m_Scene->GetWorldTransform(parent);
		}

		// The TRS composition of section 5.3.1, which `TransformSystem` owns.
		const TransformComponent pose{ worldPosition, worldRotation, worldScale };
		const glm::mat4 local = glm::inverse(parentWorld) * LocalMatrix(pose);

		glm::vec3 translation{ 0.0f };
		glm::quat localRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 unusedScale{ 1.0f };
		if (!Math::DecomposeTransform(local, translation, localRotation, unusedScale)) return;

		if (TransformComponent* transform = entity.TryGetComponent<TransformComponent>())
		{
			transform->Translation = translation;
			transform->Rotation = localRotation;
		}
	}

	void PhysicsSystem::PullDynamicBodies()
	{
		if (m_Scene == nullptr) return;

		// Section 7.4.2 step 6: only the bodies that moved. Jolt's active list is
		// the one that says which are awake, and a sleeping body is already where
		// the last pull left it.
		JPH::BodyIDVector active;
		m_JoltSystem->GetActiveBodies(JPH::EBodyType::RigidBody, active);
		if (active.empty()) return;
		std::unordered_set<uint32_t> activeBodies;
		activeBodies.reserve(active.size());
		for (const JPH::BodyID id : active)
			activeBodies.insert(id.GetIndexAndSequenceNumber());

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();

		// The scene's creation order is the order section 7.4.2 step 6 asks for,
		// and it is also the only way to get from a body back to an `Entity`:
		// `Entity`'s constructor is `Scene`'s, so a body id alone cannot name the
		// entity it belongs to.
		for (const Entity entity : m_Scene->GetEntitiesInCreationOrder())
		{
			// A body destroyed this frame is still in Jolt's active list until the
			// flush removes it, and its entity is not writable any more.
			if (!entity.IsValid()) continue;
			const auto record = m_Bodies.find(EntityKey(entity));
			if (record == m_Bodies.end() || !record->second.InSimulation) continue;
			// A dynamic body's pose belongs to physics; a static or kinematic one
			// is where the scene put it.
			if (record->second.MotionType != static_cast<uint8_t>(JPH::EMotionType::Dynamic)) continue;
			if (activeBodies.count(record->second.JoltBodyId) == 0) continue;

			JPH::RVec3 position{ 0.0, 0.0, 0.0 };
			JPH::Quat rotation{ 0.0, 0.0, 0.0, 1.0 };
			bodies.GetPositionAndRotation(ToJoltBodyId(record->second.JoltBodyId), position, rotation);

			const glm::vec3 worldPosition = ToGlm(JPH::Vec3{ position });
			const glm::quat worldRotation = ToGlm(rotation);

			// The scale the shape was built with is the entity's own world scale,
			// which is the only scale the local matrix may carry; a collapsed world
			// transform leaves the one the body was built with.
			WriteWorldPoseToEntity(entity, worldPosition, worldRotation, record->second.BuiltScale);
		}
	}

	// --- Body operations (07-Physics.md section 7.7) ---

	float PhysicsSystem::MassOf(Entity entity) const
	{
		const auto record = m_Bodies.find(EntityKey(entity));
		if (record == m_Bodies.end() || !record->second.InSimulation) return 0.0f;
		// Section 7.7: a body's mass is read through a read lock, because
		// `BodyInterface` hands out no `Body*`.
		JPH::BodyLockRead lock(m_JoltSystem->GetBodyLockInterface(), ToJoltBodyId(record->second.JoltBodyId));
		if (!lock.Succeeded()) return 0.0f;
		const JPH::MotionProperties* properties = lock.GetBody().GetMotionPropertiesUnchecked();
		if (properties == nullptr) return 0.0f;
		const float inverseMass = properties->GetInverseMassUnchecked();
		return inverseMass > 0.0f ? 1.0f / inverseMass : 0.0f;
	}

	Result<BodyId> PhysicsSystem::ResolveBody(Entity entity, std::initializer_list<uint8_t> motionTypes) const
	{
		// An invalid entity is a caller error, but a script can hand one over from
		// a destroyed reference, and `GetName` asserts on it: answer instead.
		if (!entity.IsValid())
		{
			return MakeError(ErrorCode::PhysicsNoBody, "an entity that does not exist has no physics body");
		}
		const auto record = m_Bodies.find(EntityKey(entity));
		// Section 7.3.7's last bullet: an entity out of the simulation has no body
		// as far as an operation is concerned.
		if (record == m_Bodies.end() || !record->second.InSimulation)
		{
			return MakeError(ErrorCode::PhysicsNoBody, "'{}' has no physics body", entity.GetName());
		}
		// An empty list is "any motion type", which is what a reader asks for.
		if (motionTypes.size() > 0)
		{
			bool allowed = false;
			for (const uint8_t candidate : motionTypes)
				allowed = allowed || candidate == record->second.MotionType;
			if (!allowed)
			{
				return MakeError(ErrorCode::PhysicsWrongMotionType, "'{}' is not a body this operation applies to", entity.GetName());
			}
		}
		return record->second.JoltBodyId;
	}

	Result<void> PhysicsSystem::AddForce(Entity entity, const glm::vec3& value, ForceMode mode)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		// Section 7.7's `AddForce`: acceleration is a force per kilogram, and a
		// velocity change is an impulse on a one kilogram body.
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		const JPH::BodyID id = ToJoltBodyId(body.GetValue());
		switch (mode)
		{
			case ForceMode::Force:
				bodies.AddForce(id, ToJolt(value));
				return {};
			case ForceMode::Impulse:
				bodies.AddImpulse(id, ToJolt(value));
				return {};
			case ForceMode::Acceleration:
				bodies.AddForce(id, ToJolt(value * MassOf(entity)));
				return {};
			case ForceMode::VelocityChange:
				bodies.AddLinearVelocity(id, ToJolt(value));
				return {};
		}
		return {};
	}

	Result<void> PhysicsSystem::AddForceAtPosition(Entity entity, const glm::vec3& value, const glm::vec3& position, ForceMode mode)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		const JPH::BodyID id = ToJoltBodyId(body.GetValue());
		const JPH::RVec3 point = ToJolt(position);
		switch (mode)
		{
			case ForceMode::Force:
				bodies.AddForce(id, ToJolt(value), point);
				return {};
			case ForceMode::Impulse:
				bodies.AddImpulse(id, ToJolt(value), point);
				return {};
			case ForceMode::Acceleration:
			case ForceMode::VelocityChange:
			{
				// Section 7.7: both are multiplied by the mass first, because the
				// position variant can only take a force or an impulse.
				const float mass = MassOf(entity);
				const glm::vec3 scaled = value * mass;
				if (mode == ForceMode::Acceleration)
					bodies.AddForce(id, ToJolt(scaled), point);
				else
					bodies.AddImpulse(id, ToJolt(scaled), point);
				return {};
			}
		}
		return {};
	}

	Result<void> PhysicsSystem::AddTorque(Entity entity, const glm::vec3& value, ForceMode mode)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();
		// Section 7.7: a torque has no acceleration or velocity-change form.
		if (mode != ForceMode::Force && mode != ForceMode::Impulse)
		{
			return MakeError(ErrorCode::InvalidArgument, "torque takes Force or Impulse only");
		}

		JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
		const JPH::BodyID id = ToJoltBodyId(body.GetValue());
		const JPH::Vec3 torque = ToJoltDegrees(value);
		if (mode == ForceMode::Force)
			bodies.AddTorque(id, torque);
		else
			bodies.AddAngularImpulse(id, torque);
		return {};
	}

	Result<glm::vec3> PhysicsSystem::GetLinearVelocity(Entity entity) const
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, {});
		if (body.IsError()) return body.GetError();
		// Section 7.7: a static body reads (0, 0, 0), which is what Jolt answers.
		return ToGlm(JPH::Vec3{ m_JoltSystem->GetBodyInterface().GetLinearVelocity(ToJoltBodyId(body.GetValue())) });
	}

	Result<void> PhysicsSystem::SetLinearVelocity(Entity entity, const glm::vec3& velocity)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();
		m_JoltSystem->GetBodyInterface().SetLinearVelocity(ToJoltBodyId(body.GetValue()), ToJolt(velocity));
		return {};
	}

	Result<glm::vec3> PhysicsSystem::GetAngularVelocity(Entity entity) const
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, {});
		if (body.IsError()) return body.GetError();
		return FromJoltDegrees(m_JoltSystem->GetBodyInterface().GetAngularVelocity(ToJoltBodyId(body.GetValue())));
	}

	Result<void> PhysicsSystem::SetAngularVelocity(Entity entity, const glm::vec3& velocity)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();
		m_JoltSystem->GetBodyInterface().SetAngularVelocity(ToJoltBodyId(body.GetValue()), ToJoltDegrees(velocity));
		return {};
	}

	Result<void> PhysicsSystem::MovePosition(Entity entity, const glm::vec3& position)
	{
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Kinematic) });
		if (body.IsError()) return body.GetError();
		auto record = m_Bodies.find(EntityKey(entity));
		// `ResolveBody` has just proved the record exists. The lookup is repeated
		// rather than dereferenced blind because `Result` carries no record and a
		// compiler cannot see through two calls to know the iterator is valid.
		if (record == m_Bodies.end())
		{
			return MakeError(ErrorCode::PhysicsNoBody, "'{}' has no physics body", entity.GetName());
		}
		record->second.PendingMovePosition = position;
		return {};
	}

	Result<void> PhysicsSystem::MoveRotation(Entity entity, const glm::quat& rotation)
	{
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Kinematic) });
		if (body.IsError()) return body.GetError();
		auto record = m_Bodies.find(EntityKey(entity));
		if (record == m_Bodies.end())
		{
			return MakeError(ErrorCode::PhysicsNoBody, "'{}' has no physics body", entity.GetName());
		}
		record->second.PendingMoveRotation = rotation;
		return {};
	}

	bool PhysicsSystem::IsSleeping(Entity entity) const
	{
		if (m_JoltSystem == nullptr) return true;
		const Result<BodyId> body = ResolveBody(entity, {});
		if (body.IsError()) return true;
		return !m_JoltSystem->GetBodyInterface().IsActive(ToJoltBodyId(body.GetValue()));
	}

	Result<void> PhysicsSystem::WakeUp(Entity entity)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body =
			ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic), static_cast<uint8_t>(JPH::EMotionType::Kinematic) });
		if (body.IsError()) return body.GetError();
		m_JoltSystem->GetBodyInterface().ActivateBody(ToJoltBodyId(body.GetValue()));
		return {};
	}

	Result<void> PhysicsSystem::Sleep(Entity entity)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body =
			ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic), static_cast<uint8_t>(JPH::EMotionType::Kinematic) });
		if (body.IsError()) return body.GetError();
		m_JoltSystem->GetBodyInterface().DeactivateBody(ToJoltBodyId(body.GetValue()));
		return {};
	}

	Result<float> PhysicsSystem::GetMass(Entity entity) const
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();
		const float mass = MassOf(entity);
		return mass;
	}

	Result<void> PhysicsSystem::SetMass(Entity entity, float mass)
	{
		if (m_JoltSystem == nullptr) return MakeError(ErrorCode::PhysicsInitFailed, "physics is not initialised");
		const Result<BodyId> body = ResolveBody(entity, { static_cast<uint8_t>(JPH::EMotionType::Dynamic) });
		if (body.IsError()) return body.GetError();
		if (!std::isfinite(mass) || mass < MinMass || mass > MaxMass)
		{
			return MakeError(ErrorCode::OutOfRange, "mass must be in [{}, {}] kg", MinMass, MaxMass);
		}

		{
			JPH::BodyLockWrite lock(m_JoltSystem->GetBodyLockInterface(), ToJoltBodyId(body.GetValue()));
			if (!lock.Succeeded()) return MakeError(ErrorCode::PhysicsNoBody, "'{}' has no physics body", entity.GetName());
			JPH::MotionProperties* properties = lock.GetBody().GetMotionPropertiesUnchecked();
			if (properties == nullptr) return MakeError(ErrorCode::PhysicsWrongMotionType, "'{}' has no mass", entity.GetName());
			properties->ScaleToMass(mass);
		}

		// Section 7.7: the component is written too, so the inspector and the body
		// agree afterwards.
		if (RigidBodyComponent* component = entity.TryGetComponent<RigidBodyComponent>()) component->Mass = mass;
		return {};
	}
} // namespace Basalt
