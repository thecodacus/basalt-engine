// A Lua state for one off Lua run, docs/design/09-Scripting.md section 9.3 and
// 04-AssetSystem.md section 4.4.8.
//
// The script importer has to syntax-check a file and read its class table before
// any project is loaded, so it cannot wait for the session VM: this is the small
// state it uses instead. Same sandbox as section 9.3.3 minus the engine API (a
// class table has no reason to call it), the same one-second watchdog and a
// memory ceiling of its own.
//
// NOTE (M11.1): the session VM of 09-Scripting.md section 9.3.2 replaces this for
// everything that runs a project; the importer then checks through that state.

#pragma once

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace Basalt::Scripting
{
	// The limits of one run, 09-Scripting.md section 9.3.3.
	struct ScratchLimits
	{
		std::chrono::milliseconds TimeBudget{ 1000 };
		std::size_t MemoryLimitBytes{ static_cast<std::size_t>(64) * 1024 * 1024 };
	};

	// What one chunk returned and what went wrong on the way, copied out of the
	// VM so the caller never touches Lua again (04-AssetSystem.md section 4.4.8
	// steps 3 and 4).
	struct ScratchResult
	{
		// The returned value as JSON: a table becomes an object or an array, a
		// value type becomes the array of its components (09 section 9.2.2), a
		// function, a thread or an unknown userdata becomes null. Null when the
		// chunk returned nothing at all.
		Json::Document Returned{};
		bool IsTable = false;
		// Lua's own name for the returned type: "table", "string", "nil", ...
		std::string TypeName;
		std::vector<ScriptError> Errors;
	};

	// One scratch run. Not thread-safe and never shared: a state belongs to one
	// import and is closed with it.
	class ScratchState
	{
	public:
		explicit ScratchState(const ScratchLimits& limits = {});
		~ScratchState();

		ScratchState(const ScratchState&) = delete;
		ScratchState& operator=(const ScratchState&) = delete;

		// Compiles and runs `source` as a chunk named `chunkName` and copies what
		// it returns. Never fails: a syntax error, a runtime error, a watchdog
		// abort and an exhausted memory limit all come back as an entry in
		// `ScratchResult::Errors`.
		ScratchResult Evaluate(const std::string& source, const std::string& chunkName);

	private:
		struct Impl;
		std::unique_ptr<Impl> m_Impl;
	};
} // namespace Basalt::Scripting
