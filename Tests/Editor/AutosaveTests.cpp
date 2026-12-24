// Autosave, crash recovery and the session lock, docs/design/10-Editor.md sections
// 10.6.1 and 10.6.2: the interval, the two files an autosave is made of, the rule
// that decides whether an autosave belongs to a session that is gone, and the lock
// that keeps a second editor out of a project the first one has open.

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Scene.h"
#include "Common/FakeClock.h"
#include "Common/HeadlessEditorFixture.h"
#include "Editor/AutosaveService.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/SessionLock.h"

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

TEST_SUITE_BEGIN("Editor");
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
TEST_SUITE_END;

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

TEST_SUITE("Editor")
{
	// Section 10.6.2: one project is open in one editor at a time. Two editors on one
	// directory fight over the same files and the loser's saves are lost without a
	// word, so the second open has to say so -- and an editor that was killed must not
	// lock its project forever, which is why the rule asks both whether the pid is
	// alive and what it runs.
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: the session lock keeps a second editor out of an open project")
	{
		Start();
		EditorLayer& layer = GetEditorLayer();
		const std::filesystem::path directory = GetProjectDirectory();
		const std::filesystem::path lockFile = directory / ".basalt" / "session.lock";
		const int selfPid = static_cast<int>(PlatformUtils::GetProcessId());

		SUBCASE("opening the project writes a lock that names this process")
		{
			REQUIRE_MESSAGE(std::filesystem::exists(lockFile), "OpenProject did not take the lock");

			const Result<SessionLockInfo> read = ReadSessionLock(directory);
			REQUIRE(read.IsOk());
			CHECK(read.GetValue().Pid == selfPid);
			CHECK_FALSE(read.GetValue().Executable.empty());
			// An ISO-8601 UTC instant: 2026-12-18T10:11:12Z and nothing else.
			CHECK(read.GetValue().StartTime.size() == 20);
			CHECK(read.GetValue().StartTime[4] == '-');
			CHECK(read.GetValue().StartTime.back() == 'Z');

			// The file holds exactly the three keys of the section, and nothing else
			// that a later reader would have to guess at.
			const Result<Json::Document> document = Json::ParseFile(lockFile);
			REQUIRE(document.IsOk());
			CHECK(document.GetValue().size() == 3);
			CHECK_MESSAGE(Json::FindMember(document.GetValue(), "Pid") != nullptr, "the lock names its process");
			CHECK_MESSAGE(Json::FindMember(document.GetValue(), "StartTime") != nullptr, "the lock says when");
			CHECK_MESSAGE(Json::FindMember(document.GetValue(), "Executable") != nullptr, "the lock says what");
		}

		SUBCASE("the platform says what a live process runs")
		{
			// This process is the one the test can be sure of: its executable is the
			// test binary, whatever it is called on this machine.
			const std::string name = ExecutableNameOf(selfPid);
			CHECK_MESSAGE(!name.empty(), "the running process has no readable executable name");
			CHECK(name == FileSystem::ToUtf8(PlatformUtils::GetExecutablePath().filename()));
			// A pid that is not running answers with nothing rather than throwing.
			CHECK(ExecutableNameOf(-1).empty());
		}

		SUBCASE("the decision asks both halves of the rule")
		{
			const SessionLockInfo lock{ 4242, "2026-12-18T10:11:12Z", "BasaltEditor" };

			CHECK(LockIsHeldByAnotherEditor(lock, "BasaltEditor", selfPid));
			// A prefixed or renamed build is still the editor.
			CHECK(LockIsHeldByAnotherEditor(lock, "BasaltEditorDaily", selfPid));
			// This process holding it is a re-open, not a second editor.
			CHECK_FALSE(LockIsHeldByAnotherEditor(SessionLockInfo{ selfPid, lock.StartTime, "BasaltEditor" }, "BasaltEditor", selfPid));
			// A pid whose process is gone holds nothing, whatever the lock claims.
			CHECK_FALSE(LockIsHeldByAnotherEditor(lock, "", selfPid));
			// Nor does a process that is not the editor.
			CHECK_FALSE(LockIsHeldByAnotherEditor(lock, "python3", selfPid));
			CHECK_FALSE(LockIsHeldByAnotherEditor(lock, "my-editor", selfPid));
			// A lock with no pid names nobody.
			CHECK_FALSE(LockIsHeldByAnotherEditor(SessionLockInfo{ 0, lock.StartTime, "BasaltEditor" }, "BasaltEditor", selfPid));
		}

		SUBCASE("a lock of another live editor refuses the open")
		{
			Json::Document foreign = Json::Document::object();
			foreign["Pid"] = 4242;
			foreign["StartTime"] = "2026-12-18T10:11:12Z";
			foreign["Executable"] = "BasaltEditor";
			REQUIRE(FileSystem::CreateDirectories(lockFile.parent_path()).IsOk());
			REQUIRE(FileSystem::WriteText(lockFile, Json::Dump(foreign)).IsOk());

			// The probe stands in for the platform: pid 4242 runs an editor.
			const auto saysItIsAnEditor = [](const int) { return std::string{ "BasaltEditor" }; };
			SessionLock lock;
			const Result<void> taken = lock.Acquire(directory, saysItIsAnEditor);
			REQUIRE_MESSAGE(taken.IsError(), "a second editor was let in");
			CHECK(taken.GetError().Code == ErrorCode::ValidationFailed);
			CHECK(taken.GetError().Message.find("already open in another editor (pid 4242)") != std::string::npos);
			CHECK_FALSE(lock.IsHeld());
			// The refusal changed nothing: the other editor's lock is still there.
			CHECK(FileSystem::ReadText(lockFile).GetValue() == Json::Dump(foreign));
		}

		SUBCASE("a lock whose process is gone is taken over")
		{
			Json::Document stale = Json::Document::object();
			stale["Pid"] = 4242;
			stale["StartTime"] = "2026-12-18T10:11:12Z";
			stale["Executable"] = "BasaltEditor";
			REQUIRE(FileSystem::CreateDirectories(lockFile.parent_path()).IsOk());
			REQUIRE(FileSystem::WriteText(lockFile, Json::Dump(stale)).IsOk());

			// The same lock, but the platform says no such process is running.
			const auto saysItIsGone = [](const int) { return std::string{}; };
			SessionLock lock;
			REQUIRE_MESSAGE(lock.Acquire(directory, saysItIsGone).IsOk(), "a crashed editor's project stayed shut");

			const Result<SessionLockInfo> read = ReadSessionLock(directory);
			REQUIRE(read.IsOk());
			CHECK(read.GetValue().Pid == selfPid);
		}

		SUBCASE("the lock goes with the project and with the editor")
		{
			REQUIRE(layer.CloseProject().IsOk());
			CHECK_FALSE(std::filesystem::exists(lockFile));

			// And the destructor releases what it holds, so a clean shutdown deletes the
			// file whatever path it took.
			const std::filesystem::path scratch = directory / "Locked";
			{
				SessionLock lock;
				REQUIRE(lock.Acquire(scratch).IsOk());
				CHECK(std::filesystem::exists(scratch / ".basalt" / "session.lock"));
				CHECK(lock.IsHeld());
			}
			CHECK_FALSE(std::filesystem::exists(scratch / ".basalt" / "session.lock"));

			// Releasing twice, and releasing a lock nothing holds, do nothing.
			SessionLock empty;
			empty.Release();
			CHECK_FALSE(empty.IsHeld());
		}

		SUBCASE("a lock that is not the section's object is ignored, not fatal")
		{
			REQUIRE(FileSystem::CreateDirectories(lockFile.parent_path()).IsOk());
			REQUIRE(FileSystem::WriteText(lockFile, "not json at all").IsOk());

			SessionLock lock;
			REQUIRE_MESSAGE(lock.Acquire(directory).IsOk(), "an unreadable lock shut the project");
			CHECK(ReadSessionLock(directory).GetValue().Pid == selfPid);
		}

		Stop();
	}
}
