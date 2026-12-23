// Play mode's scene isolation, docs/design/10-Editor.md section 10.5: what the
// game plays is a copy, so stopping leaves the edit scene exactly as the editor
// left it, and the state machine of section 10.5.1 refuses the transitions that
// do not apply.
//
// The isolation is the whole point of the copy: a play session that moves an
// entity, adds one and destroys another must not be able to reach the scene the
// user is editing. The test therefore writes the edit scene down before the
// session, mutates the copy hard while the session runs, and compares the two
// after Stop.

#include "Basalt/Core/Base.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Editor/Commands/CommandUtils.h"
#include "Editor/Commands/ProjectCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/PlaySession.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <string>

using Basalt::Entity;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::UUID;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::PlaySessionOptions;
using Basalt::Editor::PlayState;
using Basalt::Editor::Project;
using Basalt::Editor::SceneContext;
using Basalt::Json::Document;
using Basalt::Testing::EditorFixtureOptions;
using Basalt::Testing::EditorTemplate;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// The serialized edit scene, as a string: two scenes that serialize to the same
	// document are the same scene as far as the editor and the user are concerned.
	std::string Snapshot(const Scene& scene)
	{
		return Basalt::SceneSerializer::Serialize(scene).dump();
	}

	// A hierarchy the play session can be pointed at: a root with a transform and a
	// tag, a child under it, and a second root the session destroys.
	struct EditSceneContent
	{
		UUID Root;
		UUID Child;
		UUID Doomed;
	};

	EditSceneContent BuildContent(Scene& scene)
	{
		Entity root = scene.CreateEntity("Root");
		root.GetOrAddComponent<Basalt::TransformComponent>().Translation = { 1.0f, 2.0f, 3.0f };
		root.GetOrAddComponent<Basalt::TagComponent>().Tag = "Root";

		Entity child = scene.CreateEntity("Child");
		CHECK(child.IsValid());
		child.GetOrAddComponent<Basalt::TransformComponent>().Translation = { 0.0f, 1.0f, 0.0f };
		CHECK(scene.SetParent(child, root).IsOk());

		Entity doomed = scene.CreateEntity("Doomed");
		doomed.GetOrAddComponent<Basalt::TransformComponent>().Translation = { 9.0f, 0.0f, 0.0f };

		// The world transforms the editor shows are current before the session starts,
		// so a change the runtime makes to a child cannot be confused with one the
		// editor never computed.
		Basalt::TransformSystem::Update(scene);

		return EditSceneContent{ root.GetUUID(), child.GetUUID(), doomed.GetUUID() };
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: play stop leaves edit scene unchanged")
	{
		const EditorFixtureOptions options;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");
		CHECK(context.GetPlayState() == PlayState::Edit);

		const EditSceneContent content = BuildContent(*editScene);
		context.GetSelection().Select(content.Child);
		context.GetSelection().Select(content.Doomed, Basalt::Editor::SelectionMode::Add);
		CHECK(context.GetSelection().GetCount() == 2);

		const uint32_t entitiesBefore = editScene->GetEntityCount();
		const std::string before = Snapshot(*editScene);

		// --- Section 10.5.1: the transitions that do not apply are refused ---
		CHECK_FALSE(layer.PausePlay().IsOk());
		CHECK_FALSE(layer.ResumePlay().IsOk());
		CHECK_FALSE(layer.StepPlay(1).IsOk());
		CHECK_FALSE(layer.StopPlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Edit);

		// --- StartPlay ---
		const Result<void> started = layer.StartPlay();
		REQUIRE_MESSAGE(started.IsOk(), (started.IsOk() ? std::string("StartPlay") : started.GetError().Message).c_str());
		CHECK(context.GetPlayState() == PlayState::Playing);
		CHECK_FALSE(layer.StartPlay(PlaySessionOptions{}).IsOk());

		Scene* runtime = context.GetRuntimeScene().get();
		REQUIRE_MESSAGE(runtime != nullptr, "a session has a runtime scene");
		CHECK_MESSAGE(runtime != editScene, "the runtime scene is a copy, not the edit scene");
		CHECK(context.GetActiveScene() == runtime);
		CHECK(context.GetScene(SceneContext::Play) == runtime);
		CHECK(context.GetScene(SceneContext::Edit) == editScene);
		CHECK(runtime->GetEntityCount() == entitiesBefore);

		// Section 10.1.2: the selection survives the copy because UUIDs do.
		CHECK(context.GetSelection().GetCount() == 2);
		CHECK_MESSAGE(runtime->FindEntityByUUID(content.Root).IsValid(), "the copy keeps the UUIDs");

		// --- The session mutates its own scene ---
		Entity runtimeRoot = runtime->FindEntityByUUID(content.Root);
		REQUIRE_MESSAGE(runtimeRoot.IsValid(), "the copied root exists");
		runtimeRoot.GetComponent<Basalt::TransformComponent>().Translation = { 100.0f, 200.0f, 300.0f };
		Entity added = runtime->CreateEntity("Runtime only");
		CHECK(added.IsValid());
		runtime->DestroyEntity(added);
		runtime->DestroyEntity(runtime->FindEntityByUUID(content.Doomed));

		Tick(3);
		CHECK(context.GetPlayState() == PlayState::Playing);
		CHECK_MESSAGE(runtime->FindEntityByUUID(content.Doomed).IsValid() == false, "the destroy the session made happened in the copy");

		// --- Pause, step and resume ---
		REQUIRE(layer.PausePlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Paused);
		// Section 10.5.2: pausing an already paused session succeeds and changes nothing.
		REQUIRE(layer.PausePlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Paused);

		REQUIRE(layer.StepPlay(3).IsOk());
		CHECK(context.GetPendingStepFrames() == 3);
		// Section 10.5.1: stepping from a running session pauses it first.
		REQUIRE(layer.ResumePlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Playing);
		CHECK(context.GetPendingStepFrames() == 0);
		REQUIRE(layer.PausePlay().IsOk());
		REQUIRE(layer.StepPlay(2).IsOk());
		CHECK(context.GetPendingStepFrames() == 2);
		Tick(1);
		CHECK(context.GetPendingStepFrames() == 1);
		Tick(1);
		CHECK(context.GetPendingStepFrames() == 0);
		// Section 10.5.1's range.
		CHECK_FALSE(layer.StepPlay(0).IsOk());
		CHECK_FALSE(layer.StepPlay(100001).IsOk());

		// --- StopPlay ---
		REQUIRE(layer.StopPlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Edit);
		CHECK(context.GetRuntimeScene() == nullptr);
		CHECK(context.GetActiveScene() == editScene);
		CHECK_FALSE(layer.StopPlay().IsOk());

		// --- The edit scene is what it was ---
		CHECK_MESSAGE(Snapshot(*editScene) == before, "stopping play changed the edit scene");
		CHECK(editScene->GetEntityCount() == entitiesBefore);
		CHECK_MESSAGE(editScene->FindEntityByUUID(content.Doomed).IsValid(), "the session's destroy did not reach the edit scene");
		CHECK_MESSAGE(editScene->FindEntityByName("Runtime only").IsValid() == false, "the session's entity did not reach the edit scene");
		CHECK(context.GetSelection().GetCount() == 2);

		const Entity root = editScene->FindEntityByUUID(content.Root);
		REQUIRE_MESSAGE(root.IsValid(), "the edit scene's root survived");
		CHECK(root.GetComponent<Basalt::TransformComponent>().Translation == glm::vec3{ 1.0f, 2.0f, 3.0f });
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: play starts from the options and steps a paused session")
	{
		const EditorFixtureOptions options;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");

		// A moving entity: the session's frames are what would move it, and the edit
		// scene's own copy of the transform is what must not move.
		Entity mover = editScene->CreateEntity("Mover");
		mover.GetOrAddComponent<Basalt::TransformComponent>().Translation = { 0.0f, 0.0f, 0.0f };
		Basalt::TransformSystem::Update(*editScene);
		const std::string before = Snapshot(*editScene);
		const UUID moverId = mover.GetUUID();

		// Section 10.5.2 step 8: StartPaused enters Paused, so no frame runs until one is
		// asked for.
		const Result<void> started = layer.StartPlay(PlaySessionOptions{ .StartPaused = true });
		REQUIRE_MESSAGE(started.IsOk(), (started.IsOk() ? std::string("StartPlay") : started.GetError().Message).c_str());
		CHECK(context.GetPlayState() == PlayState::Paused);
		CHECK(context.GetPlayOptions().StartPaused);

		Scene* runtime = context.GetRuntimeScene().get();
		REQUIRE_MESSAGE(runtime != nullptr, "a paused session still has a runtime scene");

		// The runtime scene is running even though it is paused: section 10.5.1 starts it
		// and Paused only withholds the frames.
		REQUIRE(layer.StepPlay(1).IsOk());
		Tick(1);
		CHECK(context.GetPendingStepFrames() == 0);

		// The step ran the runtime scene, and the edit scene was not touched.
		CHECK_MESSAGE(Snapshot(*editScene) == before, "stepping a paused session changed the edit scene");
		CHECK_MESSAGE(runtime->FindEntityByUUID(moverId).IsValid(), "the copy has the mover");

		REQUIRE(layer.StopPlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Edit);
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: a stepped frame advances the running scene by its own fixed step")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Project* project = context.GetActiveProject();
		REQUIRE_MESSAGE(project != nullptr, "the fixture opens a project");

		// Section 7.9: the project's Settings.Physics.FixedRate is the running scene's
		// fixed rate. 30 Hz is the low end of section 10.2.2's range, so a step that
		// ignored it would be off by a factor of two.
		Basalt::Json::Document physics = Basalt::Json::Document::object();
		physics["FixedRate"] = 30;

		Basalt::Json::Document settings = Basalt::Editor::MakeSettingsDocument(project->GetFile());
		settings["Settings"]["Physics"] = std::move(physics);
		Basalt::Json::Document changes = Basalt::Json::Document::object();
		changes["Settings"] = settings["Settings"];

		auto command = std::make_unique<Basalt::Editor::SetProjectSettingsCommand>(std::move(settings), std::move(changes));
		const Result<uint64_t> pushed = Basalt::Editor::PushCommand(context, std::move(command), Basalt::Editor::CommandSource::UI);
		const std::string failureMessage = pushed.IsOk() ? std::string() : pushed.GetError().Message;
		REQUIRE_MESSAGE(pushed.IsOk(), failureMessage.c_str());

		const Result<void> started = layer.StartPlay(PlaySessionOptions{ .StartPaused = true });
		REQUIRE_MESSAGE(started.IsOk(), (started.IsOk() ? std::string("StartPlay") : started.GetError().Message).c_str());

		Scene* runtime = context.GetRuntimeScene().get();
		REQUIRE_MESSAGE(runtime != nullptr, "a paused session still has a runtime scene");
		CHECK_MESSAGE(
			runtime->GetTime().FixedDeltaTime == doctest::Approx(1.0F / 30.0F), "the scene runs at the project's rate, not at 1/60");

		// Section 10.1.1 step 5: a queued frame advances the scene by that step, so two
		// steps are two fixed steps of the project's own length.
		const double timeBefore = runtime->GetTime().TimeSinceStart;
		const uint64_t framesBefore = runtime->GetTime().FrameCount;
		REQUIRE(layer.StepPlay(2).IsOk());
		Tick(2);
		CHECK_MESSAGE(runtime->GetTime().FrameCount == framesBefore + 2, "both queued frames ran");
		CHECK_MESSAGE(runtime->GetTime().TimeSinceStart == doctest::Approx(timeBefore + 2.0F / 30.0F),
			"and each advanced the clock by one step of the project's rate");

		REQUIRE(layer.StopPlay().IsOk());
		CHECK(context.GetPlayState() == PlayState::Edit);
	}
}
