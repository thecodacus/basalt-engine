// BasaltEditor entry point, docs/design/02-RepoAndBuild.md section 2.1 and
// 01-Architecture.md section 1.9.1.
//
// M9.1 parses the subset the windowed and headless editor needs -- --size,
// --project, --headless, --null-gpu, --vk-validation, --help and --version --
// and runs the Application, which draws the ImGui layer of 10 section 10.1.
// M10.1 adds the three that turn the agent interface off or point it somewhere:
// --no-rpc, --rpc-port and --rpc-info-file (11-AgentControl.md section 11.2.2), and
// M10.10 adds --run-batch, --batch-output (10-Editor.md section 10.1.4.2) and
// --generate-docs (section 10.1.4).
// M11.8 adds --run-tests with --test-filter, --test-report, --coverage and
// --coverage-report (09-Scripting.md section 9.8, 13-Testing.md section 13.4.4).
// M16.4 adds --benchmark with --benchmark-report (13-Testing.md section 13.9).
// NOTE (M10.10): the batch modes of 10 section 10.1.4 other than these
// (--export, --generate-script-docs) and the rest of 01
// section 1.9.1's list (--gpu, --log-file, --log-level, --renderdoc, --fullscreen)
// arrive with their milestones.

#include "Basalt/Core/Application.h"
#include "Basalt/Core/CommandLine.h"
#include "Basalt/Core/EntryPoint.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Editor/EditorApplication.h"
#include "Editor/EditorLayer.h"
#include "Editor/Rpc/BatchFile.h"

#include <cstdio>
#include <iterator>
#include <string>

// Builds one option. Brace-init that skips fields trips GCC's
// -Wmissing-field-initializers even on a named variable, so the fields are
// assigned instead.
static Basalt::CommandLineOption MakeOption(std::string name, Basalt::OptionKind kind, std::string valueName, std::string help)
{
	Basalt::CommandLineOption option;
	option.Name = std::move(name);
	option.Kind = kind;
	option.ValueName = std::move(valueName);
	option.Help = std::move(help);
	return option;
}

Basalt::Scope<Basalt::Application> Basalt::CreateApplication(int argc, char** argv, int32_t& outExitCode)
{
	Basalt::CommandLineParser parser("BasaltEditor", "the Basalt editor");
	parser.AddOption(MakeOption("size", Basalt::OptionKind::Size, "<WxH>", "window size"));
	parser.AddOption(MakeOption("project", Basalt::OptionKind::ExistingFile, "<file>", "project file to open"));
	parser.AddOption(MakeOption("new-project", Basalt::OptionKind::NewPath, "<dir>", "create a project skeleton here and open it"));
	parser.AddOption(MakeOption("name", Basalt::OptionKind::String, "<Name>", "project name for --new-project"));
	parser.AddOption(MakeOption("headless", Basalt::OptionKind::Flag, "", "no window"));
	parser.AddOption(MakeOption("null-gpu", Basalt::OptionKind::Flag, "", "run without a Vulkan device"));
	parser.AddOption(MakeOption("vk-validation", Basalt::OptionKind::Flag, "", "enable the Vulkan validation layers"));
	Basalt::CommandLineOption rpcPort =
		MakeOption("rpc-port", Basalt::OptionKind::Integer, "<port>", "port for the agent RPC server (0 picks one)");
	rpcPort.Min = 0;
	rpcPort.Max = 65535;

	parser.AddOption(MakeOption("no-rpc", Basalt::OptionKind::Flag, "", "do not start the agent RPC server"));
	parser.AddOption(std::move(rpcPort));
	parser.AddOption(MakeOption("rpc-info-file", Basalt::OptionKind::NewPath, "<file>", "write the RPC connection info here too"));
	parser.AddOption(MakeOption("run-batch", Basalt::OptionKind::ExistingFile, "<file>", "run this batch file's requests, then exit"));
	parser.AddOption(MakeOption("batch-output", Basalt::OptionKind::NewPath, "<file>", "write the batch result here (stdout by default)"));
	parser.AddOption(
		MakeOption("generate-docs", Basalt::OptionKind::NewPath, "<dir>", "write the generated agent command reference here, then exit"));
	parser.AddOption(MakeOption(
		"generate-script-docs", Basalt::OptionKind::NewPath, "<dir>", "write the generated scripting API reference here, then exit"));
	parser.AddOption(MakeOption("run-tests", Basalt::OptionKind::Flag, "", "run the project's script tests, then exit"));
	parser.AddOption(MakeOption("test-filter", Basalt::OptionKind::String, "<glob>", "run only the tests this glob or tag:<Tag> selects"));
	Basalt::CommandLineOption testReport = MakeOption("test-report", Basalt::OptionKind::NewPath, "<file>", "write the JUnit XML here");
	parser.AddOption(std::move(testReport));
	parser.AddOption(MakeOption("coverage", Basalt::OptionKind::Flag, "", "count script API calls and gate on full coverage"));
	parser.AddOption(MakeOption(
		"coverage-report", Basalt::OptionKind::NewPath, "<file>", "write the script API coverage report here (needs --coverage)"));
	Basalt::CommandLineOption benchmarkFrames =
		MakeOption("benchmark", Basalt::OptionKind::Integer, "<frames>", "measure this many frames of the startup scene, then exit");
	benchmarkFrames.Min = 1;
	benchmarkFrames.Max = 100000;
	parser.AddOption(std::move(benchmarkFrames));
	parser.AddOption(
		MakeOption("benchmark-report", Basalt::OptionKind::NewPath, "<file>", "write the performance report here (needs --benchmark)"));
	parser.AddOption(MakeOption("help", Basalt::OptionKind::Flag, "", "print usage"));
	parser.AddOption(MakeOption("version", Basalt::OptionKind::Flag, "", "print version"));

	// Not const: the parse result is moved out below.
	Basalt::Result<Basalt::ParsedCommandLine> parsed = parser.Parse(argc, argv);
	if (parsed.IsError())
	{
		// Usage errors exit 2 (01 section 1.9.3).
		std::fprintf(stderr, "error: %s\n%s", parsed.GetError().Message.c_str(), parser.GetUsage().c_str());
		outExitCode = 2;
		return nullptr;
	}

	Basalt::ParsedCommandLine commandLine = std::move(parsed).GetValue();

	if (commandLine.Has("help"))
	{
		std::fputs(parser.GetUsage().c_str(), stdout);
		outExitCode = 0;
		return nullptr;
	}

	if (commandLine.Has("version"))
	{
		std::printf("BasaltEditor %s (%s, %s, commit %s)\n", Basalt::EngineVersionString, Basalt::EngineBuildConfig,
			Basalt::PlatformUtils::GetPlatformName().c_str(), Basalt::EngineGitCommit);
		outExitCode = 0;
		return nullptr;
	}

	Basalt::ApplicationSpecification specification;
	specification.Name = "BasaltEditor";
	specification.CommandLine = std::move(commandLine);
	specification.Headless = specification.CommandLine.Has("headless");
	specification.NullGpu = specification.CommandLine.Has("null-gpu");
	specification.EnableVulkanValidation = specification.CommandLine.Has("vk-validation");
	if (specification.CommandLine.Has("size"))
	{
		const glm::uvec2 size = specification.CommandLine.GetSize("size");
		specification.Window.Width = size.x;
		specification.Window.Height = size.y;
	}
	else
	{
		// 10 section 10.1.4: 1600x900 windowed, 1280x720 headless.
		specification.Window.Width = specification.Headless ? 1280 : 1600;
		specification.Window.Height = specification.Headless ? 720 : 900;
	}

	// Section 10.1.4 and 01 section 1.9.1's cross-option rules: the two are mutually
	// exclusive, and --name belongs to --new-project alone.
	const bool hasProject = specification.CommandLine.Has("project");
	const bool hasNewProject = specification.CommandLine.Has("new-project");
	const bool hasName = specification.CommandLine.Has("name");
	if (hasProject && hasNewProject)
	{
		std::fputs("error: --project and --new-project are mutually exclusive\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (hasName && !hasNewProject)
	{
		std::fputs("error: --name requires --new-project\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (hasNewProject && !hasName)
	{
		std::fputs("error: --new-project requires --name\n", stderr);
		outExitCode = 2;
		return nullptr;
	}

	// Section 10.1.4's rule: the batch modes are mutually exclusive. Only the two this
	// milestone implements are named here; each one that arrives joins the list.
	{
		const char* const batchModes[] = { "run-batch", "generate-docs", "run-tests", "benchmark" };
		for (size_t index = 0; index < std::size(batchModes); ++index)
		{
			for (size_t other = index + 1; other < std::size(batchModes); ++other)
			{
				if (!specification.CommandLine.Has(batchModes[index]) || !specification.CommandLine.Has(batchModes[other])) continue;
				std::fprintf(stderr, "error: --%s and --%s are mutually exclusive\n", batchModes[index], batchModes[other]);
				outExitCode = 2;
				return nullptr;
			}
		}
	}

	// 13-Testing.md section 13.4.4's two rules: the test flags belong to a test run, and
	// the coverage report only means something while counting is on.
	if (specification.CommandLine.Has("test-filter") && !specification.CommandLine.Has("run-tests"))
	{
		std::fputs("error: --test-filter requires --run-tests\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (specification.CommandLine.Has("test-report") && !specification.CommandLine.Has("run-tests"))
	{
		std::fputs("error: --test-report requires --run-tests\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (specification.CommandLine.Has("coverage") && !specification.CommandLine.Has("run-tests"))
	{
		std::fputs("error: --coverage requires --run-tests\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (specification.CommandLine.Has("coverage-report") && !specification.CommandLine.Has("coverage"))
	{
		std::fputs("error: --coverage-report requires --coverage\n", stderr);
		outExitCode = 2;
		return nullptr;
	}

	// 13-Testing.md section 13.9 measures a running game, so the two things a
	// performance number depends on are both required: a project, whose startup scene
	// and quality settings the run reads, and a GPU. `--null-gpu` would produce a
	// report of zeroes, which is worse than no report because it looks like a result.
	if (specification.CommandLine.Has("benchmark") && !hasProject)
	{
		std::fputs("error: --benchmark requires --project\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (specification.CommandLine.Has("benchmark") && specification.NullGpu)
	{
		std::fputs("error: --benchmark needs a GPU and cannot run with --null-gpu\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (specification.CommandLine.Has("benchmark-report") && !specification.CommandLine.Has("benchmark"))
	{
		std::fputs("error: --benchmark-report requires --benchmark\n", stderr);
		outExitCode = 2;
		return nullptr;
	}

	// Section 10.1.4's rule: --batch-output belongs to --run-batch alone. The file is
	// read here rather than in the layer so a batch that does not parse is a usage
	// error, and exit 2 happens before a window or a GPU exists.
	if (specification.CommandLine.Has("batch-output") && !specification.CommandLine.Has("run-batch"))
	{
		std::fputs("error: --batch-output requires --run-batch\n", stderr);
		outExitCode = 2;
		return nullptr;
	}
	if (specification.CommandLine.Has("run-batch"))
	{
		const Basalt::Result<Basalt::Editor::BatchSpecification> batch =
			Basalt::Editor::LoadBatchFile(specification.CommandLine.GetPath("run-batch"));
		if (batch.IsError())
		{
			std::fprintf(stderr, "error: %s\n", batch.GetError().Message.c_str());
			outExitCode = 2;
			return nullptr;
		}
	}

	Basalt::Scope<Basalt::Editor::EditorApplication> application = CreateScope<Basalt::Editor::EditorApplication>(specification);

	// Section 11.2.2's two exits: a server that will not start is fatal (3), and an
	// explicit port that is taken is fatal on its own code (4), because a caller that
	// asked for a port and got another editor's is not a configuration problem it can
	// retry. The layer already logged why; the message is repeated on stderr for a
	// caller that reads neither.
	if (const Basalt::Error& rpcError = application->GetEditorLayer().GetRpcStartError(); !rpcError.Message.empty())
	{
		outExitCode = rpcError.Code == Basalt::ErrorCode::Busy ? 4 : 3;
		std::fprintf(stderr, "error: %s\n", rpcError.Message.c_str());
		return nullptr;
	}

	// Section 10.1.1 step 5: open the project the command line asks for, or create it.
	// NOTE (M9.8): the project launcher, which windowed mode falls back to when this
	// fails (01 section 1.6.1 step 16).
	Basalt::Result<void> opened;
	std::string openedDescription;
	const bool creating = hasNewProject;
	if (creating)
	{
		openedDescription = FileSystem::ToUtf8(specification.CommandLine.GetPath("new-project"));
		opened = application->GetEditorLayer().NewProject(openedDescription, specification.CommandLine.GetString("name"));
	}
	else if (hasProject)
	{
		openedDescription = specification.CommandLine.GetString("project");
		opened = application->GetEditorLayer().OpenProject(openedDescription);
	}
	if (!opened.IsOk())
	{
		// 01 section 1.6.1 step 16: a project that cannot be created or opened is
		// fatal, exit 3. The reason goes to stderr as well as to the log, because a
		// caller that reads neither sees nothing at all.
		const char* verb = creating ? "created" : "opened";
		BS_CORE_CRITICAL("The project '{}' could not be {}: {}", openedDescription, verb, opened.GetError().Message);
		std::fprintf(stderr, "error: the project could not be %s: %s\n", verb, opened.GetError().Message.c_str());
		outExitCode = 3;
		return nullptr;
	}

	return application;
}

// The one-line main of 03 section 3.5.1: the body lives in EntryPoint.h so the
// definition stays ODR-safe.
int main(int argc, char** argv)
{
	return Basalt::RunMain(argc, argv);
}
