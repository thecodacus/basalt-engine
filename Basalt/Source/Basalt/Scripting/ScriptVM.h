// The parts of a Lua VM that are not about the game: the allocator with its
// limits, the watchdog, the sandbox and the print redirect.
// docs/design/09-Scripting.md section 9.3.2 step 3 and section 9.3.3.
//
// A session VM (ScriptEngine) and a one-off import (ScriptScratch) need exactly
// the same three things before a single line of game code runs, so they are
// written once here and both use them. Section 9.3.3 names this: "the session VM
// reuses ScriptAllocator, WatchdogHook and the sandbox list rather than
// reimplementing them".
//
// This header names no Lua type: `lua_State` and `lua_Debug` are only ever
// passed as pointers, because 09 section 9.1 allows Lua and sol headers inside
// this folder only.

#pragma once

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Log.h"

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

struct lua_State;

namespace Basalt
{
	class VirtualFileSystem;
}

namespace Basalt::Scripting
{
	// The memory of one VM, 09-Scripting.md section 9.3.3. Owned by whoever
	// created the state and passed it as the allocator's user data, so it has to
	// outlive the state: Lua frees its last block inside lua_close.
	struct ScriptMemoryState
	{
		std::size_t Used = 0;
		std::size_t Peak = 0;
		// Zero disables a limit, which is how a Dist build lifts both.
		std::size_t SoftLimit = 0;
		std::size_t HardLimit = 0;
		// Set by the allocator when the soft limit went past; ScriptCheckSoftLimit
		// acts on it after the call that set it.
		bool SoftLimitExceeded = false;
		// The Error for the soft limit is written once per session, not once per
		// call that stays over it.
		bool SoftLimitReported = false;
	};

	// Lua's allocator over a ScriptMemoryState. Past the hard limit it returns
	// null, and Lua raises "not enough memory" inside the running code; past the
	// soft limit it only records the flag.
	void* ScriptAllocator(void* userData, void* pointer, std::size_t oldSize, std::size_t newSize);

	// Runs after a top-level call: collects, logs the soft limit once and clears
	// the flag. 09-Scripting.md section 9.3.3.
	void ScriptCheckSoftLimit(lua_State* state, ScriptMemoryState& memory);

	// Adds the ceiling that produced a "not enough memory" to a message. The
	// allocator cannot raise one of its own, so the limit is spelled out here
	// rather than inside it.
	std::string DescribeMemoryError(std::string_view message, std::size_t hardLimit);

	// How often the watchdog hook runs. Every call costs a clock read, so the
	// interval trades responsiveness against overhead; section 9.3.3 specifies
	// 100000 for a session and ScriptScratch a tenth of that for an import.
	inline constexpr int ScriptWatchdogInstructions = 100000;

	// Installs the count hook that watches everything `state` runs, at most once
	// every `instructionsPerCheck` VM instructions. Nothing is watched until a
	// ScriptCallScope sets a budget, so a state may install the hook once and
	// have every call bounded by its own budget.
	void ScriptWatchdogInstall(lua_State* state, int instructionsPerCheck);

	// One top-level call from C++ into Lua. The outermost scope of a nested group
	// (a callback that calls SendMessage, say) owns the budget and the ones inside
	// share it, so a script cannot buy extra time by calling out and back in.
	// 09-Scripting.md section 9.3.3.
	class ScriptCallScope
	{
	public:
		// A budget of zero leaves the call unwatched: that is how a Dist build
		// turns the watchdog off.
		explicit ScriptCallScope(std::chrono::milliseconds budget);
		~ScriptCallScope();

		ScriptCallScope(const ScriptCallScope&) = delete;
		ScriptCallScope& operator=(const ScriptCallScope&) = delete;

	private:
		// Whether this scope set the budget, so a nested scope leaves the outer
		// one's deadline standing.
		bool m_Owned = false;
	};

	// What the sandbox of section 9.3.2 step 3 keeps. The two users differ in
	// exactly two ways, which is why this is a struct and not two functions.
	struct ScriptSandboxSettings
	{
		// `print` goes to the log at this level. Info in a session, because a
		// script's print is its console; Trace while a file is being imported,
		// because a class table that prints must not flood the console on every
		// reimport.
		LogLevel PrintLevel = LogLevel::Info;
		// A session VM keeps `load`, refuses undeclared globals and leaves
		// `package` for the VFS-backed searcher of section 9.3.2; a state that
		// only reads a class table keeps none of them.
		bool Session = false;
		// Where a session's `require` reads modules from. Null means no scheme is
		// mounted, so every module comes back "not found" -- which is the honest
		// answer, and it keeps the file-system searchers out of a VM that was never
		// given anything to search.
		const VirtualFileSystem* Vfs = nullptr;
	};

	// Applies the sandbox in place: everything the list of section 9.3.2 step 3
	// removes is set to nil, and what it replaces is replaced. Must run before
	// anything reads a global through `_G`, because a session's strict-globals
	// table raises on a read of a name that is not there.
	void ApplyScriptSandbox(lua_State* state, const ScriptSandboxSettings& settings);

	// Lua's own error text is "<chunk>:<line>: <message>" and the chunk name is
	// known at the call, so the line is read after that prefix rather than by
	// scanning for a colon the path may contain.
	ScriptError ParseLuaError(const std::string& chunkName, const char* text);
} // namespace Basalt::Scripting
