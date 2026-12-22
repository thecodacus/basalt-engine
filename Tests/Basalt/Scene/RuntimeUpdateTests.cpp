// Runtime update tests, docs/design/13-Testing.md section 13.3: the state
// machine of 05-ECS-Scene.md section 5.1.2, the runtime component hooks of
// section 5.7.1, the start and stop order of sections 5.7.4 and 5.7.5 and the
// frame order of section 5.8.1.
//
// The order and the "inactive entities get no updates" rule are asserted
// through the scene's stage trace: every stage records its own name and then
// the entities it would have visited. Where a subsystem now has a stage of its
// own -- scripting since M11, physics since M12 -- the case drives it for real
// instead, which is what section 5.7.1's hook case does.

#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <sol/sol.hpp>

#include <string>
#include <utility>
#include <vector>

namespace
{
	// An entity paired with the name its script records under.
	using BaselineScripted = std::pair<Basalt::Entity, const char*>;

	std::vector<std::string> Appended(std::vector<std::string> entries, const std::vector<std::string>& more)
	{
		entries.insert(entries.end(), more.begin(), more.end());
		return entries;
	}

	// Creation runs every callback of one instance before it moves to the next
	// (09-Scripting.md section 9.3.4).
	std::vector<std::string> PerEntity(const std::vector<const char*>& names, std::initializer_list<const char*> callbacks)
	{
		std::vector<std::string> entries;
		for (const char* name : names)
		{
			for (const char* callback : callbacks)
			{
				entries.emplace_back(std::string(name) + "." + callback);
			}
		}
		return entries;
	}

	// An update runs one callback for every instance before the next callback
	// (05-ECS-Scene.md section 5.8.1), so the recording is grouped by callback.
	std::vector<std::string> PerCallback(const std::vector<const char*>& names, std::initializer_list<const char*> callbacks)
	{
		std::vector<std::string> entries;
		for (const char* callback : callbacks)
		{
			for (const char* name : names)
			{
				entries.emplace_back(std::string(name) + "." + callback);
			}
		}
		return entries;
	}

	// The stage names in the order section 5.8.1 fixes, as the trace reports
	// them: one entry per stage, in order, with the entities of a stage after
	// its own entry.
	std::vector<Basalt::Scene::RuntimeStage> RecordedStages(const Basalt::Scene& scene)
	{
		std::vector<Basalt::Scene::RuntimeStage> stages;
		for (const Basalt::Scene::RuntimeStageRecord& record : scene.GetRuntimeStageTrace())
		{
			if (!record.Visited.IsValid())
			{
				stages.push_back(record.Stage);
			}
		}
		return stages;
	}

	// The entities one stage visited, in trace order.
	std::vector<Basalt::Entity> StageEntities(const Basalt::Scene& scene, Basalt::Scene::RuntimeStage stage)
	{
		std::vector<Basalt::Entity> entities;
		for (const Basalt::Scene::RuntimeStageRecord& record : scene.GetRuntimeStageTrace())
		{
			if (record.Stage == stage && record.Visited.IsValid())
			{
				entities.push_back(record.Visited);
			}
		}
		return entities;
	}

	// How many times one stage ran: a frame that takes no fixed step runs it
	// once, a frame that takes three runs it three times.
	uint32_t StageRuns(const Basalt::Scene& scene, Basalt::Scene::RuntimeStage stage)
	{
		uint32_t runs = 0;
		for (const Basalt::Scene::RuntimeStage stageRecord : RecordedStages(scene))
		{
			runs += stageRecord == stage ? 1u : 0u;
		}
		return runs;
	}

	// Starts a scene running in the mode a test asks for.
	void Start(Basalt::Scene& scene, bool deterministic)
	{
		Basalt::RuntimeContext context;
		context.Deterministic = deterministic;
		const Basalt::Result<void> started = scene.OnRuntimeStart(context);
		CHECK(started.IsOk());
	}

	// Runs `frames` runtime updates of `deltaTime` seconds each, clearing the
	// trace first so it holds exactly one frame (13-Testing.md section 13.2.5).
	void RunFrame(Basalt::Scene& scene, float deltaTime)
	{
		scene.ClearRuntimeStageTrace();
		scene.OnUpdateRuntime(Basalt::Timestep(deltaTime));
	}
}

TEST_SUITE("Unit")
{
	TEST_CASE("Scene: a transform written during play reaches the world matrices")
	{
		// Section 5.1.2's transform pass runs inside the runtime frame too, in the
		// Transforms stage: a script that moves an entity with no physics body
		// moves it in the scene and nowhere else unless this stage recomputes the
		// world matrices, and the renderer then draws the position the entity
		// started the frame at.
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TransformStageScene");
		const Basalt::Entity root = scene.CreateEntity("Root");
		const Basalt::Entity child = scene.CreateEntity("Child");
		CHECK(scene.SetParent(child, root).IsOk());
		Start(scene, /*deterministic=*/false);

		// What a script does from inside OnUpdate: write the local transforms.
		root.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3{ 1.0f, 2.0f, 3.0f };
		child.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3{ 0.0f, 1.0f, 0.0f };
		RunFrame(scene, 1.0f / 60.0f);

		// The cached matrices, which is what the render scene reads: Scene::
		// GetWorldTransform multiplies the chain up on demand and would answer
		// correctly whether or not this stage ran.
		const glm::vec3 rootPosition = glm::vec3(root.GetComponent<Basalt::WorldTransformComponent>().Matrix[3]);
		const glm::vec3 childPosition = glm::vec3(child.GetComponent<Basalt::WorldTransformComponent>().Matrix[3]);
		CHECK(rootPosition == glm::vec3{ 1.0f, 2.0f, 3.0f });
		// The child follows its parent, which is the part a half-applied pass gets
		// wrong: a parent moved without its children leaves them at the old world.
		CHECK(childPosition == glm::vec3{ 1.0f, 3.0f, 3.0f });
	}

	TEST_CASE("Scene: runtime stages run in order")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		scene.CreateEntity("Entity");
		Start(scene, /*deterministic=*/false);
		CHECK(scene.GetState() == Basalt::SceneState::Running);
		CHECK(scene.IsRunning());

		// A clamped 0.1 s frame is longer than the five fixed steps a frame may
		// take, so the loop runs to its ceiling and the accumulator keeps its
		// remainder below one step.
		scene.SetRuntimeStageTracing(true);
		RunFrame(scene, 0.1f);

		// The stages that run once per frame, Time first (section 5.8.1).
		const std::vector<Basalt::Scene::RuntimeStage> outsideStages = { Basalt::Scene::RuntimeStage::Time,
			Basalt::Scene::RuntimeStage::Update, Basalt::Scene::RuntimeStage::LateUpdate, Basalt::Scene::RuntimeStage::Transforms,
			Basalt::Scene::RuntimeStage::Destroy, Basalt::Scene::RuntimeStage::Audio, Basalt::Scene::RuntimeStage::Overlay };
		const std::vector<Basalt::Scene::RuntimeStage> loopStages = { Basalt::Scene::RuntimeStage::FixedUpdate,
			Basalt::Scene::RuntimeStage::PhysicsStep, Basalt::Scene::RuntimeStage::ContactEvents };

		// The frame is clamped to 0.1 s, which is longer than the five fixed steps a
		// frame may take, so the loop runs up to its ceiling. How many steps a
		// 0.1 s frame of 1/60 s is depends on the last bit of the accumulator, which
		// the accumulator test below pins down; what this frame pins down is that the
		// three stages inside the loop keep their order, every time round.
		const std::vector<Basalt::Scene::RuntimeStage> recorded = RecordedStages(scene);
		const uint32_t steps = StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate);
		CHECK_MESSAGE(steps >= 1u, "a 0.1 s frame took no fixed step");
		CHECK_MESSAGE(steps <= 5u, "a 0.1 s frame took more than the ceiling of fixed steps");

		std::vector<Basalt::Scene::RuntimeStage> expected;
		expected.push_back(Basalt::Scene::RuntimeStage::Time);
		for (uint32_t step = 0; step < steps; ++step)
		{
			expected.insert(expected.end(), loopStages.begin(), loopStages.end());
		}
		expected.insert(expected.end(), outsideStages.begin() + 1, outsideStages.end());
		CHECK_MESSAGE(recorded == expected, "the stages ran in the wrong order");

		// The stages outside the loop run once each (section 5.8.1).
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::Update) == 1u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::Overlay) == 1u);

		// The frame's clock (section 5.8.1 step 1): the clamped delta, its sum and
		// the frame count.
		CHECK(doctest::Approx(scene.GetTime().UnscaledDeltaTime).epsilon(1e-6) == 0.1f);
		CHECK(doctest::Approx(scene.GetTime().DeltaTime).epsilon(1e-6) == 0.1f);
		CHECK(scene.GetTime().FrameCount == 1u);
		CHECK(doctest::Approx(scene.GetTime().TimeSinceStart).epsilon(1e-6) == 0.1);
	}

	TEST_CASE("Scene: fixed steps follow the accumulator")
	{
		Basalt::Testing::TestEnvironment env;

		// An empty scene keeps the trace to one entry per stage, so counting stage
		// entries counts the fixed steps of the frame.
		Basalt::Scene scene("TestScene");
		Start(scene, /*deterministic=*/false);
		scene.SetRuntimeStageTracing(true);

		const float fixedDt = scene.GetTime().FixedDeltaTime;
		CHECK(fixedDt == doctest::Approx(1.0f / 60.0f).epsilon(1e-6));

		// Half a fixed step is not a step; the next frame's half makes one.
		RunFrame(scene, fixedDt * 0.5f);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate) == 0u);

		RunFrame(scene, fixedDt * 0.5f);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate) == 1u);

		// A frame far longer than the ceiling takes at most the ceiling's steps
		// (section 5.8.1 step 3.2), and warns about it.
		RunFrame(scene, 10.0f);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate) == 5u);

		int fallingBehind = 0;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Warn))
		{
			fallingBehind += record.Message.find("Simulation is falling behind") != std::string::npos ? 1 : 0;
		}
		CHECK(fallingBehind == 1);

		// The unscaled delta is clamped, so a ten second stall costs one frame of
		// 0.1 s of simulation (section 3.7).
		CHECK(doctest::Approx(scene.GetTime().UnscaledDeltaTime).epsilon(1e-6) == 0.1f);
	}

	TEST_CASE("Scene: runtime update order")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Testing::RecordingScriptAssets scriptAssets;
		Basalt::Scripting::ScriptEngine scripts;
		const Basalt::AssetHandle script = Basalt::Testing::AddRecordingScript(scriptAssets, Basalt::AssetHandle(0x41), "Order.lua");

		Basalt::Scene scene("UpdateOrder");
		Basalt::Entity only = scene.CreateEntity("Only");
		Basalt::ScriptComponent& component = only.AddComponent<Basalt::ScriptComponent>();
		component.Script = script;
		component.Properties["Name"] = "Only";

		Basalt::RuntimeContext context;
		// Not deterministic: a deterministic scene derives its delta from the fixed
		// rate, which would make every frame exactly one fixed step and this case
		// unable to ask for two.
		context.Deterministic = false;
		context.Assets = &scriptAssets;
		context.Scripts = &scripts;
		REQUIRE_MESSAGE(scripts.BeginSession({}).IsOk(), "the session starts");
		REQUIRE_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

		const float fixedDt = scene.GetTime().FixedDeltaTime;
		// A frame twice as long as a step, so every frame takes exactly two of
		// them and the recording shows where the fixed steps sit.
		const Basalt::Timestep step{ fixedDt * 2.0f };

		for (int frame = 0; frame < 2; ++frame)
		{
			// Section 5.8.1: the fixed-step loop runs two steps -- OnFixedUpdate
			// twice -- and then Update and LateUpdate once each, in that order.
			scene.OnUpdateRuntime(step);
		}

		const auto Recording = [&scripts, &only] { return Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(scripts, only)); };
		// Section 9.3.4: the callbacks of the whole scene run before any frame.
		const std::vector<std::string> expected = Appended(PerEntity({ "Only" }, { "OnCreate", "OnEnable" }),
			PerCallback({ "Only" },
				{ "OnFixedUpdate", "OnFixedUpdate", "OnUpdate", "OnLateUpdate", "OnFixedUpdate", "OnFixedUpdate", "OnUpdate",
					"OnLateUpdate" }));
		CHECK_MESSAGE(Recording() == expected, "two frames of two fixed steps each run in the order section 5.8.1 fixes");

		// Section 9.6.1's table gives OnFixedUpdate one argument and no other
		// callback one: the fixed step, not the frame.
		CHECK(Basalt::Testing::FixedDeltaOf(scripts, only) == doctest::Approx(fixedDt));

		scene.OnRuntimeStop();
	}

	TEST_CASE("Scene: inactive entities receive no updates")
	{
		Basalt::Testing::TestEnvironment env;

		// The scene starts with a script engine attached, so this case can assert
		// the callbacks of 09-Scripting.md section 9.3.6 on the same entities the
		// stage trace asserts about. Both outlive the scene, which holds a pointer
		// to the engine in its runtime context.
		Basalt::Testing::RecordingScriptAssets scriptAssets;
		Basalt::Scripting::ScriptEngine scripts;

		Basalt::Scene scene("TestScene");
		Basalt::Entity parent = scene.CreateEntity("Parent");
		Basalt::Entity childA = scene.CreateEntity("ChildA", parent);
		Basalt::Entity childB = scene.CreateEntity("ChildB", parent);

		const Basalt::AssetHandle script = Basalt::Testing::AddRecordingScript(scriptAssets, Basalt::AssetHandle(0x31), "Inactive.lua");
		for (BaselineScripted scripted : {
				 std::pair<Basalt::Entity, const char*>{ parent, "Parent" },
                   { childA, "ChildA" },
                   { childB, "ChildB" }
        })
		{
			Basalt::ScriptComponent& component = scripted.first.AddComponent<Basalt::ScriptComponent>();
			component.Script = script;
			component.Properties["Name"] = scripted.second;
		}

		Basalt::RuntimeContext context;
		context.Deterministic = true;
		context.Assets = &scriptAssets;
		context.Scripts = &scripts;
		REQUIRE_MESSAGE(scripts.BeginSession({}).IsOk(), "the session starts");
		REQUIRE_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");
		scene.SetRuntimeStageTracing(true);

		// The scripted form of the same rule: the children of an inactive parent
		// get no callbacks, and re-activation calls OnEnable on all of them
		// (09-Scripting.md section 9.3.6).
		RunFrame(scene, 1.0f / 60.0f);
		// The recording is read into a vector at every step rather than held as a
		// sol::table: a held reference is unreffed from the VM it came from, and a
		// table that outlives the session that owns it is a use-after-free.
		const auto Recording = [&scripts, &parent]
		{ return Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(scripts, parent)); };
		const std::vector<const char*> names{ "Parent", "ChildA", "ChildB" };
		const std::vector<std::string> enabled =
			Appended(PerEntity(names, { "OnCreate", "OnEnable" }), PerCallback(names, { "OnFixedUpdate", "OnUpdate", "OnLateUpdate" }));
		CHECK_MESSAGE(Recording() == enabled, "the scripted subtree was created, enabled and updated");

		parent.SetActive(false);
		const std::vector<std::string> disabled = Appended(enabled, PerEntity(names, { "OnDisable" }));
		CHECK_MESSAGE(Recording() == disabled, "deactivating the parent disables the subtree, in pre-order");

		// Two frames with the parent inactive: nothing at all is recorded.
		for (int frame = 0; frame < 2; ++frame)
		{
			RunFrame(scene, 1.0f / 60.0f);
		}
		CHECK_MESSAGE(Recording() == disabled, "a deactivated subtree gets no updates");

		parent.SetActive(true);
		RunFrame(scene, 1.0f / 60.0f);
		const std::vector<std::string> reactivated = Appended(
			Appended(disabled, PerEntity(names, { "OnEnable" })), PerCallback(names, { "OnFixedUpdate", "OnUpdate", "OnLateUpdate" }));
		CHECK_MESSAGE(Recording() == reactivated, "re-activation enables the subtree again");

		// The stage trace of the same rule: an inactive entity is out of every
		// stage, and re-activation puts it and its subtree back.
		RunFrame(scene, 1.0f / 60.0f);

		// While active, every stage visits all three, in creation order
		// (section 5.8.2 rule 1).
		const std::vector<Basalt::Entity> active = StageEntities(scene, Basalt::Scene::RuntimeStage::Update);
		CHECK(active.size() == 3u);
		CHECK(active[0] == parent);
		CHECK(active[1] == childA);
		CHECK(active[2] == childB);

		// An inactive parent takes its whole subtree out of every stage
		// (section 5.7.3: inactive entities get no script callbacks).
		parent.SetActive(false);
		CHECK_FALSE(childB.IsActive());

		for (int frame = 0; frame < 3; ++frame)
		{
			RunFrame(scene, 1.0f / 60.0f);
			CHECK(StageEntities(scene, Basalt::Scene::RuntimeStage::Update).empty());
			CHECK(StageEntities(scene, Basalt::Scene::RuntimeStage::FixedUpdate).empty());
			CHECK(StageEntities(scene, Basalt::Scene::RuntimeStage::Audio).empty());
		}

		// Re-activation puts them all back, the subtree included.
		parent.SetActive(true);
		RunFrame(scene, 1.0f / 60.0f);

		const std::vector<Basalt::Entity> reactivatedEntities = StageEntities(scene, Basalt::Scene::RuntimeStage::Update);
		CHECK(reactivatedEntities.size() == 3u);
		CHECK(reactivatedEntities[0] == parent);
		CHECK(reactivatedEntities[2] == childB);

		// The scene stops before the session does, so the instances are torn down
		// while the engine that owns them is still alive.
		scene.OnRuntimeStop();
		scripts.EndSession();
	}

	TEST_CASE("Scene: pause freezes time and step resumes it")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Start(scene, /*deterministic=*/false);
		scene.SetRuntimeStageTracing(true);

		const float fixedDt = scene.GetTime().FixedDeltaTime;

		// A paused frame runs, with DeltaTime frozen to 0 (section 5.8.1 step 1)
		// and only the PausedUpdate scripts, then the time-independent stages.
		scene.SetPaused(true);
		CHECK(scene.GetState() == Basalt::SceneState::Paused);
		CHECK(scene.IsRunning());

		RunFrame(scene, 0.05f);
		CHECK(scene.GetTime().DeltaTime == 0.0f);
		CHECK(doctest::Approx(scene.GetTime().UnscaledDeltaTime).epsilon(1e-6) == 0.05f);
		CHECK(scene.GetTime().FrameCount == 1u);
		CHECK(scene.GetTime().TimeSinceStart == 0.0);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::PausedScripts) == 1u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::Update) == 0u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate) == 0u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::Transforms) == 1u);

		// Step runs paused frames as if they were not paused (section 5.1.2). Every
		// frame starts a fresh trace, so what is left is the last stepped frame: it
		// ran like a running one, pause stages and all.
		scene.Step(3);
		CHECK(scene.GetTime().FrameCount == 4u);
		CHECK(scene.GetTime().TimeSinceStart == doctest::Approx(3.0 * fixedDt));
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::Update) == 1u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::PausedScripts) == 0u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate) == 1u);

		// Resuming makes the next frame a normal one.
		scene.SetPaused(false);
		CHECK(scene.GetState() == Basalt::SceneState::Running);
		RunFrame(scene, fixedDt);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::PausedScripts) == 0u);
		CHECK(StageRuns(scene, Basalt::Scene::RuntimeStage::FixedUpdate) == 1u);
	}

	TEST_CASE("Scene: stop clears the queue and the pending load")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::Entity entity = scene.CreateEntity("Entity");
		Start(scene, /*deterministic=*/false);

		// Section 5.7.2 step 3 queues the destroy for the end of the frame.
		scene.DestroyEntity(entity);
		CHECK_FALSE(entity.IsValid());
		CHECK(scene.GetEntityCount() == 1);

		// A scene load request waits for the session (section 5.8.1).
		const Basalt::Result<Basalt::UUID> parsed = Basalt::UUID::FromString("0000000000000001");
		CHECK(parsed.IsOk());
		const Basalt::UUID sceneAsset = parsed.GetValue();
		scene.RequestLoadScene(sceneAsset);
		CHECK(scene.ConsumePendingSceneLoad() == sceneAsset);
		CHECK(!scene.ConsumePendingSceneLoad().IsValid());

		// Stopping destroys what the queue still holds without callbacks
		// (section 5.7.5 step 4) and puts the scene back in Edit.
		scene.OnRuntimeStop();
		CHECK(scene.GetState() == Basalt::SceneState::Edit);
		CHECK_FALSE(scene.IsRunning());
		CHECK(scene.GetEntityCount() == 0);
		CHECK(scene.GetRootEntities().empty());
		CHECK_FALSE(entity.IsValid());

		// Stopping an Edit scene does nothing, so the destructor can call it
		// unconditionally (section 5.1.2).
		scene.OnRuntimeStop();
		CHECK(scene.GetState() == Basalt::SceneState::Edit);

		// A scene that is still running when it dies is stopped first: the entity
		// count of a scene destroyed here is simply gone, and the same holds for a
		// queued destroy.
		{
			Basalt::Scene running("Running");
			running.CreateEntity("Entity");
			Start(running, /*deterministic=*/true);
			CHECK(running.GetState() == Basalt::SceneState::Running);
		}
	}

	TEST_CASE("Scene: edit destroys immediately and the editor updates transforms")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::Entity root = scene.CreateEntity("Root");
		Basalt::Entity child = scene.CreateEntity("Child", root);

		// Section 5.7.2: only a running scene defers, so in Edit the subtree is
		// gone as soon as DestroyEntity returns.
		scene.DestroyEntity(root);
		CHECK_FALSE(child.IsValid());
		CHECK(scene.GetEntityCount() == 0);
		CHECK(scene.GetRootEntities().empty());
		scene.FlushDestroyQueue(); // nothing queued, so nothing happens
		CHECK(scene.GetEntityCount() == 0);

		// The editor's frame runs the transform pass only (section 5.1.2): the
		// world matrix is current without any runtime state.
		Basalt::Entity moved = scene.CreateEntity("Moved");
		moved.GetComponent<Basalt::TransformComponent>().Translation = { 2.0f, 0.0f, 0.0f };
		scene.OnUpdateEditor(Basalt::Timestep(1.0f / 60.0f));
		CHECK(doctest::Approx(scene.GetWorldTransform(moved)[3].x).epsilon(1e-5) == 2.0f);

		// An Edit scene ignores runtime frames: no clock, no stages. The count is read
		// after the editor's own frame rather than compared against zero, because the
		// editor's frame does advance the clock -- that is what 06-Renderer.md section
		// 6.10.3's adaptation integrates over -- so what this checks is that
		// OnUpdateRuntime adds nothing of its own.
		const uint64_t framesBeforeRuntimeFrame = scene.GetTime().FrameCount;
		CHECK(framesBeforeRuntimeFrame == 1u);
		scene.OnUpdateRuntime(Basalt::Timestep(1.0f / 60.0f));
		CHECK(scene.GetTime().FrameCount == framesBeforeRuntimeFrame);
		CHECK(scene.GetRuntimeContext().Scripts == nullptr);
	}

	// 06-Renderer.md section 6.10.3's adaptation is driven by RenderScene::DeltaTime,
	// and BuildRenderScene publishes the scene's clock as that delta. An edit scene
	// whose clock never moved would therefore hold the exposure at the initial 1 for
	// the whole session, so OnUpdateEditor advances it even though it runs no stage.
	TEST_CASE("Scene: the editor's frame advances the clock the renderer reads")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::Scene scene("TestScene");
		Basalt::RenderScene renderScene;
		scene.BuildRenderScene(renderScene, nullptr, 320, 180);
		CHECK(renderScene.DeltaTime == 0.0f);

		for (int frame = 0; frame < 10; ++frame)
		{
			scene.OnUpdateEditor(Basalt::Timestep(1.0f / 60.0f));
		}

		CHECK(doctest::Approx(scene.GetTime().UnscaledDeltaTime).epsilon(1e-6) == 1.0f / 60.0f);
		CHECK(scene.GetTime().FrameCount == 10u);
		CHECK(doctest::Approx(scene.GetTime().UnscaledTimeSinceStart).epsilon(1e-5) == 10.0f / 60.0f);

		scene.BuildRenderScene(renderScene, nullptr, 320, 180);
		CHECK_MESSAGE(doctest::Approx(renderScene.DeltaTime).epsilon(1e-6) == 1.0f / 60.0f,
			"BuildRenderScene published a DeltaTime of " << renderScene.DeltaTime << ", so the exposure adaptation cannot move");
	}

	// 05-ECS-Scene.md section 5.7.1: a component added to or removed from an entity
	// of a running scene builds or takes down that entity's runtime state. Physics is
	// the branch that is observable without a callback: a collider alone is the
	// implicit static body of 07-Physics.md section 7.3.1 and does not fall, and the
	// same entity starts falling once a RigidBody arrives and the hook recreates the
	// body -- which is the difference between "the hook ran" and "it did not".
	TEST_CASE("Scene: runtime component hooks build physics state")
	{
		Basalt::Testing::TestEnvironment env;
		Basalt::ComponentRegistry::Shutdown();
		Basalt::ComponentRegistry::Initialize();

		Basalt::Scene scene("HookScene");
		Basalt::Entity entity = scene.CreateEntity("Box");
		entity.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 5.0f, 0.0f);

		CHECK_MESSAGE(scene.OnRuntimeStart({}).IsOk(), "the scene starts");
		Basalt::PhysicsSystem* const physics = scene.GetPhysics();
		REQUIRE_MESSAGE(physics != nullptr, "the scene owns no physics system");
		CHECK_MESSAGE(!physics->HasBody(entity), "an entity with no physics components has no body");

		const Basalt::Timestep step{ 1.0f / 60.0f };

		entity.AddComponent<Basalt::BoxColliderComponent>();
		REQUIRE_MESSAGE(physics->HasBody(entity), "adding a collider created no body");
		for (int frame = 0; frame < 30; ++frame)
			scene.OnUpdateRuntime(step);
		CHECK_MESSAGE(
			entity.GetComponent<Basalt::TransformComponent>().Translation.y > 4.9f, "the implicit static body moved, so it is not static");

		entity.AddComponent<Basalt::RigidBodyComponent>();
		CHECK_MESSAGE(physics->HasBody(entity), "the RigidBody added a second body or none at all");
		for (int frame = 0; frame < 30; ++frame)
			scene.OnUpdateRuntime(step);
		CHECK_MESSAGE(entity.GetComponent<Basalt::TransformComponent>().Translation.y < 4.9f,
			"the recreated body did not fall, so adding the RigidBody recreated nothing");

		// Section 5.7.1's removal rule: recreate while another physics component
		// remains, destroy the body once none do.
		entity.RemoveComponent<Basalt::RigidBodyComponent>();
		CHECK_MESSAGE(physics->HasBody(entity), "removing the RigidBody destroyed the collider's body");
		entity.RemoveComponent<Basalt::BoxColliderComponent>();
		CHECK_MESSAGE(!physics->HasBody(entity), "removing the last physics component left a body behind");
	}
}
