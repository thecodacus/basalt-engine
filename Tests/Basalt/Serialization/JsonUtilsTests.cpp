// JsonUtils tests, docs/design/03-CoreSystems.md section 3.11.1. The
// float encoder must write the shortest decimal that round-trips to the
// same float, on every toolchain: std::to_chars(float) is unavailable in
// libc++ before macOS 13.3 and libc++ has no floating-point
// std::from_chars at all, so these cases pin the observable contract
// rather than the mechanism.

#include "Basalt/Serialization/JsonUtils.h"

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
}
