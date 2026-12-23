// JsonUtils implementation, docs/design/03-CoreSystems.md section 3.11.1.

#include "Basalt/Serialization/JsonUtils.h"

#include "Basalt/FileSystem/FileSystem.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace Basalt::Json
{
	namespace
	{
		// Turns a nlohmann parse error's byte offset into the spec's
		// "<source>:<line>:<column>: <what>" (03 section 3.11.1).
		std::string FormatParseError(std::string_view sourceName, const nlohmann::json::parse_error& error, std::string_view text)
		{
			std::size_t line = 1;
			std::size_t column = 1;
			const std::size_t offset = std::min<std::size_t>(error.byte, text.size());
			for (std::size_t index = 0; index < offset; ++index)
			{
				if (text[index] == '\n')
				{
					++line;
					column = 1;
				}
				else
					++column;
			}
			return std::string(sourceName) + ":" + std::to_string(line) + ":" + std::to_string(column) + ": " + error.what();
		}
	} // namespace

	Result<Document> Parse(std::string_view text, std::string_view sourceName)
	{
		try
		{
			return Document::parse(text);
		}
		catch (const nlohmann::json::parse_error& error)
		{
			return MakeError(ErrorCode::ParseError, "{}", FormatParseError(sourceName, error, text));
		}
		catch (const nlohmann::json::exception& error)
		{
			// Not every failure of the parser is a syntax error: a number too large for
			// the library's range throws out_of_range while it is still reading, with no
			// byte offset to report. It is a bad document all the same, and letting the
			// exception leave here would take the process down over a malformed file --
			// which is what the scene fuzzer found on the first long run.
			return MakeError(ErrorCode::ParseError, "{}: {}", sourceName, error.what());
		}
	}

	Result<Document> ParseFile(const std::filesystem::path& path)
	{
		const Result<std::string> text = FileSystem::ReadText(path);
		BS_RETURN_IF_ERROR(text);
		return Parse(text.GetValue(), FileSystem::ToUtf8(path));
	}

	Result<Document> ParseVirtualFile(std::string_view virtualPath)
	{
		// NOTE: VirtualFileSystem is a class without a process-wide instance
		// until a milestone wires it into Application; scene loading owns
		// that. Until then there is nothing to read from.
		(void)virtualPath;
		return MakeError(ErrorCode::InvalidState, "the virtual file system is not mounted yet");
	}

	std::string Dump(const Document& document)
	{
		std::string text = document.dump(2);
		text += '\n';
		return text;
	}

	std::string DumpCompact(const Document& document)
	{
		return document.dump();
	}

	Result<void> WriteFile(const std::filesystem::path& path, const Document& document)
	{
		return FileSystem::WriteText(path, Dump(document));
	}

	Document FromFloat(float value)
	{
		// The shortest round-tripping decimal, parsed as a double so
		// nlohmann prints 0.1 rather than 0.10000000149011612
		// (03 section 3.11.1). std::to_chars(float) is unavailable in
		// libc++ before macOS 13.3 and libc++ has no floating-point
		// std::from_chars at all, so the shortest round-trip is searched
		// with rising %.*g precision + strtof and the winner is parsed
		// with strtod.
		if (!std::isfinite(value)) return Document(static_cast<double>(value));
		char buffer[32];
		// FLT_DECIMAL_DIG digits always round-trip a float, so precision
		// 9 is the guaranteed last round.
		for (int precision = 1; precision <= 9; ++precision)
		{
			const int written = std::snprintf(buffer, sizeof(buffer), "%.*g", precision, static_cast<double>(value));
			if (written <= 0 || std::strtof(buffer, nullptr) != value) continue;
			return Document(std::strtod(buffer, nullptr));
		}
		// Unreachable for finite values; kept so every path returns.
		return Document(static_cast<double>(value));
	}

	namespace
	{
		Document FromVector(const auto& values)
		{
			Document array = Document::array();
			for (const float component : values)
				array.push_back(FromFloat(component));
			return array;
		}
	} // namespace

	Document FromVec2(const glm::vec2& value)
	{
		return FromVector(std::array{ value.x, value.y });
	}
	Document FromVec3(const glm::vec3& value)
	{
		return FromVector(std::array{ value.x, value.y, value.z });
	}
	Document FromVec4(const glm::vec4& value)
	{
		return FromVector(std::array{ value.x, value.y, value.z, value.w });
	}

	Document FromQuat(const glm::quat& quaternion)
	{
		return FromVector(std::array{ quaternion.x, quaternion.y, quaternion.z, quaternion.w });
	}

	Document FromUUID(UUID id)
	{
		if (!id.IsValid()) return Document(nullptr);
		return Document(id.ToString());
	}

	Document FromUUIDList(std::span<const UUID> ids)
	{
		Document array = Document::array();
		for (const UUID id : ids)
			array.push_back(FromUUID(id));
		return array;
	}

	Result<float> ToFloat(const Document& value, std::string_view context)
	{
		if (!value.is_number()) return MakeError(ErrorCode::ValidationFailed, "{}: expected a number", context);
		const double number = value.get<double>();
		if (!std::isfinite(number)) return MakeError(ErrorCode::ValidationFailed, "{}: expected a finite number", context);
		return static_cast<float>(number);
	}

	Result<int32_t> ToInt32(const Document& value, std::string_view context)
	{
		if (!value.is_number_integer()) return MakeError(ErrorCode::ValidationFailed, "{}: expected an integer", context);
		const int64_t number = value.get<int64_t>();
		if (number < std::numeric_limits<int32_t>::min() || number > std::numeric_limits<int32_t>::max())
			return MakeError(ErrorCode::ValidationFailed, "{}: {} is outside the int32 range", context, number);
		return static_cast<int32_t>(number);
	}

	Result<uint32_t> ToUInt32(const Document& value, std::string_view context)
	{
		if (!value.is_number_integer()) return MakeError(ErrorCode::ValidationFailed, "{}: expected an integer", context);
		const int64_t number = value.get<int64_t>();
		if (number < 0 || number > static_cast<int64_t>(std::numeric_limits<uint32_t>::max()))
			return MakeError(ErrorCode::ValidationFailed, "{}: {} is outside the uint32 range", context, number);
		return static_cast<uint32_t>(number);
	}

	Result<bool> ToBool(const Document& value, std::string_view context)
	{
		if (!value.is_boolean()) return MakeError(ErrorCode::ValidationFailed, "{}: expected a boolean", context);
		return value.get<bool>();
	}

	Result<std::string> ToString(const Document& value, std::string_view context)
	{
		if (!value.is_string()) return MakeError(ErrorCode::ValidationFailed, "{}: expected a string", context);
		return value.get<std::string>();
	}

	namespace
	{
		Result<std::vector<double>> ToNumberArray(const Document& value, std::string_view context, size_t count)
		{
			if (!value.is_array() || value.size() != count)
				return MakeError(ErrorCode::ValidationFailed, "{}: expected array of {} numbers", context, count);
			std::vector<double> numbers;
			numbers.reserve(count);
			for (const Document& element : value)
			{
				if (!element.is_number()) return MakeError(ErrorCode::ValidationFailed, "{}: expected array of {} numbers", context, count);
				const double number = element.get<double>();
				if (!std::isfinite(number)) return MakeError(ErrorCode::ValidationFailed, "{}: expected finite numbers", context);
				numbers.push_back(number);
			}
			return numbers;
		}
	} // namespace

	Result<glm::vec2> ToVec2(const Document& value, std::string_view context)
	{
		const Result<std::vector<double>> numbers = ToNumberArray(value, context, 2);
		BS_RETURN_IF_ERROR(numbers);
		const std::vector<double>& n = numbers.GetValue();
		return glm::vec2(static_cast<float>(n[0]), static_cast<float>(n[1]));
	}

	Result<glm::vec3> ToVec3(const Document& value, std::string_view context)
	{
		const Result<std::vector<double>> numbers = ToNumberArray(value, context, 3);
		BS_RETURN_IF_ERROR(numbers);
		const std::vector<double>& n = numbers.GetValue();
		return glm::vec3(static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2]));
	}

	Result<glm::vec4> ToVec4(const Document& value, std::string_view context)
	{
		const Result<std::vector<double>> numbers = ToNumberArray(value, context, 4);
		BS_RETURN_IF_ERROR(numbers);
		const std::vector<double>& n = numbers.GetValue();
		return glm::vec4(static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2]), static_cast<float>(n[3]));
	}

	Result<glm::quat> ToQuat(const Document& value, std::string_view context)
	{
		const Result<std::vector<double>> numbers = ToNumberArray(value, context, 4);
		BS_RETURN_IF_ERROR(numbers);
		const std::vector<double>& n = numbers.GetValue();
		// [x, y, z, w] while glm's constructor is (w, x, y, z)
		// (03 section 3.11.3); normalised, zero length is an error.
		const glm::quat quaternion(static_cast<float>(n[3]), static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2]));
		if (glm::length(quaternion) == 0.0f) return MakeError(ErrorCode::ValidationFailed, "{}: zero-length quaternion", context);
		return glm::normalize(quaternion);
	}

	Result<UUID> ToUUID(const Document& value, std::string_view context)
	{
		if (value.is_null()) return UUID::Invalid();
		const Result<std::string> text = ToString(value, context);
		BS_RETURN_IF_ERROR(text);
		const Result<UUID> parsed = UUID::FromString(text.GetValue());
		if (!parsed) return MakeError(ErrorCode::ValidationFailed, "{}: {}", context, parsed.GetError().Message);
		return parsed.GetValue();
	}

	Result<std::vector<UUID>> ToUUIDList(const Document& value, std::string_view context)
	{
		if (!value.is_array()) return MakeError(ErrorCode::ValidationFailed, "{}: expected an array", context);
		std::vector<UUID> ids;
		ids.reserve(value.size());
		for (const Document& element : value)
		{
			const Result<UUID> id = ToUUID(element, context);
			BS_RETURN_IF_ERROR(id);
			ids.push_back(id.GetValue());
		}
		return ids;
	}

	Result<const Document*> GetMember(const Document& object, std::string_view key, std::string_view context)
	{
		if (!object.is_object()) return MakeError(ErrorCode::ValidationFailed, "{}: expected an object", context);
		const Document* member = FindMember(object, key);
		if (member == nullptr) return MakeError(ErrorCode::NotFound, "{}: missing '{}'", context, key);
		return member;
	}

	const Document* FindMember(const Document& object, std::string_view key)
	{
		if (!object.is_object()) return nullptr;
		const auto iterator = object.find(key);
		if (iterator == object.end()) return nullptr;
		return &*iterator;
	}

	Result<Document> MergePatch(const Document& base, const Document& patch)
	{
		if (!patch.is_object())
		{
			return MakeError(ErrorCode::ValidationFailed, "a merge patch must be an object, not {}", patch.type_name());
		}

		// The base is copied rather than mutated: a caller that validates the
		// result before applying it still needs the document it started from.
		Document result = base.is_object() ? base : Document::object();
		for (const auto& [key, value] : patch.items())
		{
			if (value.is_null())
			{
				result.erase(key);
				continue;
			}
			if (value.is_object() && result.contains(key) && result[key].is_object())
			{
				Result<Document> merged = MergePatch(result[key], value);
				if (merged.IsError()) return merged;
				result[key] = merged.GetValue();
				continue;
			}
			result[key] = value;
		}
		return result;
	}
}
