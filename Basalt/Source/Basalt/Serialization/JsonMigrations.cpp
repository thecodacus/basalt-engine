// JsonMigrations implementation, docs/design/03-CoreSystems.md section
// 3.11.2. The registry is filled at startup on the main thread and read-only
// afterwards, which is what makes Upgrade thread-safe per the spec.

#include "Basalt/Serialization/JsonMigrations.h"

#include "Basalt/Core/Assert.h"

#include <map>
#include <mutex>
#include <set>

namespace Basalt
{
	namespace
	{
		// Format name -> (version -> step) and the current versions. The
		// mutex guards the maps; readers only insert during startup.
		struct MigrationStore
		{
			std::map<std::string, uint32_t> CurrentVersions;
			std::map<std::string, std::map<uint32_t, MigrationFunction>> Steps;
			std::set<std::pair<std::string, uint32_t>> RegisteredSteps;
		};

		MigrationStore& Store()
		{
			static MigrationStore s_Store;
			return s_Store;
		}

		std::recursive_mutex& StoreMutex()
		{
			static std::recursive_mutex s_Mutex;
			return s_Mutex;
		}
	} // namespace

	void JsonMigrations::SetCurrentVersion(std::string_view format, uint32_t version)
	{
		const std::lock_guard lock(StoreMutex());
		Store().CurrentVersions[std::string(format)] = version;
	}

	uint32_t JsonMigrations::GetCurrentVersion(std::string_view format)
	{
		const std::lock_guard lock(StoreMutex());
		auto& versions = Store().CurrentVersions;
		const auto iterator = versions.find(std::string(format));
		const bool found = iterator != versions.end();
		BS_CORE_ASSERT(found, "no current version registered for format '{}'", format);
		return found ? iterator->second : 0;
	}

	void JsonMigrations::Register(std::string_view format, uint32_t fromVersion, MigrationFunction function)
	{
		const std::lock_guard lock(StoreMutex());
		const std::pair<std::string, uint32_t> key(std::string(format), fromVersion);
		[[maybe_unused]] const bool inserted = Store().RegisteredSteps.insert(key).second;
		BS_CORE_ASSERT(inserted, "migration '{}' v{} -> v{} is already registered", format, fromVersion, fromVersion + 1);
		Store().Steps[std::string(format)][fromVersion] = std::move(function);
	}

	Result<void> JsonMigrations::Upgrade(Json::Document& document, std::string_view expectedFormat)
	{
		const std::lock_guard lock(StoreMutex());
		const MigrationStore& store = Store();

		if (!document.is_object() || !document.contains("Format")) return MakeError(ErrorCode::ParseError, "Missing \"Format\"");
		const Json::Document& formatValue = document["Format"];
		if (!formatValue.is_string()) return MakeError(ErrorCode::ParseError, "Missing \"Format\"");
		const std::string actualFormat = formatValue.get<std::string>();
		if (actualFormat != expectedFormat)
			return MakeError(ErrorCode::ParseError, "Expected Format '{}' but found '{}'", expectedFormat, actualFormat);

		if (!document.contains("Version") || !document["Version"].is_number_integer() || document["Version"].get<int64_t>() <= 0)
			return MakeError(ErrorCode::ParseError, "Missing or invalid \"Version\" in '{}'", actualFormat);
		const uint32_t documentVersion = static_cast<uint32_t>(document["Version"].get<int64_t>());

		const auto currentIterator = store.CurrentVersions.find(std::string(expectedFormat));
		if (currentIterator == store.CurrentVersions.end())
			return MakeError(ErrorCode::VersionUnsupported, "no migration data for format '{}'", expectedFormat);
		const uint32_t currentVersion = currentIterator->second;

		if (documentVersion > currentVersion)
			return MakeError(ErrorCode::VersionTooNew, "File version {} is newer than this engine supports ({}); update the engine",
				documentVersion, currentVersion);

		const auto stepsIterator = store.Steps.find(std::string(expectedFormat));
		for (uint32_t version = documentVersion; version < currentVersion; ++version)
		{
			const MigrationFunction* step = nullptr;
			if (stepsIterator != store.Steps.end())
			{
				const auto stepIterator = stepsIterator->second.find(version);
				if (stepIterator != stepsIterator->second.end()) step = &stepIterator->second;
			}
			if (step == nullptr) return MakeError(ErrorCode::VersionUnsupported, "No migration for {} v{}", expectedFormat, version);
			if (Result<void> migrated = (*step)(document); !migrated)
				return MakeError(migrated.GetError().Code, "while migrating {} v{} -> v{}: {}", expectedFormat, version, version + 1,
					migrated.GetError().Message);
			document["Version"] = version + 1;
		}

		document["Version"] = currentVersion;
		return {};
	}
}
