// Platform utilities, docs/design/03-CoreSystems.md section 3.14.
//
// NOTE (M1.13): GetPlatformName and SleepMilliseconds land here for now
// (BasaltRuntime --version and the Application frame pacing need them; the
// frame sequence of 01 section 1.6.3 step 12 paces with
// PlatformUtils::SleepMilliseconds); the rest of section 3.14 arrives with
// the milestones that need it.

#pragma once

#include <cstdint>
#include <string>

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
	};
}
