// JSON migration framework tests, docs/design/03-CoreSystems.md section
// 3.11.2. The engine's own migrations, with their before/after fixtures,
// arrive with the components in M3.6 ("Serialization: migrations run in
// order"); this file covers the framework itself: ordered step application
// and the version, format and step-error paths. The registry is process
// wide, so every case registers under a distinct format name to stay
// isolated from the others.

#include "Basalt/Serialization/JsonMigrations.h"

#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <doctest.h>

#include <cstdint>
#include <string>
#include <string_view>

using Basalt::ErrorCode;
using Basalt::JsonMigrations;
using Basalt::MakeError;
using Basalt::Result;
namespace Json = Basalt::Json;

namespace
{
	// Parses `json` into a migration input document; every fixture below is
	// valid, so a parse failure is a bug in this file.
	Json::Document MakeDocument(std::string_view json)
	{
		const Result<Json::Document> parsed = Json::Parse(json, "migration-test");
		REQUIRE(parsed.IsOk());
		return parsed.GetValue();
	}
}

TEST_SUITE("Unit")
{
	TEST_CASE("Serialization: JsonMigrations upgrades a document")
	{
		// A single step runs and the version advances to the current one.
		{
			JsonMigrations::SetCurrentVersion("JsonMig_Single", 2);
			JsonMigrations::Register("JsonMig_Single", 1,
				[](Json::Document& document) -> Result<void>
				{
					document["Migrated"] = true;
					return {};
				});
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_Single","Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Single");
			REQUIRE(result.IsOk());
			CHECK(document["Version"].get<uint32_t>() == 2);
			CHECK(document["Migrated"].get<bool>() == true);
		}

		// Steps run in order from the document version up to the current one.
		{
			JsonMigrations::SetCurrentVersion("JsonMig_Order", 3);
			JsonMigrations::Register("JsonMig_Order", 1,
				[](Json::Document& document) -> Result<void>
				{
					document["Path"] = "1->2";
					return {};
				});
			JsonMigrations::Register("JsonMig_Order", 2,
				[](Json::Document& document) -> Result<void>
				{
					const std::string path = document["Path"].get<std::string>();
					document["Path"] = path + " -> 2->3";
					return {};
				});
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_Order","Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Order");
			REQUIRE(result.IsOk());
			CHECK(document["Version"].get<uint32_t>() == 3);
			CHECK(document["Path"].get<std::string>() == "1->2 -> 2->3");
		}

		// A document already at the current version passes through untouched.
		{
			JsonMigrations::SetCurrentVersion("JsonMig_Current", 2);
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_Current","Version":2})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Current");
			REQUIRE(result.IsOk());
			CHECK(document["Version"].get<uint32_t>() == 2);
		}
	}

	TEST_CASE("Serialization: JsonMigrations rejects invalid migrations")
	{
		// A gap in the step chain is unsupported.
		{
			JsonMigrations::SetCurrentVersion("JsonMig_Gap", 3);
			JsonMigrations::Register("JsonMig_Gap", 1, [](Json::Document& document) -> Result<void> { return {}; });
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_Gap","Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Gap");
			CHECK_FALSE(result.IsOk());
			CHECK(result.GetError().Code == ErrorCode::VersionUnsupported);
		}

		// A document newer than the engine supports is rejected.
		{
			JsonMigrations::SetCurrentVersion("JsonMig_TooNew", 2);
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_TooNew","Version":5})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_TooNew");
			CHECK_FALSE(result.IsOk());
			CHECK(result.GetError().Code == ErrorCode::VersionTooNew);
		}

		// A format the engine has never registered is unsupported.
		{
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_Unknown","Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Unknown");
			CHECK_FALSE(result.IsOk());
			CHECK(result.GetError().Code == ErrorCode::VersionUnsupported);
		}

		// A Format field that does not match the expected format is a parse error.
		{
			Json::Document document = MakeDocument(R"({"Format":"SomeOtherFormat","Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Mismatch");
			CHECK_FALSE(result.IsOk());
			CHECK(result.GetError().Code == ErrorCode::ParseError);
		}

		// A missing Format field is a parse error.
		{
			Json::Document document = MakeDocument(R"({"Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_NoFormat");
			CHECK_FALSE(result.IsOk());
			CHECK(result.GetError().Code == ErrorCode::ParseError);
		}

		// A step that fails propagates its error code and message with context.
		{
			JsonMigrations::SetCurrentVersion("JsonMig_Failing", 2);
			JsonMigrations::Register("JsonMig_Failing", 1,
				[](Json::Document& document) -> Result<void> { return MakeError(ErrorCode::ValidationFailed, "boom"); });
			Json::Document document = MakeDocument(R"({"Format":"JsonMig_Failing","Version":1})");
			const Result<void> result = JsonMigrations::Upgrade(document, "JsonMig_Failing");
			CHECK_FALSE(result.IsOk());
			CHECK(result.GetError().Code == ErrorCode::ValidationFailed);
			CHECK(result.GetError().Message.find("while migrating") != std::string::npos);
			CHECK(result.GetError().Message.find("boom") != std::string::npos);
		}
	}
}
