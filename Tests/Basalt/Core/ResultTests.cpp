// Result tests, docs/design/13-Testing.md section 13.3.2 (Core table).

#include "Basalt/Core/Result.h"

#include "Common/ChildProcess.h"

#include <doctest.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

#ifndef BS_TEST_EXECUTABLE
#error "BasaltTests must be compiled with BS_TEST_EXECUTABLE"
#endif

// A function returning Result<int> succeeds by returning a plain value and
// fails by returning an Error: both constructors are implicit
// (03 section 3.1.3).
static Basalt::Result<int> MakeSuccess()
{
	return 42;
}

static Basalt::Result<int> MakeFailure()
{
	return Basalt::MakeError(Basalt::ErrorCode::IoError, "disk on fire");
}

// BS_TRY_ASSIGN move-assigns the value of a successful result into the
// already declared variable (03 section 3.1.3).
static Basalt::Result<std::string> TryAssignPath()
{
	std::string path;
	BS_TRY_ASSIGN(path, Basalt::Result<std::string>(std::string("/game/level.basalt")));
	return path;
}

// BS_RETURN_IF_ERROR returns the error of a failed sub-result from the
// enclosing function — here a Result<void> error into a Result<int> return —
// and lets a successful one fall through (03 section 3.1.3).
static Basalt::Result<int> Propagate(bool fail)
{
	if (fail) BS_RETURN_IF_ERROR(Basalt::Result<void>(Basalt::MakeError(Basalt::ErrorCode::Busy, "export running")));

	int value = 0;
	BS_TRY_ASSIGN(value, Basalt::Result<int>(7));
	return value;
}

TEST_SUITE("Unit")
{
	TEST_CASE("Core: Result carries value or error")
	{
		// Result<int> as a success: ok-checks, value access and ValueOr.
		Basalt::Result<int> success = MakeSuccess();
		CHECK(success.IsOk());
		CHECK_FALSE(success.IsError());
		CHECK(static_cast<bool>(success));
		CHECK(success.GetValue() == 42);
		CHECK(success.ValueOr(-1) == 42);

		// Result<int> as a failure: error code and message.
		Basalt::Result<int> failure = MakeFailure();
		CHECK_FALSE(failure.IsOk());
		CHECK(failure.IsError());
		CHECK_FALSE(static_cast<bool>(failure));
		CHECK(failure.GetError().Code == Basalt::ErrorCode::IoError);
		CHECK(failure.GetError().Message == "disk on fire");
		CHECK(failure.ValueOr(-1) == -1);

		// MakeError formats its message (03 section 3.1.3).
		const Basalt::Error error = Basalt::MakeError(Basalt::ErrorCode::NotFound, "asset {} missing", "hero");
		CHECK(error.Code == Basalt::ErrorCode::NotFound);
		CHECK(error.Message == "asset hero missing");

		// Result<void>: default-constructed is a success; constructible from
		// an Error; no value accessors.
		Basalt::Result<void> voidSuccess;
		CHECK(voidSuccess.IsOk());
		CHECK(static_cast<bool>(voidSuccess));
		Basalt::Result<void> voidFailure = Basalt::MakeError(Basalt::ErrorCode::Cancelled, "user cancelled");
		CHECK(voidFailure.IsError());
		CHECK_FALSE(static_cast<bool>(voidFailure));
		CHECK(voidFailure.GetError().Code == Basalt::ErrorCode::Cancelled);
		CHECK(voidFailure.GetError().Message == "user cancelled");

		// GetValue() && moves the value out of a success.
		Basalt::Result<std::string> movable = Basalt::Result<std::string>(std::string("hello"));
		std::string moved = std::move(movable).GetValue();
		CHECK(moved == "hello");

		// The propagation macros, including a Result<void> error returned
		// from a Result<int> function.
		CHECK(TryAssignPath().GetValue() == "/game/level.basalt");
		CHECK(Propagate(false).GetValue() == 7);
		const Basalt::Result<int> propagated = Propagate(true);
		CHECK(propagated.IsError());
		CHECK(propagated.GetError().Code == Basalt::ErrorCode::Busy);
		CHECK(propagated.GetError().Message == "export running");

		// ErrorCodeToString returns the exact enumerator names
		// (03 section 3.1.3).
		CHECK(std::string_view(Basalt::ErrorCodeToString(Basalt::ErrorCode::Unknown)) == "Unknown");
		CHECK(std::string_view(Basalt::ErrorCodeToString(Basalt::ErrorCode::InvalidArgument)) == "InvalidArgument");
		CHECK(std::string_view(Basalt::ErrorCodeToString(Basalt::ErrorCode::NotFound)) == "NotFound");
		CHECK(std::string_view(Basalt::ErrorCodeToString(Basalt::ErrorCode::CorruptAsset)) == "CorruptAsset");

		// GetValue() on an error result is a bug and the verify aborts. Run
		// in a child process because it terminates this one (the same pattern
		// as 'Log: verify aborts in subprocess').
		const std::string errFile = "basalt-result-get-value-death-stderr.txt";
		int status = 0;
		const bool started = Basalt::Testing::RunChildProcess(BS_TEST_EXECUTABLE, { "--death-test", "result-get-value" }, errFile, status);

		// The child ran and aborted; a zero status would mean it did not.
		REQUIRE_MESSAGE(started, "the child never started: ", errFile);
		CHECK_MESSAGE(status != 0, "RunChildProcess status: ", status);

		std::FILE* file = std::fopen(errFile.c_str(), "r");
		REQUIRE_MESSAGE(file != nullptr, "cannot open ", errFile);
		std::string contents;
		char buffer[512];
		while (std::fgets(buffer, sizeof(buffer), file) != nullptr)
			contents += buffer;
		std::fclose(file);
		std::remove(errFile.c_str());

		CHECK_MESSAGE(contents.find("Result::GetValue on error: missing item") != std::string::npos, "child wrote ", contents.size(),
			" bytes: [", contents, "]");
		CHECK_MESSAGE(contents.find("Assertion failed") != std::string::npos, "child wrote ", contents.size(), " bytes: [", contents, "]");

		// GetError() on a successful result is a bug and the verify aborts;
		// again in a child process.
		const std::string errFile2 = "basalt-result-get-error-death-stderr.txt";
		int status2 = 0;
		const bool started2 =
			Basalt::Testing::RunChildProcess(BS_TEST_EXECUTABLE, { "--death-test", "result-get-error-on-success" }, errFile2, status2);

		REQUIRE_MESSAGE(started2, "the child never started: ", errFile2);
		CHECK_MESSAGE(status2 != 0, "RunChildProcess status: ", status2);

		std::FILE* file2 = std::fopen(errFile2.c_str(), "r");
		REQUIRE_MESSAGE(file2 != nullptr, "cannot open ", errFile2);
		std::string contents2;
		while (std::fgets(buffer, sizeof(buffer), file2) != nullptr)
			contents2 += buffer;
		std::fclose(file2);
		std::remove(errFile2.c_str());

		CHECK_MESSAGE(contents2.find("Result::GetError on success") != std::string::npos, "child wrote ", contents2.size(), " bytes: [",
			contents2, "]");
		CHECK_MESSAGE(
			contents2.find("Assertion failed") != std::string::npos, "child wrote ", contents2.size(), " bytes: [", contents2, "]");
	}
}
