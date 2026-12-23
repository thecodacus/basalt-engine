// The performance report of docs/design/13-Testing.md section 13.9, in the
// `PerfReport` format 10-Editor.md section 10.1.4 defines.
//
// A run collects the samples (Benchmark.h) and this turns them into the file the
// nightly compares with the previous one. The two are separate because the collection
// needs a GPU and a play session, and almost everything that can be got wrong here
// does not: the percentile rule, the means, which field is a maximum rather than a
// mean, and the shape of the JSON. A report is compared by Tools/ci/compare_perf.py,
// so the shape is a contract between two machines.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	// The nearest-rank percentile 10-Editor.md section 10.1.4 asks for: the sample at
	// rank ceil(p/100 * n) counting from the smallest. `samples` need not be sorted.
	// An empty span answers 0, so a run that measured nothing writes zeroes rather
	// than dividing by zero.
	[[nodiscard]] float NearestRankPercentile(std::span<const float> samples, float percentile);

	// The arithmetic mean, or 0 for an empty span.
	[[nodiscard]] float Mean(std::span<const float> samples);

	// Everything one measured run produced. The counts are means over the measured
	// frames and the memory figures are the largest the run saw, as the table says.
	struct PerfReport
	{
		std::string EngineVersion;
		std::string Commit;
		// The physical device name, so two runs on different machines are never
		// compared as if they were the same machine.
		std::string Gpu;
		// The startup scene, relative to the project's assets directory.
		std::string Scene;
		// `Settings.Rendering.Quality` as the project spells it, or the manifest's
		// default when the project never wrote one: two projects that both leave the
		// setting alone are making the same measurement.
		std::string Quality;
		// The output size in pixels: the windowed size, or the headless backbuffer.
		uint32_t Width = 0;
		uint32_t Height = 0;

		uint32_t WarmupFrames = 120;
		uint32_t Frames = 0;

		// One CPU frame time per measured frame, in the order they were taken. The
		// percentiles are computed from these when the report is written rather than
		// stored, because the raw samples are what a re-analysis wants.
		std::vector<float> CpuFrameMs;
		// One GPU frame time per measured frame, from RendererStats::GpuFrameMs.
		std::vector<float> GpuFrameMs;
		// Per pass, in pass order: the name and the mean over the measured frames.
		std::vector<std::pair<std::string, float>> PassGpuMs;

		float DrawCalls = 0.0f;
		float Instances = 0.0f;
		float Triangles = 0.0f;
		uint64_t GpuMemoryBytes = 0;
		uint64_t LuaMemoryKB = 0;
		// Script errors logged during the run. The run is non-gating: these are
		// counted and reported, and do not change the exit code.
		uint64_t ScriptErrors = 0;
	};

	// The report as JSON. This is the function worth testing: every field of the table
	// above, in the table's spelling, with the percentiles taken over the samples.
	[[nodiscard]] Json::Document ToJson(const PerfReport& report);

	// Writes the report to `path`, creating the parent directories. A run exits 1 when
	// this fails, so the error says which path could not be written.
	Result<void> WritePerfReport(const std::filesystem::path& path, const PerfReport& report);
} // namespace Basalt::Editor
