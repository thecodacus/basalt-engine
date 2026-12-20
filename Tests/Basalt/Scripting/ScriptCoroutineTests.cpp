// The managed coroutines, docs/design/09-Scripting.md section 9.6.14, with the
// discard rules of sections 9.3.6 and 9.3.7.
//
// What this checks is the wiring the section describes: that a coroutine runs at
// once until its first wait, that each of the four waits resumes at its own
// point, that the three methods reach every instance, and that a coroutine does
// not outlive the instance that started it.

#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiRegistry.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <sol/sol.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace
{
	using Basalt::AssetHandle;
	using Basalt::Entity;
	using Basalt::Scene;
	using Basalt::Scripting::ScriptApiKind;
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptInstance;

	// The class of these tests. Its log is the only channel: a coroutine that ran
	// and one that never resumed have to be told apart by what they recorded, and
	// the log lives on the class table rather than in a global because a class chunk
	// runs under the sandbox's strict globals.
	std::string Source(const std::string& body, const std::string& tail = std::string{})
	{
		return std::string{ "local Class = {}\n"
							"Class.Log = {}\n"
							"Class.Properties = { Name = { Type = \"String\", Default = \"?\" } }\n"
							"local function Record(self, name)\n"
							"\tlocal trace = Class.Log\n"
							"\ttrace[#trace + 1] = self.Name .. \".\" .. name\n"
							"end\n" } +
			body + "\n" + tail + "\nreturn Class\n";
	}

	// `RegisterAsset` is protected, so a test with a class of its own does what the
	// real importer does and goes through the manager's own entry point.
	AssetHandle AddScript(
		Basalt::Testing::RecordingScriptAssets& assets, const AssetHandle handle, const std::string& path, const std::string& source)
	{
		const Basalt::ScriptSchemaResult parsed = Basalt::ParseScriptSchema(source, "@" + path);
		auto asset = Basalt::CreateRef<Basalt::ScriptAsset>();
		asset->SetData(source, "@" + path, parsed.Properties, parsed.Errors);
		Basalt::AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = Basalt::AssetType::Script;
		metadata.Path = path;
		assets.Add(asset, std::move(metadata));
		return handle;
	}

	// Calls `self.<name>()` through the C API. A method a test has to trigger is a
	// method the script declares, because that is what a real script does, and the
	// C API is what reads a table back without going through a sol2 proxy.
	bool CallMethod(const sol::table& self, const std::string& name)
	{
		if (!self.valid()) return false;
		lua_State* const state = self.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, self);
		lua_getfield(state, -1, name.c_str());
		const bool callable = lua_isfunction(state, -1);
		if (callable) lua_insert(state, -2);
		const int status = callable ? lua_pcall(state, 1, 0, 0) : LUA_ERRRUN;
		const bool ok = status == LUA_OK;
		if (!ok) lua_pop(state, 1);
		lua_settop(state, base);
		return ok;
	}

	// The same, for a method that answers a boolean.
	bool CallBoolean(const sol::table& self, const std::string& name)
	{
		if (!self.valid()) return false;
		lua_State* const state = self.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, self);
		lua_getfield(state, -1, name.c_str());
		lua_insert(state, -2);
		const bool ok = lua_pcall(state, 1, 1, 0) == LUA_OK;
		const bool answer = ok && lua_toboolean(state, -1) != 0;
		lua_settop(state, base);
		return answer;
	}

	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return "<raised> " + result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	ScriptInstance* InstanceOf(const ScriptEngine& engine, const Entity& entity)
	{
		return engine.GetInstance(entity);
	}

	// One scripted entity, the engine driving it and the scene that gives it a
	// clock. Frames go through the scene rather than straight to the engine, so the
	// clock, the fixed-step accumulator and the destroy stage are the ones a real
	// game uses and the waits are measured against what the section says.
	struct Fixture
	{
		Basalt::Testing::TestEnvironment Environment;
		Basalt::Testing::RecordingScriptAssets Assets;
		Basalt::RuntimeContext Context;
		ScriptEngine Engine;
		// The engine is declared before the scene on purpose: `~Scene` stops the scene
		// so `OnSceneStop` runs (section 9.3.7), and it stops it through the context's
		// engine, which therefore has to outlive it.
		// Not named `Scene`: a member of that name would change the meaning of the
		// `using Basalt::Scene` the fixture is written against.
		Scene World{ "Coroutines" };
		Entity Actor;
		// The recording table, held by reference: a case that destroys the instance
		// still has to read what its coroutines wrote, and `ScriptLogOf` reaches the
		// table through the instance (section 9.3.5 step 2).
		sol::table LogTable;

		explicit Fixture(const std::string& body, const std::string& tail = std::string{})
		{
			Context.Assets = &Assets;
			Context.Scripts = &Engine;
			const AssetHandle script = AddScript(Assets, AssetHandle(0x71), "Coroutines.lua", Source(body, tail));

			Actor = World.CreateEntity("Actor");
			Basalt::ScriptComponent& component = Actor.AddComponent<Basalt::ScriptComponent>();
			component.Script = script;
			component.Properties["Name"] = "Actor";

			const Basalt::Scripting::ScriptSessionSettings settings{};
			REQUIRE_MESSAGE(Engine.BeginSession(settings).IsOk(), "the session starts");
			REQUIRE_MESSAGE(World.OnRuntimeStart(Context).IsOk(), "the scene starts");
			LogTable = Basalt::Testing::ScriptLogOf(Engine, Actor);
		}

		// The instance's table, which is what the three methods of section 9.6.14
		// are reached through.
		[[nodiscard]] sol::table Self() const
		{
			const ScriptInstance* const instance = InstanceOf(Engine, Actor);
			return instance == nullptr ? sol::table{} : instance->GetSelf();
		}

		// One frame, and the clock is allowed to jump as far as the test asks: section
		// 3.7's clamp would otherwise decide how long a frame can be, which is not what
		// these cases are about.
		void Frame(const float dt = 1.0f / 60.0f)
		{
			World.GetTime().MaxDeltaTime = 100.0f;
			World.OnUpdateRuntime(Basalt::Timestep{ dt });
		}

		[[nodiscard]] std::vector<std::string> Log() const { return Basalt::Testing::ReadScriptLog(LogTable); }
	};

	// The methods every one of these scripts needs: a coroutine kept on the class
	// table so a test can ask about it, and the two methods that stop coroutines,
	// which are otherwise only reachable from inside a callback.
	const char* const HandleMethods = "function Class.IsRunning() return Class.Co:IsRunning() end\n"
									  "function Class:StopOne() self:StopCoroutine(Class.Co) end\n"
									  "function Class:StopAll() self:StopAllCoroutines() end\n";
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: coroutines")
	{
		SUBCASE("StartCoroutine runs the coroutine at once, until its first wait")
		{
			// Section 9.6.14's own example: the body runs during `OnCreate` and stops
			// at the wait, so its first record is there before any frame does.
			Fixture fixture("function Class:OnCreate()\n"
							"\tRecord(self, \"OnCreate\")\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tRecord(self, \"started\")\n"
							"\t\tWait(1)\n"
							"\t\tRecord(self, \"resumed\")\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> started = { "Actor.OnCreate", "Actor.started" };
			CHECK_MESSAGE(fixture.Log() == started, "the coroutine ran up to its first wait during OnCreate");

			// Half a second is not one second, and a frame of any length is not a
			// second either: a `Seconds` wait is measured against the clock.
			fixture.Frame(0.5f);
			CHECK_MESSAGE(fixture.Log() == started, "half a second is not one");
			fixture.Frame(0.5f);
			const std::vector<std::string> resumed = { "Actor.OnCreate", "Actor.started", "Actor.resumed" };
			CHECK_MESSAGE(fixture.Log() == resumed, "a second later it resumes at the frame's resume point");

			// And the coroutine is then over: it ran to the end, so nothing is left
			// running on the instance.
			CHECK_MESSAGE(fixture.Engine.GetInstance(fixture.Actor) != nullptr, "the instance is still there");
		}

		SUBCASE("WaitFrames counts frames and not seconds")
		{
			Fixture fixture("function Class:OnCreate()\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tRecord(self, \"start\")\n"
							"\t\tWaitFrames(2)\n"
							"\t\tRecord(self, \"done\")\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> started = { "Actor.start" };
			CHECK(fixture.Log() == started);

			// Two frames later is frame two, and it does not matter how long either
			// frame took: a `Frames` wait ignores the clock.
			fixture.Frame(10.0f);
			CHECK_MESSAGE(fixture.Log() == started, "one frame is not two, however long it was");
			fixture.Frame(0.001f);
			const std::vector<std::string> done = { "Actor.start", "Actor.done" };
			CHECK(fixture.Log() == done);
		}

		SUBCASE("WaitUntil is tested at every resume point")
		{
			Fixture fixture("Class.Ready = false\n"
							"function Class.SetReady() Class.Ready = true end\n"
							"function Class:OnCreate()\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tWaitUntil(function() return Class.Ready end)\n"
							"\t\tRecord(self, \"done\")\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> empty = {};
			CHECK(fixture.Log() == empty);
			fixture.Frame();
			CHECK_MESSAGE(fixture.Log() == empty, "a predicate that is false keeps the coroutine waiting");

			// The predicate is tested again at the next resume point, and the
			// coroutine resumes in the frame in which it first returns truthy.
			fixture.Frame(1.0f);
			CHECK_MESSAGE(fixture.Log() == empty, "the predicate is tested again before it is true");
			REQUIRE_MESSAGE(CallMethod(fixture.Self(), "SetReady"), "the script's own setter runs");
			fixture.Frame();
			const std::vector<std::string> done = { "Actor.done" };
			CHECK(fixture.Log() == done);
		}

		SUBCASE("WaitForFixedUpdate resumes from the fixed step and not from the frame")
		{
			Fixture fixture("function Class:OnCreate()\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tRecord(self, \"start\")\n"
							"\t\tWaitForFixedUpdate()\n"
							"\t\tRecord(self, \"done\")\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> started = { "Actor.start" };
			CHECK(fixture.Log() == started);

			// A frame shorter than the fixed step steps no physics, so the section's
			// "right after OnFixedUpdate in each fixed step" leaves it alone.
			fixture.Frame(1.0f / 240.0f);
			CHECK_MESSAGE(fixture.Log() == started, "a frame that steps no physics is not a fixed step");
			fixture.Frame(1.0f / 60.0f);
			const std::vector<std::string> done = { "Actor.start", "Actor.done" };
			CHECK(fixture.Log() == done);
		}

		SUBCASE("an instance's coroutines run in start order")
		{
			// Two coroutines on one instance, which is the half of section 9.6.14's
			// ordering rule that an instance owns.
			Fixture fixture("function Class:OnCreate()\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tfor index = 1, 3 do\n"
							"\t\t\tRecord(self, \"second\" .. index)\n"
							"\t\t\tWait(1)\n"
							"\t\tend\n"
							"\tend)\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tfor index = 1, 3 do\n"
							"\t\t\tRecord(self, \"first\" .. index)\n"
							"\t\t\tWait(1)\n"
							"\t\tend\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> started = { "Actor.second1", "Actor.first1" };
			CHECK(fixture.Log() == started);
			fixture.Frame(1.0f);
			fixture.Frame(1.0f);
			const std::vector<std::string> after = { "Actor.second1", "Actor.first1", "Actor.second2", "Actor.first2", "Actor.second3",
				"Actor.first3" };
			CHECK_MESSAGE(fixture.Log() == after, "they resume in the order they were started, frame after frame");
		}

		SUBCASE("StopCoroutine and StopAllCoroutines end them and IsRunning answers for a handle")
		{
			Fixture fixture("Class.Co = nil\n"
							"function Class:OnCreate()\n"
							"\tClass.Co = self:StartCoroutine(function()\n"
							"\t\tRecord(self, \"start\")\n"
							"\t\tWait(1)\n"
							"\t\tRecord(self, \"never\")\n"
							"\tend)\n"
							"\tself:StartCoroutine(function() Record(self, \"other\") Wait(1) end)\n"
							"end",
				HandleMethods);

			const sol::table self = fixture.Self();
			CHECK_MESSAGE(CallBoolean(self, "IsRunning"), "the coroutine the class holds is running");

			// Section 9.6.14: a stopped coroutine does not resume, and its handle
			// answers false rather than naming something that is gone.
			REQUIRE_MESSAGE(CallMethod(self, "StopOne"), "StopCoroutine runs");
			CHECK_MESSAGE(!CallBoolean(self, "IsRunning"), "a stopped coroutine is not running");
			fixture.Frame(1.0f);
			const std::vector<std::string> onlyOther = { "Actor.start", "Actor.other" };
			CHECK_MESSAGE(fixture.Log() == onlyOther, "the stopped coroutine never resumes and the other one does");

			// `StopAllCoroutines` is the same for everything the instance started, and
			// a coroutine already finished is a no-op rather than an error.
			REQUIRE_MESSAGE(CallMethod(self, "StopAll"), "StopAllCoroutines runs");
			fixture.Frame(1.0f);
			CHECK_MESSAGE(fixture.Log() == onlyOther, "nothing is left to resume");
		}

		SUBCASE("a coroutine is paused while its entity is inactive")
		{
			Fixture fixture("function Class:OnCreate()\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tRecord(self, \"start\")\n"
							"\t\tWaitFrames(1)\n"
							"\t\tRecord(self, \"done\")\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> started = { "Actor.start" };
			CHECK(fixture.Log() == started);

			// Section 9.6.14: a coroutine is paused while its entity is inactive.
			fixture.Actor.SetActive(false);
			fixture.Frame(1.0f);
			fixture.Frame(1.0f);
			CHECK_MESSAGE(fixture.Log() == started, "an inactive entity's coroutine waits");

			fixture.Actor.SetActive(true);
			fixture.Frame(1.0f);
			const std::vector<std::string> done = { "Actor.start", "Actor.done" };
			CHECK(fixture.Log() == done);
		}

		SUBCASE("a coroutine is discarded when the instance is destroyed")
		{
			Fixture fixture("function Class:OnCreate()\n"
							"\tself:StartCoroutine(function()\n"
							"\t\tRecord(self, \"start\")\n"
							"\t\tWait(1)\n"
							"\t\tRecord(self, \"never\")\n"
							"\tend)\n"
							"end");

			const std::vector<std::string> started = { "Actor.start" };
			CHECK(fixture.Log() == started);

			// Section 9.3.6 step 1: the coroutines go before `OnDisable` runs, so an
			// entity on its way out has nothing left that could resume.
			fixture.World.DestroyEntity(fixture.Actor);
			// Half a second of clock in each frame, so the coroutine's second is not up
			// until the destroy stage of the first frame has taken its records away.
			fixture.Frame(0.5f);
			fixture.Frame(0.5f);
			CHECK_MESSAGE(fixture.Log() == started, "a destroyed instance's coroutine is discarded");
		}

		SUBCASE("an error inside a coroutine faults the instance and discards its coroutines")
		{
			Basalt::Testing::TestEnvironment environment;
			// Section 9.3.7 step 2: one Error tagged Script, carrying the traceback of
			// the coroutine that raised.
			environment.ExpectLogError("Script", "boom", 1);

			Basalt::Testing::RecordingScriptAssets assets;
			Basalt::RuntimeContext context;
			context.Assets = &assets;
			ScriptEngine engine;
			context.Scripts = &engine;
			const AssetHandle script = AddScript(assets, AssetHandle(0x72), "Faults.lua",
				Source("function Class:OnCreate()\n"
					   "\tself:StartCoroutine(function()\n"
					   "\t\tWait(1)\n"
					   "\t\tRecord(self, \"start\")\n"
					   "\t\terror('boom')\n"
					   "\tend)\n"
					   "end"));

			Scene scene("Faults");
			Entity actor = scene.CreateEntity("Actor");
			Basalt::ScriptComponent& component = actor.AddComponent<Basalt::ScriptComponent>();
			component.Script = script;
			component.Properties["Name"] = "Actor";

			const Basalt::Scripting::ScriptSessionSettings settings{};
			REQUIRE_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
			REQUIRE_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

			// One second in one frame, so the wait is over by the frame's resume point:
			// section 3.7's clamp would otherwise decide how long a frame can be.
			scene.GetTime().MaxDeltaTime = 100.0f;
			scene.OnUpdateRuntime(Basalt::Timestep{ 1.0f });
			const std::vector<std::string> started = { "Actor.start" };
			CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, actor)) == started,
				"the coroutine ran up to the error");

			const ScriptInstance* const instance = engine.GetInstance(actor);
			REQUIRE_MESSAGE(instance != nullptr, "the instance is still there");
			CHECK_MESSAGE(instance->IsFaulted(), "an error in a coroutine faults its instance");
			// Section 9.3.7 step 4 with section 9.6.14's lifetime rule: the coroutines
			// went with it, so a later frame has nothing to resume.
			scene.OnUpdateRuntime(Basalt::Timestep{ 1.0f });
			CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, actor)) == started,
				"the discarded coroutine never resumes");
		}

		SUBCASE("a managed coroutine that yields its own value is reported and discarded")
		{
			// Section 9.6.14's second misuse rule, and the one thing a managed
			// coroutine can do wrong that Lua does not raise for by itself.
			Basalt::Testing::TestEnvironment environment;
			environment.ExpectLogError("Script", "managed coroutines must yield through", 1);

			Basalt::Testing::RecordingScriptAssets assets;
			Basalt::RuntimeContext context;
			context.Assets = &assets;
			ScriptEngine engine;
			context.Scripts = &engine;
			const AssetHandle script = AddScript(assets, AssetHandle(0x73), "Yields.lua",
				Source("function Class:OnCreate()\n"
					   "\tself:StartCoroutine(function()\n"
					   "\t\tcoroutine.yield('nope')\n"
					   "\t\tRecord(self, \"never\")\n"
					   "\tend)\n"
					   "end"));

			Scene scene("Yields");
			Entity actor = scene.CreateEntity("Actor");
			Basalt::ScriptComponent& component = actor.AddComponent<Basalt::ScriptComponent>();
			component.Script = script;
			component.Properties["Name"] = "Actor";

			const Basalt::Scripting::ScriptSessionSettings settings{};
			REQUIRE_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
			REQUIRE_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

			const std::vector<std::string> empty = {};
			CHECK_MESSAGE(
				Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, actor)) == empty, "nothing after the yield runs");
			const std::vector<Basalt::UUID> faulted = engine.GetFaultedEntities();
			CHECK_MESSAGE(faulted.size() == 1, "a coroutine that yields its own value faults its instance");
		}

		SUBCASE("the four waits refuse to run outside a managed coroutine")
		{
			Fixture fixture("");
			ScriptEngine& engine = fixture.Engine;

			CHECK_MESSAGE(Run(engine, "Wait(1)") == "<raised> Wait can only be used inside a coroutine started with StartCoroutine",
				"a bare Wait raises");
			CHECK_MESSAGE(Run(engine, "WaitFrames(1)") ==
					"<raised> WaitFrames can only be used inside a coroutine started with "
					"StartCoroutine",
				"a bare WaitFrames raises");
			CHECK_MESSAGE(Run(engine, "WaitUntil(function() end)") ==
					"<raised> WaitUntil can only be used inside a coroutine "
					"started with StartCoroutine",
				"a bare WaitUntil raises");
			CHECK_MESSAGE(Run(engine, "WaitForFixedUpdate()") ==
					"<raised> WaitForFixedUpdate can only be used inside a coroutine started with StartCoroutine",
				"a bare WaitForFixedUpdate raises");

			// The argument is checked before the yield, so a script that passes
			// something a wait cannot mean is told so rather than waiting forever. A
			// coroutine of the script's own is a coroutine: the waits run inside it and
			// raise for the argument, not for where they were called from.
			// Resumed by the script rather than by the engine, so the message keeps the
			// position of the chunk that made the coroutine, and the script sees it.
			const std::string argument = Run(engine,
				"local co = coroutine.create(function() Wait('x') end) local ok, why = "
				"coroutine.resume(co) return tostring(why)");
			CHECK_MESSAGE(argument.find("Wait: expects a number of seconds, got string") != std::string::npos,
				"a wait of a string says what it wanted");
		}

		SUBCASE("every coroutine API is reachable and counted")
		{
			// Section 13.6.1's coverage: the eight things the section adds are eight
			// registry entries, and a script that uses them all covers all eight.
			Fixture fixture("function Class:OnCreate() end\n"
							"function Class:StartAll()\n"
							"\tClass.Co = self:StartCoroutine(function() WaitFrames(4) end)\n"
							"\tself:StartCoroutine(function() Wait(1) end)\n"
							"\tself:StartCoroutine(function() WaitUntil(function() return true end) end)\n"
							"\tself:StartCoroutine(function() WaitForFixedUpdate() end)\n"
							"end",
				HandleMethods);

			const sol::table self = fixture.Self();
			Basalt::Scripting::ScriptApiRegistry& api = ScriptEngine::GetApiRegistry();
			const bool counted = api.IsCoverageEnabled();
			api.SetCoverageEnabled(true);
			api.ResetCounts();

			// Everything the section adds is reached here rather than during `OnCreate`,
			// so a count of zero can only mean the entry was never called.
			REQUIRE_MESSAGE(CallMethod(self, "StartAll"), "StartAll runs");
			fixture.Frame(1.0f);
			CHECK_MESSAGE(CallBoolean(self, "IsRunning"), "IsRunning was reached");
			CHECK_MESSAGE(CallMethod(self, "StopOne"), "StopCoroutine was reached");
			CHECK_MESSAGE(CallMethod(self, "StopAll"), "StopAllCoroutines was reached");

			const std::pair<const char*, ScriptApiKind> expected[] = {
				{ "Wait",               ScriptApiKind::Function },
                { "WaitFrames",         ScriptApiKind::Function },
                { "WaitUntil",          ScriptApiKind::Function },
				{ "WaitForFixedUpdate", ScriptApiKind::Function },
                { "StartCoroutine",     ScriptApiKind::Method   },
				{ "StopCoroutine",      ScriptApiKind::Method   },
                { "StopAllCoroutines",  ScriptApiKind::Method   },
				{ "IsRunning",          ScriptApiKind::Method   }
			};
			for (const auto& [name, kind] : expected)
			{
				const std::uint64_t id = api.FindID("Coroutines", name, kind);
				const std::string covered = std::string{ name } + " was covered";
				CHECK_MESSAGE(api.GetEntries()[id].CallCount > 0, covered);
			}
			api.SetCoverageEnabled(counted);
		}
	}
} // namespace
