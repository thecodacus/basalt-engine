// The editor asset manager, docs/design/04-AssetSystem.md section 4.3.1: the
// registry of every asset in a project's `Assets/` folder, the `.meta` sidecars
// that hold their handles, and the rescan that keeps the two in step.
//
// M4.3 delivers the scan side: `Refresh` walks `Assets/`, creates a `.meta` for
// every source file that has none, reads the ones that exist, keeps a handle
// stable across a rename, resolves handle collisions and reports sources whose
// file is gone. Importers, the derived-data cache and hot reload come with the
// later asset milestones; see the NOTE comments below.

#pragma once

#include "AssetMetaFile.h"
#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "DerivedDataCache.h"
#include "Editor/Project/Project.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class ThreadPool;
} // namespace Basalt

namespace Basalt::Editor
{
	// What one `Refresh` did (section 4.3.1).
	struct AssetRefreshResult
	{
		// Registered for the first time by this scan.
		std::vector<AssetHandle> Added;
		// Registered earlier whose source file is gone; their state is Missing.
		std::vector<AssetHandle> Removed;
		// Registered earlier whose source file changed since the last scan.
		std::vector<AssetHandle> Changed;
		// Handle collisions, regenerated `.meta` files and orphaned `.meta`
		// files, each already logged.
		std::vector<std::string> Warnings;
	};

	class EditorAssetManager : public AssetManagerBase
	{
	public:
		EditorAssetManager() = default;
		EditorAssetManager(const EditorAssetManager&) = delete;
		EditorAssetManager& operator=(const EditorAssetManager&) = delete;
		~EditorAssetManager() override;

		// Section 4.3.1's order: register the built-ins, then scan. The device
		// may be null under --null-gpu (01-Architecture.md section 1.7).
		// NOTE (M4.4): the importers register here too, and NOTE (M4.11) the
		// file watcher starts after the first scan.
		[[nodiscard]] Result<void> Initialize(const Project& project, ThreadPool& pool, GraphicsDevice* device);

		// Drops every loaded object and the scan state. The base's registry is
		// cleared by rebuilding it through the built-ins on the next Initialize.
		void Shutdown();

		// True when no import is running. Always true until the importers exist.
		[[nodiscard]] bool IsIdle() const;

		// Full rescan of `Assets/` (section 4.3.1). Also what RPC
		// `asset.refresh` runs.
		AssetRefreshResult Refresh();

		const Project& GetProject() const { return *m_Project; }
		const std::filesystem::path& GetAssetsDirectory() const { return m_AssetsDirectory; }

		// Section 4.5: the blobs the importers produce, cached under
		// `<Project>/Cache/DerivedData`. NOTE (M4.5): the import step reads and
		// writes through it; M4.3 only creates it and keeps its location.
		DerivedDataCache& GetDerivedDataCache();

	protected:
		// NOTE (M4.5): loading a project asset means running its importer and
		// decoding the blob, which is the next asset milestone. Until then a
		// project asset has no object, so `GetAsset` serves the type's error
		// asset and logs one Warn, exactly as it does for a missing file.
		Ref<Asset> LoadAssetObject(AssetHandle handle) override;

	private:
		// One source file as the scan sees it: where it is, what type its
		// extension implies and what its `.meta` said.
		struct ScanEntry
		{
			std::filesystem::path SourcePath;
			std::string AssetsRelativePath;
			AssetType Type = AssetType::None;
			AssetMetaFile Meta;
			bool HasMeta = false;
			uint64_t SourceHash = 0;
		};

		// Reads `.meta` files, then registers every entry, resolving collisions
		// over the whole set so the path that sorts first keeps a duplicated
		// handle (section 4.8).
		void ScanAssets(AssetRefreshResult& result);

		std::filesystem::path m_AssetsDirectory;
		// Section 4.5's store for this project, created by Initialize. The
		// directory is inside the project, which the context owns.
		std::optional<DerivedDataCache> m_DerivedData;
		// Owned by the EditorContext that opened the project; the manager only
		// reads it and must not outlive it.
		const Project* m_Project = nullptr;
		GraphicsDevice* m_Device = nullptr;
		ThreadPool* m_Pool = nullptr;
	};
} // namespace Basalt::Editor
