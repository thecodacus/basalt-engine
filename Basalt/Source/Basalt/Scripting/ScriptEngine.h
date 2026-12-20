// The session VM: the Lua state a running game or play-in-editor session owns,
// with its sandbox, its watchdog and its memory limits.
// docs/design/09-Scripting.md section 9.3.
//
// One ScriptEngine per play session, owned by the RuntimeSession: the editor's
// during play-in-editor and test runs, the game's RuntimeLayer otherwise. The
// VM survives a scene load. Everything here is main-thread only.
//
// Milestone M11.1 delivers the VM itself. Instances, callbacks, the API
// modules and hot reload are added by M11.3 to M11.7 on top of it.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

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
	};

	// What the VM is using, 09-Scripting.md section 9.3.1.
	struct ScriptMemoryStats
	{
		std::size_t Used = 0;
		std::size_t Peak = 0;
		std::size_t SoftLimit = 0;
		std::size_t HardLimit = 0;
	};

	class ScriptEngine
	{
	public:
		ScriptEngine();
		~ScriptEngine();

		ScriptEngine(const ScriptEngine&) = delete;
		ScriptEngine& operator=(const ScriptEngine&) = delete;

		// The process-wide API registry, 09-Scripting.md section 9.5.1. Built once
		// at application start with no VM, so the reference and the stubs can be
		// generated without a session, and released at shutdown.
		static void InitializeGlobal();
		static void ShutdownGlobal();
		// Asserts that InitializeGlobal ran.
		[[nodiscard]] static ScriptApiRegistry& GetApiRegistry();

		// Creates the VM, applies the sandbox and installs the watchdog. Fails
		// only when the state itself cannot be allocated.
		[[nodiscard]] Result<void> BeginSession(const ScriptSessionSettings& settings);
		// Closes the VM and forgets everything in it.
		void EndSession();
		[[nodiscard]] bool IsSessionActive() const;

		[[nodiscard]] ScriptMemoryStats GetMemoryStats() const;
		// Script errors this session, counted at the call that produced them.
		[[nodiscard]] std::uint32_t GetErrorCount() const;

		// Runs `code` in the session VM and copies what it returns out into JSON,
		// 09-Scripting.md section 9.7.3. There is no `self`; the chunk has the
		// full API. An error is a failed Result and faults nothing.
		[[nodiscard]] Result<Json::Document> Evaluate(std::string_view code);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
} // namespace Basalt::Scripting
