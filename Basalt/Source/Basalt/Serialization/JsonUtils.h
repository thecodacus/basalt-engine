// JSON helpers, docs/design/03-CoreSystems.md sections 3.11.1 and 3.11.3.
//
// Namespace Basalt::Json. Json::Document keeps key insertion order. Encoders
// follow the value encodings of 3.11.3 (vectors as arrays, enums as names,
// UUIDs as 16-char hex with null for none); decoders take a context path used
// in every error message.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Reflection/EnumTraits.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Json
{
	// Keys keep insertion order (03 section 3.11.1).
	using Document = nlohmann::ordered_json;

	// Parsing and writing.
	Result<Document> Parse(std::string_view text, std::string_view sourceName);
	Result<Document> ParseFile(const std::filesystem::path& path);
	Result<Document> ParseVirtualFile(std::string_view virtualPath);

	// 2-space indent, "\n" line endings, trailing newline, UTF-8 as is.
	std::string Dump(const Document& document);
	// No whitespace, used by pak cooking.
	std::string DumpCompact(const Document& document);
	Result<void> WriteFile(const std::filesystem::path& path, const Document& document);

	// Encoders (03 section 3.11.1). FromFloat stores the shortest decimal
	// that round-trips the float, as a double.
	Document FromFloat(float value);
	Document FromVec2(const glm::vec2& value);
	Document FromVec3(const glm::vec3& value);
	Document FromVec4(const glm::vec4& value);
	// [x, y, z, w]; glm::quat's constructor is (w, x, y, z).
	Document FromQuat(const glm::quat& quaternion);
	// 16-char hex; UUID::Invalid() becomes null.
	Document FromUUID(UUID id);
	Document FromUUIDList(std::span<const UUID> ids);
	template<typename E>
	Document FromEnum(E value)
	{
		return std::string(Reflection::EnumName(value));
	}

	// Decoders; `context` is a JSON-pointer-like path used in the error
	// messages, e.g. "/Entities/3/Components/Transform/Scale".
	Result<float> ToFloat(const Document& value, std::string_view context);
	Result<int32_t> ToInt32(const Document& value, std::string_view context);
	Result<uint32_t> ToUInt32(const Document& value, std::string_view context);
	Result<bool> ToBool(const Document& value, std::string_view context);
	Result<std::string> ToString(const Document& value, std::string_view context);
	Result<glm::vec2> ToVec2(const Document& value, std::string_view context);
	Result<glm::vec3> ToVec3(const Document& value, std::string_view context);
	Result<glm::vec4> ToVec4(const Document& value, std::string_view context);
	// Returned normalised; zero length is an error.
	Result<glm::quat> ToQuat(const Document& value, std::string_view context);
	// A 16-hex-digit string, or null for UUID::Invalid().
	Result<UUID> ToUUID(const Document& value, std::string_view context);
	Result<std::vector<UUID>> ToUUIDList(const Document& value, std::string_view context);
	template<typename E>
	Result<E> ToEnum(const Document& value, std::string_view context)
	{
		const Result<std::string> decoded = ToString(value, context);
		if (!decoded) return MakeError(ErrorCode::ValidationFailed, "{}: {}", context, decoded.GetError().Message);
		E enumerator{};
		if (!Reflection::EnumFromName(decoded.GetValue(), enumerator))
			return MakeError(ErrorCode::ValidationFailed, "{}: '{}' is not a valid enumerator name", context, decoded.GetValue());
		return enumerator;
	}

	// Object access: GetMember returns NotFound for a missing key and
	// ValidationFailed when the value is not an object; FindMember returns
	// nullptr when missing.
	Result<const Document*> GetMember(const Document& object, std::string_view key, std::string_view context);
	const Document* FindMember(const Document& object, std::string_view key);

	// RFC 7386's JSON Merge Patch: `patch` applied to `base`, in a copy. A null in
	// the patch removes the key, an object is merged recursively and everything else
	// -- scalars and arrays alike -- replaces the value it names. A patch that is not
	// an object is a validation error, which is what makes the result a Result.
	//
	// 11-AgentControl.md section 11.4.3's project.setSettings is the caller: an agent
	// sends the fields it means to change and nothing else.
	Result<Document> MergePatch(const Document& base, const Document& patch);
}
