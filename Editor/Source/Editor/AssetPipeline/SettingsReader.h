// Reading an importer's settings, docs/design/04-AssetSystem.md section 4.4:
// missing keys take the default, an unknown key is ignored with one Warn, a
// value outside its range is clamped with one Warn, and a value of the wrong
// JSON type is an Error with the default.
//
// Every importer reads its settings the same way, and the messages all name the
// asset, because the read runs on a worker thread where the log has no idea
// which file is being imported.

#pragma once

#include "Basalt/Core/Log.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	class SettingsReader
	{
	public:
		SettingsReader(const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
			: m_Settings(settings),
			  m_AssetPath(assetPath),
			  m_Warnings(warnings)
		{
		}

		void Warn(std::string message) const { m_Warnings.emplace_back(std::move(message)); }

		void WrongType(std::string_view key, std::string_view expected) const
		{
			BS_CORE_ERROR_TAG("Asset", "'{}' {} is not {}; the default is used", m_AssetPath, key, expected);
		}

		std::string Enum(std::string_view key, std::string_view fallback) const
		{
			const Json::Document::const_iterator found = m_Settings.find(key);
			if (found == m_Settings.end()) return std::string(fallback);
			if (!found->is_string())
			{
				WrongType(key, "a string");
				return std::string(fallback);
			}
			return found->get<std::string>();
		}

		// The value, or nullopt when the key is absent or of the wrong type; the
		// caller decides what out of range means.
		std::optional<int> Integer(std::string_view key) const
		{
			const Json::Document::const_iterator found = m_Settings.find(key);
			if (found == m_Settings.end()) return std::nullopt;
			if (!found->is_number_integer())
			{
				WrongType(key, "an integer");
				return std::nullopt;
			}
			return found->get<int>();
		}

		std::optional<float> Float(std::string_view key) const
		{
			const Json::Document::const_iterator found = m_Settings.find(key);
			if (found == m_Settings.end()) return std::nullopt;
			if (!found->is_number())
			{
				WrongType(key, "a number");
				return std::nullopt;
			}
			return found->get<float>();
		}

		std::optional<bool> Boolean(std::string_view key) const
		{
			const Json::Document::const_iterator found = m_Settings.find(key);
			if (found == m_Settings.end()) return std::nullopt;
			if (!found->is_boolean())
			{
				WrongType(key, "a boolean");
				return std::nullopt;
			}
			return found->get<bool>();
		}

		// Section 4.4: an unknown key is ignored with a Warn.
		void ReportUnknownKeys(const std::vector<std::string_view>& known) const
		{
			for (const auto& [key, value] : m_Settings.items())
			{
				(void)value;
				const std::string_view name = key;
				if (std::find(known.begin(), known.end(), name) == known.end())
				{
					Warn(std::string(name) + " is not a setting of this importer; ignored");
				}
			}
		}

	private:
		const Json::Document& m_Settings;
		std::string_view m_AssetPath;
		std::vector<std::string>& m_Warnings;
	};
} // namespace Basalt::Editor
