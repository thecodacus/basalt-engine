// The coroutine half of the scripting surface, 09-Scripting.md section 9.6.14:
// the four `Wait` globals, the three methods every instance gets through the
// `ScriptBase` table, and the point in the frame each wait resumes at.
//
// A managed coroutine is a Lua thread the engine owns and resumes itself, so
// nothing here has to find a coroutine by identity. `Wait` yields a marker that
// says what the coroutine is waiting for and the payload that goes with it, and
// the pump reads that on the way back: the yield is the message, so there is no
// thread-to-record map to keep in step with the records, and no pointer into a
// vector that a later `StartCoroutine` would move.
//
// The private names are what the friendship with `ScriptInstance` buys this
// module and nothing else: only it reads and rewrites a record.

#pragma once

#include "Basalt/Scripting/ScriptClass.h"

#include <sol/sol.hpp>

#include <chrono>
#include <cstdint>

namespace Basalt::Scripting
{
	class ScriptEngine;
	class ScriptApiRegistry;

	// Section 9.5.1's description of the eight things section 9.6.14 adds. The four
	// waits are globals of the sandbox and the other four live on every instance,
	// which is one module because a coroutine is one idea in two halves.
	void DescribeScriptCoroutines(ScriptApiRegistry& registry);

	// What a coroutine yielded, read off the values `lua_resume` left behind.
	enum class Yield : uint8_t
	{
		// No marker: a `coroutine.yield` the section does not allow.
		NotAWait,
		Seconds,
		Frames,
		Until,
		FixedUpdate,
	};

	class ScriptCoroutines
	{
	public:
		// Installs `Wait`, `WaitFrames`, `WaitUntil` and `WaitForFixedUpdate` on
		// `state` and returns the `ScriptBase` table whose methods every class
		// inherits through `MakeClassTable` (section 9.6.14). `registry` may be null,
		// which binds without counting, as everywhere else.
		[[nodiscard]] static sol::table Bind(lua_State* state, ScriptEngine* engine, ScriptApiRegistry* registry);
		// Hangs that table off the class table at `index` through the metatable the
		// bind created, so `self:StartCoroutine` reaches every instance and survives
		// section 9.4's in-place reload.
		static void MakeClassTable(lua_State* state, int index);

		// The kind of what a coroutine yielded. `first` is the index of the first
		// returned value and `count` how many there are; a marker with the wrong
		// number of values beside it is not a wait, because one of the four failed to
		// deliver what the section says it does.
		[[nodiscard]] static Yield ClassifyYield(lua_State* state, int first, int count);

		// Section 9.6.14's resume points: `ResumeFrame` runs after every `OnUpdate`
		// of the frame and `ResumeFixedUpdate` after every `OnFixedUpdate` of the
		// step. Both do nothing while there is no scene, because a wait is measured
		// against the scene's clock and there is none to measure against. `budget` is
		// the watchdog's, as for every call into a script.
		static void ResumeFrame(ScriptEngine& engine, std::chrono::milliseconds budget);
		static void ResumeFixedUpdate(ScriptEngine& engine, std::chrono::milliseconds budget);

		// Section 9.3.6 step 1 and section 9.3.7 step 4: every coroutine the instance
		// started is discarded, which ends its thread and releases what it holds.
		static void Discard(ScriptInstance& instance);

	private:
		// The Lua callables of the module, which reach into the records and so are
		// members rather than the file's own functions.
		static int LuaIsRunning(lua_State* state);
		static int LuaToString(lua_State* state);
		static int LuaStartCoroutine(lua_State* state);
		static int LuaStopCoroutine(lua_State* state);
		static int LuaStopAllCoroutines(lua_State* state);
		// Whether a record of this entity and ID is running: what `co:IsRunning()`
		// answers, and what a stale handle answers `false` about.
		[[nodiscard]] static bool RunningOf(ScriptEngine& engine, const UUID& entity, std::uint32_t id);

		static void InstallHandleMetatable(lua_State* state);
		[[nodiscard]] static CoroutineRecord* Find(ScriptInstance& instance, std::uint32_t id);
		static void DiscardRecord(CoroutineRecord& record);
		// Section 9.6.14: a coroutine is paused while its entity is inactive or the
		// scene is paused, unless the class sets `PausedUpdate` -- section 5.8.1's rule
		// for the callbacks, which a coroutine belongs to.
		[[nodiscard]] static bool Runs(bool paused, const ScriptInstance& instance);
		// `WaitUntil`'s predicate, evaluated at the resume point. An error in one is a
		// script error, which faults the instance and discards its records, so the
		// record is read before the call and never after it.
		[[nodiscard]] static bool UntilReady(lua_State* state, ScriptEngine& engine, ScriptInstance& instance,
			const CoroutineRecord& record, std::chrono::milliseconds budget);
		// One resume, which is what `StartCoroutine`'s immediate run and the pump
		// both come through.
		static void Resume(
			lua_State* state, ScriptEngine& engine, ScriptInstance& instance, std::uint32_t id, std::chrono::milliseconds budget);
		static void ResumeDue(
			lua_State* state, ScriptEngine& engine, ScriptInstance& instance, bool fixed, std::chrono::milliseconds budget);
		static void ResumeAll(lua_State* state, ScriptEngine& engine, bool fixed, std::chrono::milliseconds budget);
	};
} // namespace Basalt::Scripting
