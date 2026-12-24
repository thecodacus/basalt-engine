#include "ToastStack.h"

#include "EditorTokens.h"

#include <imgui.h>

#include <sstream>

namespace Basalt::Editor
{
	namespace
	{
		// The section's own numbers. They live here rather than in the style because they
		// belong to toasts and not to the editor: nothing else in the editor is 320 px
		// wide, and a panel that wanted a wider toast would not be changing the window
		// rounding to get one.
		constexpr float Margin = 12.0F;
		constexpr float StripWidth = 3.0F;
		constexpr float Padding = 10.0F;
		constexpr float RowGap = 6.0F;
		constexpr float ButtonWidth = 64.0F;
		constexpr float CloseWidth = 20.0F;

		// A greedy word wrap, because a toast's title and detail are set at a fixed width
		// and a line that runs off the right edge is a line nobody can read. Splitting on
		// spaces only is UTF-8 safe: a space is never a byte inside a multi-byte character.
		std::vector<std::string> WrapText(const std::string& text, float maxWidth)
		{
			std::vector<std::string> lines;
			std::istringstream stream(text);
			std::string line;
			std::string word;
			while (stream >> word)
			{
				const std::string candidate = line.empty() ? word : line + " " + word;
				if (!line.empty() && ImGui::CalcTextSize(candidate.c_str()).x > maxWidth)
				{
					lines.push_back(line);
					line = word;
				}
				else
				{
					line = candidate;
				}
			}
			if (!line.empty()) lines.push_back(line);
			if (lines.empty()) lines.push_back(std::string{});
			return lines;
		}
	} // namespace

	float ToastLifetime(ToastKind kind) noexcept
	{
		switch (kind)
		{
			case ToastKind::Info:
			case ToastKind::Success:
				return 4.0F;
			case ToastKind::Warning:
				return 8.0F;
			case ToastKind::Error:
				return 0.0F;
		}
		return 0.0F;
	}

	UiIcon ToastIcon(ToastKind kind) noexcept
	{
		switch (kind)
		{
			case ToastKind::Info:
				return UiIcon::Info;
			case ToastKind::Success:
				return UiIcon::Success;
			case ToastKind::Warning:
				return UiIcon::Warning;
			case ToastKind::Error:
				return UiIcon::Error;
		}
		return UiIcon::Info;
	}

	uint32_t ToastColour(ToastKind kind) noexcept
	{
		switch (kind)
		{
			case ToastKind::Info:
				return Ui::StatusInfo;
			case ToastKind::Success:
				return Ui::StatusSuccess;
			case ToastKind::Warning:
				return Ui::StatusWarning;
			case ToastKind::Error:
				return Ui::StatusError;
		}
		return Ui::StatusInfo;
	}

	std::string_view ToastKindName(ToastKind kind) noexcept
	{
		switch (kind)
		{
			case ToastKind::Info:
				return "Info";
			case ToastKind::Success:
				return "Success";
			case ToastKind::Warning:
				return "Warning";
			case ToastKind::Error:
				return "Error";
		}
		return "Info";
	}

	void ToastStack::Show(Toast toast)
	{
		if (toast.Title.empty()) return;

		// Section 20.7.1: a repeat refreshes the toast that is already up and says how many
		// times it has happened, rather than stacking a second copy of the same news.
		if (!toast.Id.empty())
		{
			for (Live& live : m_Toasts)
			{
				if (live.Message.Id != toast.Id) continue;
				const std::string id = toast.Id;
				live.Age = 0.0F;
				++live.Count;
				live.Message = std::move(toast);
				live.Message.Id = id;
				return;
			}
		}

		m_Toasts.push_back(Live{ std::move(toast), 0.0F, 1, false, ImVec2{}, ImVec2{}, {}, {} });
		// The oldest goes first: the four that stay up are the four that happened last.
		while (static_cast<int>(m_Toasts.size()) > MaxVisible)
		{
			m_Toasts.erase(m_Toasts.begin());
		}
	}

	void ToastStack::Update(float deltaTime)
	{
		for (size_t index = 0; index < m_Toasts.size();)
		{
			Live& live = m_Toasts[index];
			const float lifetime = ToastLifetime(live.Message.Kind);
			// Hovering a toast pauses its timer, because a toast with an action on it is
			// being read rather than glanced at.
			if (!live.Hovered) live.Age += deltaTime;
			const bool expired = lifetime > 0.0F && live.Age >= lifetime;
			if (expired)
			{
				m_Toasts.erase(m_Toasts.begin() + static_cast<ptrdiff_t>(index));
				continue;
			}
			++index;
		}
	}

	void ToastStack::Draw(float bottomInset, const EditorIcons* icons)
	{
		if (m_Toasts.empty()) return;

		ImGuiViewport* viewport = ImGui::GetMainViewport();
		const ImGuiStyle& style = ImGui::GetStyle();
		const float bodyLine = style.FontSizeBase;
		const float smallLine = Ui::TypeSmall(style.FontSizeBase);
		// The buttons reserve their own room on the right, so a title is measured against
		// the width it can actually use rather than running under a button.
		const float buttonRoom = ButtonWidth + Ui::Space1 + CloseWidth;
		const float textWidth = Width - Padding * 2.0F - Ui::IconSize - Ui::Space2 - buttonRoom;

		// The stack is measured before it is drawn: the corner is fixed, so every toast's
		// position depends on the heights of all of them.
		struct Layout
		{
			ImVec2 Position;
			float Height = 0.0F;
			std::vector<std::string> Title;
			std::vector<std::string> Detail;
		};

		std::vector<Layout> layouts;
		layouts.reserve(m_Toasts.size());

		float bottom = viewport->Pos.y + viewport->Size.y - bottomInset - Margin;
		const float right = viewport->Pos.x + viewport->Size.x - Margin;
		// Measured newest first: the newest is the one nearest the corner, and the oldest
		// is the one that goes when the stack is full.
		for (size_t index = m_Toasts.size(); index > 0; --index)
		{
			const Live& live = m_Toasts[index - 1];
			Layout layout;
			layout.Title = WrapText(live.Message.Title, textWidth);
			if (!live.Message.Detail.empty()) layout.Detail = WrapText(live.Message.Detail, textWidth);
			layout.Height = Padding * 2.0F + static_cast<float>(layout.Title.size()) * bodyLine;
			if (!layout.Detail.empty())
			{
				layout.Height += RowGap + static_cast<float>(layout.Detail.size()) * smallLine;
			}
			bottom -= layout.Height;
			layout.Position = ImVec2(right - Width, bottom);
			layouts.push_back(std::move(layout));
			bottom -= RowGap;
		}

		// Drawn oldest first so the newest ends up on top of the pile.
		for (size_t index = 0; index < m_Toasts.size(); ++index)
		{
			Live& live = m_Toasts[index];
			const Layout& layout = layouts[m_Toasts.size() - 1 - index];
			const Toast& toast = live.Message;
			const uint32_t colour = ToastColour(toast.Kind);

			ImGui::SetNextWindowPos(layout.Position);
			ImGui::SetNextWindowSize(ImVec2(Width, layout.Height));
			ImGui::PushStyleColor(ImGuiCol_WindowBg, Ui::Colour(Ui::BgRaised));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Padding, Padding));
			ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(Ui::Space2, RowGap));
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Ui::Space2, 2.0F));
			ImGui::Begin(("##Toast" + std::to_string(index)).c_str(), nullptr,
				ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
					ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);

			// The strip is the first thing the corner reads -- three pixels of the status
			// colour down the left edge -- so it is drawn rather than laid out.
			const ImVec2 origin = ImGui::GetWindowPos();
			ImGui::GetWindowDrawList()->AddRectFilled(
				origin, ImVec2(origin.x + StripWidth, origin.y + layout.Height), Ui::ColourU32(colour));

			const ImVec2 rowTop = ImGui::GetCursorScreenPos();
			ImGui::SetCursorScreenPos(ImVec2(rowTop.x, rowTop.y + (bodyLine - Ui::IconSize) * 0.5F));
			if (icons != nullptr)
			{
				icons->DrawAt(rowTop, ToastIcon(toast.Kind), Ui::IconSize, Ui::Colour(colour));
			}
			ImGui::SetCursorScreenPos(ImVec2(rowTop.x + Ui::IconSize + Ui::Space2, rowTop.y));
			ImGui::PushTextWrapPos(rowTop.x + textWidth);
			ImGui::TextUnformatted(toast.Title.c_str());
			ImGui::PopTextWrapPos();

			// The buttons own the right of the first row: the action, then the cross, each
			// pinned to the content's right edge rather than laid out after the last one,
			// so a long title can never push one of them off the toast.
			float rightEdge = rowTop.x + Width - Padding * 2.0F;
			ToastRect closeRect;
			ToastRect actionRect;
			if (!toast.Action.empty())
			{
				const float actionWidth = ImGui::CalcTextSize(toast.Action.c_str()).x + style.FramePadding.x * 2.0F;
				ImGui::SetCursorScreenPos(ImVec2(rightEdge - actionWidth, rowTop.y));
				const bool pressed = ImGui::SmallButton(toast.Action.c_str());
				actionRect = ToastRect{ ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				if (pressed)
				{
					ImGui::End();
					ImGui::PopStyleVar(3);
					ImGui::PopStyleColor();
					const std::function<void()> action = toast.OnAction;
					Remove(index);
					// The stack moved under the toasts above this one, so the rest of the
					// frame is left to the next: a toast that jumps halfway through a
					// frame is worse than one that arrives a frame later.
					if (action) action();
					break;
				}
				rightEdge = actionRect.Min.x - Ui::Space1;
			}
			{
				// The cross is a character rather than an icon: it is one glyph, it needs
				// no atlas, and it reads as "close" everywhere.
				constexpr char kCross[] = "\xC3\x97";
				const float closeWidth = ImGui::CalcTextSize(kCross).x + style.FramePadding.x * 2.0F;
				ImGui::SetCursorScreenPos(ImVec2(rightEdge - closeWidth, rowTop.y));
				const bool pressed = ImGui::SmallButton(kCross);
				closeRect = ToastRect{ ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				if (pressed)
				{
					ImGui::End();
					ImGui::PopStyleVar(3);
					ImGui::PopStyleColor();
					Remove(index);
					break;
				}
			}
			live.CloseRect = closeRect;
			live.ActionRect = actionRect;

			if (!layout.Detail.empty())
			{
				ImGui::PushFont(nullptr, Ui::TypeSmall(style.FontSizeBase));
				for (const std::string& line : layout.Detail)
				{
					ImGui::TextColored(Ui::Colour(Ui::TextSecondary), "%s", line.c_str());
				}
				ImGui::PopFont();
			}

			live.Position = layout.Position;
			live.Size = ImVec2(Width, layout.Height);
			live.Hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
			ImGui::End();
			ImGui::PopStyleVar(3);
			ImGui::PopStyleColor();
		}
	}

	std::vector<ToastStack::Entry> ToastStack::Entries() const
	{
		std::vector<Entry> entries;
		entries.reserve(m_Toasts.size());
		for (const Live& live : m_Toasts)
		{
			entries.push_back(Entry{ live.Message.Id, live.Message.Kind, live.Message.Title, live.Count, live.Age, live.Hovered,
				live.Position, live.Size, live.CloseRect, live.ActionRect });
		}
		return entries;
	}
} // namespace Basalt::Editor
