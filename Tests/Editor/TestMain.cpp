// BasaltEditorTests entry point, docs/design/13-Testing.md section 13.1.2.
// Same as BasaltTests' main, and it also accepts --rpc-coverage-report and
// applies the RPC coverage gate (13 section 13.6.3) after the run.

#define DOCTEST_CONFIG_IMPLEMENT
#include "Basalt/Core/Log.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuListing.h"
#include "Editor/Rpc/RpcCoverage.h"

#include <doctest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
	// Section 13.6.3 names the filters that make a run partial: the test-case
	// filters and the two spec filters that select by name.
	bool HasTestFilter(const std::vector<std::string>& args)
	{
		// doctest spells every filter option twice and CTest passes the long form (the
		// discovery it writes registers `--test-case=<name>` per case), so both count.
		static const char* const filters[] = { "--test-case-exclude", "--test-case", "--test-suite-exclude", "--test-suite",
			"--source-file-exclude", "--source-file", "--subcase-exclude", "--subcase", "--list-test-cases", "-tce", "-tc", "-tse", "-ts",
			"-sfe", "-sf", "-sce", "-sc" };
		for (const std::string& argument : args)
		{
			for (const char* filter : filters)
			{
				const std::string name{ filter };
				if (argument.compare(0, name.size(), name) == 0) return true;
			}
		}
		return false;
	}
} // namespace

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

	// The RPC coverage gate of 13 section 13.6.3: every registered command needs one
	// successful call and one error-path call in the suite. It runs over a whole run,
	// because a filtered run covers a fraction of the commands by design and failing it
	// would make `-tc` useless -- and over a run that asked for the report, which is a
	// run that asked for the gate. CTest discovers each case as its own process, so the
	// registered gate test asks for it explicitly.
	if (flags.RpcCoverageReport || !HasTestFilter(flags.DoctestArgs))
	{
		const Basalt::Editor::RpcCoverageSummary summary = Basalt::Editor::SummarizeRpcCoverage();
		if (!summary.Incomplete.empty())
		{
			std::printf("RPC coverage gate FAILED: %zu of %zu commands incomplete:\n", summary.Incomplete.size(), summary.Entries.size());
			for (const std::string& line : summary.Incomplete)
				std::printf("  - %s\n", line.c_str());
		}
		for (const Basalt::Editor::RpcCoverageDeferral& entry : summary.Deferred)
		{
			std::printf("deferred until %s: %s -- %s\n", entry.Until.c_str(), entry.Method.c_str(), entry.Reason.c_str());
		}

		if (flags.RpcCoverageReport)
		{
			const Basalt::Json::Document report = Basalt::Editor::BuildRpcCoverageReport(summary);
			const Basalt::Result<void> written = Basalt::Json::WriteFile(flags.RpcCoverageReportPath, report);
			if (written.IsError())
			{
				std::fprintf(
					stderr, "error: could not write %s: %s\n", flags.RpcCoverageReportPath.c_str(), written.GetError().Message.c_str());
				return 1;
			}
		}

		if (!summary.Incomplete.empty()) return 1;
	}
	return result;
}
