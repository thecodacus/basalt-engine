// The performance run of docs/design/13-Testing.md section 13.9.

#include "Benchmark.h"

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Scene/RuntimeSession.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/ViewportPanel.h"
#include "Editor/Project/Project.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// 10-Editor.md section 10.1.4 step 5: the GPU timings of a frame resolve two
		// frames later, so two frames run after the last measured one.
		constexpr uint32_t DrainFrames = 2;

		// The tag every script error is logged under (09-Scripting.md section 9.6).
		constexpr std::string_view ScriptTag = "Script";

		// 12-Export.md section 12.4's default for `Settings.Rendering.Quality`.
		constexpr const char* DefaultRenderingQuality = "Medium";
	} // namespace

	BenchmarkRun::BenchmarkRun(EditorLayer& layer) : m_Layer(layer)
	{
	}

	Result<void> BenchmarkRun::Begin(const BenchmarkOptions& options)
	{
		m_Options = options;
		m_Phase = Phase::Waiting;
		m_Finished = false;
		m_Frame = 0;
		m_Report = PerfReport{};
		m_HaveLastSample = false;
		m_DrawCalls = 0;
		m_Instances = 0;
		m_Triangles = 0;
		m_PassTotals.clear();
		m_PassCounts.clear();
		return {};
	}

	Result<void> BenchmarkRun::StartRun()
	{
		EditorContext& context = m_Layer.GetContext();
		const Project* project = context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");

		// Section 13.9 measures the project's own startup scene, not the scene that
		// happened to be open last: a baseline that drifts with whoever last saved a
		// scene is not a baseline.
		const AssetHandle startup = project->GetFile().StartupScene;
		if (!startup.IsValid()) return MakeError(ErrorCode::NotFound, "the project has no startup scene");
		if (const Result<void> opened = m_Layer.OpenScene(startup, true); opened.IsError()) return opened;

		// Step 2: uncapped, or the number measures the display rather than the engine.
		Application::Get().SetFrameRateLimit(0.0f);
		Application::Get().GetWindow().SetVSync(false);

		// Step 3: deterministic, so the frames a run measures are the frames every run
		// measures -- one fixed step each, from the same seed.
		PlaySessionOptions options;
		options.Deterministic = true;
		if (const Result<void> started = m_Layer.StartPlay(options); started.IsError()) return started;

		// The error count of the run, not of the process: a warning the editor logged
		// while opening the project is not this game's business.
		Log::ResetErrorCounter();

		m_Report.EngineVersion = EngineVersionString;
		m_Report.Commit = EngineGitCommit;
		// The project's own setting, or the default the manifest gives it when the
		// project never wrote one (12-Export.md section 12.4): a report that said ""
		// for every project that never touched the setting would compare as if the
		// quality were unknown rather than as the default it is.
		m_Report.Quality = ReadSettingsString(project->GetFile(), { "Settings", "Rendering", "Quality" });
		if (m_Report.Quality.empty()) m_Report.Quality = DefaultRenderingQuality;
		if (GraphicsDevice* device = context.GetDevice(); device != nullptr) m_Report.Gpu = device->GetGpuInfo().Name;
		// Assets-relative, which is what the exporter and the manifest write too, so a
		// report from two machines can name the same scene the same way.
		m_Report.Scene = FileSystem::ToUtf8(context.GetEditScenePath());

		// The backbuffer, headless or not: that is the picture the run measured.
		m_Report.Width = Application::Get().GetWindow().GetFramebufferWidth();
		m_Report.Height = Application::Get().GetWindow().GetFramebufferHeight();
		m_Report.WarmupFrames = m_Options.WarmupFrames;
		m_Report.Frames = m_Options.Frames;

		m_Phase = Phase::Warmup;
		m_Frame = 0;
		m_HaveLastSample = false;
		return {};
	}

	void BenchmarkRun::DrawFrame()
	{
		// The size the run was asked for. A headless editor draws nothing on its own --
		// there is no ImGui layer, so the panels never run -- and the picture the report
		// describes is this call.
		ViewportPanel* viewport = m_Layer.GetViewportPanel();
		if (viewport == nullptr) return;
		viewport->RenderGameView(m_Layer.GetContext(), m_Report.Width, m_Report.Height);
	}

	void BenchmarkRun::Sample()
	{
		const auto now = std::chrono::steady_clock::now();
		if (m_HaveLastSample)
		{
			const float cpuMs = std::chrono::duration<float, std::milli>(now - m_LastSample).count();
			if (m_Phase == Phase::Measuring) m_Report.CpuFrameMs.push_back(cpuMs);

			const ViewportPanel* viewport = m_Layer.GetViewportPanel();
			const SceneRenderer* renderer = viewport != nullptr ? viewport->GetSceneRenderer() : nullptr;
			if (renderer != nullptr)
			{
				const RendererStats& stats = renderer->GetStats();
				if (m_Phase == Phase::Measuring)
				{
					m_Report.GpuFrameMs.push_back(stats.GpuFrameMs);
					m_DrawCalls += stats.DrawCalls;
					m_Instances += stats.Instances;
					m_Triangles += stats.Triangles;
					m_Report.GpuMemoryBytes = std::max(m_Report.GpuMemoryBytes, stats.GpuMemoryBytes);
					for (const auto& [name, milliseconds] : stats.PassGpuMs)
					{
						// The pass list is the same every frame, but a hook or a quality
						// change can make it not be, so the totals are keyed by name rather
						// than by position.
						auto found = std::find_if(m_PassTotals.begin(), m_PassTotals.end(),
							[&name](const std::pair<std::string, double>& entry) { return entry.first == name; });
						if (found == m_PassTotals.end())
						{
							m_PassTotals.emplace_back(name, static_cast<double>(milliseconds));
							m_PassCounts.push_back(1);
						}
						else
						{
							found->second += milliseconds;
							++m_PassCounts[static_cast<uint32_t>(std::distance(m_PassTotals.begin(), found))];
						}
					}
				}
			}
		}
		m_LastSample = now;
		m_HaveLastSample = true;
	}

	void BenchmarkRun::Finish()
	{
		EditorContext& context = m_Layer.GetContext();
		m_Finished = true;

		// Step 6: stop play before the report, so the numbers describe the run and the
		// editor is left in the state it started in.
		if (context.IsPlaying())
		{
			if (const Result<void> stopped = m_Layer.StopPlay(); stopped.IsError())
				BS_CORE_WARN_TAG("Perf", "{}", stopped.GetError().Message);
		}

		const uint32_t measured = std::max<uint32_t>(1U, static_cast<uint32_t>(m_Report.CpuFrameMs.size()));
		m_Report.DrawCalls = static_cast<float>(static_cast<double>(m_DrawCalls) / static_cast<double>(measured));
		m_Report.Instances = static_cast<float>(static_cast<double>(m_Instances) / static_cast<double>(measured));
		m_Report.Triangles = static_cast<float>(static_cast<double>(m_Triangles) / static_cast<double>(measured));
		m_Report.PassGpuMs.clear();
		for (size_t index = 0; index < m_PassTotals.size(); ++index)
		{
			const uint32_t count = index < m_PassCounts.size() ? std::max<uint32_t>(1, m_PassCounts[index]) : 1U;
			m_Report.PassGpuMs.emplace_back(
				m_PassTotals[index].first, static_cast<float>(m_PassTotals[index].second / static_cast<double>(count)));
		}

		if (const RuntimeSession* session = context.GetSession(); session != nullptr)
		{
			m_Report.ScriptErrors = session->GetFaultedScriptCount() + Log::GetUnexpectedErrorCount(ScriptTag);
			m_Report.LuaMemoryKB = session->GetScriptMemoryBytes() / 1024;
		}
		// NOTE (M16.4): `RendererStats::GpuMemoryBytes` stays 0 until the memory
		// tracker of 06-Renderer.md section 6.15 exists (the M9.8 note in
		// RendererStats.h), so the report's field is honest rather than invented.

		std::filesystem::path path = m_Options.ReportPath;
		if (path.empty())
		{
			if (const Project* project = context.GetActiveProject(); project != nullptr)
				path = project->GetDirectory() / ".basalt" / "perf.json";
		}
		if (path.empty())
		{
			BS_CORE_ERROR_TAG("Perf", "no project is open, so there is no default place for the report");
			Application::Get().SetExitCode(1);
			Application::Get().Close();
			return;
		}

		const Result<void> written = WritePerfReport(path, m_Report);
		if (written.IsError())
		{
			BS_CORE_ERROR_TAG("Perf", "could not write {}: {}", FileSystem::ToUtf8(path), written.GetError().Message);
			std::fprintf(stderr, "error: %s\n", written.GetError().Message.c_str());
			Application::Get().SetExitCode(1);
			Application::Get().Close();
			return;
		}

		BS_CORE_INFO_TAG("Perf", "wrote {} ({} measured frames, cpu p95 {:.2f} ms, gpu mean {:.2f} ms)", FileSystem::ToUtf8(path),
			m_Report.Frames, NearestRankPercentile(m_Report.CpuFrameMs, 95.0f), Mean(m_Report.GpuFrameMs));
		Application::Get().SetExitCode(0);
		Application::Get().Close();
	}

	void BenchmarkRun::Update()
	{
		if (m_Finished) return;
		EditorContext& context = m_Layer.GetContext();

		switch (m_Phase)
		{
			case Phase::Waiting:
			{
				// The same two guards the script test run waits behind: no project yet,
				// or imports still running, and the scene the run would measure is not
				// the scene it is about to be.
				if (!context.IsProjectOpen()) return;
				if (EditorAssetManager* assets = context.GetAssetManager(); assets != nullptr && assets->HasPendingImports()) return;
				if (const Result<void> started = StartRun(); started.IsError())
				{
					BS_CORE_ERROR_TAG("Perf", "{}", started.GetError().Message);
					std::fprintf(stderr, "error: %s\n", started.GetError().Message.c_str());
					m_Finished = true;
					Application::Get().SetExitCode(1);
					Application::Get().Close();
				}
				return;
			}
			case Phase::Warmup:
				Sample();
				DrawFrame();
				if (++m_Frame < m_Options.WarmupFrames) return;
				m_Phase = Phase::Measuring;
				m_Frame = 0;
				m_Report.CpuFrameMs.clear();
				m_Report.GpuFrameMs.clear();
				// The clock is *not* restarted here: the first measured frame is the one
				// that began when the last warm-up frame did, and dropping it would report
				// `Frames` while holding one fewer sample than that.
				return;
			case Phase::Measuring:
				Sample();
				DrawFrame();
				if (++m_Frame < m_Options.Frames) return;
				m_Phase = Phase::Drain;
				m_Frame = 0;
				m_HaveLastSample = false;
				return;
			case Phase::Drain:
				// Two frames with nothing recorded, so the queries of the last measured
				// frames resolve and the last sampled GPU time is not a half-written one.
				DrawFrame();
				++m_Frame;
				if (m_Frame < DrainFrames) return;
				Finish();
				return;
		}
	}
} // namespace Basalt::Editor
