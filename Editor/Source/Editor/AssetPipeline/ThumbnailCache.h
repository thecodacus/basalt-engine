// The content browser's thumbnails, docs/design/10-Editor.md section 10.3.5: a
// 256 px square per asset, at most two built per frame in the order they become
// visible, and cached as a PNG under `<project>/Cache/Thumbnails` named after the
// asset handle and the derived-data key of the asset (04-AssetSystem.md
// section 4.5). A changed asset gets a new key, so a stale thumbnail is never
// drawn.
//
// This file is the cache and the texture half of section 10.3.5: it holds the PNG
// files, decodes and downscales them, uploads what it decodes to the GPU and hands
// the ImGui backend a texture id. The rendered half -- meshes, materials, prefabs
// and environment maps drawn offscreen by a `ThumbnailRenderer` -- arrives with the
// next commit; until then those types have no thumbnail and the browser draws the
// icon of their type.
//
// The readback of a rendered thumbnail blocks the GPU, which the render loop of
// 06-Renderer.md section 6.2.7 forbids, so the rendered half will build its PNG on
// a worker thread from a copy of the frame rather than reading back here. The
// texture half needs no GPU wait: it decodes a file the importer already wrote.

#pragma once

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"

#include <nvrhi/nvrhi.h>

#include <filesystem>
#include <map>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
}

namespace Basalt::Editor
{
	class EditorAssetManager;

	class ThumbnailCache
	{
	public:
		// Section 10.3.5: 256 px square, at most two per frame.
		static constexpr uint32_t ThumbnailSize = 256;
		static constexpr size_t MaxBuiltPerFrame = 2;

		// `device` may be null under --null-gpu, in which case the cache decodes and
		// writes PNGs but holds no textures and every Get returns null.
		explicit ThumbnailCache(GraphicsDevice* device);
		~ThumbnailCache();

		ThumbnailCache(const ThumbnailCache&) = delete;
		ThumbnailCache& operator=(const ThumbnailCache&) = delete;

		// Points the cache at `<project>/Cache/Thumbnails` and forgets everything it
		// holds, which is what closing a project does. An empty path does the same.
		void SetDirectory(const std::filesystem::path& directory);
		[[nodiscard]] const std::filesystem::path& GetDirectory() const { return m_Directory; }

		// The texture to draw for `metadata`, or null when the asset has no thumbnail
		// yet -- a type this cache does not render, a file it cannot decode, or one
		// still in the queue. Asking again with a changed asset re-queues it.
		[[nodiscard]] nvrhi::ITexture* Get(EditorAssetManager& assets, const AssetMetadata& metadata);

		// Queues one thumbnail. Duplicates are collapsed, so a browser over a folder of
		// ten thousand files builds one thumbnail per asset and no more.
		void Request(EditorAssetManager& assets, const AssetMetadata& metadata);

		// Builds at most MaxBuiltPerFrame of the queue. Called once per frame by the
		// panel that draws the grid, which is what gives section 10.3.5's "in the
		// order they become visible".
		void Update();

		[[nodiscard]] bool Has(AssetHandle handle) const;
		[[nodiscard]] size_t PendingCount() const { return m_Pending.size(); }

		// Releases every texture. Safe to call twice.
		void Shutdown();

	private:
		struct Entry
		{
			nvrhi::TextureHandle Texture;
			// The derived-data key the thumbnail was built for.
			uint64_t Key = 0;
			uint32_t Width = 0;
			uint32_t Height = 0;
		};

		struct PendingItem
		{
			AssetMetadata Metadata;
			// The derived-data key of the request, so a thumbnail built for an older
			// version of the asset is never stored under the new one.
			uint64_t Key = 0;
			// The absolute source file, resolved when the request was made: the
			// metadata holds an assets-relative path and the shown folder may have
			// moved on by the time the queue is built.
			std::filesystem::path SourcePath;
			uint32_t Width = 0;
			uint32_t Height = 0;
			std::vector<uint8_t> Pixels;
		};

		// Section 10.3.5's file name: `<handle>-<key as 16 hex digits>.png`.
		[[nodiscard]] std::filesystem::path PathFor(const AssetMetadata& metadata, uint64_t key) const;

		// True for the types whose thumbnail is a downscaled copy of the source file.
		[[nodiscard]] static bool HasSourceImage(AssetType type);

		// Decodes the source file, downscales it into the square and writes the PNG.
		// Leaves the item's pixels empty when the file cannot produce a thumbnail.
		void Build(PendingItem& item);

		// Uploads an item's pixels and stores the entry under its key.
		bool Upload(const PendingItem& item);

		GraphicsDevice* m_Device;
		std::filesystem::path m_Directory;
		std::map<AssetHandle, Entry> m_Entries;
		std::vector<PendingItem> m_Pending;
	};
} // namespace Basalt::Editor
