// JSON migrations, docs/design/03-CoreSystems.md section 3.11.2.
//
// Migrations edit a parsed document in place from version N to N+1; files
// are never rewritten implicitly.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <functional>
#include <string_view>

namespace Basalt
{
	// A step from version N to N+1 for one format.
	using MigrationFunction = std::function<Result<void>(Json::Document& document)>;

	class JsonMigrations
	{
	public:
		// At startup, main thread.
		static void SetCurrentVersion(std::string_view format, uint32_t version);
		// Thread-safe after startup.
		static uint32_t GetCurrentVersion(std::string_view format);

		// Registers the step fromVersion -> fromVersion + 1 for a format;
		// registering the same pair twice asserts. At startup, main thread.
		static void Register(std::string_view format, uint32_t fromVersion, MigrationFunction function);

		// Checks "Format" and reads "Version", then applies the migrations
		// in order up to the current version (outcomes: 03 section 3.11.2).
		// On success document["Version"] is the current version; files are
		// never rewritten implicitly. Thread-safe after startup.
		static Result<void> Upgrade(Json::Document& document, std::string_view expectedFormat);
	};
}
