// "Math: cube face basis", docs/design/13-Testing.md section 13.3.2: the cube
// face layout of 06-Renderer.md section 6.7.2 is checked against that
// section's table for all six faces -- the basis vectors themselves, the
// texel-to-direction function at the centre and at texel (0, 0), the
// orthonormality of the three axes and the face view matrices.
//
// The table this test spells out is the graphics API's cube-map layout (the
// OpenGL specification's table 8.19, which Vulkan's "Cube Map Image Layouts"
// reproduces), because the radiance cube is a real cube texture the sampler
// hardware addresses. It is the same table Basalt/Shaders/Common/Math.hlsli
// carries, so a change to either without the other fails here or, later, in the
// skybox golden. CPU-only maths, so this lives in the Unit suite even though
// the test name is documented under the Renderer rows of 13-Testing.md, as
// "Math: reversed-Z projections" does.

#include "Basalt/Math/CubeMap.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>

namespace
{
	constexpr float Epsilon = 1e-6f;

	// 06-Renderer.md section 6.7.2's face table, written out face by face so a
	// sign error in either place fails here.
	struct FaceTableEntry
	{
		Basalt::Math::CubeFace Face;
		const char* Name;
		glm::vec3 Forward;
		glm::vec3 Right;
		glm::vec3 Up;
		// The direction of texel (0, 0) as the table's own formulas give it:
		// forward - right + up, normalised. Written out rather than computed
		// from the basis above so the test does not repeat the implementation.
		glm::vec3 TopLeft;
	};

	const FaceTableEntry Table[] = {
		{ Basalt::Math::CubeFace::PositiveX, "+X", { 1, 0, 0 },  { 0, 0, -1 }, { 0, 1, 0 },  { 1, 1, 1 }   },
		{ Basalt::Math::CubeFace::NegativeX, "-X", { -1, 0, 0 }, { 0, 0, 1 },  { 0, 1, 0 },  { -1, 1, -1 } },
		{ Basalt::Math::CubeFace::PositiveY, "+Y", { 0, 1, 0 },  { 1, 0, 0 },  { 0, 0, -1 }, { -1, 1, -1 } },
		{ Basalt::Math::CubeFace::NegativeY, "-Y", { 0, -1, 0 }, { 1, 0, 0 },  { 0, 0, 1 },  { -1, -1, 1 } },
		{ Basalt::Math::CubeFace::PositiveZ, "+Z", { 0, 0, 1 },  { 1, 0, 0 },  { 0, 1, 0 },  { -1, 1, 1 }  },
		{ Basalt::Math::CubeFace::NegativeZ, "-Z", { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 },  { 1, 1, -1 }  },
	};

	bool Close(glm::vec3 left, glm::vec3 right)
	{
		return std::abs(left.x - right.x) < Epsilon && std::abs(left.y - right.y) < Epsilon && std::abs(left.z - right.z) < Epsilon;
	}
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Math: cube face basis")
	{
		for (const FaceTableEntry& entry : Table)
		{
			const Basalt::Math::CubeFace face = entry.Face;
			const Basalt::Math::CubeFaceBasis basis = Basalt::Math::GetCubeFaceBasis(face);

			// The basis is the table's.
			CHECK_MESSAGE(Close(basis.Forward, entry.Forward), entry.Name, ": forward");
			CHECK_MESSAGE(Close(basis.Right, entry.Right), entry.Name, ": right");
			CHECK_MESSAGE(Close(basis.Up, entry.Up), entry.Name, ": up");

			// The three axes are unit length and mutually perpendicular, so the
			// face view matrix below can only have a determinant of magnitude 1.
			CHECK_MESSAGE(std::abs(glm::length(basis.Forward) - 1.0f) < Epsilon, entry.Name, ": forward is unit length");
			CHECK_MESSAGE(std::abs(glm::length(basis.Right) - 1.0f) < Epsilon, entry.Name, ": right is unit length");
			CHECK_MESSAGE(std::abs(glm::length(basis.Up) - 1.0f) < Epsilon, entry.Name, ": up is unit length");
			CHECK_MESSAGE(std::abs(glm::dot(basis.Right, basis.Up)) < Epsilon, entry.Name, ": right is perpendicular to up");
			CHECK_MESSAGE(std::abs(glm::dot(basis.Right, basis.Forward)) < Epsilon, entry.Name, ": right is perpendicular to forward");
			CHECK_MESSAGE(std::abs(glm::dot(basis.Up, basis.Forward)) < Epsilon, entry.Name, ": up is perpendicular to forward");

			// The centre of the face looks along the face's forward vector.
			CHECK_MESSAGE(Close(Basalt::Math::CubeTexelToDirection(face, 0.5f, 0.5f), entry.Forward), entry.Name,
				": the centre of the face looks along its forward vector");

			// Texel (0, 0) has components along -right and +up, which is what
			// makes it the top-left corner of the face's image.
			const glm::vec3 topLeft = Basalt::Math::CubeTexelToDirection(face, 0.0f, 0.0f);
			CHECK_MESSAGE(Close(topLeft, glm::normalize(entry.TopLeft)), entry.Name, ": texel (0, 0) is forward - right + up, normalised");
			CHECK_MESSAGE(glm::dot(topLeft, -basis.Right) > 0.0f, entry.Name, ": texel (0, 0) has a -right component");
			CHECK_MESSAGE(glm::dot(topLeft, basis.Up) > 0.0f, entry.Name, ": texel (0, 0) has a +up component");

			// Texels (1, 0) and (0, 1) are the other two corners: together with
			// texel (0, 0) their sign pattern pins both axes, so a right or up axis
			// of the wrong sign cannot pass.
			const glm::vec3 topRight = Basalt::Math::CubeTexelToDirection(face, 1.0f, 0.0f);
			const glm::vec3 bottomLeft = Basalt::Math::CubeTexelToDirection(face, 0.0f, 1.0f);
			CHECK_MESSAGE(glm::dot(topRight, basis.Right) > 0.0f, entry.Name, ": texel (1, 0) is towards +right");
			CHECK_MESSAGE(glm::dot(topRight, basis.Up) > 0.0f, entry.Name, ": texel (1, 0) is towards +up");
			CHECK_MESSAGE(glm::dot(bottomLeft, basis.Right) < 0.0f, entry.Name, ": texel (0, 1) is towards -right");
			CHECK_MESSAGE(glm::dot(bottomLeft, basis.Up) < 0.0f, entry.Name, ": texel (0, 1) is towards -up");

			// The view matrix maps the face's forward vector onto -Z, the engine's
			// camera forward (06-Renderer.md section 6.1.1), and every face's
			// determinant is -1: the rows are (right, up, -forward) and the table
			// above makes (forward, right, up) right handed on all six faces, which
			// is what 06-Renderer.md section 6.1.4 says of the cube's coordinate
			// system. A face whose up had the other sign would give +1 here.
			const glm::mat4 view = Basalt::Math::CubeFaceViewMatrix(face);
			const glm::vec4 forwardInView = view * glm::vec4(entry.Forward, 0.0f);
			CHECK_MESSAGE(
				Close(glm::vec3(forwardInView), glm::vec3(0.0f, 0.0f, -1.0f)), entry.Name, ": the face view matrix maps forward onto -Z");
			const float determinant = glm::determinant(glm::mat3(view));
			CHECK_MESSAGE(std::abs(determinant + 1.0f) < Epsilon, entry.Name,
				": the face view matrix is left handed with determinant -1, got ", determinant);

			// The texel a direction lands on, run backwards. The graphics API's
			// rule for a face is (sc, tc) divided by the magnitude of the face's
			// own axis: (-rz, -ry) / rx for +X, (rz, -ry) / -rx for -X, (rx, rz) / ry
			// for +Y, (rx, -rz) / -ry for -Y, (rx, -ry) / rz for +Z and (-rx, -ry) / -rz
			// for -Z, and the texture coordinate is (v / ma + 1) / 2. Feeding the
			// direction of texel (u, v) back through that rule has to return (u, v)
			// exactly, on every face: it is what makes "the direction a texel looks
			// along" and "the texel a direction lands on" the same texel, which is
			// what the whole IBL chain and the skybox rely on. A face whose up had
			// the wrong sign returns 1 - v and reads back mirrored.
			const glm::vec3 direction = Basalt::Math::CubeTexelToDirection(face, 0.25f, 0.75f);
			const float majorAxis = glm::dot(direction, basis.Forward);
			float sc = 0.0f;
			float tc = 0.0f;
			switch (face)
			{
				case Basalt::Math::CubeFace::PositiveX:
					sc = -direction.z;
					tc = -direction.y;
					break;
				case Basalt::Math::CubeFace::NegativeX:
					sc = direction.z;
					tc = -direction.y;
					break;
				case Basalt::Math::CubeFace::PositiveY:
					sc = direction.x;
					tc = direction.z;
					break;
				case Basalt::Math::CubeFace::NegativeY:
					sc = direction.x;
					tc = -direction.z;
					break;
				case Basalt::Math::CubeFace::PositiveZ:
					sc = direction.x;
					tc = -direction.y;
					break;
				case Basalt::Math::CubeFace::NegativeZ:
					sc = -direction.x;
					tc = -direction.y;
					break;
			}
			CHECK_MESSAGE(majorAxis > 0.0f, entry.Name, ": the direction is towards the face");
			CHECK_MESSAGE(
				std::abs((sc / majorAxis + 1.0f) * 0.5f - 0.25f) < Epsilon, entry.Name, ": the sampler addresses the texel's column");
			CHECK_MESSAGE(
				std::abs((tc / majorAxis + 1.0f) * 0.5f - 0.75f) < Epsilon, entry.Name, ": the sampler addresses the texel's row");
		}

		// The six forward vectors are the six axis directions, each once: a face
		// index that meant a different face than its name would still pass every
		// check above.
		for (const FaceTableEntry& first : Table)
		{
			for (const FaceTableEntry& second : Table)
			{
				if (&first != &second)
				{
					CHECK_MESSAGE(glm::length(first.Forward - second.Forward) > 1.0f, first.Name, " and ", second.Name,
						": two faces share a forward vector");
				}
			}
		}

		// Section 6.7.2's inverse: the equirect convention puts the centre of the
		// image at world -Z and v = 0 at +Y, and those two directions are the
		// centres of faces 5 and 2 -- the face indices the "IBL: equirect mapping"
		// test of 13-Testing.md section 13.3.2 asserts.
		CHECK_MESSAGE(Close(Basalt::Math::GetCubeFaceBasis(Basalt::Math::CubeFace::NegativeZ).Forward, glm::vec3(0.0f, 0.0f, -1.0f)),
			"the centre of an equirectangular image is world -Z");
		CHECK_MESSAGE(Close(Basalt::Math::GetCubeFaceBasis(Basalt::Math::CubeFace::PositiveY).Forward, glm::vec3(0.0f, 1.0f, 0.0f)),
			"the top edge of an equirectangular image is +Y");
	}
}
