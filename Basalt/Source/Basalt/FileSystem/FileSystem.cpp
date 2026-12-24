// FileSystem implementation, docs/design/03-CoreSystems.md section 3.8.2.

#include "Basalt/FileSystem/FileSystem.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <system_error>

namespace Basalt
{
	// Atomic-write state (03 section 3.8.2): a process-wide counter that keeps
	// the temp file name unique, gathered in one struct so the naming rules see
	// a static data member (14 section 14.2: file-local state is static, not in
	// an anonymous namespace).
	struct WriteState
	{
		static inline std::atomic<uint64_t> s_Counter{ 0 };
	};

	// The std::error_code for the current errno value, used where an operation
	// reports through errno instead of an out parameter (03 section 3.8.2).
	static std::error_code LastErrorCode()
	{
		return std::error_code(errno, std::system_category());
	}

	static Error MakeFileNotFound(const std::filesystem::path& path)
	{
		return MakeError(ErrorCode::FileNotFound, "File not found: '{}'", FileSystem::ToUtf8(path));
	}

	static Error MakeIoError(const char* operation, const std::filesystem::path& path, const std::error_code& errorCode)
	{
		return MakeError(ErrorCode::IoError, "{} failed for '{}': {}", operation, FileSystem::ToUtf8(path), errorCode.message());
	}

	// Maps a failed path operation to FileNotFound when the path is simply
	// missing, IoError otherwise (03 section 3.8.2).
	static Error MakePathError(const char* operation, const std::filesystem::path& path, const std::error_code& errorCode)
	{
		if (errorCode == std::errc::no_such_file_or_directory || !FileSystem::Exists(path)) return MakeFileNotFound(path);
		return MakeIoError(operation, path, errorCode);
	}

	// `<path>.tmp-<pid>-<counter>` in the same directory (03 section 3.8.2).
	static std::filesystem::path MakeTempPath(const std::filesystem::path& path)
	{
		const uint64_t counter = WriteState::s_Counter.fetch_add(1) + 1;
		const std::string suffix = fmt::format(".tmp-{}-{}", PlatformUtils::GetProcessId(), counter);
		std::filesystem::path tempPath = path;
		tempPath += FileSystem::FromUtf8(suffix);
		return tempPath;
	}

	// Removes stale `<path>.tmp-*` files left by an earlier crash before the
	// rename, so the next successful write leaves none behind (03 section
	// 3.8.2). Best effort: errors are ignored.
	static void RemoveStaleTempFiles(const std::filesystem::path& path)
	{
		std::filesystem::path directory = path.parent_path();
		if (directory.empty()) directory = ".";

		const std::string prefix = FileSystem::ToUtf8(path.filename()) + ".tmp-";
		std::error_code ec;
		std::filesystem::directory_iterator it(directory, std::filesystem::directory_options::skip_permission_denied, ec);
		if (ec) return;

		for (const std::filesystem::directory_entry& entry : it)
		{
			const std::string name = FileSystem::ToUtf8(entry.path().filename());
			if (name.starts_with(prefix))
			{
				std::error_code removeEc;
				std::filesystem::remove(entry.path(), removeEc);
			}
		}
	}

	static void AppendDirectoryEntry(const std::filesystem::directory_entry& entry, std::vector<DirectoryEntry>& entries)
	{
		std::error_code ec;
		const bool isDirectory = entry.is_directory(ec);
		if (ec)
		{
			// Entries that cannot be stat'ed are skipped with a warning
			// (03 section 3.8.2).
			BS_CORE_WARN_TAG("FileSystem", "Skipping '{}': {}", FileSystem::ToUtf8(entry.path()), ec.message());
			return;
		}

		DirectoryEntry directoryEntry;
		directoryEntry.Path = entry.path();
		directoryEntry.IsDirectory = isDirectory;
		directoryEntry.Size = 0;

		if (!isDirectory)
		{
			std::error_code sizeEc;
			const auto size = entry.file_size(sizeEc);
			if (!sizeEc) directoryEntry.Size = static_cast<uint64_t>(size);
		}

		std::error_code timeEc;
		const auto time = entry.last_write_time(timeEc);
		if (!timeEc) directoryEntry.LastWriteTime = time;

		entries.push_back(std::move(directoryEntry));
	}

	std::string FileSystem::ToUtf8(const std::filesystem::path& path)
	{
		// generic_u8string is the generic (forward-slash) form, UTF-8 encoded
		// (03 section 3.8.1).
		const std::u8string utf8 = path.generic_u8string();
		return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
	}

	std::filesystem::path FileSystem::FromUtf8(std::string_view utf8)
	{
		// Build a UTF-8 std::u8string and hand it to path; on Windows this
		// converts to the native UTF-16 representation, on POSIX the bytes are
		// unchanged (03 section 3.8.1).
		const std::u8string utf8String(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
		return std::filesystem::path(utf8String);
	}

	Result<std::vector<uint8_t>> FileSystem::ReadBytes(const std::filesystem::path& path)
	{
		// A path that is not a regular file has no size to read, and the stream is not
		// the one to ask. `ifstream` opens a directory on Linux and `tellg()` then
		// answers with a number that is not a size at all: the CI runner reported
		// 0x7fffffffffffffff for a temporary directory and the vector constructor
		// below took it at its word. Everything the engine reads through here is a
		// file, so anything else is an error rather than something to size a buffer by.
		std::error_code probe;
		if (!std::filesystem::is_regular_file(path, probe))
		{
			if (!Exists(path)) return MakeFileNotFound(path);
			return MakeIoError("not a regular file", path, probe);
		}

		// Opened at the end so the size is known before anything is allocated: the
		// bytes go in with one read. The iterator-pair form of the vector constructor
		// looks like the same thing and is not -- it pulls one character at a time
		// through the streambuf, and a 71 MiB derived-data entry took 3.1 seconds
		// that way where a single read takes a fraction of one.
		std::ifstream file(path, std::ios::binary | std::ios::ate);
		if (!file.is_open())
		{
			if (!Exists(path)) return MakeFileNotFound(path);
			return MakeIoError("open", path, LastErrorCode());
		}

		const std::streamoff size = file.tellg();
		if (size < 0)
		{
			// A path that is not a regular file: an empty read rather than an
			// error, which is what the iterator form produced for it.
			if (file.bad()) return MakeIoError("size", path, LastErrorCode());
			return std::vector<uint8_t>{};
		}

		std::vector<uint8_t> data(static_cast<size_t>(size));
		if (size > 0)
		{
			file.seekg(0, std::ios::beg);
			file.read(reinterpret_cast<char*>(data.data()), size);
			if (file.bad() || file.gcount() != size)
			{
				return MakeIoError("read", path, file.bad() ? LastErrorCode() : std::make_error_code(std::errc::io_error));
			}
		}
		return data;
	}

	Result<std::string> FileSystem::ReadText(const std::filesystem::path& path)
	{
		std::vector<uint8_t> bytes;
		BS_TRY_ASSIGN(bytes, ReadBytes(path));

		std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());

		// Strip a leading UTF-8 BOM (03 section 3.8.2).
		if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) text.erase(0, 3);

		return text;
	}

	Result<void> FileSystem::WriteBytes(const std::filesystem::path& path, std::span<const uint8_t> data)
	{
		// Clear a stale temp from an earlier crash before writing (03 section
		// 3.8.2).
		RemoveStaleTempFiles(path);

		const std::filesystem::path tempPath = MakeTempPath(path);

		std::FILE* file = PlatformUtils::OpenFileForWrite(tempPath);
		if (file == nullptr) return MakeIoError("open", tempPath, LastErrorCode());

		const size_t expected = data.size();
		const size_t written = expected > 0 ? std::fwrite(data.data(), 1, expected, file) : 0;
		if (written != expected)
		{
			const std::error_code errorCode = LastErrorCode();
			std::fclose(file);
			std::filesystem::remove(tempPath);
			return MakeIoError("write", tempPath, errorCode);
		}

		// Flush the CRT buffer and sync to disk before the rename, so the
		// target never observes a partially written file (03 section 3.8.2).
		PlatformUtils::FlushFile(file);
		std::fclose(file);

		std::error_code renameEc;
		std::filesystem::rename(tempPath, path, renameEc);
		if (renameEc)
		{
			std::filesystem::remove(tempPath);
			return MakeIoError("rename", tempPath, renameEc);
		}
		return {};
	}

	Result<void> FileSystem::WriteText(const std::filesystem::path& path, std::string_view text)
	{
		const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
		return WriteBytes(path, bytes);
	}

	bool FileSystem::Exists(const std::filesystem::path& path)
	{
		std::error_code ec;
		return std::filesystem::exists(path, ec);
	}

	bool FileSystem::IsDirectory(const std::filesystem::path& path)
	{
		std::error_code ec;
		return std::filesystem::is_directory(path, ec);
	}

	Result<void> FileSystem::CreateDirectories(const std::filesystem::path& path)
	{
		std::error_code ec;
		std::filesystem::create_directories(path, ec);
		if (ec) return MakeIoError("create directories", path, ec);
		return {};
	}

	Result<void> FileSystem::Remove(const std::filesystem::path& path)
	{
		std::error_code ec;
		// A missing path is not an error: remove returns false without setting
		// ec, which keeps cache cleanup idempotent.
		std::filesystem::remove(path, ec);
		if (ec) return MakeIoError("remove", path, ec);
		return {};
	}

	Result<void> FileSystem::RemoveAll(const std::filesystem::path& path)
	{
		std::error_code ec;
		std::filesystem::remove_all(path, ec);
		if (ec) return MakeIoError("remove all", path, ec);
		return {};
	}

	Result<void> FileSystem::Move(const std::filesystem::path& from, const std::filesystem::path& to)
	{
		if (!Exists(from)) return MakeFileNotFound(from);
		if (Exists(to)) return MakeError(ErrorCode::AlreadyExists, "Move target already exists: '{}'", ToUtf8(to));

		std::error_code ec;
		std::filesystem::rename(from, to, ec);
		if (ec) return MakeIoError("move", from, ec);
		return {};
	}

	Result<void> FileSystem::Copy(const std::filesystem::path& from, const std::filesystem::path& to, bool overwrite)
	{
		if (!Exists(from)) return MakeFileNotFound(from);
		if (!overwrite && Exists(to)) return MakeError(ErrorCode::AlreadyExists, "Copy target already exists: '{}'", ToUtf8(to));

		const auto options = overwrite ? std::filesystem::copy_options::overwrite_existing : std::filesystem::copy_options::none;
		std::error_code ec;
		std::filesystem::copy_file(from, to, options, ec);
		if (ec) return MakeIoError("copy", from, ec);
		return {};
	}

	Result<std::filesystem::file_time_type> FileSystem::GetLastWriteTime(const std::filesystem::path& path)
	{
		std::error_code ec;
		const auto time = std::filesystem::last_write_time(path, ec);
		if (ec) return MakePathError("last write time", path, ec);
		return time;
	}

	Result<uint64_t> FileSystem::GetFileSize(const std::filesystem::path& path)
	{
		std::error_code ec;
		const auto size = std::filesystem::file_size(path, ec);
		if (ec) return MakePathError("file size", path, ec);
		return static_cast<uint64_t>(size);
	}

	Result<std::vector<DirectoryEntry>> FileSystem::ListDirectory(const std::filesystem::path& path, bool recursive)
	{
		std::vector<DirectoryEntry> entries;
		std::error_code ec;

		if (recursive)
		{
			std::filesystem::recursive_directory_iterator it(path, std::filesystem::directory_options::skip_permission_denied, ec);
			if (ec) return MakePathError("list directory", path, ec);
			for (const std::filesystem::directory_entry& entry : it)
				AppendDirectoryEntry(entry, entries);
		}
		else
		{
			std::filesystem::directory_iterator it(path, std::filesystem::directory_options::skip_permission_denied, ec);
			if (ec) return MakePathError("list directory", path, ec);
			for (const std::filesystem::directory_entry& entry : it)
				AppendDirectoryEntry(entry, entries);
		}

		// Sorted by the byte order of each entry's UTF-8 path so results are
		// deterministic (03 section 3.8.2).
		std::sort(entries.begin(), entries.end(), [](const DirectoryEntry& left, const DirectoryEntry& right)
			{ return FileSystem::ToUtf8(left.Path) < FileSystem::ToUtf8(right.Path); });
		return entries;
	}

	Result<uint64_t> FileSystem::HashFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file.is_open())
		{
			if (!Exists(path)) return MakeFileNotFound(path);
			return MakeIoError("open", path, LastErrorCode());
		}

		// XXH3-64, seed 0, read in 64 KiB chunks (03 section 3.8.2).
		XXH3_state_t state;
		if (XXH3_64bits_reset(&state) != XXH_OK) return MakeError(ErrorCode::IoError, "hash init failed for '{}'", ToUtf8(path));

		std::vector<uint8_t> buffer(size_t{ 64 } * 1024);
		while (file.good())
		{
			file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
			const std::streamsize bytesRead = file.gcount();
			if (bytesRead > 0) XXH3_64bits_update(&state, buffer.data(), static_cast<size_t>(bytesRead));
			if (file.bad()) return MakeIoError("read", path, LastErrorCode());
		}
		return XXH3_64bits_digest(&state);
	}

	uint64_t FileSystem::HashBytes(std::span<const uint8_t> data)
	{
		return XXH3_64bits(data.data(), data.size());
	}
}
