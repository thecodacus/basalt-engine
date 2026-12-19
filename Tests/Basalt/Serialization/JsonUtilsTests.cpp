// JsonUtils tests, docs/design/03-CoreSystems.md section 3.11.1. The
// float encoder must write the shortest decimal that round-trips to the
// same float, on every toolchain: std::to_chars(float) is unavailable in
// libc++ before macOS 13.3 and libc++ has no floating-point
// std::from_chars at all, so these cases pin the observable contract
// rather than the mechanism.

#include "Basalt/Serialization/JsonUtils.h"

#include "Basalt/Core/Result.h"

#include <doctest.h>

#include <limits>

namespace Json = Basalt::Json;

TEST_SUITE("Unit")
{
	TEST_CASE("Serialization: FromFloat writes the shortest round-trip decimal")
	{
		CHECK(Json::Dump(Json::FromFloat(0.1f)) == "0.1\n");
		CHECK(Json::Dump(Json::FromFloat(0.25f)) == "0.25\n");
		CHECK(Json::Dump(Json::FromFloat(-1.5f)) == "-1.5\n");
		// nlohmann keeps a ".0" on whole values so they read back as floats.
		CHECK(Json::Dump(Json::FromFloat(1.0f)) == "1.0\n");
		CHECK(Json::Dump(Json::FromFloat(0.0f)) == "0.0\n");
	}

	TEST_CASE("Serialization: FromFloat round-trips vectors through a document")
	{
		const glm::vec3 source(0.1f, 0.2f, -0.3f);
		const Json::Document document = Json::FromVec3(source);
		const Basalt::Result<Json::Document> reparsed = Json::Parse(Json::Dump(document), "test");
		REQUIRE(reparsed.IsOk());
		const Basalt::Result<glm::vec3> back = Json::ToVec3(reparsed.GetValue(), "round-trip");
		REQUIRE(back.IsOk());
		CHECK(back.GetValue() == source);
	}

	TEST_CASE("Serialization: FromFloat keeps values that need full precision")
	{
		const Basalt::Result<float> back = Json::ToFloat(Json::FromFloat(std::numeric_limits<float>::max()), "max");
		REQUIRE(back.IsOk());
		CHECK(back.GetValue() == std::numeric_limits<float>::max());
	}

	TEST_CASE("Serialization: MergePatch applies RFC 7386")
	{
		const Basalt::Result<Json::Document> baseResult = Json::Parse(
			R"({ "GameVersion": "0.1.0", "Company": "Nobody", "Settings": { "Window": { "Width": 1280, "Height": 720 } } })", "test");
		REQUIRE(baseResult.IsOk());
		const Json::Document& base = baseResult.GetValue();

		// A scalar replaces.
		const Basalt::Result<Json::Document> versionResult = Json::Parse(R"({ "GameVersion": "1.0.0" })", "test");
		const Basalt::Result<Json::Document> patched = Json::MergePatch(base, versionResult.GetValue());
		REQUIRE(patched.IsOk());
		CHECK(patched.GetValue()["GameVersion"].get<std::string>() == "1.0.0");
		CHECK(patched.GetValue()["Company"].get<std::string>() == "Nobody");

		// A nested object merges, so a key the patch does not name survives.
		const Basalt::Result<Json::Document> windowResult = Json::Parse(R"({ "Settings": { "Window": { "Width": 800 } } })", "test");
		const Basalt::Result<Json::Document> merged = Json::MergePatch(base, windowResult.GetValue());
		REQUIRE(merged.IsOk());
		CHECK(merged.GetValue()["Settings"]["Window"]["Width"].get<int>() == 800);
		CHECK(merged.GetValue()["Settings"]["Window"]["Height"].get<int>() == 720);

		// A null removes, and removing a key that is not there is not an error.
		const Basalt::Result<Json::Document> removedResult = Json::Parse(R"({ "Company": null, "Nothing": null })", "test");
		const Basalt::Result<Json::Document> erased = Json::MergePatch(base, removedResult.GetValue());
		REQUIRE(erased.IsOk());
		CHECK(erased.GetValue().contains("Company") == false);

		// An array replaces rather than merges: a partial array is not a thing.
		const Basalt::Result<Json::Document> arrayResult = Json::Parse(R"({ "Scenes": [ "a" ] })", "test");
		const Basalt::Result<Json::Document> withArray = Json::MergePatch(base, arrayResult.GetValue());
		REQUIRE(withArray.IsOk());
		CHECK(withArray.GetValue()["Scenes"].size() == 1);

		// The base is untouched: a caller that validates before applying still needs
		// the document it started from.
		CHECK(base.contains("Company"));

		// A patch that is not an object cannot be merged into anything.
		const Basalt::Result<Json::Document> badPatch = Json::MergePatch(base, Json::Document("scalar"));
		CHECK(badPatch.IsError());
		CHECK(badPatch.GetError().Code == Basalt::ErrorCode::ValidationFailed);
	}
}
