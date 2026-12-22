// The `export` RPC namespace, docs/design/11-AgentControl.md section 11.4.20, driven
// through a real headless editor.
//
// `export.validate` is the first half of section 12.2 and the only part an agent can
// run before the pipeline exists. What these two cases check is the shape of the
// answer -- `Ok` plus the two lists of section 12.2.1's messages -- and that an
// unknown parameter is refused rather than ignored, which is what every schema of
// 11.2.4 promises.
//
// Like every other `Rpc:` case these carry no doctest suite, for the reason
// Tests/Editor/Rpc/EditorRpcTests.cpp records: the coverage gate of
// 13-Testing.md section 13.6.3 selects them by name.

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/Rpc/RpcError.h"

#include <doctest.h>

#include <string>

using namespace Basalt;
using Basalt::Testing::HeadlessEditorFixture;

TEST_CASE("Rpc: export.validate succeeds")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	const auto reply = fixture.Call("export.validate");
	REQUIRE(reply.Status == 200);
	const Json::Document result = reply.ResultJson();
	REQUIRE_MESSAGE(result.is_object(), "export.validate answered something other than an object");

	// Section 11.4.20's result: `Ok`, and the messages split into the codes that stop
	// an export and the ones that do not.
	REQUIRE(result.contains("Ok"));
	REQUIRE(result.contains("Errors"));
	REQUIRE(result.contains("Warnings"));
	CHECK(result["Errors"].is_array());
	CHECK(result["Warnings"].is_array());

	// `Ok` means exactly "no code that stops an export fired", and which of those fire
	// depends on the machine: a tree that has built the release preset has
	// 12-Export.md section 12.1.1's runtime directory and a template project then
	// only warns, while a tree that has not reports `E010` for the directory it could
	// not find. Either way the two halves of the answer have to agree.
	const bool ok = result["Ok"].get<bool>();
	CHECK(ok == result["Errors"].empty());
	for (const Json::Document& message : result["Errors"])
	{
		REQUIRE(message.contains("Code"));
		REQUIRE(message.contains("Message"));
		REQUIRE(message.contains("AssetPath"));
		REQUIRE(message.contains("Line"));
	}
	for (const Json::Document& message : result["Warnings"])
	{
		REQUIRE(message.contains("Code"));
		REQUIRE(message.contains("Message"));
	}
	// A `project.new` skeleton has no icon and no company, so it warns either way.
	CHECK(!result["Warnings"].empty());
}

TEST_CASE("Rpc: export.validate rejects invalid params")
{
	HeadlessEditorFixture fixture;
	fixture.Start();
	REQUIRE(fixture.IsRunning());

	// Section 11.4.20 gives the command no parameters, so anything at all is an
	// unknown property rather than a value to ignore.
	Json::Document params = Json::Document::object();
	params["OutputDir"] = "Build";
	const auto reply = fixture.Call("export.validate", &params);
	CHECK(reply.Status == 200);
	CHECK(reply.ErrorCode() == static_cast<int>(RpcErrorCode::ValidationFailed));
}
