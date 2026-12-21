// The session VM of docs/design/09-Scripting.md section 9.3: the sandbox, the
// watchdog and the memory limits.

#include "Basalt/Scripting/ScriptEngine.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptVM.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <chrono>
#include <cstdio>
#include <string>

namespace
{
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptSessionSettings;

	// A registry with one entry and no files behind it: enough for a session that has
	// a scene and assets to hand out handles to.
	class EvalAssetManager : public Basalt::AssetManagerBase
	{
	protected:
		Basalt::Ref<Basalt::Asset> LoadAssetObject(Basalt::AssetHandle) override { return nullptr; }
	};

	// The sandbox probe of 13-Testing.md section 13.3. Raw reads rather than
	// plain ones: the strict-globals table of 09-Scripting section 9.3.2 step 7
	// raises on a read of a name that is not there, and every name probed here
	// is one the sandbox removed. `require` is not among them: a session has it,
	// and the four `package` fields below are what its searchers no longer see.
	// `package.path` and `package.cpath` are the ones that matter -- with a path a
	// script could aim, a module would come from the file system rather than from a
	// mount (section 9.3.2 step 3, and see `Scripting: require resolves through
	// vfs`).
	constexpr const char* SandboxProbe = R"LUA(
		local function gone(path)
			local parts = {}
			for part in path:gmatch("[^%.]+") do parts[#parts + 1] = part end
			local current = _G
			for index = 1, #parts - 1 do
				current = rawget(current, parts[index])
				if current == nil then return true end
			end
			return rawget(current, parts[#parts]) == nil
		end

		local names = { "io", "dofile", "loadfile", "os.execute", "string.dump", "debug.getinfo", "package.path", "package.cpath",
				"package.loadlib", "package.searchpath" }
		local present = {}
		for _, name in ipairs(names) do
			if not gone(name) then present[#present + 1] = name end
		end
		-- Count is a field rather than a length so that an empty answer is still
		-- an answer: a table with no keys reads as an empty object.
		return { Count = #present, Present = present }
	)LUA";
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label (ADD_LABELS), and a case in no suite carries no label, so it
// is selected by nothing -- not by ctest -L Unit, which is every CI job's
// selection and run_all_tests.sh's.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: sandbox")
	{
		Basalt::Testing::TestEnvironment env;
		ScriptEngine engine;
		const Basalt::Result<void> started = engine.BeginSession({});
		REQUIRE_MESSAGE(started.IsOk(), "the session starts");
		CHECK(engine.IsSessionActive());

		const Basalt::Result<Basalt::Json::Document> probed = engine.Evaluate(SandboxProbe);
		REQUIRE_MESSAGE(probed.IsOk(), "the probe runs");
		const Basalt::Json::Document& found = probed.GetValue();
		CHECK_MESSAGE(found["Count"] == 0, "every probed name is gone");

		// A binary chunk is a chunk the engine never compiled, so `load` refuses it
		// whatever mode it is asked for.
		const Basalt::Result<Basalt::Json::Document> binary = engine.Evaluate(R"LUA(
			local chunk, message = load(string.rep("\27LJ", 8))
			return { chunk == nil, type(message) == "string" }
		)LUA");
		REQUIRE_MESSAGE(binary.IsOk(), "the probe runs");
		CHECK_MESSAGE(binary.GetValue()[0] == true, "the binary chunk was refused");
		CHECK_MESSAGE(binary.GetValue()[1] == true, "and it came back with a message");

		// Text still loads, or the refusal above would be meaningless.
		const Basalt::Result<Basalt::Json::Document> text = engine.Evaluate("return load(\"return 7\")()");
		REQUIRE_MESSAGE(text.IsOk(), "a text chunk loads");
		CHECK(text.GetValue() == 7);

		// Strict globals, 09-Scripting section 9.3.2 step 7: a read and a write of a
		// name nobody declared both raise.
		const Basalt::Result<Basalt::Json::Document> read = engine.Evaluate("return NeverDeclared");
		CHECK_MESSAGE(!read.IsOk(), "reading an undeclared global raises");
		CHECK(read.GetError().Message.find("undeclared global 'NeverDeclared'") != std::string::npos);

		const Basalt::Result<Basalt::Json::Document> write = engine.Evaluate("NeverDeclared = 1");
		CHECK_MESSAGE(!write.IsOk(), "writing an undeclared global raises");
		CHECK(write.GetError().Message.find("assignment to undeclared global 'NeverDeclared'") != std::string::npos);

		// `Game` is declared, and it is where a script keeps state between calls, so
		// writing to it works. That is what makes the two above about declaration
		// rather than about globals being read-only.
		const Basalt::Result<Basalt::Json::Document> declared = engine.Evaluate("Game.Shared = 1 return Game.Shared + 1");
		REQUIRE_MESSAGE(declared.IsOk(), "Game is writable");
		CHECK(declared.GetValue() == 2);
	}

	TEST_CASE("Scripting: watchdog")
	{
		Basalt::Testing::TestEnvironment env;
		ScriptEngine engine;
		ScriptSessionSettings settings;
		settings.TimeBudgetMs = 200;
		const Basalt::Result<void> started = engine.BeginSession(settings);
		REQUIRE_MESSAGE(started.IsOk(), "the session starts");

		const auto start = std::chrono::steady_clock::now();
		const Basalt::Result<Basalt::Json::Document> spun = engine.Evaluate("while true do end");
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);

		CHECK_MESSAGE(!spun.IsOk(), "the spinning call did not come back");
		CHECK(spun.GetError().Message.find("time budget") != std::string::npos);
		// The budget is 200 ms and the hook runs every 100000 instructions, so the
		// call ends soon after the deadline and not at the next hook.
		CHECK_MESSAGE(elapsed < std::chrono::milliseconds(200 + 100), "the call was interrupted within the budget");

		// The budget belongs to the call that spent it: the next one runs normally.
		const Basalt::Result<Basalt::Json::Document> after = engine.Evaluate("return 1 + 1");
		REQUIRE_MESSAGE(after.IsOk(), "the next call runs");
		CHECK(after.GetValue() == 2);
	}

	// docs/design/11-AgentControl.md section 11.4.15's return-value conversion, which
	// is 09-Scripting.md section 9.7.3 step 1's: what a chunk hands back has to be
	// readable by an agent that only speaks JSON.
	TEST_CASE("Scripting: eval")
	{
		Basalt::Testing::TestEnvironment env;
		Basalt::ComponentRegistry::Shutdown();
		Basalt::ComponentRegistry::Initialize();

		EvalAssetManager assets;
		Basalt::RuntimeContext context;
		context.Assets = &assets;

		Basalt::Scene world{ "EvalScene" };
		REQUIRE_MESSAGE(world.OnRuntimeStart(context).IsOk(), "the scene starts");
		world.CreateEntity("Board");

		Basalt::Scripting::ScriptEngine engine;
		REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");
		engine.OnSceneStart(world);

		// Section 9.7.3 step 1's second attempt: a chunk that does not compile on its
		// own is retried with `return` in front of it.
		CHECK_MESSAGE(engine.Evaluate("1 + 1").GetValue() == 2, "an expression is evaluated");
		CHECK_MESSAGE(engine.Evaluate("local total = 21 * 2 return total").GetValue() == 42, "a statement chunk works");

		// Scalars, and the number's shape: whole numbers stay whole.
		CHECK_MESSAGE(engine.Evaluate("return nil").GetValue().is_null(), "nil is null");
		CHECK_MESSAGE(engine.Evaluate("return true").GetValue() == true, "a boolean is a boolean");
		CHECK_MESSAGE(engine.Evaluate("return 'hi'").GetValue().get<std::string>() == "hi", "a string is a string");
		CHECK_MESSAGE(engine.Evaluate("return 3").GetValue().is_number_integer(), "a whole number is an integer");
		CHECK_MESSAGE(!engine.Evaluate("return 1.5").GetValue().is_number_integer(), "a fraction is not");

		// Several values come back as an array (section 11.4.15).
		const Basalt::Json::Document several = engine.Evaluate("return 1, 'two', true").GetValue();
		REQUIRE_MESSAGE(several.is_array(), "several values are an array");
		CHECK(several.size() == 3);
		CHECK(several[1].get<std::string>() == "two");

		// Tables: keys exactly 1..n are an array, anything else an object.
		CHECK_MESSAGE(engine.Evaluate("return { 1, 2, 3 }").GetValue().size() == 3, "a sequence is an array");
		const Basalt::Json::Document keyed = engine.Evaluate("return { Name = 'Board', Score = 10 }").GetValue();
		CHECK(keyed.at("Name").get<std::string>() == "Board");
		CHECK_MESSAGE(engine.Evaluate("return {}").GetValue().is_object(), "an empty table reads as an object");

		// A value type is the array of its components (section 9.2.2's five).
		CHECK_MESSAGE(engine.Evaluate("return Vec3(1, 2, 3)").GetValue().size() == 3, "a Vec3 is three components");
		const Basalt::Json::Document colour = engine.Evaluate("return Vec4(1, 0.5, 0, 1)").GetValue();
		CHECK_MESSAGE(colour.size() == 4, "a Vec4 is four components");
		CHECK_MESSAGE(engine.Evaluate("return Quat.Identity").GetValue().size() == 4, "a Quat is four components");
		CHECK_MESSAGE(engine.Evaluate("return Vec2(1, 2)").GetValue().size() == 2, "a Vec2 is two components");

		// A proxy names what it stands for, and the type an entity carries.
		const Basalt::Json::Document entity = engine.Evaluate("return Scene.FindByName('Board')").GetValue();
		CHECK_MESSAGE(!entity.at("ID").get<std::string>().empty(), "an Entity carries its id");
		CHECK(entity.at("Name").get<std::string>() == "Board");
		const Basalt::Json::Document proxy = engine.Evaluate("return Scene.FindByName('Board').Transform").GetValue();
		CHECK(proxy.at("Name").get<std::string>() == "Board");
		CHECK_MESSAGE(proxy.at("Component").get<std::string>() == "Transform", "a component proxy names its component");

		// The three placeholders, and the two limits of section 9.7.3.
		CHECK_MESSAGE(engine.Evaluate("return print").GetValue().get<std::string>() == "<function>", "a function is a placeholder");
		CHECK_MESSAGE(engine.Evaluate("return coroutine.create(function() end)").GetValue().get<std::string>() == "<thread>",
			"a thread is a placeholder");
		CHECK_MESSAGE(engine.Evaluate("return { { 1 } }").GetValue()[0].size() == 1, "nesting is copied");
		// Sixteen levels of tables is inside the limit; one more is not. The copy asks the
		// stack for room before it pushes, so the depth it stops at is the limit and not
		// whatever the stack happened to hold.
		CHECK_MESSAGE(engine.Evaluate("local t = {} for i = 1, 5 do t = { child = t } end return t").GetValue().is_object(),
			"tables nested inside the limit are copied");
		const Basalt::Json::Document deep = engine.Evaluate("local t = {} for i = 1, 40 do t = { child = t } end return t").GetValue();
		CHECK_MESSAGE(!deep.empty(), "tables nested past the limit still answer");
		// Where the copy stops is the limit and not the stack: past it the value is the
		// sentinel, and the walk back up is the chain of tables that led there.
		bool reachedLimit = false;
		const Basalt::Json::Document* cursor = &deep;
		for (int level = 0; level < 64 && cursor->is_object(); ++level)
		{
			// An ordered map's iterator yields the value itself, not a pair.
			const Basalt::Json::Document* const next = &*cursor->find("child");
			if (next->is_null()) break;
			if (next->is_string() && next->get<std::string>() == "<max depth>") reachedLimit = true;
			cursor = next;
		}
		CHECK_MESSAGE(reachedLimit, "the copy stops at the depth limit");
		const Basalt::Json::Document cyclic = engine.Evaluate("local t = {} t.self = t return t").GetValue();
		CHECK_MESSAGE(cyclic.at("self").get<std::string>() == "<cycle>", "a table that contains itself is a cycle");
	}

	TEST_CASE("Scripting: memory limit")
	{
		Basalt::Testing::TestEnvironment env;
		// The soft limit reports once per session, so exactly one Error is declared
		// here even though the second call stays over it as well.
		env.ExpectLogError("Script", "above soft limit", 1);

		ScriptEngine engine;
		ScriptSessionSettings settings;
		settings.SoftMemoryLimitBytes = static_cast<std::size_t>(64) * 1024 * 1024;
		settings.HardMemoryLimitBytes = static_cast<std::size_t>(128) * 1024 * 1024;
		const Basalt::Result<void> started = engine.BeginSession(settings);
		REQUIRE_MESSAGE(started.IsOk(), "the session starts");

		// Eight mebibyte chunks: nine of them cross the soft limit and stay well
		// clear of the hard one, however much the collector happens to be holding.
		// They go into Game rather than into a local because the check runs after a
		// full collection: memory a chunk drops on its way out is not over the limit,
		// and would not be worth reporting.
		const Basalt::Result<Basalt::Json::Document> soft = engine.Evaluate(R"LUA(
		Game.keep = {}
		while #Game.keep * 8 < 70 do Game.keep[#Game.keep + 1] = string.rep("x", 8 * 1024 * 1024) end
		return #Game.keep
	)LUA");
		REQUIRE_MESSAGE(soft.IsOk(), "the script crossed the soft limit and carried on");
		CHECK(soft.GetValue() == 9);

		const Basalt::Scripting::ScriptMemoryStats stats = engine.GetMemoryStats();
		CHECK_MESSAGE(stats.SoftLimit == settings.SoftMemoryLimitBytes, "the soft limit is the one asked for");
		CHECK_MESSAGE(stats.Used > stats.SoftLimit, "the VM is over the soft limit");
		CHECK_MESSAGE(stats.Peak >= stats.Used, "the peak is not below what is in use");

		// Past the hard limit the allocator refuses and Lua raises, which is the
		// script's error rather than the engine's.
		const Basalt::Result<Basalt::Json::Document> hard = engine.Evaluate(R"LUA(
		while true do Game.keep[#Game.keep + 1] = string.rep("x", 8 * 1024 * 1024) end
	)LUA");
		CHECK_MESSAGE(!hard.IsOk(), "the script that would not stop was stopped");
		CHECK(hard.GetError().Message.find("not enough memory") != std::string::npos);

		// One Error for the soft limit, and no more for the call that stayed over it.
		int reports = 0;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Error))
			if (record.Message.find("above soft limit") != std::string::npos) ++reports;
		CHECK_MESSAGE(reports == 1, "the soft limit was reported once");
	}
}
