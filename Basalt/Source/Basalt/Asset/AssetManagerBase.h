// The asset manager's shared machinery, docs/design/04-AssetSystem.md section
// 4.3.
//
// Everything that does not depend on where an asset comes from lives here: the
// metadata registry, the loaded-object cache, the dependency-aware preload, the
// "exactly one warning per handle per session" rule and the error-asset lookup.
// Where the bytes come from is the subclass's job (section 4.3.1 and 4.3.2):
// RuntimeAssetManager reads the engine and game paks plus the loose project,
// EditorAssetManager adds the importers.
//
// All of it runs on the main thread: the cache and the metadata map are not
// synchronised, and import work happens on the thread pool while the manager
// itself is only touched from the main thread (section 4.10).

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"

#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class VirtualFileSystem;
	class AssetManagerBase;

	namespace BuiltinAssets
	{
		void Register(AssetManagerBase& manager, GraphicsDevice* device, VirtualFileSystem* fileSystem);
	}

	// The base of the runtime and the editor asset managers.
	class AssetManagerBase
	{
	public:
		AssetManagerBase() = default;
		AssetManagerBase(const AssetManagerBase&) = delete;
		AssetManagerBase& operator=(const AssetManagerBase&) = delete;
		virtual ~AssetManagerBase() = default;

		// The untyped entry point: the registry decides the type. A non-zero
		// handle that is known but failed to load serves the type's error asset
		// and logs one Warn for the session; an unknown handle has no type, so
		// there is nothing to serve and it yields null (section 4.3). Use the
		// typed form when the caller knows what it wants, which is the common
		// case: that one falls back to the requested type's error asset even for
		// an unknown handle.
		[[nodiscard]] Ref<Asset> GetAsset(AssetHandle handle);

		// The typed form, implemented once in the base (section 4.3). Null only
		// for handle 0 and for a type mismatch: an asset that is not of type T
		// is a bug rather than a missing asset, so it logs one error and yields
		// null instead of quietly handing over another type's error asset. Every
		// other failure serves T's error asset with one Warn per handle.
		template<typename T>
		[[nodiscard]] Ref<T> GetAsset(AssetHandle handle)
		{
			if (!handle.IsValid())
			{
				return nullptr;
			}
			Ref<Asset> asset = ResolveForType(handle, T::GetStaticType());
			if (!asset || asset->GetAssetType() != T::GetStaticType())
			{
				return nullptr;
			}
			return std::static_pointer_cast<T>(asset);
		}

		[[nodiscard]] bool IsAssetHandleValid(AssetHandle handle) const { return m_Metadata.contains(handle); }

		[[nodiscard]] bool IsAssetLoaded(AssetHandle handle) const { return m_Cache.contains(handle); }

		// None when the handle is unknown.
		[[nodiscard]] AssetType GetAssetType(AssetHandle handle) const;

		// Null when the handle is unknown. The document is owned by the registry.
		[[nodiscard]] const AssetMetadata* GetMetadata(AssetHandle handle) const;

		// 0 when nothing in the project or the mounted paks is at that path.
		// Accepts "Prefabs/Block.prefab", "Models/Helmet.glb#Mesh:Helmet" and
		// "engine://Meshes/Cube", case-sensitively (section 4.3).
		[[nodiscard]] AssetHandle FindAssetByPath(std::string_view path) const;

		// Loads each handle and its dependencies, depth first, and returns how
		// many could not be loaded (section 4.3).
		uint32_t Preload(std::span<const AssetHandle> handles);

		// The section 4.8 object for a type, or null when BuiltinAssets has not
		// registered it. Built-ins are registered first at application start, so
		// a running engine always has them.
		[[nodiscard]] Ref<Asset> GetErrorAsset(AssetType type) const;

		// Every metadata entry in handle order: the editor's asset browser and
		// the RPC surface walk it.
		[[nodiscard]] const std::map<AssetHandle, AssetMetadata>& GetAllMetadata() const { return m_Metadata; }

	protected:
		// Load one asset object for a registered handle, or return null. The
		// subclass resolves the path, runs the importer and fills the object; the
		// base caches whatever comes back and marks the entry Loaded.
		virtual Ref<Asset> LoadAssetObject(AssetHandle handle) = 0;

		// The handles this asset needs first, for Preload. Empty by default.
		virtual std::vector<AssetHandle> GetAssetDependencies(AssetHandle handle);

		// Register an asset object and its metadata: the object takes the handle
		// from `metadata.Handle` and `flags`, the path is indexed and the object
		// is cached as Loaded. BuiltinAssets and the subclass's loader use it.
		void RegisterAsset(Ref<Asset> asset, AssetMetadata metadata, AssetFlags flags = AssetFlags::None);

		// Register metadata for an asset that is not loaded yet. The runtime
		// manager does this for every pak entry when a pak mounts, so paths,
		// types and validity answers work before anything is read (section
		// 4.3.2). A later RegisterAsset for the same handle replaces it.
		void RegisterMetadata(AssetMetadata metadata);

		// Drop a loaded object and mark the entry Missing. The metadata stays, so
		// FindAssetByPath keeps working.
		void UnloadAsset(AssetHandle handle);

		void SetState(AssetHandle handle, AssetState state, std::string lastError = {});

		// Section 4.7's hot reload: the editor edits fields of a registry entry
		// whose object is already loaded -- the path when the source file moved
		// behind its back, the settings when a `.meta` was edited by hand.
		// RegisterMetadata deliberately leaves a loaded asset alone, so these edits
		// get their own door. The object and the state are untouched either way, and
		// a changed Path is re-indexed here so FindAssetByPath follows it.
		// False for a handle the registry does not know.
		bool UpdateAssetMetadata(AssetHandle handle, const std::function<void(AssetMetadata&)>& edit);

		// Cache an object for a handle whose metadata keeps a container type.
		// Section 4.2.1: a Model is a container with no runtime class of its own,
		// so its handle resolves to its Prefab sub-asset while the metadata stays
		// a Model. Unlike RegisterAsset this does not rewrite the metadata's type.
		void RegisterContainerAsset(AssetHandle handle, Ref<Asset> object);

		// Give an error asset to a type, for BuiltinAssets::Register.
		void SetErrorAsset(AssetType type, Ref<Asset> asset);

		// Section 4.7 step 6: a reloaded asset keeps the object every holder has,
		// so `fresh`'s contents replace its own instead of a new object taking its
		// place. The entry goes back to Loaded and records `sourceHash`, the hash
		// of the source `fresh` was imported from.
		//
		// False when the handle holds no object or one of another type; the caller
		// then registers `fresh` the normal way, which is what a first import does.
		[[nodiscard]] bool ReplaceLoadedContents(AssetHandle handle, const Ref<Asset>& fresh, uint64_t sourceHash);

	private:
		// The one loading path: cache hit, load, or serve the error asset of
		// `expected`. `mismatchIsError` distinguishes the two entry points.
		[[nodiscard]] Ref<Asset> ResolveForType(AssetHandle handle, AssetType expected);

		// True the first time this handle is reported at this severity, so a
		// per-frame caller cannot fill the log (section 4.3: one Warn per handle
		// per session). A failed load and a type mismatch are reported
		// separately, because one is a missing file and the other is a bug.
		[[nodiscard]] bool ShouldReport(AssetHandle handle, Basalt::LogLevel level);

		// The recursive half of Preload, with a visited set so a dependency cycle
		// between two materials cannot loop forever.
		void PreloadRecursive(AssetHandle handle, std::unordered_set<AssetHandle>& visited, uint32_t& failures);

		// Built-ins register themselves before anything else (section 4.9).
		friend void BuiltinAssets::Register(AssetManagerBase&, GraphicsDevice*, VirtualFileSystem*);

		// Ordered by handle, so GetAllMetadata is stable for the editor.
		std::map<AssetHandle, AssetMetadata> m_Metadata;
		std::unordered_map<std::string, AssetHandle> m_PathIndex;
		std::unordered_map<AssetHandle, Ref<Asset>> m_Cache;
		// The handles already reported this session, per severity: a failed load
		// and a type mismatch are reported separately, because one is a missing
		// file and the other is a bug.
		std::unordered_map<uint64_t, uint8_t> m_Reported;
		std::map<AssetType, Ref<Asset>> m_ErrorAssets;
	};
}
