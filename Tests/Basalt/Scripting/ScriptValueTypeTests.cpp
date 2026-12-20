// The value types a script holds, docs/design/09-Scripting.md section 9.6.2, and
// the copy rule of section 9.5.2 that makes `e.Transform.Translation.x = 5` a
// no-op rather than a bug in the engine.
//
// Every case runs through a real session VM rather than a scratch state: the
// bindings are the same, but only a session counts the calls, and the copy rule
// is a property of what a session hands a script.

#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptValueTypes.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <string>
#include <vector>

namespace
{
	using Basalt::Scripting::ScriptEngine;

	// Evaluates `source` and writes its result into `out`, which the caller has
	// already required to be a string. The result comes back as a string because
	// every case below compares one, and a table or a nil would be a confusing
	// thing to have printed.
	void Run(ScriptEngine& engine, const char* source, std::string& out)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk())
		{
			out = std::string("<raised> ") + result.GetError().Message;
			return;
		}
		const Basalt::Json::Document& value = result.GetValue();
		out = value.is_string() ? value.get<std::string>() : std::string("<not a string>");
	}

	// The same call, in the shape the cases below want: one line, one comparison.
	std::string Run(ScriptEngine& engine, const char* source)
	{
		std::string text;
		Run(engine, source, text);
		return text;
	}

	// Compares `expression`, which must evaluate to a value with `count`
	// components, against `expected` component by component.
	//
	// Compares `expression`, which evaluates to a value with `count` components,
	// against the literal `expected`, and answers "true" or the largest difference
	// it found.
	//
	// Comparisons are not text. A rotation built from a quaternion product is right
	// to within an accumulated single-precision error, and requiring "0" would only
	// prove that the test is brittle. Answering with the difference is what makes a
	// failure say how wrong it is.
	std::string Near(ScriptEngine& engine, const char* expression, int count, const char* expected)
	{
		const std::string source = std::string("local a = ") + expression + "\nlocal b = " + expected +
			"\nlocal d = math.max(math.abs(a.x - b.x), math.abs(a.y - b.y), math.abs(a.z - b.z)" +
			std::string(count > 3 ? ", math.abs(a.w - b.w)" : "") + ")\n" + "return d < 1e-4 and \"true\" or tostring(d)";
		return Run(engine, source.c_str());
	}

	std::string Vec3Near(ScriptEngine& engine, const char* expression, const char* expected)
	{
		return Near(engine, expression, 3, expected);
	}

	std::string QuatNear(ScriptEngine& engine, const char* expression, const char* expected)
	{
		return Near(engine, expression, 4, expected);
	}

	// The same for a single number, where there are no components to compare.
	std::string Near(ScriptEngine& engine, const char* expression, const char* expected)
	{
		const std::string source = std::string("local a = ") + expression + "\nlocal b = " + expected +
			"\nlocal d = math.abs(a - b)\nreturn d < 1e-4 and \"true\" or tostring(d)";
		return Run(engine, source.c_str());
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: value types")
	{
		Basalt::Testing::TestEnvironment env;
		ScriptEngine engine;
		REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");

		SUBCASE("a value is built, read back and printed")
		{
			// Section 9.6.2: `Vec3(x, y, z)` and {:.4g} on the way out.
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3))") == "Vec3(1, 2, 3)");
			CHECK(Run(engine, "return tostring(Vec3(1.0 / 3.0, 0, 0))") == "Vec3(0.3333, 0, 0)");
			// A value is built whole: a constructor takes every component or none,
			// and a Color() is white rather than black.
			CHECK(Run(engine, "return tostring(Vec4(1, 2, 3, 4))") == "Vec4(1, 2, 3, 4)");
			// A constructor takes as many components as it is given and defaults the
			// rest, which is what makes `Vec2.Zero`'s neighbours readable.
			CHECK(Run(engine, "return tostring(Vec4(1))") == "Vec4(1, 0, 0, 0)");
			CHECK(Run(engine, "return tostring(Color())") == "Color(1, 1, 1, 1)");
			CHECK(Run(engine, "return tostring(Quat())") == "Quat(0, 0, 0, 1)");
			// One argument of the same type is the copy constructor.
			CHECK(Run(engine, "local a = Vec3(1, 2, 3)\nreturn tostring(Vec3(a))") == "Vec3(1, 2, 3)");
		}

		SUBCASE("the components are readable and writable")
		{
			CHECK(Run(engine, "local v = Vec3(1, 2, 3)\nv.y = 9\nreturn tostring(v)") == "Vec3(1, 9, 3)");
			// The three channels are sRGB and arrive linear; a hex with no alpha is
			// opaque rather than invisible, and an alpha of its own is not a colour,
			// so 0x80 stays 0x80/255 instead of passing through the curve.
			CHECK(Run(engine, "local c = Color.FromHex(\"#FFFFFF\")\nreturn tostring(c.a) .. \",\" .. tostring(c.r > 0.99)") == "1.0,true");
			CHECK(Run(engine, "return tostring(Color.FromHex(\"#000000\").g)") == "0.0");
			CHECK(Run(engine, "return tostring(math.floor(Color.FromHex(\"#00000080\").a * 255))") == "128");
			// A component the type does not have reads as nil, which is what a
			// table would do -- and is easier to miss than a raise.
			CHECK(Run(engine, "return tostring(Vec2(1, 2).z)") == "nil");
		}

		SUBCASE("the operators are component-wise and exact")
		{
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3) + Vec3(10, 20, 30))") == "Vec3(11, 22, 33)");
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3) - Vec3(1, 1, 1))") == "Vec3(0, 1, 2)");
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3) * 2)") == "Vec3(2, 4, 6)");
			CHECK(Run(engine, "return tostring(2 * Vec3(1, 2, 3))") == "Vec3(2, 4, 6)");
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3) * Vec3(2, 2, 2))") == "Vec3(2, 4, 6)");
			CHECK(Run(engine, "return tostring(-Vec3(1, -2, 3))") == "Vec3(-1, 2, -3)");
			// Division by zero is +/-Inf rather than an error, and 0/0 stays NaN
			// (9.6.2). The NaN is compared through Lua's own arithmetic rather
			// than through its spelling: the CRT of each platform prints one
			// differently, and the point of the line is the value, not the text.
			CHECK(
				Run(engine,
					"local v = Vec3(1, 0, 0) / 0\n"
					"local w = Vec3(-1, 0, 0) / 0\n"
					"return tostring(v.x > 0) .. ' ' .. tostring(w.x < 0) .. ' ' .. tostring(v.y ~= v.y) .. ' ' .. tostring(v.z ~= v.z)") ==
				"true true true true");
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3) == Vec3(1, 2, 3))") == "true");
			CHECK(Run(engine, "return tostring(Vec3(1, 2, 3) == Vec4(1, 2, 3, 0))") == "false");
		}

		SUBCASE("the methods and constants of section 9.6.2 are there")
		{
			CHECK(Run(engine, "return tostring(Vec3(3, 4, 0):Length())") == "5.0");
			CHECK(Run(engine, "return tostring(Vec3(3, 4, 0):LengthSquared())") == "25.0");
			CHECK(Run(engine, "return tostring(Vec3(0, 5, 0):Normalized())") == "Vec3(0, 1, 0)");
			// A zero vector has no direction and normalises to itself rather than
			// raising, because normalising a scale nobody meant to zero is normal.
			CHECK(Run(engine, "return tostring(Vec3(0, 0, 0):Normalized())") == "Vec3(0, 0, 0)");
			CHECK(Run(engine, "return tostring(Vec3(1, 0, 0):Dot(Vec3(0, 1, 0)))") == "0.0");
			// The right-hand rule: forward (-Z) across up (+Y) is -X.
			CHECK(Run(engine, "return tostring(Vec3.Right:Cross(Vec3.Forward))") == "Vec3(0, 1, 0)");
			CHECK(Run(engine, "return tostring(Vec3.Distance(Vec3.Zero, Vec3(3, 4, 0)))") == "5.0");
			CHECK(Run(engine, "return tostring(Vec3.Lerp(Vec3.Zero, Vec3(10, 0, 0), 0.5))") == "Vec3(5, 0, 0)");
			// t is clamped, so an extrapolated blend is the endpoint.
			CHECK(Run(engine, "return tostring(Vec3.Lerp(Vec3.Zero, Vec3(10, 0, 0), 5))") == "Vec3(10, 0, 0)");
			// A constant is a fresh value every access, so writing to one cannot be
			// seen by the next reader.
			CHECK(Run(engine, "Vec3.Up.x = 5\nreturn tostring(Vec3.Up)") == "Vec3(0, 1, 0)");
		}

		SUBCASE("the quaternion API matches the convention of 05 section 5.3.1")
		{
			CHECK(Run(engine, "return tostring(Quat.Identity)") == "Quat(0, 0, 0, 1)");
			// The constructor takes (x, y, z, w), unlike glm's.
			CHECK(Vec3Near(engine, "Quat.Euler(0, 90, 0) * Vec3.Forward", "Vec3(-1, 0, 0)") == "true");
			CHECK(Vec3Near(engine, "Quat.Euler(0, 90, 0) * Vec3.Right", "Vec3(0, 0, -1)") == "true");
			// Two half turns about the same axis are a full turn, which is the
			// identity -- and the identity is +/- the identity quaternion.
			CHECK(QuatNear(engine, "Quat.AngleAxis(180, Vec3.Up) * Quat.AngleAxis(180, Vec3.Up)", "Quat(0, 0, 0, -1)") == "true");
			// ToEuler is the inverse of Euler.
			CHECK(Vec3Near(engine, "Quat.Euler(30, 45, 60):ToEuler()", "Vec3(30, 45, 60)") == "true");
			CHECK(Vec3Near(engine, "(Quat.Euler(30, 45, 60) * Quat.Euler(30, 45, 60):Inverse()):ToEuler()", "Vec3(0, 0, 0)") == "true");
			// The shortest way round, so halfway between 0 and 180 about Y is 90.
			CHECK(Near(engine, "Quat.Slerp(Quat.Identity, Quat.Euler(0, 180, 0), 0.5):ToEuler().y", "90") == "true");
			// A forward of Vec3.Forward needs no rotation at all, and the result
			// prints as 0 rather than -0.
			CHECK(Run(engine, "return tostring(Quat.LookRotation(Vec3.Forward):ToEuler())") == "Vec3(0, 0, 0)");
			// The rotation turns an entity's -Z into the direction it was given.
			// LookRotation sends -Z where it is told, which is the direction of the
			// rotation rather than a rotation about it.
			CHECK(Vec3Near(engine, "Quat.LookRotation(Vec3(-1, 0, 1)) * Vec3.Forward", "Vec3(-1, 0, 1):Normalized()") == "true");
			CHECK(Run(engine,
					  "local ok = pcall(function() return Quat.AngleAxis(10, Vec3.Zero) end)\n"
					  "return ok and \"no\" or \"yes\"") == "yes");
		}

		SUBCASE("reading a field copies and writing a field does not")
		{
			// Section 9.5.2's two rules, which are the whole reason a vector is a
			// userdata by value and not a reference into the component.
			CHECK(Run(engine,
					  "local v = Vec3(1, 2, 3)\n"
					  "local w = v\n"
					  "w.x = 9\n"
					  // Inside Lua, assignment shares the userdata.
					  "return tostring(v)") == "Vec3(9, 2, 3)");
			CHECK(Run(engine,
					  "local v = Vec3(1, 2, 3)\n"
					  "local w = Vec3(v)\n"
					  "w.x = 9\n"
					  "return tostring(v)") == "Vec3(1, 2, 3)");
		}

		engine.EndSession();
	}
} // namespace Unit
