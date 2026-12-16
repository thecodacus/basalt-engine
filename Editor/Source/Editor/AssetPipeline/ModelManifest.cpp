#include "ModelManifest.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Serialization/BinaryStream.h"

#include <algorithm>
#include <array>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.6.2's magic for the model manifest.
		constexpr std::array<uint8_t, 4> Magic = { static_cast<uint8_t>('E'), static_cast<uint8_t>('M'), static_cast<uint8_t>('D'),
			static_cast<uint8_t>('L') };
		constexpr uint32_t BlobVersion = 1;
		// A manifest cannot hold more sub-assets than this; it stops a corrupt
		// count from asking for an allocation the file never backs.
		constexpr uint32_t MaxEntries = 65536;
	} // namespace

	Result<std::vector<uint8_t>> WriteModelManifest(std::span<const ModelManifestEntry> entries)
	{
		if (entries.size() > MaxEntries) return MakeError(ErrorCode::CorruptAsset, "a model manifest holds {} entries", entries.size());

		BinaryStreamWriter writer;
		writer.WriteBytes(std::span(Magic));
		writer.Write<uint32_t>(BlobVersion);
		writer.Write<uint32_t>(static_cast<uint32_t>(AssetType::Model));
		writer.Write<uint32_t>(0);
		writer.Write<uint32_t>(static_cast<uint32_t>(entries.size()));
		for (const ModelManifestEntry& entry : entries)
		{
			writer.Write<uint64_t>(entry.Handle.GetValue());
			writer.Write<uint16_t>(static_cast<uint16_t>(entry.Type));
			writer.Write<uint16_t>(static_cast<uint16_t>(entry.Key.size()));
			writer.WriteBytes(std::span(reinterpret_cast<const uint8_t*>(entry.Key.data()), entry.Key.size()));
		}
		return writer.TakeBuffer();
	}

	Result<std::vector<ModelManifestEntry>> ReadModelManifest(std::span<const uint8_t> blob)
	{
		BinaryStreamReader reader(blob);
		const std::vector<uint8_t> magic = reader.ReadBytes(4);
		const uint32_t version = reader.Read<uint32_t>();
		const uint32_t type = reader.Read<uint32_t>();
		(void)reader.Read<uint32_t>();
		const std::span<const uint8_t> magicBytes(magic);
		const bool magicMatches = std::equal(magicBytes.begin(), magicBytes.end(), std::begin(Magic), std::end(Magic));
		if (!reader.IsOk() || magic.size() != 4 || !magicMatches || version != BlobVersion ||
			type != static_cast<uint32_t>(AssetType::Model))
		{
			return MakeError(ErrorCode::CorruptAsset, "not a model manifest");
		}

		const uint32_t count = reader.Read<uint32_t>();
		if (!reader.IsOk() || count > MaxEntries) return MakeError(ErrorCode::CorruptAsset, "a model manifest claims {} entries", count);

		std::vector<ModelManifestEntry> entries;
		entries.reserve(count);
		for (uint32_t index = 0; index < count && reader.IsOk(); ++index)
		{
			const uint64_t handle = reader.Read<uint64_t>();
			const uint16_t entryType = reader.Read<uint16_t>();
			const uint16_t keyLength = reader.Read<uint16_t>();
			const std::vector<uint8_t> key = reader.ReadBytes(keyLength);
			if (!reader.IsOk()) return MakeError(ErrorCode::CorruptAsset, "a manifest entry is truncated");

			ModelManifestEntry entry;
			entry.Handle = AssetHandle(UUID(handle));
			entry.Type = static_cast<AssetType>(entryType);
			entry.Key.assign(reinterpret_cast<const char*>(key.data()), key.size());
			entries.push_back(std::move(entry));
		}
		if (!reader.IsOk()) return MakeError(ErrorCode::CorruptAsset, "a model manifest is truncated");
		return entries;
	}
} // namespace Basalt::Editor
