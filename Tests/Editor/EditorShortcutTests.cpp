// The editor's keyboard shortcuts, docs/design/10-Editor.md section 10.3.12: the
// ones that need no panel and no window, which EditorLayer handles from its key
// events. The viewport's gizmo keys (Q/W/E/R/T/G) live in the viewport panel and
// are not covered here.
//
// A key event is a plain event, so a headless editor takes one exactly as a real
// window does: the shortcut path runs whether or not ImGui exists.

#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/UnsavedChangesPrompt.h"

#include <doctest.h>
#include <imgui.h>

#include <string>

using Basalt::Entity;
using Basalt::KeyCode;
using Basalt::KeyModifiers;
using Basalt::KeyPressedEvent;
using Basalt::MeshComponent;
using Basalt::Scene;
using Basalt::TransformComponent;
using Basalt::Editor::EditorCamera;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::PlayState;
using Basalt::Editor::ViewportInput;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// An entity straight into the scene: the shortcut under test is what removes it,
	// so how it got there does not matter, and going through the undo stack would put
	// the stack in a state the assertions cannot talk about.
	void AddBox(Scene& scene, const char* name, float x)
	{
		Entity entity = scene.CreateEntity(name);
		entity.GetOrAddComponent<TransformComponent>().Translation = { x, 0.0f, 0.0f };
		entity.AddComponent<MeshComponent>();
		scene.NotifyTransformChanged(entity);
	}

	// The system clipboard is Dear ImGui's, and with no backend attached both of its
	// clipboard functions are null, so a headless test supplies a pair of its own: the
	// editor's copy lands in `g_Clipboard` and its paste reads back whatever the last
	// "program" left there.
	std::string g_Clipboard;

	void InstallFakeClipboard()
	{
		ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text)
		{ g_Clipboard = text != nullptr ? text : ""; };
		ImGui::GetPlatformIO().Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* { return g_Clipboard.c_str(); };
	}
} // namespace

TEST_SUITE_BEGIN("Editor");
TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the keyboard shortcuts select, delete, redo and save")
{
	Start({});

	EditorLayer& layer = GetEditorLayer();
	EditorContext& context = layer.GetContext();
	Scene* editScene = context.GetEditScene();
	REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");

	const size_t entitiesBefore = editScene->GetEntityCount();
	AddBox(*editScene, "Shortcut A", 2.0f);
	AddBox(*editScene, "Shortcut B", -3.0f);

	const auto press = [&layer](KeyCode key, KeyModifiers modifiers)
	{
		// OnEvent takes a non-const reference so a handler can mark it handled.
		KeyPressedEvent event(key, false, modifiers);
		layer.OnEvent(event);
	};

	SUBCASE("Ctrl+A selects every entity in the edit scene")
	{
		context.GetSelection().Clear();
		press(KeyCode::A, KeyModifiers::Control);
		CHECK_MESSAGE(context.GetSelection().GetCount() == editScene->GetEntityCount(), "every entity is selected");
		CHECK_MESSAGE(context.GetSelection().GetCount() > entitiesBefore, "the two new ones are in it");
	}

	SUBCASE("Delete removes the selection and both redo bindings put it back")
	{
		context.GetSelection().Set(
			{ editScene->FindEntityByName("Shortcut A").GetUUID(), editScene->FindEntityByName("Shortcut B").GetUUID() });
		REQUIRE(context.GetSelection().GetCount() == 2);

		press(KeyCode::Delete, KeyModifiers::None);
		CHECK_MESSAGE(editScene->GetEntityCount() == entitiesBefore, "both went");
		CHECK_MESSAGE(context.GetSelection().IsEmpty(), "and the selection followed them");
		CHECK_MESSAGE(context.GetUndoStack().CanUndo(), "one undo entry takes the whole delete back");

		press(KeyCode::Z, KeyModifiers::Control);
		CHECK(editScene->GetEntityCount() == entitiesBefore + 2);

		press(KeyCode::Y, KeyModifiers::Control);
		CHECK_MESSAGE(editScene->GetEntityCount() == entitiesBefore, "Ctrl+Y redoes");

		// Ctrl+Y consumed the redo, so there is one to spend again before the other
		// binding can be checked.
		press(KeyCode::Z, KeyModifiers::Control);
		CHECK(editScene->GetEntityCount() == entitiesBefore + 2);

		press(KeyCode::Z, KeyModifiers::Control | KeyModifiers::Shift);
		CHECK_MESSAGE(editScene->GetEntityCount() == entitiesBefore, "Ctrl+Shift+Z redoes too");
	}

	SUBCASE("Ctrl+S writes the scene and clears the dirty flag")
	{
		press(KeyCode::A, KeyModifiers::Control);
		press(KeyCode::Delete, KeyModifiers::None);
		CHECK_MESSAGE(context.GetUndoStack().IsDirty(), "the delete made the scene dirty");

		press(KeyCode::S, KeyModifiers::Control);
		CHECK_MESSAGE(!context.GetUndoStack().IsDirty(), "the save marked it clean");
	}

	SUBCASE("F frames the selection at the perspective view and resets it with none selected")
	{
		// Section 10.3.12: with a selection, F turns the view to the three-quarter angle
		// and frames the box; with none, it puts the view back at the default pose.
		context.GetCamera().SetPose(glm::vec3(6.0f, 2.0f, -8.0f), 20.0f, 140.0f, 12.0f);
		context.GetSelection().Clear();
		press(KeyCode::F, KeyModifiers::None);
		CHECK_MESSAGE(context.GetCamera().IsAnimating(), "an empty selection resets the view rather than doing nothing");
		for (int index = 0; index < 20; ++index)
			context.GetCamera().OnUpdate(Basalt::Timestep(1.0f / 60.0f), ViewportInput{});
		CHECK_MESSAGE(context.GetCamera().GetPosition().y == doctest::Approx(3.0f).epsilon(0.001f), "the view came back to the default");

		context.GetCamera().SetPose(glm::vec3(6.0f, 2.0f, -8.0f), 20.0f, 140.0f, 12.0f);
		context.GetSelection().Set({ editScene->FindEntityByName("Shortcut A").GetUUID() });
		press(KeyCode::F, KeyModifiers::None);
		CHECK_MESSAGE(context.GetCamera().IsAnimating(), "the camera starts its transition");
		for (int index = 0; index < 20; ++index)
			context.GetCamera().OnUpdate(Basalt::Timestep(1.0f / 60.0f), ViewportInput{});
		CHECK_MESSAGE(
			context.GetCamera().GetYaw() == doctest::Approx(45.0f).epsilon(0.001f), "the selection is framed at the perspective yaw");
		CHECK_MESSAGE(context.GetCamera().GetPitch() == doctest::Approx(-30.0f).epsilon(0.001f), "and at the perspective pitch");
	}
}

TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the clipboard shortcuts copy, paste and duplicate entities")
{
	Start({});

	EditorLayer& layer = GetEditorLayer();
	EditorContext& context = layer.GetContext();
	Scene* scene = context.GetEditScene();
	REQUIRE_MESSAGE(scene != nullptr, "an open project has an edit scene");

	ImGui::CreateContext();
	struct ClipboardGuard
	{
		~ClipboardGuard()
		{
			ImGui::DestroyContext();
			g_Clipboard.clear();
		}
	};
	ClipboardGuard clipboardGuard;
	InstallFakeClipboard();

	Entity root = scene->CreateEntity("Clipboard Root");
	root.AddComponent<MeshComponent>();
	Entity child = scene->CreateEntity("Clipboard Child");
	child.AddComponent<MeshComponent>();
	REQUIRE(scene->SetParent(child, root).IsOk());
	Entity other = scene->CreateEntity("Clipboard Other");
	other.AddComponent<MeshComponent>();

	// What the assertions count against: the scene as this case left it, before any
	// shortcut runs.
	const size_t baseline = scene->GetEntityCount();

	const auto press = [&layer](KeyCode key, KeyModifiers modifiers)
	{
		KeyPressedEvent event(key, false, modifiers);
		layer.OnEvent(event);
	};

	SUBCASE("Ctrl+C writes the selection and its subtree")
	{
		context.GetSelection().Set({ root.GetUUID() });
		press(KeyCode::C, KeyModifiers::Control);
		CHECK_MESSAGE(g_Clipboard.find("Clipboard Root") != std::string::npos, "the selected root is on the clipboard");
		CHECK_MESSAGE(g_Clipboard.find("Clipboard Child") != std::string::npos, "and the child that came with it");
		CHECK_MESSAGE(g_Clipboard.find("Clipboard Other") == std::string::npos, "while the entity nothing selected is not");
	}

	SUBCASE("Ctrl+V pastes the clipboard as one undo step")
	{
		context.GetSelection().Set({ root.GetUUID() });
		press(KeyCode::C, KeyModifiers::Control);
		press(KeyCode::V, KeyModifiers::Control);
		CHECK_MESSAGE(scene->GetEntityCount() == baseline + 2, "the root and its child were created");

		// Pasting the same clipboard twice must not collide with the first paste:
		// every paste draws fresh ids rather than reusing the ones it just freed.
		press(KeyCode::V, KeyModifiers::Control);
		CHECK_MESSAGE(scene->GetEntityCount() == baseline + 4, "a second paste makes four more entities");

		press(KeyCode::Z, KeyModifiers::Control);
		press(KeyCode::Z, KeyModifiers::Control);
		CHECK_MESSAGE(scene->GetEntityCount() == baseline, "two undo entries took both pastes back");
	}

	SUBCASE("Ctrl+Shift+V pastes under the selection")
	{
		context.GetSelection().Set({ root.GetUUID() });
		press(KeyCode::C, KeyModifiers::Control);
		context.GetSelection().Set({ other.GetUUID() });
		press(KeyCode::V, KeyModifiers::Control | KeyModifiers::Shift);
		CHECK_MESSAGE(scene->GetEntityCount() == baseline + 2, "the clipboard came back as two entities");

		Entity newRoot{};
		for (const Entity& entity : scene->GetEntitiesInCreationOrder())
		{
			if (entity.GetName() == root.GetName() && entity.GetUUID() != root.GetUUID()) newRoot = entity;
		}
		REQUIRE_MESSAGE(newRoot.IsValid(), "a second root of the same name exists");
		CHECK_MESSAGE(newRoot.GetParent() == other, "the pasted root went under the selected entity");
		CHECK_MESSAGE(child.GetParent() == root, "and the original child stayed where it was");
	}

	SUBCASE("Ctrl+D duplicates the selection as one undo step")
	{
		context.GetSelection().Set({ root.GetUUID() });
		press(KeyCode::D, KeyModifiers::Control);
		CHECK_MESSAGE(scene->GetEntityCount() == baseline + 2, "the root and its child were duplicated");
		CHECK_MESSAGE(context.GetUndoStack().GetCursor() >= 1, "the duplicate is an undo entry of its own");

		press(KeyCode::Z, KeyModifiers::Control);
		CHECK_MESSAGE(scene->GetEntityCount() == baseline, "and one undo takes the whole duplicate back");
	}
}

TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: Ctrl+O asks for the scene list and Ctrl+Shift+O for the project")
{
	Start({});

	EditorLayer& layer = GetEditorLayer();
	Scene* scene = layer.GetContext().GetEditScene();
	REQUIRE_MESSAGE(scene != nullptr, "an open project has an edit scene");
	const size_t entitiesBefore = scene->GetEntityCount();

	const auto press = [&layer](KeyCode key, KeyModifiers modifiers)
	{
		KeyPressedEvent event(key, false, modifiers);
		layer.OnEvent(event);
	};

	CHECK_MESSAGE(!layer.GetChrome().IsOpenSceneDialogPending(), "no dialog is waiting to open");
	CHECK_MESSAGE(!layer.GetChrome().IsOpenProjectDialogPending(), "and neither is the project field");

	press(KeyCode::O, KeyModifiers::Control);
	CHECK_MESSAGE(layer.GetChrome().IsOpenSceneDialogPending(), "Ctrl+O asks the chrome for the scene list");

	press(KeyCode::O, KeyModifiers::Control | KeyModifiers::Shift);
	CHECK_MESSAGE(layer.GetChrome().IsOpenProjectDialogPending(), "Ctrl+Shift+O asks for the project field");

	// A dialog is the whole of what these two keys do: they raise a request and leave
	// the scene alone, which is why the request is a flag and not an action.
	CHECK_MESSAGE(scene->GetEntityCount() == entitiesBefore, "and neither key touched the scene");

	// O on its own is nothing at all, and the shift on its own is nothing either: a
	// modifier-less O must not open a dialog the person never asked for.
	press(KeyCode::O, KeyModifiers::None);
	press(KeyCode::O, KeyModifiers::Shift);
	CHECK_MESSAGE(scene->GetEntityCount() == entitiesBefore, "still nothing");
}

TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: Ctrl+P is the play transport and Ctrl+Shift+P is the pause")
{
	Start({});

	EditorLayer& layer = GetEditorLayer();
	EditorContext& context = layer.GetContext();

	const auto press = [&layer](KeyCode key, KeyModifiers modifiers)
	{
		KeyPressedEvent event(key, false, modifiers);
		layer.OnEvent(event);
	};

	SUBCASE("Ctrl+P starts a session and stops it again")
	{
		CHECK_MESSAGE(context.GetPlayState() == PlayState::Edit, "the editor starts in the edit scene");
		press(KeyCode::P, KeyModifiers::Control);
		CHECK_MESSAGE(context.GetPlayState() == PlayState::Playing, "Ctrl+P plays");
		press(KeyCode::P, KeyModifiers::Control);
		CHECK_MESSAGE(context.GetPlayState() == PlayState::Edit, "and stops it");
	}

	// The Play menu names Ctrl+Shift+P as the pause. A branch on the key alone takes the
	// shift too, and then the session stops instead of pausing -- and F6, which only
	// steps a paused session, can never be reached from the keyboard.
	SUBCASE("Ctrl+Shift+P pauses the running session instead of stopping it")
	{
		press(KeyCode::P, KeyModifiers::Control);
		REQUIRE_MESSAGE(context.GetPlayState() == PlayState::Playing, "a session is running");

		press(KeyCode::P, KeyModifiers::Control | KeyModifiers::Shift);
		CHECK_MESSAGE(context.GetPlayState() == PlayState::Paused, "the session paused");
		CHECK_MESSAGE(context.GetSession() != nullptr, "and its session survived");

		press(KeyCode::P, KeyModifiers::Control | KeyModifiers::Shift);
		CHECK_MESSAGE(context.GetPlayState() == PlayState::Playing, "the same key resumes it");

		press(KeyCode::P, KeyModifiers::Control);
		CHECK_MESSAGE(context.GetPlayState() == PlayState::Edit, "and Ctrl+P still stops it");
	}
}
TEST_SUITE_END;

using Basalt::Editor::UnsavedAnswer;
using Basalt::Editor::UnsavedChangesPrompt;

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the unsaved-changes prompt answers once and is then gone")
	{
		UnsavedChangesPrompt prompt;
		CHECK_FALSE(prompt.IsShowing());

		prompt.Request("Main.scene");
		CHECK(prompt.IsShowing());
		CHECK(prompt.SceneName() == "Main.scene");
		CHECK(prompt.Answer() == UnsavedAnswer::Pending);

		// A second request while it is up does not restart it: the user is answering
		// about the scene the prompt already names.
		prompt.Request("Other.scene");
		CHECK(prompt.SceneName() == "Main.scene");

		prompt.AnswerWith(UnsavedAnswer::Save);
		CHECK_FALSE(prompt.IsShowing());
		CHECK(prompt.Answer() == UnsavedAnswer::Save);

		// A new question starts clean again.
		prompt.Request("Third.scene");
		CHECK(prompt.Answer() == UnsavedAnswer::Pending);
		prompt.Dismiss();
		CHECK_FALSE(prompt.IsShowing());
		CHECK(prompt.Answer() == UnsavedAnswer::Cancel);
		CHECK(prompt.SceneName().empty());
	}
}
