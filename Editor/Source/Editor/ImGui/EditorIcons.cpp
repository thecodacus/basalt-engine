#include "EditorIcons.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "EditorTokens.h"
#include "ImGuiRendererNvrhi.h"

#include <imgui_internal.h>
#include <stb_image.h>

#include <cstring>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// The size of one glyph in the atlas, and the size the generator draws at.
		constexpr int GlyphSize = 32;
		// Eight glyphs to a row: the atlas is 256 pixels wide, which is the widest power
		// of two a 46-glyph set needs at 32 pixels and keeps a row inside one cache line
		// of texels.
		constexpr uint32_t GlyphColumns = 8;
		constexpr std::string_view IconDirectory = "engine://Resources/Editor/Icons/";

		// The file of one glyph. The order here is the order of `UiIcon`, and the table is
		// what keeps the two in step: the static_assert below fails the build the day one
		// of them is added without the other, which is better than a glyph that quietly
		// draws its neighbour.
		constexpr std::string_view GlyphFile[] = {
			"DirectionalLight",
			"PointLight",
			"SpotLight",
			"SkyLight",
			"Camera",
			"AudioSource",
			"Empty",
			"Mesh",
			"Prefab",
			"Sphere",
			"Plane",
			"Capsule",
			"Cylinder",
			"Cone",
			"Text",
			"Folder",
			"FolderOpen",
			"Scene",
			"Script",
			"Material",
			"Texture",
			"EnvironmentMap",
			"AudioClip",
			"Font",
			"Asset",
			"Play",
			"Pause",
			"Stop",
			"Step",
			"Translate",
			"Rotate",
			"Scale",
			"Grid",
			"Chart",
			"Plus",
			"Search",
			"Refresh",
			"ChevronRight",
			"ChevronDown",
			"BrowseFolder",
			"Save",
			"Trash",
			"Close",
			"Duplicate",
			"Settings",
			"Console",
			"Info",
			"Success",
			"Warning",
			"Error",
		};
		static_assert(sizeof(GlyphFile) / sizeof(GlyphFile[0]) == static_cast<size_t>(UiIcon::Count),
			"every UiIcon has a file and every file has a UiIcon");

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
			"play",                 // Play
			"pause",                // Pause
			"square",               // Stop
			"step-forward",         // Step
			"move",                 // Translate
			"rotate-3d",            // Rotate
			"scaling",              // Scale
			"grid-3x3",             // Grid
			"chart-column",         // Chart
			"plus",                 // Plus
			"search",               // Search
			"refresh-cw",           // Refresh
			"chevron-right",        // ChevronRight
			"chevron-down",         // ChevronDown
			"folder-search",        // BrowseFolder
			"save",                 // Save
			"trash-2",              // Trash
			"x",                    // Close
			"copy",                 // Duplicate
			"settings",             // Settings
			"terminal",             // Console
			"info",                 // Info
			"circle-check",         // Success
			"triangle-alert",       // Warning
			"circle-x",             // Error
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

	EditorIcons::~EditorIcons()
	{
		Shutdown();
	}

	bool EditorIcons::Load(nvrhi::IDevice* device, VirtualFileSystem& fileSystem, ImGuiRendererNvrhi* renderer)
	{
		Shutdown();
		// 20-EditorUX.md section 20.3: which character each concept is, independent of the
		// atlas. Read first so a chrome with no device still knows its icons' names.
		m_Lucide.Load(fileSystem);
		m_Renderer = renderer;
		if (device == nullptr)
		{
			return false;
		}

		constexpr size_t glyphCount = static_cast<size_t>(UiIcon::Count);
		const uint32_t rows = static_cast<uint32_t>((glyphCount + GlyphColumns - 1) / GlyphColumns);
		const uint32_t width = GlyphColumns * GlyphSize;
		const uint32_t height = rows * GlyphSize;

		// The glyphs are white on transparent and the tint arrives at draw time, so the
		// atlas starts empty and every file that loads writes its own cell.
		std::vector<uint8_t> atlas(static_cast<size_t>(width) * height * 4, 0);

		for (size_t index = 0; index < glyphCount; ++index)
		{
			const std::string path = std::string(IconDirectory) + std::string(GlyphFile[index]) + ".png";
			const Result<std::vector<uint8_t>> bytes = fileSystem.ReadBytes(path);
			if (bytes.IsError())
			{
				BS_CORE_WARN_TAG("Editor", "the editor icon {} could not be read: {}", path, bytes.GetError().Message);
				continue;
			}
			const std::vector<uint8_t>& file = bytes.GetValue();

			int fileWidth = 0;
			int fileHeight = 0;
			int channels = 0;
			stbi_uc* decoded = stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &fileWidth, &fileHeight, &channels, 4);
			if (decoded == nullptr)
			{
				BS_CORE_WARN_TAG("Editor", "the editor icon {} could not be decoded", path);
				continue;
			}

			const uint32_t column = static_cast<uint32_t>(index) % GlyphColumns;
			const uint32_t row = static_cast<uint32_t>(index) / GlyphColumns;
			for (int y = 0; y < fileHeight && static_cast<uint32_t>(y) < static_cast<uint32_t>(GlyphSize); ++y)
			{
				for (int x = 0; x < fileWidth && static_cast<uint32_t>(x) < static_cast<uint32_t>(GlyphSize); ++x)
				{
					const size_t source = (static_cast<size_t>(y) * static_cast<size_t>(fileWidth) + static_cast<size_t>(x)) * 4;
					const size_t destination = ((static_cast<size_t>(row) * GlyphSize + static_cast<size_t>(y)) * width +
												   static_cast<size_t>(column) * GlyphSize + static_cast<size_t>(x)) *
						4;
					std::memcpy(&atlas[destination], &decoded[source], 4);
				}
			}
			stbi_image_free(decoded);
			++m_Loaded;
		}

		if (m_Loaded == 0)
		{
			BS_CORE_ERROR_TAG("Editor", "not one editor icon could be loaded; the chrome draws without glyphs");
			return false;
		}

		nvrhi::TextureDesc description;
		description.width = width;
		description.height = height;
		// RGBA8 and not sRGB, because the textures ImGui draws beside these are RGBA8
		// (section 10.1.5) and a glyph that decoded differently from a thumbnail would not
		// match the picture next to it.
		description.format = nvrhi::Format::RGBA8_UNORM;
		description.isShaderResource = true;
		description.debugName = "EditorIcons";
		description.keepInitialState = true;
		description.initialState = nvrhi::ResourceStates::ShaderResource;
		m_Atlas = device->createTexture(description);
		if (!m_Atlas)
		{
			BS_CORE_ERROR_TAG("Editor", "the GPU refused the editor icon atlas");
			return false;
		}

		// The same schedule as the viewport's icon pass of 06-Renderer.md section 6.12.4:
		// the pixels go in through a command list of their own, submitted here, because
		// this runs once at start-up and not inside a frame whose command list is open.
		const nvrhi::TextureSubresourceSet entire(0, 1, 0, 1);
		nvrhi::CommandListHandle upload = device->createCommandList();
		upload->open();
		upload->beginTrackingTextureState(m_Atlas, entire, nvrhi::ResourceStates::Common);
		upload->writeTexture(m_Atlas, 0, 0, atlas.data(), static_cast<size_t>(width) * 4u);
		upload->setTextureState(m_Atlas, entire, nvrhi::ResourceStates::ShaderResource);
		upload->close();
		device->executeCommandList(upload);

		m_Columns = GlyphColumns;
		m_CellU = static_cast<float>(GlyphSize) / static_cast<float>(width);
		m_CellV = static_cast<float>(GlyphSize) / static_cast<float>(height);
		m_TexelU = 1.0f / static_cast<float>(width);
		m_TexelV = 1.0f / static_cast<float>(height);
		return true;
	}

	void EditorIcons::Shutdown()
	{
		m_Atlas = nullptr;
		m_Renderer = nullptr;
		m_Loaded = 0;
		m_Columns = 0;
		m_CellU = 0.0f;
		m_CellV = 0.0f;
		m_TexelU = 0.0f;
		m_TexelV = 0.0f;
	}

	void EditorIcons::GlyphUv(UiIcon icon, ImVec2& uvMin, ImVec2& uvMax) const
	{
		// Half a texel inside every edge, so a linear tap at the border of one glyph does
		// not reach the glyph beside it in the atlas. Half a *cell* would be a different
		// thing entirely: it would collapse the rectangle to a point and every glyph would
		// draw as one solid square of its tint.
		const float insetU = m_TexelU * 0.5f;
		const float insetV = m_TexelV * 0.5f;
		const uint32_t index = static_cast<uint32_t>(icon);
		// The row of the atlas is an integer division; keeping it one and converting after
		// is what makes the arithmetic exact rather than a float rounding of a quotient.
		const uint32_t atlasRow = index / m_Columns;
		const float left = static_cast<float>(index % m_Columns) * m_CellU;
		const float top = static_cast<float>(atlasRow) * m_CellV;
		uvMin = ImVec2(left + insetU, top + insetV);
		uvMax = ImVec2(left + m_CellU - insetU, top + m_CellV - insetV);
	}

	void EditorIcons::DrawAt(const ImVec2& position, UiIcon icon, float size, const ImVec4& tint) const
	{
		if (!m_Atlas || m_Columns == 0)
		{
			return;
		}
		ImGuiWindow* window = ImGui::GetCurrentWindowRead();
		if (window == nullptr || window->DrawList == nullptr || m_Renderer == nullptr)
		{
			return;
		}
		// The backend, not the texture, is what an ImGui draw command may name: it builds
		// the binding set and keeps an entry alive for the frames the atlas is used, and a
		// draw command naming a raw pointer trips its assertion. Asking every frame is what
		// keeps the entry alive; the atlas ages out three frames after the last one that
		// drew a glyph.
		const ImTextureID id = m_Renderer->GetTextureID(m_Atlas.Get());
		if (id == static_cast<ImTextureID>(0))
		{
			return;
		}
		ImVec2 uvMin{};
		ImVec2 uvMax{};
		GlyphUv(icon, uvMin, uvMax);
		window->DrawList->AddImage(
			id, position, ImVec2(position.x + size, position.y + size), uvMin, uvMax, ImGui::ColorConvertFloat4ToU32(tint));
	}

	bool EditorIcons::Button(const char* id, UiIcon icon, const EditorTooltip& tooltip, float size, ButtonState state) const
	{
		ImGuiStyle& style = ImGui::GetStyle();
		ImGui::InvisibleButton(id, ImVec2(size + 6.0f, size + 6.0f));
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

		const ImVec4 tint = ButtonGlyphColour(state, hovered);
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

	ImVec4 ButtonGlyphColour(const EditorIcons::ButtonState state, const bool hovered)
	{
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
