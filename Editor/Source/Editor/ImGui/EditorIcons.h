#pragma once

#include "Basalt/Core/Base.h"
#include "EditorTooltips.h"
#include "LucideIcons.h"

#include <imgui.h>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <string_view>

namespace Basalt
{
	class VirtualFileSystem;
}

namespace Basalt::Editor
{
	class ImGuiRendererNvrhi;
}

namespace Basalt::Editor
{
	// Every glyph the editor's own chrome draws: the hierarchy's rows, the content
	// browser's items and the toolbar's buttons of 10-Editor.md section 10.3. They are one
	// enum because they are one atlas -- a panel that drew an icon it had to load on its
	// own would load it a second time.
	//
	// The enum names match the files of `Editor/Resources/Icons/`, which
	// `Tools/generate_editor_icons.py` writes; those are the viewport billboards of
	// 06-Renderer.md section 6.12.4, which 20-EditorUX.md section 20.3 keeps as textures
	// because the renderer draws them and ImGui cannot. The chrome draws the same concepts
	// as Lucide glyphs instead, through LucideName().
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
		// Chrome.
		Play,
		Pause,
		Stop,
		Step,
		Translate,
		Rotate,
		Scale,
		Grid,
		Chart,
		Plus,
		Search,
		Refresh,
		ChevronRight,
		ChevronDown,
		BrowseFolder,
		Save,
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

		Count
	};

	// The Lucide icon 20-EditorUX.md section 20.3 gives each of these concepts, by the
	// name the pinned release uses. The name is a key of
	// Editor/Resources/Fonts/LucideCodepoints.json rather than a codepoint of its own, so
	// a concept Lucide has no icon for is a lookup that fails and not a wrong picture.
	[[nodiscard]] std::string_view LucideName(UiIcon icon);

	// The glyph atlas of the editor's chrome.
	//
	// One texture holds every glyph at 32 x 32, the size the viewport icons are drawn at,
	// and a panel scales it down to the size of its row. The ImGui backend's sampler is
	// linear and clamped (10-Editor.md section 10.1.5), so the downscale filters instead
	// of aliasing, and the UVs are inset by half a texel so a glyph never samples its
	// neighbour's edge.
	//
	// Loading is all-or-nothing per glyph and never fatal: a chrome that cannot read its
	// icons still draws its buttons, because an editor with no words is worse than an
	// editor without pictures.
	class EditorIcons
	{
	public:
		EditorIcons() = default;
		~EditorIcons();

		EditorIcons(const EditorIcons&) = delete;
		EditorIcons& operator=(const EditorIcons&) = delete;
		EditorIcons(EditorIcons&&) = delete;
		EditorIcons& operator=(EditorIcons&&) = delete;

		// Reads every glyph through `fileSystem` and puts them in one texture on `device`.
		// `renderer` is the ImGui backend, which is what turns an engine texture into an
		// `ImTextureID`; without one nothing can be drawn. False when the atlas could not
		// be built at all (no device, no file system, a texture the GPU refused); the
		// individual glyphs that failed to load are warned about once each and simply draw
		// nothing.
		bool Load(nvrhi::IDevice* device, VirtualFileSystem& fileSystem, ImGuiRendererNvrhi* renderer);
		void Shutdown();

		[[nodiscard]] bool IsReady() const { return static_cast<bool>(m_Atlas); }
		[[nodiscard]] uint32_t GetLoadedCount() const { return m_Loaded; }

		// Draws one glyph with its top-left at `position`, `size` pixels square, tinted.
		// Does nothing when the atlas is missing, so a caller never has to check.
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
		bool Button(
			const char* id, UiIcon icon, const EditorTooltip& tooltip, float size = 20.0f, ButtonState state = ButtonState::Normal) const;

		// 20-EditorUX.md section 20.3: the character a concept is drawn with, from the
		// Lucide glyphs merged into Inter. 0 when the mapping could not be read, which draws
		// nothing rather than the wrong picture.
		[[nodiscard]] ImWchar Glyph(UiIcon icon) const;

	private:
		void GlyphUv(UiIcon icon, ImVec2& uvMin, ImVec2& uvMax) const;

		// The pinned name-to-codepoint mapping of 20.3, read once with the atlas.
		LucideIcons m_Lucide;

		nvrhi::TextureHandle m_Atlas;
		ImGuiRendererNvrhi* m_Renderer = nullptr;
		uint32_t m_Columns = 0;
		uint32_t m_Loaded = 0;
		// One glyph's share of the atlas, so the UV of a glyph is index arithmetic, and one
		// texel of it, which is the only unit a half-texel inset can be expressed in.
		float m_CellU = 0.0f;
		float m_CellV = 0.0f;
		float m_TexelU = 0.0f;
		float m_TexelV = 0.0f;
	};

	// The colour an icon button's glyph is drawn in, which is 20-EditorUX.md section
	// 20.5.2's three states: an idle glyph is `text.secondary`, the cursor over it raises
	// that to `text.primary`, and a button whose mode is on is the accent -- the accent is
	// what says it is on, not the fill alone.
	//
	// A function of its own rather than three lines inside Button(), because the section
	// names these three colours and a table the drawing code keeps to itself is a table
	// nobody can check.
	[[nodiscard]] ImVec4 ButtonGlyphColour(EditorIcons::ButtonState state, bool hovered);
} // namespace Basalt::Editor
