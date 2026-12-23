// The viewport's stats overlay, docs/design/10-Editor.md section 10.3.1's "Stats
// overlay toggle": what the toolbar's Stats button turns on over the scene image.
//
// It is a string builder and nothing else. The overlay is drawn with the window's
// draw list rather than with widgets, because it sits over an image and must not take
// the pointer or push the panel's layout, and a function that answers a string can be
// tested without a window -- which is how the format below got pinned down at all.
//
// The panel of section 10.3.8 stays the detailed one: this is the three numbers a
// person watches while the scene changes, not the per-pass table.

#pragma once

#include "Basalt/Renderer/RendererStats.h"

#include <cstdio>
#include <string>

namespace Basalt::Editor
{
	namespace StatsOverlay
	{
		// A negative time is a caller's bug, and printing "-nan ms" over the scene is a
		// worse answer than printing zero.
		[[nodiscard]] inline double StaticZeroIfNegative(float value)
		{
			const double asDouble = static_cast<double>(value);
			return asDouble < 0.0 ? 0.0 : asDouble;
		}

		// Two lines: the frame's CPU and GPU time, then the draw calls and the triangles of
		// the frame the renderer just finished.
		//
		// `cpuMs` is the time the editor spent on the frame, measured by its caller the way
		// section 10.3.8's panel measures it. There is no frame rate of its own: the frame
		// time says the same thing and the status bar already counts frames per second.
		// A renderer that has not drawn a frame yet reports zeros, and the overlay says them
		// rather than staying quiet -- an overlay that shows nothing is
		// indistinguishable from one that was never turned on.
		[[nodiscard]] inline std::string BuildText(const RendererStats& stats, float cpuMs)
		{
			char line[128] = {};
			// Snprintf rather than a stream: the engine builds no format strings from
			// streams, and the buffer is sized for the widest the two fields can get.
			std::snprintf(
				line, sizeof(line), "CPU %.2f ms   GPU %.2f ms", StaticZeroIfNegative(cpuMs), StaticZeroIfNegative(stats.GpuFrameMs));
			return std::string(line) + "\nDraw calls " + std::to_string(stats.DrawCalls) + "\nTriangles " + std::to_string(stats.Triangles);
		}

	} // namespace StatsOverlay
} // namespace Basalt::Editor
