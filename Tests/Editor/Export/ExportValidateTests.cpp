// Section 12.2.1's validation rules, driven through the RPC the agent would use.
//
// The rules are read off a project rather than off a fixture of their own, so the
// tests here build a small project in a temporary directory and ask `export.validate`
// what it thinks of it. 13-Testing.md section 13.3 names one of them
// (`Export: validate reports missing assets`); the rest are the section's own cases
// and belong with the pipeline they gate.

#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorLayer.h"
#include "Editor/Export/Exporter.h"
#include "Editor/Project/Project.h"

#include <doctest.h>

#include <filesystem>
#include <string>

using namespace Basalt;
using namespace Basalt::Editor;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// A scene with one camera and one entity that reaches `material`, written the way
	// section 4.4.5's documents look: an asset reference is the handle as a hex string.
	Json::Document MakeScene(const std::string& name, const AssetHandle& material)
	{
		Json::Document document = Json::Document::object();
		document["Format"] = "Scene";
		document["Version"] = 1;
		document["Name"] = name;
		document["Settings"] = Json::Document::object();

		Json::Document entities = Json::Document::array();
		Json::Document camera = Json::Document::object();
		camera["ID"] = "0000000000000401";
		camera["Name"] = name + " Camera";
		camera["Components"] = Json::Document::object();
		camera["Components"]["Transform"] = Json::Document::object();
		camera["Components"]["Camera"] = Json::Document::object();
		camera["Components"]["Camera"]["Primary"] = true;
		entities.push_back(camera);

		Json::Document mesh = Json::Document::object();
		mesh["ID"] = "0000000000000402";
		mesh["Name"] = name + " Mesh";
		mesh["Components"] = Json::Document::object();
		mesh["Components"]["Transform"] = Json::Document::object();
		mesh["Components"]["Mesh"] = Json::Document::object();
		mesh["Components"]["Mesh"]["Materials"] = Json::Document::array({ AssetHandleToString(material) });
		entities.push_back(mesh);

		document["Entities"] = entities;
		return document;
	}

	// The project as it stands on disk, with the startup scene and the build scenes
	// replaced. The exporter reads the project file, and a test that edits the file
	// through `Project::SetFile` is editing what it asked the exporter to read.
	void MakeProjectBuild(HeadlessEditorFixture& fixture, const AssetHandle& scene)
	{
		Project* project = fixture.GetEditorLayer().GetContext().GetActiveProject();
		REQUIRE_MESSAGE(project != nullptr, "the fixture has no project");
		Editor::ProjectFile file = project->GetFile();
		file.StartupScene = scene;
		file.BuildScenes = { scene };
		project->SetFile(file);
	}

	// `export.validate`'s messages as the wire shape, with `code` picked out.
	std::vector<Json::Document> MessagesOf(const Json::Document& result, std::string_view key)
	{
		std::vector<Json::Document> messages;
		if (!result.contains(key) || !result[key].is_array()) return messages;
		for (const Json::Document& message : result[key])
			messages.push_back(message);
		return messages;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Export: validate reports missing assets")
	{
		HeadlessEditorFixture fixture;
		fixture.Start();
		REQUIRE(fixture.IsRunning());

		EditorAssetManager& assets = fixture.GetAssets();

		// A material and a scene that reaches it: section 4.4.9's dependency graph is
		// filled when the scene is imported, so the exporter can walk it later.
		Json::Document material = Json::Document::object();
		material["BaseColor"] = Json::Document::array({ 1.0, 0.0, 0.0, 1.0 });
		const Result<AssetHandle> created = assets.CreateAsset(AssetType::Material, "Materials/Doomed.mat", material);
		REQUIRE_MESSAGE(created.IsOk(), "the material could not be created");
		const AssetHandle doomed = created.GetValue();

		const Result<AssetHandle> scene = assets.CreateAsset(AssetType::Scene, "Scenes/Doomed.scene", MakeScene("Doomed", doomed));
		REQUIRE_MESSAGE(scene.IsOk(), "the scene could not be created");
		fixture.Tick(10);
		MakeProjectBuild(fixture, scene.GetValue());

		// The scene reaches the material while it is there: no E005 yet.
		Json::Document before = fixture.Call("export.validate").ResultJson();
		for (const Json::Document& message : MessagesOf(before, "Errors"))
		{
			// E010 is the runtime directory, which no source build has until the dist
			// and release presets fill `Runtimes/` (12-Export.md section 12.1.1).
			CHECK(message["Code"].get<std::string>() != "E005");
		}

		// Section 4.3.1's deletion: the source and its sidecar leave together, and the
		// rescan is what tells the registry.
		const std::filesystem::path source = assets.GetAssetsDirectory() / "Materials" / "Doomed.mat";
		REQUIRE(std::filesystem::exists(source));
		std::filesystem::remove(source);
		std::filesystem::remove(assets.MetaPathOf(source));
		assets.Refresh();
		fixture.Tick(10);

		const Json::Document after = fixture.Call("export.validate").ResultJson();
		bool reported = false;
		for (const Json::Document& message : MessagesOf(after, "Errors"))
		{
			if (message["Code"].get<std::string>() != "E005") continue;
			reported = true;
			CHECK(message["AssetPath"].get<std::string>() == "Materials/Doomed.mat");
			// The message names the handle and the asset that referenced it, because a
			// list of missing files is not a list of what broke.
			CHECK(message["Message"].get<std::string>().find("Doomed.scene") != std::string::npos);
		}
		CHECK_MESSAGE(reported, "a deleted asset a build scene references is not reported as missing");
		CHECK(after["Ok"].get<bool>() == false);
	}

	TEST_CASE("Export: validate reports the project rules")
	{
		HeadlessEditorFixture fixture;
		fixture.Start();
		REQUIRE(fixture.IsRunning());

		// The template project is a `project.new` skeleton: one Main scene, both the
		// startup scene and the only build scene, and no scripts (12-Export.md section
		// 12.2.1). Everything it reports is its own state.
		const Json::Document first = fixture.Call("export.validate").ResultJson();
		// Everything below is about the warnings a skeleton always produces. Whether
		// it also has an error depends on the machine: section 12.1.1's runtime
		// directory exists once the release preset has been built, and does not
		// before, which is `E010` rather than anything the project did wrong.
		CHECK(first["Ok"].get<bool>() == first["Errors"].empty());
		bool noIcon = false;
		bool company = false;
		bool startupWarned = false;
		for (const Json::Document& message : MessagesOf(first, "Warnings"))
		{
			const std::string code = message["Code"].get<std::string>();
			if (code == "W004") noIcon = true;
			if (code == "W006") company = true;
			// The startup scene is what the runtime loads, so it is not a build scene
			// that nothing loads: 12.2.1's W002 is about the second and later ones.
			if (code == "W002") startupWarned = true;
			// Every message carries all four fields of 11.4.20's ExportMessage; the
			// wording is section 12.2.1's, and pinning it here would pin the typo.
			CHECK(message.contains("Message"));
			CHECK(message.contains("AssetPath"));
			CHECK(message.contains("Line"));
		}
		CHECK(!startupWarned);
		CHECK(noIcon);
		CHECK(company);

		// A second build scene that no script names is W002, and the startup scene is
		// not named in the message: the agent has to be told which scene to fix.
		EditorAssetManager& assets = fixture.GetAssets();
		const Result<AssetHandle> extra = assets.CreateAsset(AssetType::Scene, "Scenes/Spare.scene", MakeScene("Spare", AssetHandle(0)));
		REQUIRE_MESSAGE(extra.IsOk(), "the spare scene could not be created");
		fixture.Tick(10);

		Project* project = fixture.GetEditorLayer().GetContext().GetActiveProject();
		REQUIRE(project != nullptr);
		Editor::ProjectFile file = project->GetFile();
		file.BuildScenes.push_back(extra.GetValue());
		project->SetFile(file);

		bool spareWarned = false;
		for (const Json::Document& message : MessagesOf(fixture.Call("export.validate").ResultJson(), "Warnings"))
		{
			if (message["Code"].get<std::string>() != "W002") continue;
			spareWarned = true;
			CHECK(message["AssetPath"].get<std::string>() == "Scenes/Spare.scene");
		}
		CHECK_MESSAGE(spareWarned, "a build scene no script loads is not reported as W002");
	}
}
