// Log tests, docs/design/13-Testing.md section 13.3.2 (Log table).
// The remaining Log tests arrive with the logging system in M1.2.

#include <doctest.h>

#include <cstdio>
#include <cstdlib>
#include <string>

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
		std::remove(errFile.c_str());

		const std::string command = "\"" + std::string(BS_TEST_EXECUTABLE) + "\" --death-test verify 2> \"" + errFile + "\"";
		const int status = std::system(command.c_str());

		// The exit code is non-zero (the scenario aborts the process).
		CHECK(status != 0);

		// Its stderr contains the verify message.
		std::FILE* file = std::fopen(errFile.c_str(), "r");
		REQUIRE(file != nullptr);
		std::string contents;
		char buffer[512];
		while (std::fgets(buffer, sizeof(buffer), file) != nullptr)
			contents += buffer;
		std::fclose(file);
		std::remove(errFile.c_str());

		CHECK(contents.find("Death test 'verify': this verify always fails") != std::string::npos);
		CHECK(contents.find("Assertion failed") != std::string::npos);
	}
}
