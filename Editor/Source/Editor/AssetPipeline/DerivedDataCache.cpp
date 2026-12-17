#include "DerivedDataCache.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/BinaryStream.h"

#include <format>
#include <string>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.5: the key is a hex string of the whole u64, and the folder
		// is its first two characters.
		std::string KeyToHex(uint64_t key)
		{
			return std::format("{:016x}", key);
		}

		void WarnCorrupt(uint64_t key, std::string_view reason)
		{
			const std::string keyHex = KeyToHex(key);
			BS_CORE_WARN_TAG("Asset", "Derived-data entry {} is corrupt; regenerating ({})", keyHex, reason);
		}

		// The entry body of section 4.5's layout: the count, the reserved field
		// and every entry. The caller writes the magic and the key.
		std::vector<uint8_t> EncodeEntries(std::span<const DerivedDataBlob> blobs)
		{
			BinaryStreamWriter writer;
			writer.Write<uint32_t>(static_cast<uint32_t>(blobs.size()));
			writer.Write<uint32_t>(0); // Reserved.

			for (const DerivedDataBlob& blob : blobs)
			{
				writer.Write<uint64_t>(blob.Handle.GetValue());
				writer.Write(blob.Type);
				writer.Write<uint16_t>(static_cast<uint16_t>(blob.Key.size()));
				writer.WriteBytes(std::span(reinterpret_cast<const uint8_t*>(blob.Key.data()), blob.Key.size()));
				writer.Write<uint64_t>(blob.Data.size());
				writer.Write<uint64_t>(FileSystem::HashBytes(blob.Data));
				writer.WriteBytes(blob.Data);
			}
			return writer.TakeBuffer();
		}
	} // namespace

	uint64_t ComputeDerivedDataKey(const DerivedDataKeyInputs& inputs)
	{
		// Section 4.5's field order, little-endian, no padding. The writer's
		// WriteString is a u32 length followed by the bytes, which is exactly
		// SettingsLength/Settings and SubAssetMapLength/SubAssetMap.
		BinaryStreamWriter writer;
		writer.Write<uint32_t>(DerivedDataVersion);
		writer.Write(inputs.Type);
		writer.Write<uint32_t>(inputs.ImporterVersion);
		writer.Write<uint64_t>(inputs.SourceHash);
		writer.WriteString(inputs.SettingsJson);
		writer.WriteString(inputs.SubAssetMapJson);

		const std::vector<uint8_t>& bytes = writer.GetBuffer();
		return FileSystem::HashBytes(bytes);
	}

	std::filesystem::path DerivedDataPathFor(const std::filesystem::path& directory, uint64_t key)
	{
		const std::string keyHex = KeyToHex(key);
		return directory / keyHex.substr(0, 2) / FileSystem::FromUtf8(keyHex + ".bin");
	}

	DerivedDataReadResult DerivedDataCache::Read(uint64_t key, std::vector<DerivedDataBlob>& blobs)
	{
		const std::filesystem::path entryPath = DerivedDataPathFor(m_Directory, key);
		if (!FileSystem::Exists(entryPath))
		{
			return DerivedDataReadResult::Miss;
		}

		// Every failure below has the same treatment: delete the entry, log one
		// Warn, and let the importer run again (section 4.5).
		const auto failCorrupt = [entryPath, key](std::string_view reason)
		{
			WarnCorrupt(key, reason);
			const Result<void> removed = FileSystem::Remove(entryPath);
			if (!removed.IsOk())
			{
				BS_CORE_WARN_TAG(
					"Asset", "Could not delete the corrupt entry '{}': {}", FileSystem::ToUtf8(entryPath), removed.GetError().Message);
			}
			return DerivedDataReadResult::Corrupt;
		};

		Result<std::vector<uint8_t>> data = FileSystem::ReadBytes(entryPath);
		if (!data.IsOk())
		{
			return failCorrupt(data.GetError().Message);
		}

		const std::vector<uint8_t>& bytes = data.GetValue();
		const size_t headerSize = 4 + 4 + 8 + 4 + 4;
		if (bytes.size() < headerSize)
		{
			return failCorrupt("truncated header");
		}

		const std::string_view magic(reinterpret_cast<const char*>(bytes.data()), 4);
		if (magic != DerivedDataMagic)
		{
			return failCorrupt("bad magic");
		}

		BinaryStreamReader reader(std::span<const uint8_t>(bytes).subspan(4));
		const uint32_t version = reader.Read<uint32_t>();
		const uint64_t storedKey = reader.Read<uint64_t>();
		const uint32_t entryCount = reader.Read<uint32_t>();
		[[maybe_unused]] const uint32_t reserved = reader.Read<uint32_t>();
		if (!reader.IsOk())
		{
			return failCorrupt("truncated header");
		}
		if (version != DerivedDataVersion)
		{
			return failCorrupt("version mismatch");
		}
		if (storedKey != key)
		{
			return failCorrupt("key mismatch");
		}
		// A count that large cannot be a valid entry: the file would have to
		// hold 8 GiB per blob header. Reject it before allocating.
		if (entryCount > 4096)
		{
			return failCorrupt("entry count out of range");
		}

		std::vector<DerivedDataBlob> result;
		result.reserve(entryCount);
		for (uint32_t index = 0; index < entryCount; ++index)
		{
			DerivedDataBlob blob;
			blob.Handle = AssetHandle(UUID(reader.Read<uint64_t>()));
			const uint16_t typeValue = reader.Read<uint16_t>();
			blob.Type = static_cast<AssetType>(typeValue);
			const uint16_t keyLength = reader.Read<uint16_t>();
			const std::vector<uint8_t> keyBytes = reader.ReadBytes(keyLength);
			if (!reader.IsOk())
			{
				return failCorrupt("truncated entry");
			}
			blob.Key.assign(keyBytes.begin(), keyBytes.end());

			const uint64_t blobSize = reader.Read<uint64_t>();
			const uint64_t blobHash = reader.Read<uint64_t>();
			if (blobSize > reader.GetRemaining())
			{
				return failCorrupt("blob extends past the end of the file");
			}
			std::vector<uint8_t> blobData = reader.ReadBytes(static_cast<size_t>(blobSize));
			if (!reader.IsOk())
			{
				return failCorrupt("truncated blob");
			}
			if (FileSystem::HashBytes(blobData) != blobHash)
			{
				return failCorrupt("blob hash mismatch");
			}
			blob.Data = std::move(blobData);
			result.push_back(std::move(blob));
		}

		if (!reader.IsAtEnd())
		{
			return failCorrupt("trailing bytes");
		}

		blobs = std::move(result);
		return DerivedDataReadResult::Hit;
	}

	Result<void> DerivedDataCache::Write(uint64_t key, std::span<const DerivedDataBlob> blobs)
	{
		const std::filesystem::path entryPath = DerivedDataPathFor(m_Directory, key);
		Result<void> created = FileSystem::CreateDirectories(entryPath.parent_path());
		if (!created.IsOk())
		{
			BS_CORE_WARN_TAG("Asset", "Could not create '{}': {}", FileSystem::ToUtf8(entryPath.parent_path()), created.GetError().Message);
			return created;
		}

		BinaryStreamWriter writer;
		writer.WriteBytes(std::span(reinterpret_cast<const uint8_t*>(DerivedDataMagic), 4));
		writer.Write<uint32_t>(DerivedDataVersion);
		writer.Write<uint64_t>(key);
		// EncodeEntries writes the count, the reserved field and every entry.
		const std::vector<uint8_t> entries = EncodeEntries(blobs);
		writer.WriteBytes(entries);

		// Atomic: write a temporary file next to the target and rename it over.
		const std::string target = FileSystem::ToUtf8(entryPath);
		const std::filesystem::path temporary = FileSystem::FromUtf8(target + ".tmp");
		Result<void> written = FileSystem::WriteBytes(temporary, writer.GetBuffer());
		if (!written.IsOk())
		{
			BS_CORE_WARN_TAG("Asset", "Could not write '{}': {}", target, written.GetError().Message);
			return written;
		}
		// A re-import of the same source and settings rewrites the same key, so
		// the entry it replaces goes first: the rename itself stays atomic.
		Result<void> replaced = FileSystem::Remove(entryPath);
		if (!replaced.IsOk())
		{
			BS_CORE_WARN_TAG("Asset", "Could not replace the derived-data entry '{}': {}", target, replaced.GetError().Message);
			const Result<void> discarded = FileSystem::Remove(temporary);
			if (!discarded.IsOk())
			{
				// Nothing else to do: the temporary file is ignored by reads.
			}
			return replaced;
		}
		Result<void> moved = FileSystem::Move(temporary, entryPath);
		if (!moved.IsOk())
		{
			BS_CORE_WARN_TAG("Asset", "Could not move the derived-data entry into place: {}", moved.GetError().Message);
			const Result<void> removed = FileSystem::Remove(temporary);
			if (!removed.IsOk())
			{
				// Nothing else to do: the temporary file is ignored by reads.
			}
			return moved;
		}
		return {};
	}

	Result<uint32_t> DerivedDataCache::Clear()
	{
		if (!FileSystem::Exists(m_Directory))
		{
			return 0;
		}
		uint32_t removed = 0;
		const Result<std::vector<DirectoryEntry>> entries = FileSystem::ListDirectory(m_Directory, true);
		if (!entries.IsOk())
		{
			return MakeError(
				entries.GetError().Code, "Could not list '{}': {}", FileSystem::ToUtf8(m_Directory), entries.GetError().Message);
		}
		for (const DirectoryEntry& entry : entries.GetValue())
		{
			if (entry.IsDirectory)
			{
				continue;
			}
			const Result<void> result = FileSystem::Remove(entry.Path);
			if (!result.IsOk())
			{
				return MakeError(
					result.GetError().Code, "Could not delete '{}': {}", FileSystem::ToUtf8(entry.Path), result.GetError().Message);
			}
			++removed;
		}
		return removed;
	}
} // namespace Basalt::Editor
