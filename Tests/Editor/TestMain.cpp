// BasaltEditorTests entry point, docs/design/13-Testing.md section 13.1.2.
// Same as BasaltTests' main, and it also accepts --rpc-coverage-report and
// applies the RPC coverage gate (13 section 13.6.3) after the run, once the
// command registry exists (M10).

#define DOCTEST_CONFIG_IMPLEMENT
#include "Basalt/Core/Log.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuListing.h"

#include <doctest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	const Basalt::Testing::EngineTestFlags flags = Basalt::Testing::ParseEngineTestArgs(argc, argv, true);
	if (!flags.Ok) return 2;

	// The settings the test helpers read at run time (13 sections 13.1.2,
	// 13.2.2 and 13.5.3), filled the same way as in BasaltTests' main.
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
		// One line per Vulkan physical device, "<index>: <name> (<type>)", and
		// nothing when there is none (13 section 13.1.2) -- the same listing
		// BasaltTests prints, because the editor tests drive a real device too.
		try
		{
			for (const std::string& line : Basalt::Testing::ListPhysicalDeviceLines())
				std::printf("%s\n", line.c_str());
		}
		catch (const std::exception& error)
		{
			std::fprintf(stderr, "--list-gpus: no Vulkan devices: %s\n", error.what());
		}
		return 0;
	}

	if (flags.DeathTest)
	{
		// Death tests run in BasaltTests only (13 section 13.1.2).
		std::fprintf(stderr, "error: --death-test is available in BasaltTests only\n");
		return 2;
	}

	// The per-user configuration directory (03-CoreSystems.md section 3.14) is
	// where the editor keeps RecentProjects.json (10-Editor.md section 10.7.3).
	// Opening a project updates that list, so a test run points it at the test
	// results directory instead of the machine's real one.
#if defined(BS_PLATFORM_LINUX)
	::setenv("XDG_CONFIG_HOME", (std::string(BS_TEST_RESULTS_DIR) + "/UserConfig").c_str(), 1);
#endif

	// Engine logging, to <build>/test-results/BasaltEditorTests.log.
	{
		Basalt::LogSpecification spec;
		spec.LogFile = std::string(BS_TEST_RESULTS_DIR) + "/BasaltEditorTests.log";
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
