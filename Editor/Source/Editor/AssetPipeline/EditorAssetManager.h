// The editor asset manager, docs/design/04-AssetSystem.md section 4.3.1: the
// registry of every asset in a project's `Assets/` folder, the `.meta` sidecars
// that hold their handles, and the rescan that keeps the two in step.
//
// M4.3 delivers the scan side: `Refresh` walks `Assets/`, creates a `.meta` for
// every source file that has none, reads the ones that exist, keeps a handle
// stable across a rename, resolves handle collisions and reports sources whose
// file is gone. M4.4 adds the derived-data cache and M4.5 the import sequence of
// section 4.4: `ImportAsync` runs an importer on the worker pool and
// `PumpImports` finishes the job on the main thread. Hot reload arrives with
// M4.11; see the NOTE comments below.

#pragma once

#include "AssetMetaFile.h"
#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "DerivedDataCache.h"
#include "Editor/Project/Project.h"
#include "Importer.h"

#include <atomic>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <optional>
#include <span>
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
		// The importers register before the scan, so a project that opens with
		// already imported assets reads its blobs. NOTE (M4.11) the file watcher
		// starts after the first scan.
		[[nodiscard]] Result<void> Initialize(const Project& project, ThreadPool& pool, GraphicsDevice* device);

		// Drops every loaded object and the scan state. The base's registry is
		// cleared by rebuilding it through the built-ins on the next Initialize.
		void Shutdown();

		// True when no import job is running or waiting for its main-thread
		// steps (section 4.3.1's IsIdle).
		[[nodiscard]] bool IsIdle() const;

		// Full rescan of `Assets/` (section 4.3.1). Also what RPC
		// `asset.refresh` runs.
		AssetRefreshResult Refresh();

		// Section 4.3.1: one importer per asset type, registered before the first
		// scan.
		void RegisterImporter(Scope<Importer> importer);

		// Section 4.4's job sequence. ImportAsync runs the CPU part of the import
		// on the worker pool and answers with the job, or with the job of an
		// import that is already running for that handle. PumpImports runs the
		// main-thread steps (4 to 6) of every job whose CPU part has finished, so
		// the caller calls it once per frame.
		// Returns 0 when the handle is unknown, missing or has no importer, in
		// which case the entry is marked Failed.
		// NOTE (M4.7): Reimport and ImportExternalFile arrive with the asset
		// pipeline RPC commands.
		uint64_t ImportAsync(AssetHandle handle);

		// Main thread only.
		void PumpImports();

		// The per-frame call (section 4.3.1): starts an import for every asset
		// the last scan registered and that has never been imported, then runs
		// the main-thread steps of the jobs in flight. The editor layer calls it
		// from its update, which is also what the headless fixture's frame loop
		// does. An entry whose last import failed is not retried: something has
		// to change the file or its settings first.
		void UpdateImports();

		const Project& GetProject() const { return *m_Project; }
		const std::filesystem::path& GetAssetsDirectory() const { return m_AssetsDirectory; }

		// Section 4.5: the blobs the importers produce, cached under
		// `<Project>/Cache/DerivedData`. The import sequence of section 4.4
		// reads and writes through it.
		DerivedDataCache& GetDerivedDataCache();

	protected:
		// Decodes the blob of an imported asset (section 4.4 step 5). An asset
		// that has not been imported yet has no blob, so `GetAsset` serves the
		// type's error asset with one Warn, exactly as it does for a missing
		// file. A sub-asset reads its entry out of its parent's cache entry by
		// key, and a Model reads its Prefab (section 4.2.1).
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

		// One import in flight or waiting for its main-thread steps.
		struct ImportJob
		{
			uint64_t Id = 0;
			AssetHandle Handle;
			AssetType Type = AssetType::None;
			// The CPU part's answer; `Pending` is null once it has arrived, or
			// when the derived-data cache answered step 2 without running an
			// importer at all.
			std::shared_ptr<std::future<Result<ImportResult>>> Pending;
			// The import the derived-data cache answered without running an
			// importer. `Result` has no default constructor, so this is optional
			// rather than a second `Result` member.
			std::optional<ImportResult> CachedResult;
			// Section 4.3.1: shutdown asks a running job to stop; the importer
			// checks it between levels.
			std::atomic<bool> CancelRequested;
			bool Finished = false;

			// std::atomic has no usable default constructor here, so the flag is
			// initialised explicitly.
			ImportJob() : CancelRequested(false) {}
			ImportJob(const ImportJob&) = delete;
			ImportJob& operator=(const ImportJob&) = delete;
		};

		// Steps 1 and 2 of section 4.4: the context and the cache lookup.
		// Returns null when the cache has no entry, in which case the caller runs
		// the importer.
		[[nodiscard]] std::unique_ptr<ImportJob> StartImport(AssetHandle handle);

		// Steps 4 to 6 for a job whose CPU part is done.
		void CompleteImport(std::unique_ptr<ImportJob> job, const ImportResult& result);

		Importer* FindImporter(AssetType type) const;

		// Section 4.4.4: registers the sub-asset metadata an import produced and
		// writes their keys and handles into the parent's `.meta`.
		void RegisterSubAssets(AssetHandle parent, std::span<const ImportedSubAsset> subAssets, uint32_t importerVersion);

		// Section 4.5's key for an entry as it stands.
		[[nodiscard]] uint64_t ComputeKeyFor(const AssetMetadata& metadata, uint32_t importerVersion) const;
		// The metadata path of a handle, for the logs of section 4.4 step 6.
		[[nodiscard]] std::string ProjectPathOf(AssetHandle handle) const;
		// The sub-asset handles the `.meta` records.
		[[nodiscard]] std::map<std::string, AssetHandle> GetSubAssetsOf(AssetHandle handle) const;

		std::filesystem::path m_AssetsDirectory;
		// Section 4.5's store for this project, created by Initialize. The
		// directory is inside the project, which the context owns.
		std::optional<DerivedDataCache> m_DerivedData;
		// Owned by the EditorContext that opened the project; the manager only
		// reads it and must not outlive it.
		const Project* m_Project = nullptr;
		GraphicsDevice* m_Device = nullptr;
		ThreadPool* m_Pool = nullptr;
		// The importers, in registration order; the first one whose type matches
		// answers.
		std::vector<Scope<Importer>> m_Importers;
		// unique_ptr keeps a job's address stable, which ImportContext's
		// CancelRequested pointer needs.
		std::vector<std::unique_ptr<ImportJob>> m_Jobs;
		uint64_t m_NextJobId = 1;
	};
} // namespace Basalt::Editor
