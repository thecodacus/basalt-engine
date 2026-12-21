// The `Math` and `Random` modules, docs/design/09-Scripting.md sections 9.6.3
// and 9.6.4.
//
// Two rules run through the whole file. Every argument is checked before it is
// used, and a mistake raises in the `"<Module>.<Function>: <reason>"` form of
// section 9.5.4 -- a `math.clamp` that clamped to a reversed range would be a
// silent wrong answer rather than an error. And nothing here reads the scene:
// both modules are pure numbers, which is why one file holds both.

#include "ScriptMath.h"

#include "Basalt/Core/Assert.h"
#include "ScriptApiBinding.h"
#include "ScriptValueTypes.h"

#include <lauxlib.h>
#include <lua.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// Set by the two Bind functions. Null means the state is not counting: the
		// scratch state parses a class table, it does not run a game (9.5.1).
		const ScriptApiRegistry* g_Registry = nullptr;

		constexpr double Pi = 3.14159265358979323846;
		constexpr double Deg2Rad = Pi / 180.0;
		constexpr double Rad2Deg = 180.0 / Pi;

		// One installed function, in the order section 9.6 lists it. The three
		// fields Register insists on live next to the function rather than in a
		// parallel table, so a binding and its description cannot drift apart.
		struct Function
		{
			std::string_view Name;
			ScriptFunction Callable;
			ScriptApiKind Kind;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// ---- Math ----

		// The numbers of one call, read in order. `count` is a literal at every
		// call site, so the assert is the whole of the bounds check.
		struct Numbers
		{
			static constexpr std::size_t Capacity = 3;

			std::array<double, Capacity> Values{};
			std::size_t Count = 0;

			// Whether every argument arrived as a Lua integer. Section 9.6.3 answers
			// "a number of the same type as the inputs", so `Math.Clamp(5, 0, 10)` has
			// to be the integer 5 and not 5.0: a script that clamps a score and prints
			// it would otherwise watch the score grow a decimal point.
			bool AllIntegers = true;

			[[nodiscard]] double At(std::size_t index) const { return Values[index]; }
		};

		// An integer when every input was an integer, a real number otherwise.
		void PushNumber(lua_State* state, double value, const Numbers& numbers)
		{
			if (numbers.AllIntegers)
				lua_pushinteger(state, static_cast<lua_Integer>(value));
			else
				lua_pushnumber(state, value);
		}

		Numbers ReadNumbers(lua_State* state, std::size_t count, std::string_view function)
		{
			Numbers numbers;
			BS_CORE_ASSERT(count <= Numbers::Capacity, "ReadNumbers: {} does not fit", function);
			numbers.Count = count;
			for (std::size_t argument = 0; argument < count; ++argument)
			{
				const int index = static_cast<int>(argument) + 1;
				if (!lua_isnumber(state, index))
				{
					ScriptRaise(state, "%.*s: argument %d expects a number, got %s", static_cast<int>(function.size()), function.data(),
						static_cast<int>(argument) + 1, ScriptTypeName(state, index).c_str());
				}
				numbers.AllIntegers = numbers.AllIntegers && lua_isinteger(state, index);
				numbers.Values[argument] = lua_tonumber(state, index);
			}
			return numbers;
		}

		int MathClamp(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 3, "Math.Clamp");
			const double value = numbers.At(0);
			const double minimum = numbers.At(1);
			const double maximum = numbers.At(2);
			if (minimum > maximum)
			{
				ScriptRaise(state, "Math.Clamp: min %g is above max %g", minimum, maximum);
			}
			PushNumber(state, std::clamp(value, minimum, maximum), numbers);
			return 1;
		}

		int MathLerp(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 3, "Math.Lerp");
			const double from = numbers.At(0);
			const double to = numbers.At(1);
			PushNumber(state, from + (to - from) * std::clamp(numbers.At(2), 0.0, 1.0), numbers);
			return 1;
		}

		int MathInverseLerp(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 3, "Math.InverseLerp");
			const double from = numbers.At(0);
			const double to = numbers.At(1);
			const double value = numbers.At(2);
			// A to-from of zero has no fraction to report, and NaN would travel
			// into every later calculation of the script rather than stop here.
			if (from == to)
			{
				lua_pushnumber(state, 0.0);
				return 1;
			}
			lua_pushnumber(state, std::clamp((value - from) / (to - from), 0.0, 1.0));
			return 1;
		}

		int MathSmoothStep(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 3, "Math.SmoothStep");
			const double from = numbers.At(0);
			const double to = numbers.At(1);
			const double t = std::clamp(numbers.At(2), 0.0, 1.0);
			PushNumber(state, from + (to - from) * (t * t * (3.0 - 2.0 * t)), numbers);
			return 1;
		}

		int MathSign(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 1, "Math.Sign");
			const double value = numbers.At(0);
			const int sign = value < 0.0 ? -1 : (value > 0.0 ? 1 : 0);
			lua_pushinteger(state, sign);
			return 1;
		}

		int MathRound(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 1, "Math.Round");
			// std::round is half away from zero, which is what the section says;
			// std::nearbyint would give the banker's rounding of the hardware.
			lua_pushinteger(state, static_cast<lua_Integer>(std::round(numbers.At(0))));
			return 1;
		}

		int MathMoveTowards(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 3, "Math.MoveTowards");
			const double current = numbers.At(0);
			const double target = numbers.At(1);
			const double maxDelta = numbers.At(2);
			if (maxDelta < 0.0)
			{
				ScriptRaise(state, "Math.MoveTowards: maxDelta %g is negative", maxDelta);
			}
			const double distance = target - current;
			if (std::fabs(distance) <= maxDelta)
			{
				PushNumber(state, target, numbers);
				return 1;
			}
			PushNumber(state, current + std::copysign(maxDelta, distance), numbers);
			return 1;
		}

		int MathApproximately(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, lua_gettop(state) >= 3 ? 3 : 2, "Math.Approximately");
			const double epsilon = numbers.Count >= 3 ? numbers.At(2) : 1e-5;
			if (epsilon < 0.0)
			{
				ScriptRaise(state, "Math.Approximately: epsilon %g is negative", epsilon);
			}
			lua_pushboolean(state, std::fabs(numbers.At(0) - numbers.At(1)) <= epsilon);
			return 1;
		}

		const Function MathFunctions[] = {
			{ "Clamp",         &MathClamp,         ScriptApiKind::Function, "Math.Clamp(v, min, max) -> number",
             "Restricts `v` to [min, max]. Raises when `min` is above `max`, which has no answer to clamp to.",          "local speed = Math.Clamp(velocity, -maxSpeed, maxSpeed)"                },
			{ "Lerp",          &MathLerp,          ScriptApiKind::Function, "Math.Lerp(a, b, t) -> number",
             "Linear interpolation. `t` is clamped to [0, 1], so the result is never outside the two endpoints.",        "local health = Math.Lerp(maxHealth, minHealth, fraction)"               },
			{ "InverseLerp",   &MathInverseLerp,   ScriptApiKind::Function, "Math.InverseLerp(a, b, v) -> number",
             "Where `v` sits between `a` and `b`, clamped to [0, 1]. Returns 0 when `a` equals `b`.",					"local progress = Math.InverseLerp(0, distance, travelled)"              },
			{ "SmoothStep",    &MathSmoothStep,    ScriptApiKind::Function, "Math.SmoothStep(a, b, t) -> number",
             "Hermite interpolation between `a` and `b`: it starts and ends with zero slope, so a value driven by it eases in and "
				"out. `t` is clamped to [0, 1].",																		"local fade = Math.SmoothStep(0, 1, alpha)"                              },
			{ "Sign",          &MathSign,          ScriptApiKind::Function, "Math.Sign(x) -> integer",
             "-1, 0 or 1: which side of zero `x` is on. NaN is neither side, so it answers 0.",						  "local turn = Math.Sign(target - heading)"                               },
			{ "Round",         &MathRound,         ScriptApiKind::Function, "Math.Round(x) -> integer",
             "Rounds to the nearest integer, halfway cases away from zero -- 2.5 rounds to 3, not to 2.",				"local tiles = Math.Round(width / tileSize)"                             },
			{ "MoveTowards",   &MathMoveTowards,   ScriptApiKind::Function, "Math.MoveTowards(current, target, maxDelta) -> number",
             "Moves `current` up to `maxDelta` towards `target` and never passes it. Raises for a negative `maxDelta`.", "local x = Math.MoveTowards(position.x, goal.x, speed * Time.DeltaTime)" },
			{ "Approximately", &MathApproximately, ScriptApiKind::Function, "Math.Approximately(a, b, [epsilon = 1e-5]) -> boolean",
             "Whether `a` and `b` are within `epsilon` of each other. Raises for a negative `epsilon`. A test comparing two "
				"floating-point results should use this rather than `==`, which asks whether they are the same number.", "if Math.Approximately(angle, 90) then ... end"                          },
		};

		// ---- Random ----

		// One xoshiro256** generator, seeded from the session (section 9.6.4).
		//
		// A file-scope generator and not a per-VM one, for the same reason
		// ScriptEntity.cpp's session pointer is: a binding carries its state in one
		// place rather than in an upvalue of every callable, and one VM is bound at
		// a time. BindScriptRandom reseeds it, so two sessions in sequence do not
		// share a stream -- two live at once would, which no configuration does.
		struct Xoshiro
		{
			std::uint64_t State[4] = { 0, 0, 0, 0 };

			[[nodiscard]] std::uint64_t Next()
			{
				const std::uint64_t result = Rotl(State[1] * 5, 7) * 9;
				const std::uint64_t shifted = State[1] << 17;
				State[2] ^= State[0];
				State[3] ^= State[1];
				State[1] ^= State[2];
				State[0] ^= State[3];
				State[2] ^= shifted;
				State[3] = Rotl(State[3], 45);
				return result;
			}

			// In [0, 1), exactly: 2^64 draws of a 64-bit integer tile the interval
			// without a rounding step to bias it.
			[[nodiscard]] double Unit() { return std::ldexp(static_cast<double>(Next()), -64); }

			// Uniform in [0, limit).
			[[nodiscard]] std::uint64_t Below(std::uint64_t limit)
			{
				if (limit <= 1) return 0;
				return Next() % limit;
			}

			static std::uint64_t Rotl(std::uint64_t value, int bits) { return (value << bits) | (value >> (64 - bits)); }
		};

		Xoshiro g_Random;

		// The clock, for the one session that asked for neither a seed nor a
		// replay.
		[[nodiscard]] std::uint64_t RandomSeedFromClock()
		{
			std::random_device device;
			return (static_cast<std::uint64_t>(device()) << 32) | device();
		}

		// splitmix64, which is what seeds xoshiro: a single 64-bit seed has to
		// reach all four of its words, and the low bits of a small seed would
		// otherwise start every stream in the same corner of the space.
		void SeedGenerator(std::uint64_t seed)
		{
			std::uint64_t state = seed;
			for (std::uint64_t& word : g_Random.State)
			{
				state += 0x9E3779B97F4A7C15ull;
				std::uint64_t mixed = state;
				mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ull;
				mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBull;
				word = mixed ^ (mixed >> 31);
			}
		}

		int RandomSeed(lua_State* state)
		{
			if (!lua_isinteger(state, 1))
			{
				ScriptRaise(state, "Random.Seed: expects an integer, got %s", ScriptTypeName(state, 1).c_str());
			}
			SeedGenerator(static_cast<std::uint64_t>(lua_tointeger(state, 1)));
			return 0;
		}

		int RandomValue(lua_State* state)
		{
			lua_pushnumber(state, g_Random.Unit());
			return 1;
		}

		int RandomRange(lua_State* state)
		{
			const Numbers numbers = ReadNumbers(state, 2, "Random.Range");
			const double minimum = numbers.At(0);
			const double maximum = numbers.At(1);
			if (minimum > maximum)
			{
				ScriptRaise(state, "Random.Range: min %g is above max %g", minimum, maximum);
			}

			// Two integers give an integer in the closed interval, which is what a
			// script indexing an array or rolling a die wants; anything else gives a
			// number in the half-open one, because that is the only interval a float
			// endpoint can mean.
			if (lua_isinteger(state, 1) && lua_isinteger(state, 2))
			{
				const std::int64_t low = lua_tointeger(state, 1);
				const std::int64_t high = lua_tointeger(state, 2);
				const std::uint64_t span = static_cast<std::uint64_t>(high - low) + 1;
				lua_pushinteger(state, low + static_cast<std::int64_t>(g_Random.Below(span)));
				return 1;
			}

			lua_pushnumber(state, minimum + g_Random.Unit() * (maximum - minimum));
			return 1;
		}

		int RandomInsideUnitSphere(lua_State* state)
		{
			// A direction from the spherical coordinates and a radius of cbrt(U):
			// both are uniform, and neither needs the rejection sampling that a
			// cube-then-test would, which is a loop a script cannot see and the
			// watchdog would be counting.
			const double z = 2.0 * g_Random.Unit() - 1.0;
			const double phi = 2.0 * Pi * g_Random.Unit();
			const double ring = std::sqrt(std::max(0.0, 1.0 - z * z));
			const double radius = std::cbrt(g_Random.Unit());
			const std::array<float, 3> point{ static_cast<float>(radius * ring * std::cos(phi)),
				static_cast<float>(radius * ring * std::sin(phi)), static_cast<float>(radius * z) };
			PushScriptValue(state, "Vec3", point);
			return 1;
		}

		int RandomChoice(lua_State* state)
		{
			if (!lua_istable(state, 1))
			{
				ScriptRaise(state, "Random.Choice: expects an array, got %s", ScriptTypeName(state, 1).c_str());
			}
			// A table length is what Lua counts it in, which is unsigned, so it is kept
			// that way rather than narrowed on the way in.
			const lua_Unsigned length = lua_rawlen(state, 1);
			if (length == 0)
			{
				ScriptRaise(state, "Random.Choice: the array is empty");
			}
			// The draw becomes a Lua index through a signed value, which is the width
			// `lua_rawgeti` takes and the width the "+ 1" is arithmetic on.
			const std::int64_t offset = static_cast<std::int64_t>(g_Random.Below(static_cast<std::uint64_t>(length)));
			lua_rawgeti(state, 1, 1 + offset);
			return 1;
		}

		// `math.random`, `math.random` and `math.random(m, n)`: Lua's own three
		// forms, answered from the same generator (section 9.6.4), so a script that
		// used `math.random` before `Random` existed keeps its answers and gains a
		// seed that reaches it.
		int LuaMathRandom(lua_State* state)
		{
			const int arguments = lua_gettop(state);
			if (arguments == 0)
			{
				lua_pushnumber(state, g_Random.Unit());
				return 1;
			}

			const bool upperBoundGiven = arguments >= 2;
			if (!lua_isinteger(state, 1) || (upperBoundGiven && !lua_isinteger(state, 2)))
			{
				ScriptRaise(state, "math.random: expects integers, got %s%s", ScriptTypeName(state, 1).c_str(),
					upperBoundGiven ? ScriptTypeName(state, 2).c_str() : "");
			}

			std::int64_t low = 1;
			std::int64_t high = lua_tointeger(state, 1);
			if (upperBoundGiven)
			{
				low = high;
				high = lua_tointeger(state, 2);
			}
			if (high < low)
			{
				ScriptRaise(state, "math.random: the interval is empty");
			}
			const std::uint64_t span = static_cast<std::uint64_t>(high - low) + 1;
			lua_pushinteger(state, low + static_cast<std::int64_t>(g_Random.Below(span)));
			return 1;
		}

		int LuaMathRandomSeed(lua_State* state)
		{
			if (!lua_isinteger(state, 1))
			{
				ScriptRaise(state, "math.randomseed: expects an integer, got %s", ScriptTypeName(state, 1).c_str());
			}
			SeedGenerator(static_cast<std::uint64_t>(lua_tointeger(state, 1)));
			return 0;
		}

		const Function RandomFunctions[] = {
			{ "Seed",             &RandomSeed,             ScriptApiKind::Function, "Random.Seed(n)",
             "Resets the generator to `n`, which makes every later draw repeatable. Raises for a non-integer.",                                                   "Random.Seed(1234)"                                                     },
			{ "Value",            &RandomValue,            ScriptApiKind::Function, "Random.Value() -> number",                   "One draw, uniform in [0, 1).",
             "if Random.Value() < dropChance then spawn() end"																																											},
			{ "Range",            &RandomRange,            ScriptApiKind::Function, "Random.Range(min, max) -> integer | number",
             "Two integers give an integer in [min, max] inclusive; anything else gives a number in [min, max). Raises when `min` "
				"is above `max`.",																																"local hits = Random.Range(1, 6)\nlocal delay = Random.Range(0.5, 2.0)" },
			{ "InsideUnitSphere", &RandomInsideUnitSphere, ScriptApiKind::Function, "Random.InsideUnitSphere() -> Vec3",
             "A point uniform in the unit ball: uniform in volume, so not concentrated at the centre the way a rejection-free "
				"radius would be.",																															   "local offset = Random.InsideUnitSphere() * spawnRadius"                },
			{ "Choice",           &RandomChoice,           ScriptApiKind::Function, "Random.Choice(array) -> any",
             "An element of a non-empty array table, uniform over it. Raises for anything that is not a table or for an empty "
				"one.",																																		   "local line = Random.Choice(lines)"                                     },
		};

		// The two constants of section 9.6.3, which are numbers rather than
		// functions: a constant is read, not called.
		struct Constant
		{
			std::string_view Name;
			double Value;
			std::string_view Description;
			std::string_view Example;
		};

		const Constant MathConstants[] = {
			{ "Deg2Rad", Deg2Rad, "pi / 180: multiply degrees by it to get radians.", "local radians = angle * Math.Deg2Rad"   },
			{ "Rad2Deg", Rad2Deg, "180 / pi: multiply radians by it to get degrees.", "local degrees = radians * Math.Rad2Deg" },
		};

		// Installs one function on the module table, counted when there is a
		// registry to count against. The module name is a parameter rather than a
		// field of the table because the two tables are described and bound under
		// different names and nothing else tells them apart.
		void Install(lua_State* state, int tableIndex, std::string_view module, const Function& function)
		{
			const std::string key{ function.Name };
			if (g_Registry == nullptr)
			{
				lua_pushcfunction(state, function.Callable);
			}
			else
			{
				const auto id = g_Registry->FindID(module, function.Name, function.Kind);
				ScriptPushFunction(state, function.Callable, id, *g_Registry);
			}
			lua_setfield(state, tableIndex, key.c_str());
		}

		// A constant lives in a side table and a metamethod hands it out, so that
		// reading one counts: 13-Testing.md section 13.6.1 counts a Constant entry
		// like any other, and a plain field on the table could not be. The
		// metamethod is the constants table as its upvalue.
		int MathIndex(lua_State* state)
		{
			const std::string key = luaL_checkstring(state, 2);
			lua_pushvalue(state, lua_upvalueindex(1));
			lua_getfield(state, -1, key.c_str());
			if (lua_isnil(state, -1))
			{
				// A name the module does not have, the way a value type answers one.
				lua_pop(state, 1);
				lua_pushnil(state);
				return 1;
			}
			if (g_Registry != nullptr) g_Registry->Hit(g_Registry->FindID("Math", key, ScriptApiKind::Constant));
			return 1;
		}

		void InstallConstant(lua_State* state, int constantsIndex, const Constant& constant)
		{
			const std::string key{ constant.Name };
			lua_pushnumber(state, constant.Value);
			lua_setfield(state, constantsIndex, key.c_str());
		}
	} // namespace

	void DescribeScriptMath(ScriptApiRegistry& registry)
	{
		for (const Function& function : MathFunctions)
		{
			registry.Register({ .ID = 0,
				.Module = "Math",
				.Name = std::string(function.Name),
				.Kind = function.Kind,
				.Signature = std::string(function.Signature),
				.Description = std::string(function.Description),
				.Example = std::string(function.Example),
				.CallCount = 0 });
		}
		for (const Constant& constant : MathConstants)
		{
			registry.Register({ .ID = 0,
				.Module = "Math",
				.Name = std::string(constant.Name),
				.Kind = ScriptApiKind::Constant,
				.Signature = std::string("Math.") + std::string(constant.Name),
				.Description = std::string(constant.Description),
				.Example = std::string(constant.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptMath(lua_State* state, const ScriptApiRegistry* registry)
	{
		g_Registry = registry;

		// The constants first, in their own table: a metamethod serves them, so the
		// functions stay fields the table answers directly.
		lua_createtable(state, 0, static_cast<int>(std::size(MathConstants)));
		const int constants = lua_absindex(state, -1);
		for (const Constant& constant : MathConstants)
			InstallConstant(state, constants, constant);

		lua_createtable(state, 0, 10);
		// The table's absolute index, not -1: the closures below push first, which
		// moves the table down one.
		const int table = lua_absindex(state, -1);
		for (const Function& function : MathFunctions)
			Install(state, table, "Math", function);

		// A metamethod lives in a metatable, not in the table: a field named
		// `__index` on `Math` would be a field nobody consults.
		if (luaL_newmetatable(state, "Basalt.Math") != 0)
		{
			lua_pushvalue(state, constants);
			lua_pushcclosure(state, &MathIndex, 1);
			lua_setfield(state, -2, "__index");
		}
		lua_getmetatable(state, -1);
		lua_setmetatable(state, -2);
		lua_setglobal(state, "Math");
	}

	void DescribeScriptRandom(ScriptApiRegistry& registry)
	{
		for (const Function& function : RandomFunctions)
		{
			registry.Register({ .ID = 0,
				.Module = "Random",
				.Name = std::string(function.Name),
				.Kind = function.Kind,
				.Signature = std::string(function.Signature),
				.Description = std::string(function.Description),
				.Example = std::string(function.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptRandom(lua_State* state, const ScriptApiRegistry* registry, bool deterministic, std::uint64_t seed)
	{
		g_Registry = registry;
		SeedGenerator(deterministic ? seed : RandomSeedFromClock());

		lua_createtable(state, 0, 5);
		const int table = lua_absindex(state, -1);
		for (const Function& function : RandomFunctions)
			Install(state, table, "Random", function);
		lua_setglobal(state, "Random");

		// math.random and math.randomseed are re-pointed rather than left alone,
		// which is what section 9.6.4 means by "the same generator": one seed then
		// decides every draw the session makes, whichever of the two spellings the
		// script used. They are not API entries -- section 9.6.1 does not list
		// `math`, and the reference would have to name a module the sandbox does not
		// document -- so they go in uncounted, like the metamethods.
		lua_getglobal(state, "math");
		if (lua_istable(state, -1))
		{
			lua_pushcfunction(state, &LuaMathRandom);
			lua_setfield(state, -2, "random");
			lua_pushcfunction(state, &LuaMathRandomSeed);
			lua_setfield(state, -2, "randomseed");
		}
		lua_pop(state, 1);
	}
} // namespace Basalt::Scripting
