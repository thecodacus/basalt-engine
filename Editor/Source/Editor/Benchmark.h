// The performance run of docs/design/13-Testing.md section 13.9, driven as the batch
// mode 10-Editor.md section 10.1.4 describes: `BasaltEditor --benchmark <frames>
// --benchmark-report <path>`.
//
// The run is the editor doing what it does -- drawing the scene in its viewport,
// running the game's scripts, presenting the frame -- and measuring it. That is why
// it lives here rather than in a standalone harness: a number that says how fast the
// *engine* is has to be taken through the same path a user's frame takes, or it
// measures something nobody ships.
//
// The steps are the six the specification lists: open the project and its startup
// scene, uncap the frame, start play deterministically, run the warm-up frames
// without recording, run the measured ones, then two more so the timer queries of
// the last measured frames resolve, and write the report.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "PerfReport.h"

#include <chrono>
#include <cstdint>
#include <filesystem>

namespace Basalt::Editor
{
	class EditorLayer;

	// What `--benchmark` was asked for.
	struct BenchmarkOptions
	{
		bool Requested = false;
		// The measured frames. 13-Testing.md section 13.9's scenario uses 600.
		uint32_t Frames = 600;
		// Frames run before the measurement and thrown away: the first frames of a run
		// pay for shader compilation, texture uploads and the pipeline cache.
		uint32_t WarmupFrames = 120;
		// `--benchmark-report`. Empty means the project's own `.basalt/perf.json`.
		std::filesystem::path ReportPath;
	};

	// One run. The layer creates it when the command line asked for one and calls
	// `Update` every frame until `IsFinished`.
	//
	// NOTE (M16.4): the CPU sample is taken at the top of the layer's update, so the
	// interval it measures runs from the previous frame's sample to this one -- the
	// present, the overlay draw and the start of the next update included. The
	// renderer's counters are read at the same moment and therefore describe the frame
	// that just finished, which is the pairing the report wants.
	class BenchmarkRun
	{
	public:
		explicit BenchmarkRun(EditorLayer& layer);
		BenchmarkRun(const BenchmarkRun&) = delete;
		BenchmarkRun& operator=(const BenchmarkRun&) = delete;

		// Begins the run. An error means it cannot happen at all -- no project open,
		// no startup scene -- and the caller exits 1, as section 10.1.4's table says.
		Result<void> Begin(const BenchmarkOptions& options);

		// Advances the run by one editor frame. Does nothing once `IsFinished`.
		void Update();

		[[nodiscard]] bool IsFinished() const { return m_Finished; }

		// What the run measured. Valid once `IsFinished`.
		[[nodiscard]] const PerfReport& GetReport() const { return m_Report; }

	private:
		enum class Phase
		{
			// Waiting for a project to open and its imports to finish.
			Waiting,
			// The warm-up frames, run and thrown away.
			Warmup,
			// The measured frames.
			Measuring,
			// The two frames that let the last timer queries resolve.
			Drain,
		};

		// Opens the startup scene and starts play. Returns an error the run turns into
		// exit 1 when play cannot start.
		Result<void> StartRun();
		// Samples the frame that just finished.
		void Sample();
		// Draws the frame about to end: the game view, at the run's size.
		void DrawFrame();
		// Stops play, fills in what only the end of a run knows and writes the report.
		void Finish();

		EditorLayer& m_Layer;
		BenchmarkOptions m_Options;
		Phase m_Phase = Phase::Waiting;
		bool m_Finished = false;
		uint32_t m_Frame = 0;

		PerfReport m_Report;
		std::chrono::steady_clock::time_point m_LastSample{};
		bool m_HaveLastSample = false;

		// Accumulated over the measured frames.
		uint64_t m_DrawCalls = 0;
		uint64_t m_Instances = 0;
		uint64_t m_Triangles = 0;
		// Per pass, summed over the measured frames, in the order the passes ran.
		std::vector<std::pair<std::string, double>> m_PassTotals;
		std::vector<uint32_t> m_PassCounts;
	};
} // namespace Basalt::Editor
