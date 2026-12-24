#include "EditorIcons.h"

#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "EditorTokens.h"

#include <string>

namespace Basalt::Editor
{
	namespace
	{
		// 20-EditorUX.md section 20.3's mapping, in the order of the enum. Two of its rows
		// are not in the section's table and are recorded there: `Asset`, the icon of an
		// asset whose type the browser cannot draw, takes Lucide's plain `file`, and
		// `BrowseFolder`, the folder a picker is answering for, takes `folder-search` --
		// `folder-open` already means "this folder is open" in the content browser.
		constexpr std::string_view LucideGlyph[] = {
			"sun",                  // DirectionalLight
			"lightbulb",            // PointLight
			"flashlight",           // SpotLight
			"cloud-sun",            // SkyLight
			"video",                // Camera
			"volume-2",             // AudioSource
			"circle-dashed",        // Empty
			"shapes",               // Mesh
			"package",              // Prefab
			"circle",               // Sphere
			"rectangle-horizontal", // Plane
			"pill",                 // Capsule
			"cylinder",             // Cylinder
			"cone",                 // Cone
			"text",                 // Text
			"folder",               // Folder
			"folder-open",          // FolderOpen
			"clapperboard",         // Scene
			"file-code",            // Script
			"palette",              // Material
			"image",                // Texture
			"sunrise",              // EnvironmentMap
			"audio-lines",          // AudioClip
			"type",                 // Font
			"file",                 // Asset
			"save",                 // Save
			"undo-2",               // Undo
			"redo-2",               // Redo
			"play",                 // Play
			"pause",                // Pause
			"square",               // Stop
			"step-forward",         // Step
			"atom",                 // Simulate
			"move",                 // Translate
			"rotate-3d",            // Rotate
			"scaling",              // Scale
			"mouse-pointer-2",      // Select
			"grid-3x3",             // Grid
			// 20-EditorUX.md section 20.3's "Stats overlay" row. The "Render stats" row,
			// `chart-column`, is the panel's tab, which 20.9 draws.
			"activity",       // Chart
			"plus",           // Plus
			"search",         // Search
			"refresh-cw",     // Refresh
			"chevron-right",  // ChevronRight
			"chevron-down",   // ChevronDown
			"folder-search",  // BrowseFolder
			"trash-2",        // Trash
			"x",              // Close
			"copy",           // Duplicate
			"settings",       // Settings
			"terminal",       // Console
			"info",           // Info
			"circle-check",   // Success
			"triangle-alert", // Warning
			"circle-x",       // Error

			// Space, snapping and the view controls. Section 20.3's table names Local
			// space as the axis triad and World space as the globe, the magnet as the snap
			// toggle, the gauge as the camera speed and the three dots as the overflow.
			"axis-3d",  // Axis
			"globe",    // Globe
			"magnet",   // Magnet
			"gauge",    // Gauge
			"ellipsis", // Ellipsis
		};
		static_assert(sizeof(LucideGlyph) / sizeof(LucideGlyph[0]) == static_cast<size_t>(UiIcon::Count),
			"every UiIcon has a Lucide icon and every Lucide icon has a UiIcon");

	} // namespace

	std::string_view LucideName(const UiIcon icon)
	{
		const size_t index = static_cast<size_t>(icon);
		if (index >= static_cast<size_t>(UiIcon::Count)) return {};
		return LucideGlyph[index];
	}

	bool EditorIcons::Load(VirtualFileSystem& fileSystem)
	{
		// 20-EditorUX.md section 20.3: which character each concept is. The glyphs are the
		// font's, so there is nothing else here to read -- and nothing here that can fail
		// except a mapping that is not there, which leaves every icon undrawn rather than
		// the editor unusable.
		return m_Lucide.Load(fileSystem);
	}

	void EditorIcons::DrawAt(const ImVec2& position, const UiIcon icon, const float size, const ImVec4& tint) const
	{
		const ImWchar code = Glyph(icon);
		if (code == 0) return;

		ImGuiIO& io = ImGui::GetIO();
		// The font that really holds the icon rather than the font the caller happens to
		// have pushed: 20.3 puts every icon in one font, and a panel that pushes a second
		// weight for a heading should not lose the icons of its rows to it.
		const IconGlyph hit = LucideIcons::FindGlyph(io, code, size);
		if (hit.Glyph == nullptr) return;

		// Baked at `size` rather than drawn at the pushed font's size, because the caller
		// asks for a square of `size` and 20.3 sizes icons by `size.icon` and `size.iconLarge`
		// and not by the label's size.
		//
		// `ImFontGlyph`'s corners are offsets from the pen, so the pen goes back by them.
		// Centring the ink rather than the em is what makes a `chevron-right` and a `play`
		// look like the same set: Lucide does not give every icon the same extent inside the
		// grid, and the em's centre is not the ink's.
		const float inkWidth = hit.Glyph->X1 - hit.Glyph->X0;
		const float inkHeight = hit.Glyph->Y1 - hit.Glyph->Y0;
		const ImVec2 pen{ position.x + (size - inkWidth) * 0.5F - hit.Glyph->X0, position.y + (size - inkHeight) * 0.5F - hit.Glyph->Y0 };

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		if (drawList == nullptr) return;

		// Dear ImGui takes text, so the character is encoded here. A codepoint in the
		// Private Use Area is always three bytes of UTF-8, and every icon is one.
		char text[4] = { static_cast<char>(0xE0 | ((code >> 12) & 0x0F)), static_cast<char>(0x80 | ((code >> 6) & 0x3F)),
			static_cast<char>(0x80 | (code & 0x3F)), '\0' };
		drawList->AddText(hit.Font, size, pen, ImGui::ColorConvertFloat4ToU32(tint), text);
	}

	bool EditorIcons::Button(
		const char* id, UiIcon icon, const EditorTooltip& tooltip, float size, ButtonState state, std::string_view word) const
	{
		ImGuiStyle& style = ImGui::GetStyle();
		if (!IsReady())
		{
			// No mapping, so no glyph: the button is the word. It is a real button rather
			// than a label so the row keeps its spacing and its hit area, and it still
			// explains itself, disabled or not.
			//
			// `word` defaults to an empty view, and an empty `std::string_view` holds no
			// data at all rather than a pointer to an empty string -- Dear ImGui reads the
			// label, so the fallback has to hand it a string that exists.
			ImGui::PushID(id);
			const bool pressed = ImGui::Button(word.empty() ? "" : word.data(), ImVec2(0.0f, ButtonSize(size).y));
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) EditorTooltips::Open(tooltip);
			ImGui::PopID();
			return pressed;
		}
		ImGui::InvisibleButton(id, ButtonSize(size));
		// AllowWhenDisabled, because the toolbar's Step, Pause and gizmo buttons are
		// `BeginDisabled` exactly when the user is wondering about them, and a disabled
		// item is not hovered -- so the plain test would hide the one tooltip that has
		// the most to say. It changes nothing for an enabled button.
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		const bool active = ImGui::IsItemActive();
		const ImVec2 minimum = ImGui::GetItemRectMin();
		const ImVec2 maximum = ImGui::GetItemRectMax();

		// The frame an icon button gets from nowhere: `ImGui::Button` with an empty label
		// collapses to the frame padding, so every icon button would be a different size
		// from the next, and the hover and press colours are drawn here instead of asked
		// for from a widget that is not there.
		ImU32 frame = IM_COL32(0, 0, 0, 0);
		if (state == ButtonState::On)
			frame = ImGui::GetColorU32(ImGuiCol_Header);
		else if (active)
			frame = ImGui::GetColorU32(ImGuiCol_ButtonActive);
		else if (hovered)
			frame = ImGui::GetColorU32(ImGuiCol_ButtonHovered);
		if (frame != IM_COL32(0, 0, 0, 0))
		{
			ImGui::GetWindowDrawList()->AddRectFilled(minimum, maximum, frame, style.FrameRounding);
		}

		const ImVec4 tint = ButtonGlyphColour(state, hovered, ImGui::IsItemDisabled());
		DrawAt(
			ImVec2(minimum.x + (maximum.x - minimum.x - size) * 0.5f, minimum.y + (maximum.y - minimum.y - size) * 0.5f), icon, size, tint);

		if (hovered)
		{
			EditorTooltips::Open(tooltip);
		}
		return ImGui::IsItemClicked();
	}

	ImWchar EditorIcons::Glyph(const UiIcon icon) const
	{
		return static_cast<ImWchar>(m_Lucide.CodePoint(LucideName(icon)));
	}

	ImVec4 ButtonGlyphColour(const EditorIcons::ButtonState state, const bool hovered, const bool disabled)
	{
		// Section 20.5.1: disabled is `text.disabled`, and it is the only state that
		// outranks an "on" button's accent.
		if (disabled)
		{
			return Ui::Colour(Ui::TextDisabled);
		}
		// Section 20.5.2's three states, and section 20.5.1's rule that an idle icon is
		// `text.secondary` rather than `text.primary`: the label beside a glyph is the
		// thing to read, and a row of glyphs as bright as that text reads as a row of
		// equally loud actions.
		if (state != EditorIcons::ButtonState::Normal)
		{
			return Ui::Colour(Ui::Accent);
		}
		if (hovered)
		{
			return ImGui::GetStyleColorVec4(ImGuiCol_Text);
		}
		return Ui::Colour(Ui::TextSecondary);
	}
} // namespace Basalt::Editor
