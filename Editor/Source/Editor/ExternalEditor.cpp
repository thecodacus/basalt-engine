#include "ExternalEditor.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"

#if defined(BS_PLATFORM_WINDOWS)
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

#include <vector>
#endif

namespace Basalt::Editor
{
	namespace
	{
		void ReplaceAll(std::string& text, std::string_view from, std::string_view to)
		{
			if (from.empty()) return;
			std::string::size_type position = 0;
			while ((position = text.find(from, position)) != std::string::npos)
			{
				text.replace(position, from.size(), to);
				position += to.size();
			}
		}

		// Splits `text` on whitespace, honouring double quotes. An unterminated quote
		// takes the rest of the line as one argument: that is what a shell does with it,
		// and quietly dropping the tail would run half a command.
		std::vector<std::string> SplitArguments(std::string_view text)
		{
			std::vector<std::string> arguments;
			std::string current;
			bool hasCurrent = false;
			bool quoted = false;

			for (std::string::size_type index = 0; index < text.size(); ++index)
			{
				const char character = text[index];
				if (character == '"')
				{
					quoted = !quoted;
					hasCurrent = true;
					continue;
				}
				if (!quoted && (character == ' ' || character == '\t'))
				{
					if (hasCurrent)
					{
						arguments.push_back(current);
						current.clear();
						hasCurrent = false;
					}
					continue;
				}
				current.push_back(character);
				hasCurrent = true;
			}
			if (hasCurrent) arguments.push_back(current);
			return arguments;
		}
	} // namespace

	std::vector<std::string> BuildScriptEditorCommand(std::string_view command, const std::filesystem::path& file, int line)
	{
		const std::vector<std::string> words = SplitArguments(command);
		if (words.empty()) return {};

		const std::string fileText = FileSystem::ToUtf8(file);
		std::vector<std::string> arguments;
		arguments.reserve(words.size());
		for (const std::string& word : words)
		{
			std::string argument = word;
			ReplaceAll(argument, "{file}", fileText);
			ReplaceAll(argument, "{line}", std::to_string(line));
			arguments.push_back(std::move(argument));
		}
		return arguments;
	}

	Result<void> OpenScriptInExternalEditor(const std::string& commandTemplate, const std::filesystem::path& file, int line)
	{
		const std::vector<std::string> arguments = BuildScriptEditorCommand(commandTemplate, file, line);

		// Empty means the setting is blank: the desktop's registered application opens
		// the file, which is what section 10.5 promises for an empty template.
		if (arguments.empty()) return PlatformUtils::OpenWithDefaultApplication(file);

		if (arguments[0].empty())
		{
			return MakeError(ErrorCode::InvalidArgument, "OpenScriptInExternalEditor: the command has no program");
		}

#if defined(BS_PLATFORM_WINDOWS)
		// CreateProcessW takes one command-line string, so the arguments go back
		// together; the quoting BuildScriptEditorCommand undid is what keeps a path
		// with a space in it one argument on the way out.
		std::string joined;
		for (std::size_t index = 0; index < arguments.size(); ++index)
		{
			if (index != 0) joined.push_back(' ');
			joined.push_back('"');
			joined += arguments[index];
			joined.push_back('"');
		}
		const std::string wideCommand = FileSystem::ToUtf8(std::filesystem::path{ joined });
		std::wstring commandLine(wideCommand.begin(), wideCommand.end());

		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
		const BOOL started =
			::CreateProcessW(nullptr, mutableCommandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
		if (started == FALSE)
		{
			return MakeError(ErrorCode::IoError, "OpenScriptInExternalEditor: could not start '{}'", arguments[0]);
		}
		// The handles belong to the process we just started and we do not wait for it.
		::CloseHandle(process.hThread);
		::CloseHandle(process.hProcess);
		return {};
#else
		std::vector<char*> argv;
		argv.reserve(arguments.size() + 1);
		// Pointers into `arguments`, which outlives the spawn. Taking them from a
		// by-value copy hands posix_spawnp a vector of freed strings -- it happens to
		// work because the bytes are usually still there, which is why this ran for
		// so long and only the leak checker found it. The const_cast is for the
		// signature, not the semantics: posix_spawnp is required to leave argv alone.
		for (const std::string& argument : arguments)
		{
			argv.push_back(const_cast<char*>(argument.data()));
		}
		argv.push_back(nullptr);

		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
		posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
		posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);

		pid_t child = 0;
		const int status = ::posix_spawnp(&child, argv[0], &actions, nullptr, argv.data(), nullptr);
		posix_spawn_file_actions_destroy(&actions);
		if (status != 0)
		{
			return MakeError(ErrorCode::IoError, "OpenScriptInExternalEditor: could not start '{}'", arguments[0]);
		}
		return {};
#endif
	}
} // namespace Basalt::Editor
