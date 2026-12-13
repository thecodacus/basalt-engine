#include "Basalt/Core/Assert.h"

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <cstdlib>

namespace Basalt::Detail
{
	// The report of 03 section 3.3.1: log, flush, break into an attached
	// debugger, then abort, which the crash handler turns into its report.
	[[noreturn]] static void Report(const char* file, int line, const char* expression, const std::string& message)
	{
		BS_CORE_CRITICAL_TAG("Core", "Assertion failed: {} at {}:{} {}", expression, file, line, message);
		Log::Flush();
		if (PlatformUtils::IsDebuggerAttached()) BS_DEBUGBREAK();
		std::abort();
	}

	void AssertFailed(const char* file, int line, const char* expression)
	{
		Report(file, line, expression, "");
	}

	void AssertFailed(const char* file, int line, const char* expression, const std::string& message)
	{
		Report(file, line, expression, message);
	}
}
