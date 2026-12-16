// The shared asset manager machinery, docs/design/04-AssetSystem.md section 4.3.
//
// The rule this file exists for is that a broken reference is visible without
// filling the log: a failed load serves the type's error asset and reports once
// per handle for the session, and a type mismatch is reported once as an error
// because it is a bug rather than a missing file.

#include "Basalt/Asset/AssetManagerBase.h"

#include <utility>

namespace Basalt
{
	namespace
	{
		// Section 4.2.1: `Model` is a container with no runtime class, so
		// `GetAsset` on a model handle returns its `Prefab` sub-asset. A Prefab
		// object therefore answers a Model expectation and nothing else does.
		bool TypesCompatible(AssetType expected, AssetType actual)
		{
			if (expected == actual) return true;
			return expected == AssetType::Model && actual == AssetType::Prefab;
		}
	} // namespace

	Ref<Asset> AssetManagerBase::GetAsset(AssetHandle handle)
	{
		if (!handle.IsValid())
		{
			// Section 4.3: handle 0 means "no asset" and is the only null.
			return nullptr;
		}
		if (!IsAssetHandleValid(handle))
		{
			// Without a registry entry there is no type, and so no error asset
			// that could stand in for it. Callers that know the type they want
			// use the typed form.
			if (ShouldReport(handle, LogLevel::Warn))
			{
				BS_CORE_WARN_TAG("Asset", "Asset {} is not known to this project or the mounted paks", AssetHandleToString(handle));
			}
			return nullptr;
		}
		return ResolveForType(handle, GetAssetType(handle));
	}

	Ref<Asset> AssetManagerBase::ResolveForType(AssetHandle handle, AssetType expected)
	{
		if (const auto cached = m_Cache.find(handle); cached != m_Cache.end())
		{
			if (TypesCompatible(expected, cached->second->GetAssetType()))
			{
				return cached->second;
			}
			// A type mismatch is a bug, not a missing asset: report it once and
			// hand back nothing rather than another type's stand-in.
			if (ShouldReport(handle, LogLevel::Error))
			{
				BS_CORE_ERROR_TAG("Asset", "Asset {} is a {}, not a {}", AssetHandleToString(handle),
					AssetTypeToString(cached->second->GetAssetType()), AssetTypeToString(expected));
			}
			return nullptr;
		}

		const auto metadata = m_Metadata.find(handle);
		if (metadata == m_Metadata.end())
		{
			// An unknown handle: serve what the caller asked for, so a material
			// reference to a deleted file draws the error material instead of
			// nothing at all.
			if (ShouldReport(handle, LogLevel::Warn))
			{
				BS_CORE_WARN_TAG("Asset", "Asset {} is not known to this project or the mounted paks", AssetHandleToString(handle));
			}
			return GetErrorAsset(expected);
		}

		if (metadata->second.State != AssetState::Loaded)
		{
			// Section 4.3: GetAsset loads synchronously. The subclass may fill
			// the metadata on the way, so the entry is looked up again.
			Ref<Asset> object = LoadAssetObject(handle);
			if (object)
			{
				if (!TypesCompatible(expected, object->GetAssetType()))
				{
					BS_CORE_ERROR_TAG("Asset", "Loaded asset {} as a {}, not a {}", AssetHandleToString(handle),
						AssetTypeToString(object->GetAssetType()), AssetTypeToString(expected));
					return nullptr;
				}
				object->SetHandle(handle);
				m_Cache[handle] = object;
				const auto refreshed = m_Metadata.find(handle);
				if (refreshed != m_Metadata.end())
				{
					refreshed->second.State = AssetState::Loaded;
					refreshed->second.LastError.clear();
				}
				return object;
			}
		}

		if (ShouldReport(handle, LogLevel::Warn))
		{
			BS_CORE_WARN_TAG("Asset", "Asset {} ({}) could not be loaded; serving the {} error asset", AssetHandleToString(handle),
				metadata->second.Path.empty() ? "<no path>" : metadata->second.Path, AssetTypeToString(expected));
		}
		const Ref<Asset> errorAsset = GetErrorAsset(expected);
		if (!errorAsset)
		{
			// Section 4.9: built-ins register their error assets first, so this
			// only happens before BuiltinAssets::Register has run.
			BS_CORE_ERROR_TAG("Asset", "No error asset is registered for type {}", AssetTypeToString(expected));
		}
		return errorAsset;
	}

	AssetType AssetManagerBase::GetAssetType(AssetHandle handle) const
	{
		const auto it = m_Metadata.find(handle);
		return it != m_Metadata.end() ? it->second.Type : AssetType::None;
	}

	const AssetMetadata* AssetManagerBase::GetMetadata(AssetHandle handle) const
	{
		const auto it = m_Metadata.find(handle);
		return it != m_Metadata.end() ? &it->second : nullptr;
	}

	AssetHandle AssetManagerBase::FindAssetByPath(std::string_view path) const
	{
		const auto it = m_PathIndex.find(std::string(path));
		return it != m_PathIndex.end() ? it->second : AssetHandle(0);
	}

	Ref<Asset> AssetManagerBase::GetErrorAsset(AssetType type) const
	{
		const auto it = m_ErrorAssets.find(type);
		return it != m_ErrorAssets.end() ? it->second : nullptr;
	}

	uint32_t AssetManagerBase::Preload(std::span<const AssetHandle> handles)
	{
		uint32_t failures = 0;
		std::unordered_set<AssetHandle> visited;
		for (const AssetHandle handle : handles)
		{
			PreloadRecursive(handle, visited, failures);
		}
		return failures;
	}

	void AssetManagerBase::PreloadRecursive(AssetHandle handle, std::unordered_set<AssetHandle>& visited, uint32_t& failures)
	{
		// A cycle between two materials, or a self-reference, must not loop.
		if (!handle.IsValid() || !visited.insert(handle).second)
		{
			return;
		}
		for (const AssetHandle dependency : GetAssetDependencies(handle))
		{
			PreloadRecursive(dependency, visited, failures);
		}
		if (m_Cache.contains(handle))
		{
			return;
		}
		if (!GetAsset(handle))
		{
			++failures;
		}
	}

	std::vector<AssetHandle> AssetManagerBase::GetAssetDependencies(AssetHandle handle)
	{
		// Section 4.3.1: the editor manager fills this from its dependency graph;
		// a manager without one has nothing to preload.
		(void)handle;
		return {};
	}

	void AssetManagerBase::RegisterAsset(Ref<Asset> asset, AssetMetadata metadata, AssetFlags flags)
	{
		BS_CORE_ASSERT(asset != nullptr, "RegisterAsset needs an asset object");
		BS_CORE_ASSERT(metadata.Handle.IsValid(), "RegisterAsset needs a non-zero handle");
		metadata.Type = asset->GetAssetType();
		asset->SetHandle(metadata.Handle);
		asset->SetFlags(flags);

		auto& entry = m_Metadata[metadata.Handle];
		if (!entry.Path.empty() && entry.Path != metadata.Path)
		{
			m_PathIndex.erase(entry.Path);
		}
		entry = std::move(metadata);
		if (!entry.Path.empty())
		{
			m_PathIndex[entry.Path] = entry.Handle;
		}
		m_Cache[entry.Handle] = std::move(asset);
		entry.State = AssetState::Loaded;
		entry.LastError.clear();
	}

	void AssetManagerBase::RegisterMetadata(AssetMetadata metadata)
	{
		BS_CORE_ASSERT(metadata.Handle.IsValid(), "RegisterMetadata needs a non-zero handle");
		BS_CORE_ASSERT(metadata.Type != AssetType::None, "RegisterMetadata needs an asset type");
		// A pak entry that is already registered keeps its loaded object and
		// its state; only the bookkeeping is refreshed.
		if (m_Cache.contains(metadata.Handle))
		{
			return;
		}

		auto& entry = m_Metadata[metadata.Handle];
		if (!entry.Path.empty() && entry.Path != metadata.Path)
		{
			m_PathIndex.erase(entry.Path);
		}
		entry = std::move(metadata);
		entry.State = AssetState::NotLoaded;
		if (!entry.Path.empty())
		{
			m_PathIndex[entry.Path] = entry.Handle;
		}
	}

	void AssetManagerBase::RegisterContainerAsset(AssetHandle handle, Ref<Asset> object)
	{
		BS_CORE_ASSERT(object != nullptr, "RegisterContainerAsset needs an object");
		BS_CORE_ASSERT(m_Metadata.contains(handle), "RegisterContainerAsset needs a registered handle");
		object->SetHandle(handle);
		AssetMetadata& entry = m_Metadata[handle];
		entry.State = AssetState::Loaded;
		entry.LastError.clear();
		m_Cache[handle] = std::move(object);
	}

	bool AssetManagerBase::ReplaceLoadedContents(AssetHandle handle, const Ref<Asset>& fresh, uint64_t sourceHash)
	{
		const auto cached = m_Cache.find(handle);
		if (cached == m_Cache.end() || cached->second == nullptr) return false;
		if (fresh == nullptr || cached->second->GetAssetType() != fresh->GetAssetType()) return false;

		cached->second->ReplaceContents(*fresh);

		const auto entry = m_Metadata.find(handle);
		if (entry != m_Metadata.end())
		{
			entry->second.SourceHash = sourceHash;
			entry->second.State = AssetState::Loaded;
			entry->second.LastError.clear();
		}
		return true;
	}

	void AssetManagerBase::UnloadAsset(AssetHandle handle)
	{
		m_Cache.erase(handle);
		const auto it = m_Metadata.find(handle);
		if (it == m_Metadata.end())
		{
			return;
		}
		// The metadata stays so FindAssetByPath and the asset browser keep
		// working; only the loaded object goes.
		it->second.State = AssetState::Missing;
	}

	bool AssetManagerBase::UpdateAssetMetadata(AssetHandle handle, const std::function<void(AssetMetadata&)>& edit)
	{
		const auto it = m_Metadata.find(handle);
		if (it == m_Metadata.end()) return false;

		const std::string previousPath = it->second.Path;
		edit(it->second);
		if (it->second.Path == previousPath) return true;

		if (!previousPath.empty()) m_PathIndex.erase(previousPath);
		if (!it->second.Path.empty()) m_PathIndex[it->second.Path] = handle;
		return true;
	}

	void AssetManagerBase::SetState(AssetHandle handle, AssetState state, std::string lastError)
	{
		const auto it = m_Metadata.find(handle);
		if (it == m_Metadata.end())
		{
			return;
		}
		it->second.State = state;
		it->second.LastError = std::move(lastError);
	}

	void AssetManagerBase::SetErrorAsset(AssetType type, Ref<Asset> asset)
	{
		m_ErrorAssets[type] = std::move(asset);
	}

	bool AssetManagerBase::ShouldReport(AssetHandle handle, LogLevel level)
	{
		// Bit 0 of the entry is "reported a warning" and bit 1 "reported an
		// error" for this handle, so both can happen without one hiding the
		// other.
		const uint8_t bit = level == LogLevel::Error ? 2u : 1u;
		uint8_t& reported = m_Reported[handle.GetValue()];
		if (reported & bit)
		{
			return false;
		}
		reported |= static_cast<uint8_t>(bit);
		return true;
	}
}
