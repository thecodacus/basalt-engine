// RendererStats, docs/design/06-Renderer.md section 6.15.
//
// What the stats panel and `stats.get` (chapter 11) read. The counts are per
// Render call; the GPU times lag two frames behind, because a timer query can
// only be polled once the frame's fence has been waited on.

#pragma once

#include "Basalt/Core/Base.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Basalt
{
	struct RendererStats
	{
		// drawIndexed / draw calls issued, all views.
		uint32_t DrawCalls = 0;
		// Draw calls issued by pass 5, forward opaque: the main view's
		// Opaque and Mask items.
		uint32_t OpaqueDrawCalls = 0;
		uint32_t Instances = 0;
		uint64_t Triangles = 0;

		// Main view only.
		uint32_t VisibleSubmeshes = 0;
		uint32_t CulledSubmeshes = 0;
		// Mesh entities, counted by distinct PickId, all of whose submeshes
		// were culled.
		uint32_t CulledObjects = 0;

		// NOTE (M5.3): Lights and ShadowViews are filled by the passes that
		// produce them: light upload in M5.4, shadows in M5.8.
		uint32_t Lights = 0;
		// RendererFeedback[0] of two frames ago (06-Renderer.md section 6.6.4):
		// how many clusters hit the 128-light cap. Read from the staging copy, so
		// it lags by two frames like every other read-back value.
		uint32_t OverflowingClusters = 0;
		// Cascades plus spot tiles plus cube faces rendered.
		uint32_t ShadowViews = 0;
		// ExposureBuffer[0] of two frames ago (06-Renderer.md section 6.10.3): the
		// exposure multiplier the tonemap applied. Read from the staging copy, so
		// it lags two frames like every other read-back value, and starts at the
		// neutral 1 rather than at 0.
		float Exposure = 1.0f;

		// The sum of PassGpuMs, as 06-Renderer.md section 6.15 defines it.
		float GpuFrameMs = 0.0f;
		// One entry per pass that ran two frames ago, in pass order, hooks
		// included; the names are the marker names of section 6.6.1. Empty on a
		// device that cannot create a timer query, which logs one warning.
		std::vector<std::pair<std::string, float>> PassGpuMs;

		// GpuMemoryTracker estimate, so the UI labels it "estimated".
		// NOTE (M9.8): GpuMemoryTracker does not exist yet, so this stays 0. The
		// stats panel it belongs to is M9.8.
		uint64_t GpuMemoryBytes = 0;

		// Clears every field, keeping PassGpuMs's capacity.
		void Clear()
		{
			DrawCalls = 0;
			OpaqueDrawCalls = 0;
			Instances = 0;
			Triangles = 0;
			VisibleSubmeshes = 0;
			CulledSubmeshes = 0;
			CulledObjects = 0;
			Lights = 0;
			OverflowingClusters = 0;
			ShadowViews = 0;
			Exposure = 1.0f;
			GpuFrameMs = 0.0f;
			PassGpuMs.clear();
			GpuMemoryBytes = 0;
		}
	};
}
