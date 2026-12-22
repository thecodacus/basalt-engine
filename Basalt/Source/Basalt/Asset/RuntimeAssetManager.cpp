// The runtime asset manager, docs/design/04-AssetSystem.md section 4.3.2.

#include "Basalt/Asset/RuntimeAssetManager.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"

#include <utility>

namespace Basalt
{
	RuntimeAssetManager::RuntimeAssetManager(GraphicsDevice* device, VirtualFileSystem* fileSystem)
		: m_Device(device),
		  m_FileSystem(fileSystem)
	{
	}

	RuntimeAssetManager::~RuntimeAssetManager()
	{
		Shutdown();
	}

	Result<void> RuntimeAssetManager::Initialize(std::span<const std::filesystem::path> pakPaths)
	{
		// Section 4.3: the error assets are always available, so a broken
		// reference in a cooked game still draws something. Built-ins are only
		// registered when nobody has already done it, because the application
		// does it for the editor and for a runtime that shares the manager.
		if (!GetErrorAsset(AssetType::Material))
		{
			BuiltinAssets::Register(*this, m_Device, m_FileSystem);
		}

		std::vector<Ref<PakArchive>> opened;
		opened.reserve(pakPaths.size());
		for (const std::filesystem::path& pakPath : pakPaths)
		{
			const Result<Ref<PakArchive>> pak = PakArchive::Open(pakPath);
			if (pak.IsError())
			{
				return MakeError(
					ErrorCode::FileNotFound, "could not open pak '{}': {}", FileSystem::ToUtf8(pakPath), pak.GetError().Message);
			}
			opened.push_back(pak.GetValue());
		}

		// The new paks replace the old ones wholesale: a re-mount is a fresh
		// registry view, not a merge.
		m_Paks = std::move(opened);
		m_EntryIndex.clear();

		for (size_t pakIndex = 0; pakIndex < m_Paks.size(); ++pakIndex)
		{
			const Ref<PakArchive>& pak = m_Paks[pakIndex];
			for (size_t entryIndex = 0; entryIndex < pak->GetEntries().size(); ++entryIndex)
			{
				const PakEntryInfo& entry = pak->GetEntries()[entryIndex];
				if (entry.IsRawFile)
				{
					// Raw-file entries are read through the VFS by path, never
					// as assets (section 4.6.3).
					continue;
				}
				AssetHandle handle(entry.Handle);
				if (entry.Type > static_cast<uint32_t>(AssetType::Script))
				{
					BS_CORE_WARN_TAG("Asset", "Pak entry '{}' has unknown asset type {}; skipping", entry.Path, entry.Type);
					continue;
				}
				AssetMetadata metadata;
				metadata.Handle = handle;
				metadata.Path = entry.Path;
				metadata.Type = static_cast<AssetType>(entry.Type);
				// A later mount overwrites an earlier one for the same handle,
				// which is what makes "the last pak mounted wins" true.
				RegisterMetadata(std::move(metadata));
				m_EntryIndex[handle] = { pakIndex, entryIndex };
			}
		}
		return {};
	}

	void RuntimeAssetManager::Shutdown()
	{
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
		m_EntryIndex.clear();
		m_Paks.clear();
	}

	bool RuntimeAssetManager::FindEntry(AssetHandle handle) const
	{
		const auto it = m_EntryIndex.find(handle);
		return it != m_EntryIndex.end();
	}

	Ref<Asset> RuntimeAssetManager::LoadAssetObject(AssetHandle handle)
	{
		if (!FindEntry(handle))
		{
			// Not in any mounted pak. The base reports it and serves the error
			// asset of the requested type.
			return nullptr;
		}
		const auto [pakIndex, entryIndex] = m_EntryIndex[handle];
		const Ref<PakArchive>& pak = m_Paks[pakIndex];
		const std::vector<PakEntryInfo>& entries = pak->GetEntries();
		if (pakIndex >= m_Paks.size() || entryIndex >= entries.size())
		{
			return nullptr;
		}
		const PakEntryInfo& entry = entries[entryIndex];

		const Result<std::vector<uint8_t>> blob = pak->Read(entry);
		if (blob.IsError())
		{
			SetState(handle, AssetState::Failed, blob.GetError().Message);
			return nullptr;
		}

		const AssetType type = static_cast<AssetType>(entry.Type);
		const Result<Ref<Asset>> asset = AssetSerializer::Deserialize(type, handle, blob.GetValue(), m_Device);
		if (asset.IsError())
		{
			BS_CORE_ERROR_TAG(
				"Asset", "Pak entry '{}' ({}) could not be decoded: {}", entry.Path, AssetHandleToString(handle), asset.GetError().Message);
			SetState(handle, AssetState::Failed, asset.GetError().Message);
			return nullptr;
		}
		return asset.GetValue();
	}

	std::vector<AssetHandle> RuntimeAssetManager::GetAssetDependencies(AssetHandle handle)
	{
		std::vector<AssetHandle> dependencies;
		if (GetAssetType(handle) != AssetType::Material)
		{
			// NOTE (M4.11): a prefab's and a scene's asset references are the
			// exporter's closure to compute (section 4.6.1); following them at
			// runtime would mean parsing the document on every Preload.
			return dependencies;
		}
		Ref<Asset> asset = GetAsset(handle);
		const Ref<Material> material = std::static_pointer_cast<Material>(asset);
		if (material == nullptr)
		{
			return dependencies;
		}
		const MaterialParameters& parameters = material->GetParameters();
		for (const AssetHandle texture : { parameters.BaseColorMap, parameters.MetallicRoughnessMap, parameters.NormalMap,
				 parameters.OcclusionMap, parameters.EmissiveMap })
		{
			if (texture.IsValid())
			{
				dependencies.push_back(texture);
			}
		}
		return dependencies;
	}
} // namespace Basalt
