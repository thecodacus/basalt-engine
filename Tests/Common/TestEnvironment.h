// TestEnvironment, docs/design/13-Testing.md section 13.2.1.
//
// The base fixture for every test that touches engine code beyond
// Core/Base.h. It gives each test a private temp directory, lets the test
// declare the error logs it expects, and fails the test on any error log it
// did not declare. A doctest reporter listener (registered in the matching
// .cpp) tracks failed assertions per test case so the cleanup step knows
// whether to keep the temp directory.

#pragma once

#include "Basalt/Core/Log.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Testing
{
	// The two end-of-test failure messages of 13-Testing.md section 13.2.1.
	// TestEnvironment raises them with FAIL_CHECK; a test that asserts on them
	// (the SelfTestProbe enforcing test) builds the expected text with these,
	// so the producer and the checker can never drift apart.
	std::string FormatUnexpectedErrorMessage(std::string_view tag, std::string_view message);
	std::string FormatCountMismatchMessage(int declaredCount, std::string_view tag, std::string_view pattern, int matchedCount);

	class TestEnvironment
	{
	public:
		TestEnvironment();
		~TestEnvironment();

		TestEnvironment(const TestEnvironment&) = delete;
		TestEnvironment& operator=(const TestEnvironment&) = delete;
		TestEnvironment(TestEnvironment&&) = delete;
		TestEnvironment& operator=(TestEnvironment&&) = delete;

		// Declares that exactly `count` Error/Critical records whose tag equals
		// `tag` (or any tag when `tag` is "*") and whose message matches
		// `messageRegex` (search semantics) will be logged during this test.
		// Must be called before the records are logged. It also pushes the
		// pattern "<Tag>: <regex>" (".*: <regex>" for "*") with
		// Log::PushExpectedError so the global error counter ignores those
		// records.
		void ExpectLogError(std::string_view tag, std::string_view messageRegex, int count = 1);

		// This test's private, empty temp directory
		// <build>/test-results/Temp/<sanitised test name>-<8 random hex>/.
		const std::filesystem::path& GetTempDirectory() const { return m_TempDirectory; }

		// The repository's Tests/Data directory; its absolute path arrives as
		// the compile definition BS_TEST_DATA_DIR.
		static const std::filesystem::path& GetDataDirectory();

		// Every log record written since construction at or above `minLevel`,
		// oldest first.
		std::vector<LogRecord> GetLogRecords(LogLevel minLevel) const;

	private:
		struct ExpectedError
		{
			std::string Tag;   // "*" matches any tag
			std::string Regex; // ECMAScript regex, search semantics
			int Count = 1;
			int Matched = 0;
		};

		std::vector<ExpectedError> m_Expectations;
		std::filesystem::path m_TempDirectory;
		uint64_t m_StartSequence = 0;
	};
}
