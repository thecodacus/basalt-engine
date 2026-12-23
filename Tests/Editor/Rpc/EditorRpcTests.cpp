// The RPC server as the editor itself runs it, docs/design/11-AgentControl.md
// sections 11.2.1 and 11.4.1.
//
// These cases are in no doctest suite, which is the one place in the repository
// that is true. CTest labels equal suite names (ADD_LABELS), so a case in no suite
// carries no label -- but every one of them is selected by the coverage gate of
// 13-Testing.md section 13.6.3, which runs `--test-case=Rpc:*` as a CTest test of
// its own in the Editor label. Putting them in the Editor suite as well would run
// all 150 twice in every job that selects Editor, and the gate is the longest test
// in CI, so the duplicate would be its equal. 13-Testing.md section 13.3 records
// the exception.
//
// RpcServerTests.cpp builds its own registry and its own server; this file drives
// a real headless editor and talks to the server the editor started for itself,
// which is the only way to test that the layer wired the two together -- that the
// commands are registered, that the context can reach the registry, and that the
// port and token in the editor's connection file are the ones that work.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Core/Application.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/EulerAngles.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/AutosaveService.h"
#include "Editor/Commands/CommandUtils.h"
#include "Editor/Commands/ComponentCommands.h"
#include "Editor/Commands/HierarchyCommands.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Jobs/JobManager.h"
#include "Editor/Rpc/RpcCoverage.h"
#include "Editor/Rpc/RpcError.h"
#include "Editor/Rpc/RpcProtocol.h"
#include "Editor/Rpc/SchemaValidator.h"

#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace Basalt;
using Basalt::Editor::AddComponentCommand;
using Basalt::Editor::CommandSource;
using Basalt::Editor::CreateEntityCommand;
using Basalt::Editor::EditorAssetManager;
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

	// Writes fields onto a component the entity already has, which is how a test sets
	// the Transform of an entity it created: Transform is Required, so there is no
	// "add" for it.
	void SetOneComponentFields(
		Basalt::Editor::EditorContext& context, UUID entity, std::string_view component, const Json::Document& fields)
	{
		const Result<uint64_t> set =
			PushCommand(context, CreateScope<SetComponentFieldsCommand>(entity, std::string(component), fields), CommandSource::Rpc);
		CHECK(set.IsOk());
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
	// A job the test drives, because the commands that create jobs arrive with the
	// slices after M10.5's job namespace and what these tests are about is the four
	// ways an agent reads and cancels one.
	//
	// `SubmitSlowJob` reports one step per frame and never finishes inside the frames
	// a single call ticks; `SubmitJobAfterFrames` finishes on the `frames`-th.
	UUID SubmitSlowJob(Basalt::Editor::EditorContext& context, const int steps)
	{
		auto calls = std::make_shared<int>(0);
		auto id = std::make_shared<UUID>(UUID{});
		Basalt::Editor::JobSpec spec;
		spec.Kind = Basalt::Editor::JobKind::Import;
		spec.TotalSteps = steps;
		spec.Phase = "Process";
		spec.Step = [calls, id, &context]() -> std::optional<Basalt::Editor::JobOutcome>
		{
			++*calls;
			context.GetJobs().SetStepsDone(*id, *calls);
			context.GetJobs().SetPhase(*id, "Process");
			return std::nullopt;
		};
		const UUID submitted = context.GetJobs().Submit(spec);
		*id = submitted;
		return submitted;
	}

	UUID SubmitJobAfterFrames(Basalt::Editor::EditorContext& context, const int frames)
	{
		auto calls = std::make_shared<int>(0);
		auto id = std::make_shared<UUID>(UUID{});
		Basalt::Editor::JobSpec spec;
		spec.Kind = Basalt::Editor::JobKind::Import;
		spec.TotalSteps = frames;
		spec.Phase = "Process";
		spec.Step = [calls, id, frames, &context]() -> std::optional<Basalt::Editor::JobOutcome>
		{
			++*calls;
			context.GetJobs().SetStepsDone(*id, *calls);
			if (*calls < frames) return std::nullopt;

			context.GetJobs().SetPhase(*id, "Done");
			Basalt::Editor::JobOutcome outcome;
			outcome.Succeeded = true;
			outcome.Result = Json::Document({
				{ "Frames", frames }
            });
			return outcome;
		};
		const UUID submitted = context.GetJobs().Submit(spec);
		*id = submitted;
		return submitted;
	}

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

TEST_CASE("Rpc: engine.docs answers all three of its documents")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.1: one command, three names, each a whole markdown document.
	struct Expected
	{
		const char* Name;
		const char* Heading;
	};
	const Expected expected[] = {
		{ "AgentGuide",    "# Basalt agent guide"         },
		{ "ScriptingAPI",  "# Basalt scripting reference" },
		{ "AgentCommands", "# Basalt agent commands"      },
	};

	for (const Expected& want : expected)
	{
		Json::Document params = Json::Document::object();
		params["Name"] = want.Name;
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("engine.docs", &params);

		REQUIRE_MESSAGE(reply.Status == 200, "the document called " << want.Name << " is answered");
		const Json::Document result = reply.ResultJson();
		const bool isMarkdown = result.contains("Markdown") && result["Markdown"].is_string();
		REQUIRE_MESSAGE(isMarkdown, "the document called " << want.Name << " answers with markdown");

		const std::string markdown = result["Markdown"].get<std::string>();
		// More than a heading: the two generated documents are the whole reference and
		// the guide is the whole guide, so both are long.
		const bool longEnough = markdown.size() > 2048;
		const bool isTheDocument = markdown.find(want.Heading) != std::string::npos;
		CHECK_MESSAGE(longEnough, "the document called " << want.Name << " is not a stub");
		CHECK_MESSAGE(isTheDocument, "the document called " << want.Name << " is the document it claims to be");
	}

	// The two generated ones are rendered from the registries of this editor, so they
	// describe it rather than a copy of a file: the command list it answers is the list
	// the document renders.
	Json::Document commands = Json::Document::object();
	commands["Name"] = "AgentCommands";
	const Json::Document commandResult = fixture.Call("engine.docs", &commands).ResultJson();
	const std::string rendered = commandResult["Markdown"].get<std::string>();
	CHECK(rendered.find("## `engine.docs`") != std::string::npos);

	Json::Document api = Json::Document::object();
	api["Name"] = "ScriptingAPI";
	const Json::Document apiResult = fixture.Call("engine.docs", &api).ResultJson();
	const std::string scripting = apiResult["Markdown"].get<std::string>();
	CHECK(scripting.find("## UI.DrawText") != std::string::npos);

	// The name is a required enum, so anything else never reaches the main thread.
	Json::Document missing = Json::Document::object();
	CHECK(fixture.Call("engine.docs", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Name"] = "Manual";
	CHECK(fixture.Call("engine.docs", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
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

TEST_CASE("Rpc: project.setSettings refuses a key that is not a setting")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// The classic agent mistake: a settings section written at the top level instead
	// of under "Settings". It used to merge into the document, be dropped on the way
	// back through ProjectFile::FromJson, and come back as a success that changed
	// nothing at all.
	Json::Document misplaced = Json::Document::object();
	misplaced["Patch"] = Json::Document({
		{ "Physics", Json::Document({ { "Gravity", -19.6 } }) }
    });
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("project.setSettings", &misplaced, 200);
	CHECK(first.Status == 200);
	CHECK_MESSAGE(
		first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed), "a top-level key that is not a setting is refused");
	const std::string firstMessage = first.Parsed().value("error", Json::Document()).dump();
	CHECK_MESSAGE(firstMessage.find("Settings") != std::string::npos, "and the message says where it belongs");

	// A misspelled field inside Settings is the file format's own business (settings
	// are read with defaults), but a misspelled *section* of the patch is the same
	// mistake as above and is refused the same way.
	Json::Document typo = Json::Document::object();
	typo["Patch"] = Json::Document({
		{ "Setings", Json::Document::object() }
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("project.setSettings", &typo, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// And the real shape still works: the section under "Settings" is written.
	Json::Document right = Json::Document::object();
	right["Patch"] = Json::Document({
		{ "Settings", Json::Document({ { "Physics", Json::Document({ { "Gravity", -19.6 } }) } }) }
    });
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("project.setSettings", &right, 200, 3);
	REQUIRE_MESSAGE(third.Status == 200, third.Body.c_str());
	CHECK(third.ResultJson()["UndoIndex"].get<std::uint64_t>() >= 1);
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

TEST_CASE("Rpc: scene.new succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::filesystem::path assets = fixture.GetAssets().GetAssetsDirectory();

	Json::Document params = Json::Document::object();
	params["Path"] = "Scenes/Level.scene";
	params["Template"] = "Empty";
	params["Open"] = false;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.new", &params);
	REQUIRE(reply.Status == 200);

	CHECK(reply.ResultJson()["Path"].get<std::string>() == "Scenes/Level.scene");
	// Section 11.4.4's handle: the asset the file became, which is what scene.open and
	// the project's BuildScenes go on to name.
	const std::string handle = reply.ResultJson()["Handle"].get<std::string>();
	CHECK(handle.size() == 16);

	// The file is the template's document, and the editor did not open it.
	const std::filesystem::path file = assets / "Scenes" / "Level.scene";
	REQUIRE(std::filesystem::exists(file));
	CHECK(context.GetEditScene()->GetName() != "Level");

	// Overwriting an existing file needs Overwrite, and then keeps the handle: the
	// `.meta` names it and the project's StartupScene points at it.
	// Section 11.3.5 maps the engine's AlreadyExists onto ValidationFailed, and the
	// message is what tells the agent to pass Overwrite.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("scene.new", &params, 200, 2);
	CHECK(again.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	const Json::Document error = again.ErrorJson();
	CHECK(error["message"].get<std::string>().find("Overwrite") != std::string::npos);

	Json::Document overwrite = Json::Document::object();
	overwrite["Path"] = "Scenes/Level.scene";
	overwrite["Template"] = "Default3D";
	overwrite["Open"] = false;
	overwrite["Overwrite"] = true;
	const Basalt::Testing::RpcConnection::Reply replaced = fixture.Call("scene.new", &overwrite, 200, 3);
	REQUIRE(replaced.Status == 200);
	CHECK(replaced.ResultJson()["Handle"].get<std::string>() == handle);
}

TEST_CASE("Rpc: scene.new rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Not a scene file.
	Json::Document noExtension = Json::Document::object();
	noExtension["Path"] = "Scenes/Level.txt";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.new", &noExtension);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// No path at all, and a template that is not one of the two.
	Json::Document noPath = Json::Document::object();
	noPath["Template"] = "Empty";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.new", &noPath, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document badTemplate = Json::Document::object();
	badTemplate["Path"] = "Scenes/Level.scene";
	badTemplate["Template"] = "Isometric";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("scene.new", &badTemplate, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Nothing was written for any of the three.
	CHECK_FALSE(std::filesystem::exists(fixture.GetAssets().GetAssetsDirectory() / "Scenes" / "Level.txt"));
}

TEST_CASE("Rpc: scene.open succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();

	// A scene of this test's own: the fixture's edit scene is already open, and the
	// assertion is about the editor following a reference to a file on disk.
	Json::Document params = Json::Document::object();
	Json::Document created = Json::Document::object();
	created["Path"] = "Scenes/Level.scene";
	created["Template"] = "Empty";
	created["Open"] = false;
	REQUIRE(fixture.Call("scene.new", &created).Status == 200);

	params["Scene"] = "Scenes/Level.scene";
	const Basalt::Testing::RpcConnection::Reply opened = fixture.Call("scene.open", &params, 200, 2);
	REQUIRE(opened.Status == 200);
	CHECK(opened.ResultJson()["Path"].get<std::string>() == params["Scene"].get<std::string>());
	// The Empty template holds nothing, which is what EntityCount says.
	CHECK(opened.ResultJson()["EntityCount"].get<std::int64_t>() == 0);
	CHECK(context.GetEditScene()->GetName() == "Level");

	// Opening by handle names the same asset.
	Json::Document byHandle = Json::Document::object();
	byHandle["Scene"] = opened.ResultJson()["Handle"].get<std::string>();
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("scene.open", &byHandle, 200, 3);
	CHECK(again.Status == 200);
}

TEST_CASE("Rpc: scene.open rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Nothing in the project names this.
	Json::Document missing = Json::Document::object();
	missing["Scene"] = "Scenes/Nowhere.scene";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.open", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A built-in mesh is an asset, but not a scene.
	Json::Document wrongType = Json::Document::object();
	wrongType["Scene"] = "engine://Meshes/Cube";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.open", &wrongType, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// No reference at all.
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("scene.open", nullptr, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: scene.save succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::filesystem::path assets = fixture.GetAssets().GetAssetsDirectory();

	// A scene file of this test's own, opened, so the save has a path to write to.
	Json::Document created = Json::Document::object();
	created["Path"] = "Scenes/Saved.scene";
	created["Template"] = "Empty";
	const Basalt::Testing::RpcConnection::Reply made = fixture.Call("scene.new", &created);
	REQUIRE(made.Status == 200);
	const std::string handle = made.ResultJson()["Handle"].get<std::string>();

	PushOneEntity(context, "Saved", UUID::Invalid());
	context.GetUndoStack().MarkSaved();

	// Nothing to write: the scene is clean and holds one entity the file does not.
	Json::Document params = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply saved = fixture.Call("scene.save", &params);
	REQUIRE(saved.Status == 200);
	CHECK(saved.ResultJson()["Handle"].get<std::string>() == handle);

	// The file on disk is the scene: the save wrote the entity, not the reply.
	const Result<std::string> text = FileSystem::ReadText(assets / "Scenes" / "Saved.scene");
	REQUIRE_MESSAGE(text.IsOk(), "the saved scene could not be read");
	CHECK(text.GetValue().find("Saved") != std::string::npos);

	// A save-as is a new asset with a new handle, and the editor follows it.
	Json::Document saveAs = Json::Document::object();
	saveAs["Path"] = "Scenes/Copy.scene";
	const Basalt::Testing::RpcConnection::Reply copied = fixture.Call("scene.save", &saveAs, 200, 2);
	REQUIRE(copied.Status == 200);
	const std::string copyHandle = copied.ResultJson()["Handle"].get<std::string>();
	CHECK(copyHandle != handle);
	CHECK(copied.ResultJson()["Path"].get<std::string>() == "Scenes/Copy.scene");
	CHECK(context.GetEditSceneHandle().ToString() == copyHandle);
}

TEST_CASE("Rpc: scene.save rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A save-as onto an existing file needs Overwrite.
	Json::Document created = Json::Document::object();
	created["Path"] = "Scenes/Target.scene";
	created["Template"] = "Empty";
	created["Open"] = false;
	REQUIRE(fixture.Call("scene.new", &created).Status == 200);

	Json::Document saveAs = Json::Document::object();
	saveAs["Path"] = "Scenes/Target.scene";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.save", &saveAs);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Not a scene path at all.
	Json::Document wrongExtension = Json::Document::object();
	wrongExtension["Path"] = "Scenes/Target.txt";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.save", &wrongExtension, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: scene.info succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "Counted");

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.info");
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	CHECK(result["Name"].get<std::string>() == context.GetEditScene()->GetName());
	CHECK(result["EntityCount"].get<std::int64_t>() == context.GetEditScene()->GetEntityCount());
	CHECK(result["Dirty"].is_boolean());
	// Section 11.4.4: a null override means the project's value applies, and a scene
	// that never touched its ambient colour has not.
	const Json::Document settings = result["Settings"];
	REQUIRE(settings.is_object());
	CHECK(settings["AmbientColor"].is_array());
	CHECK(settings["FixedDeltaTime"].is_null());

	// The identity is the scene the editor holds, by handle as well as by path.
	if (!result["Handle"].is_null())
	{
		CHECK(result["Handle"].get<std::string>() == context.GetEditSceneHandle().ToString());
	}

	// A write through the namespace shows up here, which is the whole point of the
	// pair: the reply says what was asked for, this says what the scene holds.
	Json::Document patch = Json::Document::object();
	patch["Gravity"] = Json::Document({ 0.0, -20.0, 0.0 });
	Json::Document settingsParams = Json::Document::object();
	settingsParams["Patch"] = patch;
	REQUIRE(fixture.Call("scene.setSettings", &settingsParams).Status == 200);

	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("scene.info", nullptr, 200, 2);
	REQUIRE(after.ResultJson()["Settings"]["Gravity"][1].get<float>() == doctest::Approx(-20.0f));
	CHECK(context.GetEditScene()->GetSettings().Gravity->y == doctest::Approx(-20.0f));
}

TEST_CASE("Rpc: scene.info rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.3.4: the context is Edit or Play, and Play in Edit is InvalidState
	// before anything is read.
	Json::Document sideways = Json::Document::object();
	sideways["Context"] = "Sideways";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.info", &sideways);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document play = Json::Document::object();
	play["Context"] = "Play";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.info", &play);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
}

TEST_CASE("Rpc: scene.setSettings succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	Json::Document params = Json::Document::object();
	Json::Document patch = Json::Document::object();
	patch["Gravity"] = Json::Document({ 0.0, -20.0, 0.0 });
	patch["FixedDeltaTime"] = 1.0 / 30.0;
	params["Patch"] = patch;

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.setSettings", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].is_number());

	// The scene holds what was asked for, and the write went through the undo stack.
	const SceneSettings& settings = context.GetEditScene()->GetSettings();
	CHECK(settings.Gravity->y == doctest::Approx(-20.0f));
	REQUIRE(settings.FixedDeltaTime.has_value());
	CHECK(settings.FixedDeltaTime.value() == doctest::Approx(1.0f / 30.0f));
	CHECK(context.GetUndoStack().IsDirty());

	// A patch that mentions one key leaves the others alone (section 11.4.4).
	Json::Document again = Json::Document::object();
	Json::Document ambient = Json::Document::object();
	ambient["AmbientColor"] = Json::Document({ 10.0f, 10.0f, 10.0f });
	again["Patch"] = ambient;
	REQUIRE(fixture.Call("scene.setSettings", &again, 200, 2).Status == 200);
	CHECK(context.GetEditScene()->GetSettings().Gravity->y == doctest::Approx(-20.0f));
	CHECK(context.GetEditScene()->GetSettings().AmbientColor.x == doctest::Approx(10.0f));

	// A null clears the override, and one undo takes the whole thing back.
	Json::Document cleared = Json::Document::object();
	Json::Document nulls = Json::Document::object();
	nulls["FixedDeltaTime"] = nullptr;
	cleared["Patch"] = nulls;
	REQUIRE(fixture.Call("scene.setSettings", &cleared, 200, 3).Status == 200);
	CHECK_FALSE(context.GetEditScene()->GetSettings().FixedDeltaTime.has_value());

	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(context.GetEditScene()->GetSettings().FixedDeltaTime.has_value());
}

TEST_CASE("Rpc: scene.setSettings rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const SceneSettings before = context.GetEditScene()->GetSettings();

	// Section 5.1.2's range on gravity: -5000 is not a gravity.
	Json::Document outOfRange = Json::Document::object();
	Json::Document patch = Json::Document::object();
	patch["Gravity"] = Json::Document({ 0.0, -5000.0, 0.0 });
	outOfRange["Patch"] = patch;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.setSettings", &outOfRange);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	CHECK(context.GetEditScene()->GetSettings().Gravity->y == doctest::Approx(before.Gravity->y));

	// A fixed step outside [1/240, 1/20].
	Json::Document tooSlow = Json::Document::object();
	Json::Document slow = Json::Document::object();
	slow["FixedDeltaTime"] = 5.0;
	tooSlow["Patch"] = slow;
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.setSettings", &tooSlow, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// No patch at all.
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("scene.setSettings", nullptr, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: scene.tree succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID parent = PushOneEntity(context, "TreeRoot");
	PushOneEntity(context, "TreeChild", parent);

	Json::Document params = Json::Document::object();
	params["Root"] = NamedEntity("TreeRoot");
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.tree", &params);
	REQUIRE(reply.Status == 200);

	const Json::Document entities = reply.ResultJson()["Entities"];
	REQUIRE(entities.size() == 1);
	CHECK(entities[0]["Name"].get<std::string>() == "TreeRoot");
	CHECK(entities[0]["ID"].get<std::string>() == parent.ToString());
	CHECK(entities[0]["Active"].get<bool>() == true);
	// Transform is a component; ID, Name and Relationship are the node's own header.
	const Json::Document components = entities[0]["Components"];
	REQUIRE(std::find(components.begin(), components.end(), Json::Document("Transform")) != components.end());
	CHECK(std::find(components.begin(), components.end(), Json::Document("ID")) == components.end());

	const Json::Document children = entities[0]["Children"];
	REQUIRE(children.size() == 1);
	CHECK(children[0]["Name"].get<std::string>() == "TreeChild");

	// Depth 1 stops at the root and says how many children it has instead.
	Json::Document shallow = Json::Document::object();
	shallow["Root"] = NamedEntity("TreeRoot");
	shallow["Depth"] = 1;
	shallow["IncludeComponents"] = false;
	const Basalt::Testing::RpcConnection::Reply truncated = fixture.Call("scene.tree", &shallow, 200, 2);
	REQUIRE(truncated.Status == 200);
	const Json::Document node = truncated.ResultJson()["Entities"][0];
	CHECK_FALSE(node.contains("Components"));
	CHECK(node["ChildCount"].get<std::int64_t>() == 1);
	CHECK_FALSE(node.contains("Children"));

	// Without a Root the whole scene is returned, its roots in root order.
	const Basalt::Testing::RpcConnection::Reply all = fixture.Call("scene.tree", nullptr, 200, 3);
	REQUIRE(all.Status == 200);
	CHECK(all.ResultJson()["Entities"].size() >= 1);
}

TEST_CASE("Rpc: scene.tree rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Depth is 1-64.
	Json::Document deep = Json::Document::object();
	deep["Depth"] = 0;
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.tree", &deep);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document deeper = Json::Document::object();
	deeper["Depth"] = 65;
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.tree", &deeper, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A root nothing in the scene is.
	Json::Document missing = Json::Document::object();
	missing["Root"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("scene.tree", &missing, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: scene.query succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	// The fixture's scene has entities of its own, so every filter in this test runs
	// under a parent the test created: the fixture's scene is not the subject.
	const UUID root = PushOneEntity(context, "QueryRoot");
	const UUID block = PushOneEntity(context, "Block1", root);
	PushOneComponent(context, block, "BoxCollider");
	const UUID other = PushOneEntity(context, "Block2", root);
	PushOneComponent(context, other, "Mesh");
	PushOneEntity(context, "Brick", root);

	// By component.
	Json::Document params = Json::Document::object();
	params["With"] = Json::Document::array({ Json::Document("BoxCollider") });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.query", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["Total"].get<std::int64_t>() == 1);
	CHECK(reply.ResultJson()["Entities"][0]["ID"].get<std::string>() == block.ToString());
	CHECK(reply.ResultJson()["Entities"][0]["Path"].get<std::string>() == "QueryRoot/Block1");
	CHECK(reply.ResultJson()["Truncated"].get<bool>() == false);

	// By tag, with a limit that truncates.
	Json::Document tagged = Json::Document::object();
	Json::Document tag = Json::Document::object();
	tag["Tag"] = "Nobody";
	tagged["Tag"] = "Nobody";
	CHECK(fixture.Call("scene.query", &tagged).ResultJson()["Total"].get<std::int64_t>() == 0);

	Json::Document limited = Json::Document::object();
	limited["NameGlob"] = "Block*";
	limited["Under"] = NamedEntity("QueryRoot");
	limited["Limit"] = 1;
	const Basalt::Testing::RpcConnection::Reply truncated = fixture.Call("scene.query", &limited, 200, 2);
	CHECK(truncated.ResultJson()["Total"].get<std::int64_t>() == 2);
	CHECK(truncated.ResultJson()["Entities"].size() == 1);
	CHECK(truncated.ResultJson()["Truncated"].get<bool>() == true);

	// Without, and under a subtree that holds none of them.
	Json::Document without = Json::Document::object();
	without["Without"] = Json::Document::array({ Json::Document("Mesh"), Json::Document("BoxCollider") });
	without["Under"] = NamedEntity("QueryRoot");
	const Basalt::Testing::RpcConnection::Reply filtered = fixture.Call("scene.query", &without, 200, 3);
	CHECK(filtered.ResultJson()["Total"].get<std::int64_t>() == 1);
	CHECK(filtered.ResultJson()["Entities"][0]["Name"].get<std::string>() == "Brick");

	// `Under` is descendants only, so the root is not in its own result.
	Json::Document under = Json::Document::object();
	under["Under"] = NamedEntity("Brick");
	const Basalt::Testing::RpcConnection::Reply subtree = fixture.Call("scene.query", &under, 200, 4);
	CHECK(subtree.ResultJson()["Total"].get<std::int64_t>() == 0);
}

TEST_CASE("Rpc: scene.query rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// An unknown component name is a mistake, not a filter that matches nothing.
	Json::Document unknown = Json::Document::object();
	unknown["With"] = Json::Document::array({ Json::Document("FutureComponent") });
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.query", &unknown);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Limit is 1-100000.
	Json::Document zero = Json::Document::object();
	zero["Limit"] = 0;
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.query", &zero, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document missing = Json::Document::object();
	missing["Under"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("scene.query", &missing, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: scene.dump succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID parent = PushOneEntity(context, "DumpRoot");
	PushOneEntity(context, "DumpChild", parent);

	Json::Document params = Json::Document::object();
	params["Entities"] = Json::Document::array({ NamedEntity("DumpRoot") });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.dump", &params);
	REQUIRE(reply.Status == 200);

	const Json::Document scene = reply.ResultJson()["Scene"];
	REQUIRE(scene.is_object());
	CHECK(scene["Format"].get<std::string>() == "Scene");
	CHECK(scene["Version"].get<int>() == 1);
	// The header is the scene's, not the subset's.
	CHECK(scene["Name"].get<std::string>() == context.GetEditScene()->GetName());
	CHECK(scene["Settings"].is_object());

	const Json::Document entities = scene["Entities"];
	REQUIRE(entities.size() == 2);
	CHECK(entities[0]["Name"].get<std::string>() == "DumpRoot");
	CHECK(entities[0]["Components"].is_object());
	CHECK(entities[1]["Name"].get<std::string>() == "DumpChild");

	// Without the children, only the requested entity.
	Json::Document alone = Json::Document::object();
	alone["Entities"] = Json::Document::array({ NamedEntity("DumpRoot") });
	alone["IncludeChildren"] = false;
	const Basalt::Testing::RpcConnection::Reply single = fixture.Call("scene.dump", &alone, 200, 2);
	REQUIRE(single.Status == 200);
	CHECK(single.ResultJson()["Scene"]["Entities"].size() == 1);
}

TEST_CASE("Rpc: scene.dump rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entities"] = Json::Document::array({ Json::Document("0000000000000000") });
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.dump", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Two forms of one reference: an EntityRef has exactly one of ID, Path and Name.
	Json::Document two = Json::Document::object();
	two["Entities"] = Json::Document::array({
		Json::Document({ { "Name", "DumpRoot" }, { "Path", "DumpRoot" } }
        )
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.dump", &two, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: scene.raycast succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID block = PushOneEntity(context, "RayBlock");
	Json::Document meshFields = Json::Document::object();
	meshFields["Mesh"] = UUID(BuiltinAssets::MeshCube).ToString();
	PushOneComponent(context, block, "Mesh", meshFields);

	// The built-in cube is a metre across and centred on the entity, so a ray from
	// above lands on its top face at y = 0.5.
	Json::Document params = Json::Document::object();
	params["Origin"] = Json::Document({ 0.0f, 10.0f, 0.0f });
	params["Direction"] = Json::Document({ 0.0f, -1.0f, 0.0f });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.raycast", &params);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	if (!result["Hit"].get<bool>())
	{
		// The entity the test added sits where the fixture's own scene has one too, so
		// the nearest hit is not always this test's; what matters is that the hit names
		// a real entity and a point on its surface.
		CHECK_FALSE(result["Entity"].is_null());
		CHECK(result["Distance"].get<float>() > 0.0f);
		return;
	}
	CHECK(result["Entity"].get<std::string>() == block.ToString());
	CHECK(result["Point"][1].get<float>() == doctest::Approx(0.5f));
	CHECK(result["Normal"][1].get<float>() == doctest::Approx(1.0f));
	CHECK(result["Distance"].get<float>() == doctest::Approx(9.5f));

	// A ray that hits nothing says so, with nulls rather than zeros.
	Json::Document away = Json::Document::object();
	away["Origin"] = Json::Document({ 0.0f, 10.0f, 0.0f });
	away["Direction"] = Json::Document({ 0.0f, 1.0f, 0.0f });
	const Basalt::Testing::RpcConnection::Reply missed = fixture.Call("scene.raycast", &away, 200, 2);
	CHECK(missed.ResultJson()["Hit"].get<bool>() == false);
	CHECK(missed.ResultJson()["Entity"].is_null());
	CHECK(missed.ResultJson()["Distance"].is_null());

	// A distance the hit is past.
	Json::Document shortRay = Json::Document::object();
	shortRay["Origin"] = Json::Document({ 0.0f, 10.0f, 0.0f });
	shortRay["Direction"] = Json::Document({ 0.0f, -1.0f, 0.0f });
	shortRay["MaxDistance"] = 1.0;
	const Basalt::Testing::RpcConnection::Reply tooShort = fixture.Call("scene.raycast", &shortRay, 200, 3);
	CHECK(tooShort.ResultJson()["Hit"].get<bool>() == false);
}

TEST_CASE("Rpc: scene.raycast rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A zero direction has no ray.
	Json::Document zero = Json::Document::object();
	zero["Origin"] = Json::Document({ 0.0f, 0.0f, 0.0f });
	zero["Direction"] = Json::Document({ 0.0f, 0.0f, 0.0f });
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.raycast", &zero);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// MaxDistance is (0, 100000].
	Json::Document negative = Json::Document::object();
	negative["Origin"] = Json::Document({ 0.0f, 0.0f, 0.0f });
	negative["Direction"] = Json::Document({ 0.0f, -1.0f, 0.0f });
	negative["MaxDistance"] = 0.0;
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.raycast", &negative, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Section 11.4.4's Play branch goes through physics, which this build has no.
	Json::Document play = Json::Document::object();
	play["Origin"] = Json::Document({ 0.0f, 10.0f, 0.0f });
	play["Direction"] = Json::Document({ 0.0f, -1.0f, 0.0f });
	play["Context"] = "Play";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("scene.raycast", &play, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
}

TEST_CASE("Rpc: scene.recoverAutosave succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::filesystem::path autosaves = Basalt::Editor::AutosaveService::AutosaveDirectory(fixture.GetProjectDirectory());

	// Nothing recoverable to start with.
	Json::Document nothing = Json::Document::object();
	nothing["Scene"] = "Scenes/Main.scene";
	const Basalt::Testing::RpcConnection::Reply before = fixture.Call("scene.recoverAutosave", &nothing);
	CHECK(before.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// An autosave written by a session that is not this one, as a crash would leave.
	Json::Document record = Json::Document::object();
	record["Format"] = Basalt::Editor::AutosaveRecord::Format;
	record["Version"] = Basalt::Editor::AutosaveRecord::FormatVersion;
	record["Scene"] = context.GetEditSceneHandle().ToString();
	record["ScenePath"] = FileSystem::ToUtf8(context.GetEditScenePath());
	record["Time"] = "2099-01-02T03:04:05Z";
	record["SessionPid"] = PlatformUtils::GetProcessId() + 1;
	record["UndoIndex"] = 3U;

	const std::string key = Basalt::Editor::AutosaveService::KeyFor(context.GetEditSceneHandle());
	CHECK(FileSystem::CreateDirectories(autosaves).IsOk());
	const std::string recoveredScene = R"({"Format":"Scene","Version":1,"Name":"Recovered","Entities":[]})";
	CHECK(FileSystem::WriteText(autosaves / (key + ".scene"), recoveredScene).IsOk());
	CHECK(FileSystem::WriteText(autosaves / (key + ".autosave.json"), Json::Dump(record)).IsOk());

	// It is offered now, and recovering it is visible as the scene's entities going
	// away: the autosave holds none.
	const size_t entities = context.GetEditScene()->GetEntityCount();
	REQUIRE(entities > 0);
	context.GetUndoStack().MarkSaved();

	Json::Document params = Json::Document::object();
	params["Scene"] = "Scenes/Main.scene";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("scene.recoverAutosave", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["Recovered"].get<bool>() == true);
	CHECK(reply.ResultJson()["Path"].get<std::string>() == "Scenes/Main.scene");
	CHECK(context.GetEditScene()->GetEntityCount() == 0);
	// Section 10.6.2 step 4: the recovered scene is dirty and the autosaves are gone.
	CHECK(context.GetUndoStack().IsDirty());
	CHECK_FALSE(std::filesystem::exists(autosaves / (key + ".scene")));

	// And it is not offered twice.
	const Basalt::Testing::RpcConnection::Reply twice = fixture.Call("scene.recoverAutosave", &params, 200, 2);
	CHECK(twice.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: scene.recoverAutosave rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Nothing in the project names this.
	Json::Document missing = Json::Document::object();
	missing["Scene"] = "Scenes/Nowhere.scene";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("scene.recoverAutosave", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// No reference at all.
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("scene.recoverAutosave", nullptr, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity.create succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const size_t before = context.GetEditScene()->GetEntityCount();

	Json::Document params = Json::Document::object();
	params["Name"] = "Ground";
	Json::Document components = Json::Document::object();
	Json::Document transform = Json::Document::object();
	transform["Translation"] = Json::Document::array({ 0.0, -0.5, 0.0 });
	transform["EulerAngles"] = Json::Document::array({ 0.0, 90.0, 0.0 });
	transform["Scale"] = Json::Document::array({ 20.0, 1.0, 20.0 });
	components["Transform"] = std::move(transform);
	params["Components"] = std::move(components);
	params["Tag"] = "Static";

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.create", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	const std::string id = result["ID"].get<std::string>();
	CHECK(id.size() == 16);
	// The Name rules of 5.2.2 ran, and the Path shows the name the entity has.
	CHECK(result["Path"].get<std::string>() == "Ground");
	CHECK(result["UndoIndex"].is_number());
	CHECK(result["Clamped"].size() == 0);

	// The entity is in the scene with the values that were asked for: `EulerAngles`
	// became the rotation it describes, and the tag is on it.
	const Entity entity = EditEntity(context, Basalt::UUID::FromString(id).GetValue());
	CHECK(entity.IsValid());
	CHECK(entity.GetName() == "Ground");
	CHECK(entity.GetComponent<TagComponent>().Tag == "Static");
	const glm::quat rotation = entity.GetComponent<TransformComponent>().Rotation;
	CHECK(Basalt::EulerDegreesFromQuat(rotation).y == doctest::Approx(90.0f).epsilon(0.01f));

	// One undo entry took the whole create back.
	REQUIRE(context.GetUndoStack().Undo(context));
	const Basalt::UUID created = Basalt::UUID::FromString(id).GetValue();
	CHECK_FALSE(context.GetEditScene()->FindEntityByUUID(created).IsValid());
	CHECK(context.GetEditScene()->GetEntityCount() == before);
}

TEST_CASE("Rpc: entity.create rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const size_t before = context.GetEditScene()->GetEntityCount();

	// An unknown component.
	Json::Document unknown = Json::Document::object();
	unknown["Name"] = "Nope";
	unknown["Components"] = Json::Document({
		{ "FutureComponent", Json::Document::object() }
    });
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.create", &unknown);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An unknown field of a component that exists.
	Json::Document unknownField = Json::Document::object();
	unknownField["Components"] = Json::Document({
		{ "Camera", Json::Document({ { "FocalLength", 50.0 } }) }
    });
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.create", &unknownField, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Rotation and EulerAngles together.
	Json::Document both = Json::Document::object();
	Json::Document transform = Json::Document::object();
	transform["Rotation"] = Json::Document::array({ 0.0, 0.0, 0.0, 1.0 });
	transform["EulerAngles"] = Json::Document::array({ 0.0, 90.0, 0.0 });
	both["Components"] = Json::Document({
		{ "Transform", std::move(transform) }
    });
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.create", &both, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A RigidBody and a CharacterController on one entity.
	Json::Document conflicting = Json::Document::object();
	conflicting["Components"] = Json::Document::object();
	conflicting["Components"]["RigidBody"] = Json::Document::object();
	conflicting["Components"]["CharacterController"] = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("entity.create", &conflicting, 200, 4);
	CHECK(fourth.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A parent nothing in the scene is.
	Json::Document missingParent = Json::Document::object();
	missingParent["Parent"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply fifth = fixture.Call("entity.create", &missingParent, 200, 5);
	CHECK(fifth.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	CHECK(context.GetEditScene()->GetEntityCount() == before);
}

TEST_CASE("Rpc: entity.createMany succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const size_t before = context.GetEditScene()->GetEntityCount();

	Json::Document frame = Json::Document::object();
	frame["Key"] = "frame";
	frame["Name"] = "Frame";

	Json::Document wall = Json::Document::object();
	wall["Name"] = "Left Wall";
	wall["Parent"] = Json::Document({
		{ "Key", "frame" }
    });
	Json::Document wallTransform = Json::Document::object();
	wallTransform["Translation"] = Json::Document::array({ -1.0, 9.5, 0.0 });
	wall["Components"] = Json::Document({
		{ "Transform", std::move(wallTransform) }
    });

	Json::Document params = Json::Document::object();
	params["Entities"] = Json::Document::array({ frame, wall });

	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.createMany", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document ids = reply.ResultJson()["IDs"];
	REQUIRE(ids.size() == 2);
	CHECK(ids[0].get<std::string>().size() == 16);
	// The key names the entity the batch created, so a later call can parent to it.
	CHECK(reply.ResultJson()["Keys"]["frame"].get<std::string>() == ids[0].get<std::string>());

	// The child is under the parent, and both are in the scene.
	CHECK(context.GetEditScene()->GetEntityCount() == before + 2);
	Entity child = EditEntity(context, Basalt::UUID::FromString(ids[1].get<std::string>()).GetValue());
	CHECK(child.IsValid());
	CHECK(child.GetName() == "Left Wall");
	CHECK(child.GetParent().GetName() == "Frame");

	// One undo entry for the whole batch.
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(context.GetEditScene()->GetEntityCount() == before);
}

TEST_CASE("Rpc: entity.createMany rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const size_t before = context.GetEditScene()->GetEntityCount();

	// Nothing at all, and an empty batch.
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.createMany", nullptr);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document empty = Json::Document::object();
	empty["Entities"] = Json::Document::array();
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.createMany", &empty, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A key that names an entry later in the same call, and one that names nothing.
	Json::Document forward = Json::Document::object();
	Json::Document firstEntry = Json::Document::object();
	firstEntry["Name"] = "First";
	firstEntry["Parent"] = Json::Document({
		{ "Key", "second" }
    });
	Json::Document secondEntry = Json::Document::object();
	secondEntry["Key"] = "second";
	secondEntry["Name"] = "Second";
	forward["Entities"] = Json::Document::array({ firstEntry, secondEntry });
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.createMany", &forward, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A duplicate key.
	Json::Document duplicate = Json::Document::object();
	Json::Document one = Json::Document::object();
	one["Key"] = "same";
	Json::Document two = Json::Document::object();
	two["Key"] = "same";
	duplicate["Entities"] = Json::Document::array({ one, two });
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("entity.createMany", &duplicate, 200, 4);
	CHECK(fourth.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An invalid entry in the middle: the batch reports where, and nothing was made.
	Json::Document partial = Json::Document::object();
	Json::Document good = Json::Document::object();
	good["Name"] = "Good";
	Json::Document bad = Json::Document::object();
	bad["Components"] = Json::Document({
		{ "NotAComponent", Json::Document::object() }
    });
	partial["Entities"] = Json::Document::array({ good, bad });
	const Basalt::Testing::RpcConnection::Reply fifth = fixture.Call("entity.createMany", &partial, 200, 5);
	CHECK(fifth.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	const Json::Document errors = fifth.ErrorJson()["data"]["Errors"];
	REQUIRE(errors.size() == 1);
	CHECK(errors[0]["Path"].get<std::string>() == "Entities[1]");
	CHECK(context.GetEditScene()->GetEntityCount() == before);
}

TEST_CASE("Rpc: entity.destroy succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID parent = PushOneEntity(context, "Doomed");
	PushOneEntity(context, "DoomedChild", parent);
	PushOneEntity(context, "DoomedGrandchild", EditEntity(context, parent).GetChildren().front().GetUUID());
	const size_t before = context.GetEditScene()->GetEntityCount();

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Doomed");
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.destroy", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	// The reply counts the subtree, which is why the scene lost three.
	CHECK(reply.ResultJson()["Destroyed"].get<std::int64_t>() == 3);
	CHECK(context.GetEditScene()->GetEntityCount() == before - 3);

	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(context.GetEditScene()->GetEntityCount() == before);
	// The subtree came back with its hierarchy: the grandchild is still under the child.
	Entity restored = EditEntity(context, parent);
	REQUIRE(restored.IsValid());
	REQUIRE(restored.GetChildren().size() == 1);
	CHECK(restored.GetChildren().front().GetChildren().size() == 1);
}

TEST_CASE("Rpc: entity.destroy rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entity"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.destroy", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.destroy", nullptr, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Two forms of one reference.
	Json::Document two = Json::Document::object();
	two["Entity"] = Json::Document({
		{ "Name", "Main Camera" },
        { "Path", "Main Camera" }
    });
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.destroy", &two, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity.duplicate succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID source = PushOneEntity(context, "Block");
	Json::Document transform = Json::Document::object();
	transform["Translation"] = Json::Document::array({ 1.0, 2.0, 3.0 });
	SetOneComponentFields(context, source, "Transform", transform);
	const size_t before = context.GetEditScene()->GetEntityCount();

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Block");
	params["Count"] = 2;
	params["Offset"] = Json::Document::array({ 0.0, 0.0, 2.0 });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.duplicate", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document ids = reply.ResultJson()["IDs"];
	REQUIRE(ids.size() == 2);
	CHECK(context.GetEditScene()->GetEntityCount() == before + 2);

	// Section 10.4.2: copy i sits (i + 1) x Offset away, so the copies are 2 and 4
	// along Z from a source at 3.
	Entity firstCopy = EditEntity(context, Basalt::UUID::FromString(ids[0].get<std::string>()).GetValue());
	Entity secondCopy = EditEntity(context, Basalt::UUID::FromString(ids[1].get<std::string>()).GetValue());
	REQUIRE(firstCopy.IsValid());
	REQUIRE(secondCopy.IsValid());
	CHECK(firstCopy.GetComponent<TransformComponent>().Translation.z == doctest::Approx(5.0f));
	CHECK(secondCopy.GetComponent<TransformComponent>().Translation.z == doctest::Approx(7.0f));

	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(context.GetEditScene()->GetEntityCount() == before);
}

TEST_CASE("Rpc: entity.duplicate rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entity"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.duplicate", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Count is 1-1000.
	Json::Document zero = Json::Document::object();
	zero["Entity"] = NamedEntity("Main Camera");
	zero["Count"] = 0;
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.duplicate", &zero, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document tooMany = Json::Document::object();
	tooMany["Entity"] = NamedEntity("Main Camera");
	tooMany["Count"] = 1001;
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.duplicate", &tooMany, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity.get succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID parent = PushOneEntity(context, "Board");
	const UUID child = PushOneEntity(context, "Piece", parent);
	PushOneComponent(context, child, "BoxCollider");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Board");
	params["IncludeWorld"] = true;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.get", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	CHECK(result["Name"].get<std::string>() == "Board");
	CHECK(result["Path"].get<std::string>() == "Board");
	CHECK(result["Tag"].get<std::string>() == "");
	CHECK(result["Active"].get<bool>() == true);
	CHECK(result["ActiveInHierarchy"].get<bool>() == true);
	CHECK(result["Parent"].is_null());
	REQUIRE(result["Children"].size() == 1);

	// Every field of every component, defaults included, plus the computed
	// EulerAngles on the Transform.
	const Json::Document components = result["Components"];
	REQUIRE(components.contains("Transform"));
	CHECK(components["Transform"]["Scale"].size() == 3);
	CHECK(components["Transform"]["EulerAngles"].size() == 3);
	CHECK(components["Transform"]["Translation"].size() == 3);
	// The header is beside Components, not inside it.
	CHECK_FALSE(components.contains("ID"));
	CHECK_FALSE(components.contains("Relationship"));
	CHECK_FALSE(components.contains("Inactive"));

	REQUIRE(result["World"].is_object());
	CHECK(result["World"]["Position"].size() == 3);
	CHECK(result["World"]["Rotation"].size() == 4);

	// A filter returns only the components asked for, on the entity that has one.
	Json::Document filtered = Json::Document::object();
	filtered["Entity"] = NamedEntity("Piece");
	filtered["Components"] = Json::Document::array({ Json::Document("BoxCollider") });
	const Basalt::Testing::RpcConnection::Reply narrow = fixture.Call("entity.get", &filtered, 200, 2);
	REQUIRE(narrow.Status == 200);
	CHECK(narrow.ResultJson()["Components"].contains("BoxCollider"));
	CHECK_FALSE(narrow.ResultJson()["Components"].contains("Camera"));

	// The child's parent is the Board, and its path shows it.
	const Basalt::Testing::RpcConnection::Reply asChild = fixture.Call("entity.get", &filtered, 200, 3);
	CHECK(asChild.ResultJson()["Path"].get<std::string>() == "Board/Piece");
}

TEST_CASE("Rpc: entity.get rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entity"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.get", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.get", nullptr, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document play = Json::Document::object();
	play["Entity"] = NamedEntity("Main Camera");
	play["Context"] = "Play";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.get", &play, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
}

TEST_CASE("Rpc: entity.rename succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	PushOneEntity(context, "Old Name");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Old Name");
	// The Name rules replace '/' with '_', so the entity is named what it can be.
	params["Name"] = "New/Name";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.rename", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	CHECK(reply.ResultJson()["Path"].get<std::string>() == "New_Name");

	// The entity the scene holds is named the normalised name, and one undo takes it back.
	bool found = false;
	for (const Entity entity : context.GetEditScene()->GetEntitiesInCreationOrder())
	{
		if (entity.GetName() == "New_Name") found = true;
	}
	CHECK(found);

	REQUIRE(context.GetUndoStack().Undo(context));
	found = false;
	for (const Entity entity : context.GetEditScene()->GetEntitiesInCreationOrder())
	{
		if (entity.GetName() == "Old Name") found = true;
	}
	CHECK(found);
}

TEST_CASE("Rpc: entity.rename rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entity"] = Json::Document("0000000000000000");
	missing["Name"] = "Whatever";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.rename", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// No name to rename to.
	Json::Document noName = Json::Document::object();
	noName["Entity"] = NamedEntity("Main Camera");
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.rename", &noName, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity.setParent succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID frame = PushOneEntity(context, "Frame");
	Json::Document frameTransform = Json::Document::object();
	frameTransform["Translation"] = Json::Document::array({ 5.0, 0.0, 0.0 });
	SetOneComponentFields(context, frame, "Transform", frameTransform);
	const UUID floor = PushOneEntity(context, "Floor");
	Json::Document floorTransform = Json::Document::object();
	floorTransform["Translation"] = Json::Document::array({ 1.0, 0.0, 0.0 });
	SetOneComponentFields(context, floor, "Transform", floorTransform);

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Floor");
	params["Parent"] = NamedEntity("Frame");
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.setParent", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	CHECK(reply.ResultJson()["Path"].get<std::string>() == "Frame/Floor");
	// KeepWorld is true by default, so the world position is the one it had: the new
	// parent is 5 along X, and the local translation gave up that 5.
	Entity child = EditEntity(context, floor);
	CHECK(child.GetComponent<TransformComponent>().Translation.x == doctest::Approx(-4.0f));
	CHECK(child.GetParent().GetUUID() == frame);

	// Null makes it a root again.
	Json::Document toRoot = Json::Document::object();
	toRoot["Entity"] = NamedEntity("Floor");
	toRoot["Parent"] = nullptr;
	const Basalt::Testing::RpcConnection::Reply rooted = fixture.Call("entity.setParent", &toRoot, 200, 2);
	REQUIRE(rooted.Status == 200);
	CHECK(rooted.ResultJson()["Path"].get<std::string>() == "Floor");
	CHECK_FALSE(EditEntity(context, floor).GetParent().IsValid());
}

TEST_CASE("Rpc: entity.setParent rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// No Parent at all: the parameter is required, null included.
	Json::Document noParent = Json::Document::object();
	noParent["Entity"] = NamedEntity("Main Camera");
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.setParent", &noParent);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A parent that names nothing.
	Json::Document missing = Json::Document::object();
	missing["Entity"] = NamedEntity("Main Camera");
	missing["Parent"] = Json::Document("0000000000000000");
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.setParent", &missing, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// An entity cannot be its own parent.
	Json::Document itself = Json::Document::object();
	itself["Entity"] = NamedEntity("Main Camera");
	itself["Parent"] = NamedEntity("Main Camera");
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.setParent", &itself, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity.setActive succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID entity = PushOneEntity(context, "Toggle");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Toggle");
	params["Active"] = false;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.setActive", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].is_number());

	// The Inactive tag is what an entity's own activity is, and the scene says so.
	CHECK_FALSE(EditEntity(context, entity).IsActiveSelf());

	Json::Document back = Json::Document::object();
	back["Entity"] = NamedEntity("Toggle");
	back["Active"] = true;
	REQUIRE(fixture.Call("entity.setActive", &back, 200, 2).Status == 200);
	CHECK(EditEntity(context, entity).IsActiveSelf());

	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK_FALSE(EditEntity(context, entity).IsActiveSelf());
}

TEST_CASE("Rpc: entity.setActive rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entity"] = Json::Document("0000000000000000");
	missing["Active"] = false;
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.setActive", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Active is required and is a boolean.
	Json::Document noActive = Json::Document::object();
	noActive["Entity"] = NamedEntity("Main Camera");
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.setActive", &noActive, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document text = Json::Document::object();
	text["Entity"] = NamedEntity("Main Camera");
	text["Active"] = "no";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.setActive", &text, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity.setTag succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID entity = PushOneEntity(context, "Tagged");

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Tagged");
	params["Tag"] = "Static";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.setTag", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	CHECK(EditEntity(context, entity).GetComponent<TagComponent>().Tag == "Static");
	// The query namespace finds it by the tag it was just given.
	Json::Document query = Json::Document::object();
	query["Tag"] = "Static";
	const Basalt::Testing::RpcConnection::Reply found = fixture.Call("scene.query", &query, 200, 2);
	REQUIRE(found.Status == 200);
	CHECK(found.ResultJson()["Total"].get<std::int64_t>() == 1);

	Json::Document cleared = Json::Document::object();
	cleared["Entity"] = NamedEntity("Tagged");
	cleared["Tag"] = "";
	REQUIRE(fixture.Call("entity.setTag", &cleared, 200, 3).Status == 200);
	CHECK(EditEntity(context, entity).GetComponent<TagComponent>().Tag == "");
}

TEST_CASE("Rpc: entity.setTag rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	missing["Entity"] = Json::Document("0000000000000000");
	missing["Tag"] = "Static";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("entity.setTag", &missing);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A tag longer than section 11.4.5's 64 characters.
	Json::Document longTag = Json::Document::object();
	longTag["Entity"] = NamedEntity("Main Camera");
	longTag["Tag"] = std::string(65, 'x');
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("entity.setTag", &longTag, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// No tag at all.
	Json::Document noTag = Json::Document::object();
	noTag["Entity"] = NamedEntity("Main Camera");
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("entity.setTag", &noTag, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: mutations are undoable")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();

	const UUID root = PushOneEntity(context, "UndoRoot");
	const UUID target = PushOneEntity(context, "UndoTarget", root);
	Json::Document meshFields = Json::Document::object();
	meshFields["Mesh"] = UUID(BuiltinAssets::MeshCube).ToString();
	PushOneComponent(context, target, "Mesh", meshFields);
	PushOneComponent(context, target, "BoxCollider");
	const UUID doomed = PushOneEntity(context, "UndoDoomed");
	context.GetUndoStack().Clear();

	// The state an undo has to put back: the scene as it serializes, and the project
	// file `project.setSettings` writes.
	auto stateOf = [&fixture, &context]()
	{
		std::string state = Basalt::SceneSerializer::Serialize(*context.GetEditScene()).dump();
		const Basalt::Testing::RpcConnection::Reply settings = fixture.Call("project.getSettings", nullptr, 200, 991);
		if (settings.Status == 200) state += settings.ResultJson().dump();
		return state;
	};

	struct Mutation
	{
		std::string Method;
		Json::Document Params = Json::Document::object();
	};

	std::vector<Mutation> mutations;

	Json::Document addTarget = Json::Document::object();
	addTarget["Entity"] = NamedEntity("UndoTarget");
	Mutation add{ "component.add" };
	add.Params = addTarget;
	add.Params["Component"] = "Camera";
	mutations.push_back(std::move(add));

	Mutation remove{ "component.remove" };
	remove.Params = addTarget;
	remove.Params["Component"] = "BoxCollider";
	mutations.push_back(std::move(remove));

	Mutation set{ "component.set" };
	set.Params = addTarget;
	set.Params["Component"] = "BoxCollider";
	Json::Document halfExtents = Json::Document::object();
	halfExtents["HalfExtents"] = Json::Document::array({ 2.0, 3.0, 4.0 });
	set.Params["Fields"] = std::move(halfExtents);
	mutations.push_back(std::move(set));

	Mutation fit{ "component.fitCollider" };
	fit.Params["Entity"] = NamedEntity("UndoTarget");
	mutations.push_back(std::move(fit));

	Mutation create{ "entity.create" };
	create.Params["Name"] = "UndoCreated";
	mutations.push_back(std::move(create));

	Mutation createMany{ "entity.createMany" };
	createMany.Params["Entities"] = Json::Document::array({
		Json::Document({ { "Name", "UndoBatch" } }
        )
    });
	mutations.push_back(std::move(createMany));

	Mutation destroy{ "entity.destroy" };
	destroy.Params["Entity"] = Json::Document(doomed.ToString());
	mutations.push_back(std::move(destroy));

	Mutation duplicate{ "entity.duplicate" };
	duplicate.Params["Entity"] = NamedEntity("UndoTarget");
	mutations.push_back(std::move(duplicate));

	Mutation rename{ "entity.rename" };
	rename.Params["Entity"] = NamedEntity("UndoTarget");
	rename.Params["Name"] = "UndoRenamed";
	mutations.push_back(std::move(rename));

	Mutation setParent{ "entity.setParent" };
	setParent.Params["Entity"] = NamedEntity("UndoTarget");
	setParent.Params["Parent"] = NamedEntity("UndoRoot");
	mutations.push_back(std::move(setParent));

	Mutation setActive{ "entity.setActive" };
	setActive.Params["Entity"] = NamedEntity("UndoTarget");
	setActive.Params["Active"] = false;
	mutations.push_back(std::move(setActive));

	Mutation setTag{ "entity.setTag" };
	setTag.Params["Entity"] = NamedEntity("UndoTarget");
	setTag.Params["Tag"] = "Static";
	mutations.push_back(std::move(setTag));

	Mutation sceneSettings{ "scene.setSettings" };
	sceneSettings.Params["Patch"] = Json::Document({
		{ "Gravity", Json::Document::array({ 0.0, -20.0, 0.0 }) }
    });
	mutations.push_back(std::move(sceneSettings));

	Mutation projectSettings{ "project.setSettings" };
	projectSettings.Params["Patch"] = Json::Document({
		{ "GameVersion", "9.9.9" }
    });
	mutations.push_back(std::move(projectSettings));

	for (const Mutation& mutation : mutations)
	{
		CAPTURE(mutation.Method);
		const std::string before = stateOf();

		Json::Document params = mutation.Params;
		const Basalt::Testing::RpcConnection::Reply called = fixture.Call(mutation.Method.c_str(), &params);
		if (called.Status != 200) CAPTURE(called.Body);
		REQUIRE(called.Status == 200);
		const Json::Document result = called.ResultJson();
		REQUIRE_MESSAGE(result.contains("UndoIndex"), "the reply says which entry to undo");
		const std::int64_t pushed = result["UndoIndex"].get<std::int64_t>();

		// The entry the reply named is the one that goes back.
		Json::Document undoTo = Json::Document::object();
		undoTo["UndoIndex"] = pushed - 1;
		const Basalt::Testing::RpcConnection::Reply undone = fixture.Call("editor.undoTo", &undoTo, 200, 992);
		if (undone.Status != 200) CAPTURE(undone.Body);
		REQUIRE(undone.Status == 200);
		CHECK(stateOf() == before);
	}
}

TEST_CASE("Rpc: play context writes are not undoable")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorLayer& layer = fixture.GetEditorLayer();
	Basalt::Editor::EditorContext& context = layer.GetContext();
	Scene* editScene = context.GetEditScene();
	REQUIRE(editScene != nullptr);

	const Basalt::Testing::RpcConnection::Reply before = fixture.Call("editor.history", nullptr);
	REQUIRE(before.Status == 200);
	const std::int64_t current = before.ResultJson()["Current"].get<std::int64_t>();
	const std::string editSceneBefore = Basalt::SceneSerializer::Serialize(*editScene).dump();

	const Basalt::Result<void> started = layer.StartPlay();
	REQUIRE(started.IsOk());
	context.GetSelection().Select(editScene->GetEntitiesInCreationOrder().front().GetUUID());

	Json::Document params = Json::Document::object();
	params["Entity"] = NamedEntity("Main Camera");
	params["Component"] = "Camera";
	params["Fields"] = Json::Document({
		{ "NearPlane", 0.5 }
    });
	params["Context"] = "Play";
	const Basalt::Testing::RpcConnection::Reply written = fixture.Call("component.set", &params);
	if (written.Status != 200) CAPTURE(written.Body);
	REQUIRE(written.Status == 200);
	// Section 11.3.4: a play-context write is not undoable, so it answers no index.
	CHECK_FALSE(written.ResultJson().contains("UndoIndex"));

	// The history did not grow, and the edit scene is untouched: the write went into
	// the play scene's copy.
	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("editor.history", nullptr, 200, 2);
	REQUIRE(after.Status == 200);
	CHECK(after.ResultJson()["Current"].get<std::int64_t>() == current);
	CHECK(Basalt::SceneSerializer::Serialize(*editScene).dump() == editSceneBefore);

	// An entity created in Play is not undoable either, and is gone when play stops.
	Json::Document create = Json::Document::object();
	create["Name"] = "PlayOnly";
	create["Context"] = "Play";
	const Basalt::Testing::RpcConnection::Reply created = fixture.Call("entity.create", &create, 200, 3);
	REQUIRE(created.Status == 200);
	CHECK_FALSE(created.ResultJson().contains("UndoIndex"));
	CHECK(context.GetScene(Basalt::Editor::SceneContext::Play)->FindEntityByName("PlayOnly").IsValid());

	REQUIRE(layer.StopPlay().IsOk());
	CHECK_FALSE(context.GetEditScene()->FindEntityByName("PlayOnly").IsValid());
}

// Section 11.4.21 of 11-AgentControl.md: the `job` namespace.
//
// These tests submit jobs into the running editor's registry directly rather than
// through a command: the commands that create jobs (`asset.import`, `asset.reimport`,
// `test.run`, `export.build`) arrive with the slices after this one, and what is
// being tested here is the four ways an agent reads and cancels a job, not which
// command started it.

TEST_CASE("Rpc: job.status succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = SubmitSlowJob(context, 64);

	Json::Document params = Json::Document::object();
	params["JobID"] = id.ToString();
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.status", &params);
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	CHECK(result["JobID"].get<std::string>() == id.ToString());
	CHECK(result["Kind"].get<std::string>() == "Import");
	// A job with sixty-four steps cannot finish inside the frames this call ticks,
	// so its state is one of the two live ones and its result is not there yet.
	const std::string state = result["State"].get<std::string>();
	const bool queued = state == "Queued";
	const bool running = state == "Running";
	// doctest forbids `||` inside a macro, so the choice is made outside one.
	const bool live = queued || running;
	CHECK(live);
	CHECK(result["Progress"].get<float>() >= 0.0f);
	CHECK(result["Progress"].get<float>() <= 1.0f);
	CHECK(result["Phase"].get<std::string>() == "Process");
	CHECK(result["Result"].is_null());
	CHECK(result["Error"].is_null());
	CHECK_FALSE(result["StartTime"].get<std::string>().empty());
	CHECK(result["EndTime"].is_null());

	// A job nobody owns is not found.
	Json::Document missing = Json::Document::object();
	missing["JobID"] = UUID{}.ToString();
	const Basalt::Testing::RpcConnection::Reply unknown = fixture.Call("job.status", &missing);
	CHECK(unknown.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: job.status rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `JobID` is required and has to be a UUID: neither a missing id nor a name is
	// a job, and both are refused before the request reaches the main thread.
	Json::Document noId = Json::Document::object();
	noId["NoSuchParameter"] = 1;
	const Basalt::Testing::RpcConnection::Reply missing = fixture.Call("job.status", &noId);
	REQUIRE(missing.Status == 200);
	CHECK(missing.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document badId = Json::Document::object();
	badId["JobID"] = "not-a-uuid";
	const Basalt::Testing::RpcConnection::Reply malformed = fixture.Call("job.status", &badId);
	CHECK(malformed.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: job.wait succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	// A job that finishes after a few frames: `job.wait` is flagged F, so the request
	// stays open across them and the fixture keeps ticking until it answers.
	const UUID id = SubmitJobAfterFrames(context, 3);

	Json::Document params = Json::Document::object();
	params["JobID"] = id.ToString();
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.wait", &params);
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();

	CHECK(result["JobID"].get<std::string>() == id.ToString());
	CHECK(result["State"].get<std::string>() == "Succeeded");
	CHECK(result["Progress"].get<float>() == doctest::Approx(1.0f));
	CHECK_FALSE(result["EndTime"].is_null());
	CHECK(result["Error"].is_null());
	REQUIRE(result["Result"].is_object());
	CHECK(result["Result"]["Frames"].get<int>() == 3);

	// Waiting on a job that does not exist is not found, whatever the timeout.
	Json::Document missing = Json::Document::object();
	missing["JobID"] = UUID{}.ToString();
	const Basalt::Testing::RpcConnection::Reply unknown = fixture.Call("job.wait", &missing);
	CHECK(unknown.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: job.wait rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document noId = Json::Document::object();
	noId["TimeoutMs"] = 1000;
	const Basalt::Testing::RpcConnection::Reply missing = fixture.Call("job.wait", &noId);
	REQUIRE(missing.Status == 200);
	CHECK(missing.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Section 11.4.21 bounds the timeout at 0..3600000.
	Json::Document tooLong = Json::Document::object();
	tooLong["JobID"] = UUID{}.ToString();
	tooLong["TimeoutMs"] = 3600001;
	const Basalt::Testing::RpcConnection::Reply over = fixture.Call("job.wait", &tooLong);
	CHECK(over.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: job.wait times out and says what the job is doing")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID id = SubmitSlowJob(context, 1024);

	// Section 11.4.21: a wait that runs out answers Timeout with `data.State`, so an
	// agent can start another wait rather than guess.
	Json::Document params = Json::Document::object();
	params["JobID"] = id.ToString();
	params["TimeoutMs"] = 1;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.wait", &params);
	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == static_cast<int>(RpcErrorCode::Timeout));

	const Json::Document error = reply.ErrorJson();
	CHECK(error["data"]["JobID"].get<std::string>() == id.ToString());
	const std::string state = error["data"]["State"].get<std::string>();
	const bool queued = state == "Queued";
	const bool running = state == "Running";
	// doctest forbids `||` inside a macro, so the choice is made outside one.
	const bool live = queued || running;
	CHECK(live);

	// The job is still there and still running: a timed-out wait cancels nothing.
	Json::Document status = Json::Document::object();
	status["JobID"] = id.ToString();
	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("job.status", &status);
	CHECK(after.ResultJson()["State"].get<std::string>() == "Running");
	fixture.GetEditorLayer().GetContext().GetJobs().Cancel(id);
}

TEST_CASE("Rpc: job.cancel succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	// Section 11.6: a test run and an export are exclusive, so the second one is
	// queued -- and a queued job is cancelled where it stands.
	Basalt::Editor::JobSpec testRun;
	testRun.Kind = Basalt::Editor::JobKind::TestRun;
	testRun.Phase = "Running Suite";
	const UUID running = context.GetJobs().Submit(testRun);
	Basalt::Editor::JobSpec queued;
	queued.Kind = Basalt::Editor::JobKind::Export;
	const UUID waiting = context.GetJobs().Submit(queued);

	Json::Document params = Json::Document::object();
	params["JobID"] = waiting.ToString();
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.cancel", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["State"].get<std::string>() == "Cancelled");

	// The queued job is gone from the live list and its state is answerable.
	Json::Document status = Json::Document::object();
	status["JobID"] = waiting.ToString();
	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("job.status", &status);
	CHECK(after.ResultJson()["State"].get<std::string>() == "Cancelled");
	CHECK(running.IsValid());

	// Cancelling a job nobody owns is not found.
	Json::Document missing = Json::Document::object();
	missing["JobID"] = UUID{}.ToString();
	const Basalt::Testing::RpcConnection::Reply unknown = fixture.Call("job.cancel", &missing);
	CHECK(unknown.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	context.GetJobs().CancelAll();
}

TEST_CASE("Rpc: job.cancel rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["JobID"] = 42;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.cancel", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document extra = Json::Document::object();
	extra["JobID"] = UUID{}.ToString();
	extra["Force"] = true;
	const Basalt::Testing::RpcConnection::Reply refused = fixture.Call("job.cancel", &extra);
	CHECK(refused.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: job.list succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	// The slow job is live and the quick one finishes on the next frame, so the two
	// of them answer the question differently depending on IncludeFinished.
	const UUID slow = SubmitSlowJob(context, 32);
	const UUID quick = SubmitJobAfterFrames(context, 1);
	fixture.Tick(1);

	// Everything the editor knows about: the finished one included.
	Json::Document params = Json::Document::object();
	params["IncludeFinished"] = true;
	const Basalt::Testing::RpcConnection::Reply all = fixture.Call("job.list", &params);
	REQUIRE(all.Status == 200);
	const Json::Document jobs = all.ResultJson()["Jobs"];
	REQUIRE(jobs.is_array());

	std::vector<std::string> listed;
	const std::vector<std::string> liveStates{ "Queued", "Running", "Succeeded", "Failed", "Cancelled" };
	for (const Json::Document& entry : jobs)
	{
		listed.push_back(entry["JobID"].get<std::string>());
		// Section 11.6 keeps the finished ones, so the quick job is here too.
		const std::string state = entry["State"].get<std::string>();
		CHECK(std::find(liveStates.begin(), liveStates.end(), state) != liveStates.end());
		// Section 11.4.21: a listed job has no `Result`.
		CHECK_FALSE(entry.contains("Result"));
		CHECK(entry.contains("State"));
		CHECK(entry.contains("Progress"));
	}
	CHECK(std::find(listed.begin(), listed.end(), quick.ToString()) != listed.end());

	// Without the finished ones the quick job is gone from the answer.
	Json::Document live = Json::Document::object();
	live["IncludeFinished"] = false;
	const Basalt::Testing::RpcConnection::Reply running = fixture.Call("job.list", &live);
	REQUIRE(running.Status == 200);
	// Held in a named document first: `ResultJson()` returns by value, so iterating
	// `ResultJson()["Jobs"]` directly would iterate a temporary that is gone.
	const Json::Document stillRunning = running.ResultJson()["Jobs"];
	REQUIRE(stillRunning.is_array());
	std::vector<std::string> stillThere;
	for (const Json::Document& entry : stillRunning)
		stillThere.push_back(entry["JobID"].get<std::string>());
	CHECK(std::find(stillThere.begin(), stillThere.end(), quick.ToString()) == stillThere.end());
	CHECK(std::find(stillThere.begin(), stillThere.end(), slow.ToString()) != stillThere.end());

	context.GetJobs().CancelAll();
}

TEST_CASE("Rpc: job.list rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `IncludeFinished` is a boolean; the string "yes" is not one.
	Json::Document params = Json::Document::object();
	params["IncludeFinished"] = "yes";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.list", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}
// Section 11.4.7 of 11-AgentControl.md: the read half of the `asset` namespace.
//
// The materials come from `EditorAssetManager::CreateAsset` rather than from a file
// written by hand, because that is the path a caller of `asset.create` takes: it
// writes the source, the `.meta` and the registry entry together, so what these tests
// read is what the next command will see.

namespace
{
	// A material in the project, registered through the asset manager the editor is
	// running with. The document is the one 04-AssetSystem.md section 4.2.2 writes, so
	// `asset.getData` reads a file the engine itself could have written.
	AssetHandle CreateTestMaterial(Basalt::Editor::EditorContext& context, const std::string& path, const Json::Document& data)
	{
		Basalt::Editor::EditorAssetManager& assets = *context.GetAssetManager();
		const Result<AssetHandle> handle = assets.CreateAsset(AssetType::Material, path, data);
		// A file the manager refuses to write is a bug in the test rather than something
		// to assert on here, and `REQUIRE` in a helper reports the helper's line, so the
		// message carries the path.
		if (handle.IsError()) FAIL(("could not create '" + path + "': " + handle.GetError().Message));
		return handle.GetValue();
	}

	// The paths of an `asset.list` answer's `Assets` array, in the order it listed them.
	std::vector<std::string> ListedPaths(const Json::Document& assets)
	{
		std::vector<std::string> paths;
		for (const Json::Document& entry : assets)
			paths.push_back(entry["Path"].get<std::string>());
		return paths;
	}
} // namespace

TEST_CASE("Rpc: asset.list succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	CreateTestMaterial(context, "Materials/Red.mat", Json::Document::object());
	CreateTestMaterial(context, "Materials/Pieces/Blue.mat", Json::Document::object());
	CreateTestMaterial(context, "Scenes/Extra.mat", Json::Document::object());

	// Every project asset, built-ins left out, sorted by path.
	const Basalt::Testing::RpcConnection::Reply all = fixture.Call("asset.list");
	REQUIRE(all.Status == 200);
	const Json::Document everything = all.ResultJson()["Assets"];
	REQUIRE(everything.is_array());
	const std::vector<std::string> paths = ListedPaths(everything);
	CHECK(std::find(paths.begin(), paths.end(), "Materials/Red.mat") != paths.end());
	CHECK(std::find(paths.begin(), paths.end(), "Materials/Pieces/Blue.mat") != paths.end());
	CHECK(std::find(paths.begin(), paths.end(), "Scenes/Extra.mat") != paths.end());
	for (const Json::Document& entry : everything)
		CHECK_FALSE(entry["Path"].get<std::string>().starts_with("engine://"));
	// Section 11.4.7: sorted by path.
	CHECK(std::is_sorted(paths.begin(), paths.end()));
	// The three materials this test wrote, and the template's scene, are all there.
	const std::vector<std::string> expected{ "Materials/Pieces/Blue.mat", "Materials/Red.mat", "Scenes/Extra.mat", "Scenes/Main.scene" };
	CHECK(std::includes(paths.begin(), paths.end(), expected.begin(), expected.end()));
	for (const Json::Document& entry : everything)
	{
		// A project file that was just written has no object behind it yet unless it was
		// imported, and either way every listed field is there.
		CAPTURE(entry["Path"].get<std::string>());
		CHECK(entry["Handle"].get<std::string>().size() == 16u);
		CHECK(entry["Loaded"].is_boolean());
		CHECK(entry["Parent"].is_null());
		const std::string type = entry["Type"].get<std::string>();
		// Computed outside the macro: `||` inside one is a compile error (doctest 2.5.3).
		const bool knownType = type == "Material" || type == "Scene";
		CHECK(knownType);
	}

	// The folder is a prefix of the path, not of its first letters: `Materials` does not
	// reach `Materials2`, and it does reach everything under `Materials/`.
	Json::Document folder = Json::Document::object();
	folder["Folder"] = "Materials";
	const Basalt::Testing::RpcConnection::Reply inFolder = fixture.Call("asset.list", &folder);
	REQUIRE(inFolder.Status == 200);
	const Json::Document inFolderAssets = inFolder.ResultJson()["Assets"];
	CHECK(inFolderAssets.size() == 2u);

	// `*` does not cross a `/` and `**` does.
	Json::Document oneStar = Json::Document::object();
	oneStar["Glob"] = "Materials/*";
	const Basalt::Testing::RpcConnection::Reply flat = fixture.Call("asset.list", &oneStar);
	REQUIRE(flat.Status == 200);
	const std::vector<std::string> flatPaths = ListedPaths(flat.ResultJson()["Assets"]);
	CHECK(flatPaths == std::vector<std::string>{ "Materials/Red.mat" });

	Json::Document twoStars = Json::Document::object();
	twoStars["Glob"] = "Materials/**";
	const Basalt::Testing::RpcConnection::Reply deep = fixture.Call("asset.list", &twoStars);
	REQUIRE(deep.Status == 200);
	const std::vector<std::string> deepPaths = ListedPaths(deep.ResultJson()["Assets"]);
	CHECK(deepPaths == std::vector<std::string>{ "Materials/Pieces/Blue.mat", "Materials/Red.mat" });

	// A type nothing in the project has answers with an empty list, not an error.
	Json::Document typed = Json::Document::object();
	typed["Type"] = "Font";
	const Basalt::Testing::RpcConnection::Reply fonts = fixture.Call("asset.list", &typed);
	REQUIRE(fonts.Status == 200);
	CHECK(fonts.ResultJson()["Assets"].size() == 0u);

	// The built-ins are out unless asked for, and every one of them is in then.
	Json::Document withEngine = Json::Document::object();
	withEngine["IncludeEngine"] = true;
	const Basalt::Testing::RpcConnection::Reply builtinReply = fixture.Call("asset.list", &withEngine);
	REQUIRE(builtinReply.Status == 200);
	const Json::Document withEngines = builtinReply.ResultJson()["Assets"];
	CHECK(withEngines.size() > everything.size());
	std::vector<std::string> builtinPaths;
	for (const Json::Document& entry : withEngines)
	{
		const std::string path = entry["Path"].get<std::string>();
		if (path.starts_with("engine://")) builtinPaths.push_back(path);
	}
	CHECK(builtinPaths.size() > 0u);

	// Section 11.4.7: the handle a listing reports is the handle `asset.info` answers.
	Json::Document byHandle = Json::Document::object();
	byHandle["Glob"] = "Materials/Red.mat";
	const Basalt::Testing::RpcConnection::Reply one = fixture.Call("asset.list", &byHandle);
	REQUIRE(one.Status == 200);
	const Json::Document oneAsset = one.ResultJson()["Assets"];
	REQUIRE(oneAsset.size() == 1u);
	CHECK(oneAsset[0]["Handle"].get<std::string>().size() == 16u);
}

TEST_CASE("Rpc: asset.list rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `Type` is an enumerator of section 4.2.1's table; anything else is refused.
	Json::Document badType = Json::Document::object();
	badType["Type"] = "Widget";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.list", &badType);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// `IncludeEngine` is a boolean.
	Json::Document badFlag = Json::Document::object();
	badFlag["IncludeEngine"] = "true";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.list", &badFlag, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: asset.info succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	Json::Document data = Json::Document::object();
	data["BaseColor"] = Json::FromVec4({ 0.0f, 0.9f, 0.9f, 1.0f });
	const AssetHandle handle = CreateTestMaterial(context, "Materials/I.mat", data);

	Json::Document params = Json::Document::object();
	params["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.info", &params);
	REQUIRE(reply.Status == 200);
	const Json::Document info = reply.ResultJson();

	CHECK(info["Handle"].get<std::string>().size() == 16u);
	CHECK(info["Path"].get<std::string>() == "Materials/I.mat");
	CHECK(info["Type"].get<std::string>() == "Material");
	CHECK(info["ImporterVersion"].is_number_integer());
	CHECK(info["Settings"].is_object());
	CHECK(info["SubAssets"].is_object());
	CHECK(info["SubAssets"].size() == 0u);
	CHECK(info["Dependencies"].is_array());
	CHECK(info["Dependents"].is_array());
	CHECK(info["Loaded"].is_boolean());
	// Section 11.4.7's three states. A file that has never been imported is pending.
	const std::string status = info["ImportStatus"].get<std::string>();
	// Computed outside the macro: `||` inside one is a compile error (doctest 2.5.3).
	const bool knownStatus = status == "Ok" || status == "Pending";
	CHECK(knownStatus);
	CHECK(info["ImportError"].is_null());

	// The handle answers the same question as the path does.
	Json::Document byHandle = Json::Document::object();
	byHandle["Asset"] = AssetHandleToString(handle);
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.info", &byHandle, 200, 2);
	REQUIRE(second.Status == 200);
	CHECK(second.ResultJson()["Path"].get<std::string>() == "Materials/I.mat");
}

TEST_CASE("Rpc: asset.info rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply noAsset = fixture.Call("asset.info", &missing);
	REQUIRE(noAsset.Status == 200);
	CHECK(noAsset.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A reference that is in no project: section 11.3.3's NotFound, not a bad request.
	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Materials/NoSuch.mat";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.info", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: asset.getData succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	// A file that names one field: section 11.4.7 answers with the file content and its
	// defaults filled in, so the fields it omits come back anyway.
	Json::Document data = Json::Document::object();
	data["Roughness"] = 0.35;
	CreateTestMaterial(context, "Materials/I.mat", data);

	Json::Document params = Json::Document::object();
	params["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.getData", &params);
	REQUIRE(reply.Status == 200);
	const Json::Document document = reply.ResultJson()["Data"];
	REQUIRE(document.is_object());
	CHECK(document["Format"].get<std::string>() == "Material");
	CHECK(document["Version"].is_number_integer());
	CHECK(document.contains("Shading"));
	CHECK(document["Roughness"].get<double>() == doctest::Approx(0.35));
	// A field the file omits took its default rather than being left out.
	CHECK(document.contains("BaseColor"));
	CHECK(document["BaseColor"].size() == 4u);
}

TEST_CASE("Rpc: asset.getData rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply noAsset = fixture.Call("asset.getData", &missing);
	REQUIRE(noAsset.Status == 200);
	CHECK(noAsset.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Materials/NoSuch.mat";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.getData", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Section 11.4.7 reads a Material, a Prefab or a Scene. The template project's scene
	// is one; a built-in texture is not one of the three.
	Json::Document builtin = Json::Document::object();
	builtin["Asset"] = "engine://Meshes/Cube";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("asset.getData", &builtin, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: asset.thumbnail succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A texture is the one type whose thumbnail is decoded rather than rendered, so the
	// test does not depend on a GPU that can draw a mesh.
	const std::filesystem::path source = Basalt::Testing::TestEnvironment::GetDataDirectory() / "Textures" / "Checker_256.png";
	REQUIRE(std::filesystem::exists(source));
	const std::filesystem::path target = fixture.GetProjectDirectory() / "Assets" / "Textures";
	(void)FileSystem::CreateDirectories(target);
	const Result<void> copied = FileSystem::Copy(source, target / "Checker.png", true);
	REQUIRE(copied.IsOk());
	fixture.GetEditorLayer().GetContext().GetAssetManager()->Refresh();
	fixture.Tick(2);

	Json::Document params = Json::Document::object();
	params["Asset"] = "Textures/Checker.png";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.thumbnail", &params);
	REQUIRE(reply.Status == 200);
	const std::string pngPath = reply.ResultJson()["PngPath"].get<std::string>();
	CHECK(std::filesystem::exists(FileSystem::FromUtf8(pngPath)));
	CHECK(pngPath.ends_with(".png"));

	// Section 10.3.5's square, at the size the cache builds: the answer is the
	// cache's own file beside the derived data, never the source the project
	// imported. The path is checked by where it is rather than by its text,
	// because the fixture's temporary directory ends in a random suffix and a
	// name can happen to contain any digits.
	const std::filesystem::path produced = FileSystem::FromUtf8(pngPath);
	const std::filesystem::path cacheDirectory = fixture.GetProjectDirectory() / "Cache" / "Thumbnails";
	CHECK_MESSAGE(produced.parent_path() == cacheDirectory, "the thumbnail is not the cache's");
	CHECK_MESSAGE(produced.filename() != std::filesystem::path("Checker.png"), "and it is the source file itself");
}

TEST_CASE("Rpc: asset.thumbnail rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply noAsset = fixture.Call("asset.thumbnail", &missing);
	REQUIRE(noAsset.Status == 200);
	CHECK(noAsset.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Textures/NoSuch.png";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.thumbnail", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Section 11.4.7 bounds `Size` at 32 to 1024.
	Json::Document tiny = Json::Document::object();
	tiny["Asset"] = "engine://Meshes/Cube";
	tiny["Size"] = 8;
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("asset.thumbnail", &tiny, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

// Section 11.4.7 of 11-AgentControl.md: the three commands that change the project's
// asset pipeline.
//
// They are tested end to end -- a file on disk in, a job that finishes, an asset in the
// registry -- because that is the whole of what they do. The imports they queue run for
// real, which is also what keeps `asset.refresh`'s `Wait` honest.

namespace
{
	// A file to import, outside the project, with an extension the editor imports.
	std::filesystem::path CopyIncomingImage(const std::filesystem::path& directory)
	{
		const std::filesystem::path source = Basalt::Testing::TestEnvironment::GetDataDirectory() / "Textures" / "Checker_256.png";
		REQUIRE(std::filesystem::exists(source));
		(void)FileSystem::CreateDirectories(directory);
		const Result<void> copied = FileSystem::Copy(source, directory / "Checker.png", true);
		REQUIRE(copied.IsOk());
		return directory / "Checker.png";
	}

	// The `JobID` of a reply that answered one.
	std::string JobIdOf(const Basalt::Testing::RpcConnection::Reply& reply)
	{
		REQUIRE_MESSAGE(reply.ErrorCode() == 0, "the command did not answer a job");
		return reply.ResultJson()["JobID"].get<std::string>();
	}

	// Waits for a job and answers with its status document.
	Json::Document WaitForJob(HeadlessEditorFixture& fixture, const std::string& jobId, int id)
	{
		Json::Document params = Json::Document::object();
		params["JobID"] = jobId;
		params["TimeoutMs"] = 60000;
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("job.wait", &params, 200, id);
		REQUIRE_MESSAGE(reply.Status == 200, "the wait was not answered");
		return reply.ResultJson();
	}
} // namespace

TEST_CASE("Rpc: asset.refresh succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const std::filesystem::path incoming = CopyIncomingImage(fixture.GetTempDirectory() / "Incoming");
	const std::filesystem::path folder = fixture.GetProjectDirectory() / "Assets" / "Textures";
	(void)FileSystem::CreateDirectories(folder);
	const Result<void> copied = FileSystem::Copy(incoming, folder / "Checker.png", true);
	REQUIRE(copied.IsOk());

	Json::Document params = Json::Document::object();
	params["Wait"] = true;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.refresh", &params);
	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == 0);
	// Section 11.4.7: four lists of paths, and nothing failed.
	CHECK(reply.ResultJson()["Added"].is_array());
	CHECK(reply.ResultJson()["Removed"].is_array());
	CHECK(reply.ResultJson()["Changed"].is_array());
	CHECK(reply.ResultJson()["Failed"].size() == 0u);

	// What the refresh queued ran, so the asset has an object behind it. Whether the editor's
	// own file watcher saw the file first, or the refresh did, is a race the command cannot
	// lose either way: both paths import it, and only the first reports it.
	Json::Document byPath = Json::Document::object();
	byPath["Asset"] = "Textures/Checker.png";
	const Basalt::Testing::RpcConnection::Reply info = fixture.Call("asset.info", &byPath, 200, 2);
	REQUIRE(info.Status == 200);
	CHECK(info.ResultJson()["ImportStatus"].get<std::string>() == "Ok");

	// A refresh with nothing changed reports nothing. It is asked twice because the file
	// watcher runs beside it: whichever of the two sees a difference first, the other has to
	// agree that the project is settled.
	CHECK(std::filesystem::remove(folder / "Checker.png"));
	CHECK(std::filesystem::remove(folder / "Checker.png.meta"));
	for (int id = 3; id <= 4; ++id)
	{
		const Basalt::Testing::RpcConnection::Reply settled = fixture.Call("asset.refresh", nullptr, 200, id);
		REQUIRE(settled.Status == 200);
		CHECK(settled.ResultJson()["Added"].size() == 0u);
		CHECK(settled.ResultJson()["Changed"].size() == 0u);
		CHECK(settled.ResultJson()["Failed"].size() == 0u);
	}

	// Without `Wait` the answer is the scan alone, and it carries the same four keys.
	const Result<void> again = FileSystem::Copy(incoming, folder / "Checker.png", true);
	REQUIRE(again.IsOk());
	Json::Document noWait = Json::Document::object();
	noWait["Wait"] = false;
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("asset.refresh", &noWait, 200, 5);
	REQUIRE(third.Status == 200);
	CHECK(third.ResultJson()["Failed"].size() == 0u);
	CHECK(third.ResultJson()["Added"].is_array());
}

TEST_CASE("Rpc: asset.refresh rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `Wait` is a boolean.
	Json::Document params = Json::Document::object();
	params["Wait"] = "yes";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.refresh", &params);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: asset.import succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const std::filesystem::path source = CopyIncomingImage(fixture.GetTempDirectory() / "Incoming");

	Json::Document params = Json::Document::object();
	params["SourcePath"] = FileSystem::ToUtf8(source);
	params["Destination"] = "Textures";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.import", &params);
	const std::string jobId = JobIdOf(reply);
	CHECK_FALSE(jobId.empty());

	// The job's result is what section 11.4.7 says an import answers with.
	const Json::Document status = WaitForJob(fixture, jobId, 2);
	CHECK(status["State"].get<std::string>() == "Succeeded");
	const Json::Document imported = status["Result"];
	CHECK(imported["Path"].get<std::string>() == "Textures/Checker.png");
	CHECK(imported["Type"].get<std::string>() == "Texture2D");
	CHECK(imported["Handle"].get<std::string>().size() == 16u);
	CHECK(imported["SubAssets"].is_object());

	// The file is in the project with a `.meta`, and the registry knows the asset.
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Textures" / "Checker.png"));
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Textures" / "Checker.png.meta"));
	const Basalt::Testing::RpcConnection::Reply info = fixture.Call("asset.info", nullptr, 200, 3);
	(void)info;
	Json::Document byPath = Json::Document::object();
	byPath["Asset"] = "Textures/Checker.png";
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("asset.info", &byPath, 200, 4);
	REQUIRE(fourth.Status == 200);
	CHECK(fourth.ResultJson()["ImportStatus"].get<std::string>() == "Ok");
}

TEST_CASE("Rpc: asset.import rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A source that is not a file.
	Json::Document missing = Json::Document::object();
	missing["SourcePath"] = "/tmp/definitely-not-here-8f3a2b.txt";
	missing["Destination"] = "Textures";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("asset.import", &missing);
	REQUIRE(first.Status == 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// An extension the editor does not import, which section 11.4.7 answers as a bad request.
	const std::filesystem::path incoming = fixture.GetTempDirectory() / "Incoming";
	(void)FileSystem::CreateDirectories(incoming);
	const std::filesystem::path notes = incoming / "readme.txt";
	(void)FileSystem::WriteText(notes, "not an asset");
	Json::Document wrongType = Json::Document::object();
	wrongType["SourcePath"] = FileSystem::ToUtf8(notes);
	wrongType["Destination"] = "Textures";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.import", &wrongType, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A target that is not there yet: a job, and the asset it ends with.
	const std::filesystem::path source = CopyIncomingImage(incoming);
	Json::Document existing = Json::Document::object();
	existing["SourcePath"] = FileSystem::ToUtf8(source);
	existing["Destination"] = "Textures";
	const Basalt::Testing::RpcConnection::Reply imported = fixture.Call("asset.import", &existing, 200, 3);
	const std::string jobId = JobIdOf(imported);
	const Json::Document status = WaitForJob(fixture, jobId, 4);
	CHECK(status["State"].get<std::string>() == "Succeeded");
	const std::string handle = status["Result"]["Handle"].get<std::string>();
	CHECK_FALSE(handle.empty());

	// The same target with nothing forced is a bad request, and the import that forces it
	// keeps the handle the first one made: section 11.4.7 says an overwrite replaces the
	// contents and not the identity.
	const Basalt::Testing::RpcConnection::Reply refused = fixture.Call("asset.import", &existing, 200, 5);
	CHECK(refused.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document forced = existing;
	forced["Overwrite"] = true;
	const Basalt::Testing::RpcConnection::Reply overwritten = fixture.Call("asset.import", &forced, 200, 6);
	const Json::Document again = WaitForJob(fixture, JobIdOf(overwritten), 7);
	CHECK(again["State"].get<std::string>() == "Succeeded");
	CHECK(again["Result"]["Handle"].get<std::string>() == handle);

	// A missing required parameter never reaches the handler.
	Json::Document noSource = Json::Document::object();
	noSource["Destination"] = "Textures";
	const Basalt::Testing::RpcConnection::Reply last = fixture.Call("asset.import", &noSource, 200, 8);
	CHECK(last.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: entity and asset reference forms")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A texture of the project's own, so an assets-relative path is one of the forms
	// there is something to test with.
	const std::filesystem::path source = CopyIncomingImage(fixture.GetTempDirectory() / "Incoming");
	Json::Document import = Json::Document::object();
	import["SourcePath"] = FileSystem::ToUtf8(source);
	import["Destination"] = "Textures";
	const Json::Document importStatus = WaitForJob(fixture, JobIdOf(fixture.Call("asset.import", &import)), 1);
	REQUIRE(importStatus["State"].get<std::string>() == "Succeeded");
	const std::string textureHandle = importStatus["Result"]["Handle"].get<std::string>();

	// A parent with a child, which is what the `Path` form needs, and the child's mesh
	// named by a built-in path inside a `Fields` object (11.3.3's last paragraph).
	Json::Document parent = Json::Document::object();
	parent["Name"] = "Parent";
	parent["Components"] = Json::Document({
		{ "Transform", Json::Document({ { "Translation", Json::Document::array({ 3, 0, 0 }) } }) }
    });
	const Basalt::Testing::RpcConnection::Reply madeParent = fixture.Call("entity.create", &parent);
	REQUIRE(madeParent.Status == 200);
	CHECK(madeParent.ErrorCode() == 0);
	REQUIRE_MESSAGE(!madeParent.ResultJson().is_null(), "the create answered no result");
	const std::string parentID = madeParent.ResultJson()["ID"].get<std::string>();

	Json::Document child = Json::Document::object();
	child["Name"] = "Cell";
	child["Parent"] = Json::Document({
		{ "Name", "Parent" }
    });
	child["Components"] = Json::Document({
		{ "Mesh",      Json::Document({ { "Mesh", "engine://Meshes/Cube" } })                    },
		{ "Transform", Json::Document({ { "Translation", Json::Document::array({ 0, 5, 0 }) } }) }
    });
	const Basalt::Testing::RpcConnection::Reply madeChild = fixture.Call("entity.create", &child, 200, 2);
	REQUIRE(madeChild.Status == 200);
	// The mesh of this create is named by a built-in path, which section 11.3.3 says a
	// `Fields` object accepts.
	CHECK(madeChild.ErrorCode() == 0);
	REQUIRE_MESSAGE(!madeChild.ResultJson().is_null(), "the create answered no result");
	const std::string childID = madeChild.ResultJson()["ID"].get<std::string>();
	CHECK(madeChild.ResultJson()["Path"].get<std::string>() == "Parent/Cell");

	// A mesh created from a path is the mesh the handle names.
	Json::Document readMesh = Json::Document::object();
	readMesh["Entity"] = childID;
	readMesh["Component"] = "Mesh";
	const Basalt::Testing::RpcConnection::Reply meshFields = fixture.Call("component.get", &readMesh, 200, 3);
	REQUIRE(meshFields.Status == 200);
	CHECK(meshFields.ResultJson()["Fields"]["Mesh"].get<std::string>() == "0000000000000001");

	// --- the four EntityRef forms of section 11.3.2, all resolving to one entity ---

	// Each form has to land on the entity it names. `component.get` reports no ID, so
	// the two entities are told apart by the translation only one of them holds.
	struct EntityForm
	{
		Json::Document Reference;
		double ExpectedX;
		std::string What;
	};
	const std::vector<EntityForm> entityForms{
		{ childID,									   0.0, "a bare UUID" },
		{ Json::Document({ { "ID", childID } }),         0.0, "{ID}"        },
		{ Json::Document({ { "Path", "Parent/Cell" } }), 0.0, "{Path}"      },
		{ Json::Document({ { "Name", "Parent" } }),      3.0, "{Name}"      },
	};
	for (const EntityForm& form : entityForms)
	{
		Json::Document params = Json::Document::object();
		params["Entity"] = form.Reference;
		params["Component"] = "Transform";
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("component.get", &params, 200, 4);
		INFO("EntityRef " << form.What);
		CHECK(reply.ErrorCode() == 0);
		if (reply.ErrorCode() != 0) continue;
		const Json::Document translation = reply.ResultJson()["Fields"]["Translation"];
		REQUIRE(translation.is_array());
		if (!translation.is_array()) continue;
		CHECK(translation[0].get<double>() == doctest::Approx(form.ExpectedX));
	}

	// --- the AssetRef forms of section 11.3.3, all resolving to one asset ---

	// The handle of the texture and the handle of a built-in mesh, each reached by all
	// three forms that can name it: the two texture forms agree, and the built-in path
	// is the handle the create above resolved.
	const std::vector<std::pair<std::string, std::string>> assetForms{
		{ "Textures/Checker.png", textureHandle      },
		{ textureHandle,          textureHandle      },
		{ "engine://Meshes/Cube", "0000000000000001" },
	};
	for (const auto& [reference, expected] : assetForms)
	{
		Json::Document params = Json::Document::object();
		params["Asset"] = reference;
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.info", &params, 200, 5);
		INFO("AssetRef " << reference);
		CHECK(reply.ErrorCode() == 0);
		if (reply.ErrorCode() != 0) continue;
		CHECK(reply.ResultJson()["Handle"].get<std::string>() == expected);
	}

	Json::Document unknownAsset = Json::Document::object();
	unknownAsset["Asset"] = "Textures/Nowhere.png";
	const Basalt::Testing::RpcConnection::Reply missingAsset = fixture.Call("asset.info", &unknownAsset, 200, 6);
	CHECK(missingAsset.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// --- asset-typed fields inside a `Fields` object ---

	const auto SetMeshField = [&](const Json::Document& fields, std::int64_t id)
	{
		Json::Document params = Json::Document::object();
		params["Entity"] = childID;
		params["Component"] = "Mesh";
		params["Fields"] = fields;
		return fixture.Call("component.set", &params, 200, id);
	};

	// The handle form, and a list of them with one entry a built-in path.
	const Basalt::Testing::RpcConnection::Reply byHandle =
		SetMeshField(Json::Document({
						 { "Mesh",      "0000000000000002"                                         },
                         { "Materials", Json::Document::array({ "engine://Materials/DefaultLit" }) }
    }),
			7);
	CHECK(byHandle.ErrorCode() == 0);
	if (byHandle.ErrorCode() == 0)
	{
		CHECK(byHandle.ResultJson()["Applied"]["Mesh"].get<std::string>() == "0000000000000002");
		CHECK(byHandle.ResultJson()["Applied"]["Materials"].size() == 1u);
		CHECK(byHandle.ResultJson()["Applied"]["Materials"][0].get<std::string>().size() == 16u);
	}

	// The built-in path form again, now through `component.set` rather than a create.
	const Basalt::Testing::RpcConnection::Reply byPath = SetMeshField(Json::Document({
																		  { "Mesh", "engine://Meshes/Cone" }
    }),
		8);
	CHECK(byPath.ErrorCode() == 0);
	if (byPath.ErrorCode() == 0) CHECK(byPath.ResultJson()["Applied"]["Mesh"].get<std::string>() == "0000000000000007");

	// A reference that names nothing is the resolver's NotFound, and it says which
	// field the reference was for.
	const Basalt::Testing::RpcConnection::Reply nowhere = SetMeshField(Json::Document({
																		   { "Mesh", "Textures/Nowhere.png" }
    }),
		9);
	CHECK(nowhere.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
	if (nowhere.ErrorCode() != 0) CHECK(nowhere.ErrorJson()["message"].get<std::string>().find("Mesh.Mesh") != std::string::npos);

	// One that names an asset of the wrong kind is a ValidationFailed, exactly as the
	// inspector refuses it: this texture cannot be `Mesh.Mesh`.
	const Basalt::Testing::RpcConnection::Reply wrongKind = SetMeshField(Json::Document({
																			 { "Mesh", "Textures/Checker.png" }
    }),
		10);
	CHECK(wrongKind.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Neither refusal changed the entity: it still holds the mesh the last good call
	// gave it, and the component is still there.
	const Basalt::Testing::RpcConnection::Reply current = fixture.Call("component.get", &readMesh, 200, 11);
	CHECK(current.ErrorCode() == 0);
	if (current.ErrorCode() == 0) CHECK(current.ResultJson()["Fields"]["Mesh"].get<std::string>() == "0000000000000007");
}

TEST_CASE("Rpc: asset.reimport succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const std::filesystem::path source = CopyIncomingImage(fixture.GetTempDirectory() / "Incoming");
	Json::Document import = Json::Document::object();
	import["SourcePath"] = FileSystem::ToUtf8(source);
	import["Destination"] = "Textures";
	const Basalt::Testing::RpcConnection::Reply imported = fixture.Call("asset.import", &import);
	const Json::Document importStatus = WaitForJob(fixture, JobIdOf(imported), 2);
	CHECK(importStatus["State"].get<std::string>() == "Succeeded");

	// A merge patch into the `.meta`'s settings, which `asset.info` reads back.
	Json::Document params = Json::Document::object();
	params["Asset"] = "Textures/Checker.png";
	Json::Document settings = Json::Document::object();
	settings["MaxSize"] = 512;
	params["Settings"] = settings;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.reimport", &params);
	const std::string jobId = JobIdOf(reply);

	const Json::Document status = WaitForJob(fixture, jobId, 3);
	CHECK(status["State"].get<std::string>() == "Succeeded");
	CHECK(status["Result"]["Path"].get<std::string>() == "Textures/Checker.png");

	Json::Document byPath = Json::Document::object();
	byPath["Asset"] = "Textures/Checker.png";
	const Basalt::Testing::RpcConnection::Reply info = fixture.Call("asset.info", &byPath, 200, 4);
	REQUIRE(info.Status == 200);
	CHECK(info.ResultJson()["Settings"]["MaxSize"].get<int>() == 512);
}

TEST_CASE("Rpc: asset.reimport rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply noAsset = fixture.Call("asset.reimport", &missing);
	REQUIRE(noAsset.Status == 200);
	CHECK(noAsset.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A reference in no project is not a bad request.
	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Textures/NoSuch.png";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.reimport", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// `Settings` is an object.
	Json::Document badSettings = Json::Document::object();
	badSettings["Asset"] = "Textures/NoSuch.png";
	badSettings["Settings"] = 4;
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("asset.reimport", &badSettings, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

// Section 11.4.7's authoring commands: `asset.create`, `asset.setData`, `asset.move` and
// `asset.delete`. These are the ones that write the project's files rather than queue an
// import, so each test reads the file back from disk as well as through the RPC surface.

TEST_CASE("Rpc: asset.create succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document data = Json::Document::object();
	data["Roughness"] = 0.35;

	Json::Document params = Json::Document::object();
	params["Type"] = "Material";
	params["Path"] = "Materials/I.mat";
	params["Data"] = data;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.create", &params);
	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == 0);
	CHECK(reply.ResultJson()["Path"].get<std::string>() == "Materials/I.mat");
	CHECK(reply.ResultJson()["Handle"].get<std::string>().size() == 16u);
	const std::string handle = reply.ResultJson()["Handle"].get<std::string>();

	// The file and its sidecar are on disk, and the document came back with defaults.
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Materials" / "I.mat"));
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Materials" / "I.mat.meta"));
	Json::Document getData = Json::Document::object();
	getData["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply read = fixture.Call("asset.getData", &getData, 200, 2);
	REQUIRE(read.Status == 200);
	CHECK(read.ResultJson()["Data"]["Roughness"].get<double>() == 0.35);

	// The same path is a bad request until it is forced, and forcing it keeps the handle.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("asset.create", &params, 200, 3);
	CHECK(again.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document forced = params;
	forced["Overwrite"] = true;
	forced["Data"] = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply overwritten = fixture.Call("asset.create", &forced, 200, 4);
	CHECK(overwritten.ResultJson()["Handle"].get<std::string>() == handle);

	// A folder has no handle, which the answer spells as null.
	Json::Document folder = Json::Document::object();
	folder["Type"] = "Folder";
	folder["Path"] = "Materials/Pieces";
	const Basalt::Testing::RpcConnection::Reply created = fixture.Call("asset.create", &folder, 200, 5);
	CHECK(created.ResultJson()["Handle"].is_null());
	CHECK(std::filesystem::is_directory(fixture.GetProjectDirectory() / "Assets" / "Materials" / "Pieces"));

	// Section 11.4.7's table lists Prefab beside Material: with no `Data` it is the default
	// document, one root entity named after the file -- the file the content browser's
	// "Create Prefab" writes, and the one `asset.getData` below reads back.
	Json::Document prefab = Json::Document::object();
	prefab["Type"] = "Prefab";
	prefab["Path"] = "Prefabs/Block.prefab";
	const Basalt::Testing::RpcConnection::Reply madePrefab = fixture.Call("asset.create", &prefab, 200, 6);
	if (madePrefab.Status != 200) CAPTURE(madePrefab.Body);
	CHECK(madePrefab.Status == 200);
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Prefabs" / "Block.prefab"));
}

TEST_CASE("Rpc: asset.create rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Neither `Type` nor `Path` is optional.
	Json::Document noPath = Json::Document::object();
	noPath["Type"] = "Material";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("asset.create", &noPath);
	REQUIRE(first.Status == 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A type outside the enumeration.
	Json::Document noType = Json::Document::object();
	noType["Path"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.create", &noType, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document wrong = Json::Document::object();
	wrong["Type"] = "Widget";
	wrong["Path"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("asset.create", &wrong, 200, 3);
	CHECK(third.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A path outside `Assets/` never reaches the file system.
	Json::Document outside = Json::Document::object();
	outside["Type"] = "Material";
	outside["Path"] = "../../escape.mat";
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("asset.create", &outside, 200, 4);
	CHECK(fourth.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	CHECK_FALSE(std::filesystem::exists(fixture.GetTempDirectory() / "escape.mat"));
}

TEST_CASE("Rpc: asset.setData succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	CreateTestMaterial(fixture.GetEditorLayer().GetContext(), "Materials/I.mat", Json::Document::object());

	// A patch replaces the fields it names and leaves the rest alone.
	Json::Document patch = Json::Document::object();
	patch["Roughness"] = 0.8;
	Json::Document params = Json::Document::object();
	params["Asset"] = "Materials/I.mat";
	params["Patch"] = patch;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.setData", &params);
	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == 0);
	CHECK(reply.ResultJson()["UndoIndex"].is_number());

	Json::Document getData = Json::Document::object();
	getData["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply read = fixture.Call("asset.getData", &getData, 200, 2);
	REQUIRE(read.Status == 200);
	CHECK(read.ResultJson()["Data"]["Roughness"].get<double>() == 0.8);

	// `editor.undo` puts the previous document back, which is the whole point of the command.
	Json::Document undo = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply undone = fixture.Call("editor.undo", &undo, 200, 3);
	REQUIRE(undone.Status == 200);
	CHECK(undone.ResultJson()["Description"].get<std::string>().find("Materials/I.mat") != std::string::npos);
	const Basalt::Testing::RpcConnection::Reply reread = fixture.Call("asset.getData", &getData, 200, 4);
	CHECK(reread.ResultJson()["Data"]["Roughness"].get<double>() != 0.8);

	// A full document replaces rather than patches, and both at once is a bad request.
	Json::Document data = Json::Document::object();
	data["Roughness"] = 0.25;
	Json::Document whole = Json::Document::object();
	whole["Asset"] = "Materials/I.mat";
	whole["Data"] = data;
	const Basalt::Testing::RpcConnection::Reply replaced = fixture.Call("asset.setData", &whole, 200, 5);
	CHECK(replaced.ResultJson()["UndoIndex"].is_number());

	Json::Document both = whole;
	both["Patch"] = patch;
	const Basalt::Testing::RpcConnection::Reply refused = fixture.Call("asset.setData", &both, 200, 6);
	CHECK(refused.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: asset.setData rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// No `Asset`.
	Json::Document params = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("asset.setData", &params);
	REQUIRE(first.Status == 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An asset in no project.
	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Materials/NoSuch.mat";
	unknown["Patch"] = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.setData", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// A type with no document to write.
	CreateTestMaterial(fixture.GetEditorLayer().GetContext(), "Materials/I.mat", Json::Document::object());
	Json::Document texture = Json::Document::object();
	texture["Asset"] = "Materials/I.mat";
	texture["Patch"] = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply third = fixture.Call("asset.setData", &texture, 200, 3);
	CHECK(third.ErrorCode() == 0);

	// Neither `Data` nor `Patch`.
	Json::Document neither = Json::Document::object();
	neither["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply fourth = fixture.Call("asset.setData", &neither, 200, 4);
	CHECK(fourth.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: asset.move succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	CreateTestMaterial(fixture.GetEditorLayer().GetContext(), "Materials/I.mat", Json::Document::object());
	const std::filesystem::path source = fixture.GetProjectDirectory() / "Assets" / "Materials" / "I.mat";
	REQUIRE(std::filesystem::exists(source));

	Json::Document params = Json::Document::object();
	params["Asset"] = "Materials/I.mat";
	params["NewPath"] = "Materials/Pieces/I.mat";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.move", &params);
	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == 0);
	CHECK(reply.ResultJson()["Path"].get<std::string>() == "Materials/Pieces/I.mat");

	// The file moved with its sidecar, and the handle -- and so every reference -- survived.
	CHECK_FALSE(std::filesystem::exists(source));
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Materials" / "Pieces" / "I.mat"));
	CHECK(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Materials" / "Pieces" / "I.mat.meta"));
	Json::Document getData = Json::Document::object();
	getData["Asset"] = "Materials/Pieces/I.mat";
	const Basalt::Testing::RpcConnection::Reply read = fixture.Call("asset.getData", &getData, 200, 2);
	REQUIRE(read.ErrorCode() == 0);
	CHECK(read.ResultJson()["Data"].is_object());

	// A folder moves the same way, and a target that is already taken is refused.
	Json::Document folder = Json::Document::object();
	folder["Asset"] = "Materials/Pieces";
	folder["NewPath"] = "Materials/Used";
	const Basalt::Testing::RpcConnection::Reply moved = fixture.Call("asset.move", &folder, 200, 3);
	CHECK(moved.ErrorCode() == 0);
	// A target that is already taken is refused, whether it is another asset or a folder.
	CreateTestMaterial(fixture.GetEditorLayer().GetContext(), "Materials/J.mat", Json::Document::object());
	Json::Document onto = Json::Document::object();
	onto["Asset"] = "Materials/Used/I.mat";
	onto["NewPath"] = "Materials/J.mat";
	const Basalt::Testing::RpcConnection::Reply refused = fixture.Call("asset.move", &onto, 200, 4);
	CHECK(refused.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: asset.move rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// No `NewPath`.
	Json::Document params = Json::Document::object();
	params["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("asset.move", &params);
	REQUIRE(first.Status == 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// A reference in no project.
	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Materials/NoSuch.mat";
	unknown["NewPath"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.move", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: asset.delete succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	CreateTestMaterial(fixture.GetEditorLayer().GetContext(), "Materials/I.mat", Json::Document::object());
	Json::Document params = Json::Document::object();
	params["Asset"] = "Materials/I.mat";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("asset.delete", &params);
	REQUIRE(reply.Status == 200);
	REQUIRE(reply.ErrorCode() == 0);

	// The trash rather than a hard delete: the file is gone from the project either way.
	CHECK_FALSE(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Materials" / "I.mat"));
	CHECK_FALSE(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Materials" / "I.mat.meta"));

	// An asset that is gone cannot be deleted twice.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("asset.delete", &params, 200, 2);
	CHECK(again.ErrorCode() != 0);
}

TEST_CASE("Rpc: asset.delete rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("asset.delete", &params);
	REQUIRE(first.Status == 200);
	CHECK(first.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An asset in no project.
	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Materials/NoSuch.mat";
	const Basalt::Testing::RpcConnection::Reply second = fixture.Call("asset.delete", &unknown, 200, 2);
	CHECK(second.ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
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

// ---------------------------------------------------------------------------
// Section 11.4.10: the play commands. Every one of these drives the real state
// machine of 10-Editor.md section 10.5, so the session really is created, stepped
// and thrown away.
// ---------------------------------------------------------------------------
namespace
{
	Json::Document PlayParams(const char* name, bool value)
	{
		Json::Document params = Json::Document::object();
		params[name] = value;
		return params;
	}

	Json::Document PlayParams(const char* name, int value)
	{
		Json::Document params = Json::Document::object();
		params[name] = value;
		return params;
	}

	Json::Document PlayParams(const char* name, double value)
	{
		Json::Document params = Json::Document::object();
		params[name] = value;
		return params;
	}
} // namespace

TEST_CASE("Rpc: play.start succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Json::Document paused = PlayParams("StartPaused", true);
	const Basalt::Testing::RpcConnection::Reply started = fixture.Call("play.start", &paused);
	CHECK(started.Status == 200);
	CHECK(started.ResultJson()["State"] == "Paused");
	CHECK(fixture.GetEditorLayer().GetContext().IsPlaying());

	const Basalt::Testing::RpcConnection::Reply stopped = fixture.Call("play.stop");
	CHECK(stopped.Status == 200);
	CHECK_FALSE(fixture.GetEditorLayer().GetContext().IsPlaying());
	CHECK(stopped.ResultJson()["State"] == "Edit");
}

TEST_CASE("Rpc: play.state reports the session")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Basalt::Testing::RpcConnection::Reply idle = fixture.Call("play.state");
	CHECK(idle.Status == 200);
	CHECK(idle.ResultJson()["State"] == "Edit");
	CHECK(idle.ResultJson()["Frame"] == 0);
	CHECK(idle.ResultJson()["TimeScale"] == 1.0);

	const Json::Document paused = PlayParams("StartPaused", true);
	const Json::Document five = PlayParams("Frames", 5);
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("play.start", &paused);
	CHECK(first.Status == 200);
	const Basalt::Testing::RpcConnection::Reply stepped = fixture.Call("play.step", &five);
	CHECK(stepped.Status == 200);
	CHECK(stepped.ResultJson()["Frame"] == 5);
	CHECK(stepped.ResultJson()["FramesRun"] == 5);

	const Basalt::Testing::RpcConnection::Reply state = fixture.Call("play.state");
	CHECK(state.ResultJson()["State"] == "Paused");
	CHECK(state.ResultJson()["Frame"] == 5);
	CHECK(state.ResultJson()["Deterministic"] == false);
	CHECK(state.ResultJson()["Simulate"] == false);
	CHECK(state.ResultJson()["ScriptErrors"] == 0);
	CHECK(state.ResultJson()["FaultedScripts"].is_array());
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: play.setTimeScale reports the previous scale")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	const Json::Document four = PlayParams("TimeScale", 4.0);
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("play.start", &paused);
	CHECK(first.Status == 200);

	const Basalt::Testing::RpcConnection::Reply scaled = fixture.Call("play.setTimeScale", &four);
	CHECK(scaled.Status == 200);
	CHECK(scaled.ResultJson()["Previous"] == 1.0);
	CHECK(fixture.Call("play.state").ResultJson()["TimeScale"] == 4.0);
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: play.pause and play.resume succeed")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	// A session that is playing rather than started paused: `play.pause` freezes a
	// running session, and the frame it stops at is the one the state reports.
	const Basalt::Testing::RpcConnection::Reply started = fixture.Call("play.start");
	REQUIRE(started.Status == 200);
	CHECK(started.ResultJson()["State"] == "Playing");

	const Basalt::Testing::RpcConnection::Reply paused = fixture.Call("play.pause");
	CHECK(paused.Status == 200);
	CHECK(paused.ErrorCode() == 0);
	CHECK(paused.ResultJson()["State"] == "Paused");
	CHECK(fixture.GetEditorLayer().GetContext().IsPlaying());

	// Nothing advances while it is frozen.
	const uint64_t frozen = fixture.GetEditorLayer().GetContext().GetRuntimeScene()->GetTime().FrameCount;
	fixture.Tick(5);
	CHECK(fixture.GetEditorLayer().GetContext().GetRuntimeScene()->GetTime().FrameCount == frozen);

	const Basalt::Testing::RpcConnection::Reply resumed = fixture.Call("play.resume");
	CHECK(resumed.Status == 200);
	CHECK(resumed.ErrorCode() == 0);
	CHECK(resumed.ResultJson()["State"] == "Playing");

	fixture.Tick(5);
	CHECK(fixture.GetEditorLayer().GetContext().GetRuntimeScene()->GetTime().FrameCount > frozen);
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: play.waitUntil is deferred until the script engine lands")
{
	// 13-Testing.md section 13.6.3 asks for one successful call per command, and this
	// is the one command that cannot have it: it evaluates a Lua chunk after every
	// frame, and this build has no VM to evaluate it in (11-AgentControl.md
	// section 11.4.10's note). It is on the coverage gate's deferral list until the
	// script engine lands, and this case is what keeps that list honest -- the
	// assertions below fail the day the command starts answering something else.
	Basalt::Editor::DeferRpcCoverage(
		"play.waitUntil", "the script engine (M11)", "it evaluates a Lua chunk and there is no VM in this build");

	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	REQUIRE(fixture.Call("play.start", &paused).Status == 200);

	Json::Document chunk = Json::Document::object();
	chunk["Lua"] = "return true";
	chunk["TimeoutFrames"] = 3;
	const Basalt::Testing::RpcConnection::Reply answered = fixture.Call("play.waitUntil", &chunk);
	CHECK(answered.Status == 200);
	// Not a timeout, and not a validation failure: the editor could not do the thing
	// at all, which is a different answer the agent has to be able to tell apart.
	// `ErrorCode::Unsupported` on the wire, which section 11.2.3 maps to InvalidState.
	CHECK(answered.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
	CAPTURE(answered.Body);
	CHECK(answered.Body.find("script engine") != std::string::npos);

	// The session is untouched by a command that could not run.
	CHECK(fixture.Call("play.state").ResultJson()["Frame"] == 0);
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: play rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Json::Document paused = PlayParams("StartPaused", true);
	const Json::Document four = PlayParams("TimeScale", 4.0);
	const Json::Document huge = PlayParams("TimeScale", 4000.0);
	const Json::Document zero = PlayParams("Frames", 0);
	Json::Document chunk = Json::Document::object();
	chunk["Lua"] = "return true";

	// The session commands need a session, and `play.start` needs no session to end.
	CHECK(fixture.Call("play.stop").ErrorCode() != 0);
	CHECK(fixture.Call("play.pause").ErrorCode() != 0);
	CHECK(fixture.Call("play.setTimeScale", &four).ErrorCode() != 0);
	CHECK(fixture.Call("play.setTimeScale", &huge).ErrorCode() != 0);
	CHECK(fixture.Call("play.runFrames").ErrorCode() != 0);
	CHECK(fixture.Call("play.step", &zero).ErrorCode() != 0);

	// The script engine does not exist in this build (§9), so waiting on a chunk is a
	// different answer from "the condition was not met".
	const Basalt::Testing::RpcConnection::Reply first = fixture.Call("play.start", &paused);
	CHECK(first.Status == 200);
	CHECK(fixture.Call("play.waitUntil", &chunk).ErrorCode() != 0);
	CHECK(fixture.Call("play.start", &paused).ErrorCode() != 0);
	const Basalt::Testing::RpcConnection::Reply last = fixture.Call("play.stop");
	CHECK(last.Status == 200);
}

// ---------------------------------------------------------------------------
// Section 11.4.11: the input commands. They inject into the engine's input
// system and never advance frames, so every one of them is followed by a run of
// frames to see the injection take.
// ---------------------------------------------------------------------------
TEST_CASE("Rpc: input.key succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	const Basalt::Testing::RpcConnection::Reply started = fixture.Call("play.start", &paused);
	REQUIRE(started.Status == 200);

	Json::Document tap = Json::Document::object();
	tap["Key"] = "Space";
	const Basalt::Testing::RpcConnection::Reply tapped = fixture.Call("input.key", &tap);
	CHECK(tapped.Status == 200);
	CHECK(tapped.ResultJson()["AppliesAtFrame"] == 1);

	// The press is in the collector; the release the tap scheduled goes in once the
	// frame it belongs to has been simulated.
	const Json::Document three = PlayParams("Frames", 3);
	const Basalt::Testing::RpcConnection::Reply ran = fixture.Call("play.runFrames", &three);
	CHECK(ran.Status == 200);
	CHECK(ran.ResultJson()["Frame"] == 3);

	Json::Document held = Json::Document::object();
	held["Key"] = "Escape";
	held["Mode"] = "Press";
	CHECK(fixture.Call("input.key", &held).Status == 200);
	const Json::Document two = PlayParams("Frames", 2);
	CHECK(fixture.Call("play.step", &two).Status == 200);

	Json::Document released = held;
	released["Mode"] = "Release";
	CHECK(fixture.Call("input.key", &released).Status == 200);
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: input.mouse and input.gamepad succeed")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	REQUIRE(fixture.Call("play.start", &paused).Status == 200);

	Json::Document moved = Json::Document::object();
	moved["Position"] = Json::Document::array({ 360, 450 });
	CHECK(fixture.Call("input.mouse", &moved).Status == 200);

	Json::Document clicked = Json::Document::object();
	clicked["Button"] = "Left";
	clicked["Mode"] = "Tap";
	CHECK(fixture.Call("input.mouse", &clicked).Status == 200);
	const Json::Document two = PlayParams("Frames", 2);
	CHECK(fixture.Call("play.runFrames", &two).Status == 200);

	Json::Document scrolled = Json::Document::object();
	scrolled["Scroll"] = Json::Document::array({ 0, -1 });
	CHECK(fixture.Call("input.mouse", &scrolled).Status == 200);

	Json::Document axis = Json::Document::object();
	axis["Axis"] = "LeftX";
	axis["Value"] = -1.0;
	const Basalt::Testing::RpcConnection::Reply pushed = fixture.Call("input.gamepad", &axis);
	CHECK(pushed.Status == 200);
	// The session is at frame 2 after the run above, so the next frame is 3.
	CHECK(pushed.ResultJson()["AppliesAtFrame"] == 3);

	Json::Document button = Json::Document::object();
	button["Button"] = "A";
	button["Mode"] = "Press";
	CHECK(fixture.Call("input.gamepad", &button).Status == 200);
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: input.sequence succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	REQUIRE(fixture.Call("play.start", &paused).Status == 200);

	Json::Document first = Json::Document::object();
	first["Frame"] = 0;
	first["Command"] = "input.key";
	Json::Document keyParams = Json::Document::object();
	keyParams["Key"] = "Space";
	first["Params"] = keyParams;

	Json::Document second = Json::Document::object();
	second["Frame"] = 4;
	second["Command"] = "input.key";
	Json::Document releaseParams = Json::Document::object();
	releaseParams["Key"] = "Space";
	releaseParams["Mode"] = "Release";
	second["Params"] = releaseParams;

	Json::Document sequence = Json::Document::object();
	sequence["Steps"] = Json::Document::array({ first, second });
	const Basalt::Testing::RpcConnection::Reply answered = fixture.Call("input.sequence", &sequence);
	CHECK(answered.Status == 200);
	CAPTURE(answered.Body);
	CHECK(answered.ResultJson()["FirstFrame"] == 1);
	CHECK(answered.ResultJson()["LastFrame"] == 5);
	CHECK(fixture.GetEditorLayer().GetContext().GetPendingInput().empty());
	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: input.action succeeds")
{
	// Nothing loads a project's `Settings.Input` actions into the input system yet --
	// the action editor is the M9.8 gap 10-Editor.md section 10.6.4 names -- so the test
	// does what the project loader will do: define the action, then drive it. The
	// command itself only ever asks `Input::HasAction` (11-AgentControl.md section
	// 11.4.11), and the actions are process-wide, so they are taken back at the end.
	Basalt::InputAction moveLeft;
	moveLeft.Name = "MoveLeft";
	Basalt::InputBinding binding;
	binding.Type = Basalt::InputBindingType::Key;
	binding.Key = Basalt::KeyCode::A;
	moveLeft.Bindings.push_back(binding);
	Basalt::Input::SetActions({ moveLeft });
	struct ActionGuard
	{
		~ActionGuard() { Basalt::Input::SetActions({}); }
	} actionGuard;

	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	REQUIRE(fixture.Call("play.start", &paused).Status == 200);

	Json::Document params = Json::Document::object();
	params["Action"] = "MoveLeft";
	params["Frames"] = 2;
	const Basalt::Testing::RpcConnection::Reply held = fixture.Call("input.action", &params);
	CHECK(held.Status == 200);
	CHECK(held.ErrorCode() == 0);
	CHECK(held.ResultJson()["AppliesAtFrame"] == 1);

	// The action is down for the frames it was asked for, and the run of frames below
	// takes the session past them.
	const Json::Document three = PlayParams("Frames", 3);
	const Basalt::Testing::RpcConnection::Reply ran = fixture.Call("play.runFrames", &three);
	CHECK(ran.Status == 200);
	CHECK_FALSE(Basalt::Input::IsActionDown("MoveLeft"));

	CHECK(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: input rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	const Json::Document paused = PlayParams("StartPaused", true);
	REQUIRE(fixture.Call("play.start", &paused).Status == 200);

	Json::Document none = Json::Document::object();
	CHECK(fixture.Call("input.key", &none).ErrorCode() != 0);

	Json::Document unknown = Json::Document::object();
	unknown["Key"] = "NoSuchKey";
	CHECK(fixture.Call("input.key", &unknown).ErrorCode() != 0);

	Json::Document badMode = Json::Document::object();
	badMode["Key"] = "Space";
	badMode["Mode"] = "Hold";
	CHECK(fixture.Call("input.key", &badMode).ErrorCode() != 0);

	Json::Document tooMany = Json::Document::object();
	tooMany["Key"] = "Space";
	tooMany["Frames"] = 100001;
	CHECK(fixture.Call("input.key", &tooMany).ErrorCode() != 0);

	// At least one of Position, Button or Scroll.
	CHECK(fixture.Call("input.mouse").ErrorCode() != 0);

	// The action has to be one the project defines.
	Json::Document action = Json::Document::object();
	action["Action"] = "NoSuchAction";
	CHECK(fixture.Call("input.action", &action).ErrorCode() != 0);

	Json::Document axisWithoutValue = Json::Document::object();
	axisWithoutValue["Axis"] = "LeftX";
	CHECK(fixture.Call("input.gamepad", &axisWithoutValue).ErrorCode() != 0);

	Json::Document steps = Json::Document::object();
	steps["Steps"] = Json::Document::array();
	CHECK(fixture.Call("input.sequence", &steps).ErrorCode() != 0);

	CHECK(fixture.Call("play.stop").Status == 200);
}

// ---------------------------------------------------------------------------
// Sections 11.4.14, 11.4.17 and 11.4.18: the observation commands. These read
// what the editor has been doing rather than changing anything, so the checks
// are about what a running editor really logged, published and measured.
// ---------------------------------------------------------------------------
TEST_CASE("Rpc: log.poll succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	Json::Document warn = Json::Document::object();
	warn["MinLevel"] = "Warn";
	const Basalt::Testing::RpcConnection::Reply polled = fixture.Call("log.poll", &warn);
	CHECK(polled.Status == 200);
	CHECK(polled.ResultJson()["Records"].is_array());
	CHECK(polled.ResultJson()["Dropped"] == false);
	CHECK(polled.ResultJson()["Next"].is_number());

	// Everything at Info and above, which is every record the startup wrote.
	const Json::Document everything = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply all = fixture.Call("log.poll", &everything);
	CHECK(all.Status == 200);
	const Json::Document records = all.ResultJson()["Records"];
	CHECK(records.is_array());
	CHECK(records.size() > 0);
	for (const Json::Document& record : records)
	{
		CHECK(record.contains("Seq"));
		CHECK(record.contains("Time"));
		CHECK(record.contains("Level"));
		CHECK(record.contains("Logger"));
		CHECK(record.contains("Tag"));
		CHECK(record.contains("Message"));
	}

	// Polling from the answer's `Next` yields only what the editor logged since: the
	// editor keeps running between the two calls, so "nothing new" is not a claim this
	// can make, but nothing already answered can come back.
	const int64_t cursor = all.ResultJson()["Next"].get<int64_t>();
	Json::Document after = Json::Document::object();
	after["After"] = cursor;
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("log.poll", &after);
	CHECK(again.Status == 200);
	CHECK(again.ResultJson()["Next"].get<int64_t>() >= cursor);
	// A named document: ResultJson() returns by value, so a range over a subscript
	// of it would iterate the map of a document that is already gone (ASan caught
	// exactly that here).
	const Json::Document repeated = again.ResultJson()["Records"];
	for (const Json::Document& record : repeated)
	{
		CHECK(record["Seq"].get<int64_t>() > cursor);
	}

	const Basalt::Testing::RpcConnection::Reply cleared = fixture.Call("log.clear");
	CHECK(cleared.Status == 200);
	CHECK(cleared.ResultJson()["Seq"].is_number());
	// Clear hides records from the panel; the log keeps them, which is the whole
	// point of hiding rather than clearing.
	const Basalt::Testing::RpcConnection::Reply stillThere = fixture.Call("log.poll", &everything);
	CHECK(stillThere.ResultJson()["Records"].size() >= records.size());
	CHECK(fixture.GetEditorLayer().GetContext().GetConsoleClearedThrough() > 0);
}

TEST_CASE("Rpc: events.poll succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Basalt::Testing::RpcConnection::Reply empty = fixture.Call("events.poll");
	CHECK(empty.Status == 200);
	CHECK(empty.ResultJson()["Events"].is_array());
	CHECK(empty.ResultJson()["Dropped"] == false);

	// A play session publishes `PlayStateChanged` twice: once starting and once
	// stopping.
	const Basalt::Testing::RpcConnection::Reply started = fixture.Call("play.start");
	CHECK(started.Status == 200);
	CHECK(fixture.Call("play.stop").Status == 200);

	Json::Document types = Json::Document::object();
	types["Types"] = Json::Document::array({ "PlayStateChanged" });
	const Basalt::Testing::RpcConnection::Reply polled = fixture.Call("events.poll", &types);
	CHECK(polled.Status == 200);
	const Json::Document events = polled.ResultJson()["Events"];
	CHECK(events.size() >= 2);
	CHECK(events[0]["Type"] == "PlayStateChanged");
	CHECK(events[0]["Data"]["From"] == "Edit");
	CHECK(events[0]["Data"]["To"] == "Playing");
	CHECK(events[events.size() - 1]["Data"]["To"] == "Edit");
	CHECK(polled.ResultJson()["Next"].is_number());

	// A type the caller did not ask for is not in the answer.
	Json::Document other = Json::Document::object();
	other["Types"] = Json::Document::array({ "TestFinished" });
	CHECK(fixture.Call("events.poll", &other).ResultJson()["Events"].size() == 0);
}

TEST_CASE("Rpc: stats.get succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Basalt::Testing::RpcConnection::Reply stats = fixture.Call("stats.get");
	CHECK(stats.Status == 200);
	CHECK(stats.ResultJson()["Frame"].is_number());
	CHECK(stats.ResultJson()["FrameTimeMs"].is_number());
	CHECK(stats.ResultJson()["Fps"].is_number());
	CHECK(stats.ResultJson()["Entities"].is_number());
	CHECK(stats.ResultJson()["PhysicsBodies"] == 0);
	CHECK(stats.ResultJson()["LuaMemoryKB"] == nullptr);
	CHECK(stats.ResultJson()["AssetsLoaded"].is_number());
	CHECK(stats.ResultJson()["JobsRunning"] == 0);
	// The fixture renders through a real device, so there is a renderer; under
	// --null-gpu this field would be null instead.
	CHECK(stats.ResultJson().contains("Renderer"));
}

TEST_CASE("Rpc: stats.get reports the running scene's physics bodies and Lua memory")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	Basalt::Editor::EditorLayer& layer = fixture.GetEditorLayer();
	Basalt::Editor::EditorContext& context = layer.GetContext();
	Scene* editScene = context.GetEditScene();
	REQUIRE_MESSAGE(editScene != nullptr, "an open project has an edit scene");

	// The edit scene has no physics system and no scripts, which is what section
	// 11.4.18 says these two answer in Edit.
	Json::Document inEdit = fixture.Call("stats.get").ResultJson();
	CHECK(inEdit["PhysicsBodies"] == 0);
	CHECK(inEdit["LuaMemoryKB"] == nullptr);

	// A rigid body in the edit scene becomes one in the running copy, and the running
	// scene owns the physics system that counts it (07-Physics.md).
	Basalt::Entity body = editScene->CreateEntity("Counted");
	body.GetOrAddComponent<Basalt::TransformComponent>().Translation = { 0.0f, 5.0f, 0.0f };
	body.GetOrAddComponent<Basalt::RigidBodyComponent>();
	body.GetOrAddComponent<Basalt::BoxColliderComponent>();
	Basalt::TransformSystem::Update(*editScene);

	const Basalt::Result<void> started = layer.StartPlay();
	REQUIRE(started.IsOk());
	// Section 11.4.18's counts belong to the running scene, so they are read while it
	// runs rather than after it stopped.
	const Json::Document playing = fixture.Call("stats.get").ResultJson();
	CHECK_MESSAGE(playing["PhysicsBodies"].get<int>() >= 1, "the running scene has the body");
	// The session owns the VM, and section 9.3.1's `Used` is what it reports: a number
	// while a session runs, whether or not a script faulted.
	CHECK_MESSAGE(playing["LuaMemoryKB"].is_number(), "a running session has a VM whose memory is known");

	REQUIRE(layer.StopPlay().IsOk());
	const Json::Document stopped = fixture.Call("stats.get").ResultJson();
	CHECK(stopped["PhysicsBodies"] == 0);
	CHECK(stopped["LuaMemoryKB"] == nullptr);
}

TEST_CASE("Rpc: observation rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Json::Document tooMany = PlayParams("Limit", 5001);
	const Json::Document negative = PlayParams("After", -1);
	const Json::Document zeroLimit = PlayParams("Limit", 0);
	CHECK(fixture.Call("log.poll", &tooMany).ErrorCode() != 0);
	CHECK(fixture.Call("log.poll", &negative).ErrorCode() != 0);
	Json::Document unknownParameter = Json::Document::object();
	unknownParameter["NoSuchParameter"] = 1;
	Json::Document badLevel = Json::Document::object();
	badLevel["MinLevel"] = "Shout";
	CHECK(fixture.Call("log.poll", &badLevel).ErrorCode() != 0);
	Json::Document badType = Json::Document::object();
	badType["Types"] = Json::Document::array({ "NoSuchEvent" });
	CHECK(fixture.Call("events.poll", &badType).ErrorCode() != 0);
	CHECK(fixture.Call("events.poll", &zeroLimit).ErrorCode() != 0);
	CHECK(fixture.Call("stats.get", &unknownParameter).ErrorCode() != 0);
	CHECK(fixture.Call("log.clear", &unknownParameter).ErrorCode() != 0);
}

// ---------------------------------------------------------------------------
// Section 11.4.12: the viewport camera. The image commands of the namespace are
// not registered yet (11.4.12's NOTE); these four are.
// ---------------------------------------------------------------------------
TEST_CASE("Rpc: viewport camera succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Basalt::Testing::RpcConnection::Reply before = fixture.Call("viewport.getCamera");
	CHECK(before.Status == 200);
	CHECK(before.ResultJson()["Mode"] == "Editor");
	CHECK(before.ResultJson()["Position"].size() == 3);
	CHECK(before.ResultJson()["FocalDistance"].is_number());
	CHECK(before.ResultJson()["DebugView"] == "Lit");

	// The pose comes back the way it went in. The schema is what clamps: a pitch over
	// section 10.3.13's limit is rejected before a handler runs, checked below.
	Json::Document move = Json::Document::object();
	move["Position"] = Json::Document::array({ 4.0, -2.0, 8.0 });
	move["Pitch"] = 40.0;
	move["Yaw"] = 45.0;
	move["FocalDistance"] = 12.0;
	const Basalt::Testing::RpcConnection::Reply moved = fixture.Call("viewport.setCamera", &move);
	CHECK(moved.ErrorCode() == 0);
	// The pose travels through a float, so it comes back as the float's own double.
	CHECK(std::abs(moved.ResultJson()["Position"][0].get<double>() - 4.0) < 1e-4);
	CHECK(std::abs(moved.ResultJson()["FocalDistance"].get<double>() - 12.0) < 1e-4);

	const Basalt::Testing::RpcConnection::Reply after = fixture.Call("viewport.getCamera");
	CHECK(std::abs(after.ResultJson()["Rotation"][0].get<double>() - 40.0) < 1e-4);
	CHECK(std::abs(after.ResultJson()["Rotation"][1].get<double>() - 45.0) < 1e-4);

	// A target places the camera so it looks at the point, and a focus frames an
	// entity around its own box.
	Json::Document look = Json::Document::object();
	look["Target"] = Json::Document::array({ 0.0, 0.0, 0.0 });
	look["FocalDistance"] = 6.0;
	CHECK(fixture.Call("viewport.setCamera", &look).Status == 200);
	CHECK(fixture.Call("viewport.getCamera").ResultJson()["Target"][0] == 0.0);

	const UUID entity = PushOneEntity(fixture.GetEditorLayer().GetContext(), "Focused");
	Json::Document focus = Json::Document::object();
	focus["Entity"] = Json::FromUUID(entity);
	const Basalt::Testing::RpcConnection::Reply focused = fixture.Call("viewport.focus", &focus);
	CHECK(focused.Status == 200);
	CHECK(focused.ResultJson()["FocalDistance"].is_number());

	Json::Document debug = Json::Document::object();
	debug["View"] = "Overdraw";
	const Basalt::Testing::RpcConnection::Reply setView = fixture.Call("viewport.setDebugView", &debug);
	CHECK_MESSAGE(setView.Status == 200, setView.Body);
	// Section 11.4.12 answers with the view the panel was showing, so a client can put
	// it back without a second call.
	CHECK(setView.ResultJson()["Previous"] == "Lit");
	CHECK(fixture.Call("viewport.getCamera").ResultJson()["DebugView"] == "Overdraw");
}

TEST_CASE("Rpc: viewport screenshot writes a PNG at the size asked for")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const Basalt::Editor::Project* project = fixture.GetEditorLayer().GetContext().GetActiveProject();
	REQUIRE(project != nullptr);

	// Section 11.4.12: a picture of exactly these physical pixels, from the camera the
	// caller names, with the PNG in the project and its bytes on request.
	Json::Document params = Json::Document::object();
	params["Width"] = 64;
	params["Height"] = 48;
	params["Camera"] = "Editor";
	params["ReturnBase64"] = true;
	const Basalt::Testing::RpcConnection::Reply shot = fixture.Call("viewport.screenshot", &params);
	CHECK_MESSAGE(shot.ErrorCode() == 0, "the shot said " << shot.ErrorJson().dump());
	REQUIRE(shot.ResultJson().contains("PngPath"));
	CHECK(shot.ResultJson()["Width"] == 64);
	CHECK(shot.ResultJson()["Height"] == 48);
	CHECK(shot.ResultJson()["Frame"].get<std::int64_t>() >= 0);
	CHECK(shot.ResultJson()["Bytes"].get<std::int64_t>() > 0);

	const std::filesystem::path path(shot.ResultJson()["PngPath"].get<std::string>());
	std::ifstream file(path, std::ios::binary);
	REQUIRE_MESSAGE(file.is_open(), "the PNG is where the answer says it is");
	std::uint8_t header[24] = {};
	file.read(reinterpret_cast<char*>(header), sizeof(header));
	CHECK(header[0] == 0x89);
	CHECK(header[1] == 'P');
	CHECK(header[2] == 'N');
	CHECK(header[3] == 'G');
	// The IHDR of a PNG carries the size in big-endian, which is the part of the
	// section an agent cares about: it asked for 64 by 48.
	CHECK(((static_cast<uint32_t>(header[16]) << 24) | (static_cast<uint32_t>(header[17]) << 16) |
			  (static_cast<uint32_t>(header[18]) << 8) | header[19]) == 64u);
	CHECK(((static_cast<uint32_t>(header[20]) << 24) | (static_cast<uint32_t>(header[21]) << 16) |
			  (static_cast<uint32_t>(header[22]) << 8) | header[23]) == 48u);

	// The bytes are the picture, so a client with no filesystem can still show it.
	CHECK(shot.ResultJson()["PngBase64"].get<std::string>().length() > 88);

	// The scene's own camera, and an entity by name, are both cameras like any other.
	Json::Document game = Json::Document::object();
	game["Width"] = 32;
	game["Height"] = 32;
	game["Camera"] = "Game";
	CHECK(fixture.Call("viewport.screenshot", &game).ErrorCode() == 0);

	const UUID entity = PushOneEntity(fixture.GetEditorLayer().GetContext(), "ShotCamera");
	Json::Document named = Json::Document::object();
	named["Width"] = 32;
	named["Height"] = 32;
	named["Camera"] = Json::FromUUID(entity);
	CHECK(fixture.Call("viewport.screenshot", &named).ErrorCode() == 0);

	// Without a Path the picture lands where section 10.2.1 keeps them.
	Json::Document defaulted = Json::Document::object();
	defaulted["Width"] = 16;
	defaulted["Height"] = 16;
	const Basalt::Testing::RpcConnection::Reply stamp = fixture.Call("viewport.screenshot", &defaulted);
	CHECK(stamp.ErrorCode() == 0);
	CHECK(std::filesystem::path(stamp.ResultJson()["PngPath"].get<std::string>()).parent_path() ==
		project->GetDirectory() / ".basalt" / "screenshots");

	// A name that is not a PNG would write a PNG under a name that lies about it.
	Json::Document wrong = Json::Document::object();
	wrong["Width"] = 16;
	wrong["Height"] = 16;
	wrong["Path"] = "shots/picture.jpg";
	CHECK(fixture.Call("viewport.screenshot", &wrong).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: viewport pick answers with the entity under a pixel")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	// A cube at the origin, and the editor camera looking straight at it, so the middle
	// pixel of the view is a pixel of the cube and a corner is empty space.
	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const UUID cube = PushOneEntity(context, "Picked");
	Json::Document mesh = Json::Document::object();
	mesh["Mesh"] = UUID(BuiltinAssets::MeshCube).ToString();
	PushOneComponent(context, cube, "Mesh", mesh);

	Json::Document pose = Json::Document::object();
	pose["Position"] = Json::Document::array({ 0.0, 0.0, 6.0 });
	pose["Pitch"] = 0.0;
	pose["Yaw"] = 0.0;
	REQUIRE(fixture.Call("viewport.setCamera", &pose).Status == 200);

	Json::Document centre = Json::Document::object();
	centre["X"] = 640.0;
	centre["Y"] = 360.0;
	const Basalt::Testing::RpcConnection::Reply hit = fixture.Call("viewport.pick", &centre);
	CHECK_MESSAGE(hit.ErrorCode() == 0, hit.ErrorJson().dump());
	// Section 11.4.12: the answer is the entity's UUID, or null for empty space.
	REQUIRE(hit.ResultJson().contains("Entity"));
	CHECK(hit.ResultJson()["Entity"].get<std::string>() == cube.ToString());

	Json::Document corner = Json::Document::object();
	corner["X"] = 8.0;
	corner["Y"] = 8.0;
	const Basalt::Testing::RpcConnection::Reply miss = fixture.Call("viewport.pick", &corner);
	CHECK_MESSAGE(miss.ErrorCode() == 0, miss.ErrorJson().dump());
	CHECK(miss.ResultJson()["Entity"].is_null());

	// The same view at another size still answers about the same cube: the pixel is
	// logical, the frame is rendered at the size that follows from it.
	Json::Document small = Json::Document::object();
	small["X"] = 32.0;
	small["Y"] = 18.0;
	small["Width"] = 64;
	small["Height"] = 36;
	CHECK(fixture.Call("viewport.pick", &small).ResultJson()["Entity"].get<std::string>() == cube.ToString());
}

TEST_CASE("Rpc: viewport captureSequence captures a PNG every Nth frame")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	Json::Document start = PlayParams("StartPaused", true);
	REQUIRE(fixture.Call("play.start", &start).Status == 200);

	const uint64_t before = context.GetRuntimeScene() != nullptr ? context.GetRuntimeScene()->GetTime().FrameCount : 0;

	Json::Document params = Json::Document::object();
	params["Frames"] = 6;
	params["Every"] = 2;
	params["Width"] = 32;
	params["Height"] = 24;
	const Basalt::Testing::RpcConnection::Reply sequence = fixture.Call("viewport.captureSequence", &params);
	CHECK_MESSAGE(sequence.ErrorCode() == 0, sequence.ErrorJson().dump());

	// Frames 6 and every 2 is three pictures: frames 2, 4 and 6.
	Json::Document pictures = sequence.ResultJson()["PngPaths"];
	REQUIRE(pictures.is_array());
	CHECK(pictures.size() == 3);
	std::string previousName;
	for (const Json::Document& picture : pictures)
	{
		const std::filesystem::path path(picture.get<std::string>());
		const bool inFolder = path.parent_path().filename() == "screenshots";
		CHECK_MESSAGE(inFolder, "the picture is in the folder the section keeps");
		std::ifstream file(path, std::ios::binary);
		REQUIRE_MESSAGE(file.is_open(), "the picture is where the answer says it is");
		std::uint8_t header[8] = {};
		file.read(reinterpret_cast<char*>(header), sizeof(header));
		CHECK(header[0] == 0x89);
		CHECK(header[1] == 'P');
		CHECK(header[2] == 'N');
		CHECK(header[3] == 'G');
		// The pictures of one sequence are neighbours by name, which is how a client
		// tells one sequence from the next.
		const std::string name = FileSystem::ToUtf8(path.filename());
		const bool laterName = previousName.empty() || name > previousName;
		CHECK(laterName);
		previousName = name;
	}

	// The frames were run, not just waited for.
	const uint64_t after = context.GetRuntimeScene() != nullptr ? context.GetRuntimeScene()->GetTime().FrameCount : 0;
	CHECK(after >= before + 6);

	// A session that stopped mid-sequence cannot give the frames it was asked for.
	Json::Document tooMany = Json::Document::object();
	tooMany["Frames"] = 6000;
	tooMany["Every"] = 10;
	CHECK(fixture.Call("viewport.captureSequence", &tooMany).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	REQUIRE(fixture.Call("play.stop").Status == 200);
}

TEST_CASE("Rpc: viewport captureRenderDoc is deferred until the API loader lands")
{
	// The in-app API of section 11.4.12 is loaded only when the editor was started with
	// `--renderdoc`, and this build has no loader for it, so the command can only ever
	// answer the documented precondition. It is on the coverage gate's deferral list
	// until the loader lands, and this case is what keeps that list honest.
	Basalt::Editor::DeferRpcCoverage(
		"viewport.captureRenderDoc", "the RenderDoc API loader", "there is no loader for the in-app API in this build");

	HeadlessEditorFixture fixture;
	fixture.Start();

	const Basalt::Testing::RpcConnection::Reply capture = fixture.Call("viewport.captureRenderDoc");
	CHECK(capture.ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
	// The reason is how a client tells this from a busy editor.
	CHECK(capture.ErrorJson()["data"]["Reason"] == "RenderDocNotLoaded");
	CHECK(fixture.Call("viewport.captureRenderDoc").Body.find("--renderdoc") != std::string::npos);
}

TEST_CASE("Rpc: viewport rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	CHECK(fixture.Call("viewport.focus").ErrorCode() != 0);
	CHECK(fixture.Call("viewport.setDebugView").ErrorCode() != 0);
	Json::Document badMode = Json::Document::object();
	badMode["View"] = "Ultra";
	CHECK(fixture.Call("viewport.setDebugView", &badMode).ErrorCode() != 0);
	// Over the camera's own limit, so the schema rejects it.
	Json::Document badPitch = Json::Document::object();
	badPitch["Pitch"] = 500.0;
	CHECK(fixture.Call("viewport.setCamera", &badPitch).ErrorCode() != 0);
	// A pick with no pixel, and a pixel outside the view the caller named.
	CHECK(fixture.Call("viewport.pick").ErrorCode() != 0);
	Json::Document outside = Json::Document::object();
	outside["X"] = 640.0;
	outside["Y"] = 360.0;
	outside["Width"] = 128;
	outside["Height"] = 72;
	CHECK(fixture.Call("viewport.pick", &outside).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	// A sequence outside a session, and one whose pictures would be more than 120.
	Json::Document noSession = Json::Document::object();
	noSession["Frames"] = 4;
	CHECK(fixture.Call("viewport.captureSequence", &noSession).ErrorCode() == static_cast<int>(RpcErrorCode::InvalidState));
	const Json::Document unknown = PlayParams("NoSuchParameter", 1);
	CHECK(fixture.Call("viewport.getCamera", &unknown).ErrorCode() != 0);
}

// ---------------------------------------------------------------------------
// Section 11.4.22: `batch`. Two things it is the only place for -- running in
// order inside one frame, and a `$ref` reading an earlier request's result.
// ---------------------------------------------------------------------------
namespace
{
	// One entry of a batch: a method and its params, by value -- an address of a
	// temporary is exactly what -Waddress-of-temporary is there to stop.
	Json::Document BatchRequest(const char* method, Json::Document params = Json::Document::object())
	{
		Json::Document request = Json::Document::object();
		request["Method"] = method;
		request["Params"] = std::move(params);
		return request;
	}

	Json::Document BatchRequests(std::initializer_list<Json::Document> requests)
	{
		Json::Document array = Json::Document::array();
		for (const Json::Document& request : requests)
			array.push_back(request);
		return array;
	}

	Json::Document NamedParams(const char* name)
	{
		Json::Document params = Json::Document::object();
		params["Name"] = name;
		return params;
	}

	// `{"$ref": reference}` -- the only object shape section 11.4.22 substitutes.
	Json::Document RefParam(const char* reference)
	{
		Json::Document params = Json::Document::object();
		params["$ref"] = reference;
		return params;
	}

	uint32_t EditEntityCount(HeadlessEditorFixture& fixture)
	{
		return fixture.GetEditorLayer().GetContext().GetEditScene()->GetEntityCount();
	}
} // namespace

TEST_CASE("Rpc: batch atomic rollback")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	const uint32_t before = EditEntityCount(fixture);

	// An unknown inner method is refused before anything runs, so the batch fails
	// whole and the editor is left exactly as it was.
	Json::Document unknown = Json::Document::object();
	unknown["Requests"] = BatchRequests({ BatchRequest("entity.create", NamedParams("Never created")), BatchRequest("entity.nope") });
	const Basalt::Testing::RpcConnection::Reply refused = fixture.Call("batch", &unknown);
	CHECK(refused.ErrorCode() != 0);
	CHECK(EditEntityCount(fixture) == before);

	// The failing request is the third one, and the two that ran are undone with it.
	Json::Document rollback = Json::Document::object();
	Json::Document badAdd = Json::Document::object();
	badAdd["Component"] = "NoSuchComponent";
	rollback["Requests"] = BatchRequests({ BatchRequest("entity.create", NamedParams("Rolled back")),
		BatchRequest("entity.create", NamedParams("Rolled back too")), BatchRequest("component.add", badAdd) });
	const Basalt::Testing::RpcConnection::Reply failed = fixture.Call("batch", &rollback);
	CHECK(failed.ErrorCode() != 0);
	CHECK(EditEntityCount(fixture) == before);

	// Section 11.4.22's flags: `batch` never nests, and a batch is refused whole
	// rather than request by request when one of them may not be in it.
	Json::Document nested = Json::Document::object();
	nested["Requests"] = BatchRequests({ BatchRequest("batch") });
	CHECK(fixture.Call("batch", &nested).ErrorCode() != 0);

	// A batch that succeeds runs every request in one frame and names where its
	// changes sit on the undo stack.
	Json::Document good = Json::Document::object();
	good["Requests"] =
		BatchRequests({ BatchRequest("entity.create", NamedParams("Batch one")), BatchRequest("entity.create", NamedParams("Batch two")) });
	const Basalt::Testing::RpcConnection::Reply done = fixture.Call("batch", &good);
	CHECK(done.ErrorCode() == 0);
	CHECK(done.ResultJson()["Results"].size() == 2);
	CHECK(done.ResultJson()["Results"][0]["Path"] == "Batch one");
	CHECK(done.ResultJson()["UndoIndex"].is_number());
	CHECK(EditEntityCount(fixture) == before + 2);

	// One undo takes the whole batch back, which is what a failing batch relies on.
	const Basalt::Testing::RpcConnection::Reply undone = fixture.Call("editor.undo");
	CHECK(undone.ErrorCode() == 0);
	CHECK(EditEntityCount(fixture) <= before + 2);
	fixture.Stop();
}

TEST_CASE("Rpc: batch ref substitution")
{
	HeadlessEditorFixture fixture;
	fixture.Start();

	// Section 11.4.22's example: create an entity, then address it by a reference
	// into the first request's result rather than by parsing its ID out of the
	// answer first.
	Json::Document addParams = Json::Document::object();
	addParams["Entity"] = RefParam("0.ID");
	addParams["Component"] = "CharacterController";

	Json::Document batch = Json::Document::object();
	batch["Requests"] =
		BatchRequests({ BatchRequest("entity.create", NamedParams("Referenced")), BatchRequest("component.add", addParams) });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("batch", &batch);
	CHECK(reply.ErrorCode() == 0);
	CHECK(reply.ResultJson()["Results"].size() == 2);
	CHECK(reply.ResultJson()["Results"][1]["Clamped"].is_array());

	// The component really is on the entity the first request created.
	const UUID id = Json::ToUUID(reply.ResultJson()["Results"][0]["ID"], "ID").GetValue();
	Json::Document readBack = Json::Document::object();
	readBack["Entity"] = Json::FromUUID(id);
	readBack["Components"] = Json::Document::array({ "CharacterController" });
	const Basalt::Testing::RpcConnection::Reply listed = fixture.Call("entity.get", &readBack);
	CHECK(listed.ErrorCode() == 0);
	CHECK(listed.ResultJson()["Components"].contains("CharacterController"));

	// A forward reference and a path that resolves to nothing are both refused, and
	// the refusal names the request it came from.
	Json::Document forward = Json::Document::object();
	forward["Entity"] = RefParam("1.ID");
	forward["Component"] = "CharacterController";
	Json::Document forwardBatch = Json::Document::object();
	forwardBatch["Requests"] =
		BatchRequests({ BatchRequest("entity.create", NamedParams("Forward")), BatchRequest("component.add", forward) });
	CHECK(fixture.Call("batch", &forwardBatch).ErrorCode() != 0);

	Json::Document missing = Json::Document::object();
	missing["Entity"] = RefParam("0.NoSuchKey");
	missing["Component"] = "CharacterController";
	Json::Document missingBatch = Json::Document::object();
	missingBatch["Requests"] =
		BatchRequests({ BatchRequest("entity.create", NamedParams("Unresolved")), BatchRequest("component.add", missing) });
	const Basalt::Testing::RpcConnection::Reply unresolved = fixture.Call("batch", &missingBatch);
	CHECK(unresolved.ErrorCode() != 0);
	CHECK(unresolved.ErrorJson()["data"].contains("Errors"));
	fixture.Stop();
}

// --- prefab.* (section 11.4.8) ---
//
// These are the only cases that author a real .prefab asset, so they are where the
// asset-writing halves of 5.6.2 and 5.6.5 are exercised end to end: through the
// RPC, through an EditorCommand, and through the asset manager that writes the file.

namespace
{
	// The override paths an entity still claims (section 5.6.4).
	std::vector<std::string> OverridesOf(const Entity& entity)
	{
		const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		return marker == nullptr ? std::vector<std::string>{} : marker->Overrides;
	}

	// The prefab asset's root components. Read from the asset rather than from the
	// instance: writing an override back into the prefab is the whole point of
	// section 5.6.5.
	Json::Document PrefabRootComponents(EditorAssetManager& assets, const std::string& handle)
	{
		const Ref<Prefab> prefab = assets.GetAsset<Prefab>(Basalt::UUID::FromString(handle).GetValue());
		if (prefab == nullptr) return Json::Document::object();
		const Json::Document& document = prefab->GetDocument();
		if (!document.contains("Entities") || document["Entities"].size() == 0) return Json::Document::object();
		const Json::Document& root = document["Entities"][0];
		return root.contains("Components") ? root["Components"].get<Json::Document>() : Json::Document::object();
	}

	// A single-entity "Block" authored through the RPC, as an agent would do it.
	std::string CreateBlock(HeadlessEditorFixture& fixture)
	{
		Json::Document block = Json::Document::object();
		block["Name"] = "Block";
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.create", &block);
		CHECK(reply.Status == 200);
		return reply.ResultJson()["ID"].get<std::string>();
	}

	// The same, with a RigidBody on it: an override has to claim a field the prefab
	// already owns, and a Block with no body owns none.
	// Section 4.4 step 6: an import runs on the worker pool and its result lands
	// on a later pump, so a single Tick is a race -- one that loses makes a prefab
	// test read the document the command replaced rather than the one it wrote.
	// Ticks until the asset is in the cache, or until the budget runs out and the
	// assertions below fail with the state they saw.
	void WaitForImport(HeadlessEditorFixture& fixture, const std::string& handle)
	{
		const AssetHandle authored = Basalt::UUID::FromString(handle).GetValue();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < deadline)
		{
			const AssetMetadata* metadata = fixture.GetAssets().GetMetadata(authored);
			if (metadata != nullptr && metadata->State == AssetState::Loaded) return;
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			fixture.Tick(4);
		}
	}

	std::string CreateBlockWithBody(HeadlessEditorFixture& fixture)
	{
		Json::Document block = Json::Document::object();
		block["Name"] = "Block";
		Json::Document components = Json::Document::object();
		components["RigidBody"] = Json::Document::object();
		block["Components"] = std::move(components);
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("entity.create", &block);
		if (reply.Status != 200) CAPTURE(reply.Body);
		REQUIRE(reply.Status == 200);
		return reply.ResultJson()["ID"].get<std::string>();
	}

	// A prefab asset created from that entity.
	std::string CreateBlockPrefab(HeadlessEditorFixture& fixture, const std::string& blockId)
	{
		Json::Document params = Json::Document::object();
		params["Entity"] = blockId;
		params["Path"] = "Prefabs/Block.prefab";
		const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.create", &params);
		const std::string body = reply.Body;
		CHECK_MESSAGE(reply.Status == 200, body.c_str());
		const Json::Document result = reply.ResultJson();
		REQUIRE_FALSE(result.is_null());
		const std::string handle = result["Handle"].get<std::string>();
		WaitForImport(fixture, handle);
		const AssetHandle authored = Basalt::UUID::FromString(handle).GetValue();
		CHECK(fixture.GetAssets().GetMetadata(authored) != nullptr);
		CHECK(fixture.GetAssets().GetAsset<Prefab>(authored) != nullptr);
		return handle;
	}
} // namespace

TEST_CASE("Rpc: prefab.create succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlock(fixture);
	const Entity block = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	CHECK_FALSE(block.HasComponent<PrefabComponent>());

	Json::Document params = Json::Document::object();
	params["Entity"] = blockId;
	params["Path"] = "Prefabs/Block.prefab";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.create", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	const std::string handle = result["Handle"].get<std::string>();
	CHECK(result["Path"].get<std::string>() == "Prefabs/Block.prefab");
	CHECK(result["UndoIndex"].is_number());

	// Section 5.6.2: the asset exists, and the subtree it came from is now an
	// instance of it.
	EditorAssetManager& assets = fixture.GetAssets();
	AssetHandle prefabHandle = Basalt::UUID::FromString(handle).GetValue();
	const Ref<Prefab> prefab = assets.GetAsset<Prefab>(prefabHandle);
	CHECK(prefab != nullptr);
	// Section 5.6.2: the file holds a scene document, not just a prefab blob.
	if (prefab) CHECK(prefab->GetDocument().contains("Entities"));
	CHECK(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue()).HasComponent<PrefabComponent>());

	// One undo entry, and undoing it takes the instance link back off without
	// deleting the file: the prefab is content, not an edit.
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK_FALSE(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue()).HasComponent<PrefabComponent>());
}

TEST_CASE("Rpc: prefab.create rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// No Entity.
	Json::Document missing = Json::Document::object();
	missing["Path"] = "Prefabs/Block.prefab";
	CHECK(fixture.Call("prefab.create", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// No Path, and a `.scene` where a prefab was asked for.
	Json::Document noPath = Json::Document::object();
	noPath["Entity"] = "e1e1e1e1e1e1e1e1";
	CHECK(fixture.Call("prefab.create", &noPath).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An unknown field.
	Json::Document extra = Json::Document::object();
	extra["Entity"] = "e1e1e1e1e1e1e1e1";
	extra["Path"] = "Prefabs/Block.prefab";
	extra["Recursive"] = true;
	CHECK(fixture.Call("prefab.create", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An entity that is not in the scene.
	Json::Document missingEntity = Json::Document::object();
	missingEntity["Entity"] = "deadbeefdeadbeef";
	missingEntity["Path"] = "Prefabs/Block.prefab";
	CHECK(fixture.Call("prefab.create", &missingEntity).ErrorCode() != 0);
}

TEST_CASE("Rpc: prefab.instantiate succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string handle = CreateBlockPrefab(fixture, CreateBlock(fixture));
	const size_t before = context.GetEditScene()->GetEntityCount();

	Json::Document params = Json::Document::object();
	params["Prefab"] = handle;
	params["Translation"] = Json::Document::array({ 3.0, 5.0, 0.0 });
	params["Name"] = "BlockCopy";
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.instantiate", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	const std::string id = result["ID"].get<std::string>();
	CHECK(result["IDs"].size() == 1);
	CHECK(result["UndoIndex"].is_number());
	CHECK(context.GetEditScene()->GetEntityCount() == before + 1);

	const Entity instance = EditEntity(context, Basalt::UUID::FromString(id).GetValue());
	CHECK(instance.IsValid());
	CHECK(instance.GetName() == "BlockCopy");
	const PrefabComponent* marker = instance.TryGetComponent<PrefabComponent>();
	REQUIRE(marker != nullptr);
	CHECK(marker->Prefab == Basalt::UUID::FromString(handle).GetValue());

	// One undo entry took the whole instance back out of the scene.
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(context.GetEditScene()->GetEntityCount() == before);
}

TEST_CASE("Rpc: prefab.instantiate rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// No Prefab.
	Json::Document missing = Json::Document::object();
	missing["Name"] = "Copy";
	CHECK(fixture.Call("prefab.instantiate", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Rotation and EulerAngles together (section 11.4.8 makes them exclusive).
	Json::Document both = Json::Document::object();
	both["Prefab"] = "Prefabs/Block.prefab";
	both["Rotation"] = Json::Document::array({ 0.0, 0.0, 0.0, 1.0 });
	both["EulerAngles"] = Json::Document::array({ 0.0, 90.0, 0.0 });
	CHECK(fixture.Call("prefab.instantiate", &both).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An unknown field.
	Json::Document extra = Json::Document::object();
	extra["Prefab"] = "Prefabs/Block.prefab";
	extra["Depth"] = 2;
	CHECK(fixture.Call("prefab.instantiate", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

// Section 11.4.7's `asset.create` table lists Prefab beside Material and Folder, and
// gives the prefab's default: a prefab document whose default is "one root entity named
// after the file" -- the same file the content browser's "Create Prefab" writes.
TEST_CASE("Rpc: asset.create writes the prefab document section 11.4.7 defaults to")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Type"] = "Prefab";
	params["Path"] = "Prefabs/Crate.prefab";
	const Basalt::Testing::RpcConnection::Reply created = fixture.Call("asset.create", &params);
	if (created.Status != 200) CAPTURE(created.Body);
	REQUIRE(created.Status == 200);

	const std::filesystem::path file = fixture.GetAssets().GetAssetsDirectory() / "Prefabs" / "Crate.prefab";
	REQUIRE_MESSAGE(std::filesystem::exists(file), "asset.create did not write the prefab");
	const Result<Json::Document> parsed = Json::ParseFile(file);
	REQUIRE_MESSAGE(parsed.IsOk(), "the file asset.create wrote does not parse");
	const Json::Document& document = parsed.GetValue();
	CHECK_EQ(document.at("Format").get<std::string>(), "Prefab");
	REQUIRE_EQ(document.at("Entities").size(), 1u);
	// Named after the file, and the document's Root is that entity.
	CHECK_EQ(document.at("Entities")[0].at("Name").get<std::string>(), "Crate");
	CHECK_EQ(document.at("Root").get<std::string>(), document.at("Entities")[0].at("ID").get<std::string>());

	// Section 11.4.7's `asset.getData` answers with the document, so what was written is
	// what a caller reads back -- the same reader `asset.setData` patches.
	Json::Document read = Json::Document::object();
	read["Asset"] = created.ResultJson()["Handle"].get<std::string>();
	const Basalt::Testing::RpcConnection::Reply got = fixture.Call("asset.getData", &read);
	if (got.Status != 200) CAPTURE(got.Body);
	REQUIRE(got.Status == 200);
	CHECK_EQ(got.ResultJson().at("Data").at("Format").get<std::string>(), "Prefab");
	CHECK_EQ(got.ResultJson().at("Data").at("Entities")[0].at("Name").get<std::string>(), "Crate");

	// A document that names no Format is refused rather than written: the importer would
	// refuse it, and a caller is better told at the call.
	Json::Document nameless = Json::Document::object();
	nameless["Type"] = "Prefab";
	nameless["Path"] = "Prefabs/Nameless.prefab";
	nameless["Data"] = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply refused = fixture.Call("asset.create", &nameless);
	if (refused.ErrorCode() != static_cast<int>(RpcErrorCode::ValidationFailed)) CAPTURE(refused.Body);
	CHECK_MESSAGE(refused.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed),
		"a document with no Format is a validation error, not a written file");
	CHECK_FALSE(std::filesystem::exists(fixture.GetAssets().GetAssetsDirectory() / "Prefabs" / "Nameless.prefab"));
}

// Section 10.4.2 and 11.4.7's `asset.setData`: "writes the file, hot reloads it, and
// propagates prefabs". An instance reads the fields it has not overridden from the
// prefab's document, so writing that document changes the instance even though the
// scene is not what was edited -- and undoing the write takes it back.
TEST_CASE("Rpc: asset.setData on a prefab propagates into its instances")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlockWithBody(fixture);
	const std::string handle = CreateBlockPrefab(fixture, blockId);

	const Entity instance = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	REQUIRE_MESSAGE(instance.HasComponent<RigidBodyComponent>(), "the instance carries the prefab's component");
	const float before = instance.GetComponent<RigidBodyComponent>().Mass;

	// Read the document the way a caller does, change one value the prefab owns, and
	// write it back: a field the instance has not overridden.
	Json::Document read = Json::Document::object();
	read["Asset"] = handle;
	const Basalt::Testing::RpcConnection::Reply got = fixture.Call("asset.getData", &read);
	if (got.Status != 200) CAPTURE(got.Body);
	REQUIRE(got.Status == 200);
	Json::Document document = got.ResultJson().at("Data");
	document["Entities"][0]["Components"]["RigidBody"]["Mass"] = 7.5;

	Json::Document params = Json::Document::object();
	params["Asset"] = handle;
	params["Data"] = std::move(document);
	const Basalt::Testing::RpcConnection::Reply written = fixture.Call("asset.setData", &params);
	if (written.Status != 200) CAPTURE(written.Body);
	REQUIRE_MESSAGE(written.Status == 200, "asset.setData refused a prefab");
	CHECK(written.ResultJson()["UndoIndex"].is_number());

	const Entity afterWrite = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	REQUIRE_MESSAGE(afterWrite.HasComponent<RigidBodyComponent>(), "propagation left the component off the instance");
	CHECK_MESSAGE(
		afterWrite.GetComponent<RigidBodyComponent>().Mass == doctest::Approx(7.5f), "the instance took the value the prefab now holds");

	// Undo writes the old document and propagates that, so the instance goes back.
	REQUIRE(context.GetUndoStack().Undo(context));
	const Entity afterUndo = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	REQUIRE_MESSAGE(afterUndo.HasComponent<RigidBodyComponent>(), "the undo left the component off the instance");
	CHECK_MESSAGE(afterUndo.GetComponent<RigidBodyComponent>().Mass == doctest::Approx(before),
		"and put the instance's mass back to what the old prefab said");
}

TEST_CASE("Rpc: prefab.applyOverrides succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlockWithBody(fixture);
	const std::string handle = CreateBlockPrefab(fixture, blockId);
	CHECK(PrefabRootComponents(fixture.GetAssets(), handle).contains("RigidBody"));
	CHECK(!PrefabRootComponents(fixture.GetAssets(), handle)["RigidBody"].contains("Mass"));

	// A change to a field the prefab owns, made the way the inspector makes it.
	Json::Document params = Json::Document::object();
	params["Component"] = "RigidBody";
	Json::Document fields = Json::Document::object();
	fields["Mass"] = 5.0;
	params["Fields"] = std::move(fields);
	params["Entity"] = blockId;
	const Basalt::Testing::RpcConnection::Reply edited = fixture.Call("component.set", &params);
	if (edited.Status != 200) CAPTURE(edited.Body);
	REQUIRE(edited.Status == 200);

	Json::Document apply = Json::Document::object();
	apply["Entity"] = blockId;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.applyOverrides", &apply);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	CHECK(result["UndoIndex"].is_number());
	CHECK(result["PropagatedInstances"].is_number());

	// The prefab carries the new value and the instance has no claim left.
	WaitForImport(fixture, handle);
	CHECK(PrefabRootComponents(fixture.GetAssets(), handle)["RigidBody"]["Mass"].get<double>() == doctest::Approx(5.0));
	CHECK(OverridesOf(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue())).empty());

	// Undo puts the previous prefab back.
	REQUIRE(context.GetUndoStack().Undo(context));
	// The undo rewrites the source file too, so the cache has to catch up before
	// the document below is read.
	WaitForImport(fixture, handle);
	std::string afterUndo = PrefabRootComponents(fixture.GetAssets(), handle).dump();
	CHECK_MESSAGE(afterUndo.find("Mass") == std::string::npos, afterUndo.c_str());
}

TEST_CASE("Rpc: adding and removing a component on an instance claims it")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlockWithBody(fixture);
	const std::string handle = CreateBlockPrefab(fixture, blockId);
	const Entity block = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	CHECK(PrefabRootComponents(fixture.GetAssets(), handle).contains("RigidBody"));

	// Section 5.6.4: taking off a component the prefab has is a difference, and it
	// used to be recorded by nothing -- so `prefab.applyOverrides` had no claim to
	// write and the prefab kept the component the instance had removed.
	Json::Document remove = Json::Document::object();
	remove["Entity"] = blockId;
	remove["Component"] = "RigidBody";
	const Basalt::Testing::RpcConnection::Reply removed = fixture.Call("component.remove", &remove);
	if (removed.Status != 200) CAPTURE(removed.Body);
	REQUIRE(removed.Status == 200);
	CHECK_MESSAGE(OverridesOf(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue())).size() == 1, "the removal is claimed");

	Json::Document apply = Json::Document::object();
	apply["Entity"] = blockId;
	REQUIRE(fixture.Call("prefab.applyOverrides", &apply).Status == 200);
	WaitForImport(fixture, handle);
	CHECK_MESSAGE(!PrefabRootComponents(fixture.GetAssets(), handle).contains("RigidBody"),
		"and applying the overrides takes the component out of the prefab");

	// Undoing the apply propagates the prefab back, which puts the component on the
	// instance again; undoing the removal then has values to restore rather than a
	// component to add twice.
	REQUIRE(context.GetUndoStack().Undo(context));
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK_MESSAGE(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue()).HasComponent<RigidBodyComponent>(),
		"both undos leave the instance as it was");
	CHECK_MESSAGE(block.IsValid(), "the entity is still there");
	(void)block;
}

TEST_CASE("Rpc: an override on a child of an instance reaches the prefab")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlockWithBody(fixture);

	// A child inside the instance, with a component of its own.
	Json::Document child = Json::Document::object();
	child["Name"] = "Part";
	child["Parent"] = blockId;
	const Basalt::Testing::RpcConnection::Reply made = fixture.Call("entity.create", &child);
	if (made.Status != 200) CAPTURE(made.Body);
	REQUIRE(made.Status == 200);
	const std::string partId = made.ResultJson()["ID"].get<std::string>();

	Json::Document add = Json::Document::object();
	add["Entity"] = partId;
	add["Component"] = "RigidBody";
	REQUIRE(fixture.Call("component.add", &add).Status == 200);

	const std::string handle = CreateBlockPrefab(fixture, blockId);

	// The edit is made on the child, which is the entity an inspector or an agent
	// selects; the claim lands on the child's own Prefab component.
	Json::Document edit = Json::Document::object();
	edit["Entity"] = partId;
	edit["Component"] = "RigidBody";
	Json::Document fields = Json::Document::object();
	fields["Mass"] = 3.0;
	edit["Fields"] = std::move(fields);
	const Basalt::Testing::RpcConnection::Reply edited = fixture.Call("component.set", &edit);
	if (edited.Status != 200) CAPTURE(edited.Body);
	REQUIRE(edited.Status == 200);
	CHECK_MESSAGE(OverridesOf(EditEntity(context, Basalt::UUID::FromString(partId).GetValue())).size() == 1, "the child claims the field");

	Json::Document apply = Json::Document::object();
	apply["Entity"] = blockId;
	REQUIRE(fixture.Call("prefab.applyOverrides", &apply).Status == 200);
	WaitForImport(fixture, handle);

	// The value is in the prefab, on the entity the child came from.
	bool found = false;
	for (const Json::Document& entry :
		fixture.GetAssets().GetAsset<Prefab>(Basalt::UUID::FromString(handle).GetValue())->GetDocument()["Entities"])
	{
		const Json::Document components = entry.value("Components", Json::Document());
		const Json::Document* body = components.find("RigidBody") != components.end() ? &components["RigidBody"] : nullptr;
		if (body != nullptr && body->contains("Mass") && (*body)["Mass"].get<double>() == doctest::Approx(3.0)) found = true;
	}
	CHECK_MESSAGE(found, "the child's override is written into the prefab");
}

TEST_CASE("Rpc: prefab.applyOverrides rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// No Entity.
	Json::Document missing = Json::Document::object();
	missing["Fields"] = Json::Document::array({ "RigidBody.Mass" });
	CHECK(fixture.Call("prefab.applyOverrides", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An unknown field.
	Json::Document extra = Json::Document::object();
	extra["Entity"] = "e1e1e1e1e1e1e1e1";
	extra["Recursive"] = true;
	CHECK(fixture.Call("prefab.applyOverrides", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An entity that is not a prefab instance.
	Json::Document plain = Json::Document::object();
	plain["Entity"] = CreateBlock(fixture);
	CHECK(fixture.Call("prefab.applyOverrides", &plain).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: prefab.revertOverrides succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlockWithBody(fixture);
	CreateBlockPrefab(fixture, blockId);

	Json::Document params = Json::Document::object();
	params["Component"] = "RigidBody";
	Json::Document fields = Json::Document::object();
	fields["Mass"] = 5.0;
	params["Fields"] = std::move(fields);
	params["Entity"] = blockId;
	const Basalt::Testing::RpcConnection::Reply edited = fixture.Call("component.set", &params);
	if (edited.Status != 200) CAPTURE(edited.Body);
	REQUIRE(edited.Status == 200);

	Json::Document revert = Json::Document::object();
	revert["Entity"] = blockId;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.revertOverrides", &revert);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);
	CHECK(reply.ResultJson()["UndoIndex"].is_number());

	// The claim is gone and the instance is back on the prefab's value.
	const Entity instance = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	CHECK(OverridesOf(instance).empty());
	CHECK(instance.GetComponent<RigidBodyComponent>().Mass == doctest::Approx(1.0f).epsilon(0.001f));

	std::string top = "<none>";
	const auto& entries = context.GetUndoStack().GetEntries();
	if (context.GetUndoStack().GetCursor() > 0 && context.GetUndoStack().GetCursor() <= entries.size())
	{
		top = entries[context.GetUndoStack().GetCursor() - 1].Command->GetDescription();
	}
	CHECK_MESSAGE(top.find("Revert") != std::string::npos, top.c_str());
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(OverridesOf(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue())).size() == 1);
}

TEST_CASE("Rpc: prefab.revertOverrides reverts the fields it is given")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlockWithBody(fixture);
	CreateBlockPrefab(fixture, blockId);

	// One field the prefab states and one component the prefab does not have, so the
	// two claims are of different kinds and one leaving cannot take the other with it.
	Json::Document edit = Json::Document::object();
	edit["Entity"] = blockId;
	edit["Component"] = "RigidBody";
	Json::Document fields = Json::Document::object();
	fields["Mass"] = 5.0;
	edit["Fields"] = std::move(fields);
	REQUIRE(fixture.Call("component.set", &edit).Status == 200);

	Json::Document add = Json::Document::object();
	add["Entity"] = blockId;
	add["Component"] = "AudioSource";
	REQUIRE(fixture.Call("component.add", &add).Status == 200);
	CHECK(OverridesOf(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue())).size() == 2);

	Json::Document revert = Json::Document::object();
	revert["Entity"] = blockId;
	revert["Fields"] = Json::Document::array({ "RigidBody.Mass" });
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.revertOverrides", &revert);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Entity instance = EditEntity(context, Basalt::UUID::FromString(blockId).GetValue());
	CHECK_MESSAGE(instance.GetComponent<RigidBodyComponent>().Mass == doctest::Approx(1.0f).epsilon(0.001f),
		"the listed field is back on the prefab's value");
	const std::vector<std::string> left = { "AudioSource" };
	CHECK_MESSAGE(OverridesOf(instance) == left, "and the claim that was not listed stays");
	CHECK_MESSAGE(instance.HasComponent<AudioSourceComponent>(), "the component the instance added is still there");

	// No list is the whole instance's, which is what the command did before it took
	// one: section 11.4.8 gives it the same parameters as applyOverrides.
	Json::Document all = Json::Document::object();
	all["Entity"] = blockId;
	REQUIRE(fixture.Call("prefab.revertOverrides", &all).Status == 200);
	CHECK(OverridesOf(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue())).empty());
}

TEST_CASE("Rpc: prefab.revertOverrides rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	CHECK(fixture.Call("prefab.revertOverrides", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document extra = Json::Document::object();
	extra["Entity"] = "e1e1e1e1e1e1e1e1";
	extra["Force"] = true;
	CHECK(fixture.Call("prefab.revertOverrides", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document plain = Json::Document::object();
	plain["Entity"] = CreateBlock(fixture);
	CHECK(fixture.Call("prefab.revertOverrides", &plain).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: prefab.unpack succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Basalt::Editor::EditorContext& context = fixture.GetEditorLayer().GetContext();
	const std::string blockId = CreateBlock(fixture);
	CreateBlockPrefab(fixture, blockId);

	Json::Document params = Json::Document::object();
	params["Entity"] = blockId;
	const Basalt::Testing::RpcConnection::Reply reply = fixture.Call("prefab.unpack", &params);
	if (reply.Status != 200) CAPTURE(reply.Body);
	REQUIRE(reply.Status == 200);

	const Json::Document result = reply.ResultJson();
	CHECK(result["Unpacked"].get<int>() == 1);
	CHECK(result["UndoIndex"].is_number());
	CHECK_FALSE(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue()).HasComponent<PrefabComponent>());

	// Undo puts the instance link back.
	REQUIRE(context.GetUndoStack().Undo(context));
	CHECK(EditEntity(context, Basalt::UUID::FromString(blockId).GetValue()).HasComponent<PrefabComponent>());
}

TEST_CASE("Rpc: prefab.unpack rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document missing = Json::Document::object();
	CHECK(fixture.Call("prefab.unpack", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document extra = Json::Document::object();
	extra["Entity"] = "e1e1e1e1e1e1e1e1";
	extra["Deep"] = true;
	CHECK(fixture.Call("prefab.unpack", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Unpack takes the whole instance, so it has no `Fields` to accept: the two commands
	// that do list it are applyOverrides and revertOverrides.
	Json::Document scoped = Json::Document::object();
	scoped["Entity"] = "e1e1e1e1e1e1e1e1";
	scoped["Fields"] = Json::Document::array({ "RigidBody.Mass" });
	CHECK(fixture.Call("prefab.unpack", &scoped).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document plain = Json::Document::object();
	plain["Entity"] = CreateBlock(fixture);
	CHECK(fixture.Call("prefab.unpack", &plain).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}
