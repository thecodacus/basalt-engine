// The message constants shared by the two SelfTestProbe probes
// (Tests/Basalt/Testing/SelfTestProbes.cpp) and the enforcing test that runs
// them (Tests/Basalt/Testing/ExpectedLogErrorTests.cpp). Keeping the probes
// and their checker in agreement on these literals means the two can never
// drift apart. The strings carry no regex metacharacters or braces, so they
// double safely as a regex pattern and an fmt format string.

#pragma once

namespace Basalt::Testing::SelfTestProbes
{
	// The tag both probes log under (the tag of the BS_CORE_ERROR macros).
	inline constexpr const char* Tag = "Core";

	// Probe 1 logs this error without declaring it.
	inline constexpr const char* UndeclaredMessage = "self-test-probe undeclared error";

	// Probe 2 declares ExpectedCount errors matching ExpectedPattern but logs
	// only LoggedCount of them.
	inline constexpr const char* ExpectedPattern = "self-test-probe expected error";
	inline constexpr int ExpectedCount = 2;
	inline constexpr int LoggedCount = 1;
}
