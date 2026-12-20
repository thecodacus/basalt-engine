// Autosave and crash recovery, docs/design/10-Editor.md sections 10.6.1 and 10.6.2:
// the interval, the two files an autosave is made of, and the rule that decides
// whether an autosave belongs to a session that is gone.

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Scene.h"
#include "Common/FakeClock.h"
#include "Common/HeadlessEditorFixture.h"
#include "Editor/AutosaveService.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"

#include <doctest.h>

#include <chrono>
#include <string>
#include <thread>

using namespace Basalt;
using namespace Basalt::Editor;
using Basalt::Testing::HeadlessEditorFixture;

namespace Json = Basalt::Json;

namespace
{
	// One mutation through the undo stack, which is what makes a scene dirty.
	void MakeOneEdit(EditorContext& context)
	{
		Json::Document entityData = Json::Document::object();
		entityData["ID"] = UUID{}.ToString();
		entityData["Name"] = "Autosaved";
		entityData["Parent"] = nullptr;
		entityData["Components"] = Json::Document::object();

		Scope<EditorCommand> command = std::make_unique<CreateEntityCommand>(entityData, UUID::Invalid(), 0);
		(void)context.GetUndoStack().Execute(std::move(command), CommandSource::UI, context);
	}

} // namespace

TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: autosave and recovery")
{
	// Declared before the fixture: the service holds a reference to it (13.2.5).
	Testing::FakeClock autosaveClock;
	Testing::EditorFixtureOptions options;
	options.AutosaveClock = &autosaveClock;
	Start(options);

	EditorLayer& layer = GetEditorLayer();
	EditorContext& context = layer.GetContext();
	const std::filesystem::path directory = GetProjectDirectory();
	const std::filesystem::path autosaves = AutosaveService::AutosaveDirectory(directory);

	MakeOneEdit(context);
	REQUIRE_MESSAGE(context.GetUndoStack().IsDirty(), "the edit did not make the scene dirty");

	// Section 10.6.1: nothing happens before the interval has passed. The default is
	// 120 seconds, and 119 is not it.
	autosaveClock.Advance(119.0);
	Tick(1);
	CHECK_MESSAGE(!std::filesystem::exists(autosaves), "an autosave was written before the interval");

	// At 121 seconds one is written, and its key is the scene's handle.
	autosaveClock.Advance(2.0);
	Tick(1);

	// The write is one pool task, so the test waits for it; the editor never waits.
	for (int attempt = 0; attempt < 200 && !layer.IsAutosaveSettled(); ++attempt)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	CHECK_MESSAGE(layer.IsAutosaveSettled(), "the autosave write never finished");

	const std::string key = AutosaveService::KeyFor(context.GetEditSceneHandle());
	const std::filesystem::path sceneFile = autosaves / (key + ".scene");
	const std::filesystem::path recordFile = autosaves / (key + ".autosave.json");
	REQUIRE_MESSAGE(std::filesystem::exists(sceneFile), "the interval passed and no autosave was written");
	REQUIRE_MESSAGE(std::filesystem::exists(recordFile), "an autosave without its record is not an autosave");

	// The record is section 10.6.1 step 3's, with its field names exact.
	const Result<AutosaveRecord> record = AutosaveService::ReadRecord(autosaves, key);
	REQUIRE_MESSAGE(record.IsOk(), "the autosave record did not read back: " << record.GetError().Message);
	const AutosaveRecord written = record.GetValue();
	CHECK_MESSAGE(written.Scene.has_value(), "the record does not name a scene");
	CHECK_MESSAGE(written.Scene.value() == context.GetEditSceneHandle(), "the record names another scene");
	CHECK_MESSAGE(record.GetValue().SessionPid == PlatformUtils::GetProcessId(), "the record names this session");
	CHECK(record.GetValue().Time.size() == 20);
	CHECK(record.GetValue().Time.back() == 'Z');

	// The scene beside it is the scene: it holds the entity the edit added.
	const Result<std::string> text = AutosaveService::ReadSceneText(record.GetValue());
	REQUIRE_MESSAGE(text.IsOk(), "the autosaved scene did not read back: " << text.GetError().Message);
	CHECK_MESSAGE(text.GetValue().find("Autosaved") != std::string::npos, "the autosave does not hold the edit");

	// A clean shutdown leaves no autosave of this session behind (10.6.1).
	const Result<void> closed = layer.CloseProject(true);
	REQUIRE_MESSAGE(closed.IsOk(), "the project could not be closed: " << closed.GetError().Message);
	CHECK_MESSAGE(!std::filesystem::exists(sceneFile), "a clean shutdown left an autosave of this session");
	CHECK_MESSAGE(!std::filesystem::exists(recordFile), "a clean shutdown left the record behind");

	// --- recovery (10.6.2) ---

	// Write two autosaves by hand, as a crashed session would have: another process's
	// pid, a time after the scene file, and the entity that was never saved.
	const Result<void> reopened = layer.OpenProject(directory);
	REQUIRE_MESSAGE(reopened.IsOk(), "the project could not be reopened: " << reopened.GetError().Message);

	Json::Document document = Json::Document::object();
	document["Format"] = AutosaveRecord::Format;
	document["Version"] = AutosaveRecord::FormatVersion;
	document["Scene"] = context.GetEditSceneHandle().ToString();
	document["ScenePath"] = FileSystem::ToUtf8(std::filesystem::relative(context.GetEditScenePath(), directory));
	document["Time"] = "2099-01-02T03:04:05Z";
	document["SessionPid"] = PlatformUtils::GetProcessId() + 1;
	document["UndoIndex"] = 7U;

	AutosaveRecord crashed;
	crashed.Directory = autosaves;
	REQUIRE_MESSAGE(FileSystem::CreateDirectories(autosaves).IsOk(), "the autosave directory could not be created");
	const std::string recoveredScene = R"({"Format":"Scene","Version":1,"Name":"Recovered","Entities":[]})";
	CHECK_MESSAGE(FileSystem::WriteText(sceneFile, recoveredScene).IsOk(), "the autosaved scene could not be written");
	REQUIRE_MESSAGE(FileSystem::WriteText(recordFile, Json::Dump(document)).IsOk(), "the record could not be written");

	// It is offered: another session, and newer than the scene file on disk.
	const std::vector<AutosaveRecord> recoverable = layer.RecoverableAutosaves();
	REQUIRE_MESSAGE(recoverable.size() == 1, "the crashed session's autosave was not offered for recovery");
	CHECK(recoverable.front().SessionPid == PlatformUtils::GetProcessId() + 1);
	CHECK(recoverable.front().UndoIndex == 7U);

	// The scene on disk holds three entities; the autosave holds none, so a successful
	// recovery is visible as the entities going away.
	const size_t before = context.GetEditScene() != nullptr ? context.GetEditScene()->GetEntityCount() : 0;
	REQUIRE_MESSAGE(before > 0, "the fixture's scene is empty, so recovery has nothing to show");

	// A scene whose content is replaced is dirty afterwards, so a close asks about it.
	context.GetUndoStack().MarkSaved();
	CHECK_FALSE(context.GetUndoStack().IsDirty());

	const Result<void> recovered = layer.RecoverAutosave(recoverable.front().ScenePath);
	REQUIRE_MESSAGE(recovered.IsOk(), "recovery failed: " << recovered.GetError().Message);
	CHECK_MESSAGE(context.GetEditScene() != nullptr, "recovery left no scene open");
	// The pointer taken before is gone: recovery replaced the scene, which is what
	// section 10.6.2 step 2 asks for.
	CHECK_MESSAGE(context.GetEditScene()->GetEntityCount() == 0, "the autosave's content is not the scene's");
	CHECK_MESSAGE(context.GetUndoStack().IsDirty(), "a recovered scene is dirty");
	CHECK_FALSE(std::filesystem::exists(sceneFile));
	CHECK_FALSE(std::filesystem::exists(recordFile));

	// An autosave of *this* session is not recoverable: it is not lost work.
	Json::Document own = document;
	own["SessionPid"] = PlatformUtils::GetProcessId();
	own["Time"] = "2099-01-02T03:04:06Z";
	const std::string ownText = Json::Dump(own);
	CHECK(FileSystem::WriteText(sceneFile, "{}").IsOk());
	CHECK(FileSystem::WriteText(recordFile, ownText).IsOk());
	CHECK_MESSAGE(layer.RecoverableAutosaves().empty(), "this session's autosave was offered for recovery");

	// Discard removes the two files and nothing else.
	layer.DiscardAutosave(recoverable.front().ScenePath);
	CHECK_FALSE(std::filesystem::exists(sceneFile));
	CHECK_FALSE(std::filesystem::exists(recordFile));
}
TEST_SUITE("Editor")
{
	TEST_CASE("Editor: an autosave record reads back and a foreign one is refused")
	{
		AutosaveRecord record;
		record.Scene = AssetHandle(0xAbCdULL);
		record.ScenePath = "Scenes/Main.scene";
		record.Time = "2026-12-18T10:11:12Z";
		record.SessionPid = 4242;
		record.UndoIndex = 9;

		const Json::Document document = record.ToJson();
		CHECK_MESSAGE(Json::FindMember(document, "Format") != nullptr, "the record names itself");

		AutosaveRecord read;
		REQUIRE_MESSAGE(AutosaveRecord::FromJson(document, read), "the record the editor wrote did not read back");
		CHECK(read.Scene.has_value());
		CHECK(read.Scene.value() == AssetHandle(0xAbCdULL));
		CHECK(read.ScenePath == "Scenes/Main.scene");
		CHECK(read.Time == "2026-12-18T10:11:12Z");
		CHECK(read.SessionPid == 4242U);
		CHECK(read.UndoIndex == 9U);

		// A never-saved scene has no handle and no path, and still reads back.
		Json::Document untitled = record.ToJson();
		untitled["Scene"] = nullptr;
		untitled["ScenePath"] = "";
		AutosaveRecord untitledRead;
		REQUIRE_MESSAGE(AutosaveRecord::FromJson(untitled, untitledRead), "an untitled record did not read back");
		CHECK_FALSE(untitledRead.Scene.has_value());
		CHECK(untitledRead.ScenePath.empty());

		// Another file's format, another version, and a non-document are each refused.
		Json::Document foreign = document;
		foreign["Format"] = "EditorState";
		CHECK_FALSE(AutosaveRecord::FromJson(foreign, untitledRead));
		foreign = document;
		foreign["Version"] = 2U;
		CHECK_FALSE(AutosaveRecord::FromJson(foreign, untitledRead));
		CHECK_FALSE(AutosaveRecord::FromJson(Json::Document::array(), untitledRead));

		// The file names of section 10.6.1 follow from the key.
		CHECK(AutosaveService::KeyFor(AssetHandle(0xAbCdULL)) == AssetHandleToString(AssetHandle(0xAbCdULL)));
		CHECK(AutosaveService::KeyFor(AssetHandle::Invalid()) == "untitled");
		CHECK(AutosaveService::SceneFile("/tmp/a", "untitled") == std::filesystem::path{ "/tmp/a/untitled.scene" });
		CHECK(AutosaveService::RecordFile("/tmp/a", "untitled") == std::filesystem::path{ "/tmp/a/untitled.autosave.json" });
		CHECK(AutosaveService::AutosaveDirectory("/tmp/project") == std::filesystem::path{ "/tmp/project/.basalt/autosave" });
	}
}
