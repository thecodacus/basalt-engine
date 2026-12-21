#include "PhysicsSystem.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Math.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Scene.h"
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
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>

namespace Basalt
{
	std::array<uint16_t, 16> PhysicsSettings::MakeFullCollisionMask()
	{
		std::array<uint16_t, 16> mask{};
		mask.fill(0xFFFF);
		return mask;
	}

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
	} // namespace

	void PhysicsSystem::InitializeGlobal()
	{
		BS_CORE_ASSERT(!s_GlobalInitialized, "PhysicsSystem::InitializeGlobal was called twice");
		BS_CORE_ASSERT(s_LiveInstances == 0, "physics globals are initialised while {} PhysicsSystem instances are alive", s_LiveInstances);
		BS_CORE_ASSERT(Application::IsMainThread(), "physics globals are process-wide and main-thread only");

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
		BS_CORE_ASSERT(s_GlobalInitialized, "PhysicsSystem::ShutdownGlobal was called without InitializeGlobal");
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
			m_ContactListener = CreateScope<JPH::ContactListener>();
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
		// Section 7.2.5, in its order. Bodies do not exist until section 7.3, so
		// there is nothing to remove from the simulation yet.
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

		uint32_t BodyIdOf(const JPH::BodyID& id)
		{
			return id.GetIndexAndSequenceNumber();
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
	}

	void PhysicsSystem::DestroyBody(Entity entity)
	{
		const auto record = m_Bodies.find(EntityKey(entity));
		if (record == m_Bodies.end()) return;
		const uint32_t bodyId = record->second.JoltBodyId;

		if (m_JoltSystem != nullptr)
		{
			JPH::BodyInterface& bodies = m_JoltSystem->GetBodyInterface();
			const JPH::BodyID id = ToJoltBodyId(bodyId);
			// Section 7.3.7: a body whose entity went inactive is already out of
			// the simulation, so it is destroyed without being removed again.
			if (record->second.InSimulation) bodies.RemoveBody(id);
			bodies.DestroyBody(id);
		}

		m_Bodies.erase(record);
		m_BodyToEntity.erase(bodyId);
		// Section 7.3.5 step 4: a queued change for a body that no longer exists
		// would rebuild nothing.
		std::erase_if(m_ChangeQueue, [key = EntityKey(entity)](const auto& queued) { return queued.first == key; });
	}

	void PhysicsSystem::MarkBodyChanged(Entity entity, BodyChange flags)
	{
		if (flags == BodyChange::None) return;
		const uint32_t key = EntityKey(entity);
		for (auto& queued : m_ChangeQueue)
		{
			if (queued.first != key) continue;
			// Section 7.3.6: the flags merge per entity.
			queued.second = queued.second | flags;
			return;
		}
		m_ChangeQueue.emplace_back(key, flags);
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

	uint32_t PhysicsSystem::GetBodyCount() const
	{
		return static_cast<uint32_t>(m_Bodies.size());
	}

	bool PhysicsSystem::HasBody(Entity entity) const
	{
		return m_Bodies.count(EntityKey(entity)) != 0;
	}
} // namespace Basalt
