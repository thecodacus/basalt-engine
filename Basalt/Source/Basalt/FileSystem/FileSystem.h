// FileSystem, docs/design/03-CoreSystems.md section 3.8.2.
//
// All functions are static and thread-safe (no shared state). Every path
// parameter is a std::filesystem::path; text conversions go through ToUtf8 and
// FromUtf8 only (section 3.8.1), never the ANSI-code-page conversions
// path(std::string) and path.string() // check-allow: string()
// on Windows.
//
// NOTE (M1.13): MoveToTrash (the OS recycle bin, section 3.14) arrives with
// the platform utilities. User assets are never hard-deleted until then, so
// Remove and RemoveAll stay for cache and temp management only.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	// One entry returned by ListDirectory (03 section 3.8.2).
	struct DirectoryEntry
	{
		std::filesystem::path Path; // absolute
		bool IsDirectory = false;
		uint64_t Size = 0; // bytes; 0 for directories
		std::filesystem::file_time_type LastWriteTime;
	};

	class FileSystem
	{
	public:
		// Reads the whole file. A missing file gives FileNotFound.
		static Result<std::vector<uint8_t>> ReadBytes(const std::filesystem::path& path);

		// The file's bytes as a string, with a leading UTF-8 BOM stripped.
		static Result<std::string> ReadText(const std::filesystem::path& path);

		// Atomic write: a same-directory temp file is written, flushed and
		// fsynced, then renamed over the target (03 section 3.8.2). Stale
		// `<path>.tmp-*` files left by an earlier crash are removed first.
		static Result<void> WriteBytes(const std::filesystem::path& path, std::span<const uint8_t> data);

		static Result<void> WriteText(const std::filesystem::path& path, std::string_view text);

		// false on any error.
		static bool Exists(const std::filesystem::path& path);
		static bool IsDirectory(const std::filesystem::path& path);

		// Creates the directory and any missing parents; success if it already
		// exists.
		static Result<void> CreateDirectories(const std::filesystem::path& path);

		// Cache and temp management only (03 section 3.8.2). Remove deletes a
		// file or an empty directory; RemoveAll deletes recursively. Both are
		// idempotent: a missing path is not an error.
		static Result<void> Remove(const std::filesystem::path& path);
		static Result<void> RemoveAll(const std::filesystem::path& path);

		// Fails with AlreadyExists if `to` exists.
		static Result<void> Move(const std::filesystem::path& from, const std::filesystem::path& to);

		// Copies a file; with overwrite false and an existing target, fails
		// with AlreadyExists.
		static Result<void> Copy(const std::filesystem::path& from, const std::filesystem::path& to, bool overwrite);

		static Result<std::filesystem::file_time_type> GetLastWriteTime(const std::filesystem::path& path);

		static Result<uint64_t> GetFileSize(const std::filesystem::path& path);

		// Sorted by the byte order of each entry's UTF-8 path; entries that
		// cannot be stat'ed are skipped with a warning.
		static Result<std::vector<DirectoryEntry>> ListDirectory(const std::filesystem::path& path, bool recursive);

		// XXH3-64, seed 0, read in 64 KiB chunks.
		static Result<uint64_t> HashFile(const std::filesystem::path& path);

		static uint64_t HashBytes(std::span<const uint8_t> data);

		// UTF-8 path conversions (03 section 3.8.1). ToUtf8 yields generic
		// (forward-slash) UTF-8; FromUtf8 builds a path from UTF-8 text.
		static std::string ToUtf8(const std::filesystem::path& path);
		static std::filesystem::path FromUtf8(std::string_view utf8);
	};
}
