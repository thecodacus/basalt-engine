#include "RenderStatsPanel.h"

#include "../EditorContext.h"
#include "../EditorLayer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Scene.h"
#include "ViewportPanel.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace Basalt::Editor
{
	void RenderStatsPanel::UpdatePassTimes(const std::vector<std::pair<std::string, float>>& passes)
	{
		// A pass that stopped running drops out, and a new one starts at its own
		// sample rather than at zero, so the graph does not show a ramp the renderer
		// never went through.
		for (PassTime& existing : m_PassTimes)
		{
			existing.Smoothed = 0.0f;
			existing.Raw = 0.0f;
		}

		std::vector<PassTime> updated;
		updated.reserve(passes.size());
		for (const std::pair<std::string, float>& pass : passes)
		{
			const auto known = std::find_if(
				m_PassTimes.begin(), m_PassTimes.end(), [&pass](const PassTime& existing) { return existing.Name == pass.first; });

			PassTime entry;
			entry.Name = pass.first;
			entry.Raw = pass.second;
			if (known != m_PassTimes.end())
			{
				entry.Smoothed = SmoothAlpha * pass.second + (1.0f - SmoothAlpha) * known->Smoothed;
			}
			else
			{
				entry.Smoothed = pass.second;
			}
			updated.push_back(std::move(entry));
		}
		m_PassTimes = std::move(updated);
	}

	void RenderStatsPanel::OnImGuiRender(EditorContext& context)
	{
		ImGui::Begin("Render Stats");

		// The CPU frame time is the gap between two draws of this panel.
		const auto now = std::chrono::steady_clock::now();
		float cpuMs = 0.0f;
		if (m_HaveLastFrame)
		{
			cpuMs = std::chrono::duration<float, std::milli>(now - m_LastFrame).count();
		}
		m_LastFrame = now;
		m_HaveLastFrame = true;

		m_CpuHistory.push_back(cpuMs);
		while (m_CpuHistory.size() > static_cast<size_t>(HistoryLength))
			m_CpuHistory.erase(m_CpuHistory.begin());

		const ViewportPanel* viewport = Layer != nullptr ? Layer->GetViewportPanel() : nullptr;
		const SceneRenderer* renderer = viewport != nullptr ? viewport->GetSceneRenderer() : nullptr;
		if (renderer == nullptr)
		{
			ImGui::TextDisabled("The viewport has not drawn a frame yet");
			ImGui::End();
			return;
		}

		const RendererStats& stats = renderer->GetStats();
		UpdatePassTimes(stats.PassGpuMs);

		ImGui::Text("CPU frame: %.2f ms", cpuMs);
		const ImVec2 graphSize(ImGui::GetContentRegionAvail().x, 48.0f);
		if (!m_CpuHistory.empty())
		{
			ImGui::PlotLines("##cpu", m_CpuHistory.data(), static_cast<int>(m_CpuHistory.size()), 0, nullptr, 0.0f, FLT_MAX, graphSize);
		}

		ImGui::Separator();
		ImGui::Text("GPU frame: %.2f ms (smoothed)", stats.GpuFrameMs);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("sum of the passes below");

		for (const PassTime& pass : m_PassTimes)
		{
			ImGui::Text("%-22s %6.3f ms", pass.Name.c_str(), pass.Smoothed);
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("last sample: %.3f ms (two frames ago)", pass.Raw);
			}
		}
		if (m_PassTimes.empty()) ImGui::TextDisabled("no GPU timing on this device");

		ImGui::Separator();
		struct Count
		{
			const char* Label;
			uint64_t Value;
		};
		const Count counts[] = {
			{ "Draw calls",        stats.DrawCalls        },
			{ "Opaque draw calls", stats.OpaqueDrawCalls  },
			{ "Instances",         stats.Instances        },
			{ "Triangles",         stats.Triangles        },
			{ "Visible submeshes", stats.VisibleSubmeshes },
			{ "Culled submeshes",  stats.CulledSubmeshes  },
			{ "Culled objects",    stats.CulledObjects    },
			{ "Lights",            stats.Lights           },
			{ "Shadow views",      stats.ShadowViews      },
		};
		if (ImGui::BeginTable("##counts", 2, ImGuiTableFlags_SizingFixedFit))
		{
			ImGui::TableSetupColumn("what");
			ImGui::TableSetupColumn("how many");
			ImGui::TableHeadersRow();
			for (const Count& count : counts)
			{
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(count.Label);
				ImGui::TableSetColumnIndex(1);
				char buffer[32] = {};
				std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(count.Value));
				ImGui::TextUnformatted(buffer);
			}
			ImGui::EndTable();
		}

		ImGui::Separator();
		// Section 10.3.8 labels it "estimated": it is the tracker's estimate, not a
		// driver's report.
		ImGui::Text("GPU memory: %.1f MB (estimated)", static_cast<double>(stats.GpuMemoryBytes) / (1024.0 * 1024.0));
		ImGui::Text("Exposure: %.3f", stats.Exposure);
		if (stats.OverflowingClusters > 0)
		{
			ImGui::TextColored(ImVec4{ 1.0f, 0.7f, 0.25f, 1.0f }, "%u clusters exceeded 128 lights", stats.OverflowingClusters);
		}

		const Scene* scene = context.GetEditScene();
		ImGui::Text("Entities: %u", scene != nullptr ? scene->GetEntityCount() : 0u);

		// NOTE (M9.8): the physics body count and the Lua heap belong to the physics
		// and scripting integration, which report no counts yet, and the Quality combo
		// edits Settings.Rendering.Quality, which the project settings panel of
		// section 10.3.7 owns.
		ImGui::End();
	}
} // namespace Basalt::Editor
