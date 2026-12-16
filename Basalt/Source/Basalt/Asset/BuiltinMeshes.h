// The built-in primitive meshes, docs/design/04-AssetSystem.md section 4.9.
//
// Seven meshes generated on the CPU, in code, at application start: every one
// has counter-clockwise front faces (the glTF convention), one submesh named
// "<Name>_0", and tangents computed analytically -- the face U direction for
// the flat faces and the caps, and the du/dphi direction for the round sides,
// always with w = +1. mikktspace is an editor-only dependency and the runtime
// generates these meshes too, so neither can depend on it.
//
// Positions and indices are kept on the CPU (Mesh keeps them for physics and
// raycasts); the GPU buffers are the renderer's to upload (NOTE (M5)).

#pragma once

#include "Basalt/Asset/Mesh.h"

#include <string>
#include <vector>

namespace Basalt
{
	// One generated primitive: the CPU data of a Mesh, plus the submesh name it
	// is built with. BuiltinAssets turns it into a Mesh asset.
	struct BuiltinMeshData
	{
		std::vector<glm::vec3> Positions;
		std::vector<VertexAttributes> Attributes;
		std::vector<uint32_t> Indices;
		std::vector<Submesh> Submeshes;
	};

	namespace BuiltinMeshes
	{
		// 1x1x1 m centred at the origin: 24 vertices, four per face with face
		// normals, 36 indices, UV 0..1 per face with (0,0) at the face's
		// top-left as seen from outside with +Y up. The top and bottom faces put
		// (0,0) toward -Z.
		BuiltinMeshData BuildCube();

		// Radius 0.5, 32 segments by 16 rings, seam duplicated at u = 1 and one
		// vertex per segment at each pole, equirectangular UVs with v = 0 at +Y.
		BuiltinMeshData BuildSphere();

		// 1x1 m on XZ at y = 0, normal +Y, four vertices, two triangles, UV
		// (0,0) at (-0.5, 0, -0.5).
		BuiltinMeshData BuildPlane();

		// 1x1 m on XY at z = 0, facing +Z, UV (0,0) at the top-left (-0.5, 0.5).
		BuiltinMeshData BuildQuad();

		// Along Y, radius 0.5, cylinder half-height 0.5, so the total height is
		// 2.0 and matches the CapsuleCollider defaults: 32 segments, 8 rings per
		// hemisphere.
		BuiltinMeshData BuildCapsule();

		// Along Y, radius 0.5, height 1.0, centred, 32 segments, capped with
		// separate cap vertices carrying the +-Y normals.
		BuiltinMeshData BuildCylinder();

		// Along Y, base radius 0.5 at y = -0.5 and the apex at y = +0.5, 32
		// segments, capped base.
		BuiltinMeshData BuildCone();
	}
}
