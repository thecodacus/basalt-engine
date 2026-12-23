#include "EmptyState.h"

#include <algorithm>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 20.2.2's heading step, from the size actually on the stack rather than
		// from the project setting, so the measurement matches what gets drawn.
		[[nodiscard]] float TitleFontSize()
		{
			return Ui::TypeTitle(ImGui::GetFontSize());
		}

		// The size a string takes in `fontSize`, measured with that size pushed rather
		// than scaled afterwards: a scaled measurement and a scaled draw agree only until
		// the rasteriser rounds.
		[[nodiscard]] ImVec2 TextMetrics(const std::string_view text, const float fontSize)
		{
			ImGui::PushFont(nullptr, fontSize);
			const ImVec2 size = ImGui::CalcTextSize(text.data(), text.data() + text.size());
			const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
			ImGui::PopFont();
			return ImVec2{ size.x, lineHeight };
		}

		// A button is exactly as wide as its label and the frame's own padding; this is
		// what centres it, and the same arithmetic ImGui::Button does.
		[[nodiscard]] float ButtonWidth(const std::string_view label)
		{
			const ImGuiStyle& style = ImGui::GetStyle();
			return TextMetrics(label, ImGui::GetFontSize()).x + style.FramePadding.x * 2.0F + style.FrameBorderSize * 2.0F;
		}

		// Text laid out in lines that fit `maxWidth`, each one centred when it is drawn.
		struct WrappedText
		{
			// The words of `text`, packed into lines. Owned strings rather than views: a
			// line is more than one word, and joining them needs somewhere to live.
			std::vector<std::string> Lines;
			float Width = 0.0F;
			float Height = 0.0F;
		};

		// A word wrap rather than `ImGui::TextWrapped`: the block is centred, and a wrapped
		// item is laid out from the left of whatever width it was given, so the two
		// together would leave every line hanging off the same edge. Words are never
		// broken, and a word longer than the width becomes a line of its own rather than
		// being clipped.
		//
		// The packing measures the line it is about to draw rather than the word it is
		// about to add: measuring words alone packs a line up to the first word too long
		// for it, which is a line wider than the panel.
		[[nodiscard]] WrappedText WrapText(const std::string_view text, const float maxWidth, const float fontSize)
		{
			WrappedText wrapped;

			std::vector<std::string_view> words;
			for (std::size_t start = 0, position = 0; position <= text.size(); ++position)
			{
				if (position < text.size() && text[position] != ' ') continue;
				if (position > start) words.push_back(text.substr(start, position - start));
				start = position + 1;
			}

			std::string line;
			for (const std::string_view word : words)
			{
				const std::string candidate = line.empty() ? std::string{ word } : line + " " + std::string{ word };
				if (!line.empty() && TextMetrics(candidate, fontSize).x > maxWidth)
				{
					wrapped.Lines.push_back(line);
					line = std::string{ word };
				}
				else
				{
					line = std::move(candidate);
				}
			}
			if (!line.empty()) wrapped.Lines.push_back(line);

			float lineHeight = 0.0F;
			for (const std::string& row : wrapped.Lines)
			{
				const ImVec2 metrics = TextMetrics(row, fontSize);
				wrapped.Width = std::max(wrapped.Width, metrics.x);
				lineHeight = metrics.y;
			}
			wrapped.Height = static_cast<float>(wrapped.Lines.size()) * lineHeight;
			return wrapped;
		}

		// The whole block: what the title and the message wrap to, and how much room all
		// of it and the button need. One function, because the measurement a test reads
		// and the pixels that get drawn have to be the same block.
		struct Block
		{
			WrappedText Title;
			WrappedText Line;
			float ButtonWidth = 0.0F;
			float Width = 0.0F;
			float Height = 0.0F;
		};

		// The width the title and the message get inside an area: `space.6` of margin on
		// each side, and never a negative width.
		[[nodiscard]] float TextWidthIn(const ImVec2 areaSize)
		{
			return std::max(1.0F, areaSize.x - Ui::Space6 * 2.0F);
		}

		[[nodiscard]] Block LayoutBlock(const EmptyState& state, const float textWidth)
		{
			Block block;
			block.Title = WrapText(state.Title, textWidth, TitleFontSize());
			block.Line = WrapText(state.Line, textWidth, ImGui::GetFontSize());
			block.ButtonWidth = state.Button.empty() ? 0.0F : ButtonWidth(state.Button);
			block.Width = std::max({ block.Title.Width, block.Line.Width, block.ButtonWidth });
			block.Height = Ui::IconSizeLarge + Ui::Space2 + block.Title.Height + Ui::Space1 + block.Line.Height +
				(state.Button.empty() ? 0.0F : Ui::Space3 + Ui::Space1 + ImGui::GetFrameHeight());
			return block;
		}
	} // namespace

	EmptyStateLayout MeasureEmptyState(const EmptyState& state, const ImVec2 areaSize)
	{
		const Block block = LayoutBlock(state, TextWidthIn(areaSize));
		return EmptyStateLayout{
			.TitleLines = static_cast<int>(block.Title.Lines.size()),
			.LineLines = static_cast<int>(block.Line.Lines.size()),
			.Size = ImVec2{ block.Width, block.Height }
		};
	}

	bool DrawEmptyState(const EmptyState& state, EditorIcons& icons, const ImVec2 areaTopLeft, const ImVec2 areaSize)
	{
		const Block block = LayoutBlock(state, TextWidthIn(areaSize));

		// The `space.6` of the section is the smallest margin. Horizontally the block gives
		// way first, because text that does not fit is unreadable wherever it starts;
		// vertically the margin holds.
		const float left = areaTopLeft.x + std::max(0.0F, (areaSize.x - block.Width) * 0.5F);
		const float top = areaTopLeft.y + std::max(Ui::Space6, (areaSize.y - block.Height) * 0.5F);
		const float centre = left + block.Width * 0.5F;

		icons.DrawAt(ImVec2{ centre - Ui::IconSizeLarge * 0.5F, top }, state.Icon, Ui::IconSizeLarge, Ui::Colour(Ui::TextDisabled));

		float y = top + Ui::IconSizeLarge + Ui::Space2;
		ImGui::PushFont(nullptr, TitleFontSize());
		for (const std::string& row : block.Title.Lines)
		{
			ImGui::SetCursorScreenPos(ImVec2{ centre - TextMetrics(row, TitleFontSize()).x * 0.5F, y });
			ImGui::TextUnformatted(row.data(), row.data() + row.size());
			y += ImGui::GetTextLineHeightWithSpacing();
		}
		ImGui::PopFont();

		y += Ui::Space1;
		for (const std::string& row : block.Line.Lines)
		{
			ImGui::SetCursorScreenPos(ImVec2{ centre - TextMetrics(row, ImGui::GetFontSize()).x * 0.5F, y });
			ImGui::TextColored(Ui::Colour(Ui::TextSecondary), "%.*s", static_cast<int>(row.size()), row.data());
			y += ImGui::GetTextLineHeightWithSpacing();
		}

		if (state.Button.empty()) return false;

		ImGui::SetCursorScreenPos(ImVec2{ centre - block.ButtonWidth * 0.5F, top + block.Height - ImGui::GetFrameHeight() });
		ImGui::Button(state.Button.data(), ImVec2{ block.ButtonWidth, ImGui::GetFrameHeight() });

		return ImGui::IsItemClicked();
	}
} // namespace Basalt::Editor
