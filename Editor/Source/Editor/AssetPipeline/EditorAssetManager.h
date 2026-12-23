// The editor asset manager, docs/design/04-AssetSystem.md section 4.3.1: the
// registry of every asset in a project's `Assets/` folder, the `.meta` sidecars
// that hold their handles, and the rescan that keeps the two in step.
//
// M4.3 delivers the scan side: `Refresh` walks `Assets/`, creates a `.meta` for
// every source file that has none, reads the ones that exist, keeps a handle
// stable across a rename, resolves handle collisions and reports sources whose
// file is gone. M4.4 adds the derived-data cache, M4.5 the import sequence of
// section 4.4 (`ImportAsync` runs an importer on the worker pool and
// `PumpImports` finishes the job on the main thread) and M4.7 the authoring
// operations of section 4.3.1 together with the hot reload of section 4.7. The
// remaining NOTE comments name the milestone that finishes each piece.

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
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class VirtualFileSystem;
	class ShaderLibrary;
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

	// Section 4.7 step 1: one debounced batch of changes under `Assets/`. The
	// paths are assets-relative, the form the registry and the logs use; the
	// editor's file watcher reports absolute ones and converts them.
	struct FileChangeBatch
	{
		std::vector<std::filesystem::path> Added;
		std::vector<std::filesystem::path> Modified;
		std::vector<std::filesystem::path> Removed;
	};

	// The id AddReloadListener answers with (section 4.3.1).
	using CallbackID = uint64_t;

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
		// `shaders` is 06-Renderer.md section 6.3's shader library, which the environment
		// map's GPU stage needs (01-Architecture.md section 1.6.1 step 12 gives the editor
		// one). Null under --null-gpu and in the tests that import nothing the GPU has to
		// process; an import that needs it then fails with a message instead of guessing.
		[[nodiscard]] Result<void> Initialize(const Project& project, ThreadPool& pool, GraphicsDevice* device,
			ShaderLibrary* shaders = nullptr, VirtualFileSystem* fileSystem = nullptr);

		// Drops every loaded object and the scan state. The base's registry is
		// cleared by rebuilding it through the built-ins on the next Initialize.
		void Shutdown();

		// True when no import job is running or waiting for its main-thread
		// steps (section 4.3.1's IsIdle).
		[[nodiscard]] bool IsIdle() const;

		// How many imports are in flight or waiting (10-Editor.md section 10.3: the
		// status bar's job count).
		[[nodiscard]] size_t GetJobCount() const;

		// Full rescan of `Assets/` (section 4.3.1). Also what RPC
		// `asset.refresh` runs.
		AssetRefreshResult Refresh();

		// Section 4.3.1: one importer per asset type, registered before the first
		// scan.
		void RegisterImporter(Scope<Importer> importer);

		// Section 4.9's file-backed built-ins, of which the default sky is the only
		// one that needs processing: `engine://Resources/HDRIs/DefaultSky.hdr` is
		// decoded and run through the IBL passes of 06-Renderer.md section 6.7 into the
		// built-in EnvironmentMap (handle 0xf), and the EENV blob is cached in
		// `<EditorBinaryDir>/EngineCache` (section 4.6.4).
		//
		// A no-op without a device or a shader library, which is what --null-gpu and
		// the headless tests run with. The built-in then keeps the sizes of
		// 04-AssetSystem.md section 4.2.2 and nothing else, which
		// Scene::BuildRenderScene treats as "no environment" rather than as a sky with
		// no texture. Called by Initialize, which runs on the main thread after the
		// renderer exists.
		void CookDefaultSky();

		// Section 4.4's job sequence. ImportAsync runs the CPU part of the import
		// on the worker pool and answers with the job, or with the job of an
		// import that is already running for that handle. PumpImports runs the
		// main-thread steps (4 to 6) of every job whose CPU part has finished, so
		// the caller calls it once per frame.
		// Returns 0 when the handle is unknown, missing or has no importer, in
		// which case the entry is marked Failed.
		uint64_t ImportAsync(AssetHandle handle);

		// Section 4.3.1's authoring operation and 11-AgentControl.md section 11.4.7's
		// `asset.reimport`: merges `settings` into the `.meta` as a merge patch, writes
		// it, records the new settings in the registry and re-imports. The registry has
		// to agree with the file, or the next scan sees a difference and imports the
		// asset a second time -- the same trap `CreateAsset` records.
		// Answers with the job the import runs as, or 0 when the handle is unknown, its
		// source is gone, its `.meta` cannot be read, or nothing can import its type.
		uint64_t Reimport(AssetHandle handle, const Json::Document& settings);

		// What one `ImportExternalFile` did: the asset it made and the job its import
		// runs as, which is 0 when nothing can import its type.
		struct ExternalImport
		{
			AssetHandle Handle = AssetHandle(0);
			std::string AssetsRelativePath;
			uint64_t Job = 0;
		};

		// Section 4.3.1's import of a file from outside the project and
		// 11-AgentControl.md section 11.4.7's `asset.import`: copies `source` into
		// `destination` under `Assets/` under `name` (the source's file name when empty,
		// and always the source's extension), gives it a `.meta` unless one is already
		// there for that path, and imports it.
		// With `overwrite` an existing target keeps its handle and its `.meta` and only
		// its contents are replaced; without it an existing target is an error. The
		// copied file is kept even when the import fails, so `Reimport` can fix it.
		// Fails with: NotFound (the source is not a readable file), UnsupportedFormat (an
		// extension the editor does not import), ValidationFailed (the target exists and
		// `overwrite` is false, or the destination is not inside `Assets/`).
		[[nodiscard]] Result<ExternalImport> ImportExternalFile(const std::filesystem::path& source, std::string_view destination,
			std::string_view name, const Json::Document& settings, bool overwrite);

		// Main thread only.
		void PumpImports();

		// Waits for the import of `handle` that is in flight to finish and completes
		// it here, so the asset holds the bytes on disk when this returns.
		//
		// `PumpImports` only takes a job whose worker has already answered, which is
		// fine for a frame loop and not for a caller that writes a file and reads the
		// asset straight after: a prefab written by `SetAssetData` and propagated into
		// its instances in the same call would otherwise propagate the document the
		// previous import read. Only the types `SetAssetData` writes reach this, and
		// their imports parse a small JSON file.
		void FinishImport(AssetHandle handle);

		// The per-frame call (section 4.3.1): starts an import for every asset
		// the last scan registered and that has never been imported, then runs
		// the main-thread steps of the jobs in flight. The editor layer calls it
		// from its update, which is also what the headless fixture's frame loop
		// does. An entry whose last import failed is not retried: something has
		// to change the file or its settings first.
		void UpdateImports();

		// True while `UpdateImports` still has work to do: an asset in `NotLoaded`
		// whose type has an importer, or a job in flight.
		//
		// Section 4.3.1's imports advance once per frame and the layer's own update
		// runs them after the `--run-tests` step, so the first frame of a run would
		// see the placeholder of every asset the scene references rather than the
		// asset (section 4.3.3's loading policy). A caller that is about to start a
		// session waits on this instead.
		[[nodiscard]] bool HasPendingImports() const;

		// Section 4.3.1: the `FileWatcher`'s debounced batch (section 4.7). A
		// modified source reloads its loaded asset in place, so a held `Ref` keeps
		// pointing at the same object with the new contents; a new file gets its
		// `.meta` and is registered without importing; a deleted one becomes
		// Missing and drops its object. A source and its `.meta` that left and
		// arrived together are one move (step 2), and a `.meta` edited by hand is
		// re-read (step 3).
		void OnFilesChanged(const FileChangeBatch& batch);

		// Section 4.3.1's hot reload listeners. A callback runs on the main thread
		// after an asset's contents were replaced in place, with the handle of the
		// asset that changed (section 4.7 step 6).
		CallbackID AddReloadListener(std::function<void(AssetHandle)> callback);
		void RemoveReloadListener(CallbackID id);

		// Section 4.3.1's dependency graph, direct references only: callers walk it
		// transitively. An entry is filled when the asset is first imported and, for
		// the JSON asset types, at every scan (section 4.4.9), so it is right for a
		// file that has never been imported. A handle nobody references answers with
		// an empty vector.
		[[nodiscard]] const std::vector<AssetHandle>& GetDependencies(AssetHandle handle) const;
		[[nodiscard]] const std::vector<AssetHandle>& GetDependents(AssetHandle handle) const;

		// Section 4.3.1's authoring operations: `CreateAsset` writes a new file
		// and its `.meta` atomically and registers it, `SetAssetData` rewrites an
		// existing one and reloads it in place. A `Scene` document is checked for
		// its `Format` and written as it stands; its import arrives with section
		// 4.4.5's importer.
		// A `Prefab` document is written by type like a scene's, and `SetAssetData` then
		// waits for the import it starts -- see `FinishImport`. A `Folder` writes no file,
		// so its caller makes the directory and the type is refused here.
		[[nodiscard]] Result<AssetHandle> CreateAsset(AssetType type, std::string_view assetsRelativePath, const Json::Document& data);
		[[nodiscard]] Result<void> SetAssetData(AssetHandle handle, const Json::Document& data);

		// 11-AgentControl.md section 11.4.9's authoring operations for a script. A script
		// is text rather than a document, so its source is written as text and its `.meta`
		// is made here with a fresh handle when the file is new -- which is the whole of
		// section 4.4.8 step 1: what the source *means* is the importer's business, and
		// this call does not interpret it. An existing file keeps the handle its `.meta`
		// carries and is reloaded in place, the way `SetAssetData` reloads a material.
		//
		// Whether the source is a valid script is not asked here: a script with errors is
		// still an asset (section 4.4.8 step 6), and section 11.4.9's `script.write`
		// reports the errors in its result rather than refusing the write.
		[[nodiscard]] Result<AssetHandle> WriteScriptSource(std::string_view assetsRelativePath, std::string_view source);

		// Section 4.1: what the content browser does when a user renames, moves or
		// deletes something under `Assets/`. Both take absolute paths and move or
		// trash the `.meta` sidecar together with the source, so a rename keeps its
		// handle and a move keeps every reference (section 4.1: the handle is stable
		// across renames and moves). Each ends with a rescan, which is what puts the
		// registry back in step; a source that is not an asset (a folder, or a file
		// whose extension is unknown) is moved or trashed without one.
		[[nodiscard]] Result<void> MoveSource(const std::filesystem::path& from, const std::filesystem::path& to);
		[[nodiscard]] Result<void> TrashSource(const std::filesystem::path& path);

		// The `.meta` path of a source under `Assets/`, which is the sidecar the two
		// calls above move with it.
		[[nodiscard]] std::filesystem::path MetaPathOf(const std::filesystem::path& source) const;

		// Whether `path` is the assets directory or something inside it -- the range the
		// content browser's moves and deletes stay within, and the check the RPC authoring
		// commands make on a path a caller named before handing it to those calls.
		[[nodiscard]] bool IsInsideAssetsDirectory(const std::filesystem::path& path) const;

		// The handle of the file at `path` on disk, or 0. A drag out of the Content
		// Browser carries the file's own path while the registry is keyed by the
		// assets-relative path of section 4.2.3, and both the browser and the hierarchy
		// have to answer the same question about it.
		[[nodiscard]] AssetHandle FindAssetByFsPath(const std::filesystem::path& path) const;

		// Section 4.5's key for `metadata` as it stands: the type, the version of the
		// importer that handles its type (or the version the `.meta` recorded when the
		// asset was last imported), the source hash, the settings and the sub-assets.
		// Derived data and derived thumbnails are named after it, so a changed asset
		// never reads what an older version produced.
		[[nodiscard]] uint64_t DerivedDataKeyOf(const AssetMetadata& metadata) const;

		const Project& GetProject() const { return *m_Project; }
		const std::filesystem::path& GetAssetsDirectory() const { return m_AssetsDirectory; }

		// Section 4.5: the blobs the importers produce, cached under
		// `<Project>/Cache/DerivedData`. The import sequence of section 4.4
		// reads and writes through it.
		DerivedDataCache& GetDerivedDataCache();

	protected:
		// Section 4.3.1: Preload walks the graph, so an editor preload pulls in the
		// assets behind it.
		std::vector<AssetHandle> GetAssetDependencies(AssetHandle handle) override;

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
			// The path this job reads (4.4 step 3). A move or a rename changes the
			// registry's path while the job is on a worker, and the job's error then
			// says nothing about the asset -- see PumpImports.
			std::string SourceRelativePath;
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
			// Section 4.7 step 6: this job re-imports an asset that is already
			// loaded, so a finished one replaces the contents of the object every
			// holder has instead of registering a new object.
			bool Reload = false;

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

		// The body of ImportAsync; `reload` marks the job as the reload of an
		// already loaded asset (section 4.7 step 5).
		uint64_t ImportAsyncInternal(AssetHandle handle, bool reload);

		// True while a job for the handle is on the pool, which is when
		// ImportAsyncInternal would answer with that job's id.
		bool HasRunningImport(AssetHandle handle) const;

		// Section 4.7 step 5: the hash of the source file as it stands, or 0 when
		// it cannot be read.
		[[nodiscard]] uint64_t SourceHashOf(const std::filesystem::path& sourcePath) const;

		// Section 4.7 step 6.3: every listener, in registration order.
		void NotifyReloaded(AssetHandle handle);

		// Section 4.3.1 step 4: records what `handle` references, rebuilding the
		// reverse edges. Self-references, invalid handles and duplicates are dropped.
		void SetDependencies(AssetHandle handle, std::span<const AssetHandle> dependencies);
		// Drops an entry's own edges, which is what happens when its source is gone
		// (section 4.7 step 8) and the object it described is unloaded.
		void ForgetDependencies(AssetHandle handle);

		// Section 4.7 step 2: the registry follows a file that moved behind the
		// editor's back. The handle and its object stay, the path and the sub-asset
		// paths under it change, and nothing is re-imported.
		void ApplyMove(AssetHandle handle, std::string_view newPath);

		// Section 4.7 step 3: a `.meta` the user or a git checkout changed. A new
		// handle is a remove and an add; new settings re-import the asset.
		void ApplyMetaChange(const std::filesystem::path& relative);

		// Section 4.3.1's authoring side: writes `data` to a `.mat` file and its
		// `.meta`, both atomically. The handle comes from `meta`, so the caller
		// keeps the same handle across a rewrite.
		[[nodiscard]] Result<AssetHandle> WriteMaterialFile(
			const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta);

		// The same for a scene document, which the serializer writes and reads as
		// it stands: the check is that the document is one (§5.5.1's `Format`).
		[[nodiscard]] Result<AssetHandle> WriteSceneFile(
			const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta);

		// The same for a prefab document (section 5.6.2 step 2), which is a scene
		// document with a different `Format` and no importer behind it.
		[[nodiscard]] Result<AssetHandle> WritePrefabFile(
			const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta);

		// Which of the writers a type takes. `CreateAsset` and `SetAssetData` both
		// go through here so the two cannot disagree about what a type is.
		[[nodiscard]] Result<AssetHandle> WriteByType(
			AssetType type, const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta);

		// The atomic half both share: `data` written next to `sourcePath` and moved
		// over it, then `meta` over the `.meta` (section 4.3.1's "atomically").
		[[nodiscard]] Result<void> WriteSourceAtomically(
			const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta);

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
		ShaderLibrary* m_Shaders = nullptr;
		ThreadPool* m_Pool = nullptr;
		// The importers, in registration order; the first one whose type matches
		// answers.
		std::vector<Scope<Importer>> m_Importers;
		// Section 4.3.1's reload listeners, keyed by the id they were added with so
		// a listener added from inside another one lands after the one that added
		// it. Main thread only.
		std::map<CallbackID, std::function<void(AssetHandle)>> m_ReloadListeners;
		CallbackID m_NextListenerId = 1;
		// unique_ptr keeps a job's address stable, which ImportContext's
		// CancelRequested pointer needs.
		std::vector<std::unique_ptr<ImportJob>> m_Jobs;

		// Reloads a writer asked for while an import of the same asset was still
		// running: 4.3.1's SetAssetData must not be answered by the stale result.
		std::vector<AssetHandle> m_ReloadRequested;
		// Section 4.3.1's graph, in both directions. Main thread only: the scan,
		// the import completions and the watcher's batch all run there.
		std::map<AssetHandle, std::vector<AssetHandle>> m_Dependencies;
		std::map<AssetHandle, std::vector<AssetHandle>> m_Dependents;
		uint64_t m_NextJobId = 1;
	};
} // namespace Basalt::Editor
