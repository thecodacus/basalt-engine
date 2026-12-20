// SetProjectSettingsCommand, docs/design/10-Editor.md section 10.4.2 and the
// project.setSettings RPC of 11-AgentControl.md section 11.4.

#include "Basalt/Serialization/JsonUtils.h"
#include "Common/TestEnvironment.h"
#include "Common/TestUtils.h"
#include "Editor/Commands/CommandUtils.h"
#include "Editor/Commands/ProjectCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Project/Project.h"

#include <doctest.h>

#include <filesystem>
#include <string>

using Basalt::Editor::ApplySettingsChanges;
using Basalt::Editor::CommandSource;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::GetJsonPath;
using Basalt::Editor::MakeSettingsDocument;
using Basalt::Editor::Project;
using Basalt::Editor::ProjectFile;
using Basalt::Editor::PushCommand;
using Basalt::Editor::SetProjectSettingsCommand;
using Basalt::Editor::WithJsonPath;
namespace Json = Basalt::Json;
using Basalt::Result;
using Basalt::Testing::HeadlessEditorFixture;
using Basalt::Testing::TestUtils::ReadTextFile;

namespace
{

	Json::Document ParseProject(const std::string& text)
	{
		return Json::Document::parse(text);
	}

	const ProjectFile& FileOf(const Project& project)
	{
		return project.GetFile();
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: project settings are written, undone and validated")
	{
		Start({});

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		const std::filesystem::path projectPath = context.GetActiveProject()->GetFilePath();
		const std::string companyAtStart = FileOf(*context.GetActiveProject()).Company;

		SUBCASE("the settings document holds everything but the project's identity")
		{
			const Json::Document settings = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
			CHECK_FALSE(settings.contains("Format"));
			CHECK_FALSE(settings.contains("Version"));
			CHECK_FALSE(settings.contains("Name"));
			CHECK_FALSE(settings.contains("EngineVersion"));
			CHECK_MESSAGE(settings.contains("Company"), "the top-level fields are settings too");
			CHECK_MESSAGE(settings.contains("Settings"), "so is the Settings object");
		}

		SUBCASE("a change reaches the file and undo takes it back")
		{
			const Json::Document before = MakeSettingsDocument(FileOf(*context.GetActiveProject()));

			Json::Document settings = before["Settings"];
			Json::Document physics = Json::Document::object();
			physics["Gravity"] = -19.6;
			settings["Physics"] = std::move(physics);

			Json::Document changes = Json::Document::object();
			changes["Company"] = "Pi Games";
			changes["Settings"] = std::move(settings);

			auto command = std::make_unique<SetProjectSettingsCommand>(before, changes);
			const std::string description = command->GetDescription();
			const Result<uint64_t> executed = PushCommand(context, std::move(command), CommandSource::UI);
			// The message outlives the macro: a temporary would dangle by the time
			// doctest prints it.
			const std::string failureMessage = executed.IsOk() ? std::string() : executed.GetError().Message;
			REQUIRE_MESSAGE(executed.IsOk(), failureMessage.c_str());

			CHECK_MESSAGE(
				ParseProject(ReadTextFile(projectPath))["Settings"]["Physics"]["Gravity"] == -19.6, "the file carries the new value");
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == "Pi Games", "and so does the open project");
			CHECK_MESSAGE(description.find("Company") != std::string::npos, "the description names the field that changed");
			CHECK_MESSAGE(description.find("Physics") != std::string::npos, "and the section");

			const Result<uint64_t> undone = context.GetUndoStack().Undo(context);
			const std::string undoFailure = undone.IsOk() ? std::string() : undone.GetError().Message;
			REQUIRE_MESSAGE(undone.IsOk(), undoFailure.c_str());
			CHECK_MESSAGE(ReadTextFile(projectPath).find("Pi Games") == std::string::npos, "undo rewrites the file");
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == companyAtStart, "and the project in memory");

			const Result<uint64_t> redone = context.GetUndoStack().Redo(context);
			const std::string redoFailure = redone.IsOk() ? std::string() : redone.GetError().Message;
			REQUIRE_MESSAGE(redone.IsOk(), redoFailure.c_str());
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == "Pi Games", "redo writes it again");
		}

		SUBCASE("the merge drops the identity fields a caller cannot set")
		{
			const Json::Document before = MakeSettingsDocument(FileOf(*context.GetActiveProject()));

			Json::Document changes = Json::Document::object();
			changes["Name"] = "Hijacked";
			changes["Format"] = "Something Else";
			changes["Company"] = "Pi Games";

			const Json::Document merged = ApplySettingsChanges(before, changes);
			CHECK_FALSE(merged.contains("Name"));
			CHECK_FALSE(merged.contains("Format"));
			CHECK_MESSAGE(merged["Company"] == "Pi Games", "a plain field survives");

			// And a change that omits a key leaves it alone rather than clearing it.
			Json::Document onlyCompany = Json::Document::object();
			onlyCompany["Company"] = "Pi Games";
			CHECK_MESSAGE(ApplySettingsChanges(before, onlyCompany)["Settings"] == before["Settings"], "the Settings object is untouched");
		}

		SUBCASE("a document the project file would reject never reaches the disk")
		{
			const std::string writtenBefore = ReadTextFile(projectPath);

			Json::Document changes = MakeSettingsDocument(FileOf(*context.GetActiveProject()));
			changes["BuildScenes"] = "not a list";

			auto command = std::make_unique<SetProjectSettingsCommand>(MakeSettingsDocument(FileOf(*context.GetActiveProject())), changes);
			const Result<uint64_t> executed = PushCommand(context, std::move(command), CommandSource::UI);
			CHECK_MESSAGE(!executed.IsOk(), "a malformed BuildScenes is refused");
			CHECK_MESSAGE(ReadTextFile(projectPath) == writtenBefore, "the file is untouched");
			CHECK_MESSAGE(FileOf(*context.GetActiveProject()).Company == companyAtStart, "nor is the project in memory");
		}
	}

	TEST_CASE("Editor: the dotted paths the settings panel edits read and write nested values")
	{
		Basalt::Json::Document document = Basalt::Json::Document::object();
		document["Settings"] = Basalt::Json::Document::object();
		document["Settings"]["Window"] = Basalt::Json::Document::object();
		document["Settings"]["Window"]["Title"] = "My Game";
		document["Settings"]["Physics"] = Basalt::Json::Document::object();
		Basalt::Json::Document layers = Basalt::Json::Document::array();
		layers.push_back("Default");
		layers.push_back("Static");
		document["Settings"]["Physics"]["Layers"] = std::move(layers);

		CHECK(Basalt::Json::Document("My Game") == GetJsonPath(document, "Settings.Window.Title"));
		CHECK(GetJsonPath(document, "Settings.Physics.Layers").size() == 2);
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window.Missing").is_null(), "a path that is not there reads as null");
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window.Title.Deep").is_null(), "nor does one under a value");

		// A write replaces the value and creates the objects a new path needs.
		WithJsonPath(document, "Settings.Window.Title", Basalt::Json::Document("Other"));
		CHECK(Basalt::Json::Document("Other") == GetJsonPath(document, "Settings.Window.Title"));

		WithJsonPath(document, "Settings.Rendering.Quality", Basalt::Json::Document("High"));
		CHECK(Basalt::Json::Document("High") == GetJsonPath(document, "Settings.Rendering.Quality"));

		// An empty path writes the whole document, which is how a section is replaced.
		WithJsonPath(document, "Settings.Window", Basalt::Json::Document::object());
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window").is_object(), "the section is still there");
		CHECK_MESSAGE(GetJsonPath(document, "Settings.Window.Title").is_null(), "and its values are gone");
	}
}
