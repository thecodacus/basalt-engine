// The two internal probe tests of "Testing: expected log errors are enforced"
// (docs/design/13-Testing.md section 13.3.2, Testing table). They live in the
// skipped doctest suite SelfTestProbe so a normal run never executes them; the
// enforcing test in ExpectedLogErrorTests.cpp runs them in a nested doctest run
// with --no-skip. Compiled only when BS_TEST_SELF_TEST_PROBES is ON
// (02-RepoAndBuild.md section 2.2.8).

#include "Basalt/Core/Log.h"
#include "Basalt/Testing/SelfTestProbeMessages.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

TEST_SUITE("SelfTestProbe")
{
	// Probe 1: logs an error it never declared. TestEnvironment must fail this
	// test with "Unexpected error log [Core] <message>" (13-Testing.md section
	// 13.2.1, check 1).
	TEST_CASE("probe: undeclared error" * doctest::skip())
	{
		Basalt::Testing::TestEnvironment env;
		BS_CORE_ERROR(Basalt::Testing::SelfTestProbes::UndeclaredMessage);
	}

	// Probe 2: declares ExpectedCount expected errors but logs only LoggedCount.
	// TestEnvironment must fail this test with the count-mismatch message of
	// 13-Testing.md section 13.2.1, check 2.
	TEST_CASE("probe: expected error count mismatch" * doctest::skip())
	{
		Basalt::Testing::TestEnvironment env;
		env.ExpectLogError(Basalt::Testing::SelfTestProbes::Tag, Basalt::Testing::SelfTestProbes::ExpectedPattern,
			Basalt::Testing::SelfTestProbes::ExpectedCount);
		BS_CORE_ERROR(Basalt::Testing::SelfTestProbes::ExpectedPattern);
	}
}
