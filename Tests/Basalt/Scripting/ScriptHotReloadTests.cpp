// Hot reload, docs/design/09-Scripting.md section 9.4.
//
// The point of the section is that a reload patches the class table in place, so
// what is worth checking is what survives it and what does not: the fields a
// script wrote, the callbacks the new source declares, the defaults of the
// properties it adds, the refusal of a source that will not run, and a required
// module a class captured as a local.

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <sol/sol.hpp>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using Basalt::AssetHandle;
	using Basalt::Entity;
	using Basalt::FileSystem;
	using Basalt::Scene;
	using Basalt::ScriptPropertyDesc;
	using Basalt::ScriptPropertyType;
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptSessionSettings;
	using Basalt::Testing::ReadScriptLog;
	using Basalt::Testing::RecordingScriptAssets;

	// The second version of the class: the shape `RecordingScript.h` builds, with
	// `count` carried on instead of reset, an `OnReload` and a property v1 never
	// declared.
	constexpr const char* CounterV2 = R"LUA(
		local Class = {}
		Class.Log = {}
		Class.Properties = { Name = { Type = "String", Default = "?" }, Bonus = { Type = "Float", Default = 2.5 } }
		function Class:OnCreate() self.Log[#self.Log + 1] = self.Name .. ".OnCreate" end
		function Class:OnUpdate()
			self.count = (self.count or 0) + 100
			self.Log[#self.Log + 1] = self.Name .. ".OnUpdate"
		end
		function Class:OnReload() self.Log[#self.Log + 1] = self.Name .. ".OnReload" end
		return Class
	)LUA";

	// The same shape with an error in the update, which faults the instance
	// (section 9.3.7) and is what section 9.4's un-faulting is about.
	constexpr const char* CounterFaulting = R"LUA(
		local Class = {}
		Class.Log = {}
		Class.Properties = { Name = { Type = "String", Default = "?" } }
		function Class:OnUpdate() error("boom") end
		return Class
	)LUA";

	// The v2 schema. A reload is handed the schema rather than reading it again:
	// the importer is what parses one in a real project (section 4.4.8 step 5).
	std::vector<ScriptPropertyDesc> CounterV2Properties()
	{
		ScriptPropertyDesc name;
		name.Name = "Name";
		name.Type = ScriptPropertyType::String;
		name.Default = std::string("?");

		ScriptPropertyDesc bonus;
		bonus.Name = "Bonus";
		bonus.Type = ScriptPropertyType::Float;
		bonus.Default = 2.5;
		return { name, bonus };
	}

	// A numeric field of one instance's table, or a NaN when it has none. Read with
	// the C API for the reason `RecordingScript.h` gives: a sol2 index of a table is
	// a proxy, and turning one into a value is ambiguous for some compilers.
	double FieldOf(const ScriptEngine& engine, const Entity& entity, const char* name)
	{
		Basalt::Scripting::ScriptInstance* const instance = engine.GetInstance(entity);
		if (instance == nullptr) return std::numeric_limits<double>::quiet_NaN();

		const sol::table self = instance->GetSelf();
		lua_State* const state = self.lua_state();
		const int base = lua_gettop(state);
		sol::stack::push(state, self);
		lua_getfield(state, -1, name);
		const double value = lua_tonumber(state, -1);
		const bool present = !lua_isnoneornil(state, -1);
		lua_settop(state, base);
		const int after = lua_gettop(state);
		BS_CORE_ASSERT(after == base, "reading a field left the stack behind");
		return present ? value : std::numeric_limits<double>::quiet_NaN();
	}

	// One session driving one scene with one scripted entity.
	struct Fixture
	{
		// Declared first, so it is the last to go: `~Scene` runs `OnRuntimeStop`
		// (5.8) and a session must end before the scene it ran in is destroyed.
		ScriptEngine Engine;
		RecordingScriptAssets Assets;
		Scene World{ "Reload" };
		Basalt::RuntimeContext Context;
		AssetHandle Script = AssetHandle(0x3000);
		Entity Actor;

		// `updateBody` is spliced into v1's `OnUpdate`, which is how the tests give
		// the instance a field before the reload has one.
		void Start(const std::string& updateBody = "self.count = (self.count or 0) + 1")
		{
			Basalt::Testing::AddRecordingScript(Assets, Script, "Scripts/Counter.lua", updateBody);

			Context.Assets = &Assets;
			Context.Scripts = &Engine;
			CHECK_MESSAGE(World.OnRuntimeStart(Context).IsOk(), "the scene starts");

			Actor = World.CreateEntity("Actor");
			Basalt::ScriptComponent& component = Actor.AddComponent<Basalt::ScriptComponent>();
			component.Script = Script;
			component.Properties["Name"] = "Actor";

			ScriptSessionSettings settings;
			CHECK_MESSAGE(Engine.BeginSession(settings).IsOk(), "the session starts");
			Engine.OnSceneStart(World);
		}
	};

	// A module on disk, the way a project carries one: a mounted folder and a file
	// the test can rewrite between two requires.
	struct MountedModule
	{
		Basalt::VirtualFileSystem FileSystem;
		std::filesystem::path Path;
	};

	MountedModule MountModule(const std::filesystem::path& directory, std::string_view source)
	{
		MountedModule mounted;
		mounted.Path = directory / "Scripts/Utils/Math.lua";
		CHECK_MESSAGE(FileSystem::CreateDirectories(mounted.Path.parent_path()).IsOk(), "the folder is made");
		CHECK_MESSAGE(FileSystem::WriteText(mounted.Path, std::string(source)).IsOk(), "the module is written");
		CHECK_MESSAGE(mounted.FileSystem.MountDirectory("assets", directory, false).IsOk(), "the folder is mounted");
		return mounted;
	}

	std::string Evaluate(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return std::string("<raised: ") + result.GetError().Message + ">";
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: hot reload")
	{
		Basalt::Testing::TestEnvironment Environment;
		const std::filesystem::path TempDirectory = Environment.GetTempDirectory();

		SUBCASE("a reload patches the class and keeps what the instance wrote")
		{
			Fixture fixture;
			fixture.Start();
			fixture.Engine.Update(0.016f);
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "count") == 1.0, "the first version runs");

			const Basalt::Result<void> done =
				fixture.Engine.ReloadClass(fixture.Script, CounterV2, "@Scripts/Counter_v2.lua", CounterV2Properties());
			CHECK_MESSAGE(done.IsOk(), "the reload takes");

			// The property v2 declares and the instance does not have arrives with its
			// default, which is section 9.4 step 3.4's first bullet.
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "Bonus") == 2.5, "a new property gets its default");

			fixture.Engine.Update(0.016f);
			// 101 rather than 100 is the proof: `count` was 1 when the class was
			// patched, and the patched class carried on from it.
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "count") == 101.0, "the field the instance wrote survived");

			const std::vector<std::string> log = ReadScriptLog(Basalt::Testing::ScriptLogOf(fixture.Engine, fixture.Actor));
			const std::string first = log.empty() ? std::string("<nothing>") : log.front();
			const std::string last = log.empty() ? std::string("<nothing>") : log.back();
			INFO("the log read " << first << " then " << last);
			CHECK_MESSAGE(first == "Actor.OnReload", "the reload's own callback ran");
			CHECK_MESSAGE(last == "Actor.OnUpdate", "and the new method is the one that runs");
		}

		SUBCASE("a property the instance already has keeps its value")
		{
			// v1's schema declares no `Bonus`, so the one the script writes is the
			// instance's own field -- and section 9.4 step 3.4 only fills in the ones
			// an instance does not have.
			Fixture fixture;
			fixture.Start("self.count = (self.count or 0) + 1 self.Bonus = 3");
			fixture.Engine.Update(0.016f);
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "Bonus") == 3.0, "the instance wrote a property no schema declared");

			REQUIRE(fixture.Engine.ReloadClass(fixture.Script, CounterV2, "@Scripts/Counter_v2.lua", CounterV2Properties()).IsOk());
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "Bonus") == 3.0, "the reload left it alone rather than defaulting it");
		}

		SUBCASE("a source that will not run keeps the class it replaces")
		{
			Fixture fixture;
			fixture.Start();
			fixture.Engine.Update(0.016f);
			REQUIRE(fixture.Engine.ReloadClass(fixture.Script, CounterV2, "@Scripts/Counter_v2.lua", CounterV2Properties()).IsOk());

			// Section 9.4 step 3.1: the diagnostics are logged and the old class stays,
			// so a script that does not compile keeps running what it had.
			Environment.ExpectLogError("Script", "syntax error", 1);
			const Basalt::Result<void> broken =
				fixture.Engine.ReloadClass(fixture.Script, "local Class = {} this is not lua", "@Scripts/Counter_broken.lua");
			CHECK_MESSAGE(broken.IsError(), "the broken source is refused");

			fixture.Engine.Update(0.016f);
			// 201: v1 left `count` at 1, the refused reload changed nothing, and the
			// class that was in place when the file broke is still the one running.
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "count") == 101.0, "the class that was running kept running");
		}

		SUBCASE("a reload un-faults the instances of its script")
		{
			Fixture fixture;
			fixture.Start();
			Environment.ExpectLogError("Script", "boom", 1);
			REQUIRE(fixture.Engine.ReloadClass(fixture.Script, CounterFaulting, "@Scripts/Counter_bad.lua").IsOk());
			fixture.Engine.Update(0.016f);
			CHECK_MESSAGE(fixture.Engine.GetFaultedEntities().size() == 1, "the error faulted the instance");

			// Section 9.3.1: only a reload of the script or a play restart un-faults
			// one, so the next frame runs nothing on it.
			fixture.Engine.Update(0.016f);
			CHECK_MESSAGE(std::isnan(FieldOf(fixture.Engine, fixture.Actor, "count")), "a faulted instance runs nothing");

			REQUIRE(fixture.Engine.ReloadClass(fixture.Script, CounterV2, "@Scripts/Counter_v2.lua", CounterV2Properties()).IsOk());
			CHECK_MESSAGE(!fixture.Engine.GetInstance(fixture.Actor)->IsFaulted(), "the reload cleared the fault");
			fixture.Engine.Update(0.016f);
			CHECK_MESSAGE(FieldOf(fixture.Engine, fixture.Actor, "count") == 100.0, "and the instance runs again");
		}

		SUBCASE("a required module is patched in place")
		{
			// Section 9.4 step 4's last line is the reason for patching rather than
			// replacing: a class that captured the module as a local keeps seeing the
			// table, so it has to see the new definition through it.
			const MountedModule mounted = MountModule(TempDirectory / "Modules", "return { Sum = function(a, b) return a + b end }");

			constexpr const char* watcher = R"LUA(
				local Module = require('Utils.Math')
				local Class = {}
				Class.Log = {}
				function Class:OnUpdate() self.Log[#self.Log + 1] = "sum=" .. tostring(Module.Sum(2, 3)) end
				return Class
			)LUA";
			const AssetHandle handle = AssetHandle(0x3100);
			auto watcherAsset = Basalt::CreateRef<Basalt::ScriptAsset>();
			// The importer is not what this subcase is about, so the schema and the
			// errors are empty rather than parsed in a scratch state that has no
			// `require` to run the top level with.
			watcherAsset->SetData(watcher, "@Scripts/Watcher.lua", {}, {});
			Basalt::AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = Basalt::AssetType::Script;
			metadata.Path = "Scripts/Watcher.lua";
			RecordingScriptAssets assets;

			ScriptEngine engine;
			Basalt::RuntimeContext context;
			context.Assets = &assets;
			context.Scripts = &engine;
			Scene world{ "Watcher" };
			CHECK_MESSAGE(world.OnRuntimeStart(context).IsOk(), "the scene starts");
			Entity actor = world.CreateEntity("Watcher");
			Basalt::ScriptComponent& component = actor.AddComponent<Basalt::ScriptComponent>();
			component.Script = handle;
			assets.Add(watcherAsset, std::move(metadata));

			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
			engine.OnSceneStart(world);

			engine.Update(0.016f);
			CHECK_MESSAGE(
				ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, actor)).front() == "sum=5", "the module the class captured works");

			CHECK_MESSAGE(
				FileSystem::WriteText(mounted.Path, "return { Sum = function(a, b) return a * b end }").IsOk(), "the module changes");
			CHECK_MESSAGE(engine.ReloadModule("Utils.Math").IsOk(), "the module reloads");

			engine.Update(0.016f);
			const std::vector<std::string> log = ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, actor));
			const std::string observed = log.empty() ? std::string("<nothing>") : log.back();
			INFO("the watcher's log read " << observed);
			CHECK_MESSAGE(observed == "sum=6", "and the class that captured it sees the new definition");
		}

		SUBCASE("a module that is not a table is dropped")
		{
			const MountedModule mounted = MountModule(TempDirectory / "Scalar", "return 42");

			ScriptEngine engine;
			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
			CHECK_MESSAGE(Evaluate(engine, "return tostring(require('Utils.Math'))") == "42", "a number is a module too");

			// Section 9.4 step 4's second case: no identity to keep, so the entry goes
			// and the next `require` reads the file again.
			CHECK_MESSAGE(engine.ReloadModule("Utils.Math").IsOk(), "the reload of a non-table drops it");
			CHECK_MESSAGE(Evaluate(engine, "return tostring(package.loaded['Utils.Math'] == nil)") == "true", "and the entry is gone");
			CHECK_MESSAGE(Evaluate(engine, "return tostring(require('Utils.Math'))") == "42", "the next require reads it again");
		}
	}
}
