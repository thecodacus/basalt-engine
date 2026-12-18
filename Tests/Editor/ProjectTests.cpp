// Opening and closing a project, docs/design/10-Editor.md sections 10.1.1,
// 10.1.2 and 10.6.3: the editor opens a project and the project's startup scene
// with it, and a scene with unsaved changes is not thrown away by a quit that
// nobody was asked about.
//
// The quit refusal is the user-facing half of the undo stack's dirty flag: an
// agent, the command line and the file-exit path all pass Force, and the window
// close path is the only one that must be refused, because the alternative is
// losing work with no way back.

#include "Editor/Project/Project.h"

#include "Basalt/Core/Application.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Scene.h"
#include "Editor/Commands/EditorCommand.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"

#include <doctest.h>

#include <filesystem>
#include <memory>
#include <string>

using Basalt::Entity;
using Basalt::ErrorCode;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::Scope;
using Basalt::UUID;
using Basalt::Editor::CommandSource;
using Basalt::Editor::CreateEntityCommand;
using Basalt::Editor::EditorCommand;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::Project;
using Basalt::Json::Document;
using Basalt::Testing::EditorFixtureOptions;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// One mutation through the undo stack, which is what makes a scene dirty: the
	// scene holds the entity after the command and the stack knows how to take it
	// back out.
	Result<void> MakeOneEdit(EditorLayer& layer, Scene& scene, size_t entitiesBefore)
	{
		Document entityData = Document::object();
		entityData["ID"] = UUID{}.ToString();
		entityData["Name"] = "Edited by the test";
		entityData["Parent"] = nullptr;
		entityData["Components"] = Document::object();

		// UUID{} is a fresh random id, not the null one: the parent must be Invalid.
		Scope<EditorCommand> command = std::make_unique<CreateEntityCommand>(entityData, UUID::Invalid(), 0);
		const Result<uint64_t> executed =
			layer.GetContext().GetUndoStack().Execute(std::move(command), CommandSource::UI, layer.GetContext());
		if (!executed.IsOk()) return MakeError(executed.GetError().Code, "the command failed: {}", executed.GetError().Message);
		if (scene.GetEntityCount() != entitiesBefore + 1)
		{
			return MakeError(ErrorCode::ValidationFailed, "the entity did not reach the scene");
		}
		return {};
	}
} // namespace

TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: unsaved quit is refused without force")
{
	Start({});

	EditorLayer& layer = GetEditorLayer();
	EditorContext& context = layer.GetContext();
	Scene* editScene = context.GetEditScene();
	REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");
	CHECK_FALSE(context.GetUndoStack().IsDirty());

	CHECK_FALSE(Basalt::Application::Get().IsCloseRequested());

	// --- One undoable edit makes the scene dirty ---
	const size_t entitiesBefore = editScene->GetEntityCount();
	const Result<void> edited = MakeOneEdit(layer, *editScene, entitiesBefore);
	// The message outlives the macro: a temporary would dangle by the time doctest
	// prints it.
	const std::string editedMessage = edited.IsOk() ? std::string("the command executed") : edited.GetError().Message;
	REQUIRE_MESSAGE(edited.IsOk(), editedMessage.c_str());
	REQUIRE_MESSAGE(context.GetUndoStack().IsDirty(), "the stack reports unsaved changes");

	// --- Section 10.6.3: the refusal ---
	const Result<void> refused = layer.RequestQuit(false);
	CHECK_FALSE_MESSAGE(refused.IsOk(), "a quit that would lose work is refused");
	CHECK_MESSAGE(refused.GetError().Code == ErrorCode::InvalidState, "the refusal is InvalidState");

	// The editor is still running: a refused quit closes nothing.
	CHECK_MESSAGE(IsRunning(), "a refused quit leaves the editor running");
	CHECK_FALSE(Basalt::Application::Get().IsCloseRequested());
	Tick(1);
	CHECK_MESSAGE(context.GetUndoStack().IsDirty(), "the scene is still dirty");

	// --- Section 10.6.3: Force discards the changes and quits ---
	CHECK_MESSAGE(layer.RequestQuit(true).IsOk(), "Force discards the changes");
	CHECK_MESSAGE(Basalt::Application::Get().IsCloseRequested(), "the application was asked to close");
}

TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: opening a project opens its startup scene")
{
	Start({});

	EditorLayer& layer = GetEditorLayer();
	EditorContext& context = layer.GetContext();
	Scene* editScene = context.GetEditScene();
	REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");

	// Section 10.2.3: Project::New writes Assets/Scenes/Main.scene and points
	// StartupScene at it, so opening the project opens that scene (10.1.1 step 6).
	const Project* project = context.GetActiveProject();
	REQUIRE_MESSAGE(project != nullptr, "the fixture has a project open");
	CHECK_MESSAGE(project->GetFile().StartupScene.IsValid(), "the skeleton names a startup scene");
	CHECK_MESSAGE(context.GetEditSceneHandle() == project->GetFile().StartupScene, "the edit scene is the startup scene");
	// The path is relative to the project's Assets directory, which is what the
	// metadata holds (04-AssetSystem.md section 4.2).
	CHECK_MESSAGE(context.GetEditScenePath() == std::filesystem::path("Scenes/Main.scene"),
		("the edit scene's path is the scene file's, got '" + Basalt::FileSystem::ToUtf8(context.GetEditScenePath()) + "'"));

	Scene& scene = *context.GetEditScene();
	CHECK_MESSAGE(scene.GetEntityCount() >= 3, "the startup scene holds the starter entities");
	CHECK_MESSAGE(scene.FindEntityByName("Main Camera").IsValid(), "the starter camera is there");
	CHECK_MESSAGE(scene.FindEntityByName("Directional Light").IsValid(), "the starter light is there");

	// --- Section 10.1.2: OpenScene replaces the edit scene ---
	const size_t before = scene.GetEntityCount();
	Entity extra = scene.CreateEntity("Not saved");
	CHECK(extra.IsValid());
	CHECK(scene.GetEntityCount() == before + 1);

	const UUID selected = extra.GetUUID();
	context.GetSelection().Select(selected);
	CHECK(context.GetSelection().GetCount() == 1);

	// One command makes the scene dirty, and section 10.6.3 then refuses to throw it
	// away without being told to.
	const Result<void> edited = MakeOneEdit(layer, scene, scene.GetEntityCount());
	const std::string editedMessage = edited.IsOk() ? std::string("the command executed") : edited.GetError().Message;
	REQUIRE_MESSAGE(edited.IsOk(), editedMessage.c_str());
	const Result<void> refused = layer.OpenScene(project->GetFile().StartupScene);
	CHECK_FALSE_MESSAGE(refused.IsOk(), "a dirty scene is not replaced without Force");
	CHECK_MESSAGE(refused.GetError().Code == ErrorCode::InvalidState, "the refusal is InvalidState");

	// Opening the startup scene again throws the unsaved entity away and clears the
	// selection, which named an entity of the scene that is going away.
	const Result<void> reopened = layer.OpenScene(project->GetFile().StartupScene, true);
	const std::string reopenedMessage = reopened.IsOk() ? std::string("OpenScene") : reopened.GetError().Message;
	CHECK_MESSAGE(reopened.IsOk(), reopenedMessage.c_str());
	CHECK_MESSAGE(context.GetSelection().GetCount() == 0, "opening a scene clears the selection");
	CHECK_MESSAGE(context.GetEditSceneHandle() == project->GetFile().StartupScene, "the identity follows the scene");
	CHECK_MESSAGE(context.GetEditScene() != editScene, "the edit scene is a new scene");
	CHECK_FALSE(context.GetEditScene()->FindEntityByUUID(selected).IsValid());

	// --- The refusals of section 10.1.2 ---
	// A handle that is not in the project is NotFound.
	const Result<void> missing = layer.OpenScene(UUID{}, true);
	CHECK_FALSE(missing.IsOk());
	CHECK(missing.GetError().Code == ErrorCode::NotFound);

	CHECK_MESSAGE(layer.StartPlay().IsOk(), "the session starts");
	const Result<void> playing = layer.OpenScene(project->GetFile().StartupScene, true);
	CHECK_FALSE(playing.IsOk());
	CHECK_MESSAGE(playing.GetError().Code == ErrorCode::InvalidState, "opening a scene while playing is refused");
	static_cast<void>(layer.StopPlay());

	// The entity the test created never went through a command, so the scene is
	// still clean and a quit needs no Force (section 10.6.3).
	CHECK_FALSE(context.GetUndoStack().IsDirty());
	CHECK_MESSAGE(layer.RequestQuit(false).IsOk(), "a clean scene quits without Force");
	CHECK(Basalt::Application::Get().IsCloseRequested());
}
