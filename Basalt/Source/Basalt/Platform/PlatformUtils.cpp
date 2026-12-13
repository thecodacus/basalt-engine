// Platform utilities implementation, docs/design/03-CoreSystems.md
// section 3.14. Platform #ifdefs are allowed here (14 section 14.5).

#include "Basalt/Platform/PlatformUtils.h"

#include <algorithm>
#include <chrono>
#include <thread>

#if defined(BS_PLATFORM_WINDOWS)
#include <windows.h>
#else
#include <pthread.h>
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
}
