// The script importer's property schema extraction, docs/design/04-AssetSystem.md
// section 4.4.8 step 5 with the grammar of 09-Scripting.md section 9.2.2.

#include "ScriptImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptScratch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		constexpr std::string_view Extensions[] = { ".lua" };

		// Section 9.2.3: the type names are exactly the enumerator names.
		constexpr std::pair<std::string_view, ScriptPropertyType> PropertyTypes[] = {
			{ "Bool",           ScriptPropertyType::Bool           },
			{ "Int",            ScriptPropertyType::Int            },
			{ "Float",          ScriptPropertyType::Float          },
			{ "String",         ScriptPropertyType::String         },
			{ "Vec2",           ScriptPropertyType::Vec2           },
			{ "Vec3",           ScriptPropertyType::Vec3           },
			{ "Vec4",           ScriptPropertyType::Vec4           },
			{ "Color",          ScriptPropertyType::Color          },
			{ "Quat",           ScriptPropertyType::Quat           },
			{ "Enum",           ScriptPropertyType::Enum           },
			{ "Entity",         ScriptPropertyType::Entity         },
			{ "Prefab",         ScriptPropertyType::Prefab         },
			{ "Scene",          ScriptPropertyType::Scene          },
			{ "Material",       ScriptPropertyType::Material       },
			{ "Mesh",           ScriptPropertyType::Mesh           },
			{ "Texture",        ScriptPropertyType::Texture        },
			{ "AudioClip",      ScriptPropertyType::AudioClip      },
			{ "Font",           ScriptPropertyType::Font           },
			{ "EnvironmentMap", ScriptPropertyType::EnvironmentMap },
		};

		// The limits of section 9.2.2.
		constexpr std::size_t MaxPropertyNameLength = 64;
		constexpr std::size_t MaxStringValueBytes = 4096;
		constexpr std::size_t MaxTooltipLength = 256;
		constexpr std::size_t MaxEnumValueLength = 64;
		constexpr double MaxIntegerMagnitude = 9007199254740991.0; // 2^53 - 1

		// The descriptor keys of section 9.2.2.
		constexpr std::array<std::string_view, 6> DescriptorKeys = { "Type", "Default", "Min", "Max", "Values", "Tooltip" };

		// The types that take no Default (section 9.2.2: they are set per entity,
		// in the inspector, through the RPC or in the scene file).
		constexpr std::array<ScriptPropertyType, 9> AssetPropertyTypes = { ScriptPropertyType::Entity, ScriptPropertyType::Prefab,
			ScriptPropertyType::Scene, ScriptPropertyType::Material, ScriptPropertyType::Mesh, ScriptPropertyType::Texture,
			ScriptPropertyType::AudioClip, ScriptPropertyType::Font, ScriptPropertyType::EnvironmentMap };

		const Json::Document* FindField(const Json::Document& object, std::string_view key)
		{
			const auto found = object.find(key);
			return found == object.end() ? nullptr : &*found;
		}

		const ScriptPropertyType* FindPropertyType(std::string_view name)
		{
			for (const auto& entry : PropertyTypes)
			{
				if (entry.first == name) return &entry.second;
			}
			return nullptr;
		}

		bool IsLetter(char character)
		{
			return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
		}

		bool IsDigit(char character)
		{
			return character >= '0' && character <= '9';
		}

		// Section 9.2.2: `[A-Za-z][A-Za-z0-9_]{0,63}`, and neither a reserved
		// instance key of section 9.2.1 nor one prefixed with an underscore.
		bool IsValidPropertyName(const std::string& name)
		{
			if (name.empty() || name.size() > MaxPropertyNameLength) return false;
			if (name == "Entity" || name.starts_with('_')) return false;
			for (std::size_t index = 0; index < name.size(); ++index)
			{
				const bool allowed =
					index == 0 ? IsLetter(name[index]) : (IsLetter(name[index]) || IsDigit(name[index]) || name[index] == '_');
				if (!allowed) return false;
			}
			return true;
		}

		bool IsEnumValue(const std::string& value)
		{
			if (value.empty() || value.size() > MaxEnumValueLength) return false;
			for (const char character : value)
			{
				if (!IsLetter(character) && !IsDigit(character) && character != '_' && character != ' ') return false;
			}
			return true;
		}

		// nlohmann validates UTF-8 while it builds a string from bytes, which is
		// the check section 9.2.2 asks for on a String default.
		bool IsValidUtf8(const std::string& text)
		{
			try
			{
				return Json::Document(text).is_string();
			}
			catch (const std::exception&)
			{
				return false;
			}
		}

		bool IsFiniteNumber(const Json::Document& value)
		{
			return value.is_number() && std::isfinite(value.get<double>());
		}

		bool IsWholeNumber(const Json::Document& value)
		{
			return IsFiniteNumber(value) && std::floor(value.get<double>()) == value.get<double>() &&
				std::fabs(value.get<double>()) <= MaxIntegerMagnitude;
		}

		// A JSON array of numbers, which is how the scratch state copies a value
		// type (09-Scripting.md section 9.2.2).
		bool ReadComponents(const Json::Document& value, std::size_t count, std::vector<double>& components)
		{
			if (!value.is_array() || value.size() != count) return false;
			components.clear();
			for (const Json::Document& element : value)
			{
				if (!IsFiniteNumber(element)) return false;
				components.push_back(element.get<double>());
			}
			return true;
		}

		bool ValidateDefault(ScriptPropertyType type, const Json::Document& value, const std::vector<std::string>& enumValues,
			std::vector<double>& components);

		// The implicit defaults of section 4.4.8 step 5, in the JSON form of
		// section 9.2.2.
		Json::Document ImplicitDefault(ScriptPropertyType type, const std::vector<std::string>& enumValues)
		{
			Json::Document array = Json::Document::array();
			switch (type)
			{
				case ScriptPropertyType::Bool:
					return false;
				case ScriptPropertyType::Int:
					return 0;
				case ScriptPropertyType::Float:
					return 0.0;
				case ScriptPropertyType::String:
					return std::string{};
				case ScriptPropertyType::Vec2:
					for (std::size_t index = 0; index < 2; ++index)
						array.push_back(0.0);
					return array;
				case ScriptPropertyType::Vec3:
					for (std::size_t index = 0; index < 3; ++index)
						array.push_back(0.0);
					return array;
				case ScriptPropertyType::Vec4:
				case ScriptPropertyType::Color:
					for (std::size_t index = 0; index < 4; ++index)
						array.push_back(type == ScriptPropertyType::Color ? 1.0 : 0.0);
					return array;
				case ScriptPropertyType::Quat:
					for (const double component : { 0.0, 0.0, 0.0, 1.0 })
						array.push_back(component);
					return array;
				case ScriptPropertyType::Enum:
					return enumValues.empty() ? Json::Document{} : Json::Document(enumValues.front());
				default:
					// Entity and the asset types default to no value at all.
					return Json::Document{};
			}
		}

		// The outcome of one script's schema extraction.
		struct Extraction
		{
			std::vector<ScriptPropertyDesc> Properties;
			// A schema error errors the whole asset (section 9.2.2). The messages
			// carry no path: the caller prefixes it.
			std::vector<ScriptError> Errors;
			std::vector<std::string> Warnings;
		};

		// Reads Min and Max. Returns false once an error was recorded.
		bool ReadBounds(const Json::Document& descriptor, ScriptPropertyDesc& property, const std::string& prefix, ScriptPropertyType type,
			Extraction& extraction)
		{
			const bool bounded = type == ScriptPropertyType::Int || type == ScriptPropertyType::Float;
			for (const std::pair<std::string_view, bool> bound : {
					 std::pair<std::string_view, bool>{ "Min", true  },
                      { "Max", false }
            })
			{
				const std::string boundName{ bound.first };
				const Json::Document* value = FindField(descriptor, bound.first);
				if (value == nullptr) continue;
				if (!bounded)
				{
					// Not one of the five schema errors of section 9.2.2, so it is
					// reported and ignored.
					extraction.Warnings.push_back(std::format("{}'{}' applies to Int and Float only", prefix, boundName));
					continue;
				}
				if (!IsFiniteNumber(*value))
				{
					extraction.Errors.push_back(ScriptError{ 0, std::format("{}'{}' is not a number", prefix, boundName) });
					return false;
				}
				const double number = value->get<double>();
				if (type == ScriptPropertyType::Int && std::floor(number) != number)
				{
					extraction.Errors.push_back(ScriptError{ 0, std::format("{}'{}' must be a whole number", prefix, boundName) });
					return false;
				}
				if (bound.second)
				{
					property.Min = number;
				}
				else
				{
					property.Max = number;
				}
			}
			if (property.Min.has_value() && property.Max.has_value() && *property.Min > *property.Max)
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "'Min' is greater than 'Max'" });
				return false;
			}
			return true;
		}

		// Reads Values. Returns false once an error was recorded.
		bool ReadEnumValues(const Json::Document& descriptor, ScriptPropertyType type, std::vector<std::string>& values,
			const std::string& prefix, Extraction& extraction)
		{
			const Json::Document* declared = FindField(descriptor, "Values");
			if (declared == nullptr)
			{
				if (type == ScriptPropertyType::Enum)
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "'Values' is required for an Enum" });
					return false;
				}
				return true;
			}
			if (type != ScriptPropertyType::Enum)
			{
				extraction.Warnings.push_back(prefix + "'Values' applies to Enum only");
				return true;
			}
			if (!declared->is_array() || declared->empty())
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "'Values' must be a non-empty array" });
				return false;
			}
			for (const Json::Document& entry : *declared)
			{
				if (!entry.is_string())
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "every 'Values' entry must be a string" });
					return false;
				}
				const std::string value = entry.get<std::string>();
				if (!IsEnumValue(value))
				{
					extraction.Errors.push_back(ScriptError{ 0, std::format("{}'Values' entry '{}' is not allowed", prefix, value) });
					return false;
				}
				if (std::find(values.begin(), values.end(), value) != values.end())
				{
					extraction.Errors.push_back(ScriptError{ 0, std::format("{}'Values' repeats '{}'", prefix, value) });
					return false;
				}
				values.push_back(value);
			}
			return true;
		}

		// One descriptor: `descriptor` under the property name `name`.
		void ExtractProperty(const std::string& name, const Json::Document& descriptor, Extraction& extraction)
		{
			const std::string prefix = "property '" + name + "': ";
			if (!IsValidPropertyName(name))
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "the name is not a valid identifier" });
				return;
			}
			if (!descriptor.is_object())
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "the descriptor is not a table" });
				return;
			}

			for (const auto& entry : descriptor.items())
			{
				const std::string_view key = entry.key();
				if (std::find(DescriptorKeys.begin(), DescriptorKeys.end(), key) != DescriptorKeys.end()) continue;
				extraction.Warnings.push_back(prefix + "unknown key '" + std::string(key) + "'");
			}

			const Json::Document* typeField = FindField(descriptor, "Type");
			if (typeField == nullptr)
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "'Type' is missing" });
				return;
			}
			if (!typeField->is_string())
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "'Type' is not a string" });
				return;
			}
			const std::string typeName = typeField->get<std::string>();
			const ScriptPropertyType* type = FindPropertyType(typeName);
			if (type == nullptr)
			{
				extraction.Errors.push_back(ScriptError{ 0, prefix + "'" + typeName + "' is not a property type" });
				return;
			}

			ScriptPropertyDesc property;
			property.Name = name;
			property.Type = *type;

			std::vector<std::string> enumValues;
			if (!ReadEnumValues(descriptor, *type, enumValues, prefix, extraction)) return;
			property.EnumValues = enumValues;
			if (!ReadBounds(descriptor, property, prefix, *type, extraction)) return;

			if (const Json::Document* tooltip = FindField(descriptor, "Tooltip"); tooltip != nullptr)
			{
				if (!tooltip->is_string())
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "'Tooltip' is not a string" });
					return;
				}
				property.Tooltip = tooltip->get<std::string>();
				if (property.Tooltip.size() > MaxTooltipLength)
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "'Tooltip' is longer than 256 characters" });
					return;
				}
			}

			const bool takesDefault = std::find(AssetPropertyTypes.begin(), AssetPropertyTypes.end(), *type) == AssetPropertyTypes.end();
			const Json::Document* declared = FindField(descriptor, "Default");
			if (declared == nullptr)
			{
				property.Default = ImplicitDefault(*type, enumValues);
			}
			else if (!takesDefault)
			{
				extraction.Warnings.push_back(prefix + "'Default' does not apply to this type");
				property.Default = ImplicitDefault(*type, enumValues);
			}
			else
			{
				std::vector<double> components;
				if (!ValidateDefault(*type, *declared, enumValues, components))
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "'Default' does not match '" + typeName + "'" });
					return;
				}
				// Section 9.2.2: a colour is never negative.
				const bool negative = std::any_of(components.begin(), components.end(), [](double component) { return component < 0.0; });
				if (*type == ScriptPropertyType::Color && negative)
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "'Default' has a negative colour component" });
					return;
				}
				property.Default = *declared;
			}

			extraction.Properties.push_back(std::move(property));
		}

		bool ValidateDefault(ScriptPropertyType type, const Json::Document& value, const std::vector<std::string>& enumValues,
			std::vector<double>& components)
		{
			switch (type)
			{
				case ScriptPropertyType::Bool:
					return value.is_boolean();
				case ScriptPropertyType::Int:
					return IsWholeNumber(value);
				case ScriptPropertyType::Float:
					return IsFiniteNumber(value);
				case ScriptPropertyType::String:
					return value.is_string() && value.get<std::string>().size() <= MaxStringValueBytes &&
						IsValidUtf8(value.get<std::string>());
				case ScriptPropertyType::Vec2:
					return ReadComponents(value, 2, components);
				case ScriptPropertyType::Vec3:
					return ReadComponents(value, 3, components);
				case ScriptPropertyType::Vec4:
				case ScriptPropertyType::Color:
				case ScriptPropertyType::Quat:
					return ReadComponents(value, 4, components);
				case ScriptPropertyType::Enum:
					return value.is_string() &&
						std::find(enumValues.begin(), enumValues.end(), value.get<std::string>()) != enumValues.end();
				default:
					return value.is_null();
			}
		}

		// The `Properties` table of the returned class table. The names are sorted
		// here because a Lua table has no order of its own and section 9.2.2 lists
		// properties sorted by name everywhere they are shown.
		Extraction ExtractProperties(const Json::Document& returned)
		{
			Extraction extraction;
			const Json::Document* properties = FindField(returned, "Properties");
			if (properties == nullptr) return extraction;
			if (!properties->is_object())
			{
				extraction.Errors.push_back(ScriptError{ 0, "'Properties' is not a table" });
				return extraction;
			}

			std::vector<std::string> names;
			names.reserve(properties->size());
			for (const auto& entry : properties->items())
				names.push_back(entry.key());
			std::sort(names.begin(), names.end());

			for (const std::string& name : names)
			{
				const Json::Document* descriptor = FindField(*properties, name);
				if (descriptor != nullptr) ExtractProperty(name, *descriptor, extraction);
			}
			return extraction;
		}
	} // namespace

	std::span<const std::string_view> ScriptImporter::GetExtensions() const
	{
		return Extensions;
	}

	Json::Document ScriptImporter::GetDefaultSettings() const
	{
		return Json::Document::object();
	}

	Result<void> ScriptImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Section 4.4.1 gives a script no settings at all.
		for (const auto& entry : settings.items())
		{
			BS_CORE_WARN_TAG("Asset", "the script importer has no setting '{}'; ignored", entry.key());
		}
		return {};
	}

	Result<ImportResult> ScriptImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		std::string text(source.GetValue().begin(), source.GetValue().end());
		// A byte-order mark is not part of the source: it would open the chunk with
		// an invisible character and make the first line unparsable.
		if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);

		const std::string chunkName = "@" + context.AssetsRelativePath;

		// Section 4.4.8: one scratch state per import, closed with it, and no scene
		// access anywhere in it.
		Scripting::ScratchResult evaluation;
		{
			Scripting::ScratchState state;
			evaluation = state.Evaluate(text, chunkName);
		}

		std::vector<ScriptError> errors = std::move(evaluation.Errors);
		Extraction extraction;
		if (errors.empty())
		{
			if (!evaluation.IsTable)
			{
				// The wording of 09-Scripting.md section 9.2.1, which is what the
				// console shows once the path is prefixed below.
				errors.push_back(ScriptError{ 0, "Script must return its class table" });
			}
			else
			{
				extraction = ExtractProperties(evaluation.Returned);
				errors = std::move(extraction.Errors);
			}
		}

		// Section 9.2.2: the console shows every reason under the path of the
		// script it belongs to.
		for (const ScriptError& error : errors)
		{
			BS_CORE_ERROR_TAG("Asset", "{}: {}", context.AssetsRelativePath, error.Message);
		}

		ImportResult result;
		result.Warnings = std::move(extraction.Warnings);

		auto script = CreateRef<ScriptAsset>();
		script->SetData(std::move(text), chunkName, std::move(extraction.Properties), std::move(errors));

		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*script);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		result.Blob = blob.GetValue();
		// Section 4.4.9: a script has no dependencies.
		return result;
	}
} // namespace Basalt::Editor
