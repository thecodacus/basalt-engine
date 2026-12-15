// BasaltTests entry point, docs/design/13-Testing.md section 13.1.2:
// 1. remove the engine's own flags from the command line;
// 2. initialise engine logging with <build>/test-results/BasaltTests.log;
// 3. run doctest with the remaining arguments;
// 4. shut logging down and exit with the code of section 13.1.2.
//
// The --death-test scenarios run before the log is initialised, so their
// reports land on stderr exactly like an uninitialised engine's do (03
// section 3.2.4), which is what 'Log: verify aborts in subprocess' checks.

#define DOCTEST_CONFIG_IMPLEMENT
#include "Basalt/Core/Log.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuListing.h"

#include <doctest.h>

#include <cstdio>
#include <string>
#include <vector>

namespace Basalt::Testing
{
	bool RunDeathScenario(const std::string& name);
}

int main(int argc, char** argv)
{
	const Basalt::Testing::EngineTestFlags flags = Basalt::Testing::ParseEngineTestArgs(argc, argv, false);
	if (!flags.Ok) return 2;

	// The settings the test helpers read at run time (13 sections 13.1.2,
	// 13.2.2 and 13.5.3): the GPU selection, the golden mode and the
	// --update-goldens directory.
	{
		Basalt::Testing::EngineTestSettings& settings = Basalt::Testing::GetEngineTestSettings();
		settings.HasGpuIndex = flags.HasGpuIndex;
		settings.GpuIndex = flags.GpuIndex;
		settings.GoldenLoose = flags.GoldenMode == "loose";
		settings.UpdateGoldens = flags.UpdateGoldens;
		settings.GoldenUpdateDirectory = flags.GoldenUpdateDir;
	}

	if (flags.ListGpus)
	{
		// One line per Vulkan physical device, "<index>: <name> (<type>)",
		// and nothing when there is none (13 section 13.1.2).
		try
		{
			for (const std::string& line : Basalt::Testing::ListPhysicalDeviceLines())
				std::printf("%s\n", line.c_str());
		}
		catch (const std::exception& error)
		{
			// No loader (the Vulkan-HPP DynamicLoader throws) or no instance:
			// no devices to print, and empty output is what CI reads as "no
			// GPU" (13 section 13.1.2). The reason goes to stderr, which CI
			// does not read.
			std::fprintf(stderr, "--list-gpus: no Vulkan devices: %s\n", error.what());
		}
		return 0;
	}

	if (flags.DeathTest)
	{
		if (!Basalt::Testing::RunDeathScenario(flags.DeathTestName))
		{
			std::fprintf(stderr, "error: unknown death test '%s'\n", flags.DeathTestName.c_str());
			return 2;
		}
		// Unreachable: every known scenario terminates the process.
		return 1;
	}

	// Step 2: engine logging, to <build>/test-results/BasaltTests.log.
	{
		Basalt::LogSpecification spec;
		spec.LogFile = std::string(BS_TEST_RESULTS_DIR) + "/BasaltTests.log";
#if BS_RELEASE
		spec.ConsoleLevel = Basalt::LogLevel::Warn;
		spec.FileLevel = Basalt::LogLevel::Trace;
#endif
#if BS_DIST
		spec.EnableConsole = false;
		spec.FileLevel = Basalt::LogLevel::Warn;
#endif
		Basalt::Log::Init(spec);
	}
	struct LogShutdown
	{
		~LogShutdown() { Basalt::Log::Shutdown(); }
	} logShutdown;

	// Step 3: doctest with the remaining arguments.
	std::vector<char*> doctestArgv;
	doctestArgv.push_back(argv[0]);
	for (const std::string& arg : flags.DoctestArgs)
		doctestArgv.push_back(const_cast<char*>(arg.data()));

	doctest::Context context(static_cast<int>(doctestArgv.size()), doctestArgv.data());
	const int result = context.run();
	if (context.shouldExit()) return result;
	return result;
}
