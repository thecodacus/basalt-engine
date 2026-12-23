#include "TreeRows.h"

#include "EditorTokens.h"

#include <imgui_internal.h>

namespace Basalt::Editor::TreeRows
{
	// The tree's guide lines: the panel's line colour, brightened enough to be seen at one
	// pixel wide on a dark surface, and no brighter -- a tree a person has to look for is a
	// tree that is in the way.
	const ImVec4 GuideLine = Ui::Colour(Ui::LineStrong, 0.60f);

	Layout LayoutRow(const ImVec2& rowStart, const int depth)
	{
		Layout layout;
		layout.ArrowWidth = ImGui::GetFontSize() + ArrowPadX * 2.0f;
		layout.NodeX = rowStart.x + RowPadding + static_cast<float>(depth) * IndentStep;
		layout.GlyphX = layout.NodeX + layout.ArrowWidth + IconGap;
		layout.LabelX = layout.GlyphX + IconSlotWidth + IconGap;
		return layout;
	}

	ImGuiTreeNodeFlags NodeFlags(const bool hasChildren, const bool openByDefault)
	{
		// FramePadding: an unframed node is only as tall as its text, which is a third of a
		// row shorter than every other row in the editor and leaves a tree's rows tight
		// against each other with their highlights hanging over the row below. With it the
		// node is a frame height tall -- the height `GetFrameHeight()` reports, the height a
		// button, a checkbox or a selection fill in this editor is -- and its text is centred
		// in it the way any widget's is.
		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow |
			ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_FramePadding;
		if (openByDefault) flags |= ImGuiTreeNodeFlags_DefaultOpen;
		if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
		return flags;
	}

	ImVec2 ArrowStyle()
	{
		return ImVec2(ArrowPadX, ImGui::GetStyle().FramePadding.y);
	}

	ImVec2 RowSpacing()
	{
		// The row is a frame height tall (TreeRows::NodeFlags), so the window's own item
		// spacing is the gap between two rows and nothing has to be added to it.
		const ImGuiStyle& style = ImGui::GetStyle();
		return style.ItemSpacing;
	}

	void PlaceNode(const ImVec2& rowStart, const Layout& layout)
	{
		ImGui::SetCursorScreenPos(ImVec2(layout.NodeX, rowStart.y));
	}

	ImVec2 LabelPosition(const ImVec2& rowStart, const float labelX)
	{
		// The text is centred in the row's frame, which is where a framed widget puts its own
		// text: a row is a frame height tall (TreeRows::NodeFlags), so its label sits half the
		// frame's padding from the top. Reading the window's text baseline offset instead put
		// the name at the top of the row, four pixels above the row's own centre and above the
		// glyph drawn beside it.
		const float centrePad = (ImGui::GetFrameHeight() - ImGui::GetFontSize()) * 0.5F;
		return ImVec2(labelX, rowStart.y + centrePad);
	}

	float TextCentreY(const float labelTop)
	{
		return labelTop + ImGui::GetFontSize() * 0.5f;
	}

	float GlyphTop(const float textCentreY, const float glyphSize)
	{
		return textCentreY - glyphSize * 0.5f;
	}

	void Record(std::vector<GuideRow>& rows, const Layout& layout, const int depth, const float top, const float bottom,
		const float textCentreY, const float elbowEnd)
	{
		rows.push_back({ layout.NodeX, layout.ArrowWidth, depth, top, bottom, textCentreY, elbowEnd });
	}

	void DrawLines(ImDrawList* drawList, const std::vector<GuideRow>& rows)
	{
		if (drawList == nullptr || rows.empty()) return;

		// A rule belongs to one node and runs between that node's own children, so whether a
		// rule is still needed on a row is only knowable once the rows below it are known.
		const auto hasFurtherChild = [&rows](size_t index, int level)
		{
			for (size_t below = index + 1; below < rows.size(); ++below)
			{
				if (rows[below].Depth <= level) return false;
				if (rows[below].Depth == level + 1) return true;
			}
			return false;
		};

		const ImU32 colour = ImGui::ColorConvertFloat4ToU32(GuideLine);
		for (size_t index = 0; index < rows.size(); ++index)
		{
			const GuideRow& row = rows[index];
			for (int level = 0; level < row.Depth; ++level)
			{
				const float x = row.NodeX - static_cast<float>(row.Depth - level) * IndentStep + row.ArrowWidth * 0.5f;
				const bool isChildRow = level == row.Depth - 1;
				const bool further = hasFurtherChild(index, level);
				if (isChildRow)
				{
					// The elbow that says "this row belongs to that one", and the rule down to
					// it -- the whole row when another child follows, and only as far as the
					// elbow when this is the last child.
					drawList->AddLine(ImVec2(x, row.TextCentreY), ImVec2(row.ElbowEnd, row.TextCentreY), colour, 1.0f);
					drawList->AddLine(ImVec2(x, row.Top), ImVec2(x, further ? row.Bottom : row.TextCentreY), colour, 1.0f);
				}
				else if (further)
				{
					// A row nested deeper than the rule's children: the rule passes through it
					// on its way to a child below, spanning the row *and* the spacing under it
					// so that consecutive rows read as one unbroken rule.
					drawList->AddLine(ImVec2(x, row.Top), ImVec2(x, row.Bottom), colour, 1.0f);
				}
			}
		}
	}
} // namespace Basalt::Editor::TreeRows
