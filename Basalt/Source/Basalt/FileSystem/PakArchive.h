// Pak archive reader, docs/design/03-CoreSystems.md section 3.8.4; the
// on-disk format is 04-AssetSystem.md section 4.6.3.
//
// Handles and types cross this API as raw uint64_t and uint32_t values,
// because Basalt/FileSystem sits below Basalt/Asset; the asset system
// converts at the call site. The writer is PakWriter in this folder (M1.11
// puts it here so the tests can use it; the exporter uses it later).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// The pak format version this build writes and accepts (04 section
	// 4.6.3).
	inline constexpr uint32_t PakFormatVersion = 1;

	// One table-of-contents entry (03 section 3.8.4).
	struct PakEntryInfo
	{
		uint64_t Handle = 0;         // AssetHandle value
		uint32_t Type = 0;           // AssetType value; 0 (None) for raw-file entries
		uint8_t Compression = 0;     // 0 = stored (CompressedSize == Size), 1 = zstd
		bool IsRawFile = false;      // raw-file entry, not an asset blob
		uint64_t Offset = 0;         // byte offset of the stored bytes in the pak
		uint64_t CompressedSize = 0; // stored size in bytes
		uint64_t Size = 0;           // uncompressed size in bytes
		uint64_t Checksum = 0;       // XXH3-64 of the uncompressed bytes
		std::string Path;            // assets-relative, forward slashes
	};

	// A pak archive opened for reading. Held as Ref<PakArchive>; the
	// destructor closes the file. Read is thread-safe (03 section 3.8.4).
	class PakArchive
	{
	public:
		// Opens and validates the pak: magic "BPAK", a supported version and
		// a TOC that lies within the file. Keeps one open std::FILE*.
		static Result<Ref<PakArchive>> Open(const std::filesystem::path& path);

		~PakArchive();

		PakArchive(const PakArchive&) = delete;
		PakArchive& operator=(const PakArchive&) = delete;

		// Public because std::make_shared (inside CreateRef) needs access;
		// an archive built this way is empty. Prefer Open().
		PakArchive() = default;

		uint32_t GetFormatVersion() const { return m_Version; }

		// All entries, sorted by Handle ascending.
		const std::vector<PakEntryInfo>& GetEntries() const { return m_Entries; }

		// Binary search on Handle; nullptr if absent.
		const PakEntryInfo* FindByHandle(uint64_t handle) const;

		// Asset entries only; nullptr if absent.
		const PakEntryInfo* FindAssetByPath(std::string_view path) const;

		// Raw-file entries only; nullptr if absent. An AudioClip's asset
		// entry and its raw-file entry share the same path string (04
		// section 4.6.3), hence the two maps.
		const PakEntryInfo* FindRawFile(std::string_view path) const;

		// The whole entry, decompressed and checksum-verified. A checksum
		// mismatch logs one Error (tag Asset) and gives CorruptAsset.
		Result<std::vector<uint8_t>> Read(const PakEntryInfo& entry) const;

		// A seekable reader over the entry's stored byte range, without
		// loading the whole entry; requires Compression == 0 (03 section
		// 3.8.4). Each reader opens its own std::FILE*, so readers never
		// contend with Read or with each other.
		Result<Scope<IFileReader>> OpenRawFile(const PakEntryInfo& entry) const;

	private:
		std::filesystem::path m_Path;
		std::FILE* m_File = nullptr;
		uint32_t m_Version = 0;
		std::vector<PakEntryInfo> m_Entries;                      // sorted by Handle
		std::map<std::string, size_t, std::less<>> m_AssetByPath; // path -> index into m_Entries
		std::map<std::string, size_t, std::less<>> m_RawByPath;
		mutable std::mutex m_ReadMutex; // guards seek+read of m_File
	};
}
