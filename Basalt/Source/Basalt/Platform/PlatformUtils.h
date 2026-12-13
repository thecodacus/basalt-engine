// Platform utilities, docs/design/03-CoreSystems.md section 3.14.
//
// NOTE (M1.13): only GetPlatformName lands here for now (BasaltRuntime
// --version needs it and platform #ifdefs are not allowed outside
// Platform/, 14 section 14.5); the rest of section 3.14 arrives with the
// milestones that need it.

#pragma once

#include <string>

namespace Basalt
{
	// All static (03 section 3.14).
	class PlatformUtils
	{
	public:
		// "Windows", "macOS" or "Linux".
		static std::string GetPlatformName();
	};
}
