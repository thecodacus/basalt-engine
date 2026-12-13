// Platform utilities implementation, docs/design/03-CoreSystems.md
// section 3.14. Platform #ifdefs are allowed here (14 section 14.5).

#include "Basalt/Platform/PlatformUtils.h"

#include <algorithm>
#include <chrono>
#include <thread>

#if defined(BS_PLATFORM_WINDOWS)
#include <io.h>
#include <windows.h>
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
}
