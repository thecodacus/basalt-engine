// Platform utilities, docs/design/03-CoreSystems.md section 3.14.
//
// GetPlatformName, SleepMilliseconds, SetCurrentThreadName, GetProcessId,
// FlushFile, OpenFileForRead, OpenFileForWrite, GetExecutablePath,
// GetExecutableDirectory and IsDebuggerAttached land here (the last three
// with the M1.13 crash handler).
//
// The first group lands here for BasaltRuntime --version, the Application
// frame pacing, the M1.9 ThreadPool, the M1.10 atomic file write and VFS
// streaming read, and the M1.13 crash handler; platform #ifdefs are confined
// to Platform/ per 14 section 14.5, so the FileSystem delegates its fsync,
// process id and Unicode-safe file opens here.
//
// MoveToTrash lands here with the content browser (M9.4), which is what deletes
// a user asset without hard-deleting it.
//
// GetUserDataDirectory and GetUserConfigDirectory land here with the editor's
// recent-projects list (M9.8), and OpenWithDefaultApplication with the content
// browser's "Show in file manager", a script's external editor and the Help
// menu's two "Open ... Folder" items -- three callers that all mean "hand this
// path to the desktop". ShowMessageBox stays for the milestones that need it.

#pragma once

#include "Basalt/Core/Result.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace Basalt
{
	// All static (03 section 3.14).
	class PlatformUtils
	{
	public:
		// "Windows", "macOS" or "Linux".
		static std::string GetPlatformName();

		// Sleeps at least the given number of milliseconds (03 section 3.14).
		static void SleepMilliseconds(uint32_t milliseconds);

		// Names the calling thread for debuggers and crash dumps (03 section
		// 3.14): Windows SetThreadDescription; elsewhere pthread_setname_np
		// (Linux truncates to 15 characters).
		static void SetCurrentThreadName(std::string_view name);

		// The absolute path of the running executable, and its directory
		// (03 section 3.14).
		static std::filesystem::path GetExecutablePath();
		static std::filesystem::path GetExecutableDirectory();

		// The per-user data and configuration directories (03 section 3.14):
		// Windows %LOCALAPPDATA% and %APPDATA%; macOS ~/Library/Application
		// Support for both; Linux $XDG_DATA_HOME (or ~/.local/share) and
		// $XDG_CONFIG_HOME (or ~/.config). The editor's RecentProjects.json and
		// the derived-data cache live under them. The directory is not created:
		// a caller that writes a file there creates what it needs.
		static std::filesystem::path GetUserDataDirectory();
		static std::filesystem::path GetUserConfigDirectory();

		// Whether a debugger is attached (03 section 3.14): Windows
		// IsDebuggerPresent; macOS sysctl P_TRACED; Linux a non-zero
		// TracerPid in /proc/self/status.
		static bool IsDebuggerAttached();

		// The process id, used for unique temporary file names (03 section
		// 3.8.2 atomic write).
		static uint64_t GetProcessId();

		// Flushes the stdio buffers and syncs the file's contents to disk
		// (fsync; _commit on Windows) (03 section 3.8.2 atomic write).
		static void FlushFile(std::FILE* file);

		// Opens (creating or truncating) a file for writing and returns a
		// std::FILE* the caller writes, syncs with FlushFile and closes;
		// nullptr on failure. The path is opened with the platform's Unicode
		// API on Windows, avoiding the ANSI code page (03 section 3.8.2 atomic
		// write; 14 section 14.3.2).
		static std::FILE* OpenFileForWrite(const std::filesystem::path& path);

		// Opens a file for reading and returns a std::FILE* the caller reads and
		// closes; nullptr on failure. Unicode-safe on Windows like
		// OpenFileForWrite (03 section 3.8.3 OpenRead; 14 section 14.3.2).
		static std::FILE* OpenFileForRead(const std::filesystem::path& path);

		// Moves a file or a directory to the OS recycle bin (03 section 3.14):
		// Windows SHFileOperationW with FO_DELETE and FOF_ALLOWUNDO, macOS
		// -[NSFileManager trashItemAtURL:resultingItemURL:error:], and on Linux
		// the freedesktop.org Trash spec -- into $XDG_DATA_HOME/Trash/files with a
		// matching .trashinfo in Trash/info. A user asset is never hard-deleted, so
		// this is what the editor's Delete uses.
		[[nodiscard]] static Result<void> MoveToTrash(const std::filesystem::path& path);

		// Hands `path` to the desktop: the file manager for a directory, the registered
		// application for a file (03 section 3.14). Windows uses ShellExecute, macOS
		// `open`, Linux `xdg-open`; the helper is started and not waited for, because a
		// file manager is an interactive program.
		//
		// A path that does not exist is refused before anything starts -- the alternative
		// is a desktop error dialog the caller cannot see and cannot close. The failure
		// of the helper itself is reported rather than swallowed.
		[[nodiscard]] static Result<void> OpenWithDefaultApplication(const std::filesystem::path& path);

		// The program OpenWithDefaultApplication starts on this platform: "xdg-open" on
		// Linux, "open" on macOS, empty on Windows where the shell call needs no program
		// name. Exposed so a test can check a platform's handler without opening one.
		static const char* DefaultApplicationProgram();
	};

#if defined(BS_PLATFORM_MACOS)
	// The Cocoa half of MoveToTrash (03 section 3.14), implemented in
	// PlatformUtilsMac.mm and linked with Foundation and AppKit.
	namespace PlatformMac
	{
		[[nodiscard]] Result<void> MoveToTrash(const std::filesystem::path& path);
		[[nodiscard]] Result<void> OpenWithDefaultApplication(const std::filesystem::path& path);
	} // namespace PlatformMac
#endif
} // namespace Basalt
