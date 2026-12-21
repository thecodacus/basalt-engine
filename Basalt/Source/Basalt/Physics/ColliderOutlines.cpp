#include "ColliderOutlines.h"

#include "Basalt/Physics/JoltUtils.h"
#include "Basalt/Physics/PhysicsShapes.h"

// Jolt's own headers. `<Jolt/Jolt.h>` defines the macros and core types the
// rest assume, and clang-format keeps this list alphabetical.
#include <Jolt/Geometry/Plane.h>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace Basalt
{
	MeshColliderGeometry MakeMeshColliderGeometry(const Mesh& mesh, const glm::vec3& worldScale)
	{
		MeshColliderGeometry geometry;
		geometry.Vertices.reserve(mesh.GetPositions().size());
		// Section 7.3.3: the mesh's positions with the *signed* world scale.
		for (const glm::vec3& position : mesh.GetPositions())
			geometry.Vertices.push_back(position * worldScale);

		// Every submesh is merged into one triangle list, so an index outside the
		// position list would read past it and is skipped rather than trusted.
		const std::vector<uint32_t>& indices = mesh.GetIndices();
		geometry.Triangles.reserve(indices.size());
		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			const uint32_t a = indices[i];
			const uint32_t b = indices[i + 1];
			const uint32_t c = indices[i + 2];
			if (a >= geometry.Vertices.size() || b >= geometry.Vertices.size() || c >= geometry.Vertices.size()) continue;
			geometry.Triangles.push_back(a);
			geometry.Triangles.push_back(b);
			geometry.Triangles.push_back(c);
		}
		return geometry;
	}

	namespace
	{
		// The hull's own wireframe: for every plane, the hull points that lie on
		// it sorted around their centroid, and the loop of consecutive pairs is
		// that face's edges. An edge shared by two faces is drawn once.
		void AppendHullFaceLoops(const JPH::ConvexHullShape& hull, ColliderOutline& outline)
		{
			const uint32_t count = hull.GetNumPoints();
			if (count == 0) return;

			float extent = 0.0f;
			for (uint32_t i = 0; i < count; ++i)
				extent = std::max(extent, hull.GetPoint(i).Length());
			// A hull point sits on its own faces to within float error; the
			// tolerance scales with the hull so a large hull is not mistaken for a
			// thin one, and a thin one still collects its faces.
			const float tolerance = 1.0e-3f * (1.0f + extent);

			std::set<std::pair<uint32_t, uint32_t>> drawn;
			for (const JPH::Plane& plane : hull.GetPlanes())
			{
				std::vector<uint32_t> face;
				for (uint32_t i = 0; i < count; ++i)
				{
					// The plane's normal points out of the hull, so a point on the
					// face has a signed distance of zero and everything else less.
					if (plane.SignedDistance(hull.GetPoint(i)) >= -tolerance) face.push_back(i);
				}
				if (face.size() < 3) continue;

				JPH::Vec3 centroid = JPH::Vec3::sZero();
				for (const uint32_t index : face)
					centroid += hull.GetPoint(index);
				centroid *= 1.0f / static_cast<float>(face.size());

				// An in-plane basis to sort the face's points by angle.
				JPH::Vec3 u = hull.GetPoint(face[0]) - centroid;
				if (u.LengthSq() < 1.0e-12f)
				{
					u = JPH::Vec3::sAxisX();
					if (std::abs(plane.GetNormal().Dot(u)) > 0.9f) u = JPH::Vec3::sAxisY();
				}
				u = u.Normalized();
				const JPH::Vec3 v = plane.GetNormal().Cross(u).Normalized();

				std::sort(face.begin(), face.end(),
					[&hull, centroid, u, v](const uint32_t a, const uint32_t b)
					{
						const JPH::Vec3 da = hull.GetPoint(a) - centroid;
						const JPH::Vec3 db = hull.GetPoint(b) - centroid;
						return std::atan2(da.Dot(v), da.Dot(u)) < std::atan2(db.Dot(v), db.Dot(u));
					});

				for (size_t i = 0; i < face.size(); ++i)
				{
					const uint32_t a = face[i];
					const uint32_t b = face[(i + 1) % face.size()];
					if (a == b) continue;
					const auto key = std::minmax(a, b);
					if (drawn.insert(key).second)
					{
						outline.Segments.push_back(key.first);
						outline.Segments.push_back(key.second);
					}
				}
			}
		}

		// The deduplicated undirected edges of a triangle list, as index pairs.
		void AppendTriangleEdges(const std::vector<uint32_t>& triangles, std::vector<uint32_t>& segments)
		{
			std::set<std::pair<uint32_t, uint32_t>> drawn;
			for (size_t i = 0; i + 2 < triangles.size(); i += 3)
			{
				const uint32_t triangle[3] = { triangles[i], triangles[i + 1], triangles[i + 2] };
				for (int edge = 0; edge < 3; ++edge)
				{
					const uint32_t from = triangle[edge];
					const uint32_t to = triangle[(edge + 1) % 3];
					if (from == to) continue;
					const auto key = std::minmax(from, to);
					if (drawn.insert(key).second)
					{
						segments.push_back(key.first);
						segments.push_back(key.second);
					}
				}
			}
		}
	} // namespace

	ColliderOutline MakeColliderOutline(const BoxColliderComponent& collider, const glm::vec3& worldScale)
	{
		ColliderOutline outline;
		outline.Kind = ColliderOutlineKind::Box;
		outline.HalfExtents = MakeBoxDimensions(collider.HalfExtents, worldScale).HalfExtents;
		// Section 7.3.3's offset: the collider's `Offset` scaled by the signed
		// world scale, in the body frame, so the caller places it with the body's
		// rotation and nothing else.
		outline.Centre = collider.Offset * worldScale;
		return outline;
	}

	ColliderOutline MakeColliderOutline(const SphereColliderComponent& collider, const glm::vec3& worldScale)
	{
		ColliderOutline outline;
		outline.Kind = ColliderOutlineKind::Sphere;
		outline.Radius = MakeSphereRadius(collider.Radius, worldScale);
		outline.Centre = collider.Offset * worldScale;
		return outline;
	}

	ColliderOutline MakeColliderOutline(const CapsuleColliderComponent& collider, const glm::vec3& worldScale)
	{
		const CapsuleDimensions dimensions = MakeCapsuleDimensions(collider.HalfHeight, collider.Radius, worldScale);
		ColliderOutline outline;
		outline.Radius = dimensions.Radius;
		outline.HalfHeight = dimensions.HalfHeight;
		outline.Centre = collider.Offset * worldScale;
		// A capsule with no cylinder is a sphere (section 7.3.3), and the outline
		// is the same shape.
		outline.Kind = dimensions.HalfHeight == 0.0f ? ColliderOutlineKind::Sphere : ColliderOutlineKind::Capsule;
		return outline;
	}

	ColliderOutline MakeMeshColliderOutline(
		const MeshColliderComponent& collider, const Mesh* mesh, const glm::vec3& worldScale, const bool bodyIsDynamic)
	{
		ColliderOutline outline;
		if (mesh == nullptr) return outline;

		const MeshColliderGeometry geometry = MakeMeshColliderGeometry(*mesh, worldScale);

		// A dynamic body cannot simulate a triangle mesh, so a non-convex mesh on
		// one is built as a hull instead (section 7.3.3); the same rule picks the
		// outline's shape.
		if (!collider.Convex && !bodyIsDynamic)
		{
			// The triangle mesh's own edges: the shape is the mesh, so the honest
			// outline is the mesh.
			outline.Kind = ColliderOutlineKind::Lines;
			outline.Points = geometry.Vertices;
			AppendTriangleEdges(geometry.Triangles, outline.Segments);
			return outline;
		}

		// The hull: build the shape physics would build -- the same factory call
		// `BuildMeshColliderShape` makes -- and take the wireframe from the shape
		// itself, so the outline is the hull and not a box around it.
		const JPH::Ref<JPH::Shape> shape = BuildConvexHull(geometry.Vertices, "collider outline");
		if (shape == nullptr) return outline;

		if (shape->GetSubType() == JPH::EShapeSubType::ConvexHull)
		{
			const auto& convex = static_cast<const JPH::ConvexHullShape&>(*shape);
			outline.Kind = ColliderOutlineKind::Lines;
			const JPH::Vec3 centreOfMass = convex.GetCenterOfMass();
			// `GetPoint` is relative to the shape's centre of mass, and a body
			// places a shape-local point at translation + rotation x (centre of
			// mass + point), so the body-frame vertex is the sum of the two: the
			// outline's points are the hull's own, in the frame the mesh was given.
			outline.Points.reserve(convex.GetNumPoints());
			for (uint32_t i = 0; i < convex.GetNumPoints(); ++i)
				outline.Points.push_back(ToGlm(convex.GetPoint(i) + centreOfMass));
			AppendHullFaceLoops(convex, outline);
			return outline;
		}

		if (shape->GetSubType() == JPH::EShapeSubType::Box)
		{
			// Section 7.3.3 step 6: a planar or degenerate point set has no hull at
			// all, so the collider becomes the box that encloses it. The outline is
			// that box, from the same points, with the same millimetre floor.
			outline.Kind = ColliderOutlineKind::Box;
			glm::vec3 minimum = geometry.Vertices.front();
			glm::vec3 maximum = minimum;
			for (const glm::vec3& point : geometry.Vertices)
			{
				minimum = glm::min(minimum, point);
				maximum = glm::max(maximum, point);
			}
			outline.HalfExtents = glm::max((maximum - minimum) * 0.5f, glm::vec3(0.001f));
			return outline;
		}

		return outline;
	}

	CharacterCapsuleDimensions MakeCharacterCapsule(const float height, const float radius)
	{
		CharacterCapsuleDimensions dimensions;
		dimensions.Radius = radius;
		// Section 7.5.1: a character shorter than it is wide is raised to the
		// diameter, and the cylinder's half-height is the height less the two caps.
		// A height of exactly two radii is a sphere.
		const float effectiveHeight = std::max(height, radius * 2.0f);
		dimensions.HalfHeight = std::max(0.0f, 0.5f * effectiveHeight - radius);
		return dimensions;
	}

	ColliderOutline MakeCharacterOutline(const CharacterControllerComponent& controller)
	{
		const CharacterCapsuleDimensions dimensions = MakeCharacterCapsule(controller.Height, controller.Radius);
		ColliderOutline outline;
		outline.Radius = dimensions.Radius;
		outline.HalfHeight = dimensions.HalfHeight;
		outline.Kind = dimensions.HalfHeight > 0.0f ? ColliderOutlineKind::Capsule : ColliderOutlineKind::Sphere;
		// Section 7.5.1: the capsule is centred on the entity's origin and built
		// without the entity's scale, so `Centre` stays zero and the caller places
		// it at the entity's translation and rotation alone.
		return outline;
	}
} // namespace Basalt
