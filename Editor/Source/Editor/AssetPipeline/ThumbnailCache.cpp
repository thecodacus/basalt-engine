// The content browser's thumbnails, docs/design/10-Editor.md section 10.3.5.

#include "ThumbnailCache.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "EditorAssetManager.h"

#include <stb_image.h>
#include <stb_image_resize2.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Bump to invalidate every thumbnail on disk; the derived-data key already
		// changes with the asset, so this is only for a change in how a thumbnail is
		// built.
		constexpr uint32_t ThumbnailVersion = 1;

		// Section 4.5: a cache write that fails is a Warn and never an error, because
		// a thumbnail is regenerable.
		bool WritePng(const std::filesystem::path& path, const uint8_t* pixels, uint32_t width, uint32_t height)
		{
			// stb takes the path as a C string; every other file access in the engine
			// goes through FileSystem (03-CoreSystems.md section 3.8.1).
			const int stride = static_cast<int>(width) * 4;
			return stbi_write_png(FileSystem::ToUtf8(path).c_str(), static_cast<int>(width), static_cast<int>(height), 4, pixels,
					   stride) != 0; // check-allow: string()
		}
	} // namespace

	ThumbnailCache::ThumbnailCache(GraphicsDevice* device) : m_Device(device), m_Renderer(device)
	{
	}

	ThumbnailCache::~ThumbnailCache()
	{
		Shutdown();
	}

	void ThumbnailCache::Shutdown()
	{
		m_Entries.clear();
		m_Pending.clear();
		m_NoThumbnail.clear();
	}

	void ThumbnailCache::SetDirectory(const std::filesystem::path& directory)
	{
		// A texture belongs to the project it was built for, so changing directory
		// drops every one of them.
		Shutdown();
		m_Directory = directory;
		if (!m_Directory.empty()) (void)FileSystem::CreateDirectories(m_Directory);
	}

	bool ThumbnailCache::Has(AssetHandle handle) const
	{
		return m_Entries.find(handle) != m_Entries.end();
	}

	bool ThumbnailCache::HasSourceImage(AssetType type)
	{
		return type == AssetType::Texture2D;
	}

	bool ThumbnailCache::FailedAt(EditorAssetManager& assets, const AssetMetadata& metadata) const
	{
		const auto failed = m_NoThumbnail.find(metadata.Handle);
		return failed != m_NoThumbnail.end() && failed->second == assets.DerivedDataKeyOf(metadata);
	}

	bool ThumbnailCache::HasThumbnail(AssetType type)
	{
		return HasSourceImage(type) || ThumbnailRenderer::CanRender(type);
	}

	std::filesystem::path ThumbnailCache::PathFor(const AssetMetadata& metadata, uint64_t key) const
	{
		char name[128];
		std::snprintf(name, sizeof(name), "%s-%016llx-v%u.png", AssetHandleToString(metadata.Handle).c_str(),
			static_cast<unsigned long long>(key), ThumbnailVersion);
		return m_Directory / FileSystem::FromUtf8(name);
	}

	std::filesystem::path ThumbnailCache::ThumbnailPathOf(EditorAssetManager& assets, const AssetMetadata& metadata) const
	{
		if (m_Directory.empty() || !HasThumbnail(metadata.Type)) return {};

		const uint64_t key = assets.DerivedDataKeyOf(metadata);
		const auto entry = m_Entries.find(metadata.Handle);
		// A thumbnail of an older version of the asset is on its way out: `Get` drops it
		// and `Request` queues the new one, so answering with the stale file would give an
		// agent a picture of an asset that is no longer there.
		if (entry != m_Entries.end() && entry->second.Key != key) return {};

		std::filesystem::path candidate = PathFor(metadata, key);
		if (!FileSystem::Exists(candidate)) return {};
		return candidate;
	}

	std::filesystem::path ThumbnailCache::WriteScaledCopy(const std::filesystem::path& source, const uint32_t size)
	{
		const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(source);
		if (bytes.IsError()) return {};

		int width = 0;
		int height = 0;
		int channels = 0;
		unsigned char* decoded = stbi_load_from_memory(
			bytes.GetValue().data(), static_cast<int>(bytes.GetValue().size()), &width, &height, &channels, STBI_rgb_alpha);
		if (decoded == nullptr) return {};

		const size_t targetBytes = static_cast<size_t>(size) * static_cast<size_t>(size) * 4;
		std::vector<uint8_t> scaled(targetBytes);
		stbir_resize(decoded, width, height, 0, scaled.data(), static_cast<int>(size), static_cast<int>(size), 0, STBIR_RGBA,
			STBIR_TYPE_UINT8, STBIR_EDGE_CLAMP, STBIR_FILTER_MITCHELL);
		stbi_image_free(decoded);

		// The size is in the name because the cache's own file is named after the derived
		// data key and holds exactly `ThumbnailSize`: two sizes of one asset are two files,
		// and a request for a size the cache never built does not invalidate anything.
		std::filesystem::path target = source.parent_path() / (FileSystem::ToUtf8(source.stem()) + "-" + std::to_string(size) + ".png");
		if (!WritePng(target, scaled.data(), size, size)) return {};
		return target;
	}

	bool ThumbnailCache::CanRender(const AssetType type)
	{
		return HasThumbnail(type);
	}

	nvrhi::ITexture* ThumbnailCache::Get(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		if (m_Directory.empty() || !HasThumbnail(metadata.Type)) return nullptr;

		const uint64_t key = assets.DerivedDataKeyOf(metadata);
		const auto entry = m_Entries.find(metadata.Handle);
		if (entry != m_Entries.end())
		{
			// A changed asset has a new key (section 4.5), so its old thumbnail is
			// stale and is rebuilt rather than drawn.
			if (entry->second.Key == key) return entry->second.Texture;
			m_Entries.erase(entry);
		}
		if (FailedAt(assets, metadata)) return nullptr;
		Request(assets, metadata);
		return nullptr;
	}

	void ThumbnailCache::Request(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		if (!HasThumbnail(metadata.Type)) return;
		if (FailedAt(assets, metadata)) return;
		for (const PendingItem& pending : m_Pending)
		{
			if (pending.Metadata.Handle == metadata.Handle) return;
		}

		PendingItem item;
		item.Metadata = metadata;
		item.Key = assets.DerivedDataKeyOf(metadata);
		item.SourcePath = assets.GetAssetsDirectory() / FileSystem::FromUtf8(metadata.Path);
		m_Pending.push_back(std::move(item));
	}

	void ThumbnailCache::Update(EditorAssetManager& assets)
	{
		// Section 10.3.5's rendered types take two frames: this frame collects the render
		// issued FramesUntilReadable frames ago, and the pixels it returns become that
		// item's thumbnail. One render is ever in flight, so the wait inside End finds a
		// GPU that finished long ago.
		if (m_Renderer.IsPending())
		{
			// End returns the pixels on the frame after FramesUntilReadable, so the item
			// is kept until they arrive rather than when the render was issued.
			std::vector<uint8_t> pixels;
			if (m_Renderer.End(ThumbnailSize, pixels))
			{
				const PendingItem item = m_InFlight;
				m_InFlight = PendingItem{};
				if (pixels.empty())
				{
					// The render was issued and produced nothing: no thumbnail for this
					// key, and no retry until the asset changes.
					m_NoThumbnail[item.Metadata.Handle] = item.Key;
				}
				if (!pixels.empty())
				{
					PendingItem built = item;
					built.Pixels = std::move(pixels);
					built.Width = ThumbnailSize;
					built.Height = ThumbnailSize;
					// Section 10.3.5 caches a render as a PNG under the same name as a
					// downscaled one, so a restart does not draw the asset again.
					const std::filesystem::path cachePath = PathFor(built.Metadata, built.Key);
					if (!WritePng(cachePath, built.Pixels.data(), built.Width, built.Height))
					{
						BS_CORE_WARN_TAG("Editor", "Thumbnail: cannot write '{}'", FileSystem::ToUtf8(cachePath));
						// The pixels are still good, so they are uploaded anyway.
					}
					Upload(built);
				}
			}
		}

		size_t built = 0;
		while (!m_Pending.empty() && built < MaxBuiltPerFrame)
		{
			PendingItem item = m_Pending.front();
			m_Pending.erase(m_Pending.begin());
			++built;

			// A thumbnail this handle already has is done.
			if (Has(item.Metadata.Handle)) continue;

			const bool rendered = !HasSourceImage(item.Metadata.Type);
			Build(assets, item);
			if (rendered)
			{
				// The render is in flight and its pixels arrive on a later frame; a render
				// that could not be issued leaves nothing in flight and the item is dropped
				// with it. Issuing counted against this frame's budget either way.
				m_InFlight = m_Renderer.IsPending() ? item : PendingItem{};
				if (!m_Renderer.IsPending()) m_NoThumbnail[item.Metadata.Handle] = item.Key;
				continue;
			}
			if (!item.Pixels.empty())
			{
				Upload(item);
			}
			else
			{
				// A file this build cannot decode, or one that vanished: remembered so the
				// frame the browser draws next does not decode it again.
				m_NoThumbnail[item.Metadata.Handle] = item.Key;
			}
		}
	}

	void ThumbnailCache::Build(EditorAssetManager& assets, PendingItem& item)
	{
		const AssetMetadata& metadata = item.Metadata;

		if (!HasSourceImage(metadata.Type))
		{
			// Section 10.3.5 renders these. Begin issues the render and the copy of its
			// output and waits for nothing; the pixels come from the End two frames later.
			// A render that could not be issued leaves the item without pixels, which is
			// the thumbnail-less case the browser serves with the type's icon.
			(void)m_Renderer.Begin(assets, metadata, ThumbnailSize);
			return;
		}

		const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(item.SourcePath);
		if (bytes.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "Thumbnail: cannot read '{}'", metadata.Path);
			return;
		}

		int width = 0;
		int height = 0;
		int channels = 0;
		unsigned char* decoded = stbi_load_from_memory(
			bytes.GetValue().data(), static_cast<int>(bytes.GetValue().size()), &width, &height, &channels, STBI_rgb_alpha);
		if (decoded == nullptr)
		{
			BS_CORE_WARN_TAG("Editor", "Thumbnail: '{}' is not an image this build can decode", metadata.Path);
			return;
		}

		// A letterbox: the image keeps its aspect ratio inside the square and the rest
		// stays transparent, so a grid of square cells never stretches a texture.
		const float size = static_cast<float>(ThumbnailSize);
		const float scale = std::min(size / static_cast<float>(width), size / static_cast<float>(height));
		const int scaledWidth = std::max(1, static_cast<int>(static_cast<float>(width) * scale));
		const int scaledHeight = std::max(1, static_cast<int>(static_cast<float>(height) * scale));
		const size_t squareBytes = static_cast<size_t>(ThumbnailSize) * ThumbnailSize * 4;

		std::vector<uint8_t> square(squareBytes, 0);
		const int offsetX = (static_cast<int>(ThumbnailSize) - scaledWidth) / 2;
		const int offsetY = (static_cast<int>(ThumbnailSize) - scaledHeight) / 2;
		const size_t scaledBytes = static_cast<size_t>(scaledWidth) * static_cast<size_t>(scaledHeight) * 4;
		std::vector<uint8_t> scaled(scaledBytes);
		stbir_resize(decoded, width, height, 0, scaled.data(), scaledWidth, scaledHeight, 0, STBIR_RGBA, STBIR_TYPE_UINT8, STBIR_EDGE_CLAMP,
			STBIR_FILTER_MITCHELL);
		stbi_image_free(decoded);

		for (int row = 0; row < scaledHeight; ++row)
		{
			std::memcpy(&square[static_cast<size_t>(offsetY + row) * ThumbnailSize * 4 + static_cast<size_t>(offsetX) * 4],
				&scaled[static_cast<size_t>(row) * static_cast<size_t>(scaledWidth) * 4], static_cast<size_t>(scaledWidth) * 4);
		}

		const std::filesystem::path cachePath = PathFor(metadata, item.Key);
		if (!WritePng(cachePath, square.data(), ThumbnailSize, ThumbnailSize))
		{
			BS_CORE_WARN_TAG("Editor", "Thumbnail: cannot write '{}'", FileSystem::ToUtf8(cachePath));
			// The pixels are still good, so they are uploaded anyway.
		}

		item.Width = ThumbnailSize;
		item.Height = ThumbnailSize;
		item.Pixels = std::move(square);
	}

	bool ThumbnailCache::Upload(const PendingItem& item)
	{
		if (m_Device == nullptr) return false;

		// Not TextureGpu::Create: an asset texture is written and then transitioned by
		// the renderer's own tracking, while a thumbnail is sampled by the ImGui backend
		// on another command list. Declaring the state up front is what lets a command
		// list that never saw the texture use it (the ImGui backend's contract).
		nvrhi::TextureDesc description;
		description.debugName = "Thumbnail:" + item.Metadata.Path;
		description.width = item.Width;
		description.height = item.Height;
		description.mipLevels = 1;
		description.format = nvrhi::Format::RGBA8_UNORM;
		description.isShaderResource = true;
		description.clearValue = nvrhi::Color(0.0f, 0.0f, 0.0f, 0.0f);
		description.initialState = nvrhi::ResourceStates::ShaderResource;
		description.keepInitialState = true;

		const nvrhi::TextureHandle texture = m_Device->GetDevice()->createTexture(description);
		if (texture == nullptr)
		{
			BS_CORE_WARN_TAG("Editor", "Thumbnail: the GPU refused the thumbnail of '{}'", item.Metadata.Path);
			return false;
		}

		nvrhi::ICommandList* commandList = m_Device->GetUploadCommandList();
		if (commandList == nullptr)
		{
			BS_CORE_WARN_TAG("Editor", "Thumbnail: no upload command list for '{}'", item.Metadata.Path);
			return false;
		}
		const size_t rowPitch = static_cast<size_t>(item.Width) * 4;
		commandList->writeTexture(texture, 0, 0, item.Pixels.data(), rowPitch);
		m_Device->SubmitUploadCommandList();

		Entry entry;
		entry.Texture = texture;
		entry.Key = item.Key;
		entry.Width = item.Width;
		entry.Height = item.Height;
		m_Entries[item.Metadata.Handle] = entry;
		return true;
	}

} // namespace Basalt::Editor
