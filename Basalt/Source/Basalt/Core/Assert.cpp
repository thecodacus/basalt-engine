#include "Basalt/Core/Assert.h"

#include <cstdio>
#include <cstdlib>

namespace Basalt::Detail
{
	namespace
	{
		// NOTE (M1.2): the report becomes
		// BS_CORE_CRITICAL_TAG("Core", "Assertion failed: {} at {}:{} {}", ...)
		// followed by Log::Flush(), the PlatformUtils::IsDebuggerAttached()
		// check with BS_DEBUGBREAK() and std::abort() (03 section 3.3.1).
		// Until Log and PlatformUtils exist the report goes to stderr.
		[[noreturn]] void Report(const char* file, int line, const char* expression, const std::string& message)
		{
			std::fprintf(stderr, "[CRITICAL][Core] Assertion failed: %s at %s:%d %s\n", expression, file, line, message.c_str());
			std::fflush(stderr);
			std::abort();
		}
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
