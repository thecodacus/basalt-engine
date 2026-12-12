// Basalt asserts, docs/design/03-CoreSystems.md section 3.3.1.
//
// BS_CORE_ASSERT and BS_CORE_ASSERT_NOT_REACHED exist where BS_ENABLE_ASSERTS
// is defined (Debug, Release) and compile to ((void)0) in Dist, where the
// condition is then not evaluated at all: assert conditions must have no side
// effects (14 section 14.5, clang-tidy bugprone-assert-side-effect).
// BS_CORE_VERIFY stays in every configuration, Dist included.
//
// Asserts never validate user, agent, file or script input; those paths
// return Result (03 section 3.1.3).

#pragma once

#include <spdlog/fmt/fmt.h>

#include <string>

namespace Basalt::Detail
{
	// Reports the failed assert and does not return (03 section 3.3.1).
	[[noreturn]] void AssertFailed(const char* file, int line, const char* expression);
	[[noreturn]] void AssertFailed(const char* file, int line, const char* expression, const std::string& message);
}

#if defined(BS_ENABLE_ASSERTS)

#define BS_CORE_ASSERT(condition, ...)                                                                               \
	do                                                                                                               \
	{                                                                                                                \
		if (!(condition)) [[unlikely]]                                                                               \
			::Basalt::Detail::AssertFailed(__FILE__, __LINE__, #condition __VA_OPT__(, ::fmt::format(__VA_ARGS__))); \
	} while (false)

#define BS_CORE_ASSERT_NOT_REACHED() ::Basalt::Detail::AssertFailed(__FILE__, __LINE__, "unreachable code reached")

#else

#define BS_CORE_ASSERT(condition, ...) ((void)0)
#define BS_CORE_ASSERT_NOT_REACHED() ((void)0)

#endif

// All configurations, Dist included.
#define BS_CORE_VERIFY(condition, ...)                                                                               \
	do                                                                                                               \
	{                                                                                                                \
		if (!(condition)) [[unlikely]]                                                                               \
			::Basalt::Detail::AssertFailed(__FILE__, __LINE__, #condition __VA_OPT__(, ::fmt::format(__VA_ARGS__))); \
	} while (false)
