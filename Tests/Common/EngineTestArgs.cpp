#include "Common/EngineTestArgs.h"

#include <cstdio>
#include <cstdlib>

namespace Basalt::Testing
{
	namespace
	{
		// Returns the value of a flag at argv[i], or nullptr and an error message.
		const char* TakeValue(int argc, char** argv, int& i, const char* flag, bool* ok)
		{
			if (i + 1 >= argc)
			{
				std::fprintf(stderr, "error: %s requires a value\n", flag);
				*ok = false;
				return nullptr;
			}
			return argv[++i];
		}
	}

	EngineTestFlags ParseEngineTestArgs(int argc, char** argv, bool allowEditorFlags)
	{
		EngineTestFlags flags;
		bool ok = true;

		for (int i = 1; i < argc; ++i)
		{
			const std::string arg = argv[i];
			if (arg == "--gpu")
			{
				const char* value = TakeValue(argc, argv, i, "--gpu", &ok);
				if (ok)
				{
					flags.HasGpuIndex = true;
					flags.GpuIndex = std::atoi(value);
				}
			}
			else if (arg == "--golden-mode")
			{
				const char* value = TakeValue(argc, argv, i, "--golden-mode", &ok);
				if (ok)
				{
					const std::string mode = value;
					if (mode != "strict" && mode != "loose")
					{
						std::fprintf(stderr, "error: --golden-mode must be strict or loose\n");
						ok = false;
					}
					else
					{
						flags.GoldenMode = mode;
					}
				}
			}
			else if (arg == "--update-goldens")
			{
				const char* value = TakeValue(argc, argv, i, "--update-goldens", &ok);
				if (ok)
				{
					flags.UpdateGoldens = true;
					flags.GoldenUpdateDir = value;
				}
			}
			else if (arg == "--list-gpus")
			{
				flags.ListGpus = true;
			}
			else if (arg == "--death-test")
			{
				const char* value = TakeValue(argc, argv, i, "--death-test", &ok);
				if (ok)
				{
					flags.DeathTest = true;
					flags.DeathTestName = value;
				}
			}
			else if (arg == "--rpc-coverage-report")
			{
				if (!allowEditorFlags)
				{
					std::fprintf(stderr, "error: unknown option %s\n", arg.c_str());
					ok = false;
				}
				else
				{
					const char* value = TakeValue(argc, argv, i, "--rpc-coverage-report", &ok);
					if (ok)
					{
						flags.RpcCoverageReport = true;
						flags.RpcCoverageReportPath = value;
					}
				}
			}
			else
			{
				// Anything else belongs to doctest, including doctest's own
				// options (--list-test-cases and friends) and invalid options,
				// which doctest reports with exit code 2.
				flags.DoctestArgs.push_back(arg);
			}
		}

		if (!ok)
		{
			flags.DoctestArgs.clear();
			flags.Ok = false;
		}
		return flags;
	}

	EngineTestSettings& GetEngineTestSettings()
	{
		static EngineTestSettings s_Settings;
		return s_Settings;
	}
}
