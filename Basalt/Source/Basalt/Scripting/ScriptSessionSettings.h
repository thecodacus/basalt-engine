// How a scripting session is configured: docs/design/09-Scripting.md section
// 9.3.1's `ScriptSessionSettings`.
//
// It lives in its own header because the play session of §9.3.1 -- and everything
// above it, the editor's play mode and BasaltRuntime -- has to say how the VM is
// created without seeing the VM. sol2 stays inside Scripting/, so a caller outside
// the folder must be able to name these settings and nothing else.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace Basalt
{
	class VirtualFileSystem;
}

namespace Basalt::Scripting
{
	// How a session is configured, 09-Scripting.md section 9.3.1.
	struct ScriptSessionSettings
	{
		// True for play-in-editor, false for a runtime game.
		bool EditorSession = true;
		// Enables the Test module and API coverage counting.
		bool TestMode = false;
		// Seeds Random and math.random from Seed instead of the clock.
		bool Deterministic = false;
		std::uint64_t Seed = 1;
		// The watchdog budget of one top-level call; 0 disables the watchdog.
		std::uint32_t TimeBudgetMs = 2000;
		std::size_t SoftMemoryLimitBytes = static_cast<std::size_t>(512) * 1024 * 1024;
		std::size_t HardMemoryLimitBytes = static_cast<std::size_t>(1024) * 1024 * 1024;
		// user://Storage.json in a game, <Project>/.basalt/Storage.json in the
		// editor.
		std::filesystem::path StoragePath;
		// The file system `require` reads modules through (09-Scripting.md section
		// 9.3.2 step 3), owned by the Application that mounted the schemes. Null
		// leaves every module not found rather than reaching for the file system.
		const VirtualFileSystem* Vfs = nullptr;
	};
} // namespace Basalt::Scripting
