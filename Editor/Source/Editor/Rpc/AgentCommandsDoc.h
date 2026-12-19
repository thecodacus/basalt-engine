// The generated agent command reference, docs/design/10-Editor.md section 10.1.4's
// `--generate-docs` and 15-AgentsAndSkills.md section 15.4.
//
// The registry is the only source: `Docs/AgentCommands.md`, the `basaltctl`
// subcommands and the MCP tool list are all rendered from the same
// `CommandRegistry`, which is why the file is generated and never hand-edited.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "CommandRegistry.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace Basalt::Editor
{
	// The name of the generated file, so the CLI, the test and the post-build step
	// cannot disagree about it.
	inline constexpr std::string_view AgentCommandsFileName = "AgentCommands.md";

	// Renders every registered command as markdown, sorted by method: the command's
	// description, its flags, its params schema, its result schema and its example.
	// `engineVersion` goes into the header, so a reader can tell an old copy of the
	// file from a current one.
	[[nodiscard]] std::string BuildAgentCommandsMarkdown(const CommandRegistry& registry, std::string_view engineVersion);

	// Writes `<directory>/AgentCommands.md`, creating the directory when it is
	// missing. The write is atomic (03 section 3.8.2), so a reader never sees half a
	// reference.
	[[nodiscard]] Result<void> WriteAgentCommandsDoc(
		const CommandRegistry& registry, std::string_view engineVersion, const std::filesystem::path& directory);
} // namespace Basalt::Editor
