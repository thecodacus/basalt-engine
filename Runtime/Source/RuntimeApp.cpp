// BasaltRuntime entry point: docs/design/01-Architecture.md section 1.9.2's
// options and the start-up sequence of 12-Export.md section 12.5.2 steps 1 to 5.
//
// The manifest is read before the Application exists, because the Application is
// what names the process and its user-data folder, and both come from it.

#include "Basalt/Core/Application.h"
#include "Basalt/Core/CommandLine.h"
#include "Basalt/Core/EntryPoint.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Version.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/NativeDialog.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Project/GameManifest.h"
#include "Basalt/Project/InputActions.h"
#include "GamePaths.h"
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
	parser.AddOption(MakeOption("windowed", Basalt::OptionKind::Flag, "", "force windowed"));
	parser.AddOption(MakeOption("fullscreen", Basalt::OptionKind::Flag, "", "force borderless fullscreen"));
	parser.AddOption(MakeOption("gpu", Basalt::OptionKind::Integer, "<index>", "physical device index"));
	Basalt::CommandLineOption logLevel = MakeOption("log-level", Basalt::OptionKind::Choice, "<level>", "trace info warn error critical");
	logLevel.Choices = { "trace", "info", "warn", "error", "critical" };
	parser.AddOption(logLevel);
	// --null-gpu of 01-Architecture.md section 1.9.2 is not registered yet: it needs
	// a game that can run without a device. An option the runtime accepts and
	// ignores would be worse than one it does not know.
	// 12-Export.md section 12.6: run N frames, then print the one-line verdict the
	// exporter's smoke test parses. Requires --headless, and available in every
	// configuration including Dist, because the package the exporter smoke-tests is
	// the one it just built.
	CommandLineOption smokeTest = MakeOption("smoke-test", Basalt::OptionKind::Integer, "<frames>", "run N frames and report");
	smokeTest.Min = 0;
	smokeTest.Max = 100000;
	parser.AddOption(smokeTest);
	parser.AddOption(MakeOption("log-file", Basalt::OptionKind::NewPath, "<file>", "log file path"));
	parser.AddOption(MakeOption("game-dir", Basalt::OptionKind::ExistingDirectory, "<dir>", "where game.json and the paks are"));
	parser.AddOption(MakeOption("vk-validation", Basalt::OptionKind::Flag, "", "Vulkan validation"));
	parser.AddOption(MakeOption("renderdoc", Basalt::OptionKind::Flag, "", "RenderDoc in-app API"));
	parser.AddOption(MakeOption("help", Basalt::OptionKind::Flag, "", "print usage"));
	parser.AddOption(MakeOption("version", Basalt::OptionKind::Flag, "", "print version"));
	// The M1.13 manual check: a forced null dereference once the Application
	// (log and crash handler) exists. Debug builds only, so Release and Dist
	// reject it as an unknown option (01-Architecture.md section 1.9.2).
#ifdef BS_DEBUG
	parser.AddOption(MakeOption("crash-test", Basalt::OptionKind::Flag, "", "crash on purpose (crash handler check)"));
#endif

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

	// Step 2: the base directory the paks and game.json are read from.
	std::filesystem::path gameDirectory = Basalt::PlatformUtils::GetExecutableDirectory();
	if (commandLine.Has("game-dir")) gameDirectory = commandLine.GetPath("game-dir");

	// Step 3: the manifest. A game without one has nothing to run, and the player
	// gets a dialog rather than a console line.
	const std::filesystem::path manifestPath = gameDirectory / "game.json";
	const Basalt::Result<Basalt::GameManifest> manifest = Basalt::LoadGameManifest(manifestPath);
	if (manifest.IsError())
	{
		std::fprintf(stderr, "error: %s\n", manifest.GetError().Message.c_str());
		// The dialog names the product, which a manifest that failed to load has
		// not told us yet.
		Basalt::Platform::ShowStartupFailure("Basalt",
			Basalt::Platform::FatalDialogMessage(Basalt::Platform::FatalDialog::GameManifest, manifest.GetError().Message),
			commandLine.Has("headless"));
		outExitCode = 3;
		return nullptr;
	}
	const Basalt::GameManifest& game = manifest.GetValue();

	// Step 3's input map. The manifest carries `Input.Actions` verbatim (12-Export.md
	// section 12.4) and the game's scripts read it through `Input.IsActionPressed`, so
	// the exported game decodes it with the same decoder the editor uses on the project
	// file (03-CoreSystems.md section 3.6.4). A game that never installs them faults on
	// its first action query, which is a start-up failure like any other.
	const Basalt::Result<std::vector<Basalt::InputAction>> inputActions = Basalt::ParseInputActions(game.Input, "Input");
	if (inputActions.IsError())
	{
		std::fprintf(stderr, "error: %s\n", inputActions.GetError().Message.c_str());
		Basalt::Platform::ShowStartupFailure("Basalt",
			Basalt::Platform::FatalDialogMessage(Basalt::Platform::FatalDialog::GameManifest, inputActions.GetError().Message),
			commandLine.Has("headless"));
		outExitCode = 3;
		return nullptr;
	}
	Basalt::Input::SetActions(inputActions.GetValue());

	// --windowed and --fullscreen are mutually exclusive, and a broken
	// cross-option rule is a usage error (12-Export.md section 12.5.1).
	if (commandLine.Has("windowed") && commandLine.Has("fullscreen"))
	{
		std::fprintf(stderr, "error: --windowed and --fullscreen cannot be used together\n%s", parser.GetUsage().c_str());
		outExitCode = 2;
		return nullptr;
	}

	// Section 12.6: a smoke test drives the game without anyone watching it, so it
	// runs headless; anything else would leave a window on the screen for the
	// exporter to have to close.
	if (commandLine.Has("smoke-test") && !commandLine.Has("headless"))
	{
		std::fprintf(stderr, "error: --smoke-test requires --headless\n%s", parser.GetUsage().c_str());
		outExitCode = 2;
		return nullptr;
	}

	Basalt::ApplicationSpecification specification;
	specification.CommandLine = std::move(commandLine);
	specification.Name = game.Name;
	specification.Company = game.Company;
	specification.Headless = specification.CommandLine.Has("headless");
	specification.EnableRenderDoc = specification.CommandLine.Has("renderdoc");
	// On in Debug, and in Release and Dist only when asked for (01 section 1.9.2).
	specification.EnableVulkanValidation = specification.CommandLine.Has("vk-validation");
#ifdef BS_DEBUG
	specification.EnableVulkanValidation = true;
#endif
	if (specification.CommandLine.Has("gpu")) specification.GpuIndex = static_cast<int32_t>(specification.CommandLine.GetInteger("gpu"));
	if (specification.CommandLine.Has("smoke-test"))
		specification.SmokeTestFrames = static_cast<uint32_t>(specification.CommandLine.GetInteger("smoke-test"));

	// Step 4's window settings, with the command line over the manifest.
	specification.Window.Title = game.Window.Title;
	specification.Window.Width = game.Window.Width;
	specification.Window.Height = game.Window.Height;
	specification.Window.Resizable = game.Window.Resizable;
	specification.Window.Fullscreen = game.Window.Fullscreen;
	if (specification.CommandLine.Has("windowed")) specification.Window.Fullscreen = false;
	if (specification.CommandLine.Has("fullscreen")) specification.Window.Fullscreen = true;
	if (specification.CommandLine.Has("size"))
	{
		const glm::uvec2 size = specification.CommandLine.GetSize("size");
		specification.Window.Width = size.x;
		specification.Window.Height = size.y;
	}

	// Step 4's log file: <user data>/<Company>/<Name>/Logs unless asked for.
	// Read from `specification.CommandLine`: the parser result was moved into it
	// above, and a moved-from ParsedCommandLine answers "no" to everything.
	if (specification.CommandLine.Has("log-level"))
		specification.LoggingLevel = Basalt::LogLevelFromName(specification.CommandLine.GetString("log-level"));
	if (specification.CommandLine.Has("log-file"))
	{
		specification.LogFile = specification.CommandLine.GetPath("log-file");
	}
	else
	{
		const std::filesystem::path userDirectory = Basalt::GameUserDirectory(game);
		specification.LogFile = userDirectory / "Logs" / Basalt::FileSystem::FromUtf8(game.Name + ".log");
	}

	Basalt::Scope<Basalt::Application> application =
		CreateScope<Basalt::RuntimeApplication>(specification, game, gameDirectory, specification.Headless);

	if (application->GetExitCode() != 0)
	{
		// A fatal start-up error already showed its dialog and set the code.
		outExitCode = application->GetExitCode();
		return nullptr;
	}

#ifdef BS_DEBUG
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
#endif

	return application;
}

// The one-line main of 03 section 3.5.1: the body lives in EntryPoint.h so
// the definition stays ODR-safe.
int main(int argc, char** argv)
{
	return Basalt::RunMain(argc, argv);
}
