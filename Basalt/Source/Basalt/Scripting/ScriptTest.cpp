// The `Test` module, docs/design/09-Scripting.md section 9.6.20: what a script test
// calls, and what it leaves for the runner of section 9.8.2 to read.

#include "ScriptTest.h"

#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptInput.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// Section 9.6.20's one message for a session that is not a test run, and the
		// two caps section 9.7.3 and 9.6.20 put on what a test may describe or ask
		// for. The frame cap is what makes a wait's count castable: the runner counts
		// the frames, so a test that asked for 1e18 of them would never time out.
		constexpr const char* const NotATestRun = "Test API is only available in test runs";
		constexpr int MaxDescribeDepth = 16;
		constexpr std::size_t MaxDescribedKeys = 8;
		constexpr std::size_t MaxScreenshotName = 64;
		constexpr double MaxFrames = 1000000.0;

		// The module's state travels in file-statics, as ScriptCoroutine.cpp's does: a
		// session binds the module when it starts, and a session that is not a test run
		// binds it with no run to write to.
		TestRun* g_Run = nullptr;
		const ScriptApiRegistry* g_Registry = nullptr;

		// The waits' markers. Their addresses are the identity the runner reads back,
		// which is why they are light userdata: nothing in Lua can reach one.
		const char FramesTag = 'F';
		const char SecondsTag = 'S';
		const char UntilTag = 'U';
		const char KeyPressTag = 'K';
		const char ActionPressTag = 'A';
		const char MouseClickTag = 'M';

		// ---- the state of the run ----

		// The run this call writes to, or nothing: a session that is not a test run has
		// no run, and section 9.6.20 wants its message rather than a crash. `ScriptRaise`
		// unwinds the call it is in, so the return below runs only for a caller that has
		// not been given a run to write to.
		TestRun* RequireRun(lua_State* state)
		{
			if (g_Run == nullptr) ScriptRaise(state, NotATestRun);
			return g_Run;
		}

		// Section 9.6.20's rule about where a suspending call may run. A C function that
		// returns from inside a coroutine does not suspend it; only a yield does, and a
		// yield can only suspend a coroutine, which the test's `Run` function is.
		void RequireCoroutine(lua_State* state, std::string_view function)
		{
			if (lua_isyieldable(state) == 0)
				ScriptRaise(
					state, "%.*s: can only be called from the test's Run function", static_cast<int>(function.size()), function.data());
		}

		// ---- arguments ----

		[[nodiscard]] double ReadNumber(lua_State* state, int index, std::string_view function)
		{
			// `lua_isnumber` answers yes for a string that looks like a number, and a test
			// that wrote `Test.WaitSeconds("2")` has made a mistake worth naming.
			if (lua_type(state, index) != LUA_TNUMBER)
			{
				const std::string type = ScriptTypeName(state, index);
				ScriptRaise(state, "%.*s: expects a number, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			return lua_tonumber(state, index);
		}

		// A whole frame count of at least 1, in the range every wait of section 9.6.20
		// accepts. Absent means the default the section names, which the caller supplies.
		[[nodiscard]] std::int64_t ReadFrameCount(lua_State* state, int index, std::string_view function, std::int64_t fallback)
		{
			if (lua_isnoneornil(state, index)) return fallback;
			const double value = ReadNumber(state, index, function);
			if (!(value >= 1.0) || value > MaxFrames || value != std::floor(value))
			{
				ScriptRaise(state, "%.*s: expects a whole number of frames from 1 to %.0f, got %.6g", static_cast<int>(function.size()),
					function.data(), MaxFrames, value);
			}
			return static_cast<std::int64_t>(value);
		}

		// The optional trailing message of an assertion: a string, or nothing at all.
		[[nodiscard]] std::string ReadMessage(lua_State* state, int index, std::string_view function)
		{
			if (lua_isnoneornil(state, index)) return {};
			if (lua_type(state, index) != LUA_TSTRING)
			{
				const std::string type = ScriptTypeName(state, index);
				ScriptRaise(
					state, "%.*s: expects a message string, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			return text != nullptr ? std::string(text, length) : std::string{};
		}

		// The action name of `Test.PressAction` and `Test.SetAction`. The names are the
		// project's (03-CoreSystems.md section 3.6.3) and only a string can be one.
		[[nodiscard]] std::string ReadActionName(lua_State* state, int index, std::string_view function)
		{
			if (lua_type(state, index) != LUA_TSTRING)
			{
				const std::string type = ScriptTypeName(state, index);
				ScriptRaise(
					state, "%.*s: expects an action name, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, index, &length);
			return text != nullptr ? std::string(text, length) : std::string{};
		}

		// ---- results ----

		// Records the failure -- the first one wins, section 9.8.2 step 5 -- and raises, so
		// the rest of the test's function does not run. The runner reads `Status` before it
		// reads the error, which is what makes the raise a way out of the test rather than
		// a second failure. An assertion the script gave no message to is named by the call
		// that made it, so a failure is never a message with nothing in it.
		void Fail(lua_State* state, TestRun& run, std::string_view function, std::string_view message, std::string_view detail)
		{
			std::string text{ message };
			if (!detail.empty())
			{
				if (!text.empty()) text += ": ";
				text += detail;
			}
			if (text.empty()) text = function.data();
			if (run.Status == TestStatus::Running)
			{
				run.Status = TestStatus::Failed;
				run.Message = text;
			}
			ScriptRaise(state, "%s", text.c_str());
		}

		// ---- values ----

		[[nodiscard]] std::string DescribeNumber(double value)
		{
			// `%.10g` keeps a value exact enough to tell two apart and short enough to
			// read: "3", "1.5", "-0.25".
			char buffer[64];
			std::snprintf(buffer, sizeof(buffer), "%.10g", value);
			return std::string(buffer);
		}

		[[nodiscard]] std::string DescribeKey(lua_State* state, int index)
		{
			// `lua_tolstring` grows a numeric key into a string, which would leave the walk
			// describing a table it is not, so a number is read as a number.
			if (lua_type(state, index) == LUA_TSTRING)
			{
				std::size_t length = 0;
				const char* const text = lua_tolstring(state, index, &length);
				return "'" + std::string(text != nullptr ? text : "", length) + "'";
			}
			if (lua_type(state, index) == LUA_TNUMBER) return DescribeNumber(lua_tonumber(state, index));
			return "<" + ScriptTypeName(state, index) + " key>";
		}

		// One value as a test report reads it: the shape section 9.7.3 gives an evaluated
		// value, and short enough to put in a failure message.
		[[nodiscard]] std::string DescribeValue(lua_State* state, int index, int depth)
		{
			switch (lua_type(state, index))
			{
				case LUA_TNIL:
					return "nil";
				case LUA_TBOOLEAN:
					return lua_toboolean(state, index) != 0 ? "true" : "false";
				case LUA_TNUMBER:
					return DescribeNumber(lua_tonumber(state, index));
				case LUA_TSTRING:
				{
					std::size_t length = 0;
					const char* const text = lua_tolstring(state, index, &length);
					return "'" + std::string(text != nullptr ? text : "", length) + "'";
				}
				case LUA_TFUNCTION:
					return "<function>";
				case LUA_TTHREAD:
					return "<thread>";
				case LUA_TUSERDATA:
				{
					std::string name;
					std::vector<float> components;
					if (!ReadScriptValue(state, index, name, components)) return "<userdata>";
					std::string text = name + "(";
					for (std::size_t i = 0; i < components.size(); ++i)
					{
						if (i > 0) text += ", ";
						text += DescribeNumber(static_cast<double>(components[i]));
					}
					return text + ")";
				}
				case LUA_TTABLE:
				{
					if (depth > MaxDescribeDepth) return "<max depth>";
					const int table = lua_absindex(state, index);
					const int base = lua_gettop(state);
					std::string text = "{";
					std::size_t described = 0;
					bool more = false;
					// A `lua_next` walk starts with nil: any other value makes `luaH_next`
					// raise, and outside a protected call that raise ends the process.
					lua_pushnil(state);
					while (lua_next(state, table) != 0)
					{
						// There are more keys than will be described, which is the only way a
						// table earns an ellipsis: a walk that ran out has already popped its
						// key, and asking again would read a stack slot that is not one.
						if (described >= MaxDescribedKeys)
						{
							more = true;
							break;
						}
						if (described > 0) text += ", ";
						text += DescribeKey(state, -2) + " = " + DescribeValue(state, -1, depth + 1);
						++described;
						// The value the walk just produced. The key stays, because the
						// next lua_next overwrites it and a failed one has popped it.
						lua_pop(state, 1);
					}
					// Whatever the walk stopped on, the table is left as it was found.
					lua_settop(state, base);
					return more ? text + ", ...}" : text + "}";
				}
				default:
					return "<value>";
			}
		}

		// How many entries a table has, which is what tells two tables of one shape apart
		// without walking one for every key of the other.
		[[nodiscard]] std::size_t CountEntries(lua_State* state, int index)
		{
			const int table = lua_absindex(state, index);
			const int base = lua_gettop(state);
			std::size_t count = 0;
			lua_pushnil(state);
			while (lua_next(state, table) != 0)
			{
				++count;
				lua_pop(state, 1);
			}
			lua_settop(state, base);
			return count;
		}

		// ---- comparison ----

		// Are two values equal the way section 9.6.20 wants: numbers and value types
		// exactly, tables key by key, and Lua's own `==` for everything else.
		[[nodiscard]] bool ValuesEqual(lua_State* state, int lhs, int rhs, int depth)
		{
			if (depth > MaxDescribeDepth) return lua_compare(state, lhs, rhs, LUA_OPEQ) != 0;

			const int leftType = lua_type(state, lhs);
			if (leftType != lua_type(state, rhs)) return false;

			if (leftType == LUA_TTABLE)
			{
				const int left = lua_absindex(state, lhs);
				const int right = lua_absindex(state, rhs);
				if (CountEntries(state, left) != CountEntries(state, right)) return false;
				const int base = lua_gettop(state);
				bool equal = true;
				lua_pushnil(state);
				// The key stops being a key the moment it is looked up, so every comparison
				// inside the walk works on absolute indices.
				while (equal && lua_next(state, left) != 0)
				{
					const int key = lua_absindex(state, -2);
					const int value = lua_absindex(state, -1);
					lua_pushvalue(state, key);
					lua_gettable(state, right);
					equal = !lua_isnil(state, -1) && ValuesEqual(state, value, lua_absindex(state, -1), depth + 1);
					// Back to the key the walk continues from.
					lua_settop(state, key);
				}
				lua_settop(state, base);
				return equal;
			}

			if (leftType == LUA_TNUMBER) return lua_tonumber(state, lhs) == lua_tonumber(state, rhs);

			std::string leftName;
			std::vector<float> leftComponents;
			std::string rightName;
			std::vector<float> rightComponents;
			if (ReadScriptValue(state, lhs, leftName, leftComponents) && ReadScriptValue(state, rhs, rightName, rightComponents))
			{
				return leftName == rightName && leftComponents == rightComponents;
			}
			return lua_compare(state, lhs, rhs, LUA_OPEQ) != 0;
		}

		// The first difference between two values, as a path a test can act on. Empty when
		// they are equal.
		[[nodiscard]] std::string DescribeDifference(lua_State* state, int lhs, int rhs, int depth)
		{
			if (ValuesEqual(state, lhs, rhs, 0)) return {};

			if (lua_type(state, lhs) != LUA_TTABLE || lua_type(state, rhs) != LUA_TTABLE)
				return "actual " + DescribeValue(state, lhs, 0) + ", expected " + DescribeValue(state, rhs, 0);

			const int left = lua_absindex(state, lhs);
			const int right = lua_absindex(state, rhs);
			if (CountEntries(state, left) != CountEntries(state, right))
				return "the two tables do not have the same keys (actual " + DescribeValue(state, left, 0) + ", expected " +
					DescribeValue(state, right, 0) + ")";

			const int base = lua_gettop(state);
			std::string reason;
			lua_pushnil(state);
			while (reason.empty() && lua_next(state, left) != 0)
			{
				const int key = lua_absindex(state, -2);
				const int value = lua_absindex(state, -1);
				lua_pushvalue(state, key);
				lua_gettable(state, right);
				if (lua_isnil(state, -1))
				{
					reason = "key " + DescribeKey(state, key) + " is missing";
				}
				else
				{
					const std::string inner = DescribeDifference(state, value, lua_absindex(state, -1), depth + 1);
					if (!inner.empty()) reason = "key " + DescribeKey(state, key) + ": " + inner;
				}
				// Back to the key the walk continues from.
				lua_settop(state, key);
			}
			lua_settop(state, base);
			if (reason.empty()) reason = "actual " + DescribeValue(state, left, 0) + ", expected " + DescribeValue(state, right, 0);
			return reason;
		}

		// The largest component distance between two numbers or two value types of the same
		// name, or -1 where the two are not something `Test.AssertNear` can compare: epsilon
		// is a distance, so a difference of kinds is not a small one.
		[[nodiscard]] double DistanceOf(lua_State* state, int lhs, int rhs)
		{
			if (lua_type(state, lhs) == LUA_TNUMBER && lua_type(state, rhs) == LUA_TNUMBER)
				return std::fabs(lua_tonumber(state, lhs) - lua_tonumber(state, rhs));

			std::string leftName;
			std::vector<float> leftComponents;
			std::string rightName;
			std::vector<float> rightComponents;
			if (!ReadScriptValue(state, lhs, leftName, leftComponents) || !ReadScriptValue(state, rhs, rightName, rightComponents))
				return -1.0;
			if (leftName != rightName || leftComponents.size() != rightComponents.size()) return -1.0;

			double worst = 0.0;
			for (std::size_t i = 0; i < leftComponents.size(); ++i)
			{
				const double difference = std::fabs(static_cast<double>(leftComponents[i]) - static_cast<double>(rightComponents[i]));
				worst = std::max(worst, difference);
			}
			return worst;
		}

		// ---- input ----

		// Logical pixels to the framebuffer pixels an injected event carries: the conversion
		// 11-AgentControl.md section 11.3.1 spells out, done where the script's numbers
		// arrive rather than inside the input system.
		[[nodiscard]] InjectedEvent MakeEvent(InjectedEvent::Kind kind, float x, float y)
		{
			const glm::vec2 scale = Input::GetContentScale();
			InjectedEvent event;
			event.Type = kind;
			event.Vector = glm::vec2(x * scale.x, y * scale.y);
			return event;
		}

		// ---- the yields ----

		// Puts a marker and its payload on the thread's stack, then yields. The `return` a
		// waiting call gives back after the yield is what Lua's own `lua_yield` does and for
		// the same reason: only a hook can make `lua_yieldk` return at all.
		void PushMarker(lua_State* state, const char* tag)
		{
			lua_pushlightuserdata(state, const_cast<void*>(static_cast<const void*>(tag)));
		}

		// ---- the sixteen calls ----

		int LuaAssert(lua_State* state)
		{
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			if (lua_toboolean(state, 1) != 0) return 0;
			Fail(state, *run, "Test.Assert", ReadMessage(state, 2, "Test.Assert"), {});
			return 0;
		}

		int LuaAssertEqual(lua_State* state)
		{
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			const std::string message = ReadMessage(state, 3, "Test.AssertEqual");
			if (ValuesEqual(state, 1, 2, 0)) return 0;
			Fail(state, *run, "Test.AssertEqual", message, DescribeDifference(state, 1, 2, 0));
			return 0;
		}

		int LuaAssertNear(lua_State* state)
		{
			const std::string_view function = "Test.AssertNear";
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			const std::string message = ReadMessage(state, 4, function);
			const double epsilon = std::fabs(ReadNumber(state, 3, function));
			const double distance = DistanceOf(state, 1, 2);
			if (distance >= 0.0 && distance <= epsilon) return 0;
			if (distance < 0.0)
			{
				Fail(
					state, *run, function, message, "cannot compare " + DescribeValue(state, 1, 0) + " with " + DescribeValue(state, 2, 0));
			}
			Fail(state, *run, function, message,
				"actual " + DescribeValue(state, 1, 0) + ", expected " + DescribeValue(state, 2, 0) + " (off by " +
					DescribeNumber(distance) + ", epsilon " + DescribeNumber(epsilon) + ")");
			return 0;
		}

		int LuaFail(lua_State* state)
		{
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			Fail(state, *run, "Test.Fail", ReadMessage(state, 1, "Test.Fail"), {});
			return 0;
		}

		int LuaPass(lua_State* state)
		{
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			if (run->Status == TestStatus::Running) run->Status = TestStatus::Passed;
			// Section 9.6.20: the test ends here. The raise is how the rest of the function
			// stops running, and the runner reads `Status` and knows this is a pass.
			ScriptRaise(state, "Test.Pass");
		}

		int LuaLog(lua_State* state)
		{
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			run->Logs.push_back(DescribeValue(state, 1, 0));
			return 0;
		}

		int LuaWaitFrames(lua_State* state)
		{
			const std::string_view function = "Test.WaitFrames";
			if (RequireRun(state) == nullptr) return 0;
			RequireCoroutine(state, function);
			const std::int64_t frames = ReadFrameCount(state, 1, function, 1);
			PushMarker(state, &FramesTag);
			lua_pushnumber(state, static_cast<double>(frames));
			lua_yieldk(state, 2, 0, nullptr);
			return 2;
		}

		int LuaWaitSeconds(lua_State* state)
		{
			const std::string_view function = "Test.WaitSeconds";
			if (RequireRun(state) == nullptr) return 0;
			RequireCoroutine(state, function);
			const double seconds = ReadNumber(state, 1, function);
			if (!std::isfinite(seconds) || seconds < 0.0)
			{
				ScriptRaise(state, "%.*s: expects a number of seconds of at least 0, got %.6g", static_cast<int>(function.size()),
					function.data(), seconds);
			}
			PushMarker(state, &SecondsTag);
			lua_pushnumber(state, seconds);
			lua_yieldk(state, 2, 0, nullptr);
			return 2;
		}

		int LuaWaitUntil(lua_State* state)
		{
			const std::string_view function = "Test.WaitUntil";
			if (RequireRun(state) == nullptr) return 0;
			RequireCoroutine(state, function);
			if (lua_type(state, 1) != LUA_TFUNCTION)
			{
				const std::string type = ScriptTypeName(state, 1);
				ScriptRaise(state, "%.*s: expects a function, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			const std::int64_t timeout = ReadFrameCount(state, 2, function, 600);
			PushMarker(state, &UntilTag);
			lua_pushvalue(state, 1);
			lua_pushnumber(state, static_cast<double>(timeout));
			lua_yieldk(state, 3, 0, nullptr);
			return 3;
		}

		int LuaPressKey(lua_State* state)
		{
			const std::string_view function = "Test.PressKey";
			if (RequireRun(state) == nullptr) return 0;
			RequireCoroutine(state, function);
			const KeyCode key = ReadScriptKey(state, 1, function);
			const std::int64_t frames = ReadFrameCount(state, 2, function, 1);
			PushMarker(state, &KeyPressTag);
			lua_pushinteger(state, static_cast<std::int64_t>(static_cast<std::uint16_t>(key)));
			lua_pushnumber(state, static_cast<double>(frames));
			lua_yieldk(state, 3, 0, nullptr);
			return 3;
		}

		int LuaSetKey(lua_State* state)
		{
			const std::string_view function = "Test.SetKey";
			if (RequireRun(state) == nullptr) return 0;
			const KeyCode key = ReadScriptKey(state, 1, function);
			InjectedEvent event;
			event.Type = lua_toboolean(state, 2) != 0 ? InjectedEvent::Kind::KeyDown : InjectedEvent::Kind::KeyUp;
			event.Key = key;
			Input::Inject(event);
			return 0;
		}

		int LuaPressAction(lua_State* state)
		{
			const std::string_view function = "Test.PressAction";
			if (RequireRun(state) == nullptr) return 0;
			RequireCoroutine(state, function);
			const std::string action = ReadActionName(state, 1, function);
			const std::int64_t frames = ReadFrameCount(state, 2, function, 1);
			PushMarker(state, &ActionPressTag);
			// The name that was validated travels, rather than whatever is at the argument.
			lua_pushlstring(state, action.data(), action.size());
			lua_pushnumber(state, static_cast<double>(frames));
			lua_yieldk(state, 3, 0, nullptr);
			return 3;
		}

		int LuaSetAction(lua_State* state)
		{
			const std::string_view function = "Test.SetAction";
			if (RequireRun(state) == nullptr) return 0;
			const std::string action = ReadActionName(state, 1, function);
			const double value = ReadNumber(state, 2, function);
			if (!std::isfinite(value) || value < -1.0 || value > 1.0)
			{
				ScriptRaise(
					state, "%.*s: expects a value from -1 to 1, got %.6g", static_cast<int>(function.size()), function.data(), value);
			}
			// The input system holds a value in [0, 1] and releases at 0, which is the
			// reading section 9.6.20 gives a value of 0.
			Input::InjectAction(action, static_cast<float>(std::max(0.0, value)), 1);
			return 0;
		}

		int LuaMouseMove(lua_State* state)
		{
			const std::string_view function = "Test.MouseMove";
			if (RequireRun(state) == nullptr) return 0;
			const float x = static_cast<float>(ReadNumber(state, 1, function));
			const float y = static_cast<float>(ReadNumber(state, 2, function));
			// An injected event takes effect at the next BeginFrame, which is the "next
			// frame" section 9.6.20 promises (03-CoreSystems.md section 3.6.5).
			Input::Inject(MakeEvent(InjectedEvent::Kind::MouseMove, x, y));
			return 0;
		}

		int LuaMouseClick(lua_State* state)
		{
			const std::string_view function = "Test.MouseClick";
			if (RequireRun(state) == nullptr) return 0;
			RequireCoroutine(state, function);
			const MouseButton button = ReadScriptMouseButton(state, 1, function);
			const float x = static_cast<float>(ReadNumber(state, 2, function));
			const float y = static_cast<float>(ReadNumber(state, 3, function));
			PushMarker(state, &MouseClickTag);
			lua_pushinteger(state, static_cast<std::int64_t>(static_cast<std::uint8_t>(button)));
			lua_pushnumber(state, static_cast<double>(x));
			lua_pushnumber(state, static_cast<double>(y));
			lua_yieldk(state, 4, 0, nullptr);
			return 4;
		}

		int LuaScreenshot(lua_State* state)
		{
			const std::string_view function = "Test.Screenshot";
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;
			if (lua_type(state, 1) != LUA_TSTRING)
			{
				const std::string type = ScriptTypeName(state, 1);
				ScriptRaise(state, "%.*s: expects a name, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			std::size_t length = 0;
			const char* const text = lua_tolstring(state, 1, &length);
			const std::string_view name(text != nullptr ? text : "", length);
			bool allowed = !name.empty() && name.size() <= MaxScreenshotName;
			for (const char character : name)
			{
				allowed = allowed &&
					((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
						(character >= '0' && character <= '9') || character == '-' || character == '_');
			}
			if (!allowed)
			{
				ScriptRaise(state, "%.*s: expects a name of 1-64 letters, digits, '-' or '_', got '%.*s'",
					static_cast<int>(function.size()), function.data(), static_cast<int>(name.size()), name.data());
			}
			// Captured at the end of this frame into the run's results directory: the runner
			// drains this list every frame (section 9.6.20).
			run->Screenshots.emplace_back(name);
			return 0;
		}

		int LuaExpectLogError(lua_State* state)
		{
			const std::string_view function = "Test.ExpectLogError";
			TestRun* const run = RequireRun(state);
			if (run == nullptr) return 0;

			if (lua_type(state, 1) != LUA_TSTRING)
			{
				const std::string type = ScriptTypeName(state, 1);
				ScriptRaise(state, "%.*s: expects a tag, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			if (lua_type(state, 2) != LUA_TSTRING)
			{
				const std::string type = ScriptTypeName(state, 2);
				ScriptRaise(
					state, "%.*s: expects a message pattern, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
			}
			std::size_t length = 0;
			const char* const tagText = lua_tolstring(state, 1, &length);
			const std::string tag(tagText != nullptr ? tagText : "", length);
			const char* const patternText = lua_tolstring(state, 2, &length);
			const std::string pattern(patternText != nullptr ? patternText : "", length);

			std::int64_t count = 1;
			if (lua_gettop(state) >= 3)
			{
				if (lua_type(state, 3) != LUA_TNUMBER)
				{
					const std::string type = ScriptTypeName(state, 3);
					ScriptRaise(state, "%.*s: expects a count, got %s", static_cast<int>(function.size()), function.data(), type.c_str());
				}
				count = static_cast<std::int64_t>(lua_tointeger(state, 3));
				if (count < 0)
					ScriptRaise(state, "%.*s: expects a count of at least 0, got %lld", static_cast<int>(function.size()), function.data(),
						static_cast<long long>(count));
			}

			// The same combined pattern the C++ harness pushes (13-Testing.md section
			// 13.2.1), so an error the engine's counter would have called unexpected is
			// not counted twice over: once here and once as a script error.
			const std::string combined = tag == "*" ? std::string{ ".*: " } + pattern : tag + ": " + pattern;
			std::regex regex;
			try
			{
				regex.assign(combined, std::regex::ECMAScript);
			}
			catch (const std::regex_error&)
			{
				ScriptRaise(
					state, "%.*s: '%s' is not a valid pattern", static_cast<int>(function.size()), function.data(), pattern.c_str());
				return 0;
			}

			Log::PushExpectedError(combined);
			run->ExpectedErrors.push_back(ExpectedLogError{ .Pattern = combined, .Regex = std::move(regex), .Count = count });
			return 0;
		}

		// Installs one entry, counted when there is a registry to count against and plainly
		// when there is not, as ScriptCoroutine.cpp does.
		void SetFunction(lua_State* state, int tableIndex, std::string_view name, ScriptFunction function)
		{
			if (g_Registry != nullptr)
			{
				ScriptSetFunction(
					state, tableIndex, name, function, g_Registry->FindID("Test", name, ScriptApiKind::Function), *g_Registry);
				return;
			}
			lua_pushcfunction(state, function);
			lua_setfield(state, tableIndex, name.data());
		}
	} // namespace

	void DescribeScriptTest(ScriptApiRegistry& registry)
	{
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "Assert",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.Assert(condition, [message])",
			.Description =
				"Fails the test when `condition` is nil or false, with `message` or with the name of the assertion. The first failure of "
				"a test is the one that is reported.",
			.Example = "Test.Assert(enemy.Health > 0, \"the enemy survived\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "AssertEqual",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.AssertEqual(actual, expected, [message])",
			.Description =
				"Fails the test when `actual` and `expected` are not equal: exactly for numbers and value types, key by key for tables to "
				"a depth of 16. The failure names the first key that differs.",
			.Example = "Test.AssertEqual(board.LinesCleared, 1)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "AssertNear",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.AssertNear(actual, expected, epsilon, [message])",
			.Description =
				"Fails the test when two numbers, or two value types of the same name, are further apart than `epsilon` in every "
				"component. Anything else cannot be compared and fails.",
			.Example = "Test.AssertNear(entity.Transform.Translation.y, 0.0, 1e-4)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "ExpectLogError",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.ExpectLogError(tag, messagePattern, [count = 1])",
			.Description =
				"Declares that exactly `count` `Error`/`Critical` records whose tag is `tag` -- or any tag, when it is the single "
				"asterisk -- and whose "
				"message matches the ECMAScript pattern `messagePattern` will be logged by this test. Section 9.8.2 step 5 fails a case on "
				"an error record it did not expect, so a case that means to log one declares it first. Must be called before the records "
				"are logged; the test fails when a declaration saw fewer records than its count.",
			.Example = "Test.ExpectLogError(\"Script\", \"save file is corrupt\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "Fail",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.Fail(message)",
			.Description = "Fails the test immediately with `message`, ending its function where it stands.",
			.Example = "Test.Fail(\"no route to the goal\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "Pass",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.Pass()",
			.Description = "Ends the test as passed immediately, whatever has run so far.",
			.Example = "Test.Pass()",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "Log",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.Log(message)",
			.Description = "Adds a line to the test's entry in the report, describing `message` the way a value is described.",
			.Example = "Test.Log(\"ready\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "WaitFrames",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.WaitFrames(n)",
			.Description = "Holds the test for `n` frames, at least 1. Only inside the test's `Run` function.",
			.Example = "Test.WaitFrames(2)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "WaitSeconds",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.WaitSeconds(s)",
			.Description =
				"Holds the test for `s` simulated seconds, so `Time.TimeScale` changes what that takes. Only inside the test's `Run` "
				"function.",
			.Example = "Test.WaitSeconds(0.5)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "WaitUntil",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.WaitUntil(predicate, [timeoutFrames = 600])",
			.Description =
				"Holds the test until `predicate()` returns something truthy, and fails the test when `timeoutFrames` frames have gone "
				"without it. Only inside the test's `Run` function.",
			.Example = "Test.WaitUntil(function() return board.Score > 0 end, 300)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "PressKey",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.PressKey(key, [frames = 1])",
			.Description =
				"Holds `key` down for `frames` frames from the next frame, releases it, and returns one frame after the release, so "
				"`Input.IsKeyReleased` was observable. Only inside the test's `Run` function.",
			.Example = "Test.PressKey(Key.Space)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "SetKey",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.SetKey(key, down)",
			.Description = "Holds `key` down, or releases it, until changed, without advancing frames.",
			.Example = "Test.SetKey(Key.W, true)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "PressAction",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.PressAction(action, [frames = 1])",
			.Description =
				"As `Test.PressKey`, for an action of the project's input map held at value 1. Only inside the test's `Run` function.",
			.Example = "Test.PressAction(\"HardDrop\")",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "SetAction",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.SetAction(action, value)",
			.Description = "Holds an action at `value` in [-1, 1] without advancing frames; 0 releases it.",
			.Example = "Test.SetAction(\"Move\", -1.0)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "MouseMove",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.MouseMove(x, y)",
			.Description = "Moves the mouse to `x, y` in logical pixels, effective at the next frame, without advancing frames.",
			.Example = "Test.MouseMove(640, 360)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "MouseClick",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.MouseClick(button, x, y)",
			.Description =
				"Moves to `x, y` in logical pixels, presses `button` for one frame and releases it, returning two frames after the move. "
				"Only inside the test's `Run` function.",
			.Example = "Test.MouseClick(Mouse.Left, 100, 100)",
			.CallCount = 0 });
		registry.Register({ .ID = 0,
			.Module = "Test",
			.Name = "Screenshot",
			.Kind = ScriptApiKind::Function,
			.Signature = "Test.Screenshot(name)",
			.Description =
				"Captures the game camera at the end of this frame into the test's results directory as `<name>.png`. `name` is 1-64 "
				"letters, digits, '-' or '_'.",
			.Example = "Test.Screenshot(\"after_clear\")",
			.CallCount = 0 });
	}

	TestYield ClassifyTestYield(lua_State* state, const int first, const int count)
	{
		TestYield yield;
		// A yield the engine did not produce: no marker at all, or one with its payload
		// missing or of the wrong kind. None of those is a wait, so the runner treats it as
		// the bare `coroutine.yield` it is.
		if (count < 1 || lua_islightuserdata(state, first) == 0) return yield;
		const void* const tag = lua_touserdata(state, first);
		if (tag == static_cast<const void*>(&FramesTag))
		{
			if (count == 2 && lua_type(state, first + 1) == LUA_TNUMBER)
			{
				yield.Kind = TestWait::Frames;
				yield.Frames = static_cast<std::int64_t>(lua_tonumber(state, first + 1));
			}
			return yield;
		}
		if (tag == static_cast<const void*>(&SecondsTag))
		{
			if (count == 2 && lua_type(state, first + 1) == LUA_TNUMBER)
			{
				yield.Kind = TestWait::Seconds;
				yield.Seconds = lua_tonumber(state, first + 1);
			}
			return yield;
		}
		if (tag == static_cast<const void*>(&UntilTag))
		{
			if (count == 3 && lua_type(state, first + 1) == LUA_TFUNCTION && lua_type(state, first + 2) == LUA_TNUMBER)
			{
				yield.Kind = TestWait::Until;
				yield.TimeoutFrames = static_cast<std::int64_t>(lua_tonumber(state, first + 2));
			}
			return yield;
		}
		if (tag == static_cast<const void*>(&KeyPressTag))
		{
			if (count == 3 && lua_type(state, first + 1) == LUA_TNUMBER && lua_type(state, first + 2) == LUA_TNUMBER)
			{
				yield.Kind = TestWait::KeyPress;
				yield.Key = static_cast<KeyCode>(static_cast<std::uint16_t>(lua_tointeger(state, first + 1)));
				yield.Frames = static_cast<std::int64_t>(lua_tonumber(state, first + 2));
			}
			return yield;
		}
		if (tag == static_cast<const void*>(&ActionPressTag))
		{
			if (count == 3 && lua_type(state, first + 1) == LUA_TSTRING && lua_type(state, first + 2) == LUA_TNUMBER)
			{
				std::size_t length = 0;
				const char* const text = lua_tolstring(state, first + 1, &length);
				yield.Kind = TestWait::ActionPress;
				yield.Action.assign(text != nullptr ? text : "", length);
				yield.Frames = static_cast<std::int64_t>(lua_tonumber(state, first + 2));
			}
			return yield;
		}
		if (tag == static_cast<const void*>(&MouseClickTag))
		{
			if (count == 4 && lua_type(state, first + 1) == LUA_TNUMBER && lua_type(state, first + 2) == LUA_TNUMBER &&
				lua_type(state, first + 3) == LUA_TNUMBER)
			{
				yield.Kind = TestWait::MouseClick;
				yield.Button = static_cast<MouseButton>(static_cast<std::uint8_t>(lua_tointeger(state, first + 1)));
				yield.X = static_cast<float>(lua_tonumber(state, first + 2));
				yield.Y = static_cast<float>(lua_tonumber(state, first + 3));
			}
		}
		return yield;
	}

	void BindScriptTest(lua_State* state, ScriptApiRegistry* registry, TestRun* run)
	{
		g_Run = run;
		g_Registry = registry;

		lua_createtable(state, 0, 17);
		const int table = lua_absindex(state, -1);
		SetFunction(state, table, "Assert", &LuaAssert);
		SetFunction(state, table, "AssertEqual", &LuaAssertEqual);
		SetFunction(state, table, "AssertNear", &LuaAssertNear);
		SetFunction(state, table, "ExpectLogError", &LuaExpectLogError);
		SetFunction(state, table, "Fail", &LuaFail);
		SetFunction(state, table, "Pass", &LuaPass);
		SetFunction(state, table, "Log", &LuaLog);
		SetFunction(state, table, "WaitFrames", &LuaWaitFrames);
		SetFunction(state, table, "WaitSeconds", &LuaWaitSeconds);
		SetFunction(state, table, "WaitUntil", &LuaWaitUntil);
		SetFunction(state, table, "PressKey", &LuaPressKey);
		SetFunction(state, table, "SetKey", &LuaSetKey);
		SetFunction(state, table, "PressAction", &LuaPressAction);
		SetFunction(state, table, "SetAction", &LuaSetAction);
		SetFunction(state, table, "MouseMove", &LuaMouseMove);
		SetFunction(state, table, "MouseClick", &LuaMouseClick);
		SetFunction(state, table, "Screenshot", &LuaScreenshot);
		lua_setglobal(state, "Test");
	}
} // namespace Basalt::Scripting
