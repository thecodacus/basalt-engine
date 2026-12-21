// The collision-layer plumbing between the engine's layers and Jolt's,
// 07-Physics.md section 7.2.4.
//
// The engine has up to sixteen *named* layers and a 16x16 collision matrix;
// Jolt has 32 *object* layers, two *broadphase* layers and three filter
// objects. This folder owns both directions of that mapping and nothing else
// in the engine sees any of it.
//
// The encoding is the one Jolt's own samples use: an object layer is
// `layerIndex * 2 + (isMoving ? 1 : 0)`, so a static body and a moving body
// on the same named layer are different object layers, and the broadphase
// layer is the low bit of the object layer -- `0 = NonMoving`, `1 = Moving`.
// Two static bodies are then never even considered as a pair, which is the
// rule section 7.2.4 states.

#pragma once

#include "Basalt/Core/Base.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>

#include <array>
#include <cstdint>

namespace Basalt
{
	// The number of broadphase layers: one per motion state (section 7.2.4).
	inline constexpr uint32_t PhysicsBroadPhaseLayerCount = 2;

	// The engine's object layer for a named layer and a motion state.
	[[nodiscard]] constexpr uint32_t MakePhysicsObjectLayer(uint32_t layerIndex, bool isMoving)
	{
		return layerIndex * 2 + (isMoving ? 1u : 0u);
	}

	// The two halves of section 7.2.4's encoding, for a test that has to say
	// what a layer number means.
	[[nodiscard]] constexpr uint32_t PhysicsObjectLayerIndex(uint32_t objectLayer)
	{
		return objectLayer / 2;
	}

	[[nodiscard]] constexpr bool PhysicsObjectLayerIsMoving(uint32_t objectLayer)
	{
		return (objectLayer & 1u) != 0u;
	}

	// Maps an object layer to the broadphase layer that holds it.
	class BroadPhaseLayerMapping final : public JPH::BroadPhaseLayerInterface
	{
	public:
		// `uint32_t` rather than Jolt's `uint` alias: the two are the same type on
		// every platform the engine builds for, and MSVC does not accept the alias
		// here.
		uint32_t GetNumBroadPhaseLayers() const override { return PhysicsBroadPhaseLayerCount; }

		JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override
		{
			return JPH::BroadPhaseLayer{ static_cast<JPH::BroadPhaseLayer::Type>(inLayer & 1u) };
		}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
		// The base class declares this only under a profile flag, so the
		// override has to be conditional in the same way or the build has a
		// `override` on nothing.
		const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override
		{
			return inLayer.GetValue() == 0 ? "NonMoving" : "Moving";
		}
#endif
	};

	// A non-moving object is only ever tested against moving objects; a moving
	// one is tested against both (section 7.2.4).
	class ObjectVsBroadPhaseFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
	{
	public:
		bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
		{
			const bool moving = PhysicsObjectLayerIsMoving(inLayer1);
			return moving || inLayer2.GetValue() == 1;
		}
	};

	// The project's collision matrix, in object-layer form. `m_CollisionMask[i]`
	// is the 16-bit mask of named layers that named layer `i` collides with.
	class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter
	{
	public:
		explicit ObjectLayerPairFilterImpl(const std::array<uint16_t, 16>& collisionMask) : m_CollisionMask(collisionMask) {}

		bool ShouldCollide(JPH::ObjectLayer inObjectLayer1, JPH::ObjectLayer inObjectLayer2) const override
		{
			// Static never collides with static, whatever the matrix says.
			if (!PhysicsObjectLayerIsMoving(inObjectLayer1) && !PhysicsObjectLayerIsMoving(inObjectLayer2)) return false;

			const uint32_t first = PhysicsObjectLayerIndex(inObjectLayer1);
			const uint32_t second = PhysicsObjectLayerIndex(inObjectLayer2);
			if (first >= 16 || second >= 16) return false;
			return (m_CollisionMask[first] & (1u << second)) != 0;
		}

	private:
		std::array<uint16_t, 16> m_CollisionMask;
	};

	// A query's object-layer filter: bit `layer >> 1` of the mask.
	class LayerMaskObjectFilter final : public JPH::ObjectLayerFilter
	{
	public:
		explicit LayerMaskObjectFilter(uint32_t layerMask) : m_LayerMask(layerMask) {}

		bool ShouldCollide(JPH::ObjectLayer inLayer) const override
		{
			return ((m_LayerMask >> PhysicsObjectLayerIndex(inLayer)) & 1u) != 0u;
		}

	private:
		uint32_t m_LayerMask;
	};

	// A query's body filter: a sensor is a trigger, and section 7.6 leaves a
	// trigger out of a query unless the caller asked for it. `ShouldCollideLocked`
	// is the override because only the locked `Body` knows whether it is a sensor.
	class TriggerBodyFilter final : public JPH::BodyFilter
	{
	public:
		explicit TriggerBodyFilter(bool inIncludeTriggers) : m_IncludeTriggers(inIncludeTriggers) {}

		bool ShouldCollideLocked(const JPH::Body& inBody) const override { return m_IncludeTriggers || !inBody.IsSensor(); }

	private:
		bool m_IncludeTriggers;
	};
} // namespace Basalt
