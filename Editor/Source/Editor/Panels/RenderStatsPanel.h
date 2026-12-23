// The Render Stats panel, docs/design/10-Editor.md section 10.3.8: what
// RendererStats (06-Renderer.md section 6.15) holds, refreshed every frame, with
// the CPU frame-time graph and the smoothed per-pass GPU times the section names.
//
// The GPU times lag two frames behind, because a timer query can only be polled
// once the frame's fence has been waited on; the panel shows the values as they
// arrive rather than pretending they are current.

#pragma once

#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/RendererStats.h"
#include "EditorPanel.h"

namespace Basalt::Editor
{
	class EditorContext;
} // namespace Basalt::Editor

#include <chrono>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	class RenderStatsPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Render Stats"; }

		// Section 10.3: the stats panel starts closed.
		[[nodiscard]] bool IsOpenByDefault() const override { return false; }

		void OnImGuiRender(EditorContext& context) override;

		// Section 10.3.8's graph length.
		static constexpr int HistoryLength = 120;

	private:
		// Writes `Settings.Rendering.Quality` through one SetProjectSettingsCommand
		// (10-Editor.md section 10.3.8): the viewport applies the project's preset to its
		// renderer every frame, so this is the whole of the change -- and it is undoable.
		void CommitQuality(EditorContext& context, Basalt::FrameQuality quality) const;

		// One smoothed GPU time: the pass name, the value on screen and the raw one
		// the tooltip shows.
		struct PassTime
		{
			std::string Name;
			float Smoothed = 0.0f;
			float Raw = 0.0f;
		};

		// Section 10.3.8's alpha: the displayed value is one tenth of the new sample
		// and nine tenths of what was there.
		static constexpr float SmoothAlpha = 0.1f;

		// Folds the frame's passes into m_PassTimes, keeping the order the renderer
		// reported them in and dropping the passes that stopped running.
		void UpdatePassTimes(const std::vector<std::pair<std::string, float>>& passes);

		std::vector<float> m_CpuHistory;
		std::vector<PassTime> m_PassTimes;

		// When the panel last drew, which is how the CPU frame time is measured: the
		// panel is drawn once per frame, so the gap between two draws is the frame.
		std::chrono::steady_clock::time_point m_LastFrame{};
		bool m_HaveLastFrame = false;
	};
} // namespace Basalt::Editor
