// ContentBrowserPanel, docs/design/10-Editor.md section 10.3.5.

#include "ContentBrowserPanel.h"

#include "../AssetPipeline/AssetMetaFile.h"
#include "../AssetPipeline/EditorAssetManager.h"
#include "../AssetPipeline/ThumbnailCache.h"
#include "../EditorContext.h"
#include "../EditorLayer.h"
#include "../ExternalEditor.h"
#include "../ImGui/EditorTokens.h"
#include "../ImGui/ImGuiLayer.h"
#include "../ImGui/ImGuiRendererNvrhi.h"
#include "../ImGui/TreeRows.h"
#include "../ResultWarnings.h"
#include "../SceneTemplate.h"
#include "../ScriptTemplates.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Events/WindowEvents.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/PrefabSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <imgui.h>
// imgui_stdlib.h declares the std::string overloads of InputText and needs
// imgui.h first; clang-format keeps the two together by putting it here.
#include "misc/cpp/imgui_stdlib.h"

#include <algorithm>
#include <cctype>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.3.5: the thumbnail size slider runs 48 to 256 pixels and starts
		// at 96.
		constexpr float MinThumbnailSize = 48.0f;
		constexpr float MaxThumbnailSize = 256.0f;

		// The gap between two cells and the height of the name under a thumbnail.
		constexpr float CellSpacing = 8.0f;
		constexpr float LabelHeight = 18.0f;

		// The drag payload a folder accepts (section 10.3.5: "drag items onto a folder
		// to move them"). The payload is the source's path, NUL-terminated.
		constexpr const char* DragPayloadType = "basalt.contentbrowser.item";

		// Section 4.1: these never show up, whatever their extension.
		bool IsHiddenEntry(const std::string& name)
		{
			return name.starts_with('.') || name.ends_with(".meta") || name.ends_with(".tmp");
		}

		std::string Lower(std::string_view text)
		{
			std::string lowered(text);
			std::transform(lowered.begin(), lowered.end(), lowered.begin(),
				[](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return lowered;
		}

		// Section 10.3.5: folders first, then by name, case-insensitive.
		bool ItemOrderLess(const ContentBrowserPanel::Item& left, const ContentBrowserPanel::Item& right)
		{
			if (left.IsDirectory != right.IsDirectory) return left.IsDirectory;
			const std::string leftName = Lower(left.Name);
			const std::string rightName = Lower(right.Name);
			if (leftName != rightName) return leftName < rightName;
			return left.Name < right.Name;
		}

		// A path relative to the assets directory, the form the registry and the asset
		// logs use.
		// The registry entry of a grid item, or null for a file the project does not
		// know. A folder never has one.
		const Basalt::AssetMetadata* MetadataOf(const EditorContext& context, const ContentBrowserPanel::Item& item)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (assets == nullptr || item.IsDirectory || item.Handle == Basalt::AssetHandle(0)) return nullptr;
			return assets->GetMetadata(item.Handle);
		}

		// The ImTextureID of an engine texture, or 0 -- which ImGui reads as "not
		// uploaded" -- when there is no backend to ask.
		ImTextureID TextureIdOf(const EditorContext& context, nvrhi::ITexture* texture)
		{
			ImGuiLayer* layer = context.GetImGuiLayer();
			if (layer == nullptr || texture == nullptr) return static_cast<ImTextureID>(0);
			ImGuiRendererNvrhi* renderer = layer->GetRenderer();
			if (renderer == nullptr) return static_cast<ImTextureID>(0);
			return renderer->GetTextureID(texture);
		}

		std::string AssetsRelative(const std::filesystem::path& assetsDirectory, const std::filesystem::path& path)
		{
			const std::string base = FileSystem::ToUtf8(assetsDirectory);
			std::string text = FileSystem::ToUtf8(path);
			if (text.size() > base.size() && text.starts_with(base) && text[base.size()] == '/')
			{
				return text.substr(base.size() + 1);
			}
			return text;
		}

		// The name a new item takes when the folder already holds one: "New Folder",
		// "New Folder 2", and so on. The number goes before the extension, so a second
		// "Board.lua" is "Board 2.lua" and not "Board.lua 2": the browser decides what
		// kind of file to make from the name's ending, and a name that no longer ends in
		// `.lua` would be created as the default asset type instead of a script.
		std::string UniqueName(const std::vector<ContentBrowserPanel::Item>& items, std::string_view base)
		{
			std::set<std::string> taken;
			for (const ContentBrowserPanel::Item& item : items)
				taken.insert(Lower(item.Name));

			const std::filesystem::path name(base);
			const std::string stem = FileSystem::ToUtf8(name.stem());
			const std::string extension = FileSystem::ToUtf8(name.extension());

			std::string candidate{ base };
			for (int suffix = 2; taken.contains(Lower(candidate)); ++suffix)
			{
				candidate = stem + " " + std::to_string(suffix) + extension;
			}
			return candidate;
		}

		// The glyph of one asset type: 10-Editor.md section 10.3.5 asks for "the icon of
		// its type" for an asset with nothing to draw, and the tints above are what those
		// glyphs are drawn in.
		UiIcon TypeIcon(Basalt::AssetType type)
		{
			switch (type)
			{
				case Basalt::AssetType::Scene:
					return UiIcon::Scene;
				case Basalt::AssetType::Prefab:
					return UiIcon::Prefab;
				// A model file resolves to a prefab whose contents are meshes (§4.4.4), so
				// both of them are the mesh glyph.
				case Basalt::AssetType::Model:
				case Basalt::AssetType::Mesh:
					return UiIcon::Mesh;
				case Basalt::AssetType::Material:
					return UiIcon::Material;
				case Basalt::AssetType::Texture2D:
					return UiIcon::Texture;
				case Basalt::AssetType::EnvironmentMap:
					return UiIcon::EnvironmentMap;
				case Basalt::AssetType::AudioClip:
					return UiIcon::AudioClip;
				case Basalt::AssetType::Font:
					return UiIcon::Font;
				case Basalt::AssetType::Script:
					return UiIcon::Script;
				default:
					return UiIcon::Asset;
			}
		}

		// One colour per asset type, so an icon reads at a glance. The types section
		// 10.3.5 renders -- meshes, materials, prefabs and environment maps -- draw a
		// picture of the asset instead, and these tints are what the rest and the frames
		// before a thumbnail exists fall back to.
		ImVec4 TypeTint(Basalt::AssetType type)
		{
			// The values are section 20.2.1's asset-type tokens; a tint written here would
			// be a second opinion about how the browser looks.
			switch (type)
			{
				case Basalt::AssetType::Scene:
					return Ui::Colour(Ui::TypeScene);
				case Basalt::AssetType::Prefab:
					return Ui::Colour(Ui::TypePrefab);
				case Basalt::AssetType::Model:
				case Basalt::AssetType::Mesh:
					return Ui::Colour(Ui::TypeMesh);
				case Basalt::AssetType::Material:
					return Ui::Colour(Ui::TypeMaterial);
				case Basalt::AssetType::Texture2D:
					return Ui::Colour(Ui::TypeTexture);
				case Basalt::AssetType::EnvironmentMap:
					return Ui::Colour(Ui::TypeEnvironmentMap);
				case Basalt::AssetType::AudioClip:
					return Ui::Colour(Ui::TypeAudioClip);
				case Basalt::AssetType::Font:
					return Ui::Colour(Ui::TypeFont);
				case Basalt::AssetType::Script:
					return Ui::Colour(Ui::TypeScript);
				default:
					return Ui::Colour(Ui::TypeOther);
			}
		}

		// The path a drag payload carries. ImGui copies what the source passed, so the
		// terminator is part of it.
		std::string PayloadPath(const ImGuiPayload* payload)
		{
			const auto* bytes = static_cast<const char*>(payload->Data);
			const size_t length = payload->DataSize > 0 ? payload->DataSize - 1 : 0;
			return std::string(bytes, length);
		}
	} // namespace

	void ContentBrowserPanel::NavigateTo(const std::filesystem::path& folder)
	{
		m_Folder = folder;
		m_Selection.clear();
		m_SearchText.clear();
	}

	void ContentBrowserPanel::Select(const std::filesystem::path& path)
	{
		m_Selection = path;
	}

	Result<void> ContentBrowserPanel::Rename(EditorAssetManager& assets, const std::filesystem::path& item, std::string_view newName)
	{
		if (newName.empty()) return MakeError(ErrorCode::InvalidArgument, "the new name is empty");
		if (newName.find('/') != std::string_view::npos || newName.find('\\') != std::string_view::npos)
		{
			return MakeError(ErrorCode::InvalidArgument, "'{}' holds a separator", newName);
		}

		const std::filesystem::path source = std::filesystem::absolute(item);
		const std::filesystem::path destination = source.parent_path() / FileSystem::FromUtf8(newName);
		if (source == destination) return {};

		// The file and its `.meta` move together, which is what keeps the handle
		// (04-AssetSystem.md section 4.1).
		return assets.MoveSource(source, destination);
	}

	Result<void> ContentBrowserPanel::Move(
		EditorAssetManager& assets, const std::filesystem::path& item, const std::filesystem::path& destinationFolder)
	{
		if (!FileSystem::IsDirectory(destinationFolder))
		{
			return MakeError(ErrorCode::NotFound, "'{}' is not a folder", FileSystem::ToUtf8(destinationFolder));
		}

		const std::filesystem::path source = std::filesystem::absolute(item);
		const std::filesystem::path destination = destinationFolder / source.filename();
		if (source.parent_path() == destination.parent_path()) return {};

		return assets.MoveSource(source, destination);
	}

	Result<void> ContentBrowserPanel::Delete(EditorAssetManager& assets, const std::filesystem::path& item)
	{
		// The OS trash and never a hard delete (03-CoreSystems.md section 3.14): the
		// asset manager trashes the source and its `.meta` and rescans.
		return assets.TrashSource(std::filesystem::absolute(item));
	}

	std::vector<ContentBrowserPanel::Item> ContentBrowserPanel::ListFolder(
		EditorAssetManager& assets, const std::filesystem::path& folder) const
	{
		std::vector<Item> items;
		const Result<std::vector<DirectoryEntry>> entries = FileSystem::ListDirectory(folder, false);
		if (entries.IsError()) return items;

		for (const DirectoryEntry& entry : entries.GetValue())
		{
			const std::string name = FileSystem::ToUtf8(entry.Path.filename());
			if (IsHiddenEntry(name)) continue;

			Item item;
			item.Path = entry.Path;
			item.Name = name;
			item.IsDirectory = entry.IsDirectory;
			if (!entry.IsDirectory)
			{
				item.Type = AssetMetaFile::TypeForExtension(entry.Path);
				item.Handle = assets.FindAssetByFsPath(entry.Path);
			}
			items.push_back(std::move(item));
		}

		std::sort(items.begin(), items.end(), ItemOrderLess);
		return items;
	}

	std::vector<ContentBrowserPanel::Item> ContentBrowserPanel::SearchRecursively(
		EditorAssetManager& assets, const std::filesystem::path& folder, std::string_view text) const
	{
		std::vector<Item> matches;
		const Result<std::vector<DirectoryEntry>> entries = FileSystem::ListDirectory(folder, true);
		if (entries.IsError()) return matches;

		const std::string needle = Lower(text);
		for (const DirectoryEntry& entry : entries.GetValue())
		{
			if (entry.IsDirectory) continue;
			const std::string name = FileSystem::ToUtf8(entry.Path.filename());
			if (IsHiddenEntry(name)) continue;
			if (Lower(name).find(needle) == std::string::npos) continue;

			Item item;
			item.Path = entry.Path;
			item.Name = name;
			item.Type = AssetMetaFile::TypeForExtension(entry.Path);
			item.Handle = assets.FindAssetByFsPath(entry.Path);
			matches.push_back(std::move(item));
		}

		std::sort(matches.begin(), matches.end(), ItemOrderLess);
		return matches;
	}

	void ContentBrowserPanel::OnImGuiRender(EditorContext& context)
	{
		ImGui::Begin("Content Browser");

		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr)
		{
			ImGui::TextDisabled("No project is open");
			ImGui::End();
			return;
		}

		const std::filesystem::path assetsDirectory = assets->GetAssetsDirectory();
		// The folder the user navigated to may have been renamed or deleted from
		// outside the editor; fall back to the assets directory then.
		if (!FileSystem::IsDirectory(m_Folder))
		{
			m_Folder = assetsDirectory;
		}

		// Another panel asked for one of these files to be selected (section 10.3.4's
		// "Select Asset"). The browser owns its selection, so it takes the request here
		// rather than being reached into; a stale request cannot come back later because
		// taking one clears it. The folder comes with it: a selection the grid is not
		// showing is a button that appears to have done nothing.
		if (const std::optional<std::string> requested = context.TakeRequestedAssetSelection())
		{
			const std::filesystem::path relative = FileSystem::FromUtf8(*requested);
			const std::filesystem::path folder = assetsDirectory / relative.parent_path();
			if (FileSystem::IsDirectory(folder)) m_Folder = folder;
			m_Selection = *requested;
		}

		// Section 10.3.5: at most two thumbnails are built per frame, in the order
		// they become visible, which is the order the grid draws them below.
		context.GetThumbnails().Update(*context.GetAssetManager());

		DrawToolbar(context);

		const float treeWidth = ImGui::GetContentRegionAvail().x * 0.28f;
		ImGui::BeginChild("Folders", ImVec2(treeWidth, 0.0f), true);
		DrawFolderTree(context);
		ImGui::EndChild();

		ImGui::SameLine();
		ImGui::BeginChild("Items", ImVec2(0.0f, 0.0f), false);
		const std::vector<Item> items =
			m_SearchText.empty() ? ListFolder(*assets, m_Folder) : SearchRecursively(*assets, m_Folder, m_SearchText);

		// 08-Audio.md section 8.9: the preview stops when the selection moves to another
		// asset, whichever way the selection got there.
		if (context.IsClipPreviewPlaying())
		{
			const Item* selected = nullptr;
			for (const Item& candidate : items)
			{
				if (candidate.Path == m_Selection) selected = &candidate;
			}
			const Basalt::AssetMetadata* metadata = selected != nullptr ? MetadataOf(context, *selected) : nullptr;
			if (metadata == nullptr || metadata->Path != context.GetClipPreviewPath()) context.StopClipPreview();
		}

		DrawGrid(context, items);
		ImGui::EndChild();

		ImGui::End();

		if (!m_DeleteTarget.empty()) DrawDeleteModal(context, *assets);
	}

	void ContentBrowserPanel::DrawToolbar(EditorContext& context)
	{
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return;
		const std::filesystem::path assetsDirectory = assets->GetAssetsDirectory();

		// The breadcrumb bar: one button per folder from `Assets` down. The last one is
		// plain text, because it is where the user already is.
		std::vector<std::filesystem::path> chain;
		for (std::filesystem::path part = m_Folder; part != assetsDirectory && part.has_parent_path(); part = part.parent_path())
		{
			chain.push_back(part);
		}
		std::reverse(chain.begin(), chain.end());

		ImGui::TextUnformatted("Assets");
		ImGui::SameLine();
		for (size_t index = 0; index < chain.size(); ++index)
		{
			ImGui::TextUnformatted("/");
			ImGui::SameLine();
			const std::string name = FileSystem::ToUtf8(chain[index].filename());
			if (index + 1 == chain.size())
			{
				ImGui::TextUnformatted(name.c_str());
			}
			else if (ImGui::SmallButton(name.c_str()))
			{
				NavigateTo(chain[index]);
			}
			ImGui::SameLine();
		}

		// The search box filters by file name, recursively (section 10.3.5).
		ImGui::SetNextItemWidth(-160.0f);
		ImGui::InputTextWithHint("##search", "Search assets", &m_SearchText, ImGuiInputTextFlags_EnterReturnsTrue);

		ImGui::SameLine();
		ImGui::SetNextItemWidth(150.0f);
		ImGui::SliderFloat("##thumbSize", &m_ThumbnailSize, MinThumbnailSize, MaxThumbnailSize, "%.0f px");

		if (!m_LastError.empty())
		{
			// Section 20.2.1: an error is `status.error`, always with the words that say so.
			ImGui::PushStyleColor(ImGuiCol_Text, Ui::Colour(Ui::StatusError));
			ImGui::TextUnformatted(m_LastError.c_str());
			ImGui::PopStyleColor();
		}
		ImGui::Separator();
	}

	void ContentBrowserPanel::DrawFolderTree(EditorContext& context)
	{
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return;

		// The tree's lines are drawn once every folder row is recorded, because a rule can
		// only be settled once the rows below it are known.
		m_GuideRows.clear();
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, TreeRows::RowSpacing());
		// The root of the tree is the assets directory, wherever the grid happens to be: the
		// row says "Assets", so clicking it has to go there.
		DrawTreeFolder(context, *assets, assets->GetAssetsDirectory(), 0, true);
		TreeRows::DrawLines(ImGui::GetWindowDrawList(), m_GuideRows);
		ImGui::PopStyleVar();
	}

	void ContentBrowserPanel::DrawTreeFolder(
		EditorContext& context, EditorAssetManager& assets, const std::filesystem::path& folder, int depth, bool isRoot)
	{
		// The root row is the assets directory itself, and its children are the folders
		// below it: the directory is one row either way, so entering it here would draw the
		// same folder twice, nested inside itself.
		std::vector<Item> children;
		if (!isRoot)
		{
			for (const Item& item : ListFolder(assets, folder))
			{
				if (item.IsDirectory) children.push_back(item);
			}
		}
		const bool hasChildren = isRoot || !children.empty();

		const std::string label = isRoot ? "Assets" : FileSystem::ToUtf8(folder.filename());
		const std::string key = FileSystem::ToUtf8(folder);
		const bool isCurrent = m_Folder == folder || (isRoot && m_Folder == assets.GetAssetsDirectory());
		const float rowHeight = ImGui::GetFrameHeightWithSpacing();
		const ImVec2 rowStart = ImGui::GetCursorScreenPos();

		ImGui::PushID(key.c_str());

		// The same row the hierarchy draws (ImGui/TreeRows.h): the arrow, the glyph
		// immediately in front of the label, then the label, on a tree node submitted with
		// no label of its own.
		const TreeRows::Layout layout = TreeRows::LayoutRow(rowStart, depth);
		const ImVec2 labelPosition = TreeRows::LabelPosition(rowStart, layout.LabelX);
		const float labelCentre = TreeRows::TextCentreY(labelPosition.y);

		TreeRows::Record(m_GuideRows, layout, depth, rowStart.y, rowStart.y + rowHeight, labelCentre,
			hasChildren ? layout.NodeX - TreeRows::ArrowGap : layout.GlyphX - TreeRows::IconGap);

		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, TreeRows::ArrowStyle());
		// Open by default, the way the hierarchy's rows are: a folder tree that arrives
		// collapsed is a tree nobody can read without clicking through it. DefaultOpen only
		// decides the first frame a node is seen, so collapsing one stays collapsed.
		const ImGuiTreeNodeFlags flags = TreeRows::NodeFlags(hasChildren, true);
		TreeRows::PlaceNode(rowStart, layout);
		const bool open = ImGui::TreeNodeEx("##row", flags);
		ImGui::PopStyleVar();

		const bool rowClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
		if (rowClicked) NavigateTo(folder);

		// The folder the tree is showing is filled the way every selected row in the editor
		// is, with the row's own box taken off the node while it is still the last item, and
		// after it: a tree node paints the row's hover background itself, so a fill drawn
		// before it showed only at the edges of a row that was both current and hovered.
		const ImVec2 rowMin = ImGui::GetItemRectMin();
		const ImVec2 rowMax = ImGui::GetItemRectMax();
		if (isCurrent)
		{
			ImGui::GetWindowDrawList()->AddRectFilled(
				rowMin, rowMax, ImGui::GetColorU32(ImGuiCol_HeaderActive), ImGui::GetStyle().FrameRounding);
		}

		// The glyph and the label are drawn after the node, and not submitted as items: a
		// tree node paints the row's hover background itself and would cover anything drawn
		// before it, while a label submitted as an item would decide the height of the line
		// and leave the next folder a few pixels inside this row's fill.
		EditorIcons& icons = context.GetIcons();
		if (icons.IsReady())
		{
			// The folder being shown takes the text colour and the open glyph; the others
			// sit back a little, because the tree is a way of getting somewhere and not the
			// place to look.
			const ImVec4 folderTint = isCurrent ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : Ui::Colour(Ui::TextSecondary);
			const UiIcon icon = isCurrent ? UiIcon::FolderOpen : UiIcon::Folder;
			const float glyph = std::max(10.0F, ImGui::GetFrameHeight() - 4.0F);
			icons.DrawAt(ImVec2(layout.GlyphX, TreeRows::GlyphTop(labelCentre, glyph)), icon, glyph, folderTint);
		}
		ImGui::GetWindowDrawList()->AddText(labelPosition, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());

		// A folder is a drop target for assets and for other folders (section 10.3.5).
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragPayloadType))
			{
				ApplyDrop(context, PayloadPath(payload), folder);
			}
			ImGui::EndDragDropTarget();
		}

		if (open)
		{
			if (isRoot)
			{
				for (const Item& item : ListFolder(assets, assets.GetAssetsDirectory()))
				{
					if (!item.IsDirectory) continue;
					DrawTreeFolder(context, assets, item.Path, depth + 1, false);
				}
			}
			else
			{
				for (const Item& item : children)
				{
					DrawTreeFolder(context, assets, item.Path, depth + 1, false);
				}
			}
		}

		ImGui::PopID();
	}

	void ContentBrowserPanel::DrawGrid(EditorContext& context, const std::vector<Item>& items)
	{
		// The right-click menu of the background (section 10.3.5's Create list).
		DrawBackgroundMenu(context);

		const float available = ImGui::GetContentRegionAvail().x;
		int columns = static_cast<int>((available + CellSpacing) / (m_ThumbnailSize + CellSpacing));
		columns = columns < 1 ? 1 : columns;

		for (size_t index = 0; index < items.size(); ++index)
		{
			if (index % static_cast<size_t>(columns) != 0) ImGui::SameLine();
			DrawItem(context, items[index], m_ThumbnailSize);
		}

		if (items.empty())
		{
			ImGui::TextDisabled(m_SearchText.empty() ? "This folder is empty" : "No asset matches the search");
		}

		// F2 renames and Delete asks (section 10.3.5), while no text field owns the
		// keyboard.
		if (!ImGui::IsAnyItemActive() && !m_Selection.empty())
		{
			if (ImGui::IsKeyPressed(ImGuiKey_F2)) BeginRename(m_Selection);
			if (ImGui::IsKeyPressed(ImGuiKey_Delete)) m_DeleteTarget = m_Selection;
		}
	}

	void ContentBrowserPanel::DrawItem(EditorContext& context, const Item& item, float cellSize)
	{
		ImGui::PushID(FileSystem::ToUtf8(item.Path).c_str());

		const ImVec2 cellStart = ImGui::GetCursorScreenPos();
		ImGui::InvisibleButton("##item", ImVec2(cellSize, cellSize + LabelHeight));
		const bool hovered = ImGui::IsItemHovered();
		const bool selected = m_Selection == item.Path;

		if (ImGui::IsItemClicked())
		{
			// 08-Audio.md section 8.9: selecting another asset stops the preview.
			if (m_Selection != item.Path) context.StopClipPreview();
			m_Selection = item.Path;
		}

		// Section 10.3.5: a double click enters a folder, opens a scene and sends a
		// script to the external editor; every other type only selects.
		if (ImGui::IsItemClicked() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
		{
			if (item.IsDirectory)
			{
				NavigateTo(item.Path);
			}
			else if (item.Type == AssetType::Scene)
			{
				OpenScene(item);
			}
			else if (item.Type == AssetType::Script)
			{
				// Section 10.3.5: the project's external editor, or the OS default one
				// when the setting is empty. A double-click that does nothing tells the
				// user nothing, so a command that cannot start is reported.
				const Result<void> opened = OpenScriptInExternalEditor(context.GetSettings().ExternalScriptEditor, item.Path, /*line =*/1);
				if (opened.IsError()) WarnFailed(context, "Script editor", opened);
			}
		}

		// Section 10.3.5: a thumbnail when the cache has one for this asset, the icon of
		// the asset's type when it does not, and the folder glyph for a folder. The letter
		// that used to stand in for all three is gone: a first letter is not a picture of a
		// mesh, and over a thumbnail that had just arrived it was a letter on top of the
		// picture.
		nvrhi::ITexture* thumbnail = nullptr;
		if (const Basalt::AssetMetadata* metadata = MetadataOf(context, item))
		{
			thumbnail = context.GetThumbnails().Get(*context.GetAssetManager(), *metadata);
		}
		const ImTextureID thumbnailId = TextureIdOf(context, thumbnail);

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec4 tint = item.IsDirectory ? Ui::Colour(Ui::TextSecondary) : TypeTint(item.Type);
		const ImU32 fill = ImGui::ColorConvertFloat4ToU32(ImVec4(tint.x, tint.y, tint.z, 0.35f));
		const ImU32 border = ImGui::ColorConvertFloat4ToU32(tint);
		const ImVec2 cellEnd(cellStart.x + cellSize, cellStart.y + cellSize);
		drawList->AddRectFilled(cellStart, cellEnd, fill, 4.0f);
		if (selected) drawList->AddRect(cellStart, cellEnd, ImGui::GetColorU32(ImGuiCol_ButtonActive), 4.0f, 2.0f);
		drawList->AddRect(cellStart, cellEnd, border, 4.0f, 1.0f);

		EditorIcons& icons = context.GetIcons();
		if (thumbnailId != static_cast<ImTextureID>(0))
		{
			// The whole cell, so a wide or tall texture keeps its aspect ratio inside
			// it: the cache already letterboxed it into a square.
			ImGui::SetCursorScreenPos(cellStart);
			ImGui::Image(thumbnailId, ImVec2(cellSize, cellSize), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
		}
		else if (icons.IsReady())
		{
			// A folder is drawn at three quarters of the cell and an asset's type glyph at
			// two thirds, so a folder reads as a container and an asset as its contents.
			const float glyphSize = item.IsDirectory ? cellSize * 0.62F : cellSize * 0.55F;
			// The folder the browser is standing in is drawn open, so the tree and the grid
			// agree on where the person is.
			const EditorAssetManager* assets = context.GetAssetManager();
			const bool isCurrentFolder = item.IsDirectory && assets != nullptr && item.Path == assets->GetAssetsDirectory();
			const UiIcon glyph = item.IsDirectory ? (isCurrentFolder ? UiIcon::FolderOpen : UiIcon::Folder) : TypeIcon(item.Type);
			icons.DrawAt(ImVec2(cellStart.x + (cellSize - glyphSize) * 0.5F, cellStart.y + (cellSize - glyphSize) * 0.5F), glyph, glyphSize,
				item.IsDirectory ? tint : ImVec4(tint.x, tint.y, tint.z, 0.95F));
		}
		else if (!item.Name.empty())
		{
			// No atlas at all -- a fixture with no device -- and the last resort is the
			// letter.
			const std::string initial = item.Name.substr(0, 1);
			const ImVec2 textSize = ImGui::CalcTextSize(initial.c_str());
			drawList->AddText(ImVec2(cellStart.x + (cellSize - textSize.x) * 0.5F, cellStart.y + (cellSize - textSize.y) * 0.5F), border,
				initial.c_str());
		}

		// The name, centred under the thumbnail and clipped to the cell; the tooltip carries
		// the whole path.
		//
		// It goes straight onto the draw list rather than through TextUnformatted: the cell is
		// one item of a grid laid out with SameLine, and a widget would advance the cursor to a
		// line of its own, pushing the next cell out of its column and its own name out from
		// under its thumbnail.
		const ImVec2 nameMin(cellStart.x, cellEnd.y);
		const ImVec2 nameMax(cellStart.x + cellSize, cellEnd.y + LabelHeight);
		const float nameWidth = ImGui::CalcTextSize(item.Name.c_str()).x;
		drawList->PushClipRect(nameMin, nameMax, true);
		drawList->AddText(ImVec2(nameMin.x + std::max(0.0f, (cellSize - nameWidth) * 0.5f), nameMin.y + 1.0F),
			ImGui::GetColorU32(ImGuiCol_Text), item.Name.c_str());
		drawList->PopClipRect();
		if (hovered) ImGui::SetTooltip("%s", FileSystem::ToUtf8(item.Path).c_str());

		// The rename box replaces the label while a rename is in progress, in the same band.
		if (m_RenameTarget == item.Path)
		{
			ImGui::SetCursorScreenPos(ImVec2(cellStart.x, cellEnd.y));
			ImGui::SetNextItemWidth(cellSize);
			const bool applied =
				ImGui::InputText("##rename", &m_RenameText, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
			if (applied || ImGui::IsKeyPressed(ImGuiKey_Enter)) CommitRename(context);
			if (ImGui::IsKeyPressed(ImGuiKey_Escape))
			{
				m_RenameTarget.clear();
				m_RenameText.clear();
			}
		}

		DrawItemMenu(context, item);

		// A drag source, and a drop target when this is a folder.
		if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f))
		{
			m_DragPayload = FileSystem::ToUtf8(item.Path);
			ImGui::SetDragDropPayload(DragPayloadType, m_DragPayload.c_str(), m_DragPayload.size() + 1, ImGuiCond_Always);
		}
		if (item.IsDirectory && ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragPayloadType))
			{
				ApplyDrop(context, PayloadPath(payload), item.Path);
			}
			ImGui::EndDragDropTarget();
		}

		ImGui::PopID();
	}

	void ContentBrowserPanel::DrawBackgroundMenu(EditorContext& context)
	{
		if (!ImGui::BeginPopupContextWindow("##background", ImGuiPopupFlags_MouseButtonRight)) return;

		// Section 10.3.5's list, in its order. The name carries the extension because the
		// extension is what decides the kind of file: `CreateEntry` reads it, and a name
		// without one is the material the fallback writes.
		if (ImGui::MenuItem("Create Folder")) CreateEntry(context, true, "New Folder");
		if (ImGui::MenuItem("Create Scene")) CreateEntry(context, false, "New Scene.scene");
		if (ImGui::MenuItem("Create Prefab")) CreateEntry(context, false, "New Prefab.prefab");
		if (ImGui::MenuItem("Create Material")) CreateEntry(context, false, "New Material.mat");
		if (ImGui::MenuItem("Create Script")) CreateEntry(context, false, "New Script.lua");

		ImGui::Separator();
		// Section 10.3.5's "Show in Explorer/Finder/File Manager": the folder being
		// viewed, in the desktop's own file manager.
		if (ImGui::MenuItem("Show in File Manager"))
		{
			WarnFailed(context, "File manager", PlatformUtils::OpenWithDefaultApplication(m_Folder));
		}
		ImGui::EndPopup();
	}

	void ContentBrowserPanel::DrawItemMenu(EditorContext& context, const Item& item)
	{
		ImGui::PushID("itemMenu");
		if (!ImGui::BeginPopupContextItem("##item"))
		{
			ImGui::PopID();
			return;
		}

		if (item.IsDirectory)
		{
			if (ImGui::MenuItem("Open")) NavigateTo(item.Path);
		}
		else if (item.Type == AssetType::Scene && ImGui::MenuItem("Open Scene"))
		{
			OpenScene(item);
		}
		else if (item.Type == AssetType::AudioClip)
		{
			// 08-Audio.md section 8.9: one dedicated preview sound, 2D, in the Master
			// group; selecting another asset stops it.
			const Basalt::AssetMetadata* metadata = MetadataOf(context, item);
			const bool previewing = context.IsClipPreviewPlaying() && metadata != nullptr && context.GetClipPreviewPath() == metadata->Path;
			if (previewing)
			{
				if (ImGui::MenuItem("Stop Preview")) context.StopClipPreview();
			}
			else if (metadata != nullptr && ImGui::MenuItem("Preview"))
			{
				context.StartClipPreview(metadata->Path);
			}
		}
		if (ImGui::MenuItem("Rename", "F2")) BeginRename(item.Path);
		if (ImGui::MenuItem("Delete", "Del")) m_DeleteTarget = item.Path;

		ImGui::EndPopup();
		ImGui::PopID();
	}

	void ContentBrowserPanel::DrawDeleteModal(EditorContext& context, EditorAssetManager& assets)
	{
		(void)context;
		const std::filesystem::path target = m_DeleteTarget;
		const std::string title = "Delete " + FileSystem::ToUtf8(target.filename());

		ImGui::OpenPopup(title.c_str());
		if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			// The popup was closed without a choice: keep the target so the next frame
			// does not reopen it on its own.
			return;
		}

		ImGui::TextUnformatted(FileSystem::ToUtf8(target).c_str());
		ImGui::TextUnformatted("The file and its .meta move to the system trash.");

		// Section 10.3.5: the modal lists the dependents when there are any.
		const AssetHandle handle = assets.FindAssetByFsPath(target);
		if (handle.IsValid())
		{
			const std::vector<AssetHandle>& dependents = assets.GetDependents(handle);
			if (!dependents.empty())
			{
				ImGui::Separator();
				ImGui::TextUnformatted("Used by:");
				for (const AssetHandle dependent : dependents)
				{
					const AssetMetadata* metadata = assets.GetMetadata(dependent);
					ImGui::BulletText("%s", metadata != nullptr ? metadata->Path.c_str() : AssetHandleToString(dependent).c_str());
				}
			}
		}

		ImGui::Separator();
		if (ImGui::Button("Delete", ImVec2(120.0f, 0.0f)))
		{
			const Result<void> deleted = Delete(assets, target);
			if (deleted.IsError())
			{
				m_LastError = FileSystem::ToUtf8(target.filename()) + ": " + deleted.GetError().Message;
			}
			else if (m_Selection == target)
			{
				m_Selection.clear();
			}
			m_DeleteTarget.clear();
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)))
		{
			m_DeleteTarget.clear();
			ImGui::CloseCurrentPopup();
		}

		ImGui::EndPopup();
	}

	void ContentBrowserPanel::ApplyDrop(
		EditorContext& context, const std::string& sourcePath, const std::filesystem::path& destinationFolder)
	{
		(void)context;
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr || sourcePath.empty()) return;

		const Result<void> moved = Move(*assets, FileSystem::FromUtf8(sourcePath), destinationFolder);
		m_LastError = moved.IsOk() ? std::string{} : moved.GetError().Message;
	}

	void ContentBrowserPanel::BeginRename(const std::filesystem::path& item)
	{
		m_RenameTarget = item;
		m_RenameText = FileSystem::ToUtf8(item.filename());
		m_Selection = item;
	}

	void ContentBrowserPanel::CommitRename(EditorContext& context)
	{
		EditorAssetManager* assets = context.GetAssetManager();
		const std::filesystem::path target = m_RenameTarget;
		m_RenameTarget.clear();

		if (assets == nullptr || target.empty() || m_RenameText.empty())
		{
			m_RenameText.clear();
			return;
		}

		const Result<void> renamed = Rename(*assets, target, m_RenameText);
		m_LastError = renamed.IsOk() ? std::string{} : renamed.GetError().Message;
		m_RenameText.clear();
	}

	void ContentBrowserPanel::CreateEntry(EditorContext& context, bool directory, std::string_view baseName)
	{
		EditorAssetManager* assets = context.GetAssetManager();
		if (assets == nullptr) return;

		const std::vector<Item> existing = ListFolder(*assets, m_Folder);
		const std::string name = UniqueName(existing, baseName);
		const std::filesystem::path target = m_Folder / FileSystem::FromUtf8(name);

		if (directory)
		{
			const Result<void> created = FileSystem::CreateDirectories(target);
			m_LastError = created.IsOk() ? std::string{} : created.GetError().Message;
			if (created.IsOk()) m_Selection = target;
			return;
		}

		const std::string relative = AssetsRelative(assets->GetAssetsDirectory(), target);
		// Section 10.3.5: "the browser decides what kind of file to create from the name's
		// ending", which is also what keeps the number of a free name before the extension.
		const std::string extension = Lower(FileSystem::ToUtf8(target.extension()));
		const std::string fileStem = FileSystem::ToUtf8(target.stem());

		if (extension == ".lua")
		{
			// A script is a text file the scan picks up; there is no document to write.
			// The class the skeleton names, which has to be a Lua identifier whatever
			// the file is called.
			const std::string className = LuaIdentifierOf(fileStem);
			const Result<void> written = FileSystem::WriteText(target, BehaviourTemplate(className));
			if (written.IsOk()) assets->Refresh();
			m_LastError = written.IsOk() ? std::string{} : written.GetError().Message;
			if (written.IsOk()) m_Selection = target;
			return;
		}

		if (extension == ".scene")
		{
			// The same document File > New Scene writes by default (10.1.2's Default3D),
			// named after the file the way the browser's own scenes are.
			const Basalt::Json::Document document = MakeSceneDocument(Basalt::SceneTemplate::Default3D, fileStem);
			FinishCreate(*assets, target, relative, AssetType::Scene, document);
			return;
		}

		if (extension == ".prefab")
		{
			// Section 10.3.5: an empty prefab is one root entity named after the file,
			// which is the document `asset.create` of a Prefab defaults to as well.
			const Result<Basalt::Json::Document> document = PrefabSystem::CreateEmptyPrefabDocument(fileStem);
			if (document.IsError())
			{
				m_LastError = document.GetError().Message;
				return;
			}
			FinishCreate(*assets, target, relative, AssetType::Prefab, document.GetValue());
			return;
		}

		FinishCreate(*assets, target, relative, AssetType::Material, Basalt::Json::Document::object());
	}

	void ContentBrowserPanel::FinishCreate(EditorAssetManager& assets, const std::filesystem::path& target, const std::string& relative,
		AssetType type, const Basalt::Json::Document& document)
	{
		// The asset manager writes the file and its `.meta` and registers the asset in
		// one step, so the browser has nothing to do but say whether it worked.
		const Result<AssetHandle> created = assets.CreateAsset(type, relative, document);
		if (created.IsError())
		{
			m_LastError = created.GetError().Message;
			return;
		}
		m_Selection = target;
	}

	void ContentBrowserPanel::OnEvent(EditorContext& context, Event& event)
	{
		if (event.GetEventType() != EventType::FileDrop) return;

		const auto& drop = static_cast<const FileDropEvent&>(event);
		if (context.GetAssetManager() == nullptr) return;

		EditorAssetManager& assets = *context.GetAssetManager();
		// The panel may not have drawn a frame yet, and then it does not know the
		// folder it shows: a drop before the first frame imports into `Assets`.
		if (!FileSystem::IsDirectory(m_Folder)) m_Folder = assets.GetAssetsDirectory();

		size_t imported = 0;
		for (const std::filesystem::path& path : drop.GetPaths())
		{
			if (ImportDropped(assets, path)) ++imported;
		}

		// One rescan for the whole drop: the per-frame import update then starts an
		// import job for every file it registered (04-AssetSystem.md section 4.3.1),
		// which is what section 10.3.5's "asset.import jobs" means here.
		assets.Refresh();
		if (imported > 0)
		{
			BS_CORE_INFO_TAG("Editor", "Imported {} dropped file(s) into '{}'", imported, FileSystem::ToUtf8(m_Folder));
		}
		event.Handled = true;
	}

	bool ContentBrowserPanel::ImportDropped(EditorAssetManager& assets, const std::filesystem::path& source)
	{
		if (FileSystem::IsDirectory(source))
		{
			// A dropped folder imports everything it holds, at any depth.
			bool any = false;
			const Result<std::vector<DirectoryEntry>> entries = FileSystem::ListDirectory(source, true);
			if (entries.IsError())
			{
				BS_CORE_WARN_TAG("Editor", "'{}' could not be read: {}", FileSystem::ToUtf8(source), entries.GetError().Message);
				return false;
			}
			for (const DirectoryEntry& entry : entries.GetValue())
			{
				if (!entry.IsDirectory && ImportDropped(assets, entry.Path)) any = true;
			}
			return any;
		}

		if (!FileSystem::Exists(source))
		{
			BS_CORE_WARN_TAG("Editor", "'{}' does not exist", FileSystem::ToUtf8(source));
			return false;
		}

		const AssetType type = AssetMetaFile::TypeForExtension(source);
		if (type == AssetType::None)
		{
			BS_CORE_WARN_TAG("Editor", "'{}' has no importer and was not imported", FileSystem::ToUtf8(source));
			return false;
		}

		const std::filesystem::path target = m_Folder / source.filename();
		if (FileSystem::Exists(target))
		{
			BS_CORE_WARN_TAG("Editor", "'{}' is already in '{}'; the dropped file was not copied", FileSystem::ToUtf8(source.filename()),
				FileSystem::ToUtf8(m_Folder));
			return false;
		}

		const Result<void> copied = FileSystem::Copy(source, target, false);
		if (copied.IsError())
		{
			m_LastError = copied.GetError().Message;
			return false;
		}
		return true;
	}

	void ContentBrowserPanel::OpenScene(const Item& item)
	{
		// Section 10.1.2 puts OpenScene on the layer, and it is the one implementation:
		// it sets the edit scene, its handle and its path, and clears the selection and
		// the undo stack. Reading the file here instead would leave the identity of the
		// scene that is open pointing at the previous one.
		if (Layer == nullptr)
		{
			m_LastError = "the editor is not running";
			return;
		}

		if (!item.Handle.IsValid())
		{
			m_LastError = FileSystem::ToUtf8(item.Path) + " is not in the project yet";
			return;
		}

		// No Force: a scene with unsaved changes is the user's to lose (section 10.6.3).
		// The modal that asks arrives with the panels; until then the refusal is the
		// panel's error line.
		const Result<void> opened = Layer->OpenScene(item.Handle);
		m_LastError = opened.IsOk() ? std::string{} : opened.GetError().Message;
		if (!opened.IsOk())
			BS_CORE_ERROR_TAG("Editor", "Could not open '{}': {}", FileSystem::ToUtf8(item.Path), opened.GetError().Message);
	}
} // namespace Basalt::Editor
