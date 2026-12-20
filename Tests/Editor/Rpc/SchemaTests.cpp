// Params validation and the schema builders, docs/design/11-AgentControl.md
// sections 11.2.4, 11.3.1 and 11.2.1.
//
// These are pure functions over documents: no editor, no socket, no frames. That
// is the point -- by the time a request reaches the main thread its parameters
// have already been through all of this, and a rule that only shows up when a
// command exists cannot be tested here.

#include "Common/TestEnvironment.h"
#include "Editor/Rpc/CommandRegistry.h"
#include "Editor/Rpc/SchemaBuilder.h"
#include "Editor/Rpc/SchemaValidator.h"

#include <doctest.h>

#include <algorithm>

using namespace Basalt;

namespace
{
	using Editor::ParamsSchemaBuilder;
	using Editor::RpcValidationError;

	// The paths of a validation run, in order. The messages are what an agent reads
	// and are checked case by case where they matter; here the path is what says
	// which parameter the engine is talking about.
	std::vector<std::string> PathsOf(const std::vector<RpcValidationError>& errors)
	{
		std::vector<std::string> paths;
		paths.reserve(errors.size());
		for (const RpcValidationError& error : errors)
			paths.push_back(error.Path);
		return paths;
	}

	std::string FirstMessage(const std::vector<RpcValidationError>& errors)
	{
		return errors.empty() ? std::string() : errors.front().Message;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Rpc: params schemas accept what they describe")
	{
		// A schema that rejects its own example is a schema no agent can satisfy.
		const Json::Document schema = ParamsSchemaBuilder()
										  .Entity("Entity", true)
										  .Vector("Translation", 3)
										  .Enum("Projection", { "Perspective", "Orthographic" })
										  .Integer("Width", 1, 4096)
										  .Boolean("Force")
										  .AssetsPath("Path")
										  .Build();

		CHECK(Editor::ValidateParams(Json::Document::object(), schema).empty() == false);

		Json::Document params = Json::Document::object();
		params["Entity"] = "9f3c0a1b22e4d5f6";
		params["Translation"] = { 1.0, 2.0, 3.0 };
		params["Projection"] = "Orthographic";
		params["Width"] = 64;
		params["Force"] = true;
		params["Path"] = "Models/Crate.glb";
		CHECK(Editor::ValidateParams(params, schema).empty());

		// Every common type of section 11.3.1 accepts what it describes and rejects
		// what it must not.
		CHECK(Editor::ValidateParams(Json::Document("9f3c0a1b22e4d5f6"), Basalt::Editor::Schema::Uuid()).empty());
		CHECK(Editor::ValidateParams(Json::Document("9F3C0A1B22E4D5F6"), Basalt::Editor::Schema::Uuid()).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document("9f3c0a1b22e4d5"), Basalt::Editor::Schema::Uuid()).size() == 1);

		CHECK(Editor::ValidateParams(Json::Document({ 1.0, 2.0 }), Basalt::Editor::Schema::Vector(3)).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document({ 1.0, 2.0, 3.0 }), Basalt::Editor::Schema::Vector(3)).empty());

		// A quaternion the engine cannot normalise is a ValidationFailed, not a NaN.
		CHECK(Editor::ValidateParams(Json::Document({ 0.0, 0.0, 0.0, 0.0 }), Basalt::Editor::Schema::Quaternion()).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document({ 0.0, 0.0, 0.0, 1.0 }), Basalt::Editor::Schema::Quaternion()).empty());

		// Colour is HDR up to 1000; alpha is 0-1.
		CHECK(Editor::ValidateParams(Json::Document({ 0.5, 0.25, 4.0, 0.5 }), Basalt::Editor::Schema::Color()).empty());
		CHECK(Editor::ValidateParams(Json::Document({ 0.5, 0.25, 4.0, 1.5 }), Basalt::Editor::Schema::Color()).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document({ 0.5, 0.25, 4000.0 }), Basalt::Editor::Schema::Color()).size() == 1);

		// Section 11.3.2's EntityRef: four forms, and nothing in between.
		const Json::Document entityRef = Basalt::Editor::Schema::EntityRef();
		CHECK(Editor::ValidateParams(Json::Document("9f3c0a1b22e4d5f6"), entityRef).empty());
		CHECK(Editor::ValidateParams(Json::Document::object(), entityRef).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document({
										 { "ID", "9f3c0a1b22e4d5f6" }
        }),
			entityRef)
				  .empty());
		CHECK(Editor::ValidateParams(Json::Document({
										 { "Path", "Board/Row 3" }
        }),
			entityRef)
				  .empty());
		CHECK(Editor::ValidateParams(Json::Document({
										 { "Name", "Player" }
        }),
			entityRef)
				  .empty());
		// A form with both keys is a form an agent would send by mistake and never notice.
		CHECK(Editor::ValidateParams(Json::Document({
										 { "Name", "Player" },
                                         { "Path", "Board"  }
        }),
				  entityRef)
				  .size() == 1);

		// Section 11.3.1's assets path: relative, forward slashes, no `..`.
		const Json::Document assetsPath = Basalt::Editor::Schema::AssetsPath();
		CHECK(Editor::ValidateParams(Json::Document("Models/Crate.glb"), assetsPath).empty());
		CHECK(Editor::ValidateParams(Json::Document("/Models/Crate.glb"), assetsPath).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document("Models/../Secret.glb"), assetsPath).size() == 1);

		CHECK(
			Editor::ValidateParams(Json::Document("Perspective"), Basalt::Editor::Schema::Enum({ "Perspective", "Orthographic" })).empty());
		CHECK(
			Editor::ValidateParams(Json::Document("perspective"), Basalt::Editor::Schema::Enum({ "Perspective", "Orthographic" })).size() ==
			1);

		// An `int` parameter has to be integral, not merely whole (section 11.3.1).
		CHECK(Editor::ValidateParams(Json::Document(64), Basalt::Editor::Schema::Integer(1, 4096)).empty());
		CHECK(Editor::ValidateParams(Json::Document(64.5), Basalt::Editor::Schema::Integer(1, 4096)).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document(64.0), Basalt::Editor::Schema::Integer(1, 4096)).size() == 1);
		CHECK(Editor::ValidateParams(Json::Document(64.5), Basalt::Editor::Schema::Number(1.0, 4096.0)).empty());
	}

	TEST_CASE("Rpc: params validation names every problem at once")
	{
		const Json::Document schema = ParamsSchemaBuilder()
										  .Entity("Entity", true)
										  .Vector("Translation", 3)
										  .Enum("Projection", { "Perspective", "Orthographic" })
										  .Integer("Width", 1, 4096)
										  .Build();

		Json::Document params = Json::Document::object();
		params["Entity"] = 17;                // a number where a reference belongs
		params["Translation"] = { 1.0, 2.0 }; // too few components
		params["Projection"] = "Isometric";   // not in the enum
		params["Width"] = 99999;              // out of range
		params["Wifth"] = 8;                  // a typo
		// Entity is required and present, so this run reports exactly the five above.

		const std::vector<RpcValidationError> errors = Editor::ValidateParams(params, schema);
		CHECK(errors.size() == 5);
		const std::vector<std::string> paths = PathsOf(errors);
		CHECK(std::find(paths.begin(), paths.end(), "Entity") != paths.end());
		CHECK(std::find(paths.begin(), paths.end(), "Translation[2]") == paths.end());
		CHECK(std::find(paths.begin(), paths.end(), "Translation") != paths.end());
		CHECK(std::find(paths.begin(), paths.end(), "Projection") != paths.end());
		CHECK(std::find(paths.begin(), paths.end(), "Width") != paths.end());
		CHECK(std::find(paths.begin(), paths.end(), "Wifth") != paths.end());

		// Section 11.3.5: `data.Errors` carries Path and Message, so the agent can fix
		// every parameter in one round trip instead of one per reply.
		std::vector<std::pair<std::string, std::string>> details;
		for (const RpcValidationError& problem : errors)
			details.emplace_back(problem.Path, problem.Message);
		const RpcErrorObject error = RpcValidationFailed(details);
		CHECK(error.Code == RpcErrorCode::ValidationFailed);
		CHECK(error.Data["Errors"].size() == errors.size());
		CHECK(error.Data["Errors"][0]["Path"].is_string());

		// A missing required parameter is reported at the object, not at the property.
		const std::vector<RpcValidationError> missing = Editor::ValidateParams(Json::Document::object(), schema);
		CHECK(missing.size() == 1);
		CHECK(PathsOf(missing)[0].empty());
		CHECK(FirstMessage(missing).find("Entity") != std::string::npos);
	}

	TEST_CASE("Rpc: schemas the engine cannot enforce are a test failure")
	{
		// Everything SchemaBuilder produces is a schema this engine enforces. The
		// generated reference and the MCP tool list are built from the same documents,
		// so a keyword outside the subset would be a promise the engine never keeps.
		const std::vector<std::pair<std::string, Json::Document>> built = {
			{ "uuid", Basalt::Editor::Schema::Uuid() },
			{ "vector", Basalt::Editor::Schema::Vector(3) },
			{ "quaternion", Basalt::Editor::Schema::Quaternion() },
			{ "color", Basalt::Editor::Schema::Color() },
			{ "entityRef", Basalt::Editor::Schema::EntityRef() },
			{ "assetRef", Basalt::Editor::Schema::AssetRef() },
			{ "assetsPath", Basalt::Editor::Schema::AssetsPath() },
			{ "time", Basalt::Editor::Schema::Time() },
			{ "enum", Basalt::Editor::Schema::Enum({ "A", "B" }) },
			{ "array", Basalt::Editor::Schema::Array(2, Basalt::Editor::Schema::String()) },
			{ "list", Basalt::Editor::Schema::List(Basalt::Editor::Schema::String()) },
			{ "fields", Basalt::Editor::Schema::FreeFormObject() },
			{ "anyOf", Basalt::Editor::Schema::AnyOf({ Basalt::Editor::Schema::String(), Basalt::Editor::Schema::Integer(0, 1) }) },
			{ "params", ParamsSchemaBuilder().Entity("Entity", true).Boolean("Force").AssetsPath("Path").Build() },
			{ "result", Editor::ResultSchemaBuilder().String("Path").Integer("Frame").FreeForm("Fields").Build() },
		};
		for (const auto& [name, schema] : built)
		{
			CAPTURE(name);
			const std::vector<RpcValidationError> problems = Editor::CheckSchema(schema, name);
			CHECK_MESSAGE(problems.empty(), (problems.empty() ? std::string() : problems.front().Message));
		}

		// A keyword the validator ignores is rejected rather than silently believed.
		Json::Document foreign = Basalt::Editor::Schema::String();
		foreign["format"] = "email";
		CHECK(Editor::CheckSchema(foreign, "foreign").size() == 1);

		// A required parameter with no property could never be satisfied.
		Json::Document unsatisfiable = Json::Document::object();
		unsatisfiable["type"] = "object";
		unsatisfiable["properties"] = Json::Document::object();
		unsatisfiable["required"] = { "Nothing" };
		CHECK(Editor::CheckSchema(unsatisfiable, "unsatisfiable").size() == 1);

		// A pattern that does not compile would be believed by nothing at run time.
		Json::Document broken = Basalt::Editor::Schema::String();
		broken["pattern"] = "^[0-9a-f]{16";
		CHECK(Editor::CheckSchema(broken, "broken").size() == 1);

		CHECK(Editor::CheckSchema(Json::Document("not a schema"), "scalar").size() == 1);

		// A marker that is not a boolean would throw inside an HTTP worker.
		Json::Document marker = Basalt::Editor::Schema::String();
		marker["x-basalt-finite"] = "yes";
		CHECK(Editor::CheckSchema(marker, "marker").size() == 1);
	}
}
