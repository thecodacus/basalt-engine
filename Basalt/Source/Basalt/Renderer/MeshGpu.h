// MeshGpu, docs/design/06-Renderer.md section 6.4.2.
//
// The GPU side of a Mesh: validation before upload and the creation and fill of
// the three streams (positions, vertex attributes, indices). Mesh owns the CPU
// data and the nvrhi handles; this file only moves data between them.
//
// Both entry points are main-thread only (06 section 6.1.6): a worker produces
// a MeshData and submits it through an UploadContext instead.

#pragma once

#include "Basalt/Core/Result.h"

#include <nvrhi/nvrhi.h>

namespace Basalt
{
	class GraphicsDevice;
	class Mesh;

	// Statics only: a Mesh owns its GPU state, so there is nothing to instance.
	class MeshGpu
	{
	public:
		MeshGpu() = delete;

		// Validation before upload (06 section 6.4.2): vertex count > 0, every
		// index inside the vertex range, every submesh IndexCount a multiple of
		// three, every submesh range inside the buffers and no NaN or Inf in the
		// positions. Fails with ErrorCode::ValidationFailed; the asset manager
		// then serves the error asset (04-AssetSystem.md section 4.8).
		static Result<void> Validate(const Mesh& mesh);

		// Creates the position, attribute and index buffers, writes the CPU data
		// into them through the device's upload command list and stores the
		// handles in `mesh`. Fails with the same codes as Validate, plus
		// DeviceError when a buffer cannot be created.
		static Result<void> Upload(GraphicsDevice& device, Mesh& mesh);
	};
} // namespace Basalt
