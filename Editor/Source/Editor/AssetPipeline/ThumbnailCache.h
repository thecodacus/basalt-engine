// The content browser's thumbnails, docs/design/10-Editor.md section 10.3.5: a
// 256 px square per asset, at most two built per frame in the order they become
// visible, and cached as a PNG under `<project>/Cache/Thumbnails` named after the
// asset handle and the derived-data key of the asset (04-AssetSystem.md
// section 4.5). A changed asset gets a new key, so a stale thumbnail is never
// drawn.
//
// This file is the cache: it holds the PNG files, decodes and downscales the ones
// whose asset has a source image, uploads what it built to the GPU and hands the
// ImGui backend a texture id. The asset types that have no source image -- meshes,
// materials, prefabs and environment maps -- are drawn offscreen by
// `ThumbnailRenderer`, which this class owns and drives.
//
// A rendered thumbnail takes two frames: `ThumbnailRenderer::Begin` issues the render
// and the copy of its output, and `End` collects the pixels this many frames later
// (section 6.12.2 step 3's schedule, which the picker follows). The cache keeps that
// one render in flight on its own and builds the source-image thumbnails of the same
// frame around it, so a folder of mixed assets never stalls the frame it is drawn
// in.

#pragma once

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"
#include "ThumbnailRenderer.h"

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

		// Collects the render issued on an earlier frame, then builds at most
		// MaxBuiltPerFrame of the queue. Called once per frame by the panel that draws
		// the grid, which is what gives section 10.3.5's "in the order they become
		// visible".
		void Update(EditorAssetManager& assets);

		[[nodiscard]] bool Has(AssetHandle handle) const;
		[[nodiscard]] size_t PendingCount() const { return m_Pending.size(); }

		// Section 11.4.7's `asset.thumbnail`, which answers with a path rather than with
		// pixels: the PNG this cache holds for `metadata`, or an empty path when there is
		// none yet -- a type it does not render, a file it cannot decode, one still in the
		// queue, or one that belongs to an older version of the asset and is being
		// rebuilt. Whether the asset *can* have a thumbnail is `CanRender`.
		[[nodiscard]] std::filesystem::path ThumbnailPathOf(EditorAssetManager& assets, const AssetMetadata& metadata) const;

		// Reads the PNG at `source`, rescales it to a square of `size` and writes it
		// beside it under a name that carries the size, so a caller that asked for
		// something other than `ThumbnailSize` gets a file of the size it asked for
		// without this cache holding one file per requested size. Empty when the source
		// cannot be read or decoded or the write fails; the rescale is stb's, the same one
		// `Build` uses, so a thumbnail never looks different at another size.
		[[nodiscard]] std::filesystem::path WriteScaledCopy(const std::filesystem::path& source, uint32_t size);

		// Section 11.4.7's `InvalidState` for `--null-gpu` and for a type this cache has
		// nothing to say about: true when the cache could ever have a thumbnail for
		// `metadata`.
		[[nodiscard]] static bool CanRender(AssetType type);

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

		// True when `metadata` already failed to produce a thumbnail at its current key.
		[[nodiscard]] bool FailedAt(EditorAssetManager& assets, const AssetMetadata& metadata) const;

		// True for the types whose thumbnail is a downscaled copy of the source file.
		[[nodiscard]] static bool HasSourceImage(AssetType type);

		// True for every type section 10.3.5 gives a thumbnail to: the source-image
		// types above and the types `ThumbnailRenderer` draws.
		[[nodiscard]] static bool HasThumbnail(AssetType type);

		// Decodes the source file, downscales it into the square and writes the PNG.
		// Leaves the item's pixels empty when the file cannot produce a thumbnail.
		// A rendered type issues its render here and leaves the pixels to the frame that
		// collects them.
		void Build(EditorAssetManager& assets, PendingItem& item);

		// Uploads an item's pixels and stores the entry under its key.
		bool Upload(const PendingItem& item);

		GraphicsDevice* m_Device;
		std::filesystem::path m_Directory;
		std::map<AssetHandle, Entry> m_Entries;
		std::vector<PendingItem> m_Pending;

		// The one render in flight, and the item it was issued for. A render is never
		// issued while one is in flight, so the readback of section 10.3.5's offscreen
		// draw never competes with the frame it runs in.
		ThumbnailRenderer m_Renderer;
		PendingItem m_InFlight;

		// Handles that produced no thumbnail -- an undecodable file, an empty prefab --
		// with the key they failed at. Without this the browser would queue the same
		// asset again on every frame it drew, and decode it again; a changed asset has a
		// new key and is tried once more.
		std::map<AssetHandle, uint64_t> m_NoThumbnail;
	};
} // namespace Basalt::Editor
