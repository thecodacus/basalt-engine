// VirtualFileSystem implementation, docs/design/03-CoreSystems.md section
// 3.8.3.

#include "Basalt/FileSystem/VirtualFileSystem.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakArchive.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace Basalt
{
	// A streaming reader over a disk file opened in binary mode (03 section
	// 3.8.3, directory mounts). Defined here because it is an implementation
	// detail of OpenRead; only IFileReader is public.
	class DiskFileReader final : public IFileReader
	{
	public:
		DiskFileReader(std::FILE* file, uint64_t size) : m_File(file), m_Size(size) {}

		~DiskFileReader() override
		{
			if (m_File != nullptr) std::fclose(m_File);
		}

		DiskFileReader(const DiskFileReader&) = delete;
		DiskFileReader& operator=(const DiskFileReader&) = delete;

		Result<size_t> Read(std::span<uint8_t> destination) override
		{
			if (destination.empty()) return 0;
			const size_t count = std::fread(destination.data(), 1, destination.size(), m_File);
			if (count < destination.size() && std::ferror(m_File) != 0) return MakeError(ErrorCode::IoError, "read failed");
			return count;
		}

		Result<void> Seek(int64_t offset, SeekOrigin origin) override
		{
			int64_t base = 0;
			int whence = SEEK_SET;
			if (origin == SeekOrigin::Current)
			{
				base = static_cast<int64_t>(std::ftell(m_File));
				whence = SEEK_CUR;
			}
			else if (origin == SeekOrigin::End)
			{
				base = static_cast<int64_t>(m_Size);
				whence = SEEK_END;
			}

			const int64_t target = base + offset;
			if (target < 0 || static_cast<uint64_t>(target) > m_Size)
				return MakeError(ErrorCode::InvalidArgument, "seek target outside the file");

			if (std::fseek(m_File, static_cast<long>(offset), whence) != 0) return MakeError(ErrorCode::IoError, "seek failed");
			return {};
		}

		uint64_t Tell() const override { return static_cast<uint64_t>(std::ftell(m_File)); }

		uint64_t GetSize() const override { return m_Size; }

	private:
		std::FILE* m_File;
		uint64_t m_Size;
	};

	// True when scheme is a non-empty run of lowercase ASCII letters (03
	// section 3.8.3: [a-z]+).
	static bool IsValidScheme(std::string_view scheme)
	{
		if (scheme.empty()) return false;
		for (const char character : scheme)
		{
			if (character < 'a' || character > 'z') return false;
		}
		return true;
	}

	// A streaming reader over an in-memory blob; serves the decompressed
	// bytes of a compressed pak entry (03 section 3.8.3 OpenRead).
	class MemoryFileReader final : public IFileReader
	{
	public:
		explicit MemoryFileReader(std::vector<uint8_t> data) : m_Data(std::move(data)) {}

		Result<size_t> Read(std::span<uint8_t> destination) override
		{
			const uint64_t remaining = m_Data.size() - m_Position;
			const size_t count = static_cast<size_t>(std::min<uint64_t>(destination.size(), remaining));
			std::memcpy(destination.data(), m_Data.data() + m_Position, count);
			m_Position += count;
			return count;
		}

		Result<void> Seek(int64_t offset, SeekOrigin origin) override
		{
			int64_t base = 0;
			if (origin == SeekOrigin::Current)
				base = static_cast<int64_t>(m_Position);
			else if (origin == SeekOrigin::End)
				base = static_cast<int64_t>(m_Data.size());

			const int64_t target = base + offset;
			if (target < 0 || static_cast<uint64_t>(target) > m_Data.size())
				return MakeError(ErrorCode::InvalidArgument, "seek target outside the file");

			m_Position = static_cast<uint64_t>(target);
			return {};
		}

		uint64_t Tell() const override { return m_Position; }

		uint64_t GetSize() const override { return m_Data.size(); }

	private:
		std::vector<uint8_t> m_Data;
		uint64_t m_Position = 0;
	};

	// Looks a relative virtual path up in a pak: the raw-file map first, then
	// the asset map (03 section 3.8.3 OpenRead; 04 section 4.6.3).
	static const PakEntryInfo* FindInPak(const PakArchive& pak, std::string_view relative)
	{
		const PakEntryInfo* rawFile = pak.FindRawFile(relative);
		if (rawFile != nullptr) return rawFile;
		return pak.FindAssetByPath(relative);
	}

	// Strips a leading UTF-8 BOM, as FileSystem::ReadText does.
	static void StripBom(std::string& text)
	{
		if (text.size() >= 3 && static_cast<uint8_t>(text[0]) == 0xEF && static_cast<uint8_t>(text[1]) == 0xBB &&
			static_cast<uint8_t>(text[2]) == 0xBF)
			text.erase(0, 3);
	}

	Result<void> VirtualFileSystem::ValidatePath(std::string_view virtualPath)
	{
		const size_t separator = virtualPath.find("://");
		if (separator == std::string_view::npos)
			return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': missing '://' separator", virtualPath);

		const std::string_view scheme = virtualPath.substr(0, separator);
		if (!IsValidScheme(scheme))
			return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': scheme is not [a-z]+", virtualPath);

		const std::string_view relative = virtualPath.substr(separator + 3);

		// An empty relative part is the mount root and is valid.
		if (relative.empty()) return {};

		if (relative.find('\\') != std::string_view::npos)
			return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': backslash in path", virtualPath);

		if (relative.front() == '/') return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': leading '/'", virtualPath);

		// Reject empty, "." and ".." segments and drive letters (03 section
		// 3.8.3).
		size_t start = 0;
		while (start <= relative.size())
		{
			const size_t end = relative.find('/', start);
			const std::string_view segment = relative.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);

			if (segment.empty()) return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': empty segment", virtualPath);
			if (segment == "." || segment == "..")
				return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': '{}' segment", virtualPath, segment);
			const bool isLetter = (segment[0] >= 'a' && segment[0] <= 'z') || (segment[0] >= 'A' && segment[0] <= 'Z');
			if (segment.size() >= 2 && segment[1] == ':' && isLetter)
				return MakeError(ErrorCode::InvalidArgument, "Invalid virtual path '{}': drive letter", virtualPath);

			if (end == std::string_view::npos) break;
			start = end + 1;
		}
		return {};
	}

	Result<VirtualFileSystem::ResolvedPath> VirtualFileSystem::Resolve(std::string_view virtualPath) const
	{
		BS_RETURN_IF_ERROR(ValidatePath(virtualPath));

		const size_t separator = virtualPath.find("://");
		const std::string_view scheme = virtualPath.substr(0, separator);
		const std::string_view relative = virtualPath.substr(separator + 3);

		const auto mountIt = m_Mounts.find(scheme);
		if (mountIt == m_Mounts.end()) return MakeError(ErrorCode::NotFound, "Virtual path scheme '{}' is not mounted", scheme);

		ResolvedPath resolved;
		resolved.Point = &mountIt->second;
		resolved.Scheme = std::string(scheme);
		resolved.Relative = relative;

		if (mountIt->second.Pak == nullptr)
		{
			std::filesystem::path diskPath = mountIt->second.Root;
			if (!relative.empty()) diskPath /= FileSystem::FromUtf8(relative);
			resolved.DiskPath = std::move(diskPath);
		}
		return resolved;
	}

	Result<void> VirtualFileSystem::MountDirectory(std::string_view scheme, const std::filesystem::path& root, bool writable)
	{
		if (!IsValidScheme(scheme)) return MakeError(ErrorCode::InvalidArgument, "Invalid mount scheme: not [a-z]+");

		if (m_Mounts.find(scheme) != m_Mounts.end()) return MakeError(ErrorCode::AlreadyExists, "Scheme '{}' is already mounted", scheme);

		MountPoint mount;
		mount.Root = root;
		mount.Writable = writable;
		m_Mounts.emplace(std::string(scheme), std::move(mount));
		return {};
	}

	Result<void> VirtualFileSystem::MountPak(std::string_view scheme, Ref<PakArchive> pak)
	{
		if (!IsValidScheme(scheme)) return MakeError(ErrorCode::InvalidArgument, "Invalid mount scheme: not [a-z]+");
		if (pak == nullptr) return MakeError(ErrorCode::InvalidArgument, "Null pak");

		if (m_Mounts.find(scheme) != m_Mounts.end()) return MakeError(ErrorCode::AlreadyExists, "Scheme '{}' is already mounted", scheme);

		// Pak mounts are always read-only (03 section 3.8.3).
		MountPoint mount;
		mount.Pak = std::move(pak);
		m_Mounts.emplace(std::string(scheme), std::move(mount));
		return {};
	}

	void VirtualFileSystem::Unmount(std::string_view scheme)
	{
		// std::map::erase has no transparent overload, so find (which does) and
		// erase by iterator; a missing scheme is a no-op (03 section 3.8.3).
		const auto it = m_Mounts.find(scheme);
		if (it != m_Mounts.end()) m_Mounts.erase(it);
	}

	bool VirtualFileSystem::IsMounted(std::string_view scheme) const
	{
		return m_Mounts.find(scheme) != m_Mounts.end();
	}

	Result<std::vector<uint8_t>> VirtualFileSystem::ReadBytes(std::string_view virtualPath) const
	{
		const auto resolved = Resolve(virtualPath);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();

		if (resolvedPath.Point->Pak.get() != nullptr)
		{
			const PakEntryInfo* entry = FindInPak(*resolvedPath.Point->Pak, resolvedPath.Relative);
			if (entry == nullptr) return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", virtualPath);
			return resolvedPath.Point->Pak->Read(*entry);
		}
		return FileSystem::ReadBytes(resolvedPath.DiskPath);
	}

	Result<std::string> VirtualFileSystem::ReadText(std::string_view virtualPath) const
	{
		const auto resolved = Resolve(virtualPath);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();

		std::string text;
		if (resolvedPath.Point->Pak.get() != nullptr)
		{
			const PakEntryInfo* entry = FindInPak(*resolvedPath.Point->Pak, resolvedPath.Relative);
			if (entry == nullptr) return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", virtualPath);
			std::vector<uint8_t> bytes;
			BS_TRY_ASSIGN(bytes, resolvedPath.Point->Pak->Read(*entry));
			text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		}
		else
		{
			BS_TRY_ASSIGN(text, FileSystem::ReadText(resolvedPath.DiskPath));
		}

		// A leading UTF-8 BOM is stripped on both paths; FileSystem::ReadText
		// already does it for directory mounts.
		if (resolvedPath.Point->Pak.get() != nullptr) StripBom(text);
		return text;
	}

	Result<void> VirtualFileSystem::WriteBytes(std::string_view virtualPath, std::span<const uint8_t> data) const
	{
		const auto resolved = Resolve(virtualPath);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();
		if (!resolvedPath.Point->Writable) return MakeError(ErrorCode::Unsupported, "Mount '{}' is read-only", resolvedPath.Scheme);
		return FileSystem::WriteBytes(resolvedPath.DiskPath, data);
	}

	Result<void> VirtualFileSystem::WriteText(std::string_view virtualPath, std::string_view text) const
	{
		const auto resolved = Resolve(virtualPath);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();
		if (!resolvedPath.Point->Writable) return MakeError(ErrorCode::Unsupported, "Mount '{}' is read-only", resolvedPath.Scheme);
		const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
		return FileSystem::WriteBytes(resolvedPath.DiskPath, bytes);
	}

	bool VirtualFileSystem::Exists(std::string_view virtualPath) const
	{
		// An invalid or unmounted path simply does not exist.
		const auto resolved = Resolve(virtualPath);
		if (resolved.IsError()) return false;
		const ResolvedPath& resolvedPath = resolved.GetValue();

		if (resolvedPath.Point->Pak.get() != nullptr) return FindInPak(*resolvedPath.Point->Pak, resolvedPath.Relative) != nullptr;
		return FileSystem::Exists(resolvedPath.DiskPath);
	}

	Result<std::filesystem::path> VirtualFileSystem::ResolveToDisk(std::string_view virtualPath) const
	{
		const auto resolved = Resolve(virtualPath);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();

		// Directory mounts only (03 section 3.8.3).
		if (resolvedPath.Point->Pak.get() != nullptr)
			return MakeError(ErrorCode::Unsupported, "Mount '{}' is a pak; ResolveToDisk is directory mounts only", resolvedPath.Scheme);
		return resolvedPath.DiskPath;
	}

	Result<Scope<IFileReader>> VirtualFileSystem::OpenRead(std::string_view virtualPath) const
	{
		const auto resolved = Resolve(virtualPath);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();

		if (resolvedPath.Point->Pak.get() != nullptr)
		{
			// The raw-file map first, then the asset map (03 section 3.8.3):
			// a stored entry streams from its byte range, a compressed entry
			// is decompressed fully into memory, and anything else is not
			// found.
			const PakEntryInfo* entry = FindInPak(*resolvedPath.Point->Pak, resolvedPath.Relative);
			if (entry == nullptr) return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", virtualPath);

			if (entry->Compression == 0) return resolvedPath.Point->Pak->OpenRawFile(*entry);
			if (entry->Compression == 1)
			{
				std::vector<uint8_t> data;
				BS_TRY_ASSIGN(data, resolvedPath.Point->Pak->Read(*entry));
				Scope<IFileReader> reader = CreateScope<MemoryFileReader>(std::move(data));
				return Result<Scope<IFileReader>>(std::move(reader));
			}
			return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", virtualPath);
		}

		std::FILE* file = PlatformUtils::OpenFileForRead(resolvedPath.DiskPath);
		if (file == nullptr)
		{
			if (!FileSystem::Exists(resolvedPath.DiskPath))
				return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", FileSystem::ToUtf8(resolvedPath.DiskPath));
			return MakeError(ErrorCode::IoError, "open failed for '{}'", FileSystem::ToUtf8(resolvedPath.DiskPath));
		}

		// The size from the open handle, so GetSize matches the reader.
		std::fseek(file, 0, SEEK_END);
		const long endPosition = std::ftell(file);
		std::fseek(file, 0, SEEK_SET);
		const uint64_t size = endPosition > 0 ? static_cast<uint64_t>(endPosition) : 0;

		Scope<IFileReader> reader = CreateScope<DiskFileReader>(file, size);
		return Result<Scope<IFileReader>>(std::move(reader));
	}

	Result<std::vector<std::string>> VirtualFileSystem::List(std::string_view virtualDirectory, bool recursive) const
	{
		const auto resolved = Resolve(virtualDirectory);
		BS_RETURN_IF_ERROR(resolved);
		const ResolvedPath& resolvedPath = resolved.GetValue();

		std::vector<std::string> virtualPaths;
		if (resolvedPath.Point->Pak.get() != nullptr)
		{
			// The paths of all entries under the directory, sorted; an asset
			// entry and its raw-file entry share a path string (04 section
			// 4.6.3), so duplicates are removed.
			const std::string prefix = resolvedPath.Relative.empty() ? std::string() : std::string(resolvedPath.Relative) + "/";
			for (const PakEntryInfo& entry : resolvedPath.Point->Pak->GetEntries())
			{
				if (!prefix.empty() && !entry.Path.starts_with(prefix)) continue;
				virtualPaths.push_back(resolvedPath.Scheme + "://" + entry.Path);
			}
			std::sort(virtualPaths.begin(), virtualPaths.end());
			virtualPaths.erase(std::unique(virtualPaths.begin(), virtualPaths.end()), virtualPaths.end());
			return virtualPaths;
		}

		std::vector<DirectoryEntry> entries;
		BS_TRY_ASSIGN(entries, FileSystem::ListDirectory(resolvedPath.DiskPath, recursive));

		for (const DirectoryEntry& entry : entries)
		{
			if (entry.IsDirectory) continue;
			const std::filesystem::path relative = entry.Path.lexically_relative(resolvedPath.Point->Root);
			std::string virtualPath = resolvedPath.Scheme + "://" + FileSystem::ToUtf8(relative);
			virtualPaths.push_back(std::move(virtualPath));
		}
		std::sort(virtualPaths.begin(), virtualPaths.end());
		return virtualPaths;
	}
}
