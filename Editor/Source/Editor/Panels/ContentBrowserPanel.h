// ContentBrowserPanel, docs/design/10-Editor.md section 10.3.5: the file view of a
// project's `Assets/` folder.
//
// The panel is a view, not a model: everything it changes goes through the asset
// manager's MoveSource and TrashSource (04-AssetSystem.md section 4.1), so a
// rename keeps its handle, a move keeps every reference and a delete lands in the
// OS trash rather than a hard delete. The panel keeps only the state a browser has
// and no more: the folder it shows, the selection, the search text and the
// thumbnail size.
//
// Section 10.3.5's thumbnails come from the ThumbnailCache: a texture draws a
// letterboxed 256 px copy of itself, cached as a PNG under `Cache/Thumbnails` and
// at most two built per frame in the order they become visible.
//
// Section 10.3.5's rendered types -- meshes, materials, prefabs, environment maps --
// are drawn offscreen by the ThumbnailRenderer the ThumbnailCache owns, two frames
// apart, and a cell whose render could not be issued falls back to its type's icon.

#pragma once

#include "../ImGui/TreeRows.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EditorPanel.h"

#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	class EditorAssetManager;

	class ContentBrowserPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Content Browser"; }

		void OnImGuiRender(EditorContext& context) override;

		// Section 10.3.5: files dropped on the window are imported into the folder
		// the grid shows. A `FileDrop` carrying a directory imports every supported
		// file below it.
		void OnEvent(EditorContext& context, Event& event) override;

		// One entry of the grid: a folder or a file under it.
		struct Item
		{
			std::filesystem::path Path;
			std::string Name;
			bool IsDirectory = false;
			// The asset type the file's extension implies, or None for a file whose
			// extension the project does not know.
			Basalt::AssetType Type = Basalt::AssetType::None;
			// The registry entry of the file, or 0 for one the project does not know
			// yet: a file that has not been scanned, or one whose import failed.
			Basalt::AssetHandle Handle = Basalt::AssetHandle(0);
		};

		// The folder the grid shows. Public so a test and the RPC layer can point the
		// browser somewhere without a window.
		void NavigateTo(const std::filesystem::path& folder);

		// Section 10.3.5's Create -- Folder, Scene, Prefab, Material and Script -- in the
		// folder the browser shows under a name the folder does not already use. The name
		// carries the extension, which is what decides the kind of file. Public so a test
		// drives the same path the background menu does: a new script must hold the one
		// skeleton of ScriptTemplates.h, the same file `script.create` writes.
		void CreateEntry(EditorContext& context, bool directory, std::string_view baseName);

		// Selects one item by its absolute path, or clears the selection when the path
		// is empty.
		void Select(const std::filesystem::path& path);

		// The selected item, or an empty path when nothing is.
		[[nodiscard]] const std::filesystem::path& GetSelection() const { return m_Selection; }

		// The section 10.3.5 file operations, exposed so a test drives the same path
		// the widgets do. Each answers with the error the panel shows rather than
		// leaving a half-done change behind.
		[[nodiscard]] static Result<void> Rename(EditorAssetManager& assets, const std::filesystem::path& item, std::string_view newName);
		[[nodiscard]] static Result<void> Move(
			EditorAssetManager& assets, const std::filesystem::path& item, const std::filesystem::path& destinationFolder);
		[[nodiscard]] static Result<void> Delete(EditorAssetManager& assets, const std::filesystem::path& item);

	private:
		void DrawToolbar(EditorContext& context);
		void DrawFolderTree(EditorContext& context);
		// One folder of the tree, and its folders below it. `isRoot` is the assets
		// directory itself: it is drawn as the "Assets" row whatever it is called on disk.
		void DrawTreeFolder(
			EditorContext& context, EditorAssetManager& assets, const std::filesystem::path& folder, int depth, bool isRoot);
		void DrawGrid(EditorContext& context, const std::vector<Item>& items);
		void DrawItem(EditorContext& context, const Item& item, float cellSize);
		void DrawBackgroundMenu(EditorContext& context);
		void DrawItemMenu(EditorContext& context, const Item& item);
		void DrawDeleteModal(EditorContext& context, EditorAssetManager& assets);

		// Writes an asset the menu asked for: the file and its `.meta` through the asset
		// manager, and the selection moved onto what it made. `m_LastError` carries a
		// failure and the selection stays where it was.
		void FinishCreate(EditorAssetManager& assets, const std::filesystem::path& target, const std::string& relative, AssetType type,
			const Basalt::Json::Document& document);

		// The drop of a dragged item onto `destinationFolder` (section 10.3.5).
		void ApplyDrop(EditorContext& context, const std::string& sourcePath, const std::filesystem::path& destinationFolder);

		// The rename box: F2 or the menu starts one, Enter or a click outside commits
		// it and Escape cancels.
		void BeginRename(const std::filesystem::path& item);
		void CommitRename(EditorContext& context);

		// One dropped path: copied into the current folder when its extension is an
		// asset's, warned about and skipped otherwise. Answers with whether the drop
		// brought something in.
		bool ImportDropped(EditorAssetManager& assets, const std::filesystem::path& source);

		// Section 10.3.5: a double click on a scene opens it as the edit scene.
		// Opens the scene `item` names through EditorLayer::OpenScene (section 10.1.2),
		// which is the one implementation. A scene the project does not know, or one
		// that refuses because the open scene has unsaved changes, lands in the error
		// line instead.
		void OpenScene(const Item& item);

		// The entries of a folder, folders first and then by name, case-insensitive.
		[[nodiscard]] std::vector<Item> ListFolder(EditorAssetManager& assets, const std::filesystem::path& folder) const;
		// Every file under `folder` whose name holds the search text.
		[[nodiscard]] std::vector<Item> SearchRecursively(
			EditorAssetManager& assets, const std::filesystem::path& folder, std::string_view text) const;

		std::filesystem::path m_Folder;
		std::filesystem::path m_Selection;
		// Every row's share of the tree's guide lines, recorded while the folders are drawn
		// and drawn once the whole tree is known.
		std::vector<TreeRows::GuideRow> m_GuideRows;
		std::string m_SearchText;
		float m_ThumbnailSize = 96.0f;

		// The item being renamed and the text of its box; an empty m_RenameTarget means
		// no rename is in progress.
		std::filesystem::path m_RenameTarget;
		std::string m_RenameText;
		// The item the Delete confirmation is about.
		std::filesystem::path m_DeleteTarget;
		// The bytes of the drag payload, which have to outlive the call that sets it.
		std::string m_DragPayload;
		// The last error a file operation produced, drawn under the toolbar until the
		// next successful one.
		std::string m_LastError;
	};
} // namespace Basalt::Editor
