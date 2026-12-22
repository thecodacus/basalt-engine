// RuntimeAssetManager: the asset manager a shipped game uses, docs/design/
// 04-AssetSystem.md section 4.3.2.
//
// It reads cooked blobs out of mounted .pak archives through
// AssetSerializer. There are no importers, no .meta files, no file watching
// and no derived-data cache: everything it serves was cooked at export time.
//
// Main thread only, like every asset manager.

#pragma once

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/FileSystem/PakArchive.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class VirtualFileSystem;

	class RuntimeAssetManager : public AssetManagerBase
	{
	public:
		// `device` uploads GPU resources during deserialization; null under
		// --null-gpu, where the CPU-side fields are filled and the GPU handles
		// stay null (section 4.10). Not owned.
		explicit RuntimeAssetManager(GraphicsDevice* device = nullptr, VirtualFileSystem* fileSystem = nullptr);
		~RuntimeAssetManager() override;

		RuntimeAssetManager(const RuntimeAssetManager&) = delete;
		RuntimeAssetManager& operator=(const RuntimeAssetManager&) = delete;

		// Opens and mounts the paks in order and registers the metadata of
		// every asset entry, so paths and types resolve before anything is
		// read. A handle present in several paks resolves to the last one
		// mounted.
		[[nodiscard]] Result<void> Initialize(std::span<const std::filesystem::path> pakPaths);

		// Drops every loaded object and closes the paks.
		void Shutdown();

	protected:
		[[nodiscard]] Ref<Asset> LoadAssetObject(AssetHandle handle) override;

		// A material's textures are its only dependencies; a prefab's and a
		// scene's references are followed by the exporter's closure, not here.
		[[nodiscard]] std::vector<AssetHandle> GetAssetDependencies(AssetHandle handle) override;

	private:
		// The mounted pak and entry for a handle, or false. Later mounts win.
		[[nodiscard]] bool FindEntry(AssetHandle handle) const;

		GraphicsDevice* m_Device = nullptr;
		// The application's file system, so the built-in default font can be baked
		// from the engine's own resource (section 4.9).
		VirtualFileSystem* m_FileSystem = nullptr;
		// Mount order; the back is the winner.
		std::vector<Ref<PakArchive>> m_Paks;
		// Handle -> (pak index, entry index). Indices rather than pointers, so
		// nothing dangles if the vector of paks is rebuilt.
		std::unordered_map<AssetHandle, std::pair<size_t, size_t>> m_EntryIndex;
	};
} // namespace Basalt
