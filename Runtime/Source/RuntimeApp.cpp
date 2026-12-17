// BasaltRuntime entry point, docs/design/02-RepoAndBuild.md section 2.1 and
// 01-Architecture.md section 1.9.2.
//
// M1.5/M1.6: the command-line subset --size, --headless, --help and
// --version; the Application runs the window loop of 01 section 1.6.3.
// M5.7 adds --demo-scene, the manual check of 16-ImplementationPlan.md, which
// runs the temporary DemoSceneLayer of 01 section 1.9.2.
// NOTE (M15): game.json, the paks and the remaining options of 01 section
// 1.9.2 (--smoke-test, --windowed, --fullscreen, --gpu, --log-file,
// --log-level, --game-dir, --vk-validation, --null-gpu, --renderdoc) arrive
// with their milestones, and --demo-scene is removed in M15.3.

#include "Basalt/Core/Application.h"
#include "Basalt/Core/CommandLine.h"
#include "Basalt/Core/EntryPoint.h"
#include "Basalt/Core/Version.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "RuntimeApplication.h"

#include <cstdio>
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
	Basalt::CommandLineParser parser("BasaltRuntime", "the exported game");
	parser.AddOption(MakeOption("size", Basalt::OptionKind::Size, "<WxH>", "window size"));
	parser.AddOption(MakeOption("headless", Basalt::OptionKind::Flag, "", "no window"));
	parser.AddOption(MakeOption("help", Basalt::OptionKind::Flag, "", "print usage"));
	parser.AddOption(MakeOption("version", Basalt::OptionKind::Flag, "", "print version"));
	// The M1.13 manual check: a forced null dereference once the Application
	// (log and crash handler) exists.
	parser.AddOption(MakeOption("crash-test", Basalt::OptionKind::Flag, "", "crash on purpose (crash handler check)"));
	// M5.7's manual check: the temporary lit demo scene instead of game.json.
	parser.AddOption(MakeOption("demo-scene", Basalt::OptionKind::Flag, "", "show the built-in demo scene (M5.7)"));

	// Not const: the parse result is moved out below (the move-const-arg
	// check would flag std::move of a const variable).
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
		std::printf("BasaltRuntime %s (%s, %s, commit %s)\n", Basalt::EngineVersionString, Basalt::EngineBuildConfig,
			Basalt::PlatformUtils::GetPlatformName().c_str(), Basalt::EngineGitCommit);
		outExitCode = 0;
		return nullptr;
	}

	Basalt::ApplicationSpecification specification;
	specification.CommandLine = std::move(commandLine);
	specification.Headless = specification.CommandLine.Has("headless");
	if (specification.CommandLine.Has("size"))
	{
		const glm::uvec2 size = specification.CommandLine.GetSize("size");
		specification.Window.Width = size.x;
		specification.Window.Height = size.y;
	}
	else if (specification.Headless)
	{
		// The headless default is 1280x720 (03 section 3.6.1).
		specification.Window.Width = 1280;
		specification.Window.Height = 720;
	}

	Basalt::Scope<Basalt::Application> application = CreateScope<Basalt::RuntimeApplication>(specification);

	if (specification.CommandLine.Has("crash-test"))
	{
		// The Application exists, so the log and the crash handler are
		// installed; the null dereference must produce
		// Logs/crash-<timestamp>.txt before the process dies. The warning is
		// silenced for these two statements only: the crash is the feature
		// here, and everywhere else -Wnull-dereference stays on.
		volatile int* nullPointer = nullptr;
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
		*nullPointer = 42;
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
	}

	return application;
}

// The one-line main of 03 section 3.5.1: the body lives in EntryPoint.h so
// the definition stays ODR-safe.
int main(int argc, char** argv)
{
	return Basalt::RunMain(argc, argv);
}
