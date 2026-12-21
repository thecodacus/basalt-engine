// The generated scripting reference and the LuaLS stubs, docs/design/09-Scripting.md
// section 9.5.6.
//
// Both are rendered from `ScriptApiRegistry`, which is why neither file is hand-edited:
// `Docs/ScriptingAPI.md` is what a person reads and `<Project>/.basalt/types/engine.d.lua`
// is what an editor reads, and both come from the entries the bindings register.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace Basalt::Editor
{
	// The names of the two generated files, so the CLI, the build target and the tests
	// cannot disagree about them.
	inline constexpr std::string_view ScriptingApiFileName = "ScriptingAPI.md";
	inline constexpr std::string_view LuaLsTypesDirectory = ".basalt/types";
	inline constexpr std::string_view LuaLsStubFileName = "engine.d.lua";

	// Renders the registry's entries as markdown. An empty `modules` renders every
	// module; anything else renders those module names alone.
	[[nodiscard]] std::string BuildScriptingApiMarkdown(std::span<const std::string_view> modules = {});

	// Writes `<directory>/ScriptingAPI.md`, creating the directory when it is missing.
	// This is what the `GenerateScriptDocs` build target runs, and the file CI compares
	// against the committed one.
	[[nodiscard]] Result<void> WriteScriptingApiDoc(const std::filesystem::path& directory);

	// Writes `<projectDirectory>/.basalt/types/engine.d.lua`, creating the directory.
	// Section 9.5.6: written when a project opens, so the stubs are there before the
	// first script is opened in an editor that reads LuaLS annotations.
	[[nodiscard]] Result<void> WriteLuaLsStubs(const std::filesystem::path& projectDirectory);
} // namespace Basalt::Editor
