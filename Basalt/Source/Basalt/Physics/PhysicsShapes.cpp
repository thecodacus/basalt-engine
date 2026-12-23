#include "PhysicsShapes.h"

#include "Basalt/Core/Log.h"
#include "ColliderOutlines.h"
#include "JoltUtils.h"

// Jolt's own headers. `<Jolt/Jolt.h>` defines the macros and core types the
// rest assume, and clang-format keeps this list alphabetical.
#include <Jolt/Geometry/IndexedTriangle.h>
#include <Jolt/Jolt.h>
#include <Jolt/Math/Float3.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>

#include <algorithm>
#include <cmath>

namespace Basalt
{
	namespace
	{
		// Section 7.3.3: "Let s = abs(worldScale), a component-wise absolute
		// value."
		glm::vec3 AbsoluteScale(const glm::vec3& worldScale)
		{
			return glm::abs(worldScale);
		}

		// Creates a shape and turns a Jolt error into the one `Error` line
		// section 7.3.3 asks for, plus a null ref the caller treats as "this
		// collider is absent".
		JPH::Ref<JPH::Shape> CreateShape(const JPH::ShapeSettings& settings, std::string_view type, std::string_view entityName)
		{
			const JPH::ShapeSettings::ShapeResult result = settings.Create();
			if (result.HasError())
			{
				BS_CORE_ERROR_TAG("Physics", "Failed to create {} collider on '{}': {}", type, entityName, result.GetError().c_str());
				return nullptr;
			}
			return result.Get();
		}
	} // namespace

	BoxDimensions MakeBoxDimensions(const glm::vec3& halfExtents, const glm::vec3& worldScale)
	{
		const glm::vec3 scaled = halfExtents * AbsoluteScale(worldScale);
		BoxDimensions dimensions;
		dimensions.HalfExtents = scaled;
		dimensions.ConvexRadius = std::min(0.05f, 0.1f * std::min({ scaled.x, scaled.y, scaled.z }));
		return dimensions;
	}

	float MakeSphereRadius(float radius, const glm::vec3& worldScale)
	{
		const glm::vec3 scale = AbsoluteScale(worldScale);
		return radius * std::max({ scale.x, scale.y, scale.z });
	}

	CapsuleDimensions MakeCapsuleDimensions(float halfHeight, float radius, const glm::vec3& worldScale)
	{
		const glm::vec3 scale = AbsoluteScale(worldScale);
		CapsuleDimensions dimensions;
		dimensions.HalfHeight = halfHeight * scale.y;
		dimensions.Radius = radius * std::max(scale.x, scale.z);
		return dimensions;
	}

	ColliderShape BuildBoxColliderShape(const BoxColliderComponent& collider, const glm::vec3& worldScale, std::string_view entityName)
	{
		ColliderShape result;
		result.Friction = collider.Friction;
		result.Restitution = collider.Restitution;
		result.Density = collider.Density;

		const BoxDimensions dimensions = MakeBoxDimensions(collider.HalfExtents, worldScale);
		JPH::Ref<JPH::Shape> shape =
			CreateShape(JPH::BoxShapeSettings(ToJolt(dimensions.HalfExtents), dimensions.ConvexRadius), "Box", entityName);
		result.Shape = ApplyColliderOffset(collider.Offset, worldScale, shape, entityName);
		return result;
	}

	ColliderShape BuildSphereColliderShape(
		const SphereColliderComponent& collider, const glm::vec3& worldScale, std::string_view entityName)
	{
		ColliderShape result;
		result.Friction = collider.Friction;
		result.Restitution = collider.Restitution;
		result.Density = collider.Density;

		const float radius = MakeSphereRadius(collider.Radius, worldScale);
		JPH::Ref<JPH::Shape> shape = CreateShape(JPH::SphereShapeSettings(radius), "Sphere", entityName);
		result.Shape = ApplyColliderOffset(collider.Offset, worldScale, shape, entityName);
		return result;
	}

	ColliderShape BuildCapsuleColliderShape(
		const CapsuleColliderComponent& collider, const glm::vec3& worldScale, std::string_view entityName)
	{
		ColliderShape result;
		result.Friction = collider.Friction;
		result.Restitution = collider.Restitution;
		result.Density = collider.Density;

		const CapsuleDimensions dimensions = MakeCapsuleDimensions(collider.HalfHeight, collider.Radius, worldScale);
		// A capsule with no cylinder is a sphere (section 7.3.3).
		JPH::Ref<JPH::Shape> shape = dimensions.HalfHeight == 0.0f
			? CreateShape(JPH::SphereShapeSettings(dimensions.Radius), "Sphere", entityName)
			: CreateShape(JPH::CapsuleShapeSettings(dimensions.HalfHeight, dimensions.Radius), "Capsule", entityName);
		result.Shape = ApplyColliderOffset(collider.Offset, worldScale, shape, entityName);
		return result;
	}

	JPH::Ref<JPH::Shape> BuildConvexHull(const std::vector<glm::vec3>& points, std::string_view entityName)
	{
		if (points.empty()) return nullptr;

		// Steps 1 and 2: gather, then drop exactly-equal positions. Sorting by
		// x, y, z makes which point survives a duplicate group deterministic,
		// which the hull's own vertex order then inherits.
		std::vector<glm::vec3> sorted = points;
		std::sort(sorted.begin(), sorted.end(),
			[](const glm::vec3& a, const glm::vec3& b)
			{
				if (a.x != b.x) return a.x < b.x;
				if (a.y != b.y) return a.y < b.y;
				return a.z < b.z;
			});
		sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

		// Step 3: stride-sample down to 4096 points over the sorted list.
		constexpr size_t maxPoints = 4096;
		if (sorted.size() > maxPoints)
		{
			const size_t stride = (sorted.size() + maxPoints - 1) / maxPoints;
			std::vector<glm::vec3> sampled;
			sampled.reserve(sorted.size() / stride + 1);
			for (size_t i = 0; i < sorted.size(); i += stride)
				sampled.push_back(sorted[i]);
			sorted = std::move(sampled);
		}

		std::vector<JPH::Vec3> joltPoints;
		joltPoints.reserve(sorted.size());
		for (const glm::vec3& point : sorted)
			joltPoints.push_back(ToJolt(point));

		JPH::ConvexHullShapeSettings settings;
		JPH::Array<JPH::Vec3> hullPoints;
		hullPoints.reserve(joltPoints.size());
		for (const JPH::Vec3& point : joltPoints)
			hullPoints.push_back(point);
		settings.mPoints = std::move(hullPoints);
		settings.mMaxConvexRadius = 0.05f;

		// Steps 4 and 5: a 0.005 m tolerance, doubled up to five times (0.16 m
		// at the last retry). Each retry needs the cached result cleared, or
		// Jolt hands back the error it already produced.
		std::string lastError;
		for (int attempt = 0; attempt <= 5; ++attempt)
		{
			settings.mHullTolerance = 0.005f * static_cast<float>(1u << attempt);
			settings.ClearCachedResult();
			const JPH::ShapeSettings::ShapeResult result = settings.Create();
			if (!result.HasError()) return result.Get();
			lastError = result.GetError();
			if (attempt == 5)
			{
				// Step 6: a mesh no simplex can be built from -- collinear points,
				// a mesh collapsed to one point -- gets the box that encloses it.
				// The half extents are floored at a millimetre because a zero half
				// extent is not a shape Jolt will build.
				//
				// Note that a *flat* mesh is not in this set: Jolt builds a perfectly
				// good flat hull out of coplanar points, which the specification's
				// "planar or degenerate" gets half wrong.
				BS_CORE_WARN_TAG("Physics", "Convex hull for '{}' failed ({}); using bounding box", entityName, lastError);
				glm::vec3 minimum = points[0];
				glm::vec3 maximum = minimum;
				for (const glm::vec3& point : points)
				{
					minimum = glm::min(minimum, point);
					maximum = glm::max(maximum, point);
				}
				const BoxDimensions bounds = MakeBoxDimensions((maximum - minimum) * 0.5f, glm::vec3(1.0f));
				const glm::vec3 halfExtents = glm::max(bounds.HalfExtents, glm::vec3(0.001f));
				return CreateShape(JPH::BoxShapeSettings(ToJolt(halfExtents),
									   std::min(0.05f, 0.1f * glm::min(halfExtents.x, glm::min(halfExtents.y, halfExtents.z)))),
					"Box", entityName);
			}
		}
		return nullptr;
	}

	ColliderShape BuildMeshColliderShape(const MeshColliderComponent& collider, const Mesh* mesh, const glm::vec3& worldScale,
		bool bodyIsDynamic, std::string_view entityName)
	{
		ColliderShape result;
		result.Friction = collider.Friction;
		result.Restitution = collider.Restitution;
		result.Density = collider.Density;

		if (mesh == nullptr)
		{
			BS_CORE_WARN_TAG("Physics", "MeshCollider on '{}' has no mesh; collider ignored", entityName);
			return result;
		}

		// Section 7.3.3: the mesh's positions with the *signed* world scale, and
		// a winding swap when the product of the three axes is negative, which
		// is what a mirrored scale does to a triangle's outward face. The positions
		// and the triangle list come from the same helper the editor's collider
		// outline uses (ColliderOutlines.h), so the two cannot disagree about which
		// vertices exist.
		const bool mirrors = worldScale.x * worldScale.y * worldScale.z < 0.0f;
		const MeshColliderGeometry geometry = MakeMeshColliderGeometry(*mesh, worldScale);

		// Every submesh is merged into one triangle list, so an index outside the
		// position list would read past it and is skipped rather than trusted.
		JPH::IndexedTriangleList triangles;
		triangles.reserve(geometry.Triangles.size() / 3);
		for (size_t i = 0; i + 2 < geometry.Triangles.size(); i += 3)
		{
			const uint32_t a = geometry.Triangles[i];
			const uint32_t b = geometry.Triangles[i + 1];
			const uint32_t c = geometry.Triangles[i + 2];
			triangles.emplace_back(mirrors ? JPH::IndexedTriangle{ a, c, b, 0 } : JPH::IndexedTriangle{ a, b, c, 0 });
		}

		// A dynamic body cannot simulate a triangle mesh (Jolt's rule, and
		// 05-ECS-Scene.md section 5.2.5's), so the hull is built instead.
		if (!collider.Convex && bodyIsDynamic)
		{
			BS_CORE_ERROR_TAG("Physics", "MeshCollider on '{}' is non-convex but the body is Dynamic; using a convex hull", entityName);
		}

		if (collider.Convex || bodyIsDynamic)
		{
			result.Shape = BuildConvexHull(geometry.Vertices, entityName);
			return result;
		}

		// Jolt's mesh shape stores plain `Float3` vertices, which is the same
		// three floats as a `Vec3` without the swizzles.
		JPH::VertexList list;
		list.reserve(geometry.Vertices.size());
		for (const glm::vec3& vertex : geometry.Vertices)
			list.push_back(JPH::Float3{ vertex.x, vertex.y, vertex.z });
		result.Shape = CreateShape(JPH::MeshShapeSettings(std::move(list), std::move(triangles)), "Mesh", entityName);
		return result;
	}

	JPH::Ref<JPH::Shape> ApplyColliderOffset(
		const glm::vec3& offset, const glm::vec3& worldScale, const JPH::Ref<JPH::Shape>& shape, std::string_view entityName)
	{
		if (shape == nullptr) return nullptr;
		if (offset == glm::vec3(0.0f)) return shape;

		JPH::RotatedTranslatedShapeSettings settings(ToJolt(offset * worldScale), JPH::Quat::sIdentity(), shape.GetPtr());
		return CreateShape(settings, "Offset", entityName);
	}

	JPH::Ref<JPH::Shape> MakeCompoundShape(std::vector<JPH::Ref<JPH::Shape>> children, std::string_view entityName)
	{
		// A collider that could not be built is absent (section 7.3.3), so it is
		// dropped rather than making the whole compound unusable.
		std::vector<JPH::Ref<JPH::Shape>> built;
		built.reserve(children.size());
		for (JPH::Ref<JPH::Shape>& child : children)
		{
			if (child != nullptr) built.push_back(std::move(child));
		}
		if (built.empty()) return nullptr;
		if (built.size() == 1) return built[0];

		JPH::StaticCompoundShapeSettings settings;
		for (const JPH::Ref<JPH::Shape>& child : built)
		{
			// Section 7.3.3 adds the children at the identity: each collider's
			// own `Offset` already moved it, so the compound does not move it
			// again.
			settings.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), child.GetPtr());
		}
		return CreateShape(settings, "Compound", entityName);
	}
} // namespace Basalt
