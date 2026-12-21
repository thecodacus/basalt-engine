#include "ScriptingApiDoc.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"

namespace Basalt::Editor
{
	std::string BuildScriptingApiMarkdown(std::span<const std::string_view> modules)
	{
		// The registry builds its entries on first use, so this needs nothing else: the
		// generated reference describes the entries the engine actually binds.
		return Scripting::GetGlobalApiRegistry().GenerateMarkdown(modules);
	}

	Result<void> WriteScriptingApiDoc(const std::filesystem::path& directory)
	{
		const Result<void> created = FileSystem::CreateDirectories(directory);
		if (created.IsError()) return created;

		const std::filesystem::path target = directory / FileSystem::FromUtf8(ScriptingApiFileName);
		return FileSystem::WriteText(target, BuildScriptingApiMarkdown());
	}

	Result<void> WriteLuaLsStubs(const std::filesystem::path& projectDirectory)
	{
		const std::filesystem::path types = projectDirectory / FileSystem::FromUtf8(LuaLsTypesDirectory);
		const Result<void> created = FileSystem::CreateDirectories(types);
		if (created.IsError()) return created;

		const std::filesystem::path target = types / FileSystem::FromUtf8(LuaLsStubFileName);
		return FileSystem::WriteText(target, Scripting::GetGlobalApiRegistry().GenerateLuaLSStubs());
	}
} // namespace Basalt::Editor
