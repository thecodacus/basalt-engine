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
#include "glm/glm.hpp"
#include "glm/gtc/quaternion.hpp"

#include <entt/entt.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// Jolt is declared here rather than included, so that a header the rest of
// the engine may see never pulls a Jolt header in (07-Physics.md). The
// definitions are only needed where these pointers are constructed or
// destroyed, which is this class's implementation file.
namespace JPH
{
	class PhysicsSystem;
	class TempAllocatorImpl;
	class JobSystemThreadPool;
	class ContactListener;
	class BroadPhaseLayerInterface;
	class ObjectVsBroadPhaseLayerFilter;
	class ObjectLayerPairFilter;
} // namespace JPH

namespace Basalt
{
	class Scene;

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
		// Symmetric: if `i` lists `j` or `j` lists `i`, both bits are set.
		std::array<uint16_t, 16> CollisionMask{};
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
		// process; the first asserts if called twice and the second asserts if a
		// `PhysicsSystem` is still alive.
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
		[[nodiscard]] bool HasBody(entt::entity entity) const;

	private:
		// The two pieces of process state section 7.2.1 asserts on: whether the
		// globals are live, and how many instances are.
		static inline bool s_GlobalInitialized = false;
		static inline int32_t s_LiveInstances = 0;

		Scene* m_Scene = nullptr;
		PhysicsSettings m_Settings;

		Scope<JPH::TempAllocatorImpl> m_TempAllocator;
		Scope<JPH::JobSystemThreadPool> m_JobSystem;
		Scope<JPH::BroadPhaseLayerInterface> m_BroadPhaseLayers;
		Scope<JPH::ObjectVsBroadPhaseLayerFilter> m_ObjectVsBroadPhaseFilter;
		Scope<JPH::ObjectLayerPairFilter> m_ObjectLayerPairFilter;
		Scope<JPH::ContactListener> m_ContactListener;
		Scope<JPH::PhysicsSystem> m_JoltSystem;
	};
} // namespace Basalt
