// The scratch Lua state of docs/design/09-Scripting.md section 9.3.3 and
// 04-AssetSystem.md section 4.4.8: the sandbox, the watchdog, the memory ceiling
// and the copy-out of a returned value.

#include "Basalt/Scripting/ScriptScratch.h"

#include "Basalt/Scripting/ScriptValueTypes.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <doctest.h>

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

namespace
{
	using Basalt::Scripting::ScratchLimits;
	using Basalt::Scripting::ScratchResult;
	using Basalt::Scripting::ScratchState;

	ScratchResult Run(const std::string& source, const ScratchLimits& limits = {})
	{
		ScratchState state(limits);
		return state.Evaluate(source, "@scratch.lua");
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label (ADD_LABELS), and a case in no suite carries no label, so it
// is selected by nothing -- not by ctest -L Unit, which is every CI job's
// selection and run_all_tests.sh's.
TEST_SUITE("Unit")
{
	TEST_CASE("Script: scratch state copies a returned class table")
	{
		const ScratchResult result = Run(R"(
		local class = {}
		class.Properties = {
			Speed = { Type = "Float", Default = 1.5, Min = 0, Max = 10 },
			Spawn = { Type = "Vec3", Default = Vec3(0, 1, 0) },
			Tint = { Type = "Color", Default = Color(1, 0.5, 0, 1) },
			Rotation = { Type = "Quat", Default = Quat.Identity },
			Names = { "a", "b" },
			Flag = true,
		}
		class.OnClick = function() end
		return class
	)");

		REQUIRE_MESSAGE(result.Errors.empty(), "no error was expected, got " << result.Errors.size());
		CHECK(result.IsTable);
		CHECK(result.TypeName == "table");

		REQUIRE(result.Returned.contains("Properties"));
		const Basalt::Json::Document properties = result.Returned.at("Properties");
		CHECK(properties.at("Speed").at("Type") == "Float");
		CHECK(properties.at("Speed").at("Default") == 1.5);
		CHECK(properties.at("Spawn").at("Default").size() == 3);
		CHECK(properties.at("Spawn").at("Default").at(1) == 1.0);
		CHECK(properties.at("Tint").at("Default").size() == 4);
		CHECK(properties.at("Tint").at("Default").at(1) == 0.5);
		CHECK(properties.at("Rotation").at("Default").at(3) == 1.0);
		// A sequence stays a JSON array; a function has no JSON form and is null.
		CHECK(properties.at("Names").is_array());
		CHECK(properties.at("Names").at(1) == "b");
		CHECK(properties.at("Flag") == true);
		CHECK(result.Returned.at("OnClick").is_null());
	}

	TEST_CASE("Script: scratch state reports syntax and runtime errors")
	{
		const ScratchResult broken = Run("local x = \n");
		REQUIRE(broken.Errors.size() == 1);
		// Lua reports the unexpected end of the file on the line after it.
		CHECK_MESSAGE(broken.Errors[0].Line >= 1, "the line was " << broken.Errors[0].Line);
		CHECK_MESSAGE(broken.Errors[0].Message.find("unexpected symbol") != std::string::npos, "the message lost its text");
		CHECK_FALSE(broken.Errors[0].Message.empty());

		const ScratchResult runtime = Run(R"(
		local class = {}
		error("boom at line 3")
		return class
	)");
		REQUIRE(runtime.Errors.size() == 1);
		CHECK_MESSAGE(runtime.Errors[0].Line == 3, "the line was " << runtime.Errors[0].Line);
		CHECK_MESSAGE(runtime.Errors[0].Message.find("boom") != std::string::npos, "the message lost its text");

		// A chunk that returns nothing is not an error, it just is not a table.
		const ScratchResult nothing = Run("local x = 1");
		CHECK(nothing.Errors.empty());
		CHECK_FALSE(nothing.IsTable);
		CHECK(nothing.TypeName == "nil");
	}

	TEST_CASE("Script: scratch state enforces its limits")
	{
		// The watchdog: a loop that never ends has to stop after the budget.
		const ScratchLimits spun{ std::chrono::milliseconds{ 50 }, static_cast<std::size_t>(64) * 1024 * 1024 };
		const ScratchResult looped = Run("while true do end", spun);
		REQUIRE(looped.Errors.size() == 1);
		CHECK_MESSAGE(
			looped.Errors[0].Message.find("time budget") != std::string::npos, "unexpected message: " << looped.Errors[0].Message);

		// The memory ceiling: a table grown without bound runs out and says so.
		const ScratchLimits grown{ std::chrono::seconds{ 30 }, static_cast<std::size_t>(2) * 1024 * 1024 };
		const ScratchResult filling = Run(R"(
		local keep = {}
		while true do table.insert(keep, string.rep("x", 4096)) end
	)",
			grown);
		REQUIRE(filling.Errors.size() == 1);
		CHECK_MESSAGE(filling.Errors[0].Message.find("memory") != std::string::npos, "unexpected message: " << filling.Errors[0].Message);
		// The ceiling that stopped it is the useful half of the message.
		CHECK_MESSAGE(filling.Errors[0].Message.find(std::to_string(grown.MemoryLimitBytes)) != std::string::npos,
			"the message does not name the limit: " << filling.Errors[0].Message);
	}

	TEST_CASE("Script: scratch state has no process access")
	{
		const ScratchResult result = Run(R"(
		local seen = {}
		for _, name in ipairs({ "io", "package", "require", "debug", "dofile", "loadfile", "load" }) do
			seen[#seen + 1] = (_G[name] == nil) and name or ""
		end
		seen[#seen + 1] = (os.execute == nil) and "os.execute" or ""
		seen[#seen + 1] = (type(print) == "function") and "print" or ""
		seen[#seen + 1] = (type(os.time) == "function") and "os.time" or ""
		return seen
	)");

		REQUIRE_MESSAGE(result.Errors.empty(), "the chunk itself failed: " << result.Errors.size());

		// Everything section 9.3.3 takes away, in the order the chunk reports it.
		const std::vector<std::string> removed{ "io", "package", "require", "debug", "dofile", "loadfile", "load", "os.execute" };
		REQUIRE(result.Returned.size() == removed.size() + 2);
		for (std::size_t index = 0; index < removed.size(); ++index)
		{
			CHECK_MESSAGE(result.Returned.at(index).get<std::string>() == removed[index], "entry " << index << " differs");
		}
		// print stays, as the log line of section 9.3.3, and os keeps its clock.
		CHECK(result.Returned.at(removed.size()).get<std::string>() == "print");
		CHECK(result.Returned.at(removed.size() + 1).get<std::string>() == "os.time");
	}
}
