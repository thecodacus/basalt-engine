// BasaltEditorTests entry point, docs/design/13-Testing.md section 13.1.2.
// Same as BasaltTests' main, and it also accepts --rpc-coverage-report and
// applies the RPC coverage gate (13 section 13.6.3) after the run, once the
// command registry exists (M10).

#define DOCTEST_CONFIG_IMPLEMENT
#include "Common/EngineTestArgs.h"

#include <doctest.h>

#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	const Basalt::Testing::EngineTestFlags flags = Basalt::Testing::ParseEngineTestArgs(argc, argv, true);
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
		// Death tests run in BasaltTests only (13 section 13.1.2).
		std::fprintf(stderr, "error: --death-test is available in BasaltTests only\n");
		return 2;
	}

	std::vector<char*> doctestArgv;
	doctestArgv.push_back(argv[0]);
	for (const std::string& arg : flags.DoctestArgs)
		doctestArgv.push_back(const_cast<char*>(arg.data()));

	doctest::Context context(static_cast<int>(doctestArgv.size()), doctestArgv.data());
	const int result = context.run();
	if (context.shouldExit()) return result;
	// The RPC coverage gate of 13 section 13.6.3 is applied here in M10,
	// only when no test filter was given.
	return result;
}
