// BasaltTests entry point, docs/design/13-Testing.md section 13.1.2:
// 1. remove the engine's own flags from the command line;
// 2. initialise engine logging with <build>/test-results/BasaltTests.log
//    (Log arrives in M1.2; TestMain gains the Log::Init call with it);
// 3. run doctest with the remaining arguments;
// 4. shut logging down and exit with the code of section 13.1.2.

#define DOCTEST_CONFIG_IMPLEMENT
#include "Common/EngineTestArgs.h"

#include <doctest.h>

#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	const Basalt::Testing::EngineTestFlags flags = Basalt::Testing::ParseEngineTestArgs(argc, argv, false);
	if (!flags.Ok) return 2;

	if (flags.ListGpus)
	{
		// Prints one line per Vulkan physical device once the graphics
		// device exists (M2); today there is no GPU subsystem, so nothing
		// is printed.
		return 0;
	}

	if (flags.DeathTest)
	{
		if (flags.DeathTestName != "verify")
		{
			std::fprintf(stderr, "error: unknown death test '%s'\n", flags.DeathTestName.c_str());
			return 2;
		}
		// The 'verify' scenario triggers a failing BS_CORE_VERIFY and dies
		// the way that scenario dies; it arrives with Log and Assert (M1.1).
		std::fprintf(stderr, "death test 'verify' is not implemented yet\n");
		return 2;
	}

	std::vector<char*> doctestArgv;
	doctestArgv.push_back(argv[0]);
	for (const std::string& arg : flags.DoctestArgs)
		doctestArgv.push_back(const_cast<char*>(arg.data()));

	doctest::Context context(static_cast<int>(doctestArgv.size()), doctestArgv.data());
	const int result = context.run();
	if (context.shouldExit()) return result;
	return result;
}
