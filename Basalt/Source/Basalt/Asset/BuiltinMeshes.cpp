// The seven built-in primitives, docs/design/04-AssetSystem.md section 4.9.
//
// Everything here is arithmetic on the unit conventions the specification fixes:
// UV (0,0) is the top-left of the image, front faces are counter-clockwise seen
// from outside, and a tangent is the direction the texture's u axis follows on
// the surface with w = +1. Each primitive is one submesh, so the bounds of the
// mesh are the bounds of that submesh.

#include "Basalt/Asset/BuiltinMeshes.h"

#include <glm/gtc/constants.hpp>

#include <cmath>
#include <limits>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The number of segments around a round primitive (section 4.9).
		constexpr uint32_t Segments = 32;
		// Rings of the UV sphere and of the cone-free round shapes.
		constexpr uint32_t SphereRings = 16;
		// Rings per hemisphere of the capsule.
		constexpr uint32_t CapsuleRingsPerHemisphere = 8;

		// Accumulates one primitive. Vertices are added explicitly so the UV and
		// tangent conventions stay visible at every call site.
		class PrimitiveBuilder
		{
		public:
			uint32_t Vertex(const glm::vec3& position, const glm::vec3& normal, const glm::vec3& tangent, const glm::vec2& uv)
			{
				VertexAttributes attributes;
				attributes.Normal = glm::normalize(normal);
				// The tangent is passed as a direction; w is the bitangent sign,
				// +1 for every built-in (section 4.9).
				attributes.Tangent = glm::vec4(glm::normalize(tangent), 1.0f);
				attributes.UV0 = uv;
				m_Data.Attributes.push_back(attributes);
				m_Data.Positions.push_back(position);
				return static_cast<uint32_t>(m_Data.Positions.size()) - 1;
			}

			void Triangle(uint32_t a, uint32_t b, uint32_t c)
			{
				m_Data.Indices.insert(m_Data.Indices.end(), { a, b, c });
				m_SubmeshIndices += 3;
			}

			// A quad as two counter-clockwise triangles, seen from the side the
			// normals point to.
			void Quad(uint32_t topLeft, uint32_t topRight, uint32_t bottomRight, uint32_t bottomLeft)
			{
				Triangle(topLeft, bottomLeft, bottomRight);
				Triangle(topLeft, bottomRight, topRight);
			}

			void BeginSubmesh(const std::string& name)
			{
				m_SubmeshName = name;
				m_SubmeshIndices = 0;
				m_SubmeshVertexBase = static_cast<uint32_t>(m_Data.Positions.size());
				m_SubmeshIndexBase = static_cast<uint32_t>(m_Data.Indices.size());
			}

			void EndSubmesh()
			{
				Submesh submesh;
				submesh.Name = m_SubmeshName;
				submesh.VertexOffset = m_SubmeshVertexBase;
				submesh.VertexCount = static_cast<uint32_t>(m_Data.Positions.size()) - m_SubmeshVertexBase;
				submesh.IndexOffset = m_SubmeshIndexBase;
				submesh.IndexCount = m_SubmeshIndices;
				submesh.LocalBounds = Bounds();
				m_Data.Submeshes.push_back(submesh);
			}

			[[nodiscard]] BuiltinMeshData Finish() { return std::move(m_Data); }

		private:
			// The bounds of the vertices this primitive has added so far.
			[[nodiscard]] AABB Bounds() const
			{
				AABB bounds;
				bounds.Min = glm::vec3(std::numeric_limits<float>::max());
				bounds.Max = glm::vec3(std::numeric_limits<float>::lowest());
				for (const glm::vec3& position : m_Data.Positions)
				{
					bounds.Min = glm::min(bounds.Min, position);
					bounds.Max = glm::max(bounds.Max, position);
				}
				return bounds;
			}

			BuiltinMeshData m_Data;
			std::string m_SubmeshName;
			uint32_t m_SubmeshIndices = 0;
			uint32_t m_SubmeshVertexBase = 0;
			uint32_t m_SubmeshIndexBase = 0;
		};

		// One row of a round primitive: a ring of vertices at a given height and
		// radius. `duplicateSeam` adds the vertex at u = 1 again so the UV seam
		// has its own normals and tangents; `poleRows` instead emits one vertex
		// per segment, which is what a pole needs (section 4.9).
		enum class RowKind
		{
			Seam,
			Pole
		};

		// The azimuth of segment `index`: u runs from +X toward -Z, so the point
		// at u is (cos, ., -sin) (section 4.9, Sphere).
		glm::vec3 RadialDirection(uint32_t index)
		{
			const float phi = glm::two_pi<float>() * (static_cast<float>(index) / static_cast<float>(Segments));
			return glm::vec3(std::cos(phi), 0.0f, -std::sin(phi));
		}

		// The du direction of a round side at azimuth `index`: the derivative of
		// RadialDirection along the surface, which is what the tangent is.
		glm::vec3 SideTangent(uint32_t index)
		{
			const glm::vec3 radial = RadialDirection(index);
			return glm::vec3(-radial.z, 0.0f, radial.x);
		}
	}

	namespace BuiltinMeshes
	{
		BuiltinMeshData BuildCube()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Cube_0");

			const float half = 0.5f;
			// For every face: the normal, the direction u grows along and the
			// direction v grows along. v grows downward on the image, so (0,0)
			// lands on the top-left as seen from outside; cross(v, u) is the
			// normal, which is what makes the winding counter-clockwise.
			struct Face
			{
				glm::vec3 Normal;
				glm::vec3 U;
				glm::vec3 V;
			};
			const Face faces[] = {
				{ { 0.0f, 0.0f, 1.0f },  { 1.0f, 0.0f, 0.0f },  { 0.0f, -1.0f, 0.0f } }, // +Z
				{ { 0.0f, 0.0f, -1.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f } }, // -Z
				{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, -1.0f }, { 0.0f, -1.0f, 0.0f } }, // +X
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },  { 0.0f, -1.0f, 0.0f } }, // -X
				{ { 0.0f, 1.0f, 0.0f },  { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, 1.0f }  }, // +Y: (0,0) toward -Z
				{ { 0.0f, -1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }  }  // -Y: (0,0) toward -Z
			};

			for (const Face& face : faces)
			{
				const glm::vec3 centre = face.Normal * half;
				const uint32_t topLeft = builder.Vertex(centre - face.U * half - face.V * half, face.Normal, face.U, { 0.0f, 0.0f });
				const uint32_t topRight = builder.Vertex(centre + face.U * half - face.V * half, face.Normal, face.U, { 1.0f, 0.0f });
				const uint32_t bottomRight = builder.Vertex(centre + face.U * half + face.V * half, face.Normal, face.U, { 1.0f, 1.0f });
				const uint32_t bottomLeft = builder.Vertex(centre - face.U * half + face.V * half, face.Normal, face.U, { 0.0f, 1.0f });
				builder.Quad(topLeft, topRight, bottomRight, bottomLeft);
			}

			builder.EndSubmesh();
			return builder.Finish();
		}

		BuiltinMeshData BuildSphere()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Sphere_0");

			const float radius = 0.5f;
			// Ring j sits at polar angle j / rings from +Y; v = 0 is the top row
			// (section 4.9). Rows 0 and rings are poles and get one vertex per
			// segment; every other row duplicates the seam at u = 1.
			for (uint32_t ring = 0; ring <= SphereRings; ++ring)
			{
				const float theta = glm::pi<float>() * (static_cast<float>(ring) / static_cast<float>(SphereRings));
				const float sinTheta = std::sin(theta);
				const float y = radius * std::cos(theta);
				const bool pole = ring == 0 || ring == SphereRings;
				const uint32_t count = pole ? Segments : Segments + 1;
				for (uint32_t segment = 0; segment < count; ++segment)
				{
					const glm::vec3 radial = RadialDirection(segment);
					const glm::vec3 position(radial.x * sinTheta * radius, y, radial.z * sinTheta * radius);
					const float u = static_cast<float>(segment) / static_cast<float>(Segments);
					const float v = static_cast<float>(ring) / static_cast<float>(SphereRings);
					builder.Vertex(position, position, SideTangent(segment), { u, v });
				}
			}

			// Poles are fan rows and the rows between them are quad strips. The
			// vertex base is carried along because the pole rows are one vertex
			// narrower than the seam rows, so no formula can index them.
			uint32_t base = 0;
			uint32_t baseCount = Segments;
			for (uint32_t ring = 1; ring <= SphereRings; ++ring)
			{
				const bool nextIsPole = ring == SphereRings;
				const uint32_t next = base + baseCount;
				for (uint32_t segment = 0; segment < Segments; ++segment)
				{
					if (baseCount == Segments)
					{
						// Out of the top pole. The fan takes this segment's pole vertex and the two
						// ring vertices under it. Two pole vertices would both sit at (0, radius, 0),
						// so (pole, pole + 1, ring) is a zero-area triangle: it rasterises to nothing
						// and leaves a hole in the cap, which shows up as a lit spot in the middle of
						// the sphere's shadow.
						builder.Triangle(base + segment, next + segment, next + segment + 1);
					}
					else if (nextIsPole)
					{
						// Into the bottom pole: the last row still has its seam
						// vertex, so segment + 1 is in range.
						builder.Triangle(base + segment, next + segment, base + segment + 1);
					}
					else
					{
						builder.Quad(base + segment, base + segment + 1, next + segment + 1, next + segment);
					}
				}
				base = next;
				baseCount = nextIsPole ? Segments : Segments + 1;
			}

			builder.EndSubmesh();
			return builder.Finish();
		}

		BuiltinMeshData BuildPlane()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Plane_0");

			const glm::vec3 normal(0.0f, 1.0f, 0.0f);
			// u grows along +X and v along +Z, so (0,0) lands at (-0.5, 0, -0.5).
			const glm::vec3 tangent(1.0f, 0.0f, 0.0f);

			const uint32_t topLeft = builder.Vertex({ -0.5f, 0.0f, -0.5f }, normal, tangent, { 0.0f, 0.0f });
			const uint32_t topRight = builder.Vertex({ 0.5f, 0.0f, -0.5f }, normal, tangent, { 1.0f, 0.0f });
			const uint32_t bottomRight = builder.Vertex({ 0.5f, 0.0f, 0.5f }, normal, tangent, { 1.0f, 1.0f });
			const uint32_t bottomLeft = builder.Vertex({ -0.5f, 0.0f, 0.5f }, normal, tangent, { 0.0f, 1.0f });
			builder.Quad(topLeft, topRight, bottomRight, bottomLeft);

			builder.EndSubmesh();
			return builder.Finish();
		}

		BuiltinMeshData BuildQuad()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Quad_0");

			const glm::vec3 normal(0.0f, 0.0f, 1.0f);
			// u grows along +X and v along -Y, so (0,0) is the top-left (-0.5, 0.5).
			const glm::vec3 tangent(1.0f, 0.0f, 0.0f);

			const uint32_t topLeft = builder.Vertex({ -0.5f, 0.5f, 0.0f }, normal, tangent, { 0.0f, 0.0f });
			const uint32_t topRight = builder.Vertex({ 0.5f, 0.5f, 0.0f }, normal, tangent, { 1.0f, 0.0f });
			const uint32_t bottomRight = builder.Vertex({ 0.5f, -0.5f, 0.0f }, normal, tangent, { 1.0f, 1.0f });
			const uint32_t bottomLeft = builder.Vertex({ -0.5f, -0.5f, 0.0f }, normal, tangent, { 0.0f, 1.0f });
			builder.Quad(topLeft, topRight, bottomRight, bottomLeft);

			builder.EndSubmesh();
			return builder.Finish();
		}

		BuiltinMeshData BuildCapsule()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Capsule_0");

			const float radius = 0.5f;
			const float halfHeight = 0.5f;
			// The profile runs from the top pole down to the bottom pole: 8 rings
			// on each hemisphere and one row for each end of the cylinder. Rows
			// are (polar angle, centre height); the pole rows are emitted once
			// per segment like the sphere's.
			struct Row
			{
				float Theta;   // 0 at the top pole, pi at the bottom
				float CentreY; // the hemisphere's centre, for the normals
				bool Pole = false;
			};
			std::vector<Row> rows;
			rows.push_back({ 0.0f, halfHeight, true });
			for (uint32_t ring = 1; ring < CapsuleRingsPerHemisphere; ++ring)
			{
				const float theta = (glm::half_pi<float>() * static_cast<float>(ring)) / static_cast<float>(CapsuleRingsPerHemisphere);
				rows.push_back({ theta, halfHeight, false });
			}
			rows.push_back({ glm::half_pi<float>(), halfHeight, false });  // the equator, top of the cylinder
			rows.push_back({ glm::half_pi<float>(), -halfHeight, false }); // the bottom of the cylinder
			// The bottom hemisphere's rings run from just below the equator down to
			// just above the pole, so the profile stays monotonic from the top pole
			// to the bottom. Emitted pole-first they fold back up and the strips
			// between the cylinder row, the rings and the pole cross each other.
			for (uint32_t ring = 1; ring < CapsuleRingsPerHemisphere; ++ring)
			{
				const float theta = glm::half_pi<float>() +
					(glm::half_pi<float>() * static_cast<float>(ring)) / static_cast<float>(CapsuleRingsPerHemisphere);
				rows.push_back({ theta, -halfHeight, false });
			}
			rows.push_back({ glm::pi<float>(), -halfHeight, true });

			const uint32_t rowCount = static_cast<uint32_t>(rows.size());
			for (uint32_t row = 0; row < rowCount; ++row)
			{
				const Row& current = rows[row];
				const float sinTheta = std::sin(current.Theta);
				const float cosTheta = std::cos(current.Theta);
				const uint32_t count = current.Pole ? Segments : Segments + 1;
				for (uint32_t segment = 0; segment < count; ++segment)
				{
					const glm::vec3 radial = RadialDirection(segment);
					const glm::vec3 position(
						radial.x * sinTheta * radius, current.CentreY + cosTheta * radius, radial.z * sinTheta * radius);
					// The normal points away from the hemisphere's centre, and at
					// the equator rows that is straight out.
					const glm::vec3 normal(radial.x * sinTheta, cosTheta, radial.z * sinTheta);
					const float v = static_cast<float>(row) / static_cast<float>(rowCount - 1);
					builder.Vertex(
						position, normal, SideTangent(segment), { static_cast<float>(segment) / static_cast<float>(Segments), v });
				}
			}

			// Strip by strip, honouring the pole rows' narrower stride.
			uint32_t base = 0;
			uint32_t baseCount = rows[0].Pole ? Segments : Segments + 1;
			for (uint32_t row = 1; row < rowCount; ++row)
			{
				const bool nextIsPole = rows[row].Pole;
				const uint32_t next = base + baseCount;
				for (uint32_t segment = 0; segment < Segments; ++segment)
				{
					if (baseCount == Segments)
					{
						// Out of the top pole, as a fan over this segment's pole vertex and the two
						// ring vertices under it. Two pole vertices would both sit at the top of the
						// capsule, so (pole, pole + 1, ring) is a zero-area triangle and leaves the
						// cap open.
						builder.Triangle(base + segment, next + segment, next + segment + 1);
					}
					else if (nextIsPole)
					{
						builder.Triangle(base + segment, next + segment, base + segment + 1);
					}
					else
					{
						builder.Quad(base + segment, base + segment + 1, next + segment + 1, next + segment);
					}
				}
				base = next;
				baseCount = nextIsPole ? Segments : Segments + 1;
			}

			builder.EndSubmesh();
			return builder.Finish();
		}

		BuiltinMeshData BuildCylinder()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Cylinder_0");

			const float radius = 0.5f;
			const float halfHeight = 0.5f;

			// The side: two rows, u = 0..1 around and v = 0 at the top.
			for (int row = 0; row < 2; ++row)
			{
				const float y = row == 0 ? halfHeight : -halfHeight;
				for (uint32_t segment = 0; segment <= Segments; ++segment)
				{
					const glm::vec3 radial = RadialDirection(segment);
					builder.Vertex({ radial.x * radius, y, radial.z * radius }, { radial.x, 0.0f, radial.z }, SideTangent(segment),
						{ static_cast<float>(segment) / static_cast<float>(Segments), static_cast<float>(row) });
				}
			}
			for (uint32_t segment = 0; segment < Segments; ++segment)
			{
				builder.Quad(segment, segment + 1, Segments + 1 + segment + 1, Segments + 1 + segment);
			}
			// The caps: a centre vertex and a ring each, with the +-Y normal and
			// the disc mapped into the whole of the UV range.
			for (int cap = 0; cap < 2; ++cap)
			{
				const float y = cap == 0 ? halfHeight : -halfHeight;
				const glm::vec3 normal(0.0f, cap == 0 ? 1.0f : -1.0f, 0.0f);
				const glm::vec3 tangent(1.0f, 0.0f, 0.0f); // the face U direction of a cap
				const uint32_t centre = builder.Vertex({ 0.0f, y, 0.0f }, normal, tangent, { 0.5f, 0.5f });
				const uint32_t first = builder.Vertex({ radius, y, 0.0f }, normal, tangent, { 1.0f, 0.5f });
				for (uint32_t segment = 1; segment <= Segments; ++segment)
				{
					const glm::vec3 radial = RadialDirection(segment);
					builder.Vertex(
						{ radial.x * radius, y, radial.z * radius }, normal, tangent, { 0.5f + 0.5f * radial.x, 0.5f - 0.5f * radial.z });
				}
				for (uint32_t segment = 0; segment < Segments; ++segment)
				{
					// Seen from +Y the ring runs clockwise in the XZ plane, so the
					// top cap winds the other way from the bottom one.
					if (cap == 0)
					{
						builder.Triangle(centre, first + segment, first + segment + 1);
					}
					else
					{
						builder.Triangle(centre, first + segment + 1, first + segment);
					}
				}
			}

			builder.EndSubmesh();
			return builder.Finish();
		}

		BuiltinMeshData BuildCone()
		{
			PrimitiveBuilder builder;
			builder.BeginSubmesh("Cone_0");

			const float radius = 0.5f;
			const float height = 1.0f;
			const float baseY = -0.5f;

			// The side: an apex row (one vertex per segment, all at the apex) and
			// a base ring with the seam duplicated. v runs 0 at the apex to 1 at
			// the base.
			for (uint32_t segment = 0; segment < Segments; ++segment)
			{
				const glm::vec3 radial = RadialDirection(segment);
				// The side normal of a cone tilts up by radius over height.
				const glm::vec3 normal = glm::vec3(radial.x * height, radius, radial.z * height);
				builder.Vertex({ 0.0f, baseY + height, 0.0f }, normal, SideTangent(segment),
					{ static_cast<float>(segment) / static_cast<float>(Segments), 0.0f });
			}
			for (uint32_t segment = 0; segment <= Segments; ++segment)
			{
				const glm::vec3 radial = RadialDirection(segment);
				const glm::vec3 normal = glm::vec3(radial.x * height, radius, radial.z * height);
				builder.Vertex({ radial.x * radius, baseY, radial.z * radius }, normal, SideTangent(segment),
					{ static_cast<float>(segment) / static_cast<float>(Segments), 1.0f });
			}
			// The apex row is `Segments` vertices, so the base ring starts at index `Segments`.
			// Starting it at `Segments + 1` shifts every side triangle one vertex late: the wedge
			// between segment 0 and segment 1 goes missing and the last triangle reaches past the
			// ring's seam duplicate into the base cap's centre vertex.
			for (uint32_t segment = 0; segment < Segments; ++segment)
			{
				builder.Triangle(segment, Segments + segment, Segments + 1 + segment);
			}

			// The base cap: a centre vertex and a ring, facing -Y.
			const glm::vec3 normal(0.0f, -1.0f, 0.0f);
			const glm::vec3 tangent(1.0f, 0.0f, 0.0f);
			const uint32_t centre = builder.Vertex({ 0.0f, baseY, 0.0f }, normal, tangent, { 0.5f, 0.5f });
			const uint32_t first = builder.Vertex({ radius, baseY, 0.0f }, normal, tangent, { 1.0f, 0.5f });
			for (uint32_t segment = 1; segment <= Segments; ++segment)
			{
				const glm::vec3 radial = RadialDirection(segment);
				builder.Vertex(
					{ radial.x * radius, baseY, radial.z * radius }, normal, tangent, { 0.5f + 0.5f * radial.x, 0.5f - 0.5f * radial.z });
			}
			for (uint32_t segment = 0; segment < Segments; ++segment)
			{
				builder.Triangle(centre, first + segment + 1, first + segment);
			}

			builder.EndSubmesh();
			return builder.Finish();
		}
	}
}
