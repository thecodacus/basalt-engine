#include "EditorAssetManager.h"

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"

#include <algorithm>
#include <set>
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

	Result<void> EditorAssetManager::Initialize(const Project& project, ThreadPool& pool, GraphicsDevice* device)
	{
		m_Project = &project;
		m_AssetsDirectory = project.GetAssetsDirectory();
		// Section 4.5: the cache lives next to the `.basalt` state folder, in
		// the project's own Cache directory, which is git-ignored.
		m_DerivedData.emplace(project.GetDirectory() / FileSystem::FromUtf8("Cache") / FileSystem::FromUtf8("DerivedData"));
		m_Device = device;
		m_Pool = &pool;

		// Section 4.3.1 step 1: the built-ins first, so the error assets of
		// section 4.8 always exist. Only when nobody registered them yet.
		if (!GetErrorAsset(AssetType::Material))
		{
			BuiltinAssets::Register(*this, m_Device);
		}

		// Step 2 registers the importers; NOTE (M4.5) that is the next asset
		// milestone, and until then a project asset has no importer to run.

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
		// NOTE (M4.4): cancel the import jobs and wait for them here.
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
		// NOTE (M4.4): counts the running import jobs.
		(void)m_Pool;
		return true;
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

			// Sub-assets come from the .meta; their path is the parent's plus
			// the key (section 4.1). A key that is not "<Type>:<Name>" or a null
			// handle cannot be registered, so it is reported and skipped instead
			// of tripping the registry's programmer-error asserts on a .meta the
			// user edited by hand.
			for (const auto& [key, subHandle] : entry.Meta.SubAssets)
			{
				const std::string::size_type separator = key.find(':');
				const AssetType subType = separator == std::string::npos ? AssetType::None : AssetTypeFromString(key.substr(0, separator));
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
		// NOTE (M4.5): run the importer for the handle and decode its blob.
		// Returning null makes the base serve the type's error asset and log one
		// Warn, which is the documented behaviour for an asset that cannot be
		// loaded yet.
		(void)handle;
		return nullptr;
	}
} // namespace Basalt::Editor
