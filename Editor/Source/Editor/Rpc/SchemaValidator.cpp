// Params validation, Editor/Source/Editor/Rpc/SchemaValidator.h.

#include "SchemaValidator.h"

#include <cmath>
#include <regex>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		void Add(std::vector<RpcValidationError>& errors, const std::string& path, const std::string& message)
		{
			errors.push_back(RpcValidationError{ path, message });
		}

		std::string JoinPath(const std::string& path, const std::string& key)
		{
			return path.empty() ? key : path + "." + key;
		}

		std::string IndexPath(const std::string& path, size_t index)
		{
			return path + "[" + std::to_string(index) + "]";
		}

		std::string JoinStrings(const std::vector<std::string>& parts, const std::string& separator)
		{
			std::string joined;
			for (size_t index = 0; index < parts.size(); ++index)
			{
				if (index != 0) joined += separator;
				joined += parts[index];
			}
			return joined;
		}

		bool IsKnownTypeName(const std::string& name)
		{
			return name == "object" || name == "array" || name == "string" || name == "boolean" || name == "null" || name == "number" ||
				name == "integer";
		}

		// The JSON type name of a value, as JSON Schema spells it.
		const char* TypeNameOf(const Json::Document& value)
		{
			if (value.is_object()) return "object";
			if (value.is_array()) return "array";
			if (value.is_string()) return "string";
			if (value.is_boolean()) return "boolean";
			if (value.is_null()) return "null";
			if (value.is_number_integer()) return "integer";
			if (value.is_number()) return "number";
			return "unknown";
		}

		// What a schema's `type` keyword says, for the message.
		std::string DescribeType(const Json::Document& schema)
		{
			const auto type = schema.find("type");
			if (type == schema.end()) return "any type";
			if (type->is_string()) return type->get<std::string>();
			std::vector<std::string> names;
			if (type->is_array())
			{
				for (const Json::Document& candidate : *type)
				{
					if (candidate.is_string()) names.push_back(candidate.get<std::string>());
				}
			}
			return names.empty() ? std::string("any type") : JoinStrings(names, " or ");
		}

		// UTF-8 code points, which is what minLength and maxLength count.
		size_t CodePointCount(const std::string& text)
		{
			size_t count = 0;
			for (unsigned char character : text)
			{
				if ((character & 0xC0) != 0x80) ++count;
			}
			return count;
		}

		bool MatchesPattern(const std::string& pattern, const std::string& value, std::string& outMessage)
		{
			// Compiled per use on purpose. Patterns appear on two types in the whole
			// dialect -- a UUID and a Time -- and a cache would put a lock in the path
			// section 11.2.1 wants free of locks on the HTTP threads. A pattern that
			// does not compile was rejected by CheckSchema.
			std::regex expression;
			try
			{
				expression.assign(pattern, std::regex_constants::ECMAScript);
			}
			catch (const std::regex_error&)
			{
				outMessage = "the schema's pattern is not a valid regular expression";
				return false;
			}
			return std::regex_match(value, expression);
		}

		bool TypeAllowed(const Json::Document& schema, const Json::Document& value, std::string& actual)
		{
			const auto type = schema.find("type");
			if (type == schema.end()) return true;

			actual = TypeNameOf(value);
			const auto matches = [&actual, &value](const std::string& name)
			{
				if (name == actual) return true;
				// An integer also satisfies `number`.
				return name == "number" && value.is_number();
			};

			if (type->is_string()) return matches(type->get<std::string>());
			if (type->is_array())
			{
				for (const Json::Document& candidate : *type)
				{
					if (candidate.is_string() && matches(candidate.get<std::string>())) return true;
				}
				return false;
			}
			return true; // a `type` that is neither is CheckSchema's problem
		}

		// True when the schema sets an `x-basalt-*` marker. A marker that is not a
		// boolean would be a schema bug, and CheckSchema reports those; reading it
		// with get<bool> here would throw inside an HTTP worker.
		bool HasMarker(const Json::Document& schema, const char* name)
		{
			const auto marker = schema.find(name);
			return marker != schema.end() && marker->is_boolean() && marker->get<bool>();
		}

		// The `x-basalt-*` rules of section 11.3.1 that JSON Schema cannot spell.
		void ApplyExtraRules(
			const Json::Document& schema, const Json::Document& value, const std::string& path, std::vector<RpcValidationError>& errors)
		{
			if (!schema.is_object()) return;

			if (HasMarker(schema, "x-basalt-finite"))
			{
				for (size_t index = 0; index < value.size(); ++index)
				{
					const Json::Document& element = value[index];
					if (!element.is_number()) continue;
					if (std::isfinite(element.get<double>())) continue;
					Add(errors, IndexPath(path, index), "must be a finite number");
				}
			}

			if (HasMarker(schema, "x-basalt-normalise") && value.is_array())
			{
				// Section 11.3.1: the engine normalises a quaternion on input, and a
				// zero-length one cannot be normalised -- that is a ValidationFailed
				// rather than a quaternion of NaN.
				double squaredLength = 0.0;
				for (const Json::Document& component : value)
				{
					if (!component.is_number()) continue;
					const double number = component.get<double>();
					squaredLength += number * number;
				}
				if (squaredLength <= 0.0) Add(errors, path, "a quaternion must not be zero");
			}

			if (HasMarker(schema, "x-basalt-color") && value.is_array())
			{
				// Section 11.3.1: colour is linear and HDR up to 1000, alpha is 0-1.
				size_t index = 0;
				for (const Json::Document& component : value)
				{
					if (component.is_number())
					{
						const double number = component.get<double>();
						const bool isAlpha = index == 3;
						const double high = isAlpha ? 1.0 : 1000.0;
						if (number < 0.0 || number > high)
							Add(errors, IndexPath(path, index), isAlpha ? "alpha is 0 to 1" : "colour components are 0 to 1000");
					}
					++index;
				}
			}

			if (HasMarker(schema, "x-basalt-assethref") && value.is_string())
			{
				if (value.get<std::string>().empty()) Add(errors, path, "an asset reference must not be empty");
			}

			if (HasMarker(schema, "x-basalt-assetspath") && value.is_string())
			{
				const std::string text = value.get<std::string>();
				if (!text.empty() && (text.front() == '/' || text.front() == '\\'))
				{
					Add(errors, path, "an assets path is relative to <Project>/Assets and must not start with a slash");
				}
				size_t position = 0;
				while (position <= text.size())
				{
					const size_t slash = text.find('/', position);
					const std::string part = text.substr(position, slash == std::string::npos ? std::string::npos : slash - position);
					if (part == "..")
					{
						Add(errors, path, "an assets path must not contain ..");
						break;
					}
					if (slash == std::string::npos) break;
					position = slash + 1;
				}
			}
		}

		std::string DescribeAlternative(const std::vector<RpcValidationError>& errors)
		{
			if (errors.empty()) return "";
			std::vector<std::string> messages;
			messages.reserve(errors.size());
			for (const RpcValidationError& error : errors)
			{
				messages.push_back(error.Message);
			}
			return JoinStrings(messages, ", ");
		}

		void ValidateNode(
			const Json::Document& value, const Json::Document& schema, const std::string& path, std::vector<RpcValidationError>& errors)
		{
			if (!schema.is_object()) return;

			std::string actual;
			if (!TypeAllowed(schema, value, actual))
			{
				Add(errors, path, std::string("expected ") + DescribeType(schema) + ", got " + actual);
				// Everything below reads the value through the schema's own types, so
				// one wrong type stops here rather than producing five more messages.
				return;
			}

			if (value.is_number())
			{
				const double number = value.get<double>();
				const auto minimum = schema.find("minimum");
				const auto maximum = schema.find("maximum");
				if (minimum != schema.end() && minimum->is_number() && number < minimum->get<double>())
					Add(errors, path, "must be at least " + std::to_string(minimum->get<double>()));
				if (maximum != schema.end() && maximum->is_number() && number > maximum->get<double>())
					Add(errors, path, "must be at most " + std::to_string(maximum->get<double>()));
			}

			if (const auto allowed = schema.find("enum"); allowed != schema.end() && allowed->is_array())
			{
				bool listed = false;
				for (const Json::Document& candidate : *allowed)
				{
					if (candidate == value)
					{
						listed = true;
						break;
					}
				}
				if (!listed) Add(errors, path, "must be one of the listed values");
			}

			if (value.is_string())
			{
				const std::string text = value.get<std::string>();
				const size_t length = CodePointCount(text);
				const auto minLength = schema.find("minLength");
				const auto maxLength = schema.find("maxLength");
				if (minLength != schema.end() && minLength->is_number_integer() && length < static_cast<size_t>(minLength->get<int64_t>()))
					Add(errors, path, "is shorter than the minimum length");
				if (maxLength != schema.end() && maxLength->is_number_integer() && length > static_cast<size_t>(maxLength->get<int64_t>()))
					Add(errors, path, "is longer than the maximum length");

				const auto pattern = schema.find("pattern");
				if (pattern != schema.end() && pattern->is_string())
				{
					std::string message;
					if (!MatchesPattern(pattern->get<std::string>(), text, message))
					{
						Add(errors, path, message.empty() ? "does not match the required pattern" : message);
					}
				}
			}

			if (value.is_array())
			{
				const auto minimumItems = schema.find("minItems");
				const auto maximumItems = schema.find("maxItems");
				if (minimumItems != schema.end() && minimumItems->is_number_integer() &&
					value.size() < static_cast<size_t>(minimumItems->get<int64_t>()))
					Add(errors, path, "has too few entries");
				if (maximumItems != schema.end() && maximumItems->is_number_integer() &&
					value.size() > static_cast<size_t>(maximumItems->get<int64_t>()))
					Add(errors, path, "has too many entries");

				const auto items = schema.find("items");
				if (items != schema.end() && items->is_object())
				{
					for (size_t index = 0; index < value.size(); ++index)
						ValidateNode(value[index], *items, IndexPath(path, index), errors);
				}
			}

			if (value.is_object())
			{
				const auto required = schema.find("required");
				if (required != schema.end() && required->is_array())
				{
					for (const Json::Document& name : *required)
					{
						if (!name.is_string()) continue;
						if (value.contains(name.get<std::string>())) continue;
						Add(errors, path, "is missing the required parameter '" + name.get<std::string>() + "'");
					}
				}

				const auto properties = schema.find("properties");
				const auto additional = schema.find("additionalProperties");
				// A params schema always names `additionalProperties` (section
				// 11.2.1); one that leaves it out allows unknown parameters, as JSON
				// Schema does.
				const bool allowUnknown = additional == schema.end() || !additional->is_boolean() || additional->get<bool>();

				for (const auto& [key, entry] : value.items())
				{
					const Json::Document* property = nullptr;
					if (properties != schema.end() && properties->is_object())
					{
						const auto found = properties->find(key);
						if (found != properties->end() && found->is_object()) property = &*found;
					}
					if (property != nullptr)
					{
						ValidateNode(entry, *property, JoinPath(path, key), errors);
					}
					else if (!allowUnknown)
					{
						Add(errors, JoinPath(path, key), "is not a parameter of this command");
					}
				}
			}

			const auto anyOf = schema.find("anyOf");
			if (anyOf != schema.end() && anyOf->is_array() && !anyOf->empty())
			{
				std::vector<std::string> reasons;
				bool matched = false;
				for (const Json::Document& alternative : *anyOf)
				{
					if (!alternative.is_object()) continue;
					std::vector<RpcValidationError> subErrors;
					ValidateNode(value, alternative, path, subErrors);
					if (subErrors.empty())
					{
						matched = true;
						break;
					}
					reasons.push_back(DescribeAlternative(subErrors));
				}
				if (!matched) Add(errors, path, "does not match any allowed form: " + JoinStrings(reasons, "; "));
			}

			ApplyExtraRules(schema, value, path, errors);
		}
	} // namespace

	std::vector<RpcValidationError> ValidateParams(const Json::Document& params, const Json::Document& schema)
	{
		std::vector<RpcValidationError> errors;
		ValidateNode(params, schema, std::string(), errors);
		return errors;
	}

	std::vector<RpcValidationError> CheckSchema(const Json::Document& schema, const std::string& path)
	{
		std::vector<RpcValidationError> errors;
		if (!schema.is_object())
		{
			Add(errors, path, "a schema is an object");
			return errors;
		}

		const auto properties = schema.find("properties");

		for (const auto& [keyword, entry] : schema.items())
		{
			if (keyword == "description")
			{
				if (!entry.is_string()) Add(errors, path, "description is a string");
				continue;
			}
			if (keyword.rfind("x-basalt-", 0) == 0)
			{
				if (!entry.is_boolean()) Add(errors, path, keyword + " is a boolean marker");
				continue;
			}
			if (keyword == "type")
			{
				const auto check = [&](const Json::Document& value)
				{
					if (!value.is_string())
					{
						Add(errors, path, "type is a string");
						return;
					}
					if (IsKnownTypeName(value.get<std::string>())) return;
					Add(errors, path, "type '" + value.get<std::string>() + "' is not a JSON type this engine checks");
				};
				if (entry.is_array())
				{
					for (const Json::Document& candidate : entry)
						check(candidate);
				}
				else
				{
					check(entry);
				}
				continue;
			}
			if (keyword == "properties")
			{
				if (!entry.is_object())
				{
					Add(errors, path, "properties is an object");
					continue;
				}
				for (const auto& [key, property] : entry.items())
				{
					for (const RpcValidationError& problem : CheckSchema(property, JoinPath(path, key)))
						errors.push_back(problem);
				}
				continue;
			}
			if (keyword == "required")
			{
				if (!entry.is_array())
				{
					Add(errors, path, "required is an array");
					continue;
				}
				for (const Json::Document& name : entry)
				{
					if (!name.is_string())
					{
						Add(errors, path, "a required entry is a string");
						continue;
					}
					const std::string key = name.get<std::string>();
					if (properties == schema.end() || !properties->is_object() || !properties->contains(key))
						Add(errors, path, "the required parameter '" + key + "' has no property");
				}
				continue;
			}
			if (keyword == "additionalProperties")
			{
				if (!entry.is_boolean() && !entry.is_object()) Add(errors, path, "additionalProperties is a boolean or an object");
				continue;
			}
			if (keyword == "enum")
			{
				if (!entry.is_array() || entry.empty()) Add(errors, path, "enum is a non-empty array");
				continue;
			}
			if (keyword == "items")
			{
				for (const RpcValidationError& problem : CheckSchema(entry, JoinPath(path, "items")))
					errors.push_back(problem);
				continue;
			}
			if (keyword == "anyOf")
			{
				if (!entry.is_array() || entry.empty())
				{
					Add(errors, path, "anyOf is a non-empty array");
					continue;
				}
				for (size_t index = 0; index < entry.size(); ++index)
				{
					for (const RpcValidationError& problem : CheckSchema(entry[index], IndexPath(path, index)))
						errors.push_back(problem);
				}
				continue;
			}
			if (keyword == "minimum" || keyword == "maximum")
			{
				if (!entry.is_number()) Add(errors, path, keyword + " is a number");
				continue;
			}
			if (keyword == "pattern")
			{
				if (!entry.is_string())
				{
					Add(errors, path, "pattern is a string");
					continue;
				}
				// Compiled and matched against nothing, so the only thing that can come
				// back is a pattern that does not compile -- which run time would then
				// believe nothing of.
				std::string message;
				static_cast<void>(MatchesPattern(entry.get<std::string>(), std::string(), message));
				if (!message.empty()) Add(errors, path, message);
				continue;
			}
			if (keyword == "minLength" || keyword == "maxLength" || keyword == "minItems" || keyword == "maxItems")
			{
				if (!entry.is_number_integer() || entry.get<int64_t>() < 0) Add(errors, path, keyword + " is a non-negative integer");
				continue;
			}
			// Anything else is a keyword this engine would ignore, which in a params
			// schema means telling the agent about a rule the engine does not have.
			Add(errors, path, "'" + keyword + "' is not part of the schema subset this engine enforces");
		}
		return errors;
	}
} // namespace Basalt::Editor
