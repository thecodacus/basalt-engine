// The `Math`, `Random` and `Log` modules, docs/design/09-Scripting.md sections
// 9.6.3 to 9.6.5.
//
// Two of the three are about numbers a test can check exactly, and the third is
// about what reaches the log -- the message's spelling and, more importantly, the
// chunk and line it is attributed to, because that is the whole reason the module
// exists rather than a call to the engine's own macros.
//
// Every case runs through a real session VM: `Random` is seeded by the session,
// and only a session counts the calls.

#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace
{
	using Basalt::Scripting::ScriptEngine;

	// Evaluates `source` and answers with what it returned, or with "<raised> "
	// and the error when it raised. Every case below compares one string, because
	// a chunk that returns a table or nothing is a confusing thing to have
	// printed.
	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return std::string("<raised> ") + result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	// The records the log took since `from`, oldest first, as
	// "level|tag|message|line". `Log::Query` is the same read the console and the
	// RPC layer use, so this asserts what an agent sees rather than what the
	// binding happened to store.
	// The names in `names` whose entry in `module` was not counted exactly once,
	// joined into one line. Empty when every one of them was.
	std::string Uncounted(ScriptEngine& engine, std::string_view module, const std::vector<const char*>& names)
	{
		Basalt::Scripting::ScriptApiRegistry& api = engine.GetApiRegistry();
		std::string offenders;
		for (const char* name : names)
		{
			const auto id = api.FindID(module, name, Basalt::Scripting::ScriptApiKind::Function);
			const std::uint64_t count = api.GetEntries()[id].CallCount;
			if (count == 1) continue;
			offenders.append(name).append(" was counted ").append(std::to_string(count)).append(" times; ");
		}
		return offenders;
	}

	std::vector<std::string> LogLines(const Basalt::Testing::TestEnvironment& env, std::uint64_t from)
	{
		std::vector<std::string> lines;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Trace))
		{
			if (record.Sequence <= from) continue;
			lines.push_back(std::string(Basalt::LogLevelToString(record.Level)) + "|" + record.Tag + "|" + record.Message + "|" +
				std::to_string(record.Line));
		}
		return lines;
	}

} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: math and random")
	{
		Basalt::Testing::TestEnvironment env;
		ScriptEngine engine;
		// A seeded session, so the draws below are the same on every run and on every
		// machine: section 9.6.4 exists so that a replay and a test run agree.
		Basalt::Scripting::ScriptSessionSettings seeded;
		seeded.Deterministic = true;
		seeded.Seed = 20250101;
		REQUIRE_MESSAGE(engine.BeginSession(seeded).IsOk(), "the session starts");

		// The message a call raised, with the chunk position `pcall` puts in front of
		// it stripped: comparing "@=eval:12: ..." would be comparing the parser
		// rather than the binding.
		const auto raised = [&engine](const char* body)
		{
			const std::string source = std::string("local ok, err = pcall(function() ") + body +
				" end)\nreturn ok and \"<no raise>\" or tostring(err):gsub(\"^.*:%d+: \", \"\")";
			return Run(engine, source.c_str());
		};

		SUBCASE("Math clamps, interpolates and rounds")
		{
			CHECK(Run(engine, "return tostring(Math.Clamp(5, 0, 10))") == "5");
			CHECK(Run(engine, "return tostring(Math.Clamp(-1, 0, 10))") == "0");
			CHECK(Run(engine, "return tostring(Math.Clamp(20, 0, 10))") == "10");

			// A number of the same type as the inputs, so an integer in is an integer
			// out and a real one in is a real one out.
			CHECK(Run(engine, "return tostring(Math.Lerp(0, 10, 0.5))") == "5.0");
			// t is clamped, so an out-of-range fraction gives an endpoint rather than a
			// value past it.
			CHECK(Run(engine, "return tostring(Math.Lerp(0, 10, 4))") == "10");
			CHECK(Run(engine, "return tostring(Math.Lerp(0, 10, -1))") == "0");

			// A fraction is always a fraction, whatever the endpoints were.
			CHECK(Run(engine, "return tostring(Math.InverseLerp(0, 10, 5))") == "0.5");
			CHECK(Run(engine, "return tostring(Math.InverseLerp(0, 10, 20))") == "1.0");
			// A to-from of zero has no fraction; NaN would travel into every later
			// calculation of the script.
			CHECK(Run(engine, "return tostring(Math.InverseLerp(3, 3, 7))") == "0.0");

			CHECK(Run(engine, "return tostring(Math.SmoothStep(0, 10, 0))") == "0");
			CHECK(Run(engine, "return tostring(Math.SmoothStep(0, 10, 1))") == "10");
			// The midpoint of a symmetric Hermite is the midpoint; the endpoints and the
			// zero slope at them are what make it worth the extra multiply.
			CHECK(Run(engine, "return tostring(Math.SmoothStep(0, 10, 0.5))") == "5.0");
			CHECK(Run(engine, "return tostring(Math.SmoothStep(0, 10, 3))") == "10");
		}

		SUBCASE("Math signs, rounds and moves")
		{
			CHECK(Run(engine, "return tostring(Math.Sign(-3))") == "-1");
			CHECK(Run(engine, "return tostring(Math.Sign(0))") == "0");
			CHECK(Run(engine, "return tostring(Math.Sign(3))") == "1");
			// An integer answer, not 1.0: `math.type` is what tells the two apart.
			CHECK(Run(engine, "return math.type(Math.Sign(3))") == "integer");
			CHECK(Run(engine, "return math.type(Math.Round(2.5))") == "integer");

			// Half away from zero, which is what the section says. Banker's rounding
			// would answer 2 here.
			CHECK(Run(engine, "return tostring(Math.Round(2.5))") == "3");
			CHECK(Run(engine, "return tostring(Math.Round(-2.5))") == "-3");
			CHECK(Run(engine, "return tostring(Math.Round(2.4))") == "2");

			CHECK(Run(engine, "return tostring(Math.MoveTowards(0, 10, 3))") == "3");
			// Never passes the target.
			CHECK(Run(engine, "return tostring(Math.MoveTowards(0, 10, 20))") == "10");
			CHECK(Run(engine, "return tostring(Math.MoveTowards(0, -10, 3))") == "-3");
			CHECK(Run(engine, "return tostring(Math.MoveTowards(5, 5, 3))") == "5");
		}

		SUBCASE("Math compares and converts")
		{
			CHECK(Run(engine, "return tostring(Math.Approximately(1, 1 + 1e-12))") == "true");
			CHECK(Run(engine, "return tostring(Math.Approximately(1, 2))") == "false");
			CHECK(Run(engine, "return tostring(Math.Approximately(1, 1.5, 1))") == "true");

			// The two constants are the pair of section 9.6.3, and they invert each
			// other -- which is the only check that pins both spellings down without
			// depending on how the CRT prints fifteen digits.
			CHECK(Run(engine, "return tostring(math.abs(Math.Deg2Rad - math.pi / 180) < 1e-15)") == "true");
			CHECK(Run(engine, "return tostring(math.abs(Math.Rad2Deg - 180 / math.pi) < 1e-12)") == "true");
			CHECK(Run(engine, "return tostring(math.abs(Math.Deg2Rad * Math.Rad2Deg - 1) < 1e-15)") == "true");
			CHECK(Run(engine, "return tostring(Math.Round(90 * Math.Deg2Rad * Math.Rad2Deg))") == "90");
		}

		SUBCASE("a wrong argument raises in the documented form")
		{
			CHECK(raised("Math.Clamp(\"a\", 0, 1)") == "Math.Clamp: argument 1 expects a number, got string");
			CHECK(raised("Math.Lerp(0, 10)") == "Math.Lerp: argument 3 expects a number, got no value");
			CHECK(raised("Math.Clamp(5, 10, 0)") == "Math.Clamp: min 10 is above max 0");
			CHECK(raised("Math.MoveTowards(0, 1, -1)") == "Math.MoveTowards: maxDelta -1 is negative");
			CHECK(raised("Math.Approximately(1, 2, -1)") == "Math.Approximately: epsilon -1 is negative");
		}

		SUBCASE("Random repeats a seed and stays inside its range")
		{
			// The same seed gives the same stream, which is what makes a replay a
			// replay.
			CHECK(Run(engine, "Random.Seed(7)\nreturn tostring(Random.Value())") ==
				Run(engine, "Random.Seed(7)\nreturn tostring(Random.Value())"));
			CHECK(Run(engine,
					  "Random.Seed(7)\nlocal a = Random.Value()\nlocal b = Random.Value()\nreturn tostring(a) .. \",\" .. tostring(b)") ==
				Run(engine,
					"Random.Seed(7)\nlocal a = Random.Value()\nlocal b = Random.Value()\nreturn tostring(a) .. \",\" .. tostring(b)"));

			// A session that seeds itself and a session that was seeded the same way
			// agree, which is what makes a seed a seed rather than a token. The other
			// engine draws first: there is one generator, and reading it after the
			// reseed below would compare a draw with the one after it.
			ScriptEngine again;
			REQUIRE_MESSAGE(again.BeginSession(seeded).IsOk(), "the second session starts");
			const std::string seededFirst = Run(again, "return tostring(Random.Value())");
			CHECK(Run(engine, "Random.Seed(20250101)\nreturn tostring(Random.Value())") == seededFirst);

			// Every draw is in [0, 1), and enough of them that a generator stuck at a
			// constant would show.
			CHECK(
				Run(engine,
					"local low, high = 1, 0\nfor i = 1, 2000 do\n"
					"local v = Random.Value()\nlow = math.min(low, v)\nhigh = math.max(high, v)\nend\n"
					"return tostring(low >= 0) .. \",\" .. tostring(high < 1) .. \",\" .. tostring(high - low > 0.9)") == "true,true,true");

			CHECK(Run(engine, "return tostring(Random.Range(5, 1))") == "<raised> Random.Range: min 5 is above max 1");
		}

		SUBCASE("Random.Range gives an integer for two integers")
		{
			CHECK(Run(engine, "return math.type(Random.Range(1, 6))") == "integer");
			// Both endpoints are reachable: a die has to be able to show a six.
			CHECK(Run(engine,
					  "Random.Seed(11)\nlocal low, high, integral = 99, 0, true\n"
					  "for i = 1, 4000 do\nlocal v = Random.Range(1, 6)\nlow = math.min(low, v)\nhigh = math.max(high, v)\n"
					  "integral = integral and math.type(v) == \"integer\"\nend\n"
					  "return tostring(low) .. \",\" .. tostring(high) .. \",\" .. tostring(integral)") == "1,6,true");
			// Anything else is a number in the half-open interval.
			CHECK(Run(engine, "return math.type(Random.Range(1.5, 6))") == "float");
			CHECK(Run(engine,
					  "local ok = true\nfor i = 1, 2000 do\nlocal v = Random.Range(0.0, 1.0)\nok = ok and v >= 0 and v < 1\nend\n"
					  "return tostring(ok)") == "true");
		}

		SUBCASE("Random fills the ball and picks from an array")
		{
			// Uniform in volume: a rejection-free radius would put every draw within
			// half of the surface, and a cube-then-test would be a loop a script
			// cannot see.
			CHECK(Run(engine,
					  "Random.Seed(3)\nlocal inside, spread, unit = true, 0, true\n"
					  "for i = 1, 2000 do\nlocal p = Random.InsideUnitSphere()\n"
					  "inside = inside and p:Length() <= 1\nspread = math.max(spread, p:Length())\n"
					  "unit = unit and math.type(p.x) == \"float\"\nend\n"
					  "return tostring(inside) .. \",\" .. tostring(spread > 0.9) .. \",\" .. tostring(unit)") == "true,true,true");

			CHECK(Run(engine,
					  "Random.Seed(5)\nlocal seen = {}\nfor i = 1, 200 do\nlocal v = Random.Choice({ 10, 20, 30 })\nseen[v] = true\nend\n"
					  "return tostring(seen[10] and seen[20] and seen[30])") == "true");
			CHECK(raised("Random.Choice({})") == "Random.Choice: the array is empty");
			CHECK(raised("Random.Choice(\"abc\")") == "Random.Choice: expects an array, got string");
			CHECK(raised("Random.Seed(1.5)") == "Random.Seed: expects an integer, got number");
		}

		SUBCASE("math.random draws from the same generator")
		{
			// Section 9.6.4: one seed decides every draw the session makes, whichever
			// of the two spellings the script used.
			CHECK(Run(engine,
					  "Random.Seed(9)\nlocal a = math.random(1, 1000000)\nRandom.Seed(9)\nlocal b = Random.Range(1, 1000000)\n"
					  "return tostring(a == b)") == "true");
			CHECK(Run(engine,
					  "Random.Seed(4)\nlocal a = { math.random(), math.random() }\nRandom.Seed(4)\n"
					  "local b = { Random.Value(), Random.Value() }\nreturn tostring(a[1] == b[1] and a[2] == b[2])") == "true");
			CHECK(Run(engine, "math.randomseed(2)\nreturn math.type(math.random(10))") == "integer");
			CHECK(Run(engine, "return tostring(math.random(0))") == "<raised> math.random: the interval is empty");
			CHECK(raised("math.random(1.5)") == "math.random: expects integers, got number");
		}

		SUBCASE("every entry counted")
		{
			Basalt::Scripting::ScriptApiRegistry& api = engine.GetApiRegistry();
			const bool coverageWasOn = api.IsCoverageEnabled();
			api.SetCoverageEnabled(true);

			// One line per entry, so the counts below are each exactly one and a
			// binding that counted twice -- or none -- is visible.
			CHECK(Run(engine,
					  "Math.Clamp(1, 0, 2)\nMath.Lerp(0, 1, 0)\nMath.InverseLerp(0, 1, 0)\nMath.SmoothStep(0, 1, 0)\n"
					  "Math.Sign(1)\nMath.Round(1)\nMath.MoveTowards(0, 1, 1)\nMath.Approximately(1, 1)\n"
					  "Random.Seed(1)\nRandom.Value()\nRandom.Range(1, 2)\nRandom.InsideUnitSphere()\nRandom.Choice({ 1 })\n"
					  "return \"ok\"") == "ok");

			// Exactly one, not merely non-zero: an entry counted twice would mean the
			// binding is installed under two names, and one counted nothing would mean
			// it is not installed at all. The answer is the text of the offenders,
			// because a CHECK on a bool would only say that something is wrong.
			const std::vector<const char*> mathNames{ "Clamp", "Lerp", "InverseLerp", "SmoothStep", "Sign", "Round", "MoveTowards",
				"Approximately" };
			const std::vector<const char*> randomNames{ "Seed", "Value", "Range", "InsideUnitSphere", "Choice" };
			CHECK_MESSAGE(Uncounted(engine, "Math", mathNames) == std::string(), "every Math entry counted exactly once");
			CHECK_MESSAGE(Uncounted(engine, "Random", randomNames) == std::string(), "every Random entry counted exactly once");
			api.SetCoverageEnabled(coverageWasOn);
		}
	}

	TEST_CASE("Scripting: log")
	{
		Basalt::Testing::TestEnvironment env;
		ScriptEngine engine;
		REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");

		const auto raised = [&engine](const char* body)
		{
			const std::string source = std::string("local ok, err = pcall(function() ") + body +
				" end)\nreturn ok and \"<no raise>\" or tostring(err):gsub(\"^.*:%d+: \", \"\")";
			return Run(engine, source.c_str());
		};

		SUBCASE("the message is the format string or its expansion")
		{
			const std::uint64_t cursor = Basalt::Log::GetLatestSequence();

			// With no extra arguments the string is logged as it is, so a message
			// with a percent sign in it is not a format error.
			CHECK(Run(engine, "Log.Info(\"100% done\")\nreturn \"ok\"") == "ok");
			// With extra arguments it is `string.format` of it.
			CHECK(Run(engine, "Log.Info(\"count %d of %s\", 3, \"five\")\nreturn \"ok\"") == "ok");

			const std::vector<std::string> lines = LogLines(env, cursor);
			REQUIRE_MESSAGE(lines.size() == 2, "one record per call");
			CHECK_MESSAGE(lines[0] == "Info|Script|100% done|1", "the message is the string itself");
			// Each chunk starts at its own line 1, so the second record is line 1 of
			// the second chunk.
			CHECK_MESSAGE(lines[1] == "Info|Script|count 3 of five|1", "the message is the expansion");
		}

		SUBCASE("the record says where in the script it came from")
		{
			const std::uint64_t cursor = Basalt::Log::GetLatestSequence();
			CHECK(Run(engine, "local unused = 1\nlocal unused2 = 2\nLog.Warn(\"slow frame\")\nreturn \"ok\"") == "ok");

			const std::vector<std::string> lines = LogLines(env, cursor);
			REQUIRE_MESSAGE(lines.size() == 1, "one record");
			// The line of the call rather than of the chunk, which is what makes the
			// record point at a line of the game's source.
			CHECK_MESSAGE(lines[0] == "Warn|Script|slow frame|3", "the line is the caller's");
		}

		SUBCASE("the four levels are the four levels")
		{
			env.ExpectLogError("Script", "cannot load", 1);
			const std::uint64_t cursor = Basalt::Log::GetLatestSequence();
			CHECK(Run(engine,
					  "Log.Trace(\"t\")\nLog.Info(\"i\")\nLog.Warn(\"w\")\nLog.Error(\"cannot load %s\", \"save.dat\")\nreturn \"ok\"") ==
				"ok");

			const std::vector<std::string> lines = LogLines(env, cursor);
			REQUIRE_MESSAGE(lines.size() == 4, "one record per call");
			CHECK_MESSAGE(lines[0] == "Trace|Script|t|1", "trace");
			CHECK_MESSAGE(lines[1] == "Info|Script|i|2", "info");
			CHECK_MESSAGE(lines[2] == "Warn|Script|w|3", "warn");
			// An Error is formatted too, and it is the level a test run counts.
			CHECK_MESSAGE(lines[3] == "Error|Script|cannot load save.dat|4", "error");
		}

		SUBCASE("print is the info level of the joined values")
		{
			const std::uint64_t cursor = Basalt::Log::GetLatestSequence();
			CHECK(Run(engine, "print(\"a\", 1, true, nil)\nreturn \"ok\"") == "ok");

			const std::vector<std::string> lines = LogLines(env, cursor);
			REQUIRE_MESSAGE(lines.size() == 1, "one record");
			// Tab-joined `tostring` values, which is what section 9.6.5 says `print`
			// is -- so a table prints as a table and nil prints as nil.
			CHECK_MESSAGE(lines[0] == "Info|Script|a\t1\ttrue\tnil|1", "the values are tab-joined");
		}

		SUBCASE("a format error raises rather than logging half a line")
		{
			const std::uint64_t cursor = Basalt::Log::GetLatestSequence();
			CHECK(raised("Log.Info(\"%d\", \"x\")") == "Log.Info: bad argument #2 to 'string.format' (number expected, got string)");
			CHECK(raised("Log.Error(\"%s %s\", 1)") == "Log.Error: bad argument #3 to 'string.format' (no value)");
			// Nothing half-written reaches the log: the message is formatted first and
			// written second.
			CHECK_MESSAGE(LogLines(env, cursor).empty(), "no record for a call that raised");
		}
	}
} // namespace
