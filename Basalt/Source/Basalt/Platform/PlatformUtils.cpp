// Platform utilities implementation, docs/design/03-CoreSystems.md
// section 3.14. Platform #ifdefs are allowed here (14 section 14.5).

#include "Basalt/Platform/PlatformUtils.h"

#include "Basalt/FileSystem/FileSystem.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <thread>

#if defined(BS_PLATFORM_WINDOWS)
#include <io.h>
#include <shlobj.h>
#include <windows.h>
#include <wrl.h>
#elif defined(BS_PLATFORM_MACOS)
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#include <sys/types.h>
// getpid, fileno and fsync; Linux gets them through its own include block.
#include <unistd.h>

#include <cstddef>
#else
#include <pthread.h>
#include <unistd.h>
#endif

namespace Basalt
{
	std::string PlatformUtils::GetPlatformName()
	{
#if defined(BS_PLATFORM_WINDOWS)
		return "Windows";
#elif defined(BS_PLATFORM_MACOS)
		return "macOS";
#elif defined(BS_PLATFORM_LINUX)
		return "Linux";
#else
#error "unknown platform"
#endif
	}

	void PlatformUtils::SleepMilliseconds(uint32_t milliseconds)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
	}

	void PlatformUtils::SetCurrentThreadName(std::string_view name)
	{
#if defined(BS_PLATFORM_WINDOWS)
		// SetThreadDescription takes UTF-16; convert from the UTF-8 name.
		const int wideLength = ::MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), nullptr, 0);
		if (wideLength > 0)
		{
			std::wstring wideDescription(static_cast<size_t>(wideLength), L'\0');
			::MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), wideDescription.data(), wideLength);
			::SetThreadDescription(::GetCurrentThread(), wideDescription.c_str());
		}
#elif defined(BS_PLATFORM_MACOS)
		// macOS: pthread_setname_np names the current thread (64-byte limit).
		char buffer[64] = {};
		std::copy(name.begin(), name.begin() + std::min(name.size(), size_t{ 63 }), buffer);
		::pthread_setname_np(buffer);
#elif defined(BS_PLATFORM_LINUX)
		// Linux: pthread_setname_np takes the thread and truncates to 15
		// characters (03 section 3.14).
		char buffer[16] = {};
		std::copy(name.begin(), name.begin() + std::min(name.size(), size_t{ 15 }), buffer);
		::pthread_setname_np(::pthread_self(), buffer);
#else
#error "unknown platform"
#endif
	}

	std::filesystem::path PlatformUtils::GetExecutablePath()
	{
#if defined(BS_PLATFORM_WINDOWS)
		wchar_t buffer[4096];
		const DWORD length = ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
		if (length == 0 || length >= std::size(buffer)) return {};
		return std::filesystem::path(buffer);
#elif defined(BS_PLATFORM_MACOS)
		char buffer[4096];
		uint32_t bufferSize = static_cast<uint32_t>(std::size(buffer));
		if (_NSGetExecutablePath(buffer, &bufferSize) != 0) return {};
		return std::filesystem::absolute(std::filesystem::path(buffer));
#else
		char buffer[4096];
		const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
		if (length <= 0) return {};
		buffer[length] = '\0';
		return std::filesystem::path(buffer);
#endif
	}

	std::filesystem::path PlatformUtils::GetExecutableDirectory()
	{
		const std::filesystem::path executable = GetExecutablePath();
		if (executable.empty()) return {};
		return executable.parent_path();
	}

	bool PlatformUtils::IsDebuggerAttached()
	{
#if defined(BS_PLATFORM_WINDOWS)
		return ::IsDebuggerPresent() != 0;
#elif defined(BS_PLATFORM_MACOS)
		// P_TRACED via sysctl KERN_PROC, as 03 section 3.14 specifies.
		int name[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, ::getpid() };
		struct kinfo_proc info;
		std::size_t infoSize = sizeof(info);
		if (::sysctl(name, 4, &info, &infoSize, nullptr, 0) != 0) return false;
		return (info.kp_proc.p_flag & P_TRACED) != 0;
#else
		// Linux: a non-zero TracerPid in /proc/self/status.
		std::FILE* file = std::fopen("/proc/self/status", "r");
		if (file == nullptr) return false;
		char line[256];
		unsigned int tracerPid = 0;
		while (std::fgets(line, sizeof(line), file) != nullptr)
		{
			if (std::sscanf(line, "TracerPid: %u", &tracerPid) == 1) break;
		}
		std::fclose(file);
		return tracerPid != 0;
#endif
	}

	uint64_t PlatformUtils::GetProcessId()
	{
#if defined(BS_PLATFORM_WINDOWS)
		return static_cast<uint64_t>(::GetCurrentProcessId());
#elif defined(BS_PLATFORM_MACOS) || defined(BS_PLATFORM_LINUX)
		return static_cast<uint64_t>(::getpid());
#else
#error "unknown platform"
#endif
	}

	void PlatformUtils::FlushFile(std::FILE* file)
	{
		std::fflush(file);
#if defined(BS_PLATFORM_WINDOWS)
		// _commit is the file-descriptor equivalent of fsync: it flushes the
		// CRT buffer and writes it to the device. FlushFileBuffers would need
		// the OS HANDLE behind the descriptor, an integer-to-pointer cast the
		// style rules avoid.
		const int fileDescriptor = ::_fileno(file);
		if (fileDescriptor != -1) ::_commit(fileDescriptor);
#elif defined(BS_PLATFORM_MACOS) || defined(BS_PLATFORM_LINUX)
		::fsync(::fileno(file));
#else
#error "unknown platform"
#endif
	}

	std::FILE* PlatformUtils::OpenFileForWrite(const std::filesystem::path& path)
	{
#if defined(BS_PLATFORM_WINDOWS)
		// _wfopen takes the native (UTF-16) path; fopen's char* would use the
		// ANSI code page (14 section 14.3.2).
		return ::_wfopen(path.c_str(), L"wb");
#elif defined(BS_PLATFORM_MACOS) || defined(BS_PLATFORM_LINUX)
		// On POSIX the native path representation is UTF-8 char*.
		return std::fopen(path.c_str(), "wb");
#else
#error "unknown platform"
#endif
	}

	std::FILE* PlatformUtils::OpenFileForRead(const std::filesystem::path& path)
	{
#if defined(BS_PLATFORM_WINDOWS)
		return ::_wfopen(path.c_str(), L"rb");
#elif defined(BS_PLATFORM_MACOS) || defined(BS_PLATFORM_LINUX)
		return std::fopen(path.c_str(), "rb");
#else
#error "unknown platform"
#endif
	}

#if defined(BS_PLATFORM_LINUX)
	namespace
	{
		// The freedesktop.org Trash spec keeps the trashed items in <Trash>/files and
		// one .trashinfo per item in <Trash>/info.
		std::filesystem::path TrashDirectory()
		{
			if (const char* dataHome = std::getenv("XDG_DATA_HOME"))
			{
				if (dataHome[0] != '\0') return std::filesystem::path{ dataHome } / "Trash";
			}
			if (const char* home = std::getenv("HOME"))
			{
				if (home[0] != '\0') return std::filesystem::path{ home } / ".local" / "share" / "Trash";
			}
			return {};
		}

		// The spec stores the original path percent-encoded. The letters, digits and
		// "-_.~" it leaves alone are the unreserved set, and '/' stays literal because
		// that is how the file managers write and read the value.
		std::string EncodeTrashPath(const std::string& text)
		{
			static constexpr char Hex[] = "0123456789ABCDEF";
			std::string encoded;
			encoded.reserve(text.size());
			for (const char character : text)
			{
				const auto byte = static_cast<unsigned char>(character);
				const bool keeps = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
					byte == '-' || byte == '_' || byte == '.' || byte == '~' || byte == '/';
				if (keeps)
				{
					encoded += character;
					continue;
				}
				encoded += '%';
				encoded += Hex[(byte >> 4) & 0x0F];
				encoded += Hex[byte & 0x0F];
			}
			return encoded;
		}

		// Local time in the spec's ISO 8601 shape, without a zone offset.
		std::string TrashDeletionDate()
		{
			const std::time_t now = std::time(nullptr);
			std::tm parts{};
			localtime_r(&now, &parts);
			char buffer[32] = {};
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &parts);
			return buffer;
		}

		// The spec appends " (k)" to a name the trash already holds.
		std::filesystem::path UniqueTrashName(const std::filesystem::path& files, const std::filesystem::path& name)
		{
			if (!std::filesystem::exists(files / name)) return name;
			const std::string stem = FileSystem::ToUtf8(name.stem());
			const std::string extension = FileSystem::ToUtf8(name.extension());
			for (int suffix = 2; suffix < 10000; ++suffix)
			{
				const std::string numbered = stem + " (" + std::to_string(suffix) + ")" + extension;
				if (!std::filesystem::exists(files / std::filesystem::path{ numbered }))
				{
					return std::filesystem::path{ numbered };
				}
			}
			return name;
		}
	} // namespace
#endif

	namespace
	{
		// The home directory, for the fallbacks below: $HOME on macOS and Linux,
		// %USERPROFILE% on Windows. Empty when neither is set, and every caller
		// here treats that as "no directory".
		std::filesystem::path HomeDirectory()
		{
#if defined(BS_PLATFORM_WINDOWS)
			const char* userProfile = std::getenv("USERPROFILE");
#else
			const char* userProfile = std::getenv("HOME");
#endif
			if (userProfile == nullptr || userProfile[0] == '\0') return {};
			return std::filesystem::path{ userProfile };
		}

		// A directory from the environment, or an empty path when the variable is
		// unset or empty.
		std::filesystem::path EnvironmentDirectory(const char* name)
		{
			const char* value = std::getenv(name);
			if (value == nullptr || value[0] == '\0') return {};
			return std::filesystem::path{ value };
		}
	} // namespace

	std::filesystem::path PlatformUtils::GetUserDataDirectory()
	{
#if defined(BS_PLATFORM_WINDOWS)
		const std::filesystem::path localAppData = EnvironmentDirectory("LOCALAPPDATA");
		if (!localAppData.empty()) return localAppData;
#else
		std::filesystem::path xdgDataHome = EnvironmentDirectory("XDG_DATA_HOME");
		if (!xdgDataHome.empty()) return xdgDataHome;
#endif
#if defined(BS_PLATFORM_MACOS)
		return HomeDirectory() / "Library" / "Application Support";
#else
		return HomeDirectory() / ".local" / "share";
#endif
	}

	std::filesystem::path PlatformUtils::GetUserConfigDirectory()
	{
#if defined(BS_PLATFORM_WINDOWS)
		const std::filesystem::path appData = EnvironmentDirectory("APPDATA");
		if (!appData.empty()) return appData;
#else
		std::filesystem::path xdgConfigHome = EnvironmentDirectory("XDG_CONFIG_HOME");
		if (!xdgConfigHome.empty()) return xdgConfigHome;
#endif
#if defined(BS_PLATFORM_MACOS)
		return HomeDirectory() / "Library" / "Application Support";
#else
		return HomeDirectory() / ".config";
#endif
	}

	Result<void> PlatformUtils::MoveToTrash(const std::filesystem::path& path)
	{
		if (path.empty()) return MakeError(ErrorCode::InvalidArgument, "MoveToTrash: the path is empty");

		const std::filesystem::path absolute = std::filesystem::absolute(path);
		if (!FileSystem::Exists(absolute))
		{
			return MakeError(ErrorCode::FileNotFound, "MoveToTrash: '{}' does not exist", FileSystem::ToUtf8(absolute));
		}

#if defined(BS_PLATFORM_WINDOWS)
		// IFileOperation with FOFX_RECYCLEONDELETE is the supported way: the shell
		// moves the item into the recycle bin and keeps the undo entry a plain delete
		// cannot.
		const HRESULT initialized = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		struct ComGuard
		{
			bool Owned = false;
			~ComGuard()
			{
				if (Owned) ::CoUninitialize();
			}
		} guard;
		guard.Owned = SUCCEEDED(initialized);

		Microsoft::WRL::ComPtr<IFileOperation> operation;
		const HRESULT created = ::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
		if (FAILED(created))
		{
			return MakeError(
				ErrorCode::IoError, "MoveToTrash: IFileOperation could not be created (0x{:08x})", static_cast<unsigned long>(created));
		}
		// The flags of 03-CoreSystems.md section 3.14. FOFX_NOXPACK and
		// FOFX_NOCOPYHEADER are not in the SDK -- nothing by those names exists on
		// IFileOperation -- so they are not here; MSVC stopped the build on both.
		operation->SetOperationFlags(FOFX_RECYCLEONDELETE | FOFX_RENAME);
		operation->SetProgressTitle(L"Moving to recycle bin");

		// The shell takes a pidl list; SHCreateItemFromParsingName builds one from a
		// path without touching the ANSI code page (14 section 14.3.2).
		const std::string utf8 = FileSystem::ToUtf8(absolute);
		const int length = ::MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
		std::wstring wide(length > 0 ? static_cast<size_t>(length) : 0, L'\0');
		if (length > 0) ::MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), length);

		PIDLIST_ABSOLUTE itemId = nullptr;
		const HRESULT parsed = ::SHCreateItemFromParsingName(wide.c_str(), nullptr, IID_PPV_ARGS(&itemId));
		if (FAILED(parsed) || itemId == nullptr)
		{
			return MakeError(ErrorCode::FileNotFound, "MoveToTrash: '{}' is not a shell item", FileSystem::ToUtf8(absolute));
		}

		const ITEMIDLIST_ABSOLUTE_ARRAY items{ itemId, nullptr };
		const HRESULT performed = operation->DeleteItems(&items, nullptr);
		::ILFree(itemId);
		if (FAILED(performed))
		{
			return MakeError(ErrorCode::IoError, "MoveToTrash: the recycle bin refused '{}' (0x{:08x})", FileSystem::ToUtf8(absolute),
				static_cast<unsigned long>(performed));
		}
		return {};
#elif defined(BS_PLATFORM_MACOS)
		// The Cocoa call lives in PlatformUtilsMac.mm: a .cpp cannot hold Objective-C.
		return PlatformMac::MoveToTrash(absolute);
#elif defined(BS_PLATFORM_LINUX)
		const std::filesystem::path trash = TrashDirectory();
		if (trash.empty())
		{
			return MakeError(ErrorCode::Unsupported, "MoveToTrash: neither $XDG_DATA_HOME nor $HOME is set");
		}
		const std::filesystem::path files = trash / "files";
		const std::filesystem::path info = trash / "info";
		const Result<void> filesCreated = FileSystem::CreateDirectories(files);
		if (filesCreated.IsError()) return filesCreated;
		const Result<void> infoCreated = FileSystem::CreateDirectories(info);
		if (infoCreated.IsError()) return infoCreated;

		const std::filesystem::path destination = files / UniqueTrashName(files, absolute.filename());
		std::error_code moveError;
		std::filesystem::rename(absolute, destination, moveError);
		if (moveError)
		{
			// A different filesystem cannot be renamed into; a copy plus a remove is
			// what the same move means for the user.
			if (std::filesystem::is_directory(absolute))
			{
				std::filesystem::copy(absolute, destination, std::filesystem::copy_options::recursive);
			}
			else
			{
				std::filesystem::copy_file(absolute, destination);
			}
			std::filesystem::remove_all(absolute);
		}

		// The .trashinfo names the item's original location, percent-encoded, so the
		// file manager can put it back.
		const std::string infoName = FileSystem::ToUtf8(destination.filename()) + ".trashinfo";
		std::ofstream trashInfo(info / std::filesystem::path{ infoName });
		if (!trashInfo)
		{
			return MakeError(ErrorCode::IoError, "MoveToTrash: '{}' could not be described in the trash", FileSystem::ToUtf8(absolute));
		}
		trashInfo << "[Trash Info]\nPath=" << EncodeTrashPath(FileSystem::ToUtf8(absolute)) << "\nDeletionDate=" << TrashDeletionDate()
				  << "\n";
		trashInfo.flush();
		if (!trashInfo)
		{
			return MakeError(
				ErrorCode::IoError, "MoveToTrash: the trash entry for '{}' could not be written", FileSystem::ToUtf8(absolute));
		}
		return {};
#else
#error "unknown platform"
#endif
	}
} // namespace Basalt
