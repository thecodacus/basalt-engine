#include "EditorTooltips.h"

#include "EditorTokens.h"

#include <imgui.h>

namespace Basalt::Editor
{
	namespace
	{
		// 20-EditorUX.md section 20.6.2. A tooltip that appears the instant the cursor
		// crosses a control is a tooltip the user never asked for: sweeping across the
		// toolbar would open six of them. Dear ImGui has no delay of its own, so the one
		// function every tooltip in the editor goes through owns it.
		constexpr float ShowDelay = 0.5F;
		// A tooltip that follows the one the cursor was just on is a different question,
		// and the user is already reading, so it appears at once.
		constexpr float FollowDelay = 1.0F;

		// The item the last call was for, how long the cursor has rested on it, and when
		// the last tooltip stopped being drawn.
		ImU32 m_SinceItem = 0;
		uint32_t m_SinceFrame = UINT32_MAX;
		float m_RestedFor = 0.0F;
		float m_StoppedAt = -FollowDelay * 2.0F;
		bool m_WasDrawing = false;
	} // namespace

	void EditorTooltips::Open(const EditorTooltip& tooltip)
	{
		ImGuiIO& io = ImGui::GetIO();
		const ImU32 item = ImGui::GetItemID();
		const uint32_t frame = ImGui::GetFrameCount();

		// A gap in the frames means the cursor left the control without this function
		// being called again -- it is only called while the control is hovered -- so the
		// rest starts over and the tooltip that was up has just gone away.
		const bool consecutive = frame == m_SinceFrame + 1U;
		if (item != m_SinceItem || !consecutive)
		{
			if (m_WasDrawing) m_StoppedAt = static_cast<float>(ImGui::GetTime());
			m_SinceItem = item;
			m_RestedFor = 0.0F;
		}
		m_SinceFrame = frame;
		m_RestedFor += io.DeltaTime;

		const bool empty = tooltip.Name.empty() && tooltip.Shortcut.empty() && tooltip.Why.empty();
		const bool rested = m_RestedFor >= ShowDelay || static_cast<float>(ImGui::GetTime()) - m_StoppedAt < FollowDelay;
		m_WasDrawing = !empty && rested;
		if (!m_WasDrawing) return;

		// A tooltip is a window like any other, so it is begun and ended like one rather
		// than handed a formatted string: the three parts are three items, and items are
		// what lets the shortcut be drawn in another colour.
		ImGui::BeginTooltip();

		if (!tooltip.Name.empty())
		{
			ImGui::TextUnformatted(tooltip.Name.data(), tooltip.Name.data() + tooltip.Name.size());
		}
		if (!tooltip.Shortcut.empty())
		{
			// On the name's own line, at the spec's example's spacing: "Translate   W".
			// TextUnformatted leaves the cursor at the start of the next line, so the
			// SameLine is what gets the shortcut back onto the row the name ended on.
			ImGui::SameLine(0.0F, ImGui::GetStyle().ItemInnerSpacing.x * 2.0F);
			ImGui::TextColored(Ui::Colour(Ui::TextSecondary), "%.*s", static_cast<int>(tooltip.Shortcut.size()), tooltip.Shortcut.data());
		}
		if (!tooltip.Why.empty())
		{
			ImGui::TextColored(Ui::Colour(Ui::TextSecondary), "%.*s", static_cast<int>(tooltip.Why.size()), tooltip.Why.data());
		}

		ImGui::EndTooltip();
	}
} // namespace Basalt::Editor
