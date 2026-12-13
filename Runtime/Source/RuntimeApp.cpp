// BasaltRuntime entry point, docs/design/02-RepoAndBuild.md section 2.1 and
// 01-Architecture.md section 1.9.2.
//
// M1.6 opens an empty window: --size WxH, --headless, --help and --version.
// NOTE (M1.5): the Application model, the layer stack and Log::Init with the
// default log file arrive with M1.5; NOTE (M15): game.json, the paks and the
// remaining options of 01 section 1.9.2 arrive with M15. Until then engine
// errors go to stderr (03 section 3.2.4) and the loop below is a stopgap.

#include "Basalt/Core/CommandLine.h"
#include "Basalt/Core/Version.h"
#include "Basalt/Core/Window.h"
#include "Basalt/Platform/PlatformUtils.h"

#include <chrono>
#include <cstdio>
#include <thread>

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

int main(int argc, char** argv)
{
	Basalt::CommandLineParser parser("BasaltRuntime", "the exported game");

	// NOTE: the options are named variables because GCC's
	// -Wmissing-field-initializers fires on brace-init passed straight as a
	// function argument.
	parser.AddOption(MakeOption("size", Basalt::OptionKind::Size, "<WxH>", "window size"));
	parser.AddOption(MakeOption("headless", Basalt::OptionKind::Flag, "", "no window"));
	parser.AddOption(MakeOption("help", Basalt::OptionKind::Flag, "", "print usage"));
	parser.AddOption(MakeOption("version", Basalt::OptionKind::Flag, "", "print version"));

	const Basalt::Result<Basalt::ParsedCommandLine> parsed = parser.Parse(argc, argv);
	if (parsed.IsError())
	{
		// Usage errors exit 2 (01 section 1.9.3).
		std::fprintf(stderr, "error: %s\n%s", parsed.GetError().Message.c_str(), parser.GetUsage().c_str());
		return 2;
	}

	const Basalt::ParsedCommandLine& commandLine = parsed.GetValue();

	if (commandLine.Has("help"))
	{
		std::fputs(parser.GetUsage().c_str(), stdout);
		return 0;
	}

	if (commandLine.Has("version"))
	{
		std::printf("BasaltRuntime %s (%s, %s, commit %s)\n", Basalt::EngineVersionString, Basalt::EngineBuildConfig,
			Basalt::PlatformUtils::GetPlatformName().c_str(), Basalt::EngineGitCommit);
		return 0;
	}

	Basalt::WindowSpecification specification;
	if (commandLine.Has("size"))
	{
		const glm::uvec2 size = commandLine.GetSize("size");
		specification.Width = size.x;
		specification.Height = size.y;
	}
	else if (commandLine.Has("headless"))
	{
		// The headless default is 1280x720 (01 section 1.9.2).
		specification.Width = 1280;
		specification.Height = 720;
	}

	Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(specification, commandLine.Has("headless"));
	if (windowResult.IsError())
	{
		// Window creation failed: fatal startup error, exit 3
		// (01 section 1.9.3).
		std::fprintf(stderr, "error: window creation failed: %s\n", windowResult.GetError().Message.c_str());
		return 3;
	}
	Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

	bool running = true;
	window->SetEventCallback(
		[&running](Basalt::Event& event)
		{
			if (event.GetEventType() == Basalt::EventType::WindowClose) running = false;
		});

	bool shown = false;
	while (running)
	{
		window->PollEvents();
		if (!shown)
		{
			// Windows are shown after the first frame (01 section 1.6.3
			// step 10).
			window->Show();
			shown = true;
		}
		// NOTE (M1.8): the Timestep replaces this stopgap sleep.
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
	}

	return 0;
}
