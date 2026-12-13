// PakArchive implementation, docs/design/03-CoreSystems.md section 3.8.4;
// the format is 04-AssetSystem.md section 4.6.3.

#include "Basalt/FileSystem/PakArchive.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <zstd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace Basalt
{
	namespace
	{
		// All integers in the format are little-endian (04 section 4.6.3);
		// the readers assemble them byte by byte, so the code is correct on
		// any host endianness.
		uint32_t ReadU32Le(const uint8_t* bytes)
		{
			return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) | (static_cast<uint32_t>(bytes[2]) << 16) |
				(static_cast<uint32_t>(bytes[3]) << 24);
		}

		uint64_t ReadU64Le(const uint8_t* bytes)
		{
			uint64_t value = 0;
			for (int index = 7; index >= 0; --index)
				value = (value << 8) | bytes[index];
			return value;
		}

		// A seekable reader over [Offset, Offset + Size) of a pak file; seeks
		// are relative to the entry start (03 section 3.8.4). The reader owns
		// its own std::FILE*.
		class PakRawFileReader final : public IFileReader
		{
		public:
			PakRawFileReader(std::FILE* file, uint64_t base, uint64_t size) : m_File(file), m_Base(base), m_Size(size) {}

			~PakRawFileReader() override
			{
				if (m_File != nullptr) std::fclose(m_File);
			}

			PakRawFileReader(const PakRawFileReader&) = delete;
			PakRawFileReader& operator=(const PakRawFileReader&) = delete;

			Result<size_t> Read(std::span<uint8_t> destination) override
			{
				if (destination.empty()) return 0;
				const size_t count = std::fread(destination.data(), 1, destination.size(), m_File);
				if (count < destination.size() && std::ferror(m_File) != 0) return MakeError(ErrorCode::IoError, "read failed");
				m_Position += count;
				return count;
			}

			Result<void> Seek(int64_t offset, SeekOrigin origin) override
			{
				int64_t base = 0;
				if (origin == SeekOrigin::Current)
					base = static_cast<int64_t>(m_Position);
				else if (origin == SeekOrigin::End)
					base = static_cast<int64_t>(m_Size);

				const int64_t target = base + offset;
				if (target < 0 || static_cast<uint64_t>(target) > m_Size)
					return MakeError(ErrorCode::InvalidArgument, "seek target outside the entry");

				if (std::fseek(m_File, static_cast<long>(m_Base + target), SEEK_SET) != 0)
					return MakeError(ErrorCode::IoError, "seek failed");
				m_Position = static_cast<uint64_t>(target);
				return {};
			}

			uint64_t Tell() const override { return m_Position; }

			uint64_t GetSize() const override { return m_Size; }

		private:
			std::FILE* m_File;
			uint64_t m_Base;
			uint64_t m_Size;
			uint64_t m_Position = 0;
		};

		// One TOC entry is 50 fixed bytes plus the path (04 section 4.6.3).
		constexpr size_t PakTocEntryFixedSize = 50;
	} // namespace

	PakArchive::~PakArchive()
	{
		if (m_File != nullptr)
		{
			std::fclose(m_File);
		}
	}

	Result<Ref<PakArchive>> PakArchive::Open(const std::filesystem::path& path)
	{
		std::FILE* file = PlatformUtils::OpenFileForRead(path);
		if (file == nullptr)
		{
			if (!FileSystem::Exists(path)) return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", FileSystem::ToUtf8(path));
			return MakeError(ErrorCode::IoError, "open failed for '{}'", FileSystem::ToUtf8(path));
		}

		// m_File is only assigned once every check passed, so no error path
		// can leave a dangling handle for the destructor to close twice.
		auto closeFile = [file] { std::fclose(file); };

		Ref<PakArchive> archive = CreateRef<PakArchive>();
		archive->m_Path = path;

		// The 32-byte header (04 section 4.6.3).
		uint8_t header[32];
		if (std::fread(header, 1, sizeof(header), file) != sizeof(header) || std::memcmp(header, "BPAK", 4) != 0)
		{
			closeFile();
			return MakeError(ErrorCode::CorruptAsset, "Not a pak file");
		}

		const uint32_t version = ReadU32Le(header + 4);
		if (version > PakFormatVersion)
		{
			closeFile();
			return MakeError(ErrorCode::VersionTooNew, "Pak version {} is newer than the supported version {}", version, PakFormatVersion);
		}

		const uint64_t tocOffset = ReadU64Le(header + 8);
		const uint64_t tocSize = ReadU64Le(header + 16);
		const uint32_t entryCount = ReadU32Le(header + 24);

		// The TOC must lie within the file (03 section 3.8.4).
		std::fseek(file, 0, SEEK_END);
		const long fileSizeLong = std::ftell(file);
		if (fileSizeLong < 0)
		{
			closeFile();
			return MakeError(ErrorCode::IoError, "size query failed for '{}'", FileSystem::ToUtf8(path));
		}
		const uint64_t fileSize = static_cast<uint64_t>(fileSizeLong);
		if (tocOffset > fileSize || tocSize > fileSize - tocOffset)
		{
			closeFile();
			return MakeError(ErrorCode::CorruptAsset, "Pak TOC lies outside the file");
		}

		// The size query left the position at the end of the file; the TOC
		// starts at tocOffset.
		if (std::fseek(file, static_cast<long>(tocOffset), SEEK_SET) != 0)
		{
			closeFile();
			return MakeError(ErrorCode::IoError, "seek failed for '{}'", FileSystem::ToUtf8(path));
		}

		std::vector<uint8_t> toc(tocSize);
		if (tocSize > 0 && std::fread(toc.data(), 1, tocSize, file) != tocSize)
		{
			closeFile();
			return MakeError(ErrorCode::CorruptAsset, "Pak TOC is truncated");
		}

		size_t position = 0;
		for (uint32_t index = 0; index < entryCount; ++index)
		{
			if (tocSize - position < PakTocEntryFixedSize)
			{
				closeFile();
				return MakeError(ErrorCode::CorruptAsset, "Pak TOC is truncated");
			}

			PakEntryInfo entry;
			entry.Handle = ReadU64Le(toc.data() + position);
			entry.Type = ReadU32Le(toc.data() + position + 8);
			entry.Compression = toc[position + 12];
			// Reserved bytes 13..15 must be zero; ignored, the checksum and
			// the version carry the integrity.
			entry.Offset = ReadU64Le(toc.data() + position + 16);
			entry.CompressedSize = ReadU64Le(toc.data() + position + 24);
			entry.Size = ReadU64Le(toc.data() + position + 32);
			entry.Checksum = ReadU64Le(toc.data() + position + 40);
			const uint32_t pathLength = static_cast<uint32_t>(toc[position + 48]) | (static_cast<uint32_t>(toc[position + 49]) << 8);
			position += PakTocEntryFixedSize;

			if (tocSize - position < pathLength)
			{
				closeFile();
				return MakeError(ErrorCode::CorruptAsset, "Pak TOC is truncated");
			}
			entry.Path.assign(reinterpret_cast<const char*>(toc.data() + position), pathLength);
			position += pathLength;

			entry.IsRawFile = entry.Type == 0;
			archive->m_Entries.push_back(std::move(entry));
		}

		// GetEntries and FindByHandle require the entries sorted by Handle
		// (the writer sorts them; the sort here keeps the invariant even for
		// a hand-built TOC).
		std::sort(archive->m_Entries.begin(), archive->m_Entries.end(),
			[](const PakEntryInfo& lhs, const PakEntryInfo& rhs) { return lhs.Handle < rhs.Handle; });

		for (size_t index = 0; index < archive->m_Entries.size(); ++index)
		{
			const PakEntryInfo& entry = archive->m_Entries[index];
			auto& map = entry.IsRawFile ? archive->m_RawByPath : archive->m_AssetByPath;
			map.emplace(entry.Path, index);
		}

		archive->m_File = file;
		archive->m_Version = version;
		return archive;
	}

	const PakEntryInfo* PakArchive::FindByHandle(uint64_t handle) const
	{
		const auto it = std::lower_bound(
			m_Entries.begin(), m_Entries.end(), handle, [](const PakEntryInfo& entry, uint64_t value) { return entry.Handle < value; });
		if (it != m_Entries.end() && it->Handle == handle) return &(*it);
		return nullptr;
	}

	const PakEntryInfo* PakArchive::FindAssetByPath(std::string_view path) const
	{
		const auto it = m_AssetByPath.find(path);
		if (it == m_AssetByPath.end()) return nullptr;
		return &m_Entries[it->second];
	}

	const PakEntryInfo* PakArchive::FindRawFile(std::string_view path) const
	{
		const auto it = m_RawByPath.find(path);
		if (it == m_RawByPath.end()) return nullptr;
		return &m_Entries[it->second];
	}

	Result<std::vector<uint8_t>> PakArchive::Read(const PakEntryInfo& entry) const
	{
		// Seek+read of the shared handle under the mutex; decompression and
		// checksum verification happen outside the lock (03 section 3.8.4).
		std::vector<uint8_t> stored;
		{
			std::lock_guard<std::mutex> lock(m_ReadMutex);
			if (std::fseek(m_File, static_cast<long>(entry.Offset), SEEK_SET) != 0)
				return MakeError(ErrorCode::IoError, "seek failed in '{}'", FileSystem::ToUtf8(m_Path));

			stored.resize(entry.CompressedSize);
			if (!stored.empty() && std::fread(stored.data(), 1, stored.size(), m_File) != stored.size())
				return MakeError(ErrorCode::IoError, "read failed in '{}'", FileSystem::ToUtf8(m_Path));
		}

		std::vector<uint8_t> data;
		if (entry.Compression == 1)
		{
			data.resize(entry.Size);
			const size_t decompressed = ZSTD_decompress(data.data(), data.size(), stored.data(), stored.size());
			if (ZSTD_isError(decompressed))
				return MakeError(
					ErrorCode::CorruptAsset, "Pak entry '{}' failed to decompress: {}", entry.Path, ZSTD_getErrorName(decompressed));
			if (decompressed != entry.Size)
				return MakeError(
					ErrorCode::CorruptAsset, "Pak entry '{}' decompressed to {} bytes, expected {}", entry.Path, decompressed, entry.Size);
		}
		else
		{
			data = std::move(stored);
		}

		if (FileSystem::HashBytes(data) != entry.Checksum)
		{
			BS_CORE_ERROR_TAG("Asset", "Pak entry '{}' failed checksum", entry.Path);
			return MakeError(ErrorCode::CorruptAsset, "Pak entry '{}' failed checksum", entry.Path);
		}
		return data;
	}

	Result<Scope<IFileReader>> PakArchive::OpenRawFile(const PakEntryInfo& entry) const
	{
		if (entry.Compression != 0)
			return MakeError(ErrorCode::InvalidArgument, "Pak entry '{}' is compressed; OpenRawFile requires stored entries", entry.Path);

		// Each reader opens its own std::FILE*, so readers never contend with
		// Read or with each other (03 section 3.8.4).
		std::FILE* file = PlatformUtils::OpenFileForRead(m_Path);
		if (file == nullptr) return MakeError(ErrorCode::IoError, "open failed for '{}'", FileSystem::ToUtf8(m_Path));

		Scope<IFileReader> reader = CreateScope<PakRawFileReader>(file, entry.Offset, entry.Size);
		return Result<Scope<IFileReader>>(std::move(reader));
	}
}
