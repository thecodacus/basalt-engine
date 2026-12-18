// BasaltEditor entry point, docs/design/02-RepoAndBuild.md section 2.1 and
// 01-Architecture.md section 1.9.1.
//
// M9.1 parses the subset the windowed and headless editor needs -- --size,
// --project, --headless, --null-gpu, --vk-validation, --help and --version --
// and runs the Application, which draws the ImGui layer of 10 section 10.1.
// NOTE (M9.8): the batch modes of 10 section 10.1.4 (--run-tests, --run-batch,
// --export, --generate-docs, --generate-script-docs, --benchmark) and the rest
// of 01 section 1.9.1's list (--rpc-info-file, --no-rpc, --gpu, --log-file,
// --log-level, --renderdoc, --fullscreen) arrive with their milestones.

#include "Basalt/Core/Application.h"
#include "Basalt/Core/CommandLine.h"
#include "Basalt/Core/EntryPoint.h"
#include "Basalt/Core/Version.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Editor/EditorApplication.h"
#include "Editor/EditorLayer.h"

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
	Basalt::CommandLineParser parser("BasaltEditor", "the Basalt editor");
	parser.AddOption(MakeOption("size", Basalt::OptionKind::Size, "<WxH>", "window size"));
	parser.AddOption(MakeOption("project", Basalt::OptionKind::ExistingFile, "<file>", "project file to open"));
	parser.AddOption(MakeOption("headless", Basalt::OptionKind::Flag, "", "no window"));
	parser.AddOption(MakeOption("null-gpu", Basalt::OptionKind::Flag, "", "run without a Vulkan device"));
	parser.AddOption(MakeOption("vk-validation", Basalt::OptionKind::Flag, "", "enable the Vulkan validation layers"));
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

	Basalt::Scope<Basalt::Editor::EditorApplication> application = CreateScope<Basalt::Editor::EditorApplication>(specification);

	// NOTE (M9.8): the project launcher, which windowed mode falls back to when
	// this fails (01 section 1.6.1 step 16).
	if (specification.CommandLine.Has("project"))
	{
		const std::string path = specification.CommandLine.GetString("project");
		if (!application->GetEditorLayer().OpenProject(path).IsOk())
		{
			// A project that cannot be opened is fatal, exit 3 (01 section 1.9.3).
			std::fprintf(stderr, "error: the project could not be opened: %s\n", path.c_str());
			outExitCode = 3;
			return nullptr;
		}
	}

	return application;
}

// The one-line main of 03 section 3.5.1: the body lives in EntryPoint.h so the
// definition stays ODR-safe.
int main(int argc, char** argv)
{
	return Basalt::RunMain(argc, argv);
}
