#include "EditorAssetManager.h"

#include "AssetDependencies.h"
#include "AudioClipImporter.h"
#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/EnvironmentMapBlob.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "EnvironmentMapImporter.h"
#include "FontImporter.h"
#include "GltfImporter.h"
#include "MaterialImporter.h"
#include "PrefabImporter.h"
#include "SceneImporter.h"
#include "ScriptImporter.h"
#include "TextureImporter.h"

#include <algorithm>
#include <set>
#include <span>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		// Built-ins live under their own scheme, so anything else in the
		// registry came from a scan of the project.
		bool IsProjectPath(std::string_view path)
		{
			return !path.starts_with("engine://");
		}

		// What GetDependencies and GetDependents answer for a handle with no entry.
		const std::vector<AssetHandle>& EmptyHandleList()
		{
			static const std::vector<AssetHandle> Empty;
			return Empty;
		}

		// Section 4.1: these are never assets, whatever their extension.
		bool IsAlwaysIgnored(const std::string& name)
		{
			static const std::set<std::string> AlwaysIgnoredNames = { ".DS_Store", "Thumbs.db", "desktop.ini" };
			return name.starts_with('.') || name.ends_with(".meta") || name.ends_with(".tmp") || AlwaysIgnoredNames.contains(name);
		}

		// True when any folder of `relative` is ignored, because its name
		// starts with '.'.
		bool IsInsideIgnoredFolder(const std::filesystem::path& relative)
		{
			for (std::filesystem::path part = relative.parent_path(); !part.empty(); part = part.parent_path())
			{
				if (FileSystem::ToUtf8(part).starts_with('.'))
				{
					return true;
				}
			}
			return false;
		}
	} // namespace

	EditorAssetManager::~EditorAssetManager()
	{
		Shutdown();
	}

	Result<void> EditorAssetManager::Initialize(
		const Project& project, ThreadPool& pool, GraphicsDevice* device, ShaderLibrary* shaders, VirtualFileSystem* fileSystem)
	{
		m_Project = &project;
		m_AssetsDirectory = project.GetAssetsDirectory();
		// Section 4.5: the cache lives next to the `.basalt` state folder, in
		// the project's own Cache directory, which is git-ignored.
		m_DerivedData.emplace(project.GetDirectory() / FileSystem::FromUtf8("Cache") / FileSystem::FromUtf8("DerivedData"));
		m_Device = device;
		m_Shaders = shaders;
		m_Pool = &pool;

		// Section 4.3.1 step 1: the built-ins first, so the error assets of
		// section 4.8 always exist. Only when nobody registered them yet.
		if (!GetErrorAsset(AssetType::Material))
		{
			BuiltinAssets::Register(*this, m_Device, fileSystem);
		}

		// Step 2: the importers. One instance per asset type (section 4.4). The
		// environment map's is the one import with a GPU half: its blob is the EENV of
		// section 4.6.2, produced by the IBL passes of 06-Renderer.md section 6.7, which
		// are shaders and so need the library `Initialize` was handed.
		RegisterImporter(CreateScope<TextureImporter>());
		RegisterImporter(CreateScope<GltfImporter>());
		RegisterImporter(CreateScope<MaterialImporter>());
		RegisterImporter(CreateScope<SceneImporter>());
		RegisterImporter(CreateScope<PrefabImporter>());
		RegisterImporter(CreateScope<ScriptImporter>());
		RegisterImporter(CreateScope<FontImporter>());
		RegisterImporter(CreateScope<EnvironmentMapImporter>());
		RegisterImporter(CreateScope<AudioClipImporter>());

		// Section 4.9's file-backed built-in that needs the GPU: after the importers,
		// because it borrows the environment map's decoder.
		CookDefaultSky();

		// Step 3.
		Refresh();
		return {};
	}

	DerivedDataCache& EditorAssetManager::GetDerivedDataCache()
	{
		BS_CORE_ASSERT(m_DerivedData.has_value(), "The editor asset manager is not initialised");
		return *m_DerivedData;
	}

	void EditorAssetManager::Shutdown()
	{
		// Section 4.3.1: cancel the running jobs and wait for them.
		for (const std::unique_ptr<ImportJob>& job : m_Jobs)
		{
			if (job == nullptr) continue; // a completed job's empty slot
			job->CancelRequested.store(true);
			if (job->Pending != nullptr) job->Pending->wait();
		}
		m_Jobs.clear();
		std::vector<AssetHandle> loaded;
		for (const auto& [handle, metadata] : GetAllMetadata())
		{
			if (IsAssetLoaded(handle))
			{
				loaded.push_back(handle);
			}
		}
		for (const AssetHandle handle : loaded)
		{
			UnloadAsset(handle);
		}
		m_Project = nullptr;
		m_Pool = nullptr;
		m_Device = nullptr;
	}

	bool EditorAssetManager::IsIdle() const
	{
		for (const std::unique_ptr<ImportJob>& job : m_Jobs)
		{
			if (job != nullptr && !job->Finished) return false;
		}
		return true;
	}

	size_t EditorAssetManager::GetJobCount() const
	{
		size_t count = 0;
		for (const std::unique_ptr<ImportJob>& job : m_Jobs)
		{
			if (job != nullptr && !job->Finished) ++count;
		}
		return count;
	}

	void EditorAssetManager::RegisterImporter(Scope<Importer> importer)
	{
		BS_CORE_ASSERT(importer != nullptr, "RegisterImporter needs an importer");
		// One importer per asset type: a second one for a type that already has
		// one would make the derived-data key ambiguous.
		for (const Scope<Importer>& existing : m_Importers)
		{
			BS_CORE_ASSERT(existing->GetAssetType() != importer->GetAssetType(), "two importers registered for the same asset type");
		}
		m_Importers.push_back(std::move(importer));
	}

	Importer* EditorAssetManager::FindImporter(AssetType type) const
	{
		for (const Scope<Importer>& importer : m_Importers)
		{
			if (importer->GetAssetType() == type) return importer.get();
		}
		return nullptr;
	}

	uint64_t EditorAssetManager::ImportAsync(AssetHandle handle)
	{
		return ImportAsyncInternal(handle, false);
	}

	bool EditorAssetManager::HasRunningImport(AssetHandle handle) const
	{
		for (const std::unique_ptr<ImportJob>& job : m_Jobs)
		{
			if (job != nullptr && !job->Finished && job->Handle == handle) return true;
		}
		return false;
	}

	uint64_t EditorAssetManager::ImportAsyncInternal(AssetHandle handle, bool reload)
	{
		// Section 4.3.1: an import that is already running answers with its job.
		for (const std::unique_ptr<ImportJob>& job : m_Jobs)
		{
			if (job != nullptr && !job->Finished && job->Handle == handle) return job->Id;
		}

		const AssetMetadata* metadata = GetMetadata(handle);
		if (metadata == nullptr) return 0;
		if (metadata->State == AssetState::Missing)
		{
			BS_CORE_WARN_TAG("Asset", "Asset '{}' is missing (handle {})", metadata->Path, AssetHandleToString(handle));
			return 0;
		}
		Importer* importer = FindImporter(metadata->Type);
		if (importer == nullptr)
		{
			const std::string message = fmt::format("no importer for asset type {}", AssetTypeToString(metadata->Type));
			SetState(handle, AssetState::Failed, message);
			BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", metadata->Path, message);
			return 0;
		}

		// Section 4.4 step 1: the entry is Importing while its job runs, which is
		// also what keeps UpdateImports from starting it twice.
		SetState(handle, AssetState::Importing);

		std::unique_ptr<ImportJob> job = StartImport(handle);
		if (job == nullptr) return 0;
		job->Reload = reload;
		const uint64_t id = job->Id;
		m_Jobs.push_back(std::move(job));
		// A finished job is swept on the next pump so its caller can still ask
		// for it.
		return id;
	}

	void EditorAssetManager::FinishImport(const AssetHandle handle)
	{
		// A write that lands while an import of the same asset is running defers its
		// reload, so the handle can be waiting on a job that read the bytes before this
		// one. Wait for what is in flight, pump, and go again while a reload is still
		// queued behind it. The bound keeps a caller from spinning forever on an asset
		// something else keeps re-importing.
		for (int pass = 0; pass < 8; ++pass)
		{
			for (const std::unique_ptr<ImportJob>& slot : m_Jobs)
			{
				if (slot == nullptr || slot->Handle != handle || slot->Finished || slot->Pending == nullptr) continue;
				slot->Pending->wait();
			}
			PumpImports();

			const bool busy = HasRunningImport(handle);
			bool queued = false;
			for (const AssetHandle pending : m_ReloadRequested)
			{
				if (pending == handle) queued = true;
			}
			if (!busy && !queued) return;
		}
	}

	void EditorAssetManager::PumpImports()
	{
		bool swept = false;
		for (std::unique_ptr<ImportJob>& slot : m_Jobs)
		{
			// A slot is empty only between CompleteImport and the sweep below.
			if (slot == nullptr) continue;
			if (slot->Finished)
			{
				swept = true;
				continue;
			}

			const AssetHandle handle = slot->Handle;
			const std::string path = ProjectPathOf(handle);

			// Step 2 answered from the cache: no importer ran.
			if (slot->Pending == nullptr)
			{
				if (!slot->CachedResult.has_value())
				{
					const std::string message = "the import produced no blob";
					SetState(handle, AssetState::Failed, message);
					BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", path, message);
					slot->Finished = true;
					continue;
				}
				const ImportResult result = *slot->CachedResult;
				std::unique_ptr<ImportJob> job = std::move(slot);
				CompleteImport(std::move(job), result);
				swept = true;
				continue;
			}

			if (slot->Pending->wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;

			Result<ImportResult> result = slot->Pending->get();
			if (!result.IsOk())
			{
				// 4.1: a move keeps the handle and takes the path with it. An import
				// that was already on a worker read the path the asset had when it
				// started, so its error is about a file that was never the asset's --
				// reporting it would fail an asset that is fine at its new path, and
				// leaving it Failed would keep it there. Hand it back to UpdateImports
				// instead, which imports whatever path the registry has now.
				const AssetMetadata* movedTo = GetMetadata(handle);
				if (movedTo != nullptr && movedTo->Path != slot->SourceRelativePath)
				{
					BS_CORE_WARN_TAG("Asset", "Asset '{}' moved while it was importing; importing '{}' instead", slot->SourceRelativePath,
						movedTo->Path);
					// The rescan that followed the move usually leaves the entry
					// NotLoaded already; Importing means the pump is the only thing
					// holding it there, and an entry left Importing is never
					// retried.
					if (movedTo->State == AssetState::Importing) SetState(handle, AssetState::NotLoaded);
					slot->Finished = true;
					swept = true;
					continue;
				}
				// The same window as a move, and the same reason not to report it,
				// but nothing is waiting to be rescued: the scan that followed the
				// delete marked the entry Missing, and ImportAsyncInternal refuses to
				// start an import of a Missing entry because a source that is gone is
				// not an asset that failed. The entry already says the truth, so
				// overwriting it with Failed -- and logging an error for a delete the
				// caller asked for and got -- would say otherwise.
				if (movedTo != nullptr && movedTo->State == AssetState::Missing)
				{
					slot->Finished = true;
					swept = true;
					continue;
				}
				// Step 6: the entry is Failed and the previous object, if any,
				// stays in use.
				const std::string message = result.GetError().Message;
				SetState(handle, AssetState::Failed, message);
				BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", path, message);
				// The slot is finished, so the sweep below has to run or the job
				// outlives its result and Shutdown waits on a retrieved future.
				slot->Finished = true;
				swept = true;
				continue;
			}

			const ImportResult completed = result.GetValue();
			std::unique_ptr<ImportJob> job = std::move(slot);
			CompleteImport(std::move(job), completed);
			swept = true;
		}
		if (swept)
		{
			// A completed job leaves its slot empty: CompleteImport owns it from
			// here on.
			std::erase_if(m_Jobs, [](const std::unique_ptr<ImportJob>& job) { return job == nullptr || job->Finished; });
		}

		// A reload asked for while its asset was being imported starts once the
		// earlier job is out of the way; ImportAsyncInternal answers with the
		// running job instead of queueing a second one.
		if (!m_ReloadRequested.empty())
		{
			std::vector<AssetHandle> requested = m_ReloadRequested;
			m_ReloadRequested.clear();
			for (const AssetHandle handle : requested)
			{
				bool busy = false;
				for (const std::unique_ptr<ImportJob>& job : m_Jobs)
				{
					if (job != nullptr && !job->Finished && job->Handle == handle)
					{
						busy = true;
						break;
					}
				}
				if (!busy) ImportAsyncInternal(handle, true);
			}
		}
	}

	void EditorAssetManager::UpdateImports()
	{
		// Collected first: importing registers the object, which touches the
		// metadata the loop would be walking.
		std::vector<AssetHandle> pending;
		for (const auto& [handle, metadata] : GetAllMetadata())
		{
			// An asset type with no importer registered is simply not
			// importable; asking for it would only log an error every frame.
			// NOTE (M4.8): the audio, font, script and scene importers fill in the
			// rest of the types.
			if (metadata.State != AssetState::NotLoaded) continue;
			if (FindImporter(metadata.Type) == nullptr) continue;
			// A sub-asset has no source file of its own: its blob comes from its
			// parent's import (section 4.2), so it is never imported itself.
			if (metadata.Parent.IsValid()) continue;
			pending.emplace_back(handle);
		}
		for (const AssetHandle handle : pending)
		{
			ImportAsync(handle);
		}
		PumpImports();
	}

	bool EditorAssetManager::HasPendingImports() const
	{
		for (const auto& [handle, metadata] : GetAllMetadata())
		{
			// The same three exclusions `UpdateImports` makes: a type with no importer
			// is never pending, and a sub-asset's blob arrives with its parent's.
			if (metadata.State != AssetState::NotLoaded) continue;
			if (metadata.Parent.IsValid()) continue;
			if (FindImporter(metadata.Type) == nullptr) continue;
			return true;
		}
		for (const std::unique_ptr<ImportJob>& job : m_Jobs)
		{
			if (job != nullptr && !job->Finished) return true;
		}
		return false;
	}

	std::unique_ptr<EditorAssetManager::ImportJob> EditorAssetManager::StartImport(AssetHandle handle)
	{
		const AssetMetadata* metadata = GetMetadata(handle);
		Importer* importer = FindImporter(metadata->Type);

		auto job = std::make_unique<ImportJob>();
		job->Id = m_NextJobId++;
		job->Handle = handle;
		job->Type = metadata->Type;
		job->SourceRelativePath = metadata->Path;

		ImportContext context;
		context.Handle = handle;
		context.Type = metadata->Type;
		context.SourcePath = m_AssetsDirectory / FileSystem::FromUtf8(metadata->Path);
		context.AssetsRelativePath = metadata->Path;
		context.Settings = metadata->Settings;
		context.ExistingSubAssets = GetSubAssetsOf(handle);
		context.CancelRequested = &job->CancelRequested;

		// Step 2: the derived-data cache, when this importer uses it.
		if (importer->UsesDerivedDataCache())
		{
			const uint64_t key = ComputeKeyFor(*metadata, importer->GetVersion());
			std::vector<DerivedDataBlob> blobs;
			if (m_DerivedData->Read(key, blobs) == DerivedDataReadResult::Hit)
			{
				ImportResult result;
				for (const DerivedDataBlob& blob : blobs)
				{
					if (blob.Key.empty())
					{
						result.Blob = blob.Data;
					}
					else
					{
						ImportedSubAsset subAsset;
						subAsset.Key = blob.Key;
						subAsset.Type = blob.Type;
						subAsset.Handle = blob.Handle;
						subAsset.Blob = blob.Data;
						result.SubAssets.push_back(std::move(subAsset));
					}
				}
				job->CachedResult = result;
				job->Pending = nullptr;
				return job;
			}
		}

		// Step 3: the CPU part on the worker pool. It reads the file and the
		// settings only, never the registry (section 4.4).
		job->Pending =
			std::make_shared<std::future<Result<ImportResult>>>(m_Pool->Submit([importer, context] { return importer->Import(context); }));
		return job;
	}

	void EditorAssetManager::CompleteImport(std::unique_ptr<ImportJob> job, const ImportResult& result)
	{
		Importer* importer = FindImporter(job->Type);
		const std::string path = ProjectPathOf(job->Handle);

		// Step 4: the GPU stage, which no importer of this milestone sets.
		std::vector<uint8_t> blob = result.Blob;
		if (result.GpuStage != nullptr)
		{
			if (m_Device == nullptr)
			{
				SetState(job->Handle, AssetState::Failed, "this asset needs a graphics device");
				BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': it needs a graphics device", path);
				job->Finished = true;
				return;
			}
			Result<std::vector<uint8_t>> staged = result.GpuStage(*m_Device, m_Shaders);
			if (!staged.IsOk())
			{
				SetState(job->Handle, AssetState::Failed, staged.GetError().Message);
				BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", path, staged.GetError().Message);
				job->Finished = true;
				return;
			}
			blob = std::move(staged).GetValue();
		}

		// The warnings of the import, each prefixed with the path (section 4.4).
		for (const std::string& warning : result.Warnings)
		{
			BS_CORE_WARN_TAG("Asset", "'{}' {}", path, warning);
		}

		// Step 5: store the blob in the cache, then decode it.
		if (importer != nullptr && importer->UsesDerivedDataCache() && m_DerivedData.has_value())
		{
			if (const AssetMetadata* metadata = GetMetadata(job->Handle); metadata != nullptr)
			{
				std::vector<DerivedDataBlob> blobs;
				DerivedDataBlob main;
				main.Handle = job->Handle;
				main.Type = job->Type;
				main.Data = blob;
				blobs.push_back(std::move(main));
				for (const ImportedSubAsset& subAsset : result.SubAssets)
				{
					DerivedDataBlob entry;
					entry.Handle = subAsset.Handle;
					entry.Type = subAsset.Type;
					entry.Key = subAsset.Key;
					entry.Data = subAsset.Blob;
					blobs.push_back(std::move(entry));
				}
				// A write failure is a Warn and the import still succeeds
				// (section 4.5); the import itself is already done here.
				(void)m_DerivedData->Write(ComputeKeyFor(*metadata, importer->GetVersion()), blobs);
			}
		}

		// Section 4.2.1: a Model is a container with no runtime class. Its blob
		// is the manifest of section 4.6.2, its sub-assets are the real assets,
		// and GetAsset on the handle resolves through the Prefab sub-asset.
		if (job->Type == AssetType::Model)
		{
			RegisterSubAssets(job->Handle, result.SubAssets, importer != nullptr ? importer->GetVersion() : 0);

			// The object the model's own handle resolves to is its Prefab
			// sub-asset, so it is decoded once here and cached; the metadata
			// keeps the Model type and only its state changes.
			const ImportedSubAsset* prefab = nullptr;
			for (const ImportedSubAsset& subAsset : result.SubAssets)
			{
				if (subAsset.Type == AssetType::Prefab)
				{
					prefab = &subAsset;
					break;
				}
			}
			if (prefab == nullptr)
			{
				const std::string message = "the model import produced no prefab";
				SetState(job->Handle, AssetState::Failed, message);
				BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", path, message);
				job->Finished = true;
				return;
			}
			Result<Ref<Asset>> object = AssetSerializer::Deserialize(AssetType::Prefab, job->Handle, prefab->Blob, m_Device);
			if (!object.IsOk())
			{
				SetState(job->Handle, AssetState::Failed, object.GetError().Message);
				BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", path, object.GetError().Message);
				job->Finished = true;
				return;
			}
			RegisterContainerAsset(job->Handle, std::move(object).GetValue());
			// Section 4.3.1 step 4: the graph is filled by an import that succeeded.
			// A failed one keeps the edges the previous one left, because section
			// 4.7 step 7 keeps its old contents too.
			SetDependencies(job->Handle, result.Dependencies);
			job->Finished = true;
			return;
		}

		Result<Ref<Asset>> object = AssetSerializer::Deserialize(job->Type, job->Handle, blob, m_Device);
		if (!object.IsOk())
		{
			SetState(job->Handle, AssetState::Failed, object.GetError().Message);
			BS_CORE_ERROR_TAG("Asset", "Import failed for '{}': {}", path, object.GetError().Message);
			job->Finished = true;
			return;
		}

		AssetMetadata metadata;
		if (const AssetMetadata* stored = GetMetadata(job->Handle); stored != nullptr)
		{
			metadata = *stored;
		}
		metadata.Type = job->Type;
		metadata.State = AssetState::Loaded;
		metadata.LastError.clear();

		// Section 4.3.1 step 4: as above for a Model, and for the same reason.
		SetDependencies(job->Handle, result.Dependencies);

		// Section 4.7 step 6: a reload replaces the contents of the object every
		// holder has, so a `Ref` handed out before the change sees the new value.
		// A first import has nothing to replace, and neither does an asset whose
		// object was unloaded in the meantime.
		if (job->Reload &&
			ReplaceLoadedContents(job->Handle, object.GetValue(), SourceHashOf(m_AssetsDirectory / FileSystem::FromUtf8(metadata.Path))))
		{
			NotifyReloaded(job->Handle);
			job->Finished = true;
			return;
		}

		RegisterAsset(std::move(object).GetValue(), metadata);
		job->Finished = true;
	}

	// Section 4.4.4's last paragraph and section 4.1.1's SubAssets: the keys the
	// import produced become the `.meta`'s sub-asset map, and every key keeps
	// the handle it had before when the `.meta` already recorded it.
	void EditorAssetManager::RegisterSubAssets(AssetHandle parent, std::span<const ImportedSubAsset> subAssets, uint32_t importerVersion)
	{
		const AssetMetadata* metadata = GetMetadata(parent);
		const std::string parentPath = metadata != nullptr ? metadata->Path : std::string{};

		std::map<std::string, AssetHandle> keys;
		for (const ImportedSubAsset& subAsset : subAssets)
		{
			keys[subAsset.Key] = subAsset.Handle;

			AssetMetadata subMetadata;
			subMetadata.Handle = subAsset.Handle;
			subMetadata.Path = parentPath + "#" + subAsset.Key;
			subMetadata.Parent = parent;
			subMetadata.SubAssetKey = subAsset.Key;
			subMetadata.Type = subAsset.Type;
			subMetadata.State = AssetState::NotLoaded;
			RegisterMetadata(std::move(subMetadata));
		}

		const std::filesystem::path metaPath = MetaPathFor(m_AssetsDirectory / FileSystem::FromUtf8(parentPath));
		AssetMetaFile meta;
		if (const Result<AssetMetaFile> onDisk = AssetMetaFile::ReadFile(metaPath); onDisk.IsOk())
		{
			meta = onDisk.GetValue();
			// A key the last import produced and this one does not is dropped:
			// its handle becomes unknown, so any reference to it resolves to the
			// error asset.
			// NOTE (M4.11): the Warn that lists the dependent assets of a dropped
			// key is filled from the dependency graph, which M4.11 builds.
			std::string dropped;
			for (const auto& [key, handle] : meta.SubAssets)
			{
				if (keys.contains(key)) continue;
				if (!dropped.empty()) dropped += ", ";
				dropped += key + " (" + AssetHandleToString(handle) + ")";
			}
			if (!dropped.empty()) BS_CORE_WARN_TAG("Asset", "'{}' dropped its sub-asset keys {}", parentPath, dropped);
		}
		meta.Handle = parent;
		meta.Type = AssetType::Model;
		meta.ImporterVersion = importerVersion;
		meta.SubAssets = std::move(keys);
		if (const Result<void> written = meta.WriteFile(metaPath); written.IsError())
		{
			BS_CORE_ERROR_TAG("Asset", "Could not write '{}': {}", FileSystem::ToUtf8(metaPath), written.GetError().Message);
		}
	}

	void EditorAssetManager::ScanAssets(AssetRefreshResult& result)
	{
		const Result<std::vector<DirectoryEntry>> listing = FileSystem::ListDirectory(m_AssetsDirectory, true);
		if (listing.IsError())
		{
			BS_CORE_ERROR_TAG("Asset", "Could not list '{}': {}", FileSystem::ToUtf8(m_AssetsDirectory), listing.GetError().Message);
			return;
		}
		const std::vector<DirectoryEntry>& files = listing.GetValue();

		// Step 3.1 and 3.2: read or create one .meta per source file.
		std::vector<ScanEntry> entries;
		for (const DirectoryEntry& file : files)
		{
			if (file.IsDirectory)
			{
				// A folder whose name starts with '.' is skipped entirely, so
				// the .gitkeep inside it is never listed (section 10.2.3 item 4).
				continue;
			}
			const std::string name = FileSystem::ToUtf8(file.Path.filename());
			if (IsAlwaysIgnored(name))
			{
				continue;
			}
			const std::filesystem::path relative = std::filesystem::relative(file.Path, m_AssetsDirectory);
			if (IsInsideIgnoredFolder(relative))
			{
				continue;
			}

			const AssetType type = AssetMetaFile::TypeForExtension(file.Path);
			if (type == AssetType::None)
			{
				// An unknown extension is ignored: no .meta, not listed.
				continue;
			}

			ScanEntry entry;
			entry.SourcePath = file.Path;
			entry.AssetsRelativePath = relative.generic_string();
			entry.Type = type;
			if (const Result<uint64_t> hash = FileSystem::HashFile(file.Path); hash.IsOk())
			{
				entry.SourceHash = hash.GetValue();
			}

			const std::filesystem::path metaPath = MetaPathFor(file.Path);
			if (FileSystem::Exists(metaPath))
			{
				const Result<AssetMetaFile> meta = AssetMetaFile::ReadFile(metaPath);
				if (meta.IsError() && meta.GetError().Code == ErrorCode::VersionTooNew)
				{
					// Section 4.8: registered as Failed and the file is left
					// untouched. Without a handle there is nothing to register
					// it under, so it is only reported.
					BS_CORE_ERROR_TAG("Asset", "{}", meta.GetError().Message);
					result.Warnings.push_back(meta.GetError().Message);
					continue;
				}
				if (meta.IsError())
				{
					// Section 4.8: the bad file is renamed aside, a fresh .meta
					// with a new handle is written, and the old references break.
					const UUID newHandle = UUID();
					const Result<void> renamed =
						FileSystem::Move(metaPath, FileSystem::FromUtf8(FileSystem::ToUtf8(metaPath) + ".corrupt"));
					const std::string reason = renamed.IsOk() ? meta.GetError().Message : renamed.GetError().Message;
					BS_CORE_ERROR_TAG("Asset", "Corrupt meta '{}' ({}); regenerated with new handle {}", FileSystem::ToUtf8(metaPath),
						reason, AssetHandleToString(newHandle));
					result.Warnings.push_back(fmt::format("Corrupt meta '{}' regenerated with a new handle", entry.AssetsRelativePath));

					AssetMetaFile freshMeta;
					freshMeta.Handle = newHandle;
					freshMeta.Type = type;
					if (const Result<void> written = freshMeta.WriteFile(metaPath); written.IsError())
					{
						BS_CORE_ERROR_TAG("Asset", "Could not write '{}': {}", FileSystem::ToUtf8(metaPath), written.GetError().Message);
						continue;
					}
					entry.Meta = std::move(freshMeta);
					entry.HasMeta = true;
				}
				else
				{
					entry.Meta = meta.GetValue();
					entry.HasMeta = true;
				}
			}

			if (!entry.HasMeta)
			{
				// Section 4.8: a supported file with no .meta gets one with a
				// new handle and the default (empty) settings.
				AssetMetaFile freshMeta;
				freshMeta.Handle = UUID();
				freshMeta.Type = type;
				const std::filesystem::path written = MetaPathFor(file.Path);
				if (const Result<void> createResult = freshMeta.WriteFile(written); createResult.IsError())
				{
					BS_CORE_ERROR_TAG("Asset", "Could not write '{}': {}", FileSystem::ToUtf8(written), createResult.GetError().Message);
					continue;
				}
				BS_CORE_INFO_TAG("Asset", "Created meta for '{}'", entry.AssetsRelativePath);
				entry.Meta = std::move(freshMeta);
			}

			entries.push_back(std::move(entry));
		}

		// Step 3.3: a handle used twice belongs to the path that sorts first
		// (byte-wise); the other is re-homed and its .meta rewritten.
		std::sort(entries.begin(), entries.end(),
			[](const ScanEntry& a, const ScanEntry& b) { return a.AssetsRelativePath < b.AssetsRelativePath; });

		std::map<AssetHandle, std::string> handleOwners;
		for (ScanEntry& entry : entries)
		{
			AssetHandle handle = entry.Meta.Handle;
			if (!handle.IsValid() || handle.GetValue() < BuiltinHandleLimit)
			{
				// Section 4.8: a project asset never uses a reserved handle.
				const UUID replacement = UUID();
				BS_CORE_WARN_TAG("Asset", "'{}' used reserved handle {}; assigned {}", entry.AssetsRelativePath,
					AssetHandleToString(handle), AssetHandleToString(replacement));
				result.Warnings.push_back(fmt::format("'{}' used reserved handle {}; assigned {}", entry.AssetsRelativePath,
					AssetHandleToString(handle), AssetHandleToString(replacement)));
				entry.Meta.Handle = replacement;
				handle = replacement;
			}
			else if (const auto owner = handleOwners.find(handle); owner != handleOwners.end())
			{
				const UUID replacement = UUID();
				BS_CORE_WARN_TAG("Asset", "Handle {} used by '{}' and '{}'; assigned {} to '{}'", AssetHandleToString(handle),
					owner->second, entry.AssetsRelativePath, AssetHandleToString(replacement), entry.AssetsRelativePath);
				result.Warnings.push_back(fmt::format("Handle {} used by '{}' and '{}'; assigned {} to '{}'", AssetHandleToString(handle),
					owner->second, entry.AssetsRelativePath, AssetHandleToString(replacement), entry.AssetsRelativePath));
				entry.Meta.Handle = replacement;
				handle = replacement;
			}
			else
			{
				handleOwners.emplace(handle, entry.AssetsRelativePath);
			}

			// Section 4.8: a .meta whose Type disagrees with the extension is
			// rewritten with the extension's type, keeping the handle.
			if (entry.Meta.Type != entry.Type)
			{
				BS_CORE_WARN_TAG("Asset", "'{}' meta says {}, the extension says {}", entry.AssetsRelativePath,
					AssetTypeToString(entry.Meta.Type), AssetTypeToString(entry.Type));
				entry.Meta.Type = entry.Type;
			}

			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Path = entry.AssetsRelativePath;
			metadata.Type = entry.Type;
			metadata.ImporterVersion = entry.Meta.ImporterVersion;
			metadata.Settings = entry.Meta.Settings;
			metadata.SourceHash = entry.SourceHash;
			metadata.State = AssetState::NotLoaded;

			if (!IsAssetHandleValid(handle))
			{
				result.Added.push_back(handle);
			}
			else if (const AssetMetadata* previous = GetMetadata(handle); previous != nullptr && previous->SourceHash != entry.SourceHash)
			{
				result.Changed.push_back(handle);
			}
			// NOTE (M4.4): RegisterMetadata keeps a loaded object and its state,
			// so an entry whose asset is already loaded does not pick up the new
			// source hash here; the re-import that follows a change does.
			RegisterMetadata(std::move(metadata));

			// Section 4.3.1 step 4: the JSON asset types are scanned here so the graph
			// is right for a file that has never been imported. A Material that does
			// import overwrites this with the importer's answer, which is the same
			// list read from the decoded parameters rather than from the text.
			SetDependencies(handle, ScanJsonDependencies(entry.Type, entry.SourcePath));

			// Sub-assets come from the .meta; their path is the parent's plus
			// the key (section 4.1). A key that is not "<Type>:<Name>" or a null
			// handle cannot be registered, so it is reported and skipped instead
			// of tripping the registry's programmer-error asserts on a .meta the
			// user edited by hand.
			for (const auto& [key, subHandle] : entry.Meta.SubAssets)
			{
				const std::string::size_type separator = key.find(':');
				const AssetType subType =
					separator == std::string::npos ? AssetType::None : AssetTypeFromSubAssetKeyTag(key.substr(0, separator));
				if (subType == AssetType::None || !subHandle.IsValid())
				{
					BS_CORE_WARN_TAG("Asset", "'{}' has an invalid sub-asset entry '{}'; ignored", entry.AssetsRelativePath, key);
					result.Warnings.push_back(fmt::format("Invalid sub-asset '{}' in '{}'; ignored", key, entry.AssetsRelativePath));
					continue;
				}
				AssetMetadata subMetadata;
				subMetadata.Handle = subHandle;
				subMetadata.Path = entry.AssetsRelativePath + "#" + key;
				subMetadata.Parent = handle;
				subMetadata.Type = subType;
				subMetadata.State = AssetState::NotLoaded;
				RegisterMetadata(std::move(subMetadata));
			}
		}

		// Write the .meta files whose handle or type this scan changed.
		for (const ScanEntry& entry : entries)
		{
			const std::filesystem::path metaPath = MetaPathFor(entry.SourcePath);
			const Result<AssetMetaFile> onDisk = AssetMetaFile::ReadFile(metaPath);
			if (onDisk.IsOk() && onDisk.GetValue().Handle == entry.Meta.Handle && onDisk.GetValue().Type == entry.Type)
			{
				continue;
			}
			if (const Result<void> written = entry.Meta.WriteFile(metaPath); written.IsError())
			{
				BS_CORE_ERROR_TAG("Asset", "Could not write '{}': {}", FileSystem::ToUtf8(metaPath), written.GetError().Message);
			}
		}

		// Step 3.4: an entry whose source file is gone is Missing. Its .meta is
		// left on disk, because the user may be mid-move (section 4.7 step 8).
		std::vector<AssetHandle> missing;
		for (const auto& [handle, metadata] : GetAllMetadata())
		{
			if (!IsProjectPath(metadata.Path) || metadata.Path.find('#') != std::string::npos)
			{
				continue;
			}
			if (metadata.State == AssetState::Missing)
			{
				continue;
			}
			if (FileSystem::Exists(m_AssetsDirectory / std::filesystem::path(metadata.Path)))
			{
				continue;
			}
			missing.push_back(handle);
		}
		for (const AssetHandle handle : missing)
		{
			const AssetMetadata* metadata = GetMetadata(handle);
			const std::string path = metadata != nullptr ? metadata->Path : std::string{};
			BS_CORE_WARN_TAG("Asset", "Asset '{}' is missing (handle {})", path, AssetHandleToString(handle));
			// UnloadAsset keeps the metadata and marks the entry Missing.
			UnloadAsset(handle);
			// Section 4.3.1: the graph describes a file, and the file is gone.
			ForgetDependencies(handle);
			result.Removed.push_back(handle);
		}

		// A .meta whose source is gone and whose handle the registry has never
		// seen: an orphan. Reported, and left on disk.
		for (const DirectoryEntry& file : files)
		{
			if (file.IsDirectory || !FileSystem::ToUtf8(file.Path.filename()).ends_with(".meta"))
			{
				continue;
			}
			const std::filesystem::path sourcePath = SourcePathForMeta(file.Path);
			if (FileSystem::Exists(sourcePath))
			{
				continue;
			}
			const Result<AssetMetaFile> meta = AssetMetaFile::ReadFile(file.Path);
			if (meta.IsError() || !meta.GetValue().Handle.IsValid())
			{
				continue;
			}
			if (IsAssetHandleValid(meta.GetValue().Handle))
			{
				continue; // Reported through the registry above.
			}
			const std::string relative = std::filesystem::relative(sourcePath, m_AssetsDirectory).generic_string();
			BS_CORE_WARN_TAG("Asset", "Asset '{}' is missing (handle {})", relative, AssetHandleToString(meta.GetValue().Handle));
			result.Warnings.push_back(fmt::format(
				"Orphaned meta '{}' (handle {})", FileSystem::ToUtf8(file.Path.filename()), AssetHandleToString(meta.GetValue().Handle)));
			result.Removed.push_back(meta.GetValue().Handle);
		}
	}

	AssetRefreshResult EditorAssetManager::Refresh()
	{
		AssetRefreshResult result;
		if (m_Project == nullptr)
		{
			return result;
		}
		ScanAssets(result);
		return result;
	}

	Ref<Asset> EditorAssetManager::LoadAssetObject(AssetHandle handle)
	{
		const AssetMetadata* metadata = GetMetadata(handle);
		if (metadata == nullptr) return nullptr;

		// A sub-asset has no source file of its own: its blob is one entry of
		// its parent's cache entry, chosen by the key its path carries.
		const AssetMetadata* owner = metadata;
		if (metadata->Parent.IsValid())
		{
			const AssetMetadata* parent = GetMetadata(metadata->Parent);
			if (parent == nullptr) return nullptr;
			owner = parent;
		}
		Importer* importer = FindImporter(owner->Type);
		if (importer == nullptr) return nullptr;

		// The blobs of the last import live in the derived-data cache under the
		// key of the current source and settings (section 4.5).
		std::vector<DerivedDataBlob> blobs;
		if (m_DerivedData->Read(ComputeKeyFor(*owner, importer->GetVersion()), blobs) != DerivedDataReadResult::Hit)
		{
			return nullptr;
		}

		// Section 4.2.1: a Model has no runtime class, so GetAsset on its handle
		// serves its Prefab sub-asset.
		AssetType requested = metadata->Type;
		if (requested == AssetType::Model) requested = AssetType::Prefab;

		std::string key;
		const std::string::size_type separator = metadata->Path.find('#');
		if (metadata->Parent.IsValid() && separator != std::string::npos) key = metadata->Path.substr(separator + 1);

		for (const DerivedDataBlob& blob : blobs)
		{
			// A sub-asset is chosen by the key its path carries. A container's
			// own handle has no key, so it takes the Prefab blob (section 4.2.1).
			const bool match =
				key.empty() ? (metadata->Type == AssetType::Model ? blob.Type == AssetType::Prefab : blob.Key.empty()) : blob.Key == key;
			if (!match) continue;
			Result<Ref<Asset>> object = AssetSerializer::Deserialize(requested, handle, blob.Data, m_Device);
			if (!object.IsOk()) return nullptr;
			return std::move(object).GetValue();
		}
		return nullptr;
	}

	std::string EditorAssetManager::ProjectPathOf(AssetHandle handle) const
	{
		const AssetMetadata* metadata = GetMetadata(handle);
		return metadata != nullptr ? metadata->Path : std::string("<unknown>");
	}

	std::map<std::string, AssetHandle> EditorAssetManager::GetSubAssetsOf(AssetHandle handle) const
	{
		const AssetMetadata* metadata = GetMetadata(handle);
		if (metadata == nullptr || metadata->Path.empty() || metadata->Path.find('#') != std::string::npos) return {};

		// The `.meta` records the keys of the last import, which is what keeps a
		// re-import's handles stable (section 4.4.4).
		const Result<AssetMetaFile> meta = AssetMetaFile::ReadFile(MetaPathFor(m_AssetsDirectory / FileSystem::FromUtf8(metadata->Path)));
		if (meta.IsError()) return {};
		return meta.GetValue().SubAssets;
	}

	uint64_t EditorAssetManager::DerivedDataKeyOf(const AssetMetadata& metadata) const
	{
		// The importer's own version is what the import path uses, so the thumbnail
		// key has to be the same number (section 4.5).
		if (const Importer* importer = FindImporter(metadata.Type)) return ComputeKeyFor(metadata, importer->GetVersion());
		return ComputeKeyFor(metadata, metadata.ImporterVersion);
	}

	uint64_t EditorAssetManager::ComputeKeyFor(const AssetMetadata& metadata, uint32_t importerVersion) const
	{
		// Section 4.5's key. The settings are the compact dump of what the
		// `.meta` holds, which is the byte sequence the spec asks for.
		// The key holds views, so the dump has to outlive the call.
		const std::string settingsJson = Json::DumpCompact(metadata.Settings);
		DerivedDataKeyInputs inputs;
		inputs.Type = metadata.Type;
		inputs.ImporterVersion = importerVersion;
		inputs.SourceHash = metadata.SourceHash;
		inputs.SettingsJson = settingsJson;
		return ComputeDerivedDataKey(inputs);
	}

	uint64_t EditorAssetManager::SourceHashOf(const std::filesystem::path& sourcePath) const
	{
		const Result<uint64_t> hash = FileSystem::HashFile(sourcePath);
		return hash.IsOk() ? hash.GetValue() : 0;
	}

	CallbackID EditorAssetManager::AddReloadListener(std::function<void(AssetHandle)> callback)
	{
		BS_CORE_ASSERT(callback != nullptr, "AddReloadListener needs a callback");
		const CallbackID id = m_NextListenerId++;
		m_ReloadListeners.emplace(id, std::move(callback));
		return id;
	}

	void EditorAssetManager::RemoveReloadListener(CallbackID id)
	{
		m_ReloadListeners.erase(id);
	}

	const std::vector<AssetHandle>& EditorAssetManager::GetDependencies(AssetHandle handle) const
	{
		const auto found = m_Dependencies.find(handle);
		return found != m_Dependencies.end() ? found->second : EmptyHandleList();
	}

	const std::vector<AssetHandle>& EditorAssetManager::GetDependents(AssetHandle handle) const
	{
		const auto found = m_Dependents.find(handle);
		return found != m_Dependents.end() ? found->second : EmptyHandleList();
	}

	// One asset's edges. The reverse map is rebuilt for the handles involved, so a
	// reload that drops a map reference does not leave a stale dependent behind.
	void EditorAssetManager::SetDependencies(AssetHandle handle, std::span<const AssetHandle> dependencies)
	{
		std::vector<AssetHandle> next;
		next.reserve(dependencies.size());
		for (const AssetHandle dependency : dependencies)
		{
			// A dependency on itself is not one, and neither is an invalid handle a
			// document wrote for "none".
			if (!dependency.IsValid() || dependency == handle) continue;
			if (std::find(next.begin(), next.end(), dependency) != next.end()) continue;
			next.push_back(dependency);
		}

		auto forget = [this, handle](const AssetHandle& dependent)
		{
			auto entry = m_Dependents.find(dependent);
			if (entry == m_Dependents.end()) return;
			std::erase(entry->second, handle);
			if (entry->second.empty()) m_Dependents.erase(entry);
		};

		if (const auto previous = m_Dependencies.find(handle); previous != m_Dependencies.end())
		{
			for (const AssetHandle dependency : previous->second)
				forget(dependency);
		}
		m_Dependencies.erase(handle);

		for (const AssetHandle dependency : next)
		{
			// Inserted in place so every dependent list stays sorted by owner, which
			// is the order a caller of GetDependents reads it in.
			std::vector<AssetHandle>& list = m_Dependents[dependency];
			list.insert(std::lower_bound(list.begin(), list.end(), handle), handle);
		}

		if (!next.empty()) m_Dependencies.emplace(handle, std::move(next));
	}

	void EditorAssetManager::ForgetDependencies(AssetHandle handle)
	{
		if (const auto previous = m_Dependencies.find(handle); previous != m_Dependencies.end())
		{
			for (const AssetHandle dependency : previous->second)
			{
				auto entry = m_Dependents.find(dependency);
				if (entry == m_Dependents.end()) continue;
				std::erase(entry->second, handle);
				if (entry->second.empty()) m_Dependents.erase(entry);
			}
		}
		m_Dependencies.erase(handle);

		// The asset may itself be a dependency of others; those keep their edge,
		// because what they reference is the handle and the handle still resolves
		// to the error asset until the reference is edited away.
	}

	void EditorAssetManager::NotifyReloaded(AssetHandle handle)
	{
		// Section 4.7 step 6.3: every listener hears about the asset in
		// registration order. A listener that adds or removes one while this runs
		// changes the map the next iteration walks, which std::map tolerates.
		for (const auto& [id, callback] : m_ReloadListeners)
		{
			(void)id;
			callback(handle);
		}
	}

	// Section 4.7 step 2. The object every holder has stays the one it was, so a
	// move is the only change in this file that touches no import at all.
	void EditorAssetManager::ApplyMove(AssetHandle handle, std::string_view newPath)
	{
		const std::string path(newPath);
		UpdateAssetMetadata(handle, [path](AssetMetadata& metadata) { metadata.Path = path; });

		// A sub-asset's path is its parent's plus its key (section 4.2.3), so it
		// follows the parent.
		for (const auto& [subHandle, metadata] : GetAllMetadata())
		{
			if (metadata.Parent != handle) continue;
			const std::string subPath = path + "#" + metadata.SubAssetKey;
			UpdateAssetMetadata(subHandle, [subPath](AssetMetadata& entry) { entry.Path = subPath; });
		}
	}

	// Section 4.7 step 3. The `.meta` carries the handle and the settings, so this
	// is where a `git pull`, a text editor or a script that rewrote it lands.
	void EditorAssetManager::ApplyMetaChange(const std::filesystem::path& relative)
	{
		const std::filesystem::path metaPath = m_AssetsDirectory / relative;
		const Result<AssetMetaFile> onDisk = AssetMetaFile::ReadFile(metaPath);
		// A `.meta` that cannot be read is section 4.8's business, and the scan is
		// where it is dealt with: it renames the file aside and writes a fresh one.
		if (onDisk.IsError()) return;

		const std::string sourceRelative = std::filesystem::relative(SourcePathForMeta(metaPath), m_AssetsDirectory).generic_string();
		const AssetHandle handle = FindAssetByPath(sourceRelative);
		if (!handle.IsValid()) return; // An orphan `.meta`; the scan reports it.
		const AssetMetadata* metadata = GetMetadata(handle);
		if (metadata == nullptr) return;

		const AssetMetaFile& fresh = onDisk.GetValue();
		if (fresh.Handle.IsValid() && fresh.Handle != metadata->Handle)
		{
			if (GetMetadata(fresh.Handle) != nullptr) return; // Already registered elsewhere.

			// A changed handle is a remove and an add: the old entry loses its object
			// and its graph edges, and the new handle takes the path.
			UnloadAsset(handle);
			ForgetDependencies(handle);
			BS_CORE_INFO_TAG(
				"Asset", "'{}' changed its handle to {}; the old references break", sourceRelative, AssetHandleToString(fresh.Handle));

			AssetMetadata rehome;
			rehome.Handle = fresh.Handle;
			rehome.Path = sourceRelative;
			rehome.Type = metadata->Type;
			rehome.ImporterVersion = fresh.ImporterVersion;
			rehome.Settings = fresh.Settings;
			rehome.SourceHash = metadata->SourceHash;
			rehome.State = AssetState::NotLoaded;
			RegisterMetadata(std::move(rehome));
			// NOTE (M4.11): the sub-asset keys of a hand-edited `.meta` are not
			// re-homed here; a MoveAsset call (section 4.3.1) carries them when the
			// authoring operations land in M9.
			return;
		}

		if (fresh.Settings == metadata->Settings && fresh.ImporterVersion == metadata->ImporterVersion) return;

		UpdateAssetMetadata(handle,
			[&fresh](AssetMetadata& entry)
			{
				entry.Settings = fresh.Settings;
				entry.ImporterVersion = fresh.ImporterVersion;
			});

		// A type with no importer cannot be re-imported, and asking anyway would log
		// an Error for a file the build simply cannot read.
		if (FindImporter(metadata->Type) == nullptr) return;
		ImportAsyncInternal(handle, IsAssetLoaded(handle));
	}

	std::vector<AssetHandle> EditorAssetManager::GetAssetDependencies(AssetHandle handle)
	{
		// Section 4.3.1: Preload walks the dependency graph, so an asset whose
		// material references a texture imports the texture first.
		if (const auto found = m_Dependencies.find(handle); found != m_Dependencies.end()) return found->second;
		return {};
	}

	void EditorAssetManager::OnFilesChanged(const FileChangeBatch& batch)
	{
		// Section 4.7 step 5: a source that is only touched, or rewritten with the
		// same bytes, changes nothing.
		const auto reloadIfChanged = [this](const std::filesystem::path& relative)
		{
			if (relative.extension() == ".meta")
			{
				ApplyMetaChange(relative);
				return;
			}
			const AssetHandle handle = FindAssetByPath(relative.generic_string());
			if (!handle.IsValid())
			{
				BS_CORE_WARN_TAG("Asset", "'{}' changed on disk but is not an asset", relative.generic_string());
				return;
			}
			const AssetMetadata* metadata = GetMetadata(handle);
			if (metadata == nullptr) return;

			const uint64_t hash = SourceHashOf(m_AssetsDirectory / relative);
			if (hash == metadata->SourceHash) return;

			if (IsAssetLoaded(handle))
			{
				ImportAsyncInternal(handle, true);
				return;
			}
			// Step 5: an asset nobody holds is simply not loaded, so the next
			// UpdateImports imports the new source. The hash follows the file so the
			// next scan does not report the same change again.
			UpdateAssetMetadata(handle, [hash](AssetMetadata& updated) { updated.SourceHash = hash; });
		};

		const auto handleOf = [this](const std::filesystem::path& relative)
		{
			const AssetHandle handle = FindAssetByPath(relative.generic_string());
			if (!handle.IsValid()) BS_CORE_WARN_TAG("Asset", "'{}' changed on disk but is not an asset", relative.generic_string());
			return handle;
		};

		// Section 4.7 step 2: a source and its `.meta` that left under one name and
		// arrived under another are a move, not a delete and an add. The batch is
		// matched before anything is processed, so the Added half is not read as a
		// new asset and the Removed half does not mark the entry Missing.
		std::map<AssetHandle, std::filesystem::path> moves;
		std::set<std::string> removed;
		for (const std::filesystem::path& relative : batch.Removed)
			removed.insert(relative.generic_string());
		for (const std::filesystem::path& relative : batch.Added)
		{
			const std::filesystem::path source = m_AssetsDirectory / relative;
			if (AssetMetaFile::TypeForExtension(source) == AssetType::None) continue;
			const Result<AssetMetaFile> meta = AssetMetaFile::ReadFile(MetaPathFor(source));
			if (meta.IsError() || !meta.GetValue().Handle.IsValid()) continue;

			const AssetHandle handle = meta.GetValue().Handle;
			const AssetMetadata* previous = GetMetadata(handle);
			const std::string newPath = relative.generic_string();
			if (previous == nullptr || previous->Path == newPath) continue;
			// The old path has to be one the batch removed, or this is a copy rather
			// than a move and both assets keep their own entry.
			if (!removed.contains(previous->Path)) continue;
			moves.emplace(handle, relative);
		}
		for (const auto& [handle, destination] : moves)
		{
			ApplyMove(handle, destination.generic_string());
		}

		for (const std::filesystem::path& relative : batch.Added)
		{
			const std::filesystem::path source = m_AssetsDirectory / relative;
			const AssetType type = AssetMetaFile::TypeForExtension(source);
			if (type == AssetType::None) continue;

			const std::filesystem::path metaPath = MetaPathFor(source);
			AssetMetaFile meta;
			if (const Result<AssetMetaFile> read = AssetMetaFile::ReadFile(metaPath); read.IsOk())
			{
				meta = read.GetValue();
			}
			else
			{
				// Step 4: a new file with no `.meta` of its own gets one with a
				// fresh handle and the default settings.
				meta.Handle = UUID();
				meta.Type = type;
				if (const Result<void> written = meta.WriteFile(metaPath); written.IsError())
				{
					BS_CORE_ERROR_TAG("Asset", "Could not write '{}': {}", FileSystem::ToUtf8(metaPath), written.GetError().Message);
					continue;
				}
				BS_CORE_INFO_TAG("Asset", "Created meta for '{}'", relative.generic_string());
			}

			if (moves.contains(meta.Handle)) continue; // Applied above as a move.

			// An Added whose handle the registry already knows is not a new asset:
			// the watcher debounces, so a file written and rewritten inside one
			// window arrives as a single Added. What the manager has to do about it
			// is the same as for a modification.
			if (GetMetadata(meta.Handle) != nullptr)
			{
				reloadIfChanged(relative);
				continue;
			}

			AssetMetadata metadata;
			metadata.Handle = meta.Handle;
			metadata.Path = relative.generic_string();
			metadata.Type = type;
			metadata.ImporterVersion = meta.ImporterVersion;
			metadata.Settings = meta.Settings;
			metadata.SourceHash = SourceHashOf(source);
			metadata.State = AssetState::NotLoaded;
			// Registration does not import: the next UpdateImports picks the asset
			// up like any other entry the scan registered.
			// NOTE (M4.8): a Script is validated immediately instead.
			const AssetHandle registered = metadata.Handle;
			RegisterMetadata(std::move(metadata));
			SetDependencies(registered, ScanJsonDependencies(type, source));
		}

		for (const std::filesystem::path& relative : batch.Modified)
		{
			reloadIfChanged(relative);
		}

		for (const std::filesystem::path& relative : batch.Removed)
		{
			const AssetHandle handle = handleOf(relative);
			if (!handle.IsValid()) continue;
			if (moves.contains(handle)) continue; // The entry moved; see above.
			// Step 8: the `.meta` stays on disk (the user may be mid-move) and the
			// object goes, so later GetAsset calls serve the error asset.
			UnloadAsset(handle);
			ForgetDependencies(handle);
			BS_CORE_INFO_TAG("Asset", "'{}' is gone; the asset is missing", relative.generic_string());
		}
	}

	Result<AssetHandle> EditorAssetManager::CreateAsset(AssetType type, std::string_view assetsRelativePath, const Json::Document& data)
	{
		if (type != AssetType::Material && type != AssetType::Scene && type != AssetType::Prefab)
		{
			// Section 5.6.2 step 2 names this as where a prefab asset is written, so
			// a Prefab belongs here next to the scene: both are editor documents.
			// A Folder writes no file at all.
			return MakeError(ErrorCode::UnsupportedFormat, "this build cannot create a {}", AssetTypeToString(type));
		}

		const std::filesystem::path source = m_AssetsDirectory / FileSystem::FromUtf8(assetsRelativePath);
		if (FileSystem::Exists(source)) return MakeError(ErrorCode::AlreadyExists, "'{}' already exists", assetsRelativePath);

		// The `.meta` carries the handle, so it is made before the file: an
		// asset whose document is rejected leaves no half-written file.
		AssetMetaFile meta;
		meta.Handle = UUID();
		meta.Type = type;

		const Result<AssetHandle> handle = WriteByType(type, source, data, meta);
		if (handle.IsError()) return handle;

		AssetMetadata metadata;
		metadata.Handle = handle.GetValue();
		metadata.Path = std::string(assetsRelativePath);
		metadata.Type = type;
		// The importer version the `.meta` was just written with has to be
		// recorded here as well. `AssetMetadata` defaults it to 0 while an
		// `AssetMetaFile` defaults to 1, so leaving it out makes the registry and
		// the file disagree forever: section 4.7 step 3 compares the two, sees a
		// difference on every `.meta` event this write caused, and re-imports the
		// asset a second time.
		metadata.ImporterVersion = meta.ImporterVersion;
		metadata.Settings = meta.Settings;
		metadata.SourceHash = SourceHashOf(source);
		metadata.State = AssetState::NotLoaded;
		RegisterMetadata(std::move(metadata));

		// A type with an importer is imported straight away: an asset the caller was
		// just handed a handle for has to be usable, and section 5.6.2 step 2 hands
		// the prefab straight to `Scene::InstantiatePrefab` through the RPC that
		// created it. A type with no importer is left alone, for the reason
		// SetAssetData gives.
		if (FindImporter(type) != nullptr)
		{
			ImportAsyncInternal(handle.GetValue(), true);
			// Section 4.4 step 2: the CPU half of an import runs on the worker pool,
			// so the job is finished by a later pump. Starting it here is what makes
			// the next frame's pump enough rather than the next scan's.
		}
		return handle;
	}

	Result<AssetHandle> EditorAssetManager::WriteScriptSource(const std::string_view assetsRelativePath, const std::string_view source)
	{
		const std::filesystem::path sourcePath = m_AssetsDirectory / FileSystem::FromUtf8(assetsRelativePath);
		if (!IsInsideAssetsDirectory(sourcePath))
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not inside the project's Assets directory", assetsRelativePath);

		const std::filesystem::path metaPath = MetaPathFor(sourcePath);
		AssetMetaFile meta;
		const bool isNew = !FileSystem::Exists(metaPath);
		if (isNew)
		{
			meta.Handle = UUID();
			meta.Type = AssetType::Script;
			// The version of the importer that will read it, so section 4.7 step 3's
			// comparison sees no difference and does not re-import a second time.
			if (const Importer* importer = FindImporter(AssetType::Script)) meta.ImporterVersion = importer->GetVersion();
		}
		else
		{
			const Result<AssetMetaFile> existing = AssetMetaFile::ReadFile(metaPath);
			if (existing.IsError()) return MakeError(existing.GetError().Code, "{}", existing.GetError().Message);
			meta = existing.GetValue();
			if (meta.Type != AssetType::Script)
				return MakeError(
					ErrorCode::ValidationFailed, "'{}' is a {} rather than a script", assetsRelativePath, AssetTypeToString(meta.Type));
		}

		if (const Result<void> created = FileSystem::CreateDirectories(sourcePath.parent_path()); created.IsError())
			return MakeError(created.GetError().Code, "{}", created.GetError().Message);
		// Section 11.4.9: always written, atomically, which is what `WriteText` does.
		if (const Result<void> written = FileSystem::WriteText(sourcePath, source); written.IsError())
			return MakeError(written.GetError().Code, "could not write '{}'", FileSystem::ToUtf8(sourcePath));
		if (const Result<void> writtenMeta = meta.WriteFile(metaPath); writtenMeta.IsError())
			return MakeError(writtenMeta.GetError().Code, "{}", writtenMeta.GetError().Message);

		if (isNew)
		{
			AssetMetadata metadata;
			metadata.Handle = meta.Handle;
			metadata.Path = FileSystem::ToUtf8(std::filesystem::relative(sourcePath, m_AssetsDirectory));
			metadata.Type = AssetType::Script;
			metadata.ImporterVersion = meta.ImporterVersion;
			metadata.Settings = meta.Settings;
			metadata.SourceHash = SourceHashOf(sourcePath);
			metadata.State = AssetState::NotLoaded;
			// Registration does not import; the next UpdateImports picks the script up
			// like any other entry a scan registered.
			RegisterMetadata(std::move(metadata));
			return meta.Handle;
		}

		// The bytes changed, so the hash in the registry has to follow the file: left at
		// the old value, section 4.7 step 5 would see the same change again on the next
		// scan and import twice.
		const uint64_t hash = SourceHashOf(sourcePath);
		UpdateAssetMetadata(meta.Handle, [hash](AssetMetadata& entry) { entry.SourceHash = hash; });
		if (IsAssetLoaded(meta.Handle) && FindImporter(AssetType::Script) != nullptr)
		{
			if (HasRunningImport(meta.Handle))
				m_ReloadRequested.push_back(meta.Handle);
			else
				ImportAsyncInternal(meta.Handle, true);
			PumpImports();
		}
		return meta.Handle;
	}

	uint64_t EditorAssetManager::Reimport(AssetHandle handle, const Json::Document& settings)
	{
		const AssetMetadata* metadata = GetMetadata(handle);
		if (metadata == nullptr) return 0;
		if (metadata->State == AssetState::Missing)
		{
			BS_CORE_WARN_TAG("Asset", "Asset '{}' is missing (handle {})", metadata->Path, AssetHandleToString(handle));
			return 0;
		}

		const std::filesystem::path source = m_AssetsDirectory / FileSystem::FromUtf8(metadata->Path);
		const Result<AssetMetaFile> existing = AssetMetaFile::ReadFile(MetaPathFor(source));
		if (existing.IsError())
		{
			BS_CORE_ERROR_TAG("Asset", "Cannot reimport '{}': its meta cannot be read", metadata->Path);
			return 0;
		}

		AssetMetaFile meta = existing.GetValue();
		// Section 11.4.7: a merge patch, so a field the patch names replaces and one it
		// leaves out keeps the value the `.meta` had.
		if (!settings.is_null() && !settings.empty())
		{
			const Result<Json::Document> merged = Json::MergePatch(meta.Settings, settings);
			if (merged.IsError())
			{
				BS_CORE_ERROR_TAG("Asset", "Cannot reimport '{}': {}", metadata->Path, merged.GetError().Message);
				return 0;
			}
			meta.Settings = merged.GetValue();
		}

		const Result<void> written = meta.WriteFile(MetaPathFor(source));
		if (written.IsError())
		{
			BS_CORE_ERROR_TAG("Asset", "Cannot reimport '{}': its meta cannot be written", metadata->Path);
			return 0;
		}

		// The registry follows the file. `UpdateAssetMetadata` rather than
		// `RegisterMetadata`, because an asset that is loaded keeps its object and only
		// its metadata changes (section 4.7's hot reload).
		(void)UpdateAssetMetadata(handle,
			[&meta](AssetMetadata& entry)
			{
				entry.Settings = meta.Settings;
				entry.ImporterVersion = meta.ImporterVersion;
			});

		return ImportAsyncInternal(handle, IsAssetLoaded(handle));
	}

	Result<EditorAssetManager::ExternalImport> EditorAssetManager::ImportExternalFile(const std::filesystem::path& source,
		const std::string_view destination, const std::string_view name, const Json::Document& settings, const bool overwrite)
	{
		if (!FileSystem::Exists(source) || FileSystem::IsDirectory(source))
		{
			return MakeError(ErrorCode::NotFound, "'{}' is not a file", FileSystem::ToUtf8(source));
		}

		const AssetType type = AssetMetaFile::TypeForExtension(source);
		if (type == AssetType::None)
		{
			// Section 11.4.7 answers a bad extension with `ValidationFailed`, not with the
			// engine's `UnsupportedFormat`: nothing was written yet, so the caller's request
			// is what is wrong.
			return MakeError(ErrorCode::ValidationFailed, "'{}' has an extension the editor does not import", FileSystem::ToUtf8(source));
		}

		std::filesystem::path folder = m_AssetsDirectory;
		if (!destination.empty()) folder = folder / FileSystem::FromUtf8(destination);
		if (!IsInsideAssetsDirectory(folder))
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not inside the project's Assets folder", std::string(destination));
		}

		// Section 11.4.7: the target keeps the source's extension whether the caller named
		// the file or not, so `import` of `Logo.png` as `Logo` is `Logo.png` and not `Logo`.
		std::filesystem::path target = folder / FileSystem::FromUtf8(name.empty() ? FileSystem::ToUtf8(source.filename()) : name);
		if (target.extension().empty()) target += source.extension();

		const Result<void> created = FileSystem::CreateDirectories(folder);
		if (created.IsError())
		{
			return MakeError(created.GetError().Code, "'{}' cannot be created", FileSystem::ToUtf8(folder));
		}

		const std::filesystem::path metaPath = MetaPathFor(target);
		const bool hasMeta = FileSystem::Exists(metaPath);
		if (hasMeta && !overwrite)
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' already exists; pass Overwrite to replace it",
				FileSystem::ToUtf8(std::filesystem::relative(target, m_AssetsDirectory)));
		}
		if (FileSystem::Exists(target) && !overwrite)
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' already exists; pass Overwrite to replace it",
				FileSystem::ToUtf8(std::filesystem::relative(target, m_AssetsDirectory)));
		}

		// The copy first: a `.meta` for a file that never arrived would register an asset
		// with no source, which the next scan retires.
		const Result<void> copied = FileSystem::Copy(source, target, true);
		if (copied.IsError())
		{
			return MakeError(copied.GetError().Code, "'{}' cannot be copied into the project", FileSystem::ToUtf8(target));
		}

		const std::string relative = FileSystem::ToUtf8(std::filesystem::relative(target, m_AssetsDirectory));
		AssetHandle handle = AssetHandle(0);
		if (hasMeta)
		{
			// Section 11.4.7: an overwrite keeps the handle and the `.meta`'s other
			// records, so every reference to the asset survives it.
			const Result<AssetMetaFile> existing = AssetMetaFile::ReadFile(metaPath);
			if (existing.IsError())
			{
				return MakeError(existing.GetError().Code, "{}", existing.GetError().Message);
			}
			handle = existing.GetValue().Handle;
			if (!settings.is_null() && !settings.empty())
			{
				const Result<Json::Document> merged = Json::MergePatch(existing.GetValue().Settings, settings);
				if (merged.IsError())
				{
					return MakeError(merged.GetError().Code, "{}", merged.GetError().Message);
				}
				AssetMetaFile meta = existing.GetValue();
				meta.Settings = merged.GetValue();
				const Result<void> written = meta.WriteFile(metaPath);
				if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
			}
		}
		else
		{
			AssetMetaFile meta;
			meta.Handle = UUID();
			meta.Type = type;
			if (!settings.is_null() && !settings.empty())
			{
				const Result<Json::Document> merged = Json::MergePatch(meta.Settings, settings);
				if (merged.IsError()) return MakeError(merged.GetError().Code, "{}", merged.GetError().Message);
				meta.Settings = merged.GetValue();
			}
			const Result<void> written = meta.WriteFile(metaPath);
			if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);

			AssetMetadata metadata;
			metadata.Handle = meta.Handle;
			metadata.Path = relative;
			metadata.Type = type;
			// As in `CreateAsset`: the `.meta` defaults the importer version to 1 while
			// `AssetMetadata` defaults it to 0, and leaving the two apart makes the next
			// scan see a difference and import a second time.
			metadata.ImporterVersion = meta.ImporterVersion;
			metadata.Settings = meta.Settings;
			metadata.SourceHash = SourceHashOf(target);
			metadata.State = AssetState::NotLoaded;
			handle = meta.Handle;
			RegisterMetadata(std::move(metadata));
		}

		ExternalImport imported;
		imported.Handle = handle;
		imported.AssetsRelativePath = relative;
		imported.Job = ImportAsyncInternal(handle, false);
		if (imported.Job == 0)
		{
			// `ImportAsyncInternal` has already marked the entry Failed and logged why.
			BS_CORE_ERROR_TAG("Asset", "Import of '{}' could not start", relative);
		}
		return imported;
	}

	std::filesystem::path EditorAssetManager::MetaPathOf(const std::filesystem::path& source) const
	{
		return MetaPathFor(source);
	}

	bool EditorAssetManager::IsInsideAssetsDirectory(const std::filesystem::path& path) const
	{
		// FileSystem::ToUtf8 gives generic separators on every platform, so this is
		// one string test plus the boundary check that keeps a sibling directory
		// named "AssetsOther" out of "Assets".
		const std::string base = FileSystem::ToUtf8(m_AssetsDirectory);
		const std::string text = FileSystem::ToUtf8(path);
		if (text == base) return true;
		return text.size() > base.size() && text.starts_with(base) && text[base.size()] == '/';
	}

	AssetHandle EditorAssetManager::FindAssetByFsPath(const std::filesystem::path& path) const
	{
		const std::string base = FileSystem::ToUtf8(m_AssetsDirectory);
		std::string text = FileSystem::ToUtf8(path);
		if (text.size() > base.size() && text.starts_with(base) && text[base.size()] == '/')
		{
			text = text.substr(base.size() + 1);
		}
		return FindAssetByPath(text);
	}

	Result<void> EditorAssetManager::MoveSource(const std::filesystem::path& from, const std::filesystem::path& to)
	{
		if (!m_Project) return MakeError(ErrorCode::NotFound, "no project is open");
		if (from.empty() || to.empty()) return MakeError(ErrorCode::InvalidArgument, "MoveSource: the paths are empty");

		const std::filesystem::path absoluteFrom = std::filesystem::absolute(from);
		const std::filesystem::path absoluteTo = std::filesystem::absolute(to);
		if (!FileSystem::Exists(absoluteFrom))
		{
			return MakeError(ErrorCode::FileNotFound, "MoveSource: '{}' does not exist", FileSystem::ToUtf8(absoluteFrom));
		}
		if (FileSystem::Exists(absoluteTo))
		{
			return MakeError(ErrorCode::AlreadyExists, "MoveSource: '{}' already exists", FileSystem::ToUtf8(absoluteTo));
		}

		// The destination has to be inside `Assets/`, or the move would take an
		// asset out of the project and leave its `.meta` behind.
		if (!IsInsideAssetsDirectory(absoluteTo))
		{
			return MakeError(
				ErrorCode::InvalidArgument, "MoveSource: '{}' is outside the assets directory", FileSystem::ToUtf8(absoluteTo));
		}

		// Section 4.1: the sidecar travels with the source. Both moves happen
		// before the rescan, so a scan never sees a source without its `.meta` and
		// regenerates a handle for it.
		Result<void> movedSource = FileSystem::Move(absoluteFrom, absoluteTo);
		if (movedSource.IsError()) return movedSource;

		const std::filesystem::path metaFrom = MetaPathFor(absoluteFrom);
		const std::filesystem::path metaTo = MetaPathFor(absoluteTo);
		if (FileSystem::Exists(metaFrom))
		{
			const Result<void> movedMeta = FileSystem::Move(metaFrom, metaTo);
			if (movedMeta.IsError())
			{
				// Put the source back rather than leave an asset without its sidecar.
				(void)FileSystem::Move(absoluteTo, absoluteFrom);
				return movedMeta;
			}
		}

		// A file whose extension is not an asset's needs no rescan. A folder does: what moved
		// with it are assets whose paths changed, and a registry that still indexes the old
		// ones resolves references to files that are not there.
		const bool rescanned = FileSystem::IsDirectory(absoluteTo) || AssetMetaFile::TypeForExtension(absoluteTo) != AssetType::None;
		if (rescanned) Refresh();

		// A move of something already loaded is the one case the rescan cannot fix on its
		// own: `RegisterMetadata` keeps a cached object's metadata whole, so the entry keeps
		// the path the file no longer has and the new one is not indexed at all. Section 4.1
		// says a move keeps the handle, so what has to follow it is the path -- of every asset
		// that moved, which for a folder is everything under it.
		std::vector<std::filesystem::path> movedFiles;
		movedFiles.push_back(absoluteTo);
		if (FileSystem::IsDirectory(absoluteTo))
		{
			movedFiles.clear();
			if (const Result<std::vector<DirectoryEntry>> listing = FileSystem::ListDirectory(absoluteTo, true); listing.IsOk())
			{
				for (const DirectoryEntry& file : listing.GetValue())
				{
					if (!file.IsDirectory && AssetMetaFile::TypeForExtension(file.Path) != AssetType::None) movedFiles.push_back(file.Path);
				}
			}
		}

		for (const std::filesystem::path& movedFile : movedFiles)
		{
			const Result<AssetMetaFile> movedMeta = AssetMetaFile::ReadFile(MetaPathFor(movedFile));
			if (movedMeta.IsError()) continue;
			const AssetHandle handle = movedMeta.GetValue().Handle;
			const std::string path = FileSystem::ToUtf8(std::filesystem::relative(movedFile, m_AssetsDirectory));
			uint64_t hash = 0;
			if (const Result<uint64_t> hashed = FileSystem::HashFile(movedFile); hashed.IsOk()) hash = hashed.GetValue();
			(void)UpdateAssetMetadata(handle,
				[path, hash](AssetMetadata& entry)
				{
					entry.Path = path;
					entry.SourceHash = hash;
				});
		}
		return {};
	}

	Result<void> EditorAssetManager::TrashSource(const std::filesystem::path& path)
	{
		if (path.empty()) return MakeError(ErrorCode::InvalidArgument, "TrashSource: the path is empty");

		const std::filesystem::path absolute = std::filesystem::absolute(path);
		if (!FileSystem::Exists(absolute))
		{
			return MakeError(ErrorCode::FileNotFound, "TrashSource: '{}' does not exist", FileSystem::ToUtf8(absolute));
		}
		if (!IsInsideAssetsDirectory(absolute))
		{
			return MakeError(ErrorCode::InvalidArgument, "TrashSource: '{}' is outside the assets directory", FileSystem::ToUtf8(absolute));
		}

		// The OS trash, never a hard delete: the content browser's Delete goes
		// through here (03-CoreSystems.md section 3.14).
		Result<void> trashedSource = PlatformUtils::MoveToTrash(absolute);
		if (trashedSource.IsError()) return trashedSource;

		const std::filesystem::path metaPath = MetaPathFor(absolute);
		if (FileSystem::Exists(metaPath))
		{
			const Result<void> trashedMeta = PlatformUtils::MoveToTrash(metaPath);
			if (trashedMeta.IsError()) return trashedMeta;
		}

		// As in `MoveSource`: a folder's contents moved out of the project with it.
		const bool rescanned = FileSystem::IsDirectory(absolute) || AssetMetaFile::TypeForExtension(absolute) != AssetType::None;
		if (rescanned) Refresh();
		return {};
	}

	Result<void> EditorAssetManager::SetAssetData(AssetHandle handle, const Json::Document& data)
	{
		const AssetMetadata* metadata = GetMetadata(handle);
		if (metadata == nullptr) return MakeError(ErrorCode::NotFound, "asset {} does not exist", AssetHandleToString(handle));
		if (metadata->Type != AssetType::Material && metadata->Type != AssetType::Scene && metadata->Type != AssetType::Prefab)
		{
			// Section 5.6.5 step 4's save rewrites the prefab in place.
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a material, a scene or a prefab", metadata->Path);
		}

		const std::filesystem::path source = m_AssetsDirectory / FileSystem::FromUtf8(metadata->Path);
		const Result<AssetMetaFile> existing = AssetMetaFile::ReadFile(MetaPathFor(source));
		if (existing.IsError()) return MakeError(existing.GetError().Code, "{}", existing.GetError().Message);

		const Result<AssetHandle> written = WriteByType(metadata->Type, source, data, existing.GetValue());
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);

		// Section 4.3.1: writing the file is what makes the asset reload, so the
		// new bytes are in place and the import runs straight away. An import that
		// is already running is answered with its own result, which would be from
		// the bytes before this write, so that reload waits for it instead.
		//
		// A type with no importer registered is left alone: nothing holds a
		// derived object for it -- a scene is a document the editor reads itself
		// (10-Editor.md section 10.1.2) -- and asking for the import would fail it
		// with "no importer for asset type".
		// NOTE (M9): the scene importer of 04-AssetSystem.md section 4.4.5.
		const AssetHandle target = written.GetValue();
		if (IsAssetLoaded(target) && FindImporter(metadata->Type) != nullptr)
		{
			if (HasRunningImport(target))
				m_ReloadRequested.push_back(target);
			else
				ImportAsyncInternal(target, true);
			// Finished here rather than on a later pump: a caller that writes a document
			// and then reads the asset -- propagating a prefab into its instances in the
			// same command, say -- has to see the bytes it just wrote.
			FinishImport(target);
		}
		return {};
	}

	Result<AssetHandle> EditorAssetManager::WriteMaterialFile(
		const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta)
	{
		// The parameters go through the same document the importer reads, so a
		// material this writes and one it imports are the same thing. The document
		// keeps whatever the caller asked for and gains the defaults on the read
		// back, which is what asset.getData reports.
		const Result<MaterialParameters> parameters = AssetSerializer::MaterialParametersFrom(data);
		if (parameters.IsError()) return MakeError(parameters.GetError().Code, "{}", parameters.GetError().Message);

		auto material = CreateRef<Material>();
		material->SetParameters(parameters.GetValue());

		const Result<void> written = WriteSourceAtomically(sourcePath, AssetSerializer::MaterialDocument(material->GetParameters()), meta);
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		return meta.Handle;
	}

	Result<AssetHandle> EditorAssetManager::WriteByType(
		AssetType type, const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta)
	{
		if (type == AssetType::Scene) return WriteSceneFile(sourcePath, data, meta);
		if (type == AssetType::Prefab) return WritePrefabFile(sourcePath, data, meta);
		return WriteMaterialFile(sourcePath, data, meta);
	}

	Result<AssetHandle> EditorAssetManager::WritePrefabFile(
		const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta)
	{
		// Section 5.6.2: a prefab says what it is in `Format`, exactly as a scene
		// does, and everything past that is PrefabSystem's business.
		const Json::Document* format = Json::FindMember(data, "Format");
		if (format == nullptr) return MakeError(ErrorCode::ValidationFailed, "a prefab document has no Format");
		const Result<std::string> formatName = Json::ToString(*format, "/Format");
		if (formatName.IsError()) return MakeError(formatName.GetError().Code, "{}", formatName.GetError().Message);
		if (formatName.GetValue() != "Prefab")
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a prefab document", formatName.GetValue());

		const Result<void> written = WriteSourceAtomically(sourcePath, data, meta);
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		return meta.Handle;
	}

	Result<AssetHandle> EditorAssetManager::WriteSceneFile(
		const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta)
	{
		// Section 5.5.1: a scene file says what it is in `Format`. Everything past
		// this is the serializer's business -- it is what reads the file back, and
		// a document it cannot use fails then rather than half-written here.
		const Json::Document* format = Json::FindMember(data, "Format");
		if (format == nullptr) return MakeError(ErrorCode::ValidationFailed, "a scene document has no Format");
		const Result<std::string> formatName = Json::ToString(*format, "/Format");
		if (formatName.IsError()) return MakeError(formatName.GetError().Code, "{}", formatName.GetError().Message);
		if (formatName.GetValue() != "Scene")
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not a scene document", formatName.GetValue());

		const Result<void> written = WriteSourceAtomically(sourcePath, data, meta);
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);
		return meta.Handle;
	}

	Result<void> EditorAssetManager::WriteSourceAtomically(
		const std::filesystem::path& sourcePath, const Json::Document& data, const AssetMetaFile& meta)
	{
		const Result<void> created = FileSystem::CreateDirectories(sourcePath.parent_path());
		if (created.IsError()) return MakeError(created.GetError().Code, "{}", created.GetError().Message);

		// Written next to the target and moved over it: a crash mid-write leaves
		// the previous file rather than a truncated one (section 4.3.1's
		// "atomically").
		const std::filesystem::path temporary = FileSystem::FromUtf8(FileSystem::ToUtf8(sourcePath) + ".tmp");
		const Result<void> wrote = Json::WriteFile(temporary, data);
		if (wrote.IsError()) return MakeError(wrote.GetError().Code, "{}", wrote.GetError().Message);

		if (FileSystem::Exists(sourcePath))
		{
			const Result<void> removed = FileSystem::Remove(sourcePath);
			if (removed.IsError()) return MakeError(removed.GetError().Code, "{}", removed.GetError().Message);
		}
		const Result<void> moved = FileSystem::Move(temporary, sourcePath);
		if (moved.IsError()) return MakeError(moved.GetError().Code, "{}", moved.GetError().Message);

		const Result<void> writtenMeta = meta.WriteFile(MetaPathFor(sourcePath));
		if (writtenMeta.IsError()) return MakeError(writtenMeta.GetError().Code, "{}", writtenMeta.GetError().Message);
		return {};
	}
	void EditorAssetManager::CookDefaultSky()
	{
		if (m_Device == nullptr || m_Shaders == nullptr) return;

		Ref<EnvironmentMap> sky = GetAsset<EnvironmentMap>(AssetHandle(BuiltinAssets::EnvironmentDefaultSky));
		// Cooked once per process, from a file that ships with the engine and does not
		// change while it runs.
		if (sky == nullptr || sky->HasCubeData()) return;

		const std::filesystem::path source =
			PlatformUtils::GetExecutableDirectory() / "Resources" / "HDRIs" / FileSystem::FromUtf8("DefaultSky.hdr");
		const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(source);
		if (bytes.IsError())
		{
			BS_CORE_WARN("the built-in sky is missing: {} (section 4.9 ships it with the engine)", FileSystem::ToUtf8(source));
			return;
		}

		// The CPU half is the environment map importer's, at the sizes the built-in
		// already carries (section 4.2.2) and the section 4.4.3 default clamp.
		const uint32_t radianceSize = sky->GetRadianceSize();
		const uint32_t prefilteredSize = sky->GetPrefilteredSize();
		SanitiseReport report;
		// The extension picks the decoder, exactly as it does for a file the user
		// imports (section 4.4.2), so the built-in may ship as a Radiance or an OpenEXR
		// file without this function knowing which.
		const std::string extension = FileSystem::ToUtf8(source.extension());
		Result<DecodedRadiance> decoded =
			EnvironmentMapImporter::DecodeRadiance(bytes.GetValue(), extension, /*fireflyClamp =*/64.0f, report);
		if (decoded.IsError())
		{
			BS_CORE_WARN("the built-in sky could not be decoded: {}", decoded.GetError().Message);
			return;
		}

		// Section 4.6.4: an engine resource's derived data lives beside the binary,
		// never inside a project's Cache. The key is over the file's bytes, which is
		// the only thing that can change under a shipped engine resource.
		const std::filesystem::path engineCache = PlatformUtils::GetExecutableDirectory() / FileSystem::FromUtf8("EngineCache");
		DerivedDataCache cache(engineCache);

		DerivedDataKeyInputs keyInputs;
		keyInputs.Type = AssetType::EnvironmentMap;
		keyInputs.ImporterVersion = 1;
		const Result<uint64_t> sourceHash = FileSystem::HashFile(source);
		if (sourceHash.IsError())
		{
			BS_CORE_WARN("the built-in sky could not be hashed: {}", sourceHash.GetError().Message);
			return;
		}
		keyInputs.SourceHash = sourceHash.GetValue();
		const uint64_t key = ComputeDerivedDataKey(keyInputs);

		std::vector<DerivedDataBlob> cached;
		std::vector<uint8_t> blob;
		if (cache.Read(key, cached) == DerivedDataReadResult::Hit && !cached.empty())
		{
			blob = std::move(cached.front().Data);
		}
		else
		{
			const RadianceImage image{ decoded.GetValue().Width, decoded.GetValue().Height,
				std::span<const float>(decoded.GetValue().Rgb) };
			Result<std::vector<uint8_t>> cooked = CookEnvironmentMapBlob(*m_Device, *m_Shaders, image, radianceSize, prefilteredSize);
			if (cooked.IsError())
			{
				BS_CORE_WARN("the built-in sky could not be cooked: {}", cooked.GetError().Message);
				return;
			}
			blob = std::move(cooked).GetValue();

			DerivedDataBlob entry;
			entry.Handle = AssetHandle(BuiltinAssets::EnvironmentDefaultSky);
			entry.Type = AssetType::EnvironmentMap;
			entry.Data = blob;
			const Result<void> written = cache.Write(key, std::span<const DerivedDataBlob>(&entry, 1));
			if (written.IsError())
			{
				BS_CORE_WARN("the built-in sky's cache entry could not be written: {}", written.GetError().Message);
			}
		}

		// Section 4.6.2 decodes the blob; the built-in registration of section 4.3.1 is
		// what keeps the handle, so the decoded contents go into the asset that is
		// already in the registry instead of replacing it.
		const AssetHandle handle = AssetHandle(BuiltinAssets::EnvironmentDefaultSky);
		Result<Ref<Asset>> object = AssetSerializer::Deserialize(AssetType::EnvironmentMap, handle, blob, m_Device);
		if (object.IsError())
		{
			BS_CORE_WARN("the built-in sky could not be loaded: {}", object.GetError().Message);
			return;
		}
		sky->ReplaceContents(*object.GetValue());
	}

} // namespace Basalt::Editor
