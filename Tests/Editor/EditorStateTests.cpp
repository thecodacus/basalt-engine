// The editor's session state, docs/design/10-Editor.md section 10.7.2:
// `.basalt/EditorState.json`, what a project remembers about the last time it
// was open. The format is the contract; the reopen is what it is for.

#include "Editor/Project/EditorState.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/EditorPanel.h"
#include "Editor/SceneTemplate.h"

#include <doctest.h>

#include <string>

using namespace Basalt;
using namespace Basalt::Editor;
using Basalt::Testing::HeadlessEditorFixture;

namespace Json = Basalt::Json;

namespace
{
	std::string TextOf(const Json::Document& document, std::string_view key)
	{
		const Json::Document* value = Json::FindMember(document, key);
		return value != nullptr && value->is_string() ? value->get<std::string>() : std::string{};
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the session state round-trips through its file")
	{
		EditorState state;
		state.LastScene = AssetHandle(0x1234ULL);
		state.ContentBrowserFolder = "Scripts";
		state.AgentActivityClosedByUser = true;
		state.OpenPanels["Console"] = false;
		state.OpenPanels["Render Stats"] = true;

		EditorCameraSnapshot snapshot;
		snapshot.Position = glm::vec3(1.0F, 3.0F, -4.0F);
		snapshot.Pitch = -30.0F;
		snapshot.Yaw = 45.0F;
		snapshot.FocalDistance = 12.5F;
		state.Cameras[state.LastScene] = snapshot;

		const Json::Document document = state.ToJson();
		CHECK_MESSAGE(TextOf(document, "Format") == "EditorState", "the format names itself");
		CHECK_MESSAGE(TextOf(document, "LastScene") == AssetHandleToString(state.LastScene), "the scene is a handle");

		const Result<EditorState> read = EditorState::FromJson(document);
		REQUIRE_MESSAGE(read.IsOk(), "the document the editor wrote did not read back: " << read.GetError().Message);
		const EditorState restored = std::move(read).GetValue();

		CHECK(restored.LastScene == state.LastScene);
		CHECK(restored.ContentBrowserFolder == "Scripts");
		CHECK(restored.AgentActivityClosedByUser);
		CHECK(restored.OpenPanels.size() == 2);
		CHECK_FALSE(restored.OpenPanels.at("Console"));
		CHECK(restored.OpenPanels.at("Render Stats"));
		REQUIRE(restored.Cameras.count(state.LastScene) == 1);
		const EditorCameraSnapshot camera = restored.Cameras.at(state.LastScene);
		CHECK(camera.Position == glm::vec3(1.0F, 3.0F, -4.0F));
		CHECK(camera.Pitch == doctest::Approx(-30.0F));
		CHECK(camera.Yaw == doctest::Approx(45.0F));
		CHECK(camera.FocalDistance == doctest::Approx(12.5F));

		// A file this build cannot read is an error the caller turns into a warning.
		Json::Document foreign = Json::Document::object();
		foreign["Format"] = "EditorSettings";
		CHECK_MESSAGE(EditorState::FromJson(foreign).IsError(), "another format is not editor state");

		Json::Document newer = state.ToJson();
		newer["Version"] = EditorState::FormatVersion + 1;
		CHECK_MESSAGE(EditorState::FromJson(newer).IsError(), "a file from a newer editor is refused");

		// A session state written by an older editor holds less, and every missing key
		// keeps its default.
		Json::Document partial = Json::Document::object();
		partial["Format"] = "EditorState";
		partial["Version"] = 1;
		const Result<EditorState> sparse = EditorState::FromJson(partial);
		REQUIRE_MESSAGE(sparse.IsOk(), "a minimal document reads: " << sparse.GetError().Message);
		CHECK_FALSE(std::move(sparse).GetValue().LastScene.IsValid());
		CHECK(std::move(sparse).GetValue().OpenPanels.empty());
	}

	TEST_CASE("Editor: a project reopens the scene and the panels it left open")
	{
		HeadlessEditorFixture fixture;
		fixture.Start({});

		EditorLayer& layer = fixture.GetEditorLayer();
		EditorContext& context = layer.GetContext();
		const std::filesystem::path directory = fixture.GetProjectDirectory();

		const AssetHandle startupScene = context.GetEditSceneHandle();
		REQUIRE_MESSAGE(startupScene.IsValid(), "the fixture's project has no edit scene");

		// Open a second scene, so the state has a LastScene that is *not* the project's
		// startup scene and the test can tell the two rules apart.
		const Result<AssetHandle> created = layer.NewScene("Scenes/Second.scene", SceneTemplate::Empty, true, false, true);
		REQUIRE_MESSAGE(created.IsOk(), "the second scene could not be created: " << created.GetError().Message);
		const AssetHandle secondScene = std::move(created).GetValue();
		CHECK_MESSAGE(secondScene != startupScene, "the new scene is a different asset");
		CHECK_MESSAGE(context.GetEditSceneHandle() == secondScene, "the new scene is the open one");

		// Close a panel and change another one's state, so the file has something to
		// remember beyond the scene.
		bool foundContentBrowser = false;
		for (EditorPanel* panel : layer.GetPanels())
		{
			if (panel == nullptr) continue;
			if (std::string(panel->GetName()) == "Content Browser")
			{
				panel->IsOpen = false;
				foundContentBrowser = true;
			}
		}
		CHECK_MESSAGE(foundContentBrowser, "the fixture's editor has no Content Browser panel");

		// Put the camera somewhere the default is not, so reopening has something to
		// restore (10.7.2's `Cameras`).
		context.GetCamera().SetPose(glm::vec3(7.0F, 2.0F, -3.0F), -20.0F, 30.0F, 8.0F);

		const Result<void> closed = layer.CloseProject(true);
		REQUIRE_MESSAGE(closed.IsOk(), "the project could not be closed: " << closed.GetError().Message);

		const std::filesystem::path stateFile = directory / ".basalt" / "EditorState.json";
		REQUIRE_MESSAGE(std::filesystem::exists(stateFile), "closing a project wrote no EditorState.json");

		const Result<EditorState> written = LoadEditorState(directory);
		REQUIRE_MESSAGE(written.IsOk(), "the state that was written did not read back: " << written.GetError().Message);
		CHECK_MESSAGE(written.GetValue().LastScene == secondScene, "the scene that was open is the one remembered");
		CHECK_MESSAGE(written.GetValue().OpenPanels.at("Content Browser") == false, "the closed panel is recorded");

		// Reopening brings the scene and the panel state back.
		const Result<void> reopened = layer.OpenProject(directory);
		REQUIRE_MESSAGE(reopened.IsOk(), "the project could not be reopened: " << reopened.GetError().Message);

		CHECK_MESSAGE(context.GetEditSceneHandle() == secondScene, "the remembered scene opens in place of the startup scene");
		CHECK_MESSAGE(context.GetCamera().GetPosition() == glm::vec3(7.0F, 2.0F, -3.0F), "the view comes back with the scene");
		CHECK(context.GetCamera().GetFocalDistance() == doctest::Approx(8.0F));
		for (EditorPanel* panel : layer.GetPanels())
		{
			if (panel != nullptr && std::string(panel->GetName()) == "Content Browser")
			{
				CHECK_FALSE(panel->IsOpen);
			}
		}
	}
}
