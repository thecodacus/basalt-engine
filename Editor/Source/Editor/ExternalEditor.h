// Opening a file in the program the user works in, docs/design/10-Editor.md
// section 10.3.5 ("Script -> open in the external editor") and section 10.5's
// `ExternalScriptEditor` setting.
//
// The setting is a command line with {file} and {line} placeholders -- `code -g
// {file}:{line}` in the specification's own example -- and empty means the OS
// default application. Splitting that line into arguments is the part worth
// pinning down: a placeholder inside quotes has to stay quoted, and a path with a
// space in it is one argument rather than two. The launch is PlatformUtils' job
// for the empty case and posix_spawnp / CreateProcessW otherwise.
#pragma once

#include "Basalt/Core/Result.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// Splits `command` the way a shell would -- runs of spaces separate arguments, a
	// double-quoted run is one argument and may hold spaces -- and replaces every
	// `{file}` with `file` and every `{line}` with `line`.
	//
	// An empty or whitespace-only template gives an empty vector, which is the caller's
	// signal to open the file with the OS default application instead.
	[[nodiscard]] std::vector<std::string> BuildScriptEditorCommand(std::string_view command, const std::filesystem::path& file, int line);

	// Opens `file` in the user's script editor and reports why it could not.
	//
	// With an empty template this is PlatformUtils::OpenWithDefaultApplication: the
	// desktop's registered editor for the file. With a template the command runs as
	// given, and a program that cannot be started is an error rather than a silent
	// no-op -- a double-click that does nothing tells the user nothing.
	[[nodiscard]] Result<void> OpenScriptInExternalEditor(const std::string& commandTemplate, const std::filesystem::path& file, int line);
} // namespace Basalt::Editor
