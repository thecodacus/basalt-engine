// The RPC server as the editor itself runs it, docs/design/11-AgentControl.md
// sections 11.2.1 and 11.4.1.
//
// RpcServerTests.cpp builds its own registry and its own server; this file drives
// a real headless editor and talks to the server the editor started for itself,
// which is the only way to test that the layer wired the two together -- that the
// commands are registered, that the context can reach the registry, and that the
// port and token in the editor's connection file are the ones that work.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Components.h"
#include "Common/TestEnvironment.h"
#include "Editor/Commands/CommandUtils.h"
#include "Editor/Commands/ComponentCommands.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Rpc/RpcError.h"
#include "Editor/Rpc/RpcProtocol.h"
#include "Editor/Rpc/SchemaValidator.h"

#include <doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace Basalt;
using Basalt::Editor::AddComponentCommand;
using Basalt::Editor::CommandSource;
using Basalt::Editor::CreateEntityCommand;
using Basalt::Editor::PushCommand;
using Basalt::Editor::SetComponentFieldsCommand;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// One entity into the edit scene through the undo stack, which is what gives
	// editor.undo, editor.redo and editor.history something to talk about.
	UUID PushOneEntity(Basalt::Editor::EditorContext& context, const std::string& name, UUID parent = {})
	{
		// The command reads the id out of its JSON, so the test knows the entity
		// without holding on to the command it moved into the stack.
		const UUID id{};
		Json::Document entityData = Json::Document::object();
		entityData["ID"] = id.ToString();
		entityData["Name"] = name;
		entityData["Parent"] = parent.IsValid() ? Json::Document(parent.ToString()) : Json::Document();
		entityData["Components"] = Json::Document::object();
		const Result<uint64_t> pushed =
			PushCommand(context, CreateScope<CreateEntityCommand>(std::move(entityData), UUID::Invalid(), 0), CommandSource::Rpc);
		CHECK(pushed.IsOk());
		return id;
	}

	// One component onto one entity through the editor's own command, which is how the
	// inspector adds one and how a test sets up what a `component.*` call then reads.
	void PushOneComponent(Basalt::Editor::EditorContext& context, UUID entity, std::string_view component,
		const Json::Document& fields = Json::Document::object())
	{
		const Result<uint64_t> added =
			PushCommand(context, CreateScope<AddComponentCommand>(entity, std::string(component), fields), CommandSource::UI);
		CHECK(added.IsOk());
	}

	// The edit scene's entity behind a UUID, for the checks that read the ECS rather
	// than the reply: the reply says what the handler meant, the component says what
	// happened.
	Entity EditEntity(Basalt::Editor::EditorContext& context, UUID id)
	{
		Scene* scene = context.GetEditScene();
		REQUIRE(scene != nullptr);
		const Entity entity = scene->FindEntityByUUID(id);
		REQUIRE(entity.IsValid());
		return entity;
	}

	// The `Entity` parameter naming one of the entities above.
	Json::Document NamedEntity(std::string_view name)
	{
		return Json::Document({
			{ "Name", name }
        });
	}
} // namespace

TEST_CASE("Rpc: the editor serves its own command list")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// The editor's own server, on the port it picked at start-up.
	const Basalt::Testing::RpcConnection connection = fixture.GetRpc();
	CHECK(connection.GetPort() != 0);
	CHECK(connection.GetToken().size() == 32);

	Json::Document params = Json::Document::object();
	params["IncludeSchemas"] = true;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("engine.listCommands", &params);

	const Json::Document commands = reply.ResultJson()["Commands"];
	REQUIRE(commands.is_array());
	CHECK(commands.size() >= 1);

	std::vector<std::string> methods;
	for (const Json::Document& entry : commands)
	{
		methods.push_back(entry["Method"].get<std::string>());
		const std::vector<Basalt::Editor::RpcValidationError> problems =
			Basalt::Editor::CheckSchema(entry["ParamsSchema"], entry["Method"].get<std::string>());
		CHECK(problems.empty());
	}
	CHECK(std::find(methods.begin(), methods.end(), "engine.listCommands") != methods.end());

	// The same registry the running editor answers from, so the two answers agree.
	const std::vector<const Editor::RpcCommandInfo*> registered = fixture.GetEditorLayer().GetCommandRegistry().List();
	CHECK(commands.size() == registered.size());
	CHECK(fixture.GetEditorLayer().GetContext().GetCommandRegistry() == &fixture.GetEditorLayer().GetCommandRegistry());
}

TEST_CASE("Rpc: engine.info succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("engine.info");
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	// The three fields an agent connects with: the versions and the process.
	CHECK(result["EngineVersion"].is_string());
	CHECK_FALSE(result["EngineVersion"].get<std::string>().empty());
	CHECK(result["ProtocolVersion"].get<int>() == Basalt::Editor::RpcProtocolVersion);
#if BS_DEBUG
	CHECK(result["BuildConfig"].get<std::string>() == "Debug");
#else
	CHECK(result["BuildConfig"].get<std::string>() == "Release");
#endif
	CHECK(result["Platform"].get<std::string>() == PlatformUtils::GetPlatformName());

	// The fixture runs headless, and a null-gpu fixture is the other honest answer.
	CHECK(result["Headless"].get<bool>() == true);
	CHECK(result["NullGpu"].get<bool>() == false);
	CHECK(result["PlayState"].get<std::string>() == "Edit");

	// A real device answers with its own names; --null-gpu has none.
	const bool hasGpu = fixture.GetEditorLayer().GetContext().GetDevice() != nullptr;
	const bool gpuIsNull = result["Gpu"].is_null();
	CHECK(gpuIsNull == !hasGpu);
	if (!gpuIsNull)
	{
		CHECK_FALSE(result["Gpu"]["Name"].get<std::string>().empty());
		CHECK(result["Gpu"]["ApiVersion"].is_string());
		CHECK(result["Gpu"]["DriverVersion"].is_string());
	}

	// The project the fixture opened, and a frame count that has already advanced.
	REQUIRE(result["Project"].is_object());
	CHECK(result["Project"]["Name"].get<std::string>() == "TestProject");
	CHECK(result["Project"]["Path"].get<std::string>().ends_with(".bsproj"));
	CHECK(result["Frame"].get<std::uint64_t>() >= 1);
}

TEST_CASE("Rpc: engine.info rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// engine.info takes nothing, so anything at all is a validation failure and
	// never reaches the main thread.
	Json::Document params = Json::Document::object();
	params["GiveMeEverything"] = true;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("engine.info", &params, 200);

	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: engine.ping succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("engine.ping");
	REQUIRE(first.Status == 200);
	const Json::Document result = first.ResultJson();
	CHECK(result["Frame"].get<std::uint64_t>() >= 1);

	// Section 11.3.2's third-resolution UTC stamp.
	const std::string time = result["Time"].get<std::string>();
	CHECK(time.size() == 24);
	CHECK(time.back() == 'Z');
	CHECK(time[10] == 'T');
	CHECK(time[13] == ':');
	CHECK(time[16] == ':');
	CHECK(time[19] == '.');

	// The frame moves on while the editor runs, and so does the clock.
	fixture.Tick(3);
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("engine.ping", nullptr, 200, 2);
	CHECK(second.ResultJson()["Frame"].get<std::uint64_t>() >= result["Frame"].get<std::uint64_t>() + 3);
	CHECK(second.ResultJson()["Time"].get<std::string>() >= time);
}

TEST_CASE("Rpc: engine.ping rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Frame"] = 12;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("engine.ping", &params, 200);

	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	const Json::Document errors = reply.ErrorJson()["data"]["Errors"];
	REQUIRE(errors.is_array());
	CHECK(errors.size() == 1);
	CHECK(errors[0]["Path"].get<std::string>() == "Frame");
}

TEST_CASE("Rpc: editor.getState succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A scene and a selection, so the answer describes something.
	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "State probe");
	context.GetSelection().Set({ id });

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.getState");
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	CHECK(result["PlayState"].get<std::string>() == "Edit");
	CHECK(result["RunningJobs"].get<int>() == 0);
	CHECK(result["AgentPaused"].get<bool>() == false);

	REQUIRE(result["Scene"].is_object());
	CHECK(result["Scene"]["Handle"].get<std::string>().size() == 16);
	CHECK(result["Scene"]["Path"].get<std::string>().ends_with(".scene"));
	CHECK(result["Scene"]["Dirty"].get<bool>() == true);

	const Json::Document selection = result["Selection"];
	REQUIRE(selection.is_array());
	REQUIRE(selection.size() == 1);
	CHECK(selection[0].get<std::string>() == id.ToString());
}

TEST_CASE("Rpc: editor.getState rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Scene"] = "whatever";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.getState", &params, 200);

	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: editor.history succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "History one");
	PushOneEntity(context, "History two");
	// The third comes from the UI, so the two sources appear in one answer.
	{
		Json::Document entityData = Json::Document::object();
		entityData["ID"] = UUID{}.ToString();
		entityData["Name"] = "History three";
		entityData["Parent"] = nullptr;
		entityData["Components"] = Json::Document::object();
		const Result<uint64_t> pushed =
			PushCommand(context, CreateScope<CreateEntityCommand>(std::move(entityData), UUID::Invalid(), 0), CommandSource::UI);
		REQUIRE(pushed.IsOk());
	}

	Json::Document params = Json::Document::object();
	params["Limit"] = 2;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.history", &params);
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	// Newest first, and only the requested number of them.
	const Json::Document entries = result["Entries"];
	REQUIRE(entries.is_array());
	REQUIRE(entries.size() == 2);
	CHECK(entries[0]["Description"].get<std::string>().find("History three") != std::string::npos);
	CHECK(entries[1]["Description"].get<std::string>().find("History two") != std::string::npos);
	CHECK(entries[0]["Source"].get<std::string>() == "UI");
	CHECK(entries[1]["Source"].get<std::string>() == "Rpc");
	CHECK(entries[0]["Applied"].get<bool>() == true);
	CHECK(entries[0]["Time"].get<std::string>().size() == 20);
	// Indexes descend, and the current index is the last entry's.
	CHECK(entries[0]["Index"].get<std::uint64_t>() > entries[1]["Index"].get<std::uint64_t>());
	CHECK(result["Current"].get<std::uint64_t>() == entries[0]["Index"].get<std::uint64_t>());
	CHECK(result["Base"].get<std::uint64_t>() <= result["Current"].get<std::uint64_t>());

	// An undo makes the entry below the cursor redoable, and `Applied` says so.
	const Basalt::Testing::RpcConnection::Reply undone = fixture.Call("editor.undo");
	REQUIRE(undone.Status == 200);
	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("editor.history", nullptr, 200, 2);
	const Json::Document afterEntries = after.ResultJson()["Entries"];
	CHECK(afterEntries[0]["Applied"].get<bool>() == false);
	CHECK(afterEntries[1]["Applied"].get<bool>() == true);
}

TEST_CASE("Rpc: editor.history rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Zero is below the minimum and 501 above the maximum of section 11.4.2.
	Json::Document zero = Json::Document::object();
	zero["Limit"] = 0;
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("editor.history", &zero, 200);
	REQUIRE(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document huge = Json::Document::object();
	huge["Limit"] = 501;
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("editor.history", &huge, 200, 2);
	REQUIRE(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document wrong = Json::Document::object();
	wrong["Limit"] = "many";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("editor.history", &wrong, 200, 3);
	REQUIRE(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: editor.undo succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Undoable");
	CHECK(context.GetEditScene()->GetEntityCount() > 0);

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.undo");
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();
	CHECK(result["Description"].get<std::string>().find("Undoable") != std::string::npos);
	CHECK(result["UndoIndex"].get<std::uint64_t>() >= 1);
	// The entity is gone, and the undo stack says the edit was taken back.
	CHECK_FALSE(context.GetEditScene()->FindEntityByUUID(id).IsValid());
	CHECK_FALSE(context.GetUndoStack().IsDirty());

	const Basalt::Testing::RpcConnection::Reply redo = fixture.Call("editor.redo");
	REQUIRE(redo.Status == 200);
	CHECK(context.GetEditScene()->FindEntityByUUID(id).IsValid());
	CHECK(redo.ResultJson()["UndoIndex"].get<std::uint64_t>() == result["UndoIndex"].get<std::uint64_t>());
}

TEST_CASE("Rpc: editor.undo rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Count"] = 3;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.undo", &params, 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: editor.undo refuses when there is nothing to undo")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// An empty stack is a state the command cannot serve, not a bad request.
	const Basalt::Testing::RpcConnection::Reply undo = fixture.Call("editor.undo");
	REQUIRE(undo.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
	const Basalt::Testing::RpcConnection::Reply redo = fixture.Call("editor.redo");
	REQUIRE(redo.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
}

TEST_CASE("Rpc: editor.redo rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Index"] = 1;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.redo", &params, 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: editor.undoTo succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "First");
	const UUID second = PushOneEntity(context, "Second");
	PushOneEntity(context, "Third");
	const std::uint64_t current = context.GetUndoStack().GetCurrentIndex();
	REQUIRE(current >= 3);

	Json::Document params = Json::Document::object();
	params["UndoIndex"] = static_cast<std::int64_t>(current - 2);
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.undoTo", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].get<std::uint64_t>() == current - 2);
	CHECK(reply.ResultJson()["Undone"].get<std::uint64_t>() == 2);
	CHECK(context.GetUndoStack().GetCurrentIndex() == current - 2);
	// The two oldest edits were taken back and the newest is still applied.
	CHECK_FALSE(context.GetEditScene()->FindEntityByUUID(second).IsValid());
}

TEST_CASE("Rpc: editor.undoTo rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document negative = Json::Document::object();
	negative["UndoIndex"] = -1;
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("editor.undoTo", &negative, 200);
	REQUIRE(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("editor.undoTo", &missing, 200, 2);
	REQUIRE(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	const Json::Document errors = second.ErrorJson()["data"]["Errors"];
	REQUIRE(errors.is_array());
	CHECK(errors.size() == 1);

	// In range but not applied yet: a state, not a schema problem.
	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	Json::Document future = Json::Document::object();
	future["UndoIndex"] = static_cast<std::int64_t>(context.GetUndoStack().GetCurrentIndex() + 10);
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("editor.undoTo", &future, 200, 3);
	REQUIRE(third.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: editor.setLogLevel succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const Basalt::LogLevel original = Log::GetLevel();

	Json::Document params = Json::Document::object();
	params["Level"] = "Error";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.setLogLevel", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["Previous"].get<std::string>() == Basalt::LogLevelToString(original));
	CHECK(reply.ResultJson()["Level"].get<std::string>() == "Error");
	CHECK(Basalt::Log::GetLevel() == Basalt::LogLevel::Error);

	// Back to what the process started with, so the rest of the run is unaffected.
	Json::Document restore = Json::Document::object();
	restore["Level"] = Basalt::LogLevelToString(original);
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("editor.setLogLevel", &restore, 200, 2);
	REQUIRE(second.Status == 200);
	CHECK(second.ResultJson()["Previous"].get<std::string>() == "Error");
	CHECK(Basalt::Log::GetLevel() == original);
}

TEST_CASE("Rpc: editor.setLogLevel rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Critical exists in the enumeration but is not a level an agent may choose.
	Json::Document critical = Json::Document::object();
	critical["Level"] = "Critical";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("editor.setLogLevel", &critical, 200);
	REQUIRE(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("editor.setLogLevel", &missing, 200, 2);
	REQUIRE(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Neither call reached the logger, so the level is whatever the run started with.
	CHECK(Basalt::Log::GetLevel() != Basalt::LogLevel::Critical);
}

TEST_CASE("Rpc: editor.quit succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.2: the reply is sent first and the exit happens after the frame.
	// The fixture ticks frames by hand rather than running the application's loop, so
	// what a test can see is that the close was asked for and that the editor is
	// still alive and still serving afterwards.
	Json::Document force = Json::Document::object();
	force["Force"] = true;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.quit", &force);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["Queued"].get<bool>() == true);
	CHECK(Basalt::Application::Get().IsCloseRequested());

	fixture.Tick(1);
	CHECK(fixture.IsRunning());
	// The dispatcher ran the request inside a frame of an editor that is closing, and
	// it still answers.
	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("engine.ping", nullptr, 200, 2);
	CHECK(after.ResultJson()["Frame"].get<std::uint64_t>() >= 1);
}

TEST_CASE("Rpc: editor.quit rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Force"] = "yes";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.quit", &params, 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	CHECK_FALSE(Basalt::Application::Get().IsCloseRequested());
}

TEST_CASE("Rpc: editor.quit refuses to lose unsaved changes")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "Unsaved");
	REQUIRE(context.GetUndoStack().IsDirty());

	// Force false against a dirty scene is the caller's problem, not a schema one.
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("editor.quit");
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
	CHECK_FALSE(Basalt::Application::Get().IsCloseRequested());
}

TEST_CASE("Rpc: project.info succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.info");
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	CHECK(result["Name"].get<std::string>() == "TestProject");
	CHECK(result["Path"].get<std::string>().ends_with("TestProject.bsproj"));
	CHECK(result["Directory"].get<std::string>().ends_with("Project"));
	CHECK(result["EngineVersion"].get<std::string>().size() > 1);
	CHECK(result["AssetCount"].get<std::uint64_t>() >= 1);

	// The startup scene is the one project.new writes, and it is in BuildScenes.
	const std::string startup = result["StartupScene"].get<std::string>();
	CHECK(startup.size() == 16);
	const Json::Document buildScenes = result["BuildScenes"];
	CHECK(buildScenes.is_array());
	CHECK(buildScenes.size() >= 1);
	CHECK(buildScenes[0].get<std::string>() == startup);

	// The scene the editor opened with, and no autosave of an earlier session.
	REQUIRE(result["OpenScene"].is_object());
	CHECK(result["OpenScene"]["Path"].get<std::string>().ends_with(".scene"));
	CHECK(result["RecoverableAutosaves"].is_array());
}

TEST_CASE("Rpc: project.info rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Verbose"] = true;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.info", &params, 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: project.getSettings succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// The whole document carries the defaults and the identity fields are not in it.
	const Basalt::Testing::RpcConnection::Reply all = fixture.Call("project.getSettings");
	REQUIRE(all.Status == 200);
	const Json::Document document = all.ResultJson()["Document"];
	CHECK(document["GameVersion"].is_string());
	// With defaults filled in, and without the four identity fields that are not
	// settings (10-Editor.md section 10.2.2).
	CHECK(document["GameVersion"].is_string());
	CHECK(document.contains("Format") == false);
	CHECK(document.contains("Name") == false);
	CHECK(document.contains("EngineVersion") == false);

	// One section is that section and nothing else -- and a section the project has
	// never written comes back empty rather than as an error.
	Json::Document window = Json::Document::object();
	window["Section"] = "Window";
	const Basalt::Testing::RpcConnection::Reply one = fixture.Call("project.getSettings", &window, 200, 2);
	REQUIRE(one.Status == 200);
	CHECK(one.ResultJson()["Document"].contains("GameVersion") == false);

	// The Project section is the identity and asset fields.
	Json::Document project = Json::Document::object();
	project["Section"] = "Project";
	const Basalt::Testing::RpcConnection::Reply top = fixture.Call("project.getSettings", &project, 200, 3);
	CHECK(top.ResultJson()["Document"]["StartupScene"].is_string());
	CHECK(top.ResultJson()["Document"].contains("Settings") == false);

	// `_paths` maps every handle the returned document names to its path.
	const Json::Document paths = top.ResultJson()["_paths"];
	CHECK(paths.is_object());
	const std::string startup = top.ResultJson()["Document"]["StartupScene"].get<std::string>();
	if (!startup.empty())
	{
		const Json::Document* path = Json::FindMember(paths, startup);
		REQUIRE(path != nullptr);
		CHECK(path->get<std::string>().ends_with(".scene"));
	}
}

TEST_CASE("Rpc: project.getSettings rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Section"] = "Nonsense";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.getSettings", &params, 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: project.setSettings succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string before = context.GetActiveProject()->GetFile().GameVersion;

	Json::Document patch = Json::Document::object();
	patch["Patch"] = Json::Document({
		{ "GameVersion", "9.9.9" }
    });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.setSettings", &patch);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].get<std::uint64_t>() >= 1);
	CHECK(context.GetActiveProject()->GetFile().GameVersion == "9.9.9");

	// It is one undo entry, and undo puts the old value back and rewrites the file.
	const Basalt::Testing::RpcConnection::Reply undo = fixture.Call("editor.undo");
	CHECK(undo.Status == 200);
	CHECK(context.GetActiveProject()->GetFile().GameVersion == before);

	// A patch merges rather than replaces, and so does a nested object: the second
	// patch adds a field to Settings.Window and keeps the first one's (RFC 7386).
	Json::Document width = Json::Document::object();
	width["Patch"] = Json::Document({
		{ "Settings", Json::Document({ { "Window", Json::Document({ { "Width", 800 } }) } }) }
    });
	REQUIRE(fixture.Call("project.setSettings", &width, 200, 2).Status == 200);
	Json::Document height = Json::Document::object();
	height["Patch"] = Json::Document({
		{ "Settings", Json::Document({ { "Window", Json::Document({ { "Height", 600 } }) } }) }
    });
	REQUIRE(fixture.Call("project.setSettings", &height, 200, 3).Status == 200);

	const Json::Document settings = fixture.Call("project.getSettings", nullptr, 200, 4).ResultJson()["Document"]["Settings"];
	CHECK(settings["Window"]["Width"].get<int>() == 800);
	CHECK(settings["Window"]["Height"].get<int>() == 600);
	// The undo above put GameVersion back, and the two patches touched only Settings,
	// so the value the undo restored is still the value on disk.
	CHECK(context.GetActiveProject()->GetFile().GameVersion == before);
}

TEST_CASE("Rpc: project.setSettings rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A patch that is not an object never reaches the handler.
	Json::Document scalar = Json::Document::object();
	scalar["Patch"] = "GameVersion";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("project.setSettings", &scalar, 200);
	REQUIRE(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();

	// The four identity fields are not settings, so a patch naming one is refused
	// rather than dropped: an agent that renamed the project this way would be
	// renaming a file out from under the editor that has it open.
	Json::Document rename = Json::Document::object();
	rename["Patch"] = Json::Document({
		{ "Name", "SomethingElse" }
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("project.setSettings", &rename, 200, 2);
	CHECK(second.Status == 200);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	CHECK(context.GetActiveProject()->GetName() == "TestProject");
}

TEST_CASE("Rpc: project.new succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const std::filesystem::path target = fixture.GetTempDirectory() / "Created" / "Tetris";
	Json::Document params = Json::Document::object();
	params["Directory"] = FileSystem::ToUtf8(target);
	params["Name"] = "Tetris";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.new", &params);
	REQUIRE(reply.Status == 200);

	const std::string created = reply.ResultJson()["Path"].get<std::string>();
	CHECK(created.ends_with("Tetris/Tetris.bsproj"));
	CHECK(std::filesystem::exists(FileSystem::FromUtf8(created)));
	CHECK(reply.ResultJson()["Directory"].get<std::string>().ends_with("Tetris"));
	// The skeleton of 10-Editor.md section 10.2.3 is on disk, and it is what is open.
	CHECK(std::filesystem::exists(target / "Assets" / "Scenes" / "Main.scene"));
	CHECK(fixture.GetEditorLayer().GetContext().GetActiveProject()->GetName() == "Tetris");
}

TEST_CASE("Rpc: project.new rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A name that does not match section 10.2.2's pattern.
	Json::Document badName = Json::Document::object();
	badName["Directory"] = FileSystem::ToUtf8(fixture.GetTempDirectory() / "Nope");
	badName["Name"] = "9 lives";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("project.new", &badName, 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A missing required parameter.
	Json::Document missing = Json::Document::object();
	missing["Name"] = "Tetris";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("project.new", &missing, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A directory that is not empty and was not forced is the engine's answer.
	Json::Document occupied = Json::Document::object();
	occupied["Directory"] = FileSystem::ToUtf8(fixture.GetProjectDirectory());
	occupied["Name"] = "Tetris";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("project.new", &occupied, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: project.open and project.close succeed")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Closing the project the fixture opened, then opening the one project.new made
	// and asserting on what the editor reports about it.
	const Basalt::Testing::RpcConnection::Reply closed = fixture.Call("project.close", nullptr, 200, 1);
	CHECK(closed.Status == 200);
	CHECK(fixture.GetEditorLayer().GetContext().GetActiveProject() == nullptr);

	const std::filesystem::path target = fixture.GetTempDirectory() / "Reopened";
	Json::Document created = Json::Document::object();
	created["Directory"] = FileSystem::ToUtf8(target);
	created["Name"] = "Reopened";
	created["Open"] = false;
	const Basalt::Testing::RpcConnection::Reply made = fixture.Call("project.new", &created, 200, 2);
	REQUIRE(made.Status == 200);

	Json::Document open = Json::Document::object();
	open["Path"] = FileSystem::ToUtf8(target);
	const Basalt::Testing::RpcConnection::Reply opened = fixture.Call("project.open", &open, 200, 3);
	REQUIRE(opened.Status == 200);
	CHECK(opened.ResultJson()["Name"].get<std::string>() == "Reopened");
	CHECK(opened.ResultJson()["Path"].get<std::string>().ends_with("Reopened.bsproj"));
	CHECK(fixture.GetEditorLayer().GetContext().GetActiveProject() != nullptr);
}

TEST_CASE("Rpc: project.open rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("project.open", &missing, 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A path that is not a project is the engine's NotFound, not a schema problem.
	Json::Document nowhere = Json::Document::object();
	nowhere["Path"] = FileSystem::ToUtf8(fixture.GetTempDirectory() / "NotAProject");
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("project.open", &nowhere, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: project.save succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "Saved by the agent");
	REQUIRE(context.GetUndoStack().IsDirty());

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.save");
	REQUIRE(reply.Status == 200);
	// The edit scene had a path, so the dirty scene was written ...
	CHECK(reply.ResultJson()["SavedScene"].is_string());
	CHECK_FALSE(context.GetUndoStack().IsDirty());
	// ... and the project file was not: it has not changed since it was opened, and
	// Save writes only what differs (10-Editor.md section 10.1.2's SaveProject).
	CHECK(reply.ResultJson()["SavedProject"].get<bool>() == false);

	// A second save has nothing left to write.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("project.save", nullptr, 200, 2);
	CHECK(again.ResultJson()["SavedScene"].is_null());
	CHECK(again.ResultJson()["SavedProject"].get<bool>() == false);
}

TEST_CASE("Rpc: project.save rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["SaveAs"] = "Scenes/Other.scene";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.save", &params, 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: project.clearCache succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// The fixture's import filled the cache, so there is something to delete.
	const std::filesystem::path cache = fixture.GetProjectDirectory() / "Cache";
	const bool hadCache = std::filesystem::exists(cache);

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.clearCache");
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["DeletedBytes"].is_number_unsigned());
	if (hadCache) CHECK_FALSE(std::filesystem::exists(cache));

	// Deleting an absent cache is a zero, not an error.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("project.clearCache", nullptr, 200, 2);
	CHECK(again.Status == 200);
	CHECK(again.ResultJson()["DeletedBytes"].get<std::uint64_t>() == 0);
}

TEST_CASE("Rpc: project.clearCache rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Keep"] = "Thumbnails";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("project.clearCache", &params, 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Cache"));
}

TEST_CASE("Rpc: selection.get succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID root = PushOneEntity(context, "Level");
	const UUID child = PushOneEntity(context, "Player", root);
	const UUID other = PushOneEntity(context, "Lights");

	// Nothing selected to begin with: an empty list and a null active entity.
	const Basalt::Testing::RpcConnection::Reply empty = fixture.Call("selection.get");
	REQUIRE(empty.Status == 200);
	CHECK(empty.ResultJson()["Entities"].is_array());
	CHECK(empty.ResultJson()["Entities"].empty());
	CHECK(empty.ResultJson()["Active"].is_null());

	// Selection order is the caller's, and the last entry is the active one.
	context.GetSelection().Set({ other, root, child });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("selection.get");
	REQUIRE(reply.Status == 200);
	const Json::Document entities = reply.ResultJson()["Entities"];
	REQUIRE(entities.size() == 3);
	CHECK(entities[0].get<std::string>() == other.ToString());
	CHECK(entities[1].get<std::string>() == root.ToString());
	CHECK(entities[2].get<std::string>() == child.ToString());
	CHECK(reply.ResultJson()["Active"].get<std::string>() == child.ToString());

	// And what the editor itself selected is what the command reports: the RPC layer
	// reads the same Selection object the hierarchy panel writes.
	context.GetSelection().Clear();
	const Basalt::Testing::RpcConnection::Reply cleared = fixture.Call("selection.get", nullptr, 200, 2);
	CHECK(cleared.ResultJson()["Entities"].empty());
	CHECK(cleared.ResultJson()["Active"].is_null());
}

TEST_CASE("Rpc: selection.get rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Entities"] = Json::Document::array();
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("selection.get", &params, 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: selection.set succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const uint64_t entriesBefore = context.GetUndoStack().GetEntries().size();
	const UUID root = PushOneEntity(context, "Board");
	const UUID child = PushOneEntity(context, "Cell", root);
	const uint64_t afterSetup = context.GetUndoStack().GetEntries().size();
	context.GetUndoStack().Clear();
	const uint64_t cleared = context.GetUndoStack().GetEntries().size();
	CHECK(afterSetup >= entriesBefore);

	// By name, and the reply is the selection the editor ended up with.
	Json::Document byName = Json::Document::object();
	byName["Entities"] = Json::Document::array();
	byName["Entities"].push_back(Json::Document({
		{ "Name", "Board" }
    }));
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("selection.set", &byName);
	REQUIRE(first.Status == 200);
	REQUIRE(first.ResultJson()["Entities"].size() == 1);
	CHECK(first.ResultJson()["Entities"][0].get<std::string>() == root.ToString());
	CHECK(context.GetSelection().GetActive() == root);

	// By path: the last entry is the active entity, so the inspector would show this.
	Json::Document byPath = Json::Document::object();
	byPath["Entities"] = Json::Document::array();
	byPath["Entities"].push_back(Json::Document({
		{ "Name", "Board" }
    }));
	byPath["Entities"].push_back(Json::Document({
		{ "Path", "Board/Cell" }
    }));
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("selection.set", &byPath, 200, 2);
	REQUIRE(second.Status == 200);
	CHECK(second.ResultJson()["Entities"][0].get<std::string>() == root.ToString());
	CHECK(second.ResultJson()["Entities"][1].get<std::string>() == child.ToString());
	CHECK(context.GetSelection().GetActive() == child);

	// By ID, and an empty list clears the selection.
	Json::Document byId = Json::Document::object();
	byId["Entities"] = Json::Document::array();
	byId["Entities"].push_back(child.ToString());
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("selection.set", &byId, 200, 3);
	CHECK(third.ResultJson()["Entities"][0].get<std::string>() == child.ToString());

	Json::Document none = Json::Document::object();
	none["Entities"] = Json::Document::array();
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("selection.set", &none, 200, 4);
	REQUIRE(fourth.Status == 200);
	CHECK(fourth.ResultJson()["Entities"].empty());
	CHECK(context.GetSelection().IsEmpty());

	// Section 11.4.13: not undoable. Selecting is editor state, not scene state, so
	// nothing went onto the stack and the scene is not dirty because of it.
	CHECK(context.GetUndoStack().GetEntries().size() == cleared);
	CHECK_FALSE(context.GetUndoStack().IsDirty());
}

TEST_CASE("Rpc: selection.set rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID root = PushOneEntity(context, "Only");

	// Not an array.
	Json::Document scalar = Json::Document::object();
	scalar["Entities"] = "Only";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("selection.set", &scalar, 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An EntityRef with two ways of naming the entity has two readings.
	Json::Document both = Json::Document::object();
	both["Entities"] = Json::Document::array();
	both["Entities"].push_back(Json::Document({
		{ "ID",   root.ToString() },
        { "Name", "Only"          }
    }));
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("selection.set", &both, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A UUID that is not a UUID.
	Json::Document broken = Json::Document::object();
	broken["Entities"] = Json::Document::array();
	broken["Entities"].push_back("not-a-uuid");
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("selection.set", &broken, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: selection.set reports what it could not resolve")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID first = PushOneEntity(context, "Same");
	const UUID second = PushOneEntity(context, "Same");
	const UUID absent = UUID::FromString("0123456789abcdef").GetValue();

	// A name that matches nothing is NotFound.
	Json::Document missing = Json::Document::object();
	missing["Entities"] = Json::Document::array();
	missing["Entities"].push_back(Json::Document({
		{ "Name", "Nowhere" }
    }));
	const Basalt::Testing::RpcConnection::Reply noMatch = fixture.Call("selection.set", &missing);
	REQUIRE(noMatch.Status == 200);
	CHECK(noMatch.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// An ID that is a UUID and not an entity is NotFound too.
	Json::Document gone = Json::Document::object();
	gone["Entities"] = Json::Document::array();
	gone["Entities"].push_back(absent.ToString());
	const Basalt::Testing::RpcConnection::Reply noEntity = fixture.Call("selection.set", &gone, 200, 2);
	CHECK(noEntity.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A name that matches two is Ambiguous, and the answer names both of them so the
	// caller can pick (section 11.3.2's data.Candidates).
	Json::Document twice = Json::Document::object();
	twice["Entities"] = Json::Document::array();
	twice["Entities"].push_back(Json::Document({
		{ "Name", "Same" }
    }));
	const Basalt::Testing::RpcConnection::Reply ambiguous = fixture.Call("selection.set", &twice, 200, 3);
	REQUIRE(ambiguous.Status == 200);
	CHECK(ambiguous.ErrorCode() == static_cast<int>(RpcErrorCode::Ambiguous));
	const Json::Document candidates = ambiguous.ErrorJson()["data"]["Candidates"];
	REQUIRE(candidates.is_array());
	REQUIRE(candidates.size() == 2);
	std::vector<std::string> found;
	for (const Json::Document& candidate : candidates)
	{
		found.push_back(candidate["ID"].get<std::string>());
		CHECK(candidate["Path"].get<std::string>() == "Same");
	}
	std::sort(found.begin(), found.end());
	CHECK(found[0] == std::min(first.ToString(), second.ToString()));
	CHECK(found[1] == std::max(first.ToString(), second.ToString()));

	// Nothing was selected by any of the three: a half-applied selection would be
	// worse than an error.
	CHECK(context.GetSelection().IsEmpty());
}

TEST_CASE("Rpc: component.types succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.types");
	REQUIRE(reply.Status == 200);
	const Json::Document components = reply.ResultJson()["Components"];
	REQUIRE(components.is_array());
	CHECK(components.size() > 10);

	// Section 11.4.6's example, field for field: the descriptor is the one authority,
	// so what the listing says is what the scene file stores and the inspector draws.
	const Json::Document* box = nullptr;
	for (const Json::Document& entry : components)
	{
		if (entry["Name"].get<std::string>() == "BoxCollider") box = &entry;
	}
	REQUIRE(box != nullptr);
	CHECK((*box)["Removable"].get<bool>());

	const Json::Document* halfExtents = nullptr;
	for (const Json::Document& field : (*box)["Fields"])
	{
		if (field["Name"].get<std::string>() == "HalfExtents") halfExtents = &field;
	}
	REQUIRE(halfExtents != nullptr);
	CHECK((*halfExtents)["Type"].get<std::string>() == "Vec3");
	CHECK((*halfExtents)["Min"].get<double>() == doctest::Approx(0.001));
	CHECK((*halfExtents)["Max"].get<double>() == doctest::Approx(10000.0));
	CHECK_FALSE((*halfExtents)["ReadOnly"].get<bool>());
	const Json::Document defaults = (*halfExtents)["Default"];
	REQUIRE(defaults.size() == 3);
	CHECK(defaults[0].get<double>() == doctest::Approx(0.5));

	// An enumerated field names its values, and an enum field's default is a name
	// rather than the integer the reflection stores.
	const Json::Document* rigidBody = nullptr;
	for (const Json::Document& entry : components)
	{
		if (entry["Name"].get<std::string>() == "RigidBody") rigidBody = &entry;
	}
	REQUIRE(rigidBody != nullptr);
	const Json::Document* bodyType = nullptr;
	for (const Json::Document& field : (*rigidBody)["Fields"])
	{
		if (field["Name"].get<std::string>() == "Type") bodyType = &field;
	}
	REQUIRE(bodyType != nullptr);
	CHECK((*bodyType)["Type"].get<std::string>() == "Enum");
	CHECK((*bodyType)["EnumValues"].size() == 3);
	CHECK((*bodyType)["EnumValues"][0].get<std::string>() == "Static");
	CHECK((*bodyType)["Default"].get<std::string>() == "Dynamic");

	// Section 5.1.1: the components every entity has are listed, and saying they
	// cannot be removed is the whole point of the flag.
	for (const Json::Document& entry : components)
	{
		const std::string name = entry["Name"].get<std::string>();
		if (name == "ID" || name == "Name" || name == "Transform" || name == "Relationship")
		{
			CHECK_FALSE(entry["Removable"].get<bool>());
		}
	}
	// The ones only the engine writes are not offered at all.
	for (const Json::Document& entry : components)
	{
		const std::string name = entry["Name"].get<std::string>();
		CHECK(name != "WorldTransform");
		CHECK(name != "Inactive");
	}
}

TEST_CASE("Rpc: component.types rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Component"] = "Camera";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.types", &params);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: component.schema succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Component"] = "Camera";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.schema", &params);
	REQUIRE(reply.Status == 200);

	const Json::Document schema = reply.ResultJson()["Schema"];
	REQUIRE(schema.is_object());
	CHECK(schema["type"].get<std::string>() == "object");
	CHECK_FALSE(schema["additionalProperties"].get<bool>());
	// Nothing is required: a patch names what it changes.
	CHECK(schema["required"].empty());

	const Json::Document projection = schema["properties"]["Projection"];
	CHECK(projection["enum"].size() == 2);
	CHECK(projection["enum"][0].get<std::string>() == "Perspective");
	const Json::Document fieldOfView = schema["properties"]["FieldOfView"];
	CHECK(fieldOfView["type"].get<std::string>() == "number");
	CHECK(fieldOfView["minimum"].get<double>() == doctest::Approx(1.0));
	CHECK(fieldOfView["maximum"].get<double>() == doctest::Approx(179.0));

	// A read-only field is a property an agent may read and not write, and the marker
	// is how that travels: `readOnly` is not a keyword this engine enforces.
	Json::Document idParams = Json::Document::object();
	idParams["Component"] = "ID";
	const Basalt::Testing::RpcConnection::Reply idSchema = fixture.Call("component.schema", &idParams, 200, 2);
	REQUIRE(idSchema.Status == 200);
	CHECK(idSchema.ResultJson()["Schema"]["properties"]["ID"]["x-basalt-readonly"].get<bool>());

	// Every schema this command serves is one the validator understands, so a schema
	// that drifted out of the dialect of section 11.3.1 fails here.
	const std::vector<Basalt::Editor::RpcValidationError> problems = Basalt::Editor::CheckSchema(schema, "component.schema");
	CHECK(problems.empty());

	// A component the engine does not have.
	Json::Document missing = Json::Document::object();
	missing["Component"] = "NoSuchComponent";
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("component.schema", &missing, 200, 3);
	CHECK(fourth.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: component.schema rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A number is not a component name.
	Json::Document params = Json::Document::object();
	params["Component"] = 7;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.schema", &params);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// And nothing at all.
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.schema", nullptr, 200);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: component.add succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Floor");
	context.GetUndoStack().Clear();

	// The spec's example: a component with one of its fields named.
	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Floor");
	params["Component"] = "RigidBody";
	params["Fields"] = Json::Document({
		{ "Type", "Static" },
        { "Mass", 2.5      }
    });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.add", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].is_number());
	CHECK(reply.ResultJson()["Clamped"].empty());
	CHECK(context.GetUndoStack().IsDirty());

	// The values are the component's, not the reply's: read them off the entity.
	const Entity entity = EditEntity(context, id);
	CHECK(entity.HasComponent<RigidBodyComponent>());
	CHECK(entity.GetComponent<RigidBodyComponent>().Type == BodyType::Static);
	CHECK(entity.GetComponent<RigidBodyComponent>().Mass == doctest::Approx(2.5f));

	// A component whose fields the registry refused does not stay behind: the add is
	// one thing or nothing (section 10.4.2).
	Json::Document bad = Json::Document::object();
	bad["Entity"] = NamedEntity("Floor");
	bad["Component"] = "RigidBody";
	bad["Fields"] = Json::Document({
		{ "Type", "Static" }
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.add", &bad, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// And a component with no fields at all, which is what `{}` means.
	Json::Document plain = Json::Document::object();
	plain["Entity"] = NamedEntity("Floor");
	plain["Component"] = "BoxCollider";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.add", &plain, 200, 3);
	REQUIRE(third.Status == 200);
	CHECK(EditEntity(context, id).HasComponent<BoxColliderComponent>());
}

TEST_CASE("Rpc: component.add rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Wall");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Wall");
	params["Component"] = "NoSuchComponent";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("component.add", &params);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
	CHECK(first.ErrorJson()["data"].contains("What"));

	// A field the component does not have.
	Json::Document unknownField = Json::Document::object();
	unknownField["Entity"] = NamedEntity("Wall");
	unknownField["Component"] = "RigidBody";
	unknownField["Fields"] = Json::Document({
		{ "Nonsense", 1 }
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.add", &unknownField, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An entity that is not there.
	Json::Document missing = Json::Document::object();
	missing["Entity"] = NamedEntity("Nowhere");
	missing["Component"] = "RigidBody";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.add", &missing, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Nothing was added by any of the three.
	CHECK_FALSE(EditEntity(context, id).HasComponent<RigidBodyComponent>());
	CHECK_FALSE(EditEntity(context, id).HasComponent<BoxColliderComponent>());
}

TEST_CASE("Rpc: component.get succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Shot Camera");
	PushOneComponent(context, id, "Camera");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Shot Camera");
	params["Component"] = "Camera";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.get", &params);
	REQUIRE(reply.Status == 200);

	// Every field the component stores, including the ones never written: an agent
	// that reads a field must not have to know whether it was ever set.
	const Json::Document fields = reply.ResultJson()["Fields"];
	CHECK(fields["Projection"].get<std::string>() == "Perspective");
	CHECK(fields["FieldOfView"].get<double>() == doctest::Approx(60.0));
	CHECK(fields["NearClip"].get<double>() == doctest::Approx(0.1));
	CHECK(fields["FarClip"].get<double>() == doctest::Approx(1000.0));

	// A component the entity does not have is NotFound, not an empty object.
	Json::Document absent = Json::Document::object();
	absent["Entity"] = NamedEntity("Shot Camera");
	absent["Component"] = "RigidBody";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.get", &absent, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: component.get rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "Only");

	// `Context` is one of two words.
	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Only");
	params["Component"] = "Camera";
	params["Context"] = "Nowhere";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("component.get", &params);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An EntityRef that names nothing.
	Json::Document missing = Json::Document::object();
	missing["Entity"] = "not-a-uuid";
	missing["Component"] = "Camera";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.get", &missing, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// And no component named.
	Json::Document none = Json::Document::object();
	none["Entity"] = NamedEntity("Only");
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.get", &none, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: component.remove succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Crate");
	PushOneComponent(context, id, "RigidBody");
	PushOneComponent(context, id, "BoxCollider");
	context.GetUndoStack().Clear();

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Crate");
	params["Component"] = "RigidBody";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.remove", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].is_number());
	CHECK_FALSE(EditEntity(context, id).HasComponent<RigidBodyComponent>());
	// The other component is untouched: the call named one component.
	CHECK(EditEntity(context, id).HasComponent<BoxColliderComponent>());

	// Undo puts it back (10-Editor.md section 10.4.1).
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(EditEntity(context, id).HasComponent<RigidBodyComponent>());

	// A component every entity has cannot be taken away.
	Json::Document transform = Json::Document::object();
	transform["Entity"] = NamedEntity("Crate");
	transform["Component"] = "Transform";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.remove", &transform, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// And a component the entity never had.
	Json::Document absent = Json::Document::object();
	absent["Entity"] = NamedEntity("Crate");
	absent["Component"] = "PointLight";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.remove", &absent, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: component.remove rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "Door");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Door");
	params["Component"] = "NoSuchComponent";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("component.remove", &params);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A write to Edit while the editor is not in Edit is refused, and there is no play
	// mode here, so what is refused is the other half of section 11.3.4's rules: a
	// Context of Play outside play mode.
	Json::Document play = Json::Document::object();
	play["Entity"] = NamedEntity("Door");
	play["Component"] = "RigidBody";
	play["Context"] = "Play";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.remove", &play, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));

	// No entity.
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.remove", nullptr, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: component.set succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Shot Camera");
	PushOneComponent(context, id, "Camera");
	context.GetUndoStack().Clear();

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Shot Camera");
	params["Component"] = "Camera";
	params["Fields"] = Json::Document({
		{ "Projection",       "Orthographic" },
        { "OrthographicSize", 24             }
    });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.set", &params);
	REQUIRE(reply.Status == 200);

	// `Applied` is what the component holds now, not what was asked for.
	const Json::Document applied = reply.ResultJson()["Applied"];
	CHECK(applied["Projection"].get<std::string>() == "Orthographic");
	CHECK(applied["OrthographicSize"].get<double>() == doctest::Approx(24.0));
	CHECK(reply.ResultJson()["Clamped"].empty());
	CHECK(reply.ResultJson()["UndoIndex"].is_number());

	const Entity entity = EditEntity(context, id);
	CHECK(entity.GetComponent<CameraComponent>().Projection == ProjectionType::Orthographic);
	CHECK(entity.GetComponent<CameraComponent>().OrthographicSize == doctest::Approx(24.0f));

	// A partial update leaves the fields it did not name alone.
	CHECK(entity.GetComponent<CameraComponent>().FieldOfView == doctest::Approx(60.0f));

	// And it is one undo entry, so undoing restores both fields.
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(entity.GetComponent<CameraComponent>().Projection == ProjectionType::Perspective);
	CHECK(entity.GetComponent<CameraComponent>().OrthographicSize == doctest::Approx(10.0f));
}

TEST_CASE("Rpc: component.set reports what it clamped")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Wide");
	PushOneComponent(context, id, "Camera");

	// Section 11.4.6's example: a value outside the field's range is clamped and the
	// reply says which field was, so a caller does not have to read the value back to
	// find out what was stored.
	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Wide");
	params["Component"] = "Camera";
	params["Fields"] = Json::Document({
		{ "FieldOfView", 5000 }
    });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.set", &params);
	REQUIRE(reply.Status == 200);
	const Json::Document clamped = reply.ResultJson()["Clamped"];
	REQUIRE(clamped.size() == 1);
	CHECK(clamped[0].get<std::string>() == "Camera.FieldOfView");
	CHECK(reply.ResultJson()["Applied"]["FieldOfView"].get<double>() == doctest::Approx(179.0));
	CHECK(EditEntity(context, id).GetComponent<CameraComponent>().FieldOfView == doctest::Approx(179.0f));
}

TEST_CASE("Rpc: component.set rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "ReadOnly");
	PushOneComponent(context, id, "Camera");

	// Fields is required: a write with nothing to write is a mistake, not a no-op.
	Json::Document nothing = Json::Document::object();
	nothing["Entity"] = NamedEntity("ReadOnly");
	nothing["Component"] = "Camera";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("component.set", &nothing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A read-only field: the ID component stores the entity's id and nothing writes it
	// but the engine (03-CoreSystems.md section 3.10.3).
	Json::Document readOnly = Json::Document::object();
	readOnly["Entity"] = NamedEntity("ReadOnly");
	readOnly["Component"] = "ID";
	readOnly["Fields"] = Json::Document({
		{ "ID", "0000000000000000" }
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.set", &readOnly, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A field the component does not have.
	Json::Document unknown = Json::Document::object();
	unknown["Entity"] = NamedEntity("ReadOnly");
	unknown["Component"] = "Camera";
	unknown["Fields"] = Json::Document({
		{ "Nonsense", 1 }
    });
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.set", &unknown, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A component the entity does not have.
	Json::Document absent = Json::Document::object();
	absent["Entity"] = NamedEntity("ReadOnly");
	absent["Component"] = "RigidBody";
	absent["Fields"] = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("component.set", &absent, 200, 4);
	CHECK(fourth.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: component.fitCollider succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = PushOneEntity(context, "Prop");
	// The built-in capsule is 2 m along Y and 1 m across, so the colliders that come
	// out of fitting it are visibly not the defaults.
	Json::Document meshFields = Json::Document::object();
	meshFields["Mesh"] = UUID(BuiltinAssets::MeshCapsule).ToString();
	PushOneComponent(context, id, "Mesh", meshFields);
	PushOneComponent(context, id, "BoxCollider");
	PushOneComponent(context, id, "CapsuleCollider");
	context.GetUndoStack().Clear();

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Prop");
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.fitCollider", &params);
	REQUIRE(reply.Status == 200);

	const Json::Document fitted = reply.ResultJson()["Fitted"];
	REQUIRE(fitted.size() == 2);
	CHECK(fitted[0].get<std::string>() == "BoxCollider");
	CHECK(fitted[1].get<std::string>() == "CapsuleCollider");
	CHECK(reply.ResultJson()["UndoIndex"].is_number());

	const Entity entity = EditEntity(context, id);
	const glm::vec3 halfExtents = entity.GetComponent<BoxColliderComponent>().HalfExtents;
	CHECK(halfExtents.x == doctest::Approx(0.5f));
	CHECK(halfExtents.y == doctest::Approx(1.0f));
	CHECK(halfExtents.z == doctest::Approx(0.5f));
	// The capsule keeps the width it is as wide as, and what is left of Y is the
	// cylindrical part.
	CHECK(entity.GetComponent<CapsuleColliderComponent>().Radius == doctest::Approx(0.5f));
	CHECK(entity.GetComponent<CapsuleColliderComponent>().HalfHeight == doctest::Approx(0.5f));

	// One entry for the whole call, so one undo takes all of it back.
	CHECK(context.GetUndoStack().GetEntries().size() == 1);
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(entity.GetComponent<BoxColliderComponent>().HalfExtents.y == doctest::Approx(0.5f));
}

TEST_CASE("Rpc: component.fitCollider rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID bare = PushOneEntity(context, "Bare");
	const UUID untextured = PushOneEntity(context, "Untextured");
	Json::Document meshFields = Json::Document::object();
	meshFields["Mesh"] = UUID(BuiltinAssets::MeshCube).ToString();
	PushOneComponent(context, untextured, "Mesh", meshFields);

	// No Mesh component.
	Json::Document noMesh = Json::Document::object();
	noMesh["Entity"] = NamedEntity("Bare");
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("component.fitCollider", &noMesh);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A Mesh and no collider to fit.
	Json::Document noCollider = Json::Document::object();
	noCollider["Entity"] = NamedEntity("Untextured");
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("component.fitCollider", &noCollider, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Nothing was fitted by either.
	CHECK_FALSE(EditEntity(context, bare).HasComponent<BoxColliderComponent>());

	// No entity named.
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("component.fitCollider", nullptr, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: every namespace rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Every command the registry holds, asked for something it does not have. The
	// schema refuses the request before it is queued, so no handler runs and no
	// command mutates anything -- including editor.quit, which is in this list.
	const Basalt::Testing::RpcConnection::Reply listed = fixture.Call("engine.listCommands");
	REQUIRE(listed.Status == 200);
	const Json::Document commands = listed.ResultJson()["Commands"];
	REQUIRE(commands.is_array());
	CHECK(commands.size() >= 20);

	for (const Json::Document& command : commands)
	{
		const std::string method = command["Method"].get<std::string>();
		CAPTURE(method);
		Json::Document params = Json::Document::object();
		params["NoSuchParameter"] = 1;
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call(method, &params);
		CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	}
}
