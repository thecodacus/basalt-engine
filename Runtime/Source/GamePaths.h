// Where an exported game keeps its own files, 12-Export.md section 12.5.2 step
// 4: `<user data>/<Company>/<Name>`, which is `%LOCALAPPDATA%\<Company>\<Name>`
// on Windows, `~/Library/Application Support/<Company>/<Name>` on macOS and
// `$XDG_DATA_HOME/<Company>/<Name>` (or `~/.local/share/...`) on Linux.
//
// Both the entry point and the application need it -- the first for the default
// log file, the second for the `user://` mount and the storage file -- so the
// rule lives here rather than twice.

#pragma once

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Project/GameManifest.h"

#include <filesystem>

namespace Basalt
{
	[[nodiscard]] inline std::filesystem::path GameUserDirectory(const GameManifest& manifest)
	{
		return PlatformUtils::GetUserDataDirectory() / FileSystem::FromUtf8(manifest.Company) / FileSystem::FromUtf8(manifest.Name);
	}
} // namespace Basalt
