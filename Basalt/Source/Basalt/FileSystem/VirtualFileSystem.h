// VirtualFileSystem, docs/design/03-CoreSystems.md section 3.8.3.
//
// Virtual paths have the form `<scheme>://<relative/path>`. One instance is
// owned by Application; mount and unmount are main-thread only and happen
// during startup, project open and close, while no worker reads the VFS. After
// mounting, all read functions are thread-safe. Every virtualPath parameter is
// a std::string_view and lookups are case-sensitive on every platform.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	class PakArchive;

	// The seek origin for IFileReader::Seek (03 section 3.8.3).
	enum class SeekOrigin : uint8_t
	{
		Begin = 0,
		Current,
		End,
	};

	// An abstract streaming reader over a virtual file (03 section 3.8.3).
	// Each handle may be used from one thread at a time; different handles, and
	// the VFS itself, are thread-safe.
	class IFileReader
	{
	public:
		virtual ~IFileReader() = default;

		// Reads up to destination.size() bytes; returns the count, 0 at end of
		// file.
		virtual Result<size_t> Read(std::span<uint8_t> destination) = 0;

		// Moves the read position; a target outside [0, size] gives
		// InvalidArgument.
		virtual Result<void> Seek(int64_t offset, SeekOrigin origin) = 0;

		// The current position and the total size in bytes.
		virtual uint64_t Tell() const = 0;
		virtual uint64_t GetSize() const = 0;
	};

	class VirtualFileSystem
	{
	public:
		// Maps `<scheme>://` to a disk folder. Mounting an already-mounted
		// scheme gives AlreadyExists.
		Result<void> MountDirectory(std::string_view scheme, const std::filesystem::path& root, bool writable);

		// Maps `<scheme>://` to a pak; pak mounts are read-only (03 section
		// 3.8.3). The VFS holds the pak for as long as it is mounted.
		Result<void> MountPak(std::string_view scheme, Ref<PakArchive> pak);

		void Unmount(std::string_view scheme);

		bool IsMounted(std::string_view scheme) const;

		Result<std::vector<uint8_t>> ReadBytes(std::string_view virtualPath) const;

		// As FileSystem::ReadText (a leading UTF-8 BOM is stripped).
		Result<std::string> ReadText(std::string_view virtualPath) const;

		// Atomic; writable directory mounts only. A write to a read-only mount
		// gives Unsupported.
		Result<void> WriteBytes(std::string_view virtualPath, std::span<const uint8_t> data) const;
		Result<void> WriteText(std::string_view virtualPath, std::string_view text) const;

		bool Exists(std::string_view virtualPath) const;

		// The absolute disk path; directory mounts only.
		Result<std::filesystem::path> ResolveToDisk(std::string_view virtualPath) const;

		// A streaming reader over the file (03 section 3.8.3).
		Result<Scope<IFileReader>> OpenRead(std::string_view virtualPath) const;

		// The virtual paths of the files under virtualDirectory, sorted.
		Result<std::vector<std::string>> List(std::string_view virtualDirectory, bool recursive) const;

		// Syntax-checks a virtual path (03 section 3.8.3). An unmounted scheme
		// is not an error here; the read and write functions report NotFound
		// for it.
		static Result<void> ValidatePath(std::string_view virtualPath);

	private:
		struct MountPoint
		{
			std::filesystem::path Root;    // directory mounts only
			Ref<PakArchive> Pak = nullptr; // pak mounts; never null there
			bool Writable = false;         // pak mounts are always read-only
		};

		// A validated virtual path split into its mount and, for directory
		// mounts, the disk path. The pointer stays valid while the mount table
		// is unchanged, which holds for every read (mounts are main-thread
		// only, at startup).
		struct ResolvedPath
		{
			const MountPoint* Point = nullptr;
			std::string Scheme;
			std::filesystem::path DiskPath; // directory mounts only
			std::string_view Relative;      // the part after `<scheme>://`, into the caller's string
		};

		// Validates and resolves a virtual path to a mount and disk path.
		Result<ResolvedPath> Resolve(std::string_view virtualPath) const;

		std::map<std::string, MountPoint, std::less<>> m_Mounts;
	};
}
