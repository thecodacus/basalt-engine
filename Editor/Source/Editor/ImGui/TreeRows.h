// The tree row of the editor's two trees: the scene hierarchy (10-Editor.md section
// 10.3.3) and the content browser's folder navigation (section 10.3.5).
//
// Both are the same widget -- a row with an arrow, a glyph, a label, an indent per level
// and the tree's own guide lines -- and both used to grow their own copy of it, with the
// two drifting apart. The layout lives here once.
//
// The rule that shapes the whole thing: **a row's tree node is submitted with an empty
// label.** ImGui draws a node's arrow and its text as one item, so a glyph cannot go
// between them by moving the cursor; giving the node no label takes the arrow, the open
// state and the hit box from it and lets the panel draw the glyph and the label where it
// wants them. `NoTreePushOnOpen` comes with it, because the indent is then this code's
// business and not ImGui's -- left to ImGui, its IndentSpacing would stack on the panel's
// own step and a tree would open at nearly twice the depth it was saved at.
//
// Main thread only.

#pragma once

#include "Basalt/Core/Base.h"

#include <imgui.h>

#include <vector>

namespace Basalt::Editor
{
	namespace TreeRows
	{
		// The row's metrics. One level of depth is one glyph column wide, which is also the
		// spacing of the guide lines.
		constexpr float IconSlotWidth = 18.0f;
		constexpr float IndentStep = 16.0f;
		constexpr float RowPadding = 4.0f;
		// The padding a node gives its arrow on each side. Narrowed from the style's own so
		// that an arrow costs a triangle's worth of width and not a button's.
		constexpr float ArrowPadX = 2.0f;
		constexpr float IconGap = 3.0f;
		// The gap an elbow leaves before the arrow it points at. A leaf has no arrow, so its
		// elbow runs the whole way to the glyph instead.
		constexpr float ArrowGap = 2.0f;

		// Where a row's three parts go.
		struct Layout
		{
			float ArrowWidth = 0.0f;
			float NodeX = 0.0f;  // the arrow
			float GlyphX = 0.0f; // the glyph, immediately in front of the label
			float LabelX = 0.0f; // the label
		};

		// The row's geometry for `depth`, given the top-left of the row.
		[[nodiscard]] Layout LayoutRow(const ImVec2& rowStart, int depth);

		// The flags of a row's tree node: an empty label, the panel's own indent, and an
		// arrow only for a node that has children.
		[[nodiscard]] ImGuiTreeNodeFlags NodeFlags(bool hasChildren, bool openByDefault);

		// The padding that narrows the node's arrow. Push it before the node and pop it
		// after.
		[[nodiscard]] ImVec2 ArrowStyle();

		// The window's item spacing, which is the gap between two rows of a tree: a row is a
		// frame height tall, so left alone its pitch would be the row and the spacing, and the
		// spacing is this function's business rather than the caller's.
		[[nodiscard]] ImVec2 RowSpacing();

		// Puts the cursor where the row's tree node goes. It is a screen position and not
		// `ImGui::SameLine`: SameLine's offset is measured from the window's origin, and a
		// panel's rows live inside a docked child window, so an offset from the row would
		// put the node a window-width to the right of the row it belongs to.
		void PlaceNode(const ImVec2& rowStart, const Layout& layout);

		// The row's label position, on ImGui's own text baseline for this line, so the label
		// sits exactly where any other text in the window would.
		[[nodiscard]] ImVec2 LabelPosition(const ImVec2& rowStart, float labelX);

		// The optical centre of a label drawn with its top at `labelTop`.
		[[nodiscard]] float TextCentreY(float labelTop);

		// The top of a glyph of `size` centred on a label's text.
		[[nodiscard]] float GlyphTop(float textCentreY, float glyphSize);

		// One row's share of the tree's guide lines.
		struct GuideRow
		{
			float NodeX = 0.0f; // where this row's own arrow starts
			float ArrowWidth = 0.0f;
			int Depth = 0;
			float Top = 0.0f;
			float Bottom = 0.0f;
			float TextCentreY = 0.0f; // where the elbow leaves the deepest rule
			float ElbowEnd = 0.0f;    // where the elbow stops: before the arrow, or at the glyph
		};

		// Records the row's share of the lines. Call once per row, in draw order -- a rule
		// can only be settled once the rows below it are known.
		void Record(
			std::vector<GuideRow>& rows, const Layout& layout, int depth, float top, float bottom, float textCentreY, float elbowEnd);

		// Draws the lines of a recorded tree.
		void DrawLines(ImDrawList* drawList, const std::vector<GuideRow>& rows);
	} // namespace TreeRows
} // namespace Basalt::Editor
