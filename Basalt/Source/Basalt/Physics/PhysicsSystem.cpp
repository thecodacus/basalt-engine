#include "PhysicsSystem.h"

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "JoltLayers.h"
#include "JoltUtils.h"

// Jolt's own umbrella header comes first: it defines the macros and core types
// every other Jolt header assumes.
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Jolt.h>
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
		bool JoltAssertCallback(const char* inExpression, const char* inMessage, const char* inFile, uint inLine)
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

	uint32_t PhysicsSystem::GetBodyCount() const
	{
		// Section 7.3 fills this in; until bodies exist the count is zero.
		return 0;
	}

	bool PhysicsSystem::HasBody(entt::entity entity) const
	{
		(void)entity;
		return false;
	}
} // namespace Basalt
