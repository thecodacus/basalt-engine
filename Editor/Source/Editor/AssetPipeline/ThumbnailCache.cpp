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

	ThumbnailCache::ThumbnailCache(GraphicsDevice* device) : m_Device(device)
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
		// Only the texture half of section 10.3.5 lives in this file.
		// NOTE (M9.4b): meshes, materials, prefabs and environment maps are rendered
		// offscreen by the ThumbnailRenderer, which has not landed yet.
		return type == AssetType::Texture2D;
	}

	std::filesystem::path ThumbnailCache::PathFor(const AssetMetadata& metadata, uint64_t key) const
	{
		char name[128];
		std::snprintf(name, sizeof(name), "%s-%016llx-v%u.png", AssetHandleToString(metadata.Handle).c_str(),
			static_cast<unsigned long long>(key), ThumbnailVersion);
		return m_Directory / FileSystem::FromUtf8(name);
	}

	nvrhi::ITexture* ThumbnailCache::Get(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		if (m_Directory.empty() || !HasSourceImage(metadata.Type)) return nullptr;

		const uint64_t key = assets.DerivedDataKeyOf(metadata);
		const auto entry = m_Entries.find(metadata.Handle);
		if (entry != m_Entries.end())
		{
			// A changed asset has a new key (section 4.5), so its old thumbnail is
			// stale and is rebuilt rather than drawn.
			if (entry->second.Key == key) return entry->second.Texture;
			m_Entries.erase(entry);
		}
		Request(assets, metadata);
		return nullptr;
	}

	void ThumbnailCache::Request(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		if (!HasSourceImage(metadata.Type)) return;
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

	void ThumbnailCache::Update()
	{
		size_t built = 0;
		while (!m_Pending.empty() && built < MaxBuiltPerFrame)
		{
			PendingItem item = m_Pending.front();
			m_Pending.erase(m_Pending.begin());
			++built;

			// A thumbnail this handle already has is done.
			if (Has(item.Metadata.Handle)) continue;

			Build(item);
			if (!item.Pixels.empty()) Upload(item);
		}
	}

	void ThumbnailCache::Build(PendingItem& item)
	{
		const AssetMetadata& metadata = item.Metadata;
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
