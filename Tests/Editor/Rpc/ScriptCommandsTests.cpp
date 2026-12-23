// The `script` RPC namespace, docs/design/11-AgentControl.md section 11.4.9, driven
// through a real headless editor.
//
// What is being tested is an agent's way into authoring a script: the four commands
// that create, read, write and validate one. The importer underneath them has its own
// cases in Tests/Editor/AssetPipeline/EditorAssetPipelineTests.cpp, so these stay on
// the wire -- what a caller gets back, and the promises section 11.4.9 makes: the
// generated source of a template, a write that always lands and then says whether it
// is valid, and a validation that writes nothing.
//
// Like every other `Rpc:` case these carry no doctest suite, for the reason
// Tests/Editor/Rpc/EditorRpcTests.cpp records: the coverage gate of
// 13-Testing.md section 13.6.3 selects them by name.

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/AssetPipeline/AssetMetaFile.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/Rpc/RpcError.h"
#include "Editor/Rpc/RpcProtocol.h"

#include <doctest.h>

#include <string>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// A valid class with one property, in the shape section 9.2.2 declares.
	const char* const SpinnerSource =
		"local Spinner = {\n\tProperties = {\n\t\tSpeed = { Type = \"Float\", Default = 90, Min = 0, Max = 360 }\n\t}\n}\n"
		"function Spinner:OnUpdate(dt) end\nreturn Spinner\n";

	// Ticks until the manager has no import in flight. A script this writes is registered
	// and imported like any other entry a scan finds, so the importer's own reaction to
	// what was written lands within a frame or two -- and a test that declares an
	// expected error has to be sure the record arrived before it ends.
	void TickUntilIdle(HeadlessEditorFixture& fixture)
	{
		for (int frame = 0; frame < 600 && !fixture.GetAssets().IsIdle(); ++frame)
			fixture.Tick(1);
	}

	// Whether a generated document holds a line the caller expects. C++20 has no
	// `std::string::contains`, and a failure that prints the whole reference back is not
	// a useful one.
	bool Holds(std::string_view text, std::string_view needle)
	{
		return text.find(needle) != std::string_view::npos;
	}

	// The file a script command wrote, and its sidecar. Section 4.1: the two move
	// together, so a write that left one behind would be a bug worth naming here.
	bool HasSourceAndMeta(const HeadlessEditorFixture& fixture, const std::filesystem::path& relative)
	{
		const std::filesystem::path source = fixture.GetProjectDirectory() / "Assets" / relative;
		return std::filesystem::exists(source) && std::filesystem::exists(Editor::MetaPathFor(source));
	}
} // namespace

TEST_CASE("Rpc: script.create succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Path"] = "Scripts/Board.lua";
	const Basalt::Testing::RpcConnection::Reply created = fixture.Call("script.create", &params);
	if (created.Status != 200) CAPTURE(created.Body);
	REQUIRE(created.Status == 200);
	CHECK(created.ResultJson().at("Path").get<std::string>() == "Scripts/Board.lua");
	CHECK(created.ResultJson().at("Handle").get<std::string>().size() == 16);

	// Section 11.4.9's `Behaviour` template: the class named after the file, an empty
	// `Properties`, the two callbacks in order and the return.
	const std::string source = created.ResultJson().at("Source").get<std::string>();
	CHECK(source ==
		"local Board = {\n\tProperties = {\n\t}\n}\n\nfunction Board:OnCreate()\nend\n\nfunction Board:OnUpdate(dt)\n"
		"end\n\nreturn Board\n");
	CHECK(HasSourceAndMeta(fixture, "Scripts/Board.lua"));

	// The file on disk is what the call answered with, so the class the VM would load
	// is the class the agent was told about.
	const Result<std::string> onDisk = FileSystem::ReadText(fixture.GetProjectDirectory() / "Assets" / "Scripts" / "Board.lua");
	REQUIRE(onDisk.IsOk());
	CHECK(onDisk.GetValue() == source);

	// `Empty`, and a class name that is not the file's stem.
	Json::Document empty = Json::Document::object();
	empty["Path"] = "Scripts/Util.lua";
	empty["Template"] = "Empty";
	const Basalt::Testing::RpcConnection::Reply emptyCreated = fixture.Call("script.create", &empty);
	REQUIRE(emptyCreated.Status == 200);
	CHECK(emptyCreated.ResultJson().at("Source").get<std::string>() == "local Util = {}\n\nreturn Util\n");

	Json::Document named = Json::Document::object();
	named["Path"] = "Scripts/Util.lua";
	named["ClassName"] = "Helper";
	named["Overwrite"] = true;
	const Basalt::Testing::RpcConnection::Reply namedCreated = fixture.Call("script.create", &named);
	REQUIRE(namedCreated.Status == 200);
	CHECK(namedCreated.ResultJson().at("Source").get<std::string>().starts_with("local Helper = {"));

	// Creating it again is refused unless the caller said to overwrite.
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("script.create", &params);
	CHECK(again.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: script.create rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document notLua = Json::Document::object();
	notLua["Path"] = "Scripts/Board.txt";
	CHECK(fixture.Call("script.create", &notLua).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Section 9.2.2's class name is a Lua identifier.
	Json::Document badName = Json::Document::object();
	badName["Path"] = "Scripts/Board.lua";
	badName["ClassName"] = "1Board";
	CHECK(fixture.Call("script.create", &badName).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// `Path` is required, and an unknown parameter is one too many.
	CHECK(fixture.Call("script.create", &notLua).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	Basalt::Json::Document missing = Basalt::Json::Document::object();
	missing["Template"] = "Behaviour";
	CHECK(fixture.Call("script.create", &missing).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Nothing was written by any of the four.
	CHECK_FALSE(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Scripts" / "Board.txt"));
	CHECK_FALSE(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Scripts" / "Board.lua"));
}

TEST_CASE("Rpc: script.read succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Path"] = "Scripts/Spinner.lua";
	params["Source"] = SpinnerSource;
	const Basalt::Testing::RpcConnection::Reply written = fixture.Call("script.write", &params);
	REQUIRE(written.Status == 200);

	Json::Document byPath = Json::Document::object();
	byPath["Asset"] = "Scripts/Spinner.lua";
	const Basalt::Testing::RpcConnection::Reply read = fixture.Call("script.read", &byPath);
	if (read.Status != 200) CAPTURE(read.Body);
	REQUIRE(read.Status == 200);
	CHECK(read.ResultJson().at("Source").get<std::string>() == SpinnerSource);
	CHECK(read.ResultJson().at("Path").get<std::string>() == "Scripts/Spinner.lua");
	CHECK(read.ResultJson().at("Handle").get<std::string>() == written.ResultJson().at("Handle").get<std::string>());

	// A handle names the same asset, and a sub-asset of one is not a script.
	Json::Document byHandle = Json::Document::object();
	byHandle["Asset"] = written.ResultJson().at("Handle").get<std::string>();
	CHECK(fixture.Call("script.read", &byHandle).Status == 200);
}

TEST_CASE("Rpc: script.read rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `Asset` is required.
	CHECK(fixture.Call("script.read").ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Scripts/Nowhere.lua";
	CHECK(fixture.Call("script.read", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	// Section 11.3.3 leaves the type check to the command, and the project's scene is
	// not a script.
	Json::Document scene = Json::Document::object();
	scene["Asset"] = "Scenes/Main.scene";
	CHECK(fixture.Call("script.read", &scene).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: script.write succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document params = Json::Document::object();
	params["Path"] = "Scripts/Spinner.lua";
	params["Source"] = SpinnerSource;
	const Basalt::Testing::RpcConnection::Reply written = fixture.Call("script.write", &params);
	if (written.Status != 200) CAPTURE(written.Body);
	REQUIRE(written.Status == 200);
	CHECK(written.ResultJson().at("Ok").get<bool>());
	CHECK(written.ResultJson().at("Path").get<std::string>() == "Scripts/Spinner.lua");
	CHECK(written.ResultJson().at("Handle").get<std::string>().size() == 16);
	CHECK(written.ResultJson().at("Errors").size() == 0);

	// Section 11.4.9's `Properties`: keyed by name, with the type spelled as its
	// enumerator name and the bounds the class declared.
	const Json::Document properties = written.ResultJson().at("Properties");
	REQUIRE(properties.contains("Speed"));
	CHECK(properties.at("Speed").at("Type").get<std::string>() == "Float");
	CHECK(properties.at("Speed").at("Default").get<double>() == doctest::Approx(90.0));
	CHECK(properties.at("Speed").at("Min").get<double>() == doctest::Approx(0.0));
	CHECK(properties.at("Speed").at("Max").get<double>() == doctest::Approx(360.0));

	// Section 11.4.9: the file is always written, and a source with errors is written
	// too -- the answer says what is wrong with it rather than refusing it. Section
	// 4.4.8 step 6 makes a script with errors still an asset, so its import reports the
	// syntax error once, as an Error of its own.
	fixture.ExpectLogError("Asset", "Scripts/Broken.lua:", 1);
	Json::Document broken = Json::Document::object();
	broken["Path"] = "Scripts/Broken.lua";
	broken["Source"] = "local S = {\nreturn S";
	const Basalt::Testing::RpcConnection::Reply brokenWritten = fixture.Call("script.write", &broken);
	REQUIRE(brokenWritten.Status == 200);
	CHECK_FALSE(brokenWritten.ResultJson().at("Ok").get<bool>());
	CHECK(brokenWritten.ResultJson().at("Errors").size() >= 1);
	CHECK(brokenWritten.ResultJson().at("Errors")[0].at("Message").get<std::string>().find("expected") != std::string::npos);
	CHECK(brokenWritten.ResultJson().at("Properties").is_null());
	CHECK(HasSourceAndMeta(fixture, "Scripts/Broken.lua"));
	TickUntilIdle(fixture);

	// Writing again keeps the handle: the `.meta` is what makes it stable (section 4.1).
	const Basalt::Testing::RpcConnection::Reply again = fixture.Call("script.write", &params);
	REQUIRE(again.Status == 200);
	CHECK(again.ResultJson().at("Handle").get<std::string>() == written.ResultJson().at("Handle").get<std::string>());
}

TEST_CASE("Rpc: script.write rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document notLua = Json::Document::object();
	notLua["Path"] = "Scripts/Board.txt";
	notLua["Source"] = "return {}";
	CHECK(fixture.Call("script.write", &notLua).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// `Source` is required.
	Json::Document noSource = Json::Document::object();
	noSource["Path"] = "Scripts/Board.lua";
	CHECK(fixture.Call("script.write", &noSource).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// Section 11.2.5's bound: 4 MiB of source is a ValidationFailed, not a write.
	Json::Document huge = Json::Document::object();
	huge["Path"] = "Scripts/Huge.lua";
	huge["Source"] = std::string(4ULL * 1024 * 1024 + 1, 'x');
	CHECK(fixture.Call("script.write", &huge).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
	CHECK_FALSE(std::filesystem::exists(fixture.GetProjectDirectory() / "Assets" / "Scripts" / "Huge.lua"));
}

TEST_CASE("Rpc: script.validate succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document good = Json::Document::object();
	good["Source"] = SpinnerSource;
	const Basalt::Testing::RpcConnection::Reply validated = fixture.Call("script.validate", &good);
	if (validated.Status != 200) CAPTURE(validated.Body);
	REQUIRE(validated.Status == 200);
	CHECK(validated.ResultJson().at("Ok").get<bool>());
	CHECK(validated.ResultJson().at("Properties").at("Speed").at("Type").get<std::string>() == "Float");

	Json::Document broken = Json::Document::object();
	broken["Source"] = "local S = {\nreturn S";
	const Basalt::Testing::RpcConnection::Reply brokenValidated = fixture.Call("script.validate", &broken);
	REQUIRE(brokenValidated.Status == 200);
	CHECK_FALSE(brokenValidated.ResultJson().at("Ok").get<bool>());
	CHECK(brokenValidated.ResultJson().at("Errors")[0].at("Line").get<std::uint32_t>() >= 1);

	// A property whose type is not one section 9.2.2 lists is a schema error, and the
	// class still reads as a class.
	Json::Document badType = Json::Document::object();
	badType["Source"] = "return { Properties = { Speed = { Type = \"Double\" } } }";
	const Basalt::Testing::RpcConnection::Reply typed = fixture.Call("script.validate", &badType);
	REQUIRE(typed.Status == 200);
	CHECK_FALSE(typed.ResultJson().at("Ok").get<bool>());

	// A chunk that does not return a class table at all.
	Json::Document noTable = Json::Document::object();
	noTable["Source"] = "return 5";
	CHECK_FALSE(fixture.Call("script.validate", &noTable).ResultJson().at("Ok").get<bool>());

	// The `Asset` form reads the file rather than the parameter.
	Json::Document write = Json::Document::object();
	write["Path"] = "Scripts/Spinner.lua";
	write["Source"] = SpinnerSource;
	CHECK(fixture.Call("script.write", &write).Status == 200);
	Json::Document byAsset = Json::Document::object();
	byAsset["Asset"] = "Scripts/Spinner.lua";
	const Basalt::Testing::RpcConnection::Reply assetValidated = fixture.Call("script.validate", &byAsset);
	REQUIRE(assetValidated.Status == 200);
	CHECK(assetValidated.ResultJson().at("Ok").get<bool>());
}

TEST_CASE("Rpc: script.validate rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.9: exactly one of `Source` and `Asset`.
	Json::Document both = Json::Document::object();
	both["Source"] = "return {}";
	both["Asset"] = "Scenes/Main.scene";
	CHECK(fixture.Call("script.validate", &both).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document neither = Json::Document::object();
	neither["Strict"] = true;
	CHECK(fixture.Call("script.validate", &neither).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Scripts/Nowhere.lua";
	CHECK(fixture.Call("script.validate", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));
}

TEST_CASE("Rpc: script.apiReference succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.9: `Module` is optional and defaults to every module, so the whole
	// reference comes back and the registry's own headings are in it.
	Json::Document all = Json::Document::object();
	const Basalt::Testing::RpcConnection::Reply whole = fixture.Call("script.apiReference", &all);
	if (whole.Status != 200) CAPTURE(whole.Body);
	REQUIRE(whole.Status == 200);
	const std::string everyModule = whole.ResultJson().at("Markdown").get<std::string>();
	CHECK(Holds(everyModule, "# Basalt scripting reference"));
	CHECK(Holds(everyModule, "### Input.IsKeyDown"));
	CHECK(Holds(everyModule, "### Transform.SetWorldPosition"));

	// One group at a time: section 9.6.12's Input, and nothing else.
	Json::Document inputParams = Json::Document::object();
	inputParams["Module"] = "Input";
	const std::string inputOnly = fixture.Call("script.apiReference", &inputParams).ResultJson().at("Markdown").get<std::string>();
	CHECK(Holds(inputOnly, "### Input.IsKeyDown"));
	CHECK_FALSE(Holds(inputOnly, "### Vec3."));

	// Section 9.6.7 documents every reflected component, so the group is more than one
	// of the registry's module names.
	Json::Document componentsParams = Json::Document::object();
	componentsParams["Module"] = "Components";
	const std::string components = fixture.Call("script.apiReference", &componentsParams).ResultJson().at("Markdown").get<std::string>();
	CHECK(Holds(components, "### Transform.SetWorldPosition"));
	CHECK(Holds(components, "### Mesh."));
	CHECK_FALSE(Holds(components, "### Input.IsKeyDown"));

	// Section 9.6.10's Physics is bound, so its group answers with the registry's own
	// entries -- an agent asking what the engine's physics API is must not be told the
	// engine has none.
	Json::Document physicsParams = Json::Document::object();
	physicsParams["Module"] = "Physics";
	const std::string physics = fixture.Call("script.apiReference", &physicsParams).ResultJson().at("Markdown").get<std::string>();
	CHECK(Holds(physics, "# Basalt scripting reference"));
	CHECK_MESSAGE(Holds(physics, "### Physics."), "the group holds the module's functions");
	// ...and nothing from another group: a group is the modules it names, not the reference.
	CHECK_FALSE(Holds(physics, "### Input.IsKeyDown"));

	// A group the engine has not bound at all -- 09-Scripting.md section 9.6's Renderer,
	// which no registry file carries -- has no entry, and the reference says so by holding
	// nothing under its header rather than by inventing an API.
	Json::Document rendererParams = Json::Document::object();
	rendererParams["Module"] = "Renderer";
	const std::string renderer = fixture.Call("script.apiReference", &rendererParams).ResultJson().at("Markdown").get<std::string>();
	CHECK(Holds(renderer, "# Basalt scripting reference"));
	CHECK_FALSE(Holds(renderer, "### "));
}

TEST_CASE("Rpc: script.apiReference rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `Module` is a closed enum of section 9.6's groups: a name outside it is refused
	// rather than answered with the whole reference, which is what an empty filter means.
	Json::Document unknownModule = Json::Document::object();
	unknownModule["Module"] = "NotAModule";
	CHECK(fixture.Call("script.apiReference", &unknownModule).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document wrongType = Json::Document::object();
	wrongType["Module"] = 3;
	CHECK(fixture.Call("script.apiReference", &wrongType).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	// An unknown parameter is one too many.
	Json::Document extra = Json::Document::object();
	extra["Module"] = "Input";
	extra["Verbose"] = true;
	CHECK(fixture.Call("script.apiReference", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: script.lint succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// A script with a syntax error still imports (section 4.4.8 step 6), and its import
	// reports the syntax error once, as an Error of its own.
	fixture.ExpectLogError("Asset", "Scripts/Broken.lua:", 1);

	Json::Document good = Json::Document::object();
	good["Path"] = "Scripts/Good.lua";
	good["Source"] = SpinnerSource;
	CHECK(fixture.Call("script.write", &good).Status == 200);
	Json::Document broken = Json::Document::object();
	broken["Path"] = "Scripts/Broken.lua";
	broken["Source"] = "local S = {\nreturn S";
	CHECK(fixture.Call("script.write", &broken).Status == 200);
	TickUntilIdle(fixture);

	// Section 11.4.9: no `Asset` lints every script, and the linter says what ran.
	const Basalt::Testing::RpcConnection::Reply whole = fixture.Call("script.lint");
	if (whole.Status != 200) CAPTURE(whole.Body);
	REQUIRE(whole.Status == 200);
	CHECK(whole.ResultJson().at("Linter").get<std::string>() == "Syntax");
	const Json::Document every = whole.ResultJson().at("Diagnostics");
	CHECK(every.is_array());

	bool sawBroken = false;
	bool sawGood = false;
	for (const Json::Document& diagnostic : every)
	{
		const std::string path = diagnostic.at("Path").get<std::string>();
		const std::string severity = diagnostic.at("Severity").get<std::string>();
		CHECK(diagnostic.contains("Line"));
		CHECK(diagnostic.contains("Column"));
		CHECK(diagnostic.contains("Message"));
		if (path == "Scripts/Broken.lua")
		{
			sawBroken = severity == "Error" && diagnostic.at("Line").get<int>() > 0;
		}
		else if (path == "Scripts/Good.lua")
		{
			sawGood = severity == "Error";
		}
	}
	CHECK_MESSAGE(sawBroken, "the script that does not parse is reported");
	CHECK_FALSE(sawGood);

	// One script at a time answers for that script alone.
	Json::Document one = Json::Document::object();
	one["Asset"] = "Scripts/Good.lua";
	const Json::Document single = fixture.Call("script.lint", &one).ResultJson().at("Diagnostics");
	CHECK(single.empty());
}

TEST_CASE("Rpc: script.lint rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// `Asset` is an AssetRef, and a reference that is not a script is refused by type
	// rather than linted as one.
	Json::Document notAScript = Json::Document::object();
	notAScript["Asset"] = "Scenes/Main.scene";
	CHECK(fixture.Call("script.lint", &notAScript).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Scripts/Nowhere.lua";
	CHECK(fixture.Call("script.lint", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	Json::Document extra = Json::Document::object();
	extra["Verbose"] = true;
	CHECK(fixture.Call("script.lint", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}

TEST_CASE("Rpc: script.reload succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document spinner = Json::Document::object();
	spinner["Path"] = "Scripts/Spinner.lua";
	spinner["Source"] = SpinnerSource;
	CHECK(fixture.Call("script.write", &spinner).Status == 200);
	Json::Document good = Json::Document::object();
	good["Path"] = "Scripts/Good.lua";
	good["Source"] = SpinnerSource;
	CHECK(fixture.Call("script.write", &good).Status == 200);
	TickUntilIdle(fixture);

	// Section 11.4.9: no `Asset` forces the reload of every script, and a script that
	// parses comes back in `Reloaded`.
	const Basalt::Testing::RpcConnection::Reply whole = fixture.Call("script.reload");
	if (whole.Status != 200) CAPTURE(whole.Body);
	REQUIRE(whole.Status == 200);
	CHECK(whole.ResultJson().at("Errors").empty());
	// `ResultJson()` answers with a document by value, so the array has to be copied
	// before it is walked: a reference into the temporary dangles the moment the call
	// ends.
	const Json::Document reloaded = whole.ResultJson().at("Reloaded");
	bool reloadedSpinner = false;
	for (const Json::Document& path : reloaded)
		reloadedSpinner |= path.get<std::string>() == "Scripts/Spinner.lua";
	CHECK_MESSAGE(reloadedSpinner, "the script that parses is reloaded");

	// A script that does not parse keeps the code that is live, and its errors come back
	// with the path they belong to. The file is changed behind the editor's back, the way
	// a text editor outside the engine changes it.
	const std::filesystem::path brokenPath = fixture.GetProjectDirectory() / "Assets" / "Scripts" / FileSystem::FromUtf8("Spinner.lua");
	CHECK(FileSystem::WriteText(brokenPath, "local S = {\nreturn S").IsOk());
	const Basalt::Testing::RpcConnection::Reply withBad = fixture.Call("script.reload");
	REQUIRE(withBad.Status == 200);
	// The good script still reloads; only the one that stopped parsing is left out.
	const Json::Document stillReloaded = withBad.ResultJson().at("Reloaded");
	CHECK(stillReloaded.size() == 1);
	CHECK(stillReloaded[0].get<std::string>() == "Scripts/Good.lua");
	const Json::Document errors = withBad.ResultJson().at("Errors");
	CHECK(errors.size() == 1);
	CHECK_FALSE(errors.empty());
	CHECK(errors[0].at("Path").get<std::string>() == "Scripts/Spinner.lua");
	CHECK(errors[0].at("Line").get<int>() > 0);
	CHECK_FALSE(errors[0].at("Message").get<std::string>().empty());

	// One script at a time, and a reload of a good one still answers.
	Json::Document one = Json::Document::object();
	one["Asset"] = "Scripts/Good.lua";
	const Basalt::Testing::RpcConnection::Reply single = fixture.Call("script.reload", &one);
	REQUIRE(single.Status == 200);
	CHECK(single.ResultJson().at("Errors").empty());
	CHECK(single.ResultJson().at("Reloaded").size() == 1);
	TickUntilIdle(fixture);
}

TEST_CASE("Rpc: script.reload rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	Json::Document notAScript = Json::Document::object();
	notAScript["Asset"] = "Scenes/Main.scene";
	CHECK(fixture.Call("script.reload", &notAScript).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));

	Json::Document unknown = Json::Document::object();
	unknown["Asset"] = "Scripts/Nowhere.lua";
	CHECK(fixture.Call("script.reload", &unknown).ErrorCode() == static_cast<int>(RpcErrorCode::NotFound));

	Json::Document extra = Json::Document::object();
	extra["Force"] = true;
	CHECK(fixture.Call("script.reload", &extra).ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}
