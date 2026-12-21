// The play session: docs/design/09-Scripting.md section 9.3.1's owner of a running
// game, the start and stop order of docs/design/05-ECS-Scene.md sections 5.7.4 and
// 5.7.5, and the scene load of section 5.8.1 that a session performs after the
// frame.
//
// What is asserted here is the session's own contract -- one scene and one VM for
// the whole session, the VM begun before the scene and ended after it -- and not
// the callbacks a scene runs, which `Scene: runtime update order` covers.

#include "Basalt/Scene/RuntimeSession.h"

#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Physics/PhysicsSystem.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <memory>
#include <string>
#include <vector>

namespace
{
	// The recording manager of the shared helper, extended so that the session can also
	// resolve a scene asset: section 5.8.1's load reads the new scene out of the
	// session's asset manager. `RegisterAsset` is protected, which is why this is a
	// subclass rather than a call.
	class ScriptedSceneAssets final : public Basalt::Testing::RecordingScriptAssets
	{
	public:
		using Basalt::Testing::RecordingScriptAssets::RecordingScriptAssets;

		void AddScene(const Basalt::Ref<Basalt::SceneAsset>& scene, Basalt::AssetMetadata metadata)
		{
			RegisterAsset(scene, std::move(metadata));
		}
	};
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Scene: a play session owns its scripts")
	{
		Basalt::Testing::TestEnvironment env;
		Basalt::ComponentRegistry::Initialize();

		ScriptedSceneAssets assets;
		const Basalt::AssetHandle script = Basalt::Testing::AddRecordingScript(assets, Basalt::AssetHandle(0x51), "Session.lua");

		// The scene a session plays: the copy of this one, the way section 10.5.2 step 4
		// starts a session.
		auto editScene = std::make_shared<Basalt::Scene>("EditScene");
		Basalt::ScriptComponent& component = editScene->CreateEntity("Only").AddComponent<Basalt::ScriptComponent>();
		component.Script = script;
		component.Properties["Name"] = "Only";

		Basalt::RuntimeSessionOptions options;
		options.Assets = &assets;
		Basalt::RuntimeSession session(options);

		CHECK_MESSAGE(!session.IsRunning(), "a session that never started runs nothing");
		CHECK_MESSAGE(session.GetScene() == nullptr, "and holds no scene");

		const Basalt::Result<void> sceneless = session.Start(nullptr);
		CHECK_MESSAGE(sceneless.IsError(), "a session needs a scene");
		CHECK(sceneless.GetError().Code == Basalt::ErrorCode::InvalidArgument);

		REQUIRE_MESSAGE(session.Start(Basalt::Scene::Copy(editScene)).IsOk(), "the session starts");
		CHECK_MESSAGE(session.IsRunning(), "and runs the scene it was given");
		CHECK(session.GetScene() != editScene.get());
		CHECK(session.GetScene()->GetName() == "EditScene");

		// Section 9.3.1: the VM and the scene have one lifetime, so the engine the
		// session owns is the one the scene's instances were created in. The copy keeps
		// the UUIDs, which is what lets the instance be found in it.
		Basalt::Scripting::ScriptEngine& engine = session.GetScripts();
		CHECK(engine.IsSessionActive());
		Basalt::Entity played = session.GetScene()->FindEntityByName("Only");
		CHECK(played.IsValid());
		const std::vector<std::string> started = Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, played));
		const std::vector<std::string> Created{ "Only.OnCreate", "Only.OnEnable" };
		CHECK_MESSAGE(started == Created, "the scene started inside the session's own VM");

		// Section 9.3.1: one scene and one VM for the whole session.
		const Basalt::Result<void> twice = session.Start(std::make_shared<Basalt::Scene>("Second"));
		CHECK_MESSAGE(twice.IsError(), "a session runs one scene");
		CHECK(twice.GetError().Code == Basalt::ErrorCode::InvalidState);
		CHECK_MESSAGE(session.GetScene()->GetName() == "EditScene", "the first one is still the one that plays");

		// Section 5.8.1: a frame is the scene's update, so the callbacks the scene runs
		// are what the session's frames produce.
		const float fixedDt = session.GetScene()->GetTime().FixedDeltaTime;
		session.Update(Basalt::Timestep{ fixedDt * 2.0f });
		const std::vector<std::string> oneFrame = Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(engine, played));
		const std::vector<std::string> OneFrame{ "Only.OnCreate", "Only.OnEnable", "Only.OnFixedUpdate", "Only.OnFixedUpdate",
			"Only.OnUpdate", "Only.OnLateUpdate" };
		CHECK_MESSAGE(oneFrame == OneFrame, "one frame runs the two fixed steps and then the frame's callbacks");

		// Sections 5.7.5 and 9.3.6: the scene stops with its scripts alive and the VM
		// ends after it, so `OnDestroy` runs before the session is over.
		session.Stop();
		CHECK_MESSAGE(!session.IsRunning(), "the session runs nothing after a stop");
		CHECK_MESSAGE(session.GetScene() == nullptr, "and lets go of the scene");
		CHECK_MESSAGE(!engine.IsSessionActive(), "the VM ended with it");

		// Section 9.3.1: one engine for the whole session, so the same session starts
		// again with a fresh VM rather than a fresh engine.
		auto nextScene = std::make_shared<Basalt::Scene>("NextScene");
		Basalt::ScriptComponent& again = nextScene->CreateEntity("Again").AddComponent<Basalt::ScriptComponent>();
		again.Script = script;
		again.Properties["Name"] = "Again";
		REQUIRE_MESSAGE(session.Start(nextScene).IsOk(), "the session starts again");
		CHECK(session.GetScripts().IsSessionActive());
		Basalt::Entity againEntity = session.GetScene()->FindEntityByName("Again");
		const std::vector<std::string> restarted =
			Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(session.GetScripts(), againEntity));
		const std::vector<std::string> Restarted{ "Again.OnCreate", "Again.OnEnable" };
		CHECK_MESSAGE(restarted == Restarted, "the second run is a new VM, so the class records from the beginning");

		// Section 5.8.1's scene loads: a request recorded during the frame is answered
		// after it, by the same session, so the VM survives the swap.
		auto replacement = std::make_shared<Basalt::Scene>("Replacement");
		Basalt::ScriptComponent& secondScript = replacement->CreateEntity("Second").AddComponent<Basalt::ScriptComponent>();
		secondScript.Script = script;
		secondScript.Properties["Name"] = "Second";
		auto sceneAsset = std::make_shared<Basalt::SceneAsset>();
		sceneAsset->SetData(Basalt::SceneSerializer::Serialize(*replacement));
		Basalt::AssetMetadata sceneMetadata;
		sceneMetadata.Handle = Basalt::AssetHandle(0x52);
		sceneMetadata.Type = Basalt::AssetType::Scene;
		sceneMetadata.Path = "Scenes/Replacement.scene";
		assets.AddScene(sceneAsset, std::move(sceneMetadata));

		Basalt::Scene* const before = session.GetScene();
		before->RequestLoadScene(Basalt::AssetHandle(0x52));
		session.Update(Basalt::Timestep{ fixedDt });

		CHECK_MESSAGE(session.GetScene() != before, "the session swapped its scene");
		CHECK(session.GetScene()->GetName() == "Replacement");
		CHECK(session.GetScene()->IsRunning());
		Basalt::Entity loaded = session.GetScene()->FindEntityByName("Second");
		CHECK(loaded.IsValid());
		const std::vector<std::string> afterLoad =
			Basalt::Testing::ReadScriptLog(Basalt::Testing::ScriptLogOf(session.GetScripts(), loaded));
		// Section 5.8.1 step 3 starts the new scene with the same engine, so what a game
		// keeps between scenes survives. The class cache does not: section 9.3.6's stop
		// drops it, so the loaded scene runs the class chunk again and its recording
		// begins anew -- which is what tells a reloaded scene from one the session kept.
		const std::vector<std::string> Loaded{ "Second.OnCreate", "Second.OnEnable" };
		CHECK_MESSAGE(afterLoad == Loaded, "the loaded scene's class records from the beginning");

		session.Stop();
	}

	// Section 7.9 through 5.1.2: the project's `Settings.Physics` reaches the running
	// simulation. A play session hands the project's physics settings to the scene, and
	// the scene starts its physics system from them, so a project's gravity and layer
	// names drive the bodies rather than the engine defaults. A scene's own gravity
	// override still wins (section 5.1.2).
	TEST_CASE("Scene: the project physics settings reach the running simulation")
	{
		Basalt::Testing::TestEnvironment env;
		Basalt::ComponentRegistry::Initialize();

		// A project physics settings whose gravity and layer list differ from the
		// defaults, so a scene that ignored them would show the default gravity.
		Basalt::PhysicsSettings project;
		project.Gravity = glm::vec3{ 0.0F, -50.0F, 0.0F };
		project.FixedRate = 120;
		project.MaxFixedStepsPerFrame = 8;
		project.Layers = { "Default", "Static", "Characters", "Ghosts" };

		// The scene: one dynamic body on the Characters layer and one ghost on the
		// Ghosts layer. Both layers exist in the project's list, so neither warns about
		// an unknown layer.
		auto editScene = std::make_shared<Basalt::Scene>("PhysicsProject");
		Basalt::Entity box = editScene->CreateEntity("Box");
		box.AddComponent<Basalt::RigidBodyComponent>().Layer = "Characters";
		box.AddComponent<Basalt::BoxColliderComponent>();

		Basalt::RuntimeSessionOptions options;
		options.Physics = project;
		Basalt::RuntimeSession session(options);
		REQUIRE_MESSAGE(session.Start(Basalt::Scene::Copy(editScene)).IsOk(), "the session starts");

		Basalt::Scene& running = *session.GetScene();
		Basalt::PhysicsSystem* physics = running.GetPhysics();
		REQUIRE(physics != nullptr);

		// The project's gravity, fixed rate and layers are the scene's physics settings.
		CHECK(glm::all(glm::epsilonEqual(physics->GetGravity(), glm::vec3{ 0.0F, -50.0F, 0.0F }, 0.001F)));
		CHECK(physics->GetSettings().FixedRate == 120);
		CHECK(physics->GetSettings().MaxFixedStepsPerFrame == 8);
		CHECK(physics->GetSettings().Layers.size() == 4);

		// The scene's clock runs at the project's fixed rate: 1/120 s a step, and two
		// steps fit in a frame of 1/60 s.
		CHECK(glm::epsilonEqual(running.GetTime().FixedDeltaTime, 1.0F / 120.0F, 0.000001F));

		session.Stop();
	}

	// Section 5.1.2 over 7.9: a scene's own `Settings.Gravity` overrides the project's,
	// so a scene that sets a gravity runs with it even when the project set one.
	TEST_CASE("Scene: a scene gravity overrides the project physics gravity")
	{
		Basalt::Testing::TestEnvironment env;
		Basalt::ComponentRegistry::Initialize();

		Basalt::PhysicsSettings project;
		project.Gravity = glm::vec3{ 0.0F, -50.0F, 0.0F };

		auto editScene = std::make_shared<Basalt::Scene>("OverrideScene");
		editScene->CreateEntity("Box");
		// The scene's gravity override (section 5.1.2).
		Basalt::SceneSettings sceneSettings = editScene->GetSettings();
		sceneSettings.Gravity = glm::vec3{ 0.0F, -1.0F, 0.0F };
		editScene->SetSettings(sceneSettings);

		Basalt::RuntimeSessionOptions options;
		options.Physics = project;
		Basalt::RuntimeSession session(options);
		REQUIRE_MESSAGE(session.Start(Basalt::Scene::Copy(editScene)).IsOk(), "the session starts");

		Basalt::PhysicsSystem* physics = session.GetScene()->GetPhysics();
		REQUIRE(physics != nullptr);
		CHECK(glm::all(glm::epsilonEqual(physics->GetGravity(), glm::vec3{ 0.0F, -1.0F, 0.0F }, 0.001F)));

		session.Stop();
	}
}
