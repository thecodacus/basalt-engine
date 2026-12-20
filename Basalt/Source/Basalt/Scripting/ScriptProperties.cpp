#include "Basalt/Scripting/ScriptProperties.h"

#include "Basalt/Core/UUID.h"
#include "Basalt/Scripting/ScriptScratch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <string>
#include <utility>

namespace Basalt
{
	namespace
	{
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

		// Section 9.2.2's types that take no Default: they are set per entity.
		constexpr std::array<ScriptPropertyType, 9> ReferenceTypes = { ScriptPropertyType::Entity, ScriptPropertyType::Prefab,
			ScriptPropertyType::Scene, ScriptPropertyType::Material, ScriptPropertyType::Mesh, ScriptPropertyType::Texture,
			ScriptPropertyType::AudioClip, ScriptPropertyType::Font, ScriptPropertyType::EnvironmentMap };

		// The limits of section 9.2.2.
		constexpr std::size_t MaxPropertyNameLength = 64;
		constexpr std::size_t MaxStringValueBytes = 4096;
		constexpr std::size_t MaxTooltipLength = 256;
		constexpr std::size_t MaxEnumValueLength = 64;
		constexpr double MaxIntegerMagnitude = 9007199254740991.0; // 2^53 - 1

		// The descriptor keys of section 9.2.2.
		constexpr std::array<std::string_view, 6> DescriptorKeys = { "Type", "Default", "Min", "Max", "Values", "Tooltip" };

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
		// the check section 9.2.2 asks for on a String value.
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
		// type (section 9.2.2).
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
			const std::pair<std::string_view, bool> bounds[] = {
				{ "Min", true  },
                { "Max", false }
			};
			for (const auto& bound : bounds)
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

			const bool takesDefault = !IsReferencePropertyType(*type);
			const Json::Document* declared = FindField(descriptor, "Default");
			if (declared == nullptr)
			{
				property.Default = ImplicitPropertyDefault(*type, enumValues);
			}
			else if (!takesDefault)
			{
				extraction.Warnings.push_back(prefix + "'Default' does not apply to this type");
				property.Default = ImplicitPropertyDefault(*type, enumValues);
			}
			else
			{
				std::vector<double> components;
				if (!IsPropertyDefaultValue(property, *declared))
				{
					extraction.Errors.push_back(ScriptError{ 0, prefix + "'Default' does not match '" + typeName + "'" });
					return;
				}
				property.Default = *declared;
			}

			extraction.Properties.push_back(std::move(property));
		}
	} // namespace

	std::string_view ToName(ScriptPropertyType type)
	{
		for (const auto& entry : PropertyTypes)
		{
			if (entry.second == type) return entry.first;
		}
		return {};
	}

	bool IsReferencePropertyType(ScriptPropertyType type)
	{
		return std::find(ReferenceTypes.begin(), ReferenceTypes.end(), type) != ReferenceTypes.end();
	}

	Json::Document ImplicitPropertyDefault(ScriptPropertyType type, const std::vector<std::string>& enumValues)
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
				for (std::size_t index = 0; index < 4; ++index)
					array.push_back(0.0);
				return array;
			case ScriptPropertyType::Color:
				// Section 9.2.2: white, and never negative.
				for (std::size_t index = 0; index < 4; ++index)
					array.push_back(1.0);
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

	bool IsPropertyDefaultValue(const ScriptPropertyDesc& property, const Json::Document& value)
	{
		std::vector<double> components;
		switch (property.Type)
		{
			case ScriptPropertyType::Bool:
				return value.is_boolean();
			case ScriptPropertyType::Int:
				return IsWholeNumber(value);
			case ScriptPropertyType::Float:
				return IsFiniteNumber(value);
			case ScriptPropertyType::String:
				return value.is_string() && value.get<std::string>().size() <= MaxStringValueBytes && IsValidUtf8(value.get<std::string>());
			case ScriptPropertyType::Vec2:
				return ReadComponents(value, 2, components);
			case ScriptPropertyType::Vec3:
				return ReadComponents(value, 3, components);
			case ScriptPropertyType::Vec4:
				return ReadComponents(value, 4, components);
			case ScriptPropertyType::Color:
				if (!ReadComponents(value, 4, components)) return false;
				// Section 9.2.2: a colour is never negative.
				return std::none_of(components.begin(), components.end(), [](double component) { return component < 0.0; });
			case ScriptPropertyType::Quat:
				return ReadComponents(value, 4, components);
			case ScriptPropertyType::Enum:
				if (!value.is_string()) return false;
				return std::find(property.EnumValues.begin(), property.EnumValues.end(), value.get<std::string>()) !=
					property.EnumValues.end();
			default:
				// A reference: section 9.2.2's JSON is a handle's hex form or null.
				// Whether it names something is section 9.3.5's question.
				if (value.is_null()) return true;
				return value.is_string() && UUID::FromString(value.get<std::string>()).IsOk();
		}
	}

	Json::Document NormalizePropertyValue(const ScriptPropertyDesc& property, Json::Document value)
	{
		if (property.Type == ScriptPropertyType::Int || property.Type == ScriptPropertyType::Float)
		{
			const bool bounded = property.Min.has_value() || property.Max.has_value();
			if (!bounded || !value.is_number()) return value;

			const double number = value.get<double>();
			if (property.Min.has_value() && number < *property.Min) return static_cast<double>(*property.Min);
			if (property.Max.has_value() && number > *property.Max) return static_cast<double>(*property.Max);
			return value;
		}

		if (property.Type == ScriptPropertyType::Quat)
		{
			// Section 9.2.2: normalised on load. A zero quaternion has no direction,
			// and the identity is the only normalised thing to fall back to.
			//
			// The arithmetic is here and not in glm because `QuatValue` is written
			// (x, y, z, w), the order of section 9.2.2 and of the Lua type, and
			// glm's constructor takes (w, x, y, z) -- an ordering mismatch that
			// compiles and silently rotates everything.
			std::vector<double> components;
			if (!ReadComponents(value, 4, components)) return value;
			double squared = 0.0;
			for (const double component : components)
				squared += component * component;
			const double length = std::sqrt(squared);
			if (length <= 0.0)
			{
				Json::Document identity = Json::Document::array();
				for (const double component : { 0.0, 0.0, 0.0, 1.0 })
					identity.push_back(component);
				return identity;
			}
			Json::Document unit = Json::Document::array();
			for (const double component : components)
				unit.push_back(component / length);
			return unit;
		}

		return value;
	}

	ScriptPropertySchema::ScriptPropertySchema(std::vector<ScriptPropertyDesc> properties) : m_Properties(std::move(properties))
	{
		std::sort(m_Properties.begin(), m_Properties.end(),
			[](const ScriptPropertyDesc& left, const ScriptPropertyDesc& right) { return left.Name < right.Name; });
		Reindex();
	}

	ScriptPropertySchema::ScriptPropertySchema(const ScriptPropertySchema& other) : m_Properties(other.m_Properties)
	{
		Reindex();
	}

	ScriptPropertySchema::ScriptPropertySchema(ScriptPropertySchema&& other) noexcept : m_Properties(std::move(other.m_Properties))
	{
		Reindex();
	}

	ScriptPropertySchema& ScriptPropertySchema::operator=(const ScriptPropertySchema& other)
	{
		if (this != &other)
		{
			m_Properties = other.m_Properties;
			Reindex();
		}
		return *this;
	}

	ScriptPropertySchema& ScriptPropertySchema::operator=(ScriptPropertySchema&& other) noexcept
	{
		if (this != &other)
		{
			m_Properties = std::move(other.m_Properties);
			Reindex();
		}
		return *this;
	}

	void ScriptPropertySchema::Reindex()
	{
		m_ByName.clear();
		for (ScriptPropertyDesc& property : m_Properties)
		{
			m_ByName.emplace(property.Name, &property);
		}
	}

	const ScriptPropertyDesc* ScriptPropertySchema::Find(std::string_view name) const
	{
		const auto found = m_ByName.find(std::string(name));
		return found == m_ByName.end() ? nullptr : found->second;
	}

	ScriptSchemaResult ParseScriptSchema(std::string_view source, std::string_view chunkName)
	{
		ScriptSchemaResult schema;

		// Section 4.4.8: one scratch state per run, closed with it, and no scene
		// access anywhere in it.
		Scripting::ScratchResult evaluation;
		{
			Scripting::ScratchState state;
			evaluation = state.Evaluate(std::string(source), std::string(chunkName));
		}

		if (!evaluation.Errors.empty())
		{
			schema.Errors = std::move(evaluation.Errors);
			return schema;
		}
		if (!evaluation.IsTable)
		{
			// The wording of section 9.2.1, which is what the console shows once the
			// path is prefixed.
			schema.Errors.push_back(ScriptError{ 0, "Script must return its class table" });
			return schema;
		}

		Extraction extraction;
		const Json::Document* properties = FindField(evaluation.Returned, "Properties");
		if (properties != nullptr)
		{
			if (!properties->is_object())
			{
				extraction.Errors.push_back(ScriptError{ 0, "'Properties' is not a table" });
			}
			else
			{
				// The names are sorted here because a Lua table has no order of its
				// own and section 9.2.2 lists properties sorted by name everywhere
				// they are shown.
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
			}
		}

		schema.Properties = std::move(extraction.Properties);
		schema.Errors = std::move(extraction.Errors);
		schema.Warnings = std::move(extraction.Warnings);
		return schema;
	}

	Result<void> AssignScriptProperty(std::map<std::string, Json::Document>& properties, const ScriptPropertySchema& schema,
		std::string_view name, const Json::Document& value)
	{
		const ScriptPropertyDesc* property = schema.Find(name);
		if (property == nullptr)
		{
			return MakeError(ErrorCode::ValidationFailed, "the script declares no property '{}'", std::string(name));
		}
		// 11-AgentControl.md section 11.4: a null removes an override, and removing
		// one that is not there is not a failure.
		if (value.is_null())
		{
			properties.erase(std::string(name));
			return {};
		}
		if (!IsPropertyDefaultValue(*property, value))
		{
			return MakeError(ErrorCode::ValidationFailed, "property '{}' is not a {}", std::string(name), ToName(property->Type));
		}
		properties[std::string(name)] = value;
		return {};
	}

	std::map<std::string, Json::Document> ResolveScriptProperties(const ScriptPropertySchema& schema,
		const std::map<std::string, Json::Document>& overrides, const std::function<void(const std::string&)>& onInvalid)
	{
		std::map<std::string, Json::Document> resolved;
		for (const ScriptPropertyDesc& property : schema.GetProperties())
		{
			const auto override = overrides.find(property.Name);
			Json::Document value = property.Default;
			if (override != overrides.end())
			{
				if (IsPropertyDefaultValue(property, override->second))
				{
					value = override->second;
				}
				else if (onInvalid)
				{
					// The entity's name is the caller's to add: only it knows which
					// entity the values are for.
					onInvalid(std::format("script property '{}' has invalid value; using default", property.Name));
				}
			}
			resolved.emplace(property.Name, NormalizePropertyValue(property, std::move(value)));
		}
		return resolved;
	}
} // namespace Basalt
