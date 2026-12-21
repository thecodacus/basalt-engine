// The registry every scripting API element is described through: its
// documentation, its coverage counter, and the two documents generated from
// them. docs/design/09-Scripting.md section 9.5.1.
//
// The registry holds no VM and touches no Lua. That split is what lets
// Docs/ScriptingAPI.md and the LuaLS stubs be generated at application start,
// long before any session exists, and lets the coverage report be read long
// after one ends.
//
// Milestone M11.2 delivers the registry itself. No module describes anything
// into it yet: the first entries arrive with the value types of M11.5, and with
// them the BS_SCRIPT_* macros that put an instrumented callable on a sol2
// table or usertype. Those macros are not written here because their exact form
// depends on the first real usertype -- guessing it now would only be undone.

#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace Basalt::Scripting
{
	// What kind of thing an entry is, 09-Scripting.md section 9.5.1.
	enum class ScriptApiKind : std::uint8_t
	{
		Function,
		Method,
		PropertyRead,
		PropertyWrite,
		Constant,
		Callback,
	};

	// The name used in the generated reference and in the coverage report.
	[[nodiscard]] const char* ToString(ScriptApiKind kind);

	struct ScriptApiEntry
	{
		// Assigned by ScriptApiRegistry::Register; equal to the entry's index in
		// the registry's list.
		std::uint32_t ID = 0;
		// The global table, value type or component the entry lives in:
		// "Physics", "RigidBody", "Vec3".
		std::string Module;
		// "Raycast", "AddForce", "x".
		std::string Name;
		ScriptApiKind Kind = ScriptApiKind::Function;
		// The section 9.6 signature in the documented notation.
		std::string Signature;
		// One or more sentences, Markdown allowed.
		std::string Description;
		// One to three lines of Lua, for the generated docs and stubs.
		std::string Example;
		// Incremented only while coverage is enabled.
		std::uint64_t CallCount = 0;
	};

	// One process-wide instance, built by ScriptEngine::InitializeGlobal(). The
	// class is not itself a singleton: a test builds its own so that it can
	// register throwaway entries without polluting the process-wide registry.
	class ScriptApiRegistry
	{
	public:
		ScriptApiRegistry() = default;

		ScriptApiRegistry(const ScriptApiRegistry&) = delete;
		ScriptApiRegistry& operator=(const ScriptApiRegistry&) = delete;

		// Adds `entry` and returns its ID. Asserts that the entry is fully
		// described and that no other entry already has the same (Module, Name,
		// Kind): both are programmer errors, so they are asserts rather than
		// Results (03-CoreSystems.md section 3.1.3).
		std::uint32_t Register(ScriptApiEntry entry);

		// The ID of a described entry. Asserts that it was described: a Bind
		// without a matching Describe is a bug in the binding, and this is where
		// it is caught.
		[[nodiscard]] std::uint32_t FindID(std::string_view module, std::string_view name, ScriptApiKind kind) const;

		// Counts one call, and does nothing at all while coverage is off, so a
		// shipping game pays one branch and no bookkeeping.
		//
		// Const because a call count is an observation of the registry rather
		// than part of its logical state: Bind<Module> is handed a const registry
		// (section 9.5.1) and still has to count through it.
		void Hit(std::uint32_t id) const;

		void SetCoverageEnabled(bool enabled);
		[[nodiscard]] bool IsCoverageEnabled() const;
		void ResetCounts();

		// Everything with CallCount == 0, in ID order, minus the Callbacks: a
		// callback the game never triggered is not an untested binding, it is a
		// scene that never happened to fire it.
		[[nodiscard]] std::vector<const ScriptApiEntry*> GetUncovered() const;

		// Index = ID.
		[[nodiscard]] const std::vector<ScriptApiEntry>& GetEntries() const;

		// Docs/ScriptingAPI.md and the RPC script.apiReference (section 9.5.6). An
		// empty filter generates every module.
		[[nodiscard]] std::string GenerateMarkdown(std::string_view moduleFilter = {}) const;

		// The same, for a set of modules: the RPC's `Module` names the module groups of
		// 09-Scripting.md section 9.6, and a group is more than one of the registry's
		// module names (section 9.6.7's Components covers every component's module). An
		// empty list generates every module, exactly like the single-name filter.
		[[nodiscard]] std::string GenerateMarkdown(std::span<const std::string_view> modules) const;

		// <Project>/.basalt/types/engine.d.lua (section 9.5.6).
		[[nodiscard]] std::string GenerateLuaLSStubs() const;

	private:
		// Mutable for the reason Hit gives.
		mutable std::vector<ScriptApiEntry> m_Entries;
		std::map<std::tuple<std::string, std::string, ScriptApiKind>, std::uint32_t> m_Index;
		bool m_CoverageEnabled = false;
	};

	// The process-wide registry, 09-Scripting.md section 9.5.1.
	//
	// Built on first use and described once. That the registry holds no VM is the point:
	// a caller may ask for it before any session exists, which is what 13-Testing.md
	// section 13.6.1 needs -- coverage counting is switched on before the first VM is
	// created, and the report is written after the last one ends.
	//
	// A function rather than a static of `ScriptEngine` because a caller outside
	// Scripting/ has to reach the registry and may not include `ScriptEngine.h`, which
	// holds sol2 types and section 9.3.1 keeps inside Scripting/. The editor's script
	// test batch is such a caller.
	[[nodiscard]] ScriptApiRegistry& GetGlobalApiRegistry();

	// Releases it. `ScriptEngine::ShutdownGlobal` calls this, and the next
	// `GetGlobalApiRegistry` builds a fresh one.
	void ShutdownGlobalApiRegistry();

	// Wraps `callable` so that calling it counts one hit against `id` and forwards
	// every argument and the return value unchanged. The parameters and the return
	// type are exactly `callable`'s, so the binding installed in Lua has the same
	// signature it would have had unwrapped. No Lua here: this is the whole of the
	// bridge between a call and the counter, and M11.5 is what puts it on a sol2
	// function.
	template<typename Callable>
	[[nodiscard]] auto Instrument(const ScriptApiRegistry& registry, std::uint32_t id, Callable&& callable)
	{
		return [&registry, id, callable = std::forward<Callable>(callable)](auto&&... args)
		{
			registry.Hit(id);
			// `callable` itself is not forwarded: a lambda's operator() is const,
			// and what has to keep its value category is the arguments, because a
			// binding may take a reference or an rvalue.
			return callable(std::forward<decltype(args)>(args)...);
		};
	}

	// Every module's Describe, in the order section 9.3.2 step 5 lists them. The
	// list is empty until M11.5 describes the first module, and keeping the call
	// in one function is what makes that list a one-line change when it fills up.
	void DescribeAllModules(ScriptApiRegistry& registry);
} // namespace Basalt::Scripting
