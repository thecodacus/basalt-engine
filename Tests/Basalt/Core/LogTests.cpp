// Log tests, docs/design/13-Testing.md section 13.3.2 (Log table).

#include "Basalt/Core/Log.h"

#include "Common/ChildProcess.h"

#include <doctest.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#ifndef BS_TEST_EXECUTABLE
#error "BasaltTests must be compiled with BS_TEST_EXECUTABLE"
#endif

TEST_SUITE("Unit")
{
	TEST_CASE("Log: verify aborts in subprocess")
	{
		// Run `BasaltTests --death-test verify` as a child process; its
		// stderr is redirected into a file because the scenario aborts.
		const std::string errFile = "basalt-verify-death-stderr.txt";
		int status = 0;
		const bool started = Basalt::Testing::RunChildProcess(BS_TEST_EXECUTABLE, { "--death-test", "verify" }, errFile, status);

		// The child ran and terminated abnormally, which is what the scenario
		// asks for. A status of zero would mean it survived the verify.
		REQUIRE_MESSAGE(started, "the child never started: ", errFile);
		CHECK_MESSAGE(status != 0, "RunChildProcess status: ", status);

		// Its stderr contains the verify message.
		std::FILE* file = std::fopen(errFile.c_str(), "r");
		REQUIRE_MESSAGE(file != nullptr, "cannot open ", errFile);
		std::string contents;
		char buffer[512];
		while (std::fgets(buffer, sizeof(buffer), file) != nullptr)
			contents += buffer;
		std::fclose(file);
		std::remove(errFile.c_str());

		CHECK_MESSAGE(contents.find("Death test 'verify': this verify always fails") != std::string::npos, "child wrote ", contents.size(),
			" bytes: [", contents, "]");
		CHECK_MESSAGE(contents.find("Assertion failed") != std::string::npos, "child wrote ", contents.size(), " bytes: [", contents, "]");
	}

	TEST_CASE("Log: ring buffer sequence and cursor")
	{
		// The log is already initialised by TestMain with the default
		// capacity of 10000 records; clear it so the run starts clean.
		Basalt::Log::ClearRingBuffer();
		Basalt::Log::ResetErrorCounter();

		// 10,050 records are written.
		for (int i = 0; i < 10050; ++i)
			BS_CORE_INFO("record {}", i);

		// Sequence numbers strictly increase.
		const Basalt::LogQueryResult all = Basalt::Log::Query(0, Basalt::LogLevel::Trace, 20000);
		REQUIRE_FALSE(all.Records.empty());
		for (size_t i = 1; i < all.Records.size(); ++i)
			CHECK(all.Records[i].Sequence > all.Records[i - 1].Sequence);

		// The 50 oldest records were evicted (capacity 10000).
		CHECK(all.Records.size() == 10000);
		CHECK(all.Records.front().Message == "record 50");

		// The query reports truncation: the oldest retained sequence is
		// greater than 1, so a cursor before it lost records.
		CHECK(all.Truncated);
		CHECK(all.Records.front().Sequence > 1);

		// A query after a sequence inside the ring returns only records
		// after that sequence.
		const uint64_t cursor = all.Records[all.Records.size() / 2].Sequence;
		const Basalt::LogQueryResult after = Basalt::Log::Query(cursor, Basalt::LogLevel::Trace, 20000);
		CHECK_FALSE(after.Records.empty());
		CHECK(after.Records.front().Sequence > cursor);
		for (const Basalt::LogRecord& record : after.Records)
			CHECK(record.Sequence > cursor);

		// NextSequence is the sequence of the last scanned record.
		CHECK(after.NextSequence == after.Records.back().Sequence);

		// A cursor at the latest sequence scans nothing and keeps the cursor.
		const Basalt::LogQueryResult none = Basalt::Log::Query(Basalt::Log::GetLatestSequence(), Basalt::LogLevel::Trace, 100);
		CHECK(none.Records.empty());
		CHECK(none.NextSequence == Basalt::Log::GetLatestSequence());
		CHECK_FALSE(none.Truncated);
	}

	TEST_CASE("Log: error counter counts per tag")
	{
		Basalt::Log::ClearRingBuffer();
		Basalt::Log::ResetErrorCounter();

		// 3 expected errors are declared.
		Basalt::Log::PushExpectedError("Renderer: expected one");
		Basalt::Log::PushExpectedError("Renderer: expected two");
		Basalt::Log::PushExpectedError("Script: expected critical");

		// 2 Renderer errors and 1 Script critical are logged, and they are
		// not the declared ones, so they are unexpected.
		BS_CORE_ERROR_TAG("Renderer", "unexpected error {}", 1);
		BS_CORE_ERROR_TAG("Renderer", "unexpected error {}", 2);
		Basalt::Log::WriteScript(Basalt::LogLevel::Critical, "Tests/X.lua", 10, "unexpected critical");

		// The per-tag counts are 2 and 1.
		CHECK(Basalt::Log::GetUnexpectedErrorCount("Renderer") == 2);
		CHECK(Basalt::Log::GetUnexpectedErrorCount("Script") == 1);
		CHECK(Basalt::Log::GetUnexpectedErrorCount() == 3);

		// Expected errors do not count: declare one and log a matching one.
		Basalt::Log::ResetErrorCounter();
		Basalt::Log::PushExpectedError("Asset: .*missing.*");
		BS_CORE_ERROR_TAG("Asset", "texture missing from pak");
		CHECK(Basalt::Log::GetUnexpectedErrorCount() == 0);
		Basalt::Log::PopExpectedError();

		// After a reset both are 0.
		Basalt::Log::ResetErrorCounter();
		CHECK(Basalt::Log::GetUnexpectedErrorCount() == 0);
		CHECK(Basalt::Log::GetUnexpectedErrorCount("Renderer") == 0);
		CHECK(Basalt::Log::GetUnexpectedErrorCount("Script") == 0);
	}

	TEST_CASE("Log: tagged macros set tag")
	{
		Basalt::Log::ClearRingBuffer();
		Basalt::Log::ResetErrorCounter();

		// A tagged core info macro with tag Physics...
		BS_CORE_INFO_TAG("Physics", "tagged message {}", 7);
		// ...and an untagged core macro.
		BS_CORE_INFO("untagged message");

		// The records' tags are Physics and Core.
		const Basalt::LogQueryResult result = Basalt::Log::Query(Basalt::Log::GetLatestSequence() - 2, Basalt::LogLevel::Trace, 10);
		REQUIRE(result.Records.size() == 2);
		CHECK(result.Records[0].Tag == "Physics");
		CHECK(result.Records[0].Message == "tagged message 7");
		CHECK(result.Records[1].Tag == "Core");
		CHECK(result.Records[1].Message == "untagged message");
	}

	TEST_CASE("Log: every level has one name")
	{
		// 11-AgentControl.md section 11.4.2's editor.setLogLevel takes the level by
		// name and answers with the level it replaced, so the spelling comes from the
		// enumeration's owner and not from a switch in the RPC layer.
		CHECK(std::string_view(Basalt::LogLevelToString(Basalt::LogLevel::Trace)) == "Trace");
		CHECK(std::string_view(Basalt::LogLevelToString(Basalt::LogLevel::Info)) == "Info");
		CHECK(std::string_view(Basalt::LogLevelToString(Basalt::LogLevel::Warn)) == "Warn");
		CHECK(std::string_view(Basalt::LogLevelToString(Basalt::LogLevel::Error)) == "Error");

		// A value that is not a level is not worth an assert in the function that
		// exists to be called by a logger: it answers with the level everyone uses.
		CHECK(std::string_view(Basalt::LogLevelToString(static_cast<Basalt::LogLevel>(99))) == "Info");
	}
}
