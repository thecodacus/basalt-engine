// Tests for the script lifecycle, docs/design/09-Scripting.md sections 9.3.4 to
// 9.3.7, driven through a running Scene.

#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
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
