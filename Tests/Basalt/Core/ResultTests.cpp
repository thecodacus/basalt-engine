// Result tests, docs/design/13-Testing.md section 13.3.2 (Core table).

#include "Basalt/Core/Result.h"

#include <doctest.h>

#include <cstdio>
#include <cstdlib>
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
		std::remove(errFile.c_str());

		const std::string command = "\"" + std::string(BS_TEST_EXECUTABLE) + "\" --death-test result-get-value 2> \"" + errFile + "\"";
		const int status = std::system(command.c_str());

		CHECK(status != 0);

		std::FILE* file = std::fopen(errFile.c_str(), "r");
		REQUIRE(file != nullptr);
		std::string contents;
		char buffer[512];
		while (std::fgets(buffer, sizeof(buffer), file) != nullptr)
			contents += buffer;
		std::fclose(file);
		std::remove(errFile.c_str());

		CHECK(contents.find("Result::GetValue on error: missing item") != std::string::npos);
		CHECK(contents.find("Assertion failed") != std::string::npos);

		// GetError() on a successful result is a bug and the verify aborts;
		// again in a child process.
		const std::string errFile2 = "basalt-result-get-error-death-stderr.txt";
		std::remove(errFile2.c_str());

		const std::string command2 =
			"\"" + std::string(BS_TEST_EXECUTABLE) + "\" --death-test result-get-error-on-success 2> \"" + errFile2 + "\"";
		const int status2 = std::system(command2.c_str());

		CHECK(status2 != 0);

		std::FILE* file2 = std::fopen(errFile2.c_str(), "r");
		REQUIRE(file2 != nullptr);
		std::string contents2;
		while (std::fgets(buffer, sizeof(buffer), file2) != nullptr)
			contents2 += buffer;
		std::fclose(file2);
		std::remove(errFile2.c_str());

		CHECK(contents2.find("Result::GetError on success") != std::string::npos);
		CHECK(contents2.find("Assertion failed") != std::string::npos);
	}
}
