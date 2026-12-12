#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <spdlog/fmt/fmt.h>

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <random>
#include <regex>
#include <string>

// The doctest reporter listener that tracks failed assertions per test case
// and the name of the running test case (13-Testing.md section 13.2.1,
// cleanup). DOCTEST_REGISTER_LISTENER prepends it to every doctest context
// this binary runs, so it is active before the first test case.

namespace
{
	class FailedAssertionListener final : public doctest::IReporter
	{
	public:
		explicit FailedAssertionListener(const doctest::ContextOptions&) { s_Active = this; }

		void test_case_start(const doctest::TestCaseData& testCase) override
		{
			m_CurrentTest = testCase.m_name;
			m_FailedAssertions = 0;
		}
		void test_case_reenter(const doctest::TestCaseData& testCase) override { m_CurrentTest = testCase.m_name; }

		void log_assert(const doctest::AssertData& assertData) override
		{
			if (assertData.m_failed) ++m_FailedAssertions;
		}
		void log_message(const doctest::MessageData& message) override
		{
			// FAIL_CHECK and FAIL route through log_message (not log_assert);
			// INFO and MESSAGE carry is_warn and must not count.
			if (!(message.m_severity & doctest::assertType::is_warn)) ++m_FailedAssertions;
		}

		// The remaining IReporter callbacks are unused.
		void report_query(const doctest::QueryData&) override {}
		void test_run_start() override {}
		void test_run_end(const doctest::TestRunStats&) override {}
		void test_case_end(const doctest::CurrentTestCaseStats&) override {}
		void test_case_exception(const doctest::TestCaseException&) override {}
		void subcase_start(const doctest::SubcaseSignature&) override {}
		void subcase_end() override {}
		void test_case_skipped(const doctest::TestCaseData&) override {}

		static inline FailedAssertionListener* s_Active = nullptr;

		std::string m_CurrentTest;
		int m_FailedAssertions = 0;
	};

	DOCTEST_REGISTER_LISTENER("basalt-failed-assertions", 0, FailedAssertionListener);

	FailedAssertionListener* ActiveListener()
	{
		return FailedAssertionListener::s_Active;
	}

	// Failed assertions in the running test case, 0 outside a doctest run.
	int CurrentFailedAssertionCount()
	{
		FailedAssertionListener* listener = ActiveListener();
		return listener != nullptr ? listener->m_FailedAssertions : 0;
	}

	// The running test case's name, "unknown" outside a doctest run.
	std::string CurrentTestCaseName()
	{
		FailedAssertionListener* listener = ActiveListener();
		return listener != nullptr ? listener->m_CurrentTest : std::string("unknown");
	}

	// Replaces every character that is not safe in a file name with '_'.
	std::string SanitiseForFileName(std::string_view text)
	{
		std::string result;
		result.reserve(text.size());
		for (const char ch : text)
		{
			const bool keep = std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_' || ch == '.';
			result.push_back(keep ? ch : '_');
		}
		return result;
	}

	// Eight random lowercase hex digits, for the temp-directory name.
	std::string RandomHexSuffix()
	{
		static std::mt19937 engine{ std::random_device{}() };
		const uint32_t value = std::uniform_int_distribution<uint32_t>{}(engine);
		return fmt::format("{:08x}", value);
	}
}

namespace Basalt::Testing
{
	std::string FormatUnexpectedErrorMessage(std::string_view tag, std::string_view message)
	{
		return fmt::format("Unexpected error log [{}] {}", tag, message);
	}

	std::string FormatCountMismatchMessage(int declaredCount, std::string_view tag, std::string_view pattern, int matchedCount)
	{
		return fmt::format("Expected {} error log(s) matching [{}] /{}/, saw {}", declaredCount, tag, pattern, matchedCount);
	}

	TestEnvironment::TestEnvironment() : m_StartSequence(Basalt::Log::GetLatestSequence())
	{
		Basalt::Log::ResetErrorCounter();

		const std::filesystem::path tempRoot = std::filesystem::path(BS_TEST_RESULTS_DIR) / "Temp";
		m_TempDirectory = tempRoot / (SanitiseForFileName(CurrentTestCaseName()) + "-" + RandomHexSuffix());

		// If the directory cannot be created the test fails on first use; a
		// failure raised here would be misattributed, so the error is left to
		// surface where the directory is actually touched.
		std::error_code error;
		std::filesystem::create_directories(m_TempDirectory, error);
	}

	TestEnvironment::~TestEnvironment()
	{
		// Check 1: unexpected errors. Every Error/Critical record written since
		// construction is matched against the expectations in declaration
		// order; the first match counts it.
		const std::vector<LogRecord> records = GetLogRecords(LogLevel::Error);
		for (const LogRecord& record : records)
		{
			bool matched = false;
			for (ExpectedError& expectation : m_Expectations)
			{
				const bool tagMatches = expectation.Tag == "*" || expectation.Tag == record.Tag;
				if (tagMatches && std::regex_search(record.Message, std::regex(expectation.Regex)))
				{
					++expectation.Matched;
					matched = true;
					break;
				}
			}
			if (!matched) FAIL_CHECK(FormatUnexpectedErrorMessage(record.Tag, record.Message));
		}

		// Check 2: counts.
		for (const ExpectedError& expectation : m_Expectations)
		{
			if (expectation.Matched != expectation.Count)
				FAIL_CHECK(FormatCountMismatchMessage(expectation.Count, expectation.Tag, expectation.Regex, expectation.Matched));
		}

		// Check 3: cleanup. The temp directory is kept when the test already has
		// a failed assertion (including the FAIL_CHECKs above) so it can be
		// inspected, and deleted otherwise.
		if (CurrentFailedAssertionCount() == 0)
		{
			std::error_code error;
			std::filesystem::remove_all(m_TempDirectory, error);
		}
		else
		{
			// NOTE (M1.10): the native narrow path conversion is banned until
			// FileSystem::ToUtf8 lands (14-CodeStyle.md 14.3.2); marker is below.
			const std::string keptDirectory = m_TempDirectory.string(); // check-allow: string()
			std::printf("Kept temp directory: %s\n", keptDirectory.c_str());
		}

		// Pop every expectation this environment pushed.
		for (size_t i = 0; i < m_Expectations.size(); ++i)
			Basalt::Log::PopExpectedError();
	}

	void TestEnvironment::ExpectLogError(std::string_view tag, std::string_view messageRegex, int count)
	{
		const std::string regexString(messageRegex);

		// Compile the regex here so an invalid pattern fails the test in its body
		// rather than throwing from the destructor.
		const std::regex validator(regexString);
		static_cast<void>(validator);

		m_Expectations.push_back(ExpectedError{ std::string(tag), regexString, count, 0 });

		// Push the pattern with Log so the global error counter ignores the
		// records (13-Testing.md section 13.2.1). "*" becomes ".*".
		const std::string pattern = tag == "*" ? fmt::format(".*: {}", messageRegex) : fmt::format("{}: {}", tag, messageRegex);
		Basalt::Log::PushExpectedError(pattern);
	}

	const std::filesystem::path& TestEnvironment::GetDataDirectory()
	{
		static const std::filesystem::path dataDirectory = BS_TEST_DATA_DIR;
		return dataDirectory;
	}

	std::vector<LogRecord> TestEnvironment::GetLogRecords(LogLevel minLevel) const
	{
		const Basalt::LogQueryResult result = Basalt::Log::Query(m_StartSequence, minLevel, std::numeric_limits<size_t>::max());
		return result.Records;
	}
}
