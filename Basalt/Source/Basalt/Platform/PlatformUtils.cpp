// Platform utilities implementation, docs/design/03-CoreSystems.md
// section 3.14. Platform #ifdefs are allowed here (14 section 14.5).

#include "Basalt/Platform/PlatformUtils.h"

#include <chrono>
#include <thread>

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
}
