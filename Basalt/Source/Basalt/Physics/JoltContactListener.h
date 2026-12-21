// 07-Physics.md section 7.4.4's `JoltContactListener`: Jolt's side of the
// contacts.
//
// Private to the Physics folder. Jolt calls these from its worker threads while
// every body is locked, so all they may do is read the two bodies and push one
// record onto a mutex-protected queue -- never touch the ECS, the engine's maps,
// the log or Lua. Section 7.4.2 step 7 turns the queue into events on the main
// thread.

#pragma once

#include "JoltUtils.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

namespace Basalt
{
	// One raw contact, as Jolt reported it. Section 7.4.4's table.
	struct RawContact
	{
		enum class Kind : uint8_t
		{
			Added,
			Removed,
		};

		Kind Type = Kind::Added;
		// Ordered so that `First < Second` by `GetIndexAndSequenceNumber()`.
		JPH::BodyID First{};
		JPH::BodyID Second{};
		JPH::SubShapeID FirstSubShape{};
		JPH::SubShapeID SecondSubShape{};
		// Added only. The three vectors are the engine's rather than Jolt's: a
		// `JPH::Vec3` is aligned to 16 bytes on every platform Jolt builds with
		// SIMD, which makes this record over-aligned and MSVC refuses to sort a
		// vector of over-aligned elements (its `stable_sort` allocates a temporary
		// buffer of `aligned_storage`, and `max_align_t` is 8 bytes there).
		glm::vec3 Point{};
		// Added only: from the first body towards the second, after the swap.
		glm::vec3 Normal{};
		float PenetrationDepth = 0.0f;
		// Added only: v1 - v2 at the contact point, in metres per second.
		glm::vec3 RelativeVelocity{};
		// Added only: the reduced mass, 1 / (invM1 + invM2); 0 when both bodies
		// have infinite mass.
		float CombinedMass = 0.0f;
		// Added only: either body is a sensor. A removed record leaves this false;
		// the drain step reads the sensor state from the two records instead.
		bool AnySensor = false;
	};

	// Section 7.4.4 step 5 sorts the drained records, and MSVC's `stable_sort`
	// allocates its temporary buffer through `std::aligned_storage`, which
	// static_asserts on an element it cannot lay out: `max_align_t` is 8 bytes
	// there. A `JPH::Vec3` is aligned to 16, so the record above carries the
	// engine's vectors instead -- and this is what keeps a future field from
	// quietly breaking the Windows build again.
	static_assert(alignof(RawContact) <= 8, "RawContact must not be over-aligned: std::stable_sort refuses one on MSVC");

	// Section 7.4.4's listener. `final`: nothing derives from it and the virtual
	// calls come from another library's threads.
	class JoltContactListener final : public JPH::ContactListener
	{
	public:
		void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2, const JPH::ContactManifold& inManifold,
			JPH::ContactSettings& ioSettings) override
		{
			JPH::BodyID first = inBody1.GetID();
			JPH::BodyID second = inBody2.GetID();
			JPH::SubShapeID firstSubShape = inManifold.mSubShapeID1;
			JPH::SubShapeID secondSubShape = inManifold.mSubShapeID2;
			JPH::Vec3 normal = inManifold.mWorldSpaceNormal;

			// Jolt hands the pair over in its own order; the events are built from
			// the pair as one, so the record stores it ordered by id.
			if (first.GetIndexAndSequenceNumber() > second.GetIndexAndSequenceNumber())
			{
				std::swap(first, second);
				std::swap(firstSubShape, secondSubShape);
				normal = -normal;
			}

			const float inverseMass1 = InverseMassOf(inBody1);
			const float inverseMass2 = InverseMassOf(inBody2);
			const float sum = inverseMass1 + inverseMass2;

			RawContact contact;
			contact.Type = RawContact::Kind::Added;
			contact.First = first;
			contact.Second = second;
			contact.FirstSubShape = firstSubShape;
			contact.SecondSubShape = secondSubShape;
			contact.Normal = ToGlm(normal);
			contact.PenetrationDepth = inManifold.mPenetrationDepth;
			// The velocity at the contact point of each body: linear velocity plus
			// omega cross the offset from the centre of mass.
			const JPH::Vec3 point = inManifold.GetWorldSpaceContactPointOn1(0);
			contact.Point = ToGlm(point);
			const JPH::Vec3 offset1 = JPH::Vec3(point - inBody1.GetCenterOfMassPosition());
			const JPH::Vec3 offset2 = JPH::Vec3(point - inBody2.GetCenterOfMassPosition());
			const JPH::Vec3 relative = inBody1.GetLinearVelocity() + inBody1.GetAngularVelocity().Cross(offset1) -
				(inBody2.GetLinearVelocity() + inBody2.GetAngularVelocity().Cross(offset2));
			contact.RelativeVelocity = ToGlm(relative);
			contact.CombinedMass = sum > 0.0f ? 1.0f / sum : 0.0f;
			contact.AnySensor = inBody1.IsSensor() || inBody2.IsSensor();

			std::lock_guard lock(m_Mutex);
			m_Queue.push_back(std::move(contact));
		}

		// Section 7.4.2 step 7 does nothing with a persisted contact: the pair is
		// already counted, and the events are per pair rather than per point.
		void OnContactPersisted(const JPH::Body& inBody1, const JPH::Body& inBody2, const JPH::ContactManifold& inManifold,
			JPH::ContactSettings& ioSettings) override
		{
		}

		void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override
		{
			RawContact contact;
			contact.Type = RawContact::Kind::Removed;
			JPH::BodyID first = inSubShapePair.GetBody1ID();
			JPH::BodyID second = inSubShapePair.GetBody2ID();
			JPH::SubShapeID firstSubShape = inSubShapePair.GetSubShapeID1();
			JPH::SubShapeID secondSubShape = inSubShapePair.GetSubShapeID2();
			// Ordered the same way an added record is, so one pair has one key
			// whichever callback reported it.
			if (first.GetIndexAndSequenceNumber() > second.GetIndexAndSequenceNumber())
			{
				std::swap(first, second);
				std::swap(firstSubShape, secondSubShape);
			}
			contact.First = first;
			contact.Second = second;
			contact.FirstSubShape = firstSubShape;
			contact.SecondSubShape = secondSubShape;

			std::lock_guard lock(m_Mutex);
			m_Queue.push_back(std::move(contact));
		}

		// Main thread, after `Update` returns: the queue out, leaving the listener
		// empty so the next step starts from nothing.
		[[nodiscard]] std::vector<RawContact> Drain()
		{
			std::lock_guard lock(m_Mutex);
			std::vector<RawContact> drained;
			drained.reserve(m_Queue.size());
			drained.insert(drained.end(), m_Queue.begin(), m_Queue.end());
			m_Queue.clear();
			return drained;
		}

	private:
		// A static body has no motion properties, and Jolt's accessor would read
		// through a null pointer. An infinite mass contributes nothing.
		[[nodiscard]] static float InverseMassOf(const JPH::Body& inBody)
		{
			const JPH::MotionProperties* properties = inBody.GetMotionPropertiesUnchecked();
			return properties == nullptr ? 0.0f : properties->GetInverseMassUnchecked();
		}

		mutable std::mutex m_Mutex;
		std::vector<RawContact> m_Queue;
	};
} // namespace Basalt
