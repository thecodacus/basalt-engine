#pragma once

#include "Basalt/Core/Base.h"
#include "EditorTooltips.h"
#include "LucideIcons.h"

#include <imgui.h>

#include <cstdint>
#include <string_view>

namespace Basalt
{
	class VirtualFileSystem;
}

namespace Basalt::Editor
{
	// Every glyph the editor's own chrome draws: the hierarchy's rows, the content
	// browser's items and the toolbar's buttons of 10-Editor.md section 10.3. One enum
	// because they are one set of pictures: a concept named twice would be drawn twice, in
	// two places that could disagree.
	//
	// The enum's names also match the files of `Editor/Resources/Icons/`, which
	// `Tools/generate_editor_icons.py` writes; those are the viewport billboards of
	// 06-Renderer.md section 6.12.4, which 20-EditorUX.md section 20.3 keeps as textures
	// because the renderer draws them and ImGui cannot.
	enum class UiIcon : uint8_t
	{
		// Entities.
		DirectionalLight,
		PointLight,
		SpotLight,
		SkyLight,
		Camera,
		AudioSource,
		Empty,
		Mesh,
		Prefab,
		Sphere,
		Plane,
		Capsule,
		Cylinder,
		Cone,
		Text,
		// Asset types (10-Editor.md section 10.3.5: an asset with nothing to draw shows
		// the icon of its type).
		Folder,
		FolderOpen,
		Scene,
		Script,
		Material,
		Texture,
		EnvironmentMap,
		AudioClip,
		Font,
		Asset,
		// Chrome. `Save` is the main toolbar's Save scene button of 20.4.1, which is the
		// only thing in the editor that saves.
		Save,
		Undo,
		Redo,
		Play,
		Pause,
		Stop,
		Step,
		// Section 20.4.1's Simulate toggle: the session runs but the view is the editor's
		// camera rather than the scene's.
		Simulate,
		Translate,
		Rotate,
		Scale,
		// 20-EditorUX.md section 20.3's "Select (no gizmo)" row, which the gizmo toolbar's
		// first button is: with no gizmo the viewport is in select mode.
		Select,
		Grid,
		// The Stats *overlay* button of section 20.3's table. The row "Render stats" is the
		// panel's tab and names `chart-column`; that tab is drawn by 20.9's panel work.
		Chart,
		Plus,
		Search,
		Refresh,
		ChevronRight,
		ChevronDown,
		BrowseFolder,
		Trash,
		Close,
		Duplicate,
		Settings,
		Console,
		// The status glyphs of 20-EditorUX.md section 20.7.1's toasts.
		Info,
		Success,
		Warning,
		Error,

		// Space, snapping and the view controls of section 20.8.1's viewport toolbar.
		Axis,
		Globe,
		Magnet,
		Gauge,
		Ellipsis,

		Count
	};

	// The Lucide icon 20-EditorUX.md section 20.3 gives each of these concepts, by the
	// name the pinned release uses. The name is a key of
	// Editor/Resources/Fonts/LucideCodepoints.json rather than a codepoint of its own, so
	// a concept Lucide has no icon for is a lookup that fails and not a wrong picture.
	[[nodiscard]] std::string_view LucideName(UiIcon icon);

	// The icons of the editor's chrome: 20-EditorUX.md section 20.3's Lucide glyphs, drawn
	// as text from the font ImGui has merged them into.
	//
	// They are characters, not a texture of ours. That is the whole point of the section: a
	// glyph is rasterised by ImGui's font atlas at whatever size it is asked for, so an icon
	// is sharp at every font size with no atlas to keep in step, and it can sit inside a
	// label, a menu item or a button with no widget of its own.
	//
	// Nothing here can fail at run time except a missing glyph, which draws nothing: a
	// chrome with no icons still has its words, because an editor with no words is worse
	// than an editor without pictures.
	class EditorIcons
	{
	public:
		// `fileSystem` supplies the pinned name-to-codepoint mapping of section 20.3. The
		// glyphs themselves come from the font, which is merged into Inter by
		// ImGuiLayer::LoadFonts; without that merge every icon here draws nothing.
		//
		// Returns false when the mapping could not be read.
		bool Load(VirtualFileSystem& fileSystem);

		// Whether the icons of section 20.3's mapping are available at all: false when the
		// mapping could not be read, which is the one failure that takes every icon with it.
		// A chrome can fall back on this -- a toolbar that draws words instead of glyphs
		// still says what its buttons do -- while an icon that is merely missing from the
		// font needs no fallback and draws nothing.
		[[nodiscard]] bool IsReady() const { return m_Lucide.IsLoaded(); }

		// Draws one glyph inside the square whose top-left is `position` and whose side is
		// `size`, tinted, at a scale where the font's em is `size` -- so an icon keeps the
		// stroke weight of the text beside it instead of being fitted to the box, which
		// would give every icon a different stroke. The ink is centred in the square,
		// because Lucide's icons do not all fill their grid.
		//
		// Does nothing when the concept has no glyph, so a caller never has to check.
		void DrawAt(const ImVec2& position, UiIcon icon, float size, const ImVec4& tint = ImVec4(1, 1, 1, 1)) const;

		// What a toolbar button says about itself beyond its glyph.
		enum class ButtonState : uint8_t
		{
			/// An ordinary button: the glyph in the text colour, a frame while hovered.
			Normal,
			/// The glyph in the accent colour and no frame: for the button that owns the
			/// state of the whole frame, Play.
			Accent,
			/// A button whose mode is currently on -- a selected gizmo, the Stats toggle.
			/// The frame is filled and the glyph is the accent, so the row reads as a
			/// set of switches and not as a row of equally available actions.
			On,
		};

		// An icon-only button: a square hit area, a frame while hovered or pressed, an
		// optional tooltip and the glyph centred in it. Returns true on the click.
		//
		// It is `InvisibleButton` and a drawn frame rather than `ImGui::Button` with an
		// empty label, because a button with no text collapses to the frame padding and
		// every icon button in the editor would then be a different size from the next.
		//
		// A disabled button explains itself: the hover test asks ImGui to report a hover
		// over a disabled item too, because a control that cannot be used is the one a
		// user most needs to say why (20-EditorUX.md section 20.6.2), and a greyed item
		// that is never hovered can never say anything at all.
		// `word` is what the button says when there are no glyphs to draw with: without it
		// the button is drawn as the word alone, which is what a toolbar falls back on
		// rather than a row of empty squares. Both paths return the same click, so a caller
		// never has to care which one ran.
		bool Button(const char* id, UiIcon icon, const EditorTooltip& tooltip, float size = 20.0f, ButtonState state = ButtonState::Normal,
			std::string_view word = {}) const;

		// The width and the height `Button` gives itself at `size`, which is the square plus
		// the frame padding around the glyph. A layout that has to place an icon button
		// before it draws it -- a toolbar's centred group, say -- measures through here so
		// the two cannot disagree.
		[[nodiscard]] static constexpr ImVec2 ButtonSize(float size) noexcept { return ImVec2{ size + 6.0f, size + 6.0f }; }

		// 20-EditorUX.md section 20.3: the character a concept is drawn with, from the
		// Lucide glyphs merged into Inter. 0 when the mapping could not be read, which draws
		// nothing rather than the wrong picture.
		[[nodiscard]] ImWchar Glyph(UiIcon icon) const;

	private:
		// The pinned name-to-codepoint mapping of 20.3.
		LucideIcons m_Lucide;
	};

	// The colour an icon button's glyph is drawn in, which is 20-EditorUX.md section
	// 20.5.2's three states: an idle glyph is `text.secondary`, the cursor over it raises
	// that to `text.primary`, and a button whose mode is on is the accent -- the accent is
	// what says it is on, not the fill alone.
	//
	// `disabled` is section 20.5.1's row, which outranks all three: a button that cannot be
	// pressed is `text.disabled`, whether it would otherwise be idle, hovered or on. A glyph
	// is drawn by hand rather than by a widget, so nothing greys it on its own -- without
	// this a disabled button looks exactly like an enabled one, and the toolbar's Step,
	// Pause, Undo and Redo would all read as available.
	//
	// A function of its own rather than three lines inside Button(), because the section
	// names these colours and a table the drawing code keeps to itself is a table nobody
	// can check.
	[[nodiscard]] ImVec4 ButtonGlyphColour(EditorIcons::ButtonState state, bool hovered, bool disabled = false);
} // namespace Basalt::Editor
