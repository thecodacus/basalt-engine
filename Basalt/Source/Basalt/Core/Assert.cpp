#include "Basalt/Core/Assert.h"

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"

#include <cstdlib>

namespace Basalt::Detail
{
	namespace
	{
		// NOTE (M1.13): the PlatformUtils::IsDebuggerAttached() check with
		// BS_DEBUGBREAK() arrives with the crash handler.
		[[noreturn]] void Report(const char* file, int line, const char* expression, const std::string& message)
		{
			BS_CORE_CRITICAL_TAG("Core", "Assertion failed: {} at {}:{} {}", expression, file, line, message);
			Log::Flush();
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
