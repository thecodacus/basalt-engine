// Tests for the script lifecycle, docs/design/09-Scripting.md sections 9.3.4 to
// 9.3.7, driven through a running Scene.

#include "Basalt/Asset/Prefab.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <sol/sol.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace
{
	// The expectations are written out long-hand because a comma inside a brace
	// would split a doctest macro's arguments.
	std::vector<std::string> Start()
	{
		return { "First.OnCreate", "First.OnEnable" };
	}

	std::vector<std::string> FirstFrame()
	{
		return { "First.OnCreate", "First.OnEnable", "First.OnFixedUpdate", "First.OnUpdate", "First.OnLateUpdate", "Second.OnCreate",
			"Second.OnEnable" };
	}

	std::vector<std::string> Disabled()
	{
		return { "First.OnCreate", "First.OnEnable", "First.OnFixedUpdate", "First.OnUpdate", "First.OnLateUpdate", "Second.OnCreate",
			"Second.OnEnable", "First.OnDisable", "Second.OnFixedUpdate", "Second.OnUpdate", "Second.OnLateUpdate" };
	}

	std::vector<std::string> Destroyed()
	{
		return { "First.OnCreate", "First.OnEnable", "First.OnFixedUpdate", "First.OnUpdate", "First.OnLateUpdate", "Second.OnCreate",
			"Second.OnEnable", "First.OnDisable", "Second.OnFixedUpdate", "Second.OnUpdate", "Second.OnLateUpdate", "First.OnEnable",
			"First.OnFixedUpdate", "Second.OnFixedUpdate", "First.OnUpdate", "Second.OnUpdate", "First.OnLateUpdate", "Second.OnLateUpdate",
			"Second.OnDisable", "Second.OnDestroy" };
	}

	std::vector<std::string> Stopped()
	{
		return { "First.OnCreate", "First.OnEnable", "First.OnFixedUpdate", "First.OnUpdate", "First.OnLateUpdate", "Second.OnCreate",
			"Second.OnEnable", "First.OnDisable", "Second.OnFixedUpdate", "Second.OnUpdate", "Second.OnLateUpdate", "First.OnEnable",
			"First.OnFixedUpdate", "Second.OnFixedUpdate", "First.OnUpdate", "Second.OnUpdate", "First.OnLateUpdate", "Second.OnLateUpdate",
			"Second.OnDisable", "Second.OnDestroy", "First.OnDisable", "First.OnDestroy" };
	}

	std::vector<std::string> Healthy()
	{
		return { "First.OnCreate", "First.OnEnable", "First.OnFixedUpdate", "First.OnUpdate", "First.OnLateUpdate" };
	}

	// `RegisterAsset` is protected, so the one test that needs a prefab subclasses
	// the manager the way every real loader does.
	class SpawnAssets : public Basalt::Testing::RecordingScriptAssets
	{
	public:
		using Basalt::Testing::RecordingScriptAssets::RecordingScriptAssets;

		void AddPrefab(const Basalt::Ref<Basalt::Prefab>& prefab, Basalt::AssetMetadata metadata)
		{
			RegisterAsset(prefab, std::move(metadata));
		}
	};

	// A prefab whose root carries `script`, registered at `path`. A script cannot
	// write an asset-reference field through `AddComponent` -- section 9.5.3 refuses
	// it, because an asset belongs to the prefab that instantiates it -- so this is
	// the only way a script makes a *scripted* entity, and therefore the only way
	// section 13.3.2's row about an entity created during update can be tested from
	// Lua rather than from C++.
	void RegisterSpawnPrefab(
		SpawnAssets& assets, const Basalt::AssetHandle handle, const Basalt::AssetHandle script, const std::string& path)
	{
		Basalt::ComponentRegistry::Shutdown();
		Basalt::ComponentRegistry::Initialize();

		Basalt::Scene templateScene("SpawnTemplate");
		Basalt::Entity root = templateScene.CreateEntity("Spawned");
		Basalt::ScriptComponent& scriptComponent = root.AddComponent<Basalt::ScriptComponent>();
		scriptComponent.Script = script;
		scriptComponent.Properties["Name"] = "Spawned";

		Basalt::Json::Document entities = Basalt::SceneSerializer::SerializeEntities(templateScene, root);
		Basalt::Json::Document document = Basalt::Json::Document::object();
		document["Format"] = "Prefab";
		document["Version"] = 1;
		document["Root"] = root.GetUUID().ToString();
		document["Entities"] = std::move(entities);

		auto prefab = Basalt::CreateRef<Basalt::Prefab>();
		prefab->SetData(std::move(document), root.GetUUID());

		Basalt::AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = Basalt::AssetType::Prefab;
		metadata.Path = path;
		assets.AddPrefab(prefab, std::move(metadata));
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label, so it is selected
// by nothing.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: lifecycle order")
	{
		Basalt::Testing::TestEnvironment env;
		Basalt::Testing::RecordingScriptAssets assets;
		Basalt::RuntimeContext context;
		context.Assets = &assets;
		Basalt::Scripting::ScriptEngine engine;
		const Basalt::Scripting::ScriptSessionSettings settings{};
		context.Scripts = &engine;

		const Basalt::AssetHandle script = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0x11), "Life.lua");

		Basalt::Scene scene("Lifecycle");
		Basalt::Entity first = scene.CreateEntity("First");
		Basalt::ScriptComponent& firstScript = first.AddComponent<Basalt::ScriptComponent>();
		firstScript.Script = script;
		firstScript.Properties["Name"] = "First";

		CHECK_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
		CHECK_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

		// Section 9.3.4: OnCreate for every scripted entity and then OnEnable for
		// the active ones, for the whole scene before any frame runs.
		const sol::table log = Basalt::Testing::ScriptLogOf(engine, first);
		const std::vector<std::string> started = Start();
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == started, "the scene start order");

		// Section 9.3.5's runtime creation: an entity created at runtime gets its
		// instance when the scene next reconciles, at the end of that frame, so it
		// has already missed that frame's updates and gets its first OnUpdate in
		// the next one.
		Basalt::Entity second = scene.CreateEntity("Second");
		Basalt::ScriptComponent& secondScript = second.AddComponent<Basalt::ScriptComponent>();
		secondScript.Script = script;
		secondScript.Properties["Name"] = "Second";

		const Basalt::Timestep step{ 1.0f / 60.0f };
		scene.OnUpdateRuntime(step);
		const std::vector<std::string> firstFrame = FirstFrame();
		CHECK_MESSAGE(
			Basalt::Testing::ReadScriptLog(log) == firstFrame, "the frame updates the enabled instance, then the new entity is created");

		// Section 5.7.3 and 9.3.6: `SetActive` toggles the effective state, and
		// only this instance.
		first.SetActive(false);
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log).back() == "First.OnDisable", "deactivating disables");

		scene.OnUpdateRuntime(step);
		const std::vector<std::string> disabled = Disabled();
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == disabled, "a disabled instance gets no updates");

		first.SetActive(true);
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log).back() == "First.OnEnable", "activating enables");

		// Section 5.7.2's per-entity order: destroying an entity disables and
		// destroys it in the frame's destroy stage, after the stages that still
		// have to see it, and deepest first.
		scene.DestroyEntity(second);
		scene.OnUpdateRuntime(step);
		const std::vector<std::string> destroyed = Destroyed();
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == destroyed, "an entity destroyed while running is torn down");

		// Section 9.3.4: stopping the scene tears the rest down in reverse
		// creation order. The instances are gone afterwards, and the recording
		// table outlives them.
		scene.OnRuntimeStop();
		const std::vector<std::string> stopped = Stopped();
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == stopped, "the stop order");
		CHECK_MESSAGE(engine.GetInstance(first) == nullptr, "the instances are gone after the scene stops");
	}

	TEST_CASE("Scene: entities created during update start next frame")
	{
		Basalt::Testing::TestEnvironment env;
		SpawnAssets assets;
		Basalt::RuntimeContext context;
		context.Assets = &assets;
		Basalt::Scripting::ScriptEngine engine;
		const Basalt::Scripting::ScriptSessionSettings settings{};
		context.Scripts = &engine;

		// Section 9.3.5's runtime creation reached from a script rather than from
		// C++: the first entity's OnUpdate instantiates a prefab, so the same log
		// table shows both sides of the rule.
		const Basalt::AssetHandle parentScript = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0x31), "Parent.lua",
			"\tif self.Name == \"Parent\" and Class.Made == nil then\n"
			"\t\tClass.Made = Scene.Instantiate(\"Prefabs/Spawn.prefab\")\n"
			"\tend\n");
		const Basalt::AssetHandle childScript = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0x32), "Child.lua");
		RegisterSpawnPrefab(assets, Basalt::AssetHandle(0x33), childScript, "Prefabs/Spawn.prefab");

		Basalt::Scene scene("SpawnDuringUpdate");
		Basalt::Entity first = scene.CreateEntity("Parent");
		Basalt::ScriptComponent& firstScript = first.AddComponent<Basalt::ScriptComponent>();
		firstScript.Script = parentScript;
		firstScript.Properties["Name"] = "Parent";

		CHECK_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
		CHECK_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

		const sol::table log = Basalt::Testing::ScriptLogOf(engine, first);
		const std::vector<std::string> started{ "Parent.OnCreate", "Parent.OnEnable" };
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == started, "the scene start order");

		// The child's own class, and therefore its own recording table: a log lives
		// on the class table, so two classes running side by side never mix.
		const Basalt::Timestep step{ 1.0f / 60.0f };
		scene.OnUpdateRuntime(step);

		// The child exists and is addressable now, which is what a script that
		// spawns something and then configures it needs.
		const Basalt::Entity child = scene.FindEntityByName("Spawned");
		REQUIRE_MESSAGE(child.IsValid(), "the spawned entity was never named in the scene");
		REQUIRE_MESSAGE(engine.GetInstance(child) != nullptr, "the spawned entity has no script instance");

		const sol::table childLog = Basalt::Testing::ScriptLogOf(engine, child);

		// OnCreate and OnEnable run in the frame that spawned it, because the
		// reconcile happens at the end of that frame. What the child does not get is
		// that frame's updates: the stages have already been walked by the time it
		// exists, and running them for a brand-new entity would let a script read
		// half a frame of state no other entity has seen.
		// OnLateUpdate ran too. `Scene.Instantiate` builds the instance inside the
		// call rather than leaving it to the end-of-frame reconcile, so the entity
		// is a full instance by the time step 5 walks LateUpdate. Section 5.7.1
		// step 8's promise is about OnUpdate and holds: the first one is next
		// frame's. An entity made with `Scene.CreateEntity` instead reaches the
		// reconcile with no component-to-instance path of its own and gets neither.
		const std::vector<std::string> afterFirstFrame{ "Spawned.OnCreate", "Spawned.OnEnable", "Spawned.OnLateUpdate" };
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(childLog) == afterFirstFrame, "the child is created at the end of the frame");

		// The spawner itself ran exactly once, in the first frame.
		std::vector<std::string> parentAfterFirstFrame{ "Parent.OnCreate", "Parent.OnEnable" };
		parentAfterFirstFrame.push_back("Parent.OnFixedUpdate");
		parentAfterFirstFrame.push_back("Parent.OnUpdate");
		parentAfterFirstFrame.push_back("Parent.OnLateUpdate");
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == parentAfterFirstFrame, "the spawner ran in the frame it spawned in");

		// The child's first update is the second frame's.
		scene.OnUpdateRuntime(step);
		const std::vector<std::string> afterSecondFrame{ "Spawned.OnCreate", "Spawned.OnEnable", "Spawned.OnLateUpdate",
			"Spawned.OnFixedUpdate", "Spawned.OnUpdate", "Spawned.OnLateUpdate" };
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(childLog) == afterSecondFrame, "the child's first update is the second frame's");

		// Once, not once per frame: a class that spawned an entity every update
		// would leak one per frame, and the child's OnCreate is the only place that
		// would show.
		scene.OnUpdateRuntime(step);
		int spawnedCreations = 0;
		for (const std::string& entry : Basalt::Testing::ReadScriptLog(childLog))
			if (entry == "Spawned.OnCreate") ++spawnedCreations;
		CHECK_MESSAGE(spawnedCreations == 1, "the class spawned an entity more than once");
	}

	TEST_CASE("Scripting: error faults instance and game continues")
	{
		Basalt::Testing::TestEnvironment env;
		// Section 9.3.7 step 2: one Error tagged Script, carrying the file and the
		// line and then the traceback. Declared here so the harness does not fail
		// the case for the error the case is asking for.
		env.ExpectLogError("Script", "boom", 1);

		Basalt::Testing::RecordingScriptAssets assets;
		Basalt::RuntimeContext context;
		context.Assets = &assets;
		Basalt::Scripting::ScriptEngine engine;
		const Basalt::Scripting::ScriptSessionSettings settings{};
		context.Scripts = &engine;

		const Basalt::AssetHandle good = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0x21), "Good.lua");
		const Basalt::AssetHandle bad = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0x22), "Bad.lua",
			"\tClass.Tries = (Class.Tries or 0) + 1\n\tif Class.Tries == 1 then error(\"boom\") end");

		Basalt::Scene scene("LifecycleErrors");
		Basalt::Entity first = scene.CreateEntity("First");
		Basalt::ScriptComponent& firstScript = first.AddComponent<Basalt::ScriptComponent>();
		firstScript.Script = good;
		firstScript.Properties["Name"] = "First";
		Basalt::Entity second = scene.CreateEntity("Second");
		Basalt::ScriptComponent& secondScript = second.AddComponent<Basalt::ScriptComponent>();
		secondScript.Script = bad;
		secondScript.Properties["Name"] = "Second";

		CHECK_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
		CHECK_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

		const sol::table goodLog = Basalt::Testing::ScriptLogOf(engine, first);
		const sol::table badLog = Basalt::Testing::ScriptLogOf(engine, second);

		const Basalt::Timestep step{ 1.0f / 60.0f };
		scene.OnUpdateRuntime(step);

		// Steps 1 and 5: the raising instance is faulted, the game keeps running,
		// and the other script updates as if nothing happened.
		CHECK_MESSAGE(!engine.GetInstance(first)->IsFaulted(), "the healthy instance is not faulted");
		CHECK_MESSAGE(engine.GetInstance(second)->IsFaulted(), "the raising instance is faulted");
		const std::vector<std::string> healthy = Healthy();
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(goodLog) == healthy, "the healthy instance kept updating");

		// Step 4: a faulted instance gets no more callbacks.
		const std::size_t faultedCount = Basalt::Testing::ReadScriptLog(badLog).size();
		scene.OnUpdateRuntime(step);
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(badLog).size() == faultedCount, "the faulted instance is called no more");
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(goodLog).size() > faultedCount, "the healthy instance still runs");

		// The error was reported once, tagged Script, with the position in it.
		int reports = 0;
		bool hasPosition = false;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Error))
		{
			if (record.Message.find("boom") == std::string::npos) continue;
			++reports;
			hasPosition = hasPosition || record.Message.find("Bad.lua:") != std::string::npos;
		}
		CHECK_MESSAGE(reports == 1, "the error was reported once");
		CHECK_MESSAGE(hasPosition, "the report carries the file and the line");
	}
}
