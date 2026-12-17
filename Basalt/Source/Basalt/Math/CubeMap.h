// Cube-map face layout: the face order, the per-face basis and the texel-to-
// direction function, docs/design/06-Renderer.md section 6.7.2 and
// 04-AssetSystem.md section 4.6.2.
//
// The basis of every face is the one the graphics API's cube-map layout table
// defines (the OpenGL specification's table 8.19, which Vulkan's "Cube Map
// Image Layouts" reproduces), because the radiance cube of section 6.7.2 is a
// real cube texture the sampler hardware addresses. Written with the face's
// major axis `ma`, its two minor axes and the face texel coordinates
// s = 2u - 1 and t = 2v - 1:
//
//   face   direction
//   +X     ( ma, -t, -s )
//   -X     (-ma, -t,  s )
//   +Y     (  s,  ma,  t )
//   -Y     (  s, -ma, -t )
//   +Z     (  s,  tc,  ma )   with tc = t
//   -Z     (-s,   t, -ma )
//
// So a face's Right is the direction of increasing s and its Down is the
// direction of increasing t; Up is -Down. The face image is therefore stored
// as the sampler expects, and the same table appears in
// Basalt/Shaders/Common/Math.hlsli as CubeFaceDirection, where the equirect-
// angular compute shader of section 6.7.2 needs it. The two must agree: a
// disagreement shows up as a scrambled skybox, not as an error.
//
// Equirectangular input uses section 04-AssetSystem.md section 4.4.1's
// convention: u = 0.5 at world -Z, v = 0 at +Y.

#pragma once

#include <glm/glm.hpp>

#include <cstdint>

namespace Basalt::Math
{
	// The six cube faces in EENV blob order (04-AssetSystem.md section 4.6.2),
	// which is also the order Vulkan numbers the faces of a cube image.
	enum class CubeFace : uint32_t
	{
		PositiveX = 0,
		NegativeX = 1,
		PositiveY = 2,
		NegativeY = 3,
		PositiveZ = 4,
		NegativeZ = 5,
	};

	// How many faces a cube has, for the array sizes and the byte counts that go
	// with one.
	inline constexpr uint32_t CubeFaceCount = static_cast<uint32_t>(CubeFace::NegativeZ) + 1u;

	// One face's axes in world space. Forward points outward from the centre of
	// the cube; Right and Up are the directions of increasing u and of
	// decreasing v across the face's texels. All three are unit length and
	// mutually perpendicular.
	struct CubeFaceBasis
	{
		glm::vec3 Forward;
		glm::vec3 Right;
		glm::vec3 Up;
	};

	// Sections 6.1.4 and 6.7.2's face table. `face` is not range checked: the value
	// comes from the enum, and a caller with a corrupt integer gets whatever the
	// table says for that index rather than a branch on the fast path.
	//
	// Every face's axes are the ones the sampler hardware addresses a texel by,
	// which is what makes "the direction a texel looks along" and "the texel a
	// direction lands on" the same texel on all six faces. For the two Z faces that
	// is up = (0, 1, 0) and not (0, -1, 0): with the latter the hardware's
	// tc = -ry puts a direction at 1 - v, so the two Z faces would come back
	// mirrored, which is how the SH projection of 6.7.4 found it.
	[[nodiscard]] constexpr CubeFaceBasis GetCubeFaceBasis(CubeFace face) noexcept
	{
		switch (face)
		{
			case CubeFace::PositiveX:
				return {
					{ 1.0f, 0.0f, 0.0f  },
                    { 0.0f, 0.0f, -1.0f },
                    { 0.0f, 1.0f, 0.0f  }
				};
			case CubeFace::NegativeX:
				return {
					{ -1.0f, 0.0f, 0.0f },
                    { 0.0f,  0.0f, 1.0f },
                    { 0.0f,  1.0f, 0.0f }
				};
			case CubeFace::PositiveY:
				return {
					{ 0.0f, 1.0f, 0.0f  },
                    { 1.0f, 0.0f, 0.0f  },
                    { 0.0f, 0.0f, -1.0f }
				};
			case CubeFace::NegativeY:
				return {
					{ 0.0f, -1.0f, 0.0f },
                    { 1.0f, 0.0f,  0.0f },
                    { 0.0f, 0.0f,  1.0f }
				};
			case CubeFace::PositiveZ:
				return {
					{ 0.0f, 0.0f, 1.0f },
                    { 1.0f, 0.0f, 0.0f },
                    { 0.0f, 1.0f, 0.0f }
				};
			case CubeFace::NegativeZ:
				return {
					{ 0.0f,  0.0f, -1.0f },
                    { -1.0f, 0.0f, 0.0f  },
                    { 0.0f,  1.0f, 0.0f  }
				};
		}
		return {
			{ 0.0f, 0.0f, -1.0f },
            { 1.0f, 0.0f, 0.0f  },
            { 0.0f, 1.0f, 0.0f  }
		};
	}

	// The unit direction a face's texel at (u, v) in [0, 1] looks along: u runs
	// across the face, v down it, so the centre is the face's Forward and
	// texel (0, 0) is Forward - Right + Up.
	[[nodiscard]] inline glm::vec3 CubeTexelToDirection(CubeFace face, float u, float v) noexcept
	{
		const CubeFaceBasis basis = GetCubeFaceBasis(face);
		return glm::normalize(basis.Forward + (2.0f * u - 1.0f) * basis.Right + (1.0f - 2.0f * v) * basis.Up);
	}

	// World space to the face's view space: x along Right, y along Up and z
	// backward, which is the engine camera's convention (06-Renderer.md
	// section 6.1.1, forward is -Z). Translation is zero, so this maps
	// directions, not positions. The three axes are *rows*, which in glm's
	// column-major storage means one element per column per row.
	//
	// Its determinant is +1 or -1 and never 0, because the axes are mutually
	// perpendicular unit vectors. Which of the two a given face gives follows
	// from the layout table above; 13-Testing.md section 13.3's "Math: cube face
	// basis" checks every face against that table. A basis that lost a sign
	// changes a determinant, and one with a repeated axis gives 0.
	[[nodiscard]] inline glm::mat4 CubeFaceViewMatrix(CubeFace face) noexcept
	{
		const CubeFaceBasis basis = GetCubeFaceBasis(face);
		glm::mat4 view(1.0f);
		view[0][0] = basis.Right.x;
		view[1][0] = basis.Right.y;
		view[2][0] = basis.Right.z;
		view[0][1] = basis.Up.x;
		view[1][1] = basis.Up.y;
		view[2][1] = basis.Up.z;
		view[0][2] = -basis.Forward.x;
		view[1][2] = -basis.Forward.y;
		view[2][2] = -basis.Forward.z;
		return view;
	}
} // namespace Basalt::Math
