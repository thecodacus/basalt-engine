// Engine command-line flags accepted by the test binaries,
// docs/design/13-Testing.md section 13.1.2. Shared by both TestMain.cpp
// files: it strips the engine's own flags from the command line and hands
// the remainder to doctest.

#pragma once

#include <string>
#include <vector>

namespace Basalt::Testing
{
	struct EngineTestFlags
	{
		// False when the command line was invalid (the caller exits 2).
		bool Ok = true;

		// --gpu <index>
		bool HasGpuIndex = false;
		int GpuIndex = 0;
		// --golden-mode strict|loose (default strict)
		std::string GoldenMode = "strict";
		// --update-goldens <dir>
		bool UpdateGoldens = false;
		std::string GoldenUpdateDir;
		// --list-gpus
		bool ListGpus = false;
		// --death-test <name> (BasaltTests only)
		bool DeathTest = false;
		std::string DeathTestName;
		// --rpc-coverage-report <path> (BasaltEditorTests only)
		bool RpcCoverageReport = false;
		std::string RpcCoverageReportPath;

		// The arguments left for doctest.
		std::vector<std::string> DoctestArgs;
	};

	// Parses and removes the engine flags. allowEditorFlags selects the
	// BasaltEditorTests-only --rpc-coverage-report. A bad value prints
	// "error: ..." on stderr and sets Ok = false (the caller exits 2).
	EngineTestFlags ParseEngineTestArgs(int argc, char** argv, bool allowEditorFlags);

	// The slice of the parsed flags that the test helpers read at run time
	// (13-Testing.md sections 13.1.2, 13.2.2 and 13.5.3): the GPU selection,
	// the golden mode and the --update-goldens directory. Each TestMain
	// copies the parsed flags into it once, before doctest runs; helpers
	// read it read-only afterwards.
	struct EngineTestSettings
	{
		// --gpu <index>; false selects the device automatically
		// (06-Renderer.md section 6.2.4).
		bool HasGpuIndex = false;
		int GpuIndex = 0;
		// --golden-mode loose (13-Testing.md section 13.5.3); false is strict.
		bool GoldenLoose = false;
		// --update-goldens <dir> (13-Testing.md sections 13.1.2 and 13.2.2).
		bool UpdateGoldens = false;
		std::string GoldenUpdateDirectory;
	};

	// The settings every test helper reads. TestMain fills them once before
	// doctest runs; nothing writes them afterwards.
	EngineTestSettings& GetEngineTestSettings();
}
