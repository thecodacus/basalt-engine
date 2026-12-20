// 09-Scripting.md section 9.6.14: the managed coroutines.
//
// A managed coroutine is a Lua thread the engine creates, owns and resumes, so
// the whole module can stay free of identity bookkeeping. `Wait` and its
// siblings do not look up a record: they yield a marker that says what the
// coroutine is waiting for together with the payload, and the pump reads the
// values `lua_resume` left behind and writes them into the record it just
// resumed. Nothing here holds a pointer into `m_Coroutines` across a call into
// a script, which matters because a coroutine that starts or stops another one
// rewrites that vector while the pump walks it.

#include "ScriptCoroutine.h"

#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "ScriptVM.h"

#include <lauxlib.h>
#include <lua.h>
#include <sol/sol.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// The markers. A light userdata pointing at one of these is a value no script
		// can produce by itself, which is what makes "the coroutine yielded something
		// else" a decision rather than a guess.
		const char SecondsTag = 0;
		const char FramesTag = 0;
		const char UntilTag = 0;
		const char FixedTag = 0;

		// A coroutine handle carries its metatable by name, and the shared class
		// metatable by name, both as registry keys: `luaL_newmetatable` creates either
		// once for the session and the name then lives in Lua for the rest of it.
		constexpr std::string_view HandleMetatable = "Basalt.Coroutine";
		constexpr std::string_view BaseMetatable = "Basalt:ScriptBase";

		// The engine and the registry of the session these bindings were installed
		// for, which is the shape ScriptTime.cpp and ScriptEntity.cpp use: one VM is
		// bound at a time.
		ScriptEngine* g_Engine = nullptr;
		const ScriptApiRegistry* g_Registry = nullptr;

		// Section 9.6.14's rule about where a wait may run, asked of the running
		// thread rather than of anything this module keeps: a wait can only suspend the
		// call it is in, the call a script's callback is in is not suspendable because
		// the engine reaches it with a plain call, which Lua marks non-yieldable, and a
		// coroutine `StartCoroutine` resumed is. A wait in a coroutine of the script's
		// own is yieldable there too and yields into its own resumer, which is the one
		// case this cannot tell apart; the note in section 9.6.14 says so.
		bool InCoroutine(lua_State* state)
		{
			return lua_isyieldable(state) != 0;
		}

		// ---- the four waits ----

		// A C function that *returns* from inside a coroutine does not suspend it: only
		// `lua_yield` does. So every wait puts what it waits for on the stack and yields
		// it, and what the resumer sees is the marker first, which is how the pump tells
		// the four waits apart from a `coroutine.yield` of its own.
		//
		// The `return` after the yield is what Lua's own `lua_yield` does and for the
		// same reason: only a hook can make `lua_yieldk` return at all.
		int LuaWait(lua_State* state)
		{
			if (!InCoroutine(state)) ScriptRaise(state, "Wait can only be used inside a coroutine started with StartCoroutine");
			if (lua_type(state, 1) != LUA_TNUMBER)
				ScriptRaise(state, "Wait: expects a number of seconds, got %s", ScriptTypeName(state, 1).c_str());
			const double seconds = lua_tonumber(state, 1);
			if (!(seconds >= 0.0)) ScriptRaise(state, "Wait: seconds must not be negative, got %g", seconds);
			lua_pushlightuserdata(state, const_cast<void*>(static_cast<const void*>(&SecondsTag)));
			lua_pushnumber(state, seconds);
			lua_yieldk(state, 2, 0, nullptr);
			return 2;
		}

		int LuaWaitFrames(lua_State* state)
		{
			if (!InCoroutine(state)) ScriptRaise(state, "WaitFrames can only be used inside a coroutine started with StartCoroutine");
			if (lua_type(state, 1) != LUA_TNUMBER)
				ScriptRaise(state, "WaitFrames: expects a whole number of frames, got %s", ScriptTypeName(state, 1).c_str());
			const double frames = lua_tonumber(state, 1);
			const double whole = static_cast<double>(static_cast<long long>(frames));
			if (!(frames >= 1.0) || frames != whole)
				ScriptRaise(state, "WaitFrames: expects a whole number of frames of at least 1, got %g", frames);
			lua_pushlightuserdata(state, const_cast<void*>(static_cast<const void*>(&FramesTag)));
			lua_pushnumber(state, frames);
			lua_yieldk(state, 2, 0, nullptr);
			return 2;
		}

		int LuaWaitUntil(lua_State* state)
		{
			if (!InCoroutine(state)) ScriptRaise(state, "WaitUntil can only be used inside a coroutine started with StartCoroutine");
			if (lua_type(state, 1) != LUA_TFUNCTION)
				ScriptRaise(state, "WaitUntil: expects a function, got %s", ScriptTypeName(state, 1).c_str());
			lua_pushlightuserdata(state, const_cast<void*>(static_cast<const void*>(&UntilTag)));
			lua_pushvalue(state, 1);
			lua_yieldk(state, 2, 0, nullptr);
			return 2;
		}

		int LuaWaitForFixedUpdate(lua_State* state)
		{
			if (!InCoroutine(state))
				ScriptRaise(state, "WaitForFixedUpdate can only be used inside a coroutine started with StartCoroutine");
			lua_pushlightuserdata(state, const_cast<void*>(static_cast<const void*>(&FixedTag)));
			lua_yieldk(state, 1, 0, nullptr);
			return 1;
		}

		// ---- the handle ----

		// A coroutine the script holds. It carries what every script-visible reference
		// of section 9.5.3 carries: enough to find the thing again and nothing that
		// goes stale. The record it names lives in a vector its instance rewrites
		// whenever a coroutine starts or stops, so the handle names the instance by
		// UUID and the record by ID and resolves both on every use.
		struct CoroutineHandle
		{
			UUID Entity;
			std::uint32_t ID = 0;
		};

		CoroutineHandle* HandleAt(lua_State* state, int index)
		{
			if (lua_getmetatable(state, index) == 0) return nullptr;
			lua_getfield(state, -1, "__name");
			const bool match = lua_isstring(state, -1) != 0 && std::string_view{ lua_tostring(state, -1) } == HandleMetatable;
			CoroutineHandle* const handle = static_cast<CoroutineHandle*>(lua_touserdata(state, index));
			lua_pop(state, 2);
			return match && handle != nullptr ? handle : nullptr;
		}

		void PushHandle(lua_State* state, const UUID entity, const std::uint32_t id)
		{
			CoroutineHandle* const handle = static_cast<CoroutineHandle*>(lua_newuserdata(state, sizeof(CoroutineHandle)));
			handle->Entity = entity;
			handle->ID = id;
			luaL_getmetatable(state, HandleMetatable.data());
			// `lua_setmetatable` pops the metatable it put there.
			lua_setmetatable(state, -2);
		}

		// ---- the three methods of ScriptBase ----

		// The instance a method was called on. The table is the only argument every
		// method of section 9.6.14 is given and the only thing that names the
		// instance, so the engine matches it against the `m_Self` of the instances it
		// owns; a call from a plain table finds nothing and raises.
		ScriptInstance* RequireInstance(lua_State* state, int index, std::string_view name)
		{
			if (g_Engine == nullptr) ScriptRaise(state, "%s: there is no script session", name.data());
			ScriptInstance* const instance = g_Engine->FindInstanceBySelf(state, index);
			if (instance == nullptr) ScriptRaise(state, "%s: called on something that is not a script instance", name.data());
			return instance;
		}

		// ---- what a resume leaves behind ----

		// The thread of a record, or nullptr when the record never got one. The thread
		// is a registry reference, so it is pushed to be used.
		lua_State* ThreadOf(lua_State* state, const sol::thread& thread)
		{
			if (!thread.valid()) return nullptr;
			sol::stack::push(state, thread);
			lua_State* const raw = lua_tothread(state, -1);
			lua_pop(state, 1);
			return raw;
		}

		// The message of a coroutine that raised, and nothing more. `luaL_traceback`
		// cannot be used for it: when `lua_resume` gives up on a thread it discards
		// that thread's frames and then clamps the thread's `ci->top` to the message it
		// pushes there, so there is nothing left to walk and no room left to push --
		// building a traceback would trip Lua's own stack-overflow check. What the
		// coroutine left behind is the message, and the note in 9.6.14 says so.
		std::string ErrorMessage(lua_State* thread)
		{
			const char* const message = lua_tostring(thread, -1);
			return message != nullptr ? message : "an error with no message";
		}

		// The error text of a call that raised on the main thread, with its traceback:
		// section 9.3.7 step 2 wants the log to carry both.
		std::string CallError(lua_State* state)
		{
			const char* const message = lua_tostring(state, -1);
			std::string text = message != nullptr ? message : "an error with no message";
			luaL_traceback(state, state, nullptr, 0);
			if (lua_isstring(state, -1))
			{
				text += '\n';
				text += lua_tostring(state, -1);
			}
			return text;
		}

		// Writes what a yield left on the thread's stack into the record, and returns
		// whether it was a wait at all. Anything else is section 9.6.14's misuse rule,
		// which is the one thing a managed coroutine can do wrong that Lua did not
		// already raise for.
		bool ApplyYield(lua_State* thread, CoroutineRecord& record, const int first, const int count)
		{
			TimeState* const time = g_Engine != nullptr ? g_Engine->GetTimeState() : nullptr;
			switch (ScriptCoroutines::ClassifyYield(thread, first, count))
			{
				case Yield::Seconds:
					record.Wait = CoroutineWaitKind::Seconds;
					record.WakeTime = (time != nullptr ? time->TimeSinceStart : 0.0) + lua_tonumber(thread, first + 1);
					return true;
				case Yield::Frames:
					record.Wait = CoroutineWaitKind::Frames;
					record.WakeFrame =
						(time != nullptr ? time->FrameCount : 0ULL) + static_cast<std::uint64_t>(lua_tonumber(thread, first + 1));
					return true;
				case Yield::Until:
					record.Wait = CoroutineWaitKind::Until;
					record.Predicate = sol::protected_function{ thread, first + 1 };
					return true;
				case Yield::FixedUpdate:
					record.Wait = CoroutineWaitKind::FixedUpdate;
					return true;
				case Yield::NotAWait:
					break;
			}
			return false;
		}

		// Installs a described callable on a table, counted when there is a registry to
		// count against and plainly when there is not -- a state with no session has
		// nothing to count against, which is the same deal ScriptEntity makes.
		void SetFunction(lua_State* state, int tableIndex, std::string_view name, ScriptFunction function, ScriptApiKind kind)
		{
			if (g_Registry != nullptr)
			{
				ScriptSetFunction(state, tableIndex, name, function, g_Registry->FindID("Coroutines", name, kind), *g_Registry);
				return;
			}
			lua_pushcfunction(state, function);
			lua_setfield(state, tableIndex, name.data());
		}
	} // namespace

	int ScriptCoroutines::LuaIsRunning(lua_State* state)
	{
		const CoroutineHandle* const handle = HandleAt(state, 1);
		if (handle == nullptr || g_Engine == nullptr) ScriptRaise(state, "coroutine:IsRunning: expects a coroutine from StartCoroutine");
		lua_pushboolean(state, RunningOf(*g_Engine, handle->Entity, handle->ID) ? 1 : 0);
		return 1;
	}

	int ScriptCoroutines::LuaToString(lua_State* state)
	{
		const CoroutineHandle* const handle = HandleAt(state, 1);
		if (handle == nullptr)
		{
			lua_pushliteral(state, "coroutine (not one from StartCoroutine)");
			return 1;
		}
		lua_pushfstring(state, "coroutine:%p(#%u)", static_cast<const void*>(handle), handle->ID);
		return 1;
	}

	void ScriptCoroutines::InstallHandleMetatable(lua_State* state)
	{
		luaL_newmetatable(state, HandleMetatable.data());
		const int metatable = lua_absindex(state, -1);
		// What a value is recognised by: `HandleAt` reads this, so a table with a
		// field of the same name is not mistaken for a handle.
		lua_pushlstring(state, HandleMetatable.data(), HandleMetatable.size());
		lua_setfield(state, metatable, "__name");
		// Counted like every other described callable, so a script that asks a handle
		// whether it is running covers the entry of section 13.6.1 like any other.
		SetFunction(state, metatable, "IsRunning", &LuaIsRunning, ScriptApiKind::Method);
		lua_pushcfunction(state, &LuaToString);
		lua_setfield(state, metatable, "__tostring");
		// `co:IsRunning()` looks `IsRunning` up through the metatable, and a metatable
		// is only consulted for a name it has an `__index` for.
		lua_pushvalue(state, metatable);
		lua_setfield(state, metatable, "__index");
		// `luaL_newmetatable` leaves the metatable on the stack, and this runs once per
		// session, so it goes back off before anything else is bound.
		lua_pop(state, 1);
	}

	CoroutineRecord* ScriptCoroutines::Find(ScriptInstance& instance, const std::uint32_t id)
	{
		const auto found = std::find_if(
			instance.m_Coroutines.begin(), instance.m_Coroutines.end(), [id](const CoroutineRecord& record) { return record.ID == id; });
		return found == instance.m_Coroutines.end() ? nullptr : &*found;
	}

	void ScriptCoroutines::DiscardRecord(CoroutineRecord& record)
	{
		// The Lua values go with the record: the registry reference to the thread is
		// what keeps the thread alive, and a coroutine the engine started has no
		// business outliving the instance that started it.
		record.Predicate = sol::protected_function{ sol::lua_nil };
		record.Thread = sol::thread{};
		record.Wait = CoroutineWaitKind::None;
		record.Finished = true;
	}

	bool ScriptCoroutines::Runs(const bool paused, const ScriptInstance& instance)
	{
		if (!instance.m_Enabled || instance.m_Faulted || instance.m_Destroyed) return false;
		return !paused || (instance.m_Class != nullptr && instance.m_Class->PausedUpdate);
	}

	bool ScriptCoroutines::UntilReady(lua_State* state, ScriptEngine& engine, ScriptInstance& instance, const CoroutineRecord& record,
		const std::chrono::milliseconds budget)
	{
		if (!record.Predicate.valid()) return false;
		const int base = lua_gettop(state);
		sol::stack::push(state, record.Predicate);
		const ScriptCallScope callScope(budget);
		if (lua_pcall(state, 0, 1, 0) != LUA_OK)
		{
			const std::string text = CallError(state);
			// The report faults the instance, which discards the records this loop is
			// walking, so the record is not touched again after it.
			lua_settop(state, base);
			engine.ReportScriptError(&instance, text);
			return false;
		}
		const bool truthy = lua_toboolean(state, -1) != 0;
		lua_settop(state, base);
		return truthy;
	}

	void ScriptCoroutines::Resume(
		lua_State* state, ScriptEngine& engine, ScriptInstance& instance, const std::uint32_t id, const std::chrono::milliseconds budget)
	{
		CoroutineRecord* const record = Find(instance, id);
		if (record == nullptr || record->Finished) return;

		lua_State* const thread = ThreadOf(state, record->Thread);
		if (thread == nullptr)
		{
			DiscardRecord(*record);
			return;
		}

		// A resume is a call into the script, so it carries the same watchdog budget as
		// one. Zero leaves it unwatched, which is what the run `StartCoroutine` starts
		// uses: the outer call already set the deadline.
		const ScriptCallScope callScope(budget);
		int returns = 0;
		const int status = lua_resume(thread, state, 0, &returns);
		const int first = lua_gettop(thread) - returns + 1;

		if (status == LUA_OK)
		{
			// It ran to the end. The record stays until the instance drops it, so a
			// script can still ask `IsRunning` and be told no rather than reading a
			// handle that no longer names anything.
			DiscardRecord(*record);
			return;
		}
		if (status == LUA_YIELD)
		{
			if (ApplyYield(thread, *record, first, returns)) return;
			DiscardRecord(*record);
			engine.ReportScriptError(&instance, "managed coroutines must yield through Wait/WaitFrames/WaitUntil/WaitForFixedUpdate");
			return;
		}

		const std::string text = ErrorMessage(thread);
		DiscardRecord(*record);
		engine.ReportScriptError(&instance, text);
	}

	void ScriptCoroutines::ResumeDue(
		lua_State* state, ScriptEngine& engine, ScriptInstance& instance, const bool fixed, const std::chrono::milliseconds budget)
	{
		TimeState* const time = engine.GetTimeState();
		if (time == nullptr) return;

		// The IDs are taken first and looked up again afterwards rather than walked by
		// index: a predicate that raises discards every record, and a resumed coroutine
		// may start or stop one.
		std::vector<std::uint32_t> ids;
		for (const CoroutineRecord& record : instance.m_Coroutines)
		{
			if (!record.Finished) ids.push_back(record.ID);
		}

		std::vector<std::uint32_t> due;
		for (const std::uint32_t id : ids)
		{
			const CoroutineRecord* const record = Find(instance, id);
			if (record == nullptr || record->Finished || record->Wait == CoroutineWaitKind::None) continue;
			const bool ready = [&]
			{
				switch (record->Wait)
				{
					case CoroutineWaitKind::Seconds:
						return time->TimeSinceStart >= record->WakeTime;
					case CoroutineWaitKind::Frames:
						return time->FrameCount >= record->WakeFrame;
					case CoroutineWaitKind::Until:
						return UntilReady(state, engine, instance, *record, budget);
					case CoroutineWaitKind::FixedUpdate:
						return fixed;
					case CoroutineWaitKind::None:
						break;
				}
				return false;
			}();
			if (ready) due.push_back(id);
		}

		for (const std::uint32_t id : due)
			Resume(state, engine, instance, id, budget);
	}

	void ScriptCoroutines::ResumeAll(lua_State* state, ScriptEngine& engine, const bool fixed, const std::chrono::milliseconds budget)
	{
		const bool paused = engine.IsScenePaused();
		for (ScriptInstance* instance : engine.GetInstances())
		{
			if (instance == nullptr || instance->m_Coroutines.empty() || !Runs(paused, *instance)) continue;
			ResumeDue(state, engine, *instance, fixed, budget);
		}
	}

	int ScriptCoroutines::LuaStartCoroutine(lua_State* state)
	{
		// `RequireInstance` raises when there is no instance here, and a raise that did
		// not raise leaves nothing to start.
		ScriptInstance* const instance = RequireInstance(state, 1, "StartCoroutine");
		if (instance == nullptr) return 0;
		// Section 9.3.7 step 4: a faulted instance runs nothing more, and a coroutine
		// is the most long-lived thing an instance can start.
		if (instance->m_Faulted || instance->m_Destroyed) ScriptRaise(state, "StartCoroutine: this instance is not running");
		if (lua_type(state, 2) != LUA_TFUNCTION)
			ScriptRaise(state, "StartCoroutine: expects a function, got %s", ScriptTypeName(state, 2).c_str());

		const std::uint32_t id = instance->m_NextCoroutineID++;
		// A thread of its own, so the coroutine has a stack it keeps between resumes.
		lua_newthread(state);
		const int threadSlot = lua_absindex(state, -1);
		lua_State* const thread = lua_tothread(state, threadSlot);
		// `lua_sethook` is per thread, so a coroutine the engine started carries the
		// watchdog of its own: a loop that never waits would otherwise hang the frame
		// for good, and nothing else would ever run its hook.
		ScriptWatchdogInstall(thread, ScriptWatchdogInstructions);
		// The function to run belongs on the thread's own stack: `lua_resume` calls
		// what sits at the bottom of it. It reaches there through the main stack, which
		// is the only stack a C function can push onto.
		lua_pushvalue(state, 2);
		lua_xmove(state, thread, 1);

		CoroutineRecord record;
		record.ID = id;
		record.Thread = sol::thread{ state, threadSlot };
		lua_pop(state, 1);

		instance->m_Coroutines.push_back(std::move(record));

		// Section 9.6.14: `StartCoroutine` runs the coroutine at once, until its first
		// wait or its end. An error in that first run faults the instance and discards
		// its records, so the coroutine is looked up by the ID it was handed rather
		// than reached through the vector.
		Resume(state, *g_Engine, *instance, id, std::chrono::milliseconds{ 0 });
		if (Find(*instance, id) == nullptr)
		{
			// The handle would name a coroutine that is not there, so the call answers
			// nil rather than one that lies.
			lua_pushnil(state);
			return 1;
		}
		PushHandle(state, instance->m_EntityID, id);
		return 1;
	}

	int ScriptCoroutines::LuaStopCoroutine(lua_State* state)
	{
		const CoroutineHandle* const handle = HandleAt(state, 2);
		if (handle == nullptr) ScriptRaise(state, "StopCoroutine: expects a coroutine from StartCoroutine");
		if (g_Engine == nullptr) ScriptRaise(state, "StopCoroutine: there is no script session");
		ScriptInstance* const instance = g_Engine->GetInstanceByEntityID(handle->Entity);
		if (instance == nullptr) return 0;
		const auto record = std::find_if(instance->m_Coroutines.begin(), instance->m_Coroutines.end(),
			[handle](const CoroutineRecord& candidate) { return candidate.ID == handle->ID; });
		// Section 9.6.14: a no-op when it already finished, and dropping the record is
		// what ends the thread -- the registry reference goes with it. The handle names
		// the entity as well as the ID, so stopping another instance's coroutine is as
		// well defined as stopping one's own.
		if (record != instance->m_Coroutines.end()) instance->m_Coroutines.erase(record);
		return 0;
	}

	int ScriptCoroutines::LuaStopAllCoroutines(lua_State* state)
	{
		ScriptInstance* const instance = RequireInstance(state, 1, "StopAllCoroutines");
		if (instance == nullptr) return 0;
		instance->m_Coroutines.clear();
		return 0;
	}

	bool ScriptCoroutines::RunningOf(ScriptEngine& engine, const UUID& entity, const std::uint32_t id)
	{
		ScriptInstance* const instance = engine.GetInstanceByEntityID(entity);
		if (instance == nullptr) return false;
		return std::any_of(instance->m_Coroutines.begin(), instance->m_Coroutines.end(),
			[id](const CoroutineRecord& record) { return record.ID == id && !record.Finished; });
	}

	void DescribeScriptCoroutines(ScriptApiRegistry& registry)
	{
		// The four waits are globals of the sandbox and the other four live on every
		// instance through `ScriptBase`, but they are one idea in two halves, so they
		// are described as one module.
		struct Entry
		{
			std::string_view Name;
			ScriptApiKind Kind;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		const std::array<Entry, 8> entries = {
			Entry{ .Name = "Wait",
				  .Kind = ScriptApiKind::Function,
				  .Signature = "Wait(seconds: number)",
				  .Description = "Suspends the coroutine until `seconds` of scaled time have passed",
				  .Example = "Wait(1.5)"										 },
			Entry{ .Name = "WaitFrames",
				  .Kind = ScriptApiKind::Function,
				  .Signature = "WaitFrames(frames: integer)",
				  .Description = "Suspends the coroutine until `frames` frames have been simulated",
				  .Example = "WaitFrames(3)"                                     },
			Entry{ .Name = "WaitUntil",
				  .Kind = ScriptApiKind::Function,
				  .Signature = "WaitUntil(predicate: () -> boolean)",
				  .Description = "Suspends the coroutine until `predicate` returns truthy, tested at every resume point",
				  .Example = "WaitUntil(function() return self.Health <= 0 end)" },
			Entry{ .Name = "WaitForFixedUpdate",
				  .Kind = ScriptApiKind::Function,
				  .Signature = "WaitForFixedUpdate()",
				  .Description = "Suspends the coroutine until the next fixed step's `OnFixedUpdate`",
				  .Example = "WaitForFixedUpdate()"                              },
			Entry{ .Name = "StartCoroutine",
				  .Kind = ScriptApiKind::Method,
				  .Signature = "self:StartCoroutine(fn: function, ...: any) -> Coroutine",
				  .Description = "Starts `fn` on its own coroutine, running it at once until its first wait, and returns its handle",
				  .Example = "self:StartCoroutine(function() Wait(1) end)"       },
			Entry{ .Name = "StopCoroutine",
				  .Kind = ScriptApiKind::Method,
				  .Signature = "self:StopCoroutine(co: Coroutine)",
				  .Description = "Ends the coroutine the handle names; nothing if it already finished",
				  .Example = "self:StopCoroutine(co)"                            },
			Entry{ .Name = "StopAllCoroutines",
				  .Kind = ScriptApiKind::Method,
				  .Signature = "self:StopAllCoroutines()",
				  .Description = "Ends every coroutine this instance started",
				  .Example = "self:StopAllCoroutines()"                          },
			Entry{ .Name = "IsRunning",
				  .Kind = ScriptApiKind::Method,
				  .Signature = "co:IsRunning() -> boolean",
				  .Description = "False once the coroutine has finished, been stopped or been discarded with its instance",
				  .Example = "if co:IsRunning() then ... end"                    }
		};

		for (const Entry& entry : entries)
		{
			registry.Register({ .ID = 0,
				.Module = "Coroutines",
				.Name = std::string{ entry.Name },
				.Kind = entry.Kind,
				.Signature = std::string{ entry.Signature },
				.Description = std::string{ entry.Description },
				.Example = std::string{ entry.Example },
				.CallCount = 0 });
		}
	}

	sol::table ScriptCoroutines::Bind(lua_State* state, ScriptEngine* engine, ScriptApiRegistry* registry)
	{
		g_Engine = engine;
		g_Registry = registry;
		InstallHandleMetatable(state);

		// The four waits are globals of the sandbox: section 9.6.14 says they may only
		// be called inside a coroutine the engine runs, and the check belongs where the
		// call happens rather than in what a script is allowed to name.
		const std::pair<std::string_view, ScriptFunction> waits[] = {
			{ "Wait",               &LuaWait               },
            { "WaitFrames",         &LuaWaitFrames         },
            { "WaitUntil",          &LuaWaitUntil          },
			{ "WaitForFixedUpdate", &LuaWaitForFixedUpdate }
		};
		for (const auto& [name, function] : waits)
		{
			if (g_Registry != nullptr)
			{
				ScriptPushFunction(state, function, g_Registry->FindID("Coroutines", name, ScriptApiKind::Function), *g_Registry);
			}
			else
			{
				lua_pushcfunction(state, function);
			}
			lua_setglobal(state, name.data());
		}

		// `ScriptBase`: the table every class table inherits from. Its methods reach
		// every instance, and section 9.4's in-place reload patches the class table
		// rather than replacing it, so the inheritance survives a hot reload.
		lua_createtable(state, 0, 3);
		const int base = lua_absindex(state, -1);
		SetFunction(state, base, "StartCoroutine", &LuaStartCoroutine, ScriptApiKind::Method);
		SetFunction(state, base, "StopCoroutine", &LuaStopCoroutine, ScriptApiKind::Method);
		SetFunction(state, base, "StopAllCoroutines", &LuaStopAllCoroutines, ScriptApiKind::Method);

		// One shared metatable for every class table, so the inheritance is installed
		// once and `__index` chains: an instance table -> the class table -> here.
		if (luaL_newmetatable(state, BaseMetatable.data()) != 0)
		{
			lua_pushvalue(state, base);
			lua_setfield(state, -2, "__index");
		}
		sol::table scriptBase = sol::object{ state, base }.as<sol::table>();
		lua_pop(state, 1);
		return scriptBase;
	}

	void ScriptCoroutines::MakeClassTable(lua_State* state, const int index)
	{
		luaL_getmetatable(state, BaseMetatable.data());
		// `lua_setmetatable` pops the metatable it looked up.
		lua_setmetatable(state, index);
	}

	Yield ScriptCoroutines::ClassifyYield(lua_State* state, const int first, const int count)
	{
		// A yield the engine did not produce: no marker at all, or one with the payload
		// beside it missing. Both are section 9.6.14's misuse rule rather than an error
		// Lua raised, so the pump reports it and discards the coroutine.
		if (count < 1 || lua_islightuserdata(state, first) == 0) return Yield::NotAWait;
		const void* const tag = lua_touserdata(state, first);
		if (tag == static_cast<const void*>(&SecondsTag))
			return count == 2 && lua_isnumber(state, first + 1) ? Yield::Seconds : Yield::NotAWait;
		if (tag == static_cast<const void*>(&FramesTag))
			return count == 2 && lua_isnumber(state, first + 1) ? Yield::Frames : Yield::NotAWait;
		if (tag == static_cast<const void*>(&UntilTag))
			return count == 2 && lua_isfunction(state, first + 1) ? Yield::Until : Yield::NotAWait;
		if (tag == static_cast<const void*>(&FixedTag)) return count == 1 ? Yield::FixedUpdate : Yield::NotAWait;
		return Yield::NotAWait;
	}

	void ScriptCoroutines::ResumeFrame(ScriptEngine& engine, const std::chrono::milliseconds budget)
	{
		lua_State* const state = engine.GetState();
		if (state == nullptr) return;
		ResumeAll(state, engine, false, budget);
	}

	void ScriptCoroutines::ResumeFixedUpdate(ScriptEngine& engine, const std::chrono::milliseconds budget)
	{
		lua_State* const state = engine.GetState();
		if (state == nullptr) return;
		ResumeAll(state, engine, true, budget);
	}

	void ScriptCoroutines::Discard(ScriptInstance& instance)
	{
		for (CoroutineRecord& record : instance.m_Coroutines)
			DiscardRecord(record);
		instance.m_Coroutines.clear();
	}
} // namespace Basalt::Scripting
