// Platform utilities, docs/design/03-CoreSystems.md section 3.14.
//
// NOTE (M1.13): GetPlatformName, SleepMilliseconds and
// SetCurrentThreadName land here for now (BasaltRuntime --version, the
// Application frame pacing and the M1.9 ThreadPool need them; the frame
// sequence of 01 section 1.6.3 step 12 paces with
// PlatformUtils::SleepMilliseconds, and ThreadPool names its workers with
// SetCurrentThreadName); the rest of section 3.14 arrives with the
// milestones that need it.

#pragma once

#include <cstdint>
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
	};
}
