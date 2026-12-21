// FieldDescriptor implementation: the per-FieldType Get, Set and IsDefault
// dispatch of docs/design/03-CoreSystems.md section 3.10.1. Set validates
// and clamps by the ApplyPatch rules of section 3.10.3.

#include "Basalt/Reflection/FieldDescriptor.h"

#include "Basalt/Core/Assert.h"

#include <cctype>
#include <cmath>
#include <cstring>

namespace Basalt
{
	std::string_view FieldTypeName(FieldType type)
	{
		switch (type)
		{
			case FieldType::Bool:
				return "Bool";
			case FieldType::Int32:
				return "Int32";
			case FieldType::UInt32:
				return "UInt32";
			case FieldType::Float:
				return "Float";
			case FieldType::Vec2:
				return "Vec2";
			case FieldType::Vec3:
				return "Vec3";
			case FieldType::Vec4:
				return "Vec4";
			case FieldType::Quat:
				return "Quat";
			case FieldType::Color3:
				return "Color3";
			case FieldType::Color4:
				return "Color4";
			case FieldType::BVec3:
				return "BVec3";
			case FieldType::String:
				return "String";
			case FieldType::Enum:
				return "Enum";
			case FieldType::EntityRef:
				return "EntityRef";
			case FieldType::UUIDList:
				return "UUIDList";
			case FieldType::AssetRef:
				return "AssetHandle";
			case FieldType::AssetRefList:
				return "AssetHandleList";
			case FieldType::Custom:
				return "Custom";
		}
		return "Unknown";
	}

	std::string SplitCamelCase(std::string_view name)
	{
		std::string result;
		result.reserve(name.size() + 4);
		for (size_t index = 0; index < name.size(); ++index)
		{
			const bool isUpper = name[index] >= 'A' && name[index] <= 'Z';
			// A space before every capital that starts a word: after a
			// lowercase or digit, or before the last capital of a run
			// ("HTTPServer" -> "HTTP Server").
			const bool startsWord = isUpper && index > 0 &&
				(std::islower(static_cast<unsigned char>(name[index - 1])) ||
					(name[index - 1] >= 'A' && name[index - 1] <= 'Z' && index + 1 < name.size() &&
						std::islower(static_cast<unsigned char>(name[index + 1]))));
			if (startsWord && !result.empty()) result += ' ';
			if (isUpper)
				result += static_cast<char>(name[index] - 'A' + 'a');
			else
				result += name[index];
		}
		return result;
	}

	namespace
	{
		// Reads a member as an unsigned integer of its storage size, widened
		// to 64 bits; used for the numeric scalars and enum fields.
		uint64_t ReadInteger(const void* member, size_t size)
		{
			uint64_t value = 0;
			std::memcpy(&value, member, size);
			return value;
		}

		// True when the variant alternative matches the field type and the
		// numeric payload can be represented (03 section 3.10.3 rules).
		Result<void> ValidateVariant(const FieldDescriptor& descriptor, const FieldValue& value)
		{
			auto wrong = [&]() -> Result<void> {
				return MakeError(
					ErrorCode::ValidationFailed, "field '{}' expects a {} value", descriptor.Name, FieldTypeName(descriptor.Type));
			};

			switch (descriptor.Type)
			{
				case FieldType::Bool:
					if (!std::holds_alternative<bool>(value)) return wrong();
					break;
				case FieldType::Int32:
					if (!std::holds_alternative<int32_t>(value)) return wrong();
					break;
				case FieldType::UInt32:
					if (!std::holds_alternative<uint32_t>(value)) return wrong();
					break;
				case FieldType::Float:
				{
					if (!std::holds_alternative<float>(value)) return wrong();
					const float number = std::get<float>(value);
					if (!std::isfinite(number)) return MakeError(ErrorCode::ValidationFailed, "field '{}' must be finite", descriptor.Name);
					break;
				}
				case FieldType::Vec2:
					if (!std::holds_alternative<glm::vec2>(value)) return wrong();
					break;
				case FieldType::Vec3:
				case FieldType::Color3:
					if (!std::holds_alternative<glm::vec3>(value)) return wrong();
					break;
				case FieldType::Vec4:
				case FieldType::Color4:
					if (!std::holds_alternative<glm::vec4>(value)) return wrong();
					break;
				case FieldType::Quat:
				{
					if (!std::holds_alternative<glm::quat>(value)) return wrong();
					const glm::quat quaternion = std::get<glm::quat>(value);
					if (glm::length(quaternion) == 0.0f)
						return MakeError(ErrorCode::ValidationFailed, "field '{}' is a zero-length quaternion", descriptor.Name);
					break;
				}
				case FieldType::BVec3:
					if (!std::holds_alternative<glm::bvec3>(value)) return wrong();
					break;
				case FieldType::String:
					if (!std::holds_alternative<std::string>(value)) return wrong();
					break;
				case FieldType::Enum:
					if (!std::holds_alternative<int32_t>(value)) return wrong();
					break;
				case FieldType::EntityRef:
				case FieldType::AssetRef:
					if (!std::holds_alternative<UUID>(value)) return wrong();
					break;
				case FieldType::UUIDList:
				case FieldType::AssetRefList:
					if (!std::holds_alternative<std::vector<UUID>>(value)) return wrong();
					break;
				case FieldType::Custom:
					return MakeError(ErrorCode::InvalidState, "field '{}' is Custom; use CustomDeserialize", descriptor.Name);
			}
			return {};
		}
	} // namespace

	namespace
	{
		// The type switch of 03 section 3.10.1, over an already-resolved member
		// address. Get reaches one through Access and GetDefault through
		// DefaultValue, and both want the same reading.
		FieldValue ReadMember(const FieldDescriptor& descriptor, void* member)
		{
			switch (descriptor.Type)
			{
				case FieldType::Bool:
					return *static_cast<bool*>(member);
				case FieldType::Int32:
					return *static_cast<int32_t*>(member);
				case FieldType::UInt32:
					return *static_cast<uint32_t*>(member);
				case FieldType::Float:
					return *static_cast<float*>(member);
				case FieldType::Vec2:
					return *static_cast<glm::vec2*>(member);
				case FieldType::Vec3:
				case FieldType::Color3:
					return *static_cast<glm::vec3*>(member);
				case FieldType::Vec4:
				case FieldType::Color4:
					return *static_cast<glm::vec4*>(member);
				case FieldType::Quat:
					return *static_cast<glm::quat*>(member);
				case FieldType::BVec3:
					return *static_cast<glm::bvec3*>(member);
				case FieldType::String:
					return *static_cast<std::string*>(member);
				case FieldType::Enum:
				{
					// Enum values travel as int32_t (03 section 3.10.1); the member
					// holds the underlying integer of MemberSize bytes.
					const uint64_t raw = ReadInteger(member, descriptor.MemberSize == 0 ? sizeof(int32_t) : descriptor.MemberSize);
					if (descriptor.MemberSize < sizeof(int32_t)) return static_cast<int32_t>(static_cast<uint8_t>(raw));
					return static_cast<int32_t>(static_cast<uint32_t>(raw));
				}
				case FieldType::EntityRef:
				case FieldType::AssetRef:
					return *static_cast<UUID*>(member);
				case FieldType::UUIDList:
				case FieldType::AssetRefList:
					return *static_cast<std::vector<UUID>*>(member);
				case FieldType::Custom:
					BS_CORE_ASSERT(false, "Get is not available on Custom field '{}'", descriptor.Name);
			}
			return {};
		}
	} // namespace

	FieldValue FieldDescriptor::Get(const void* component) const
	{
		BS_CORE_ASSERT(Access != nullptr, "FieldDescriptor '{}' has no access function", Name);
		return ReadMember(*this, Access(const_cast<void*>(component)));
	}

	FieldValue FieldDescriptor::GetDefault() const
	{
		BS_CORE_ASSERT(Type != FieldType::Custom, "GetDefault is not available on Custom field '{}'; use CustomSerialize", Name);
		BS_CORE_ASSERT(DefaultValue != nullptr, "FieldDescriptor '{}' has no default value", Name);
		return ReadMember(*this, const_cast<void*>(DefaultValue));
	}

	Result<void> FieldDescriptor::Set(void* component, const FieldValue& value) const
	{
		if (Type == FieldType::Custom) return MakeError(ErrorCode::InvalidState, "field '{}' is Custom; use CustomDeserialize", Name);
		if (Result<void> validated = ValidateVariant(*this, value); !validated) return validated;

		void* member = Access(component);

		// Clamps numeric scalars and per-component vectors (03 section
		// 3.10.3 rule 3); ApplyPatch logs and reports the clamps.
		const auto clampDouble = [&](auto inValue, auto& out)
		{
			using Out = std::remove_cvref_t<decltype(out)>;
			const double inRange = static_cast<double>(inValue);
			if (Meta.Min && inRange < *Meta.Min)
				out = static_cast<Out>(*Meta.Min);
			else if (Meta.Max && inRange > *Meta.Max)
				out = static_cast<Out>(*Meta.Max);
			else
				out = static_cast<Out>(inRange);
		};

		switch (Type)
		{
			case FieldType::Bool:
				*static_cast<bool*>(member) = std::get<bool>(value);
				break;
			case FieldType::Int32:
				*static_cast<int32_t*>(member) = std::get<int32_t>(value);
				break;
			case FieldType::UInt32:
				*static_cast<uint32_t*>(member) = std::get<uint32_t>(value);
				break;
			case FieldType::Float:
			{
				float clamped = 0.0f;
				clampDouble(std::get<float>(value), clamped);
				*static_cast<float*>(member) = clamped;
				break;
			}
			case FieldType::Vec2:
			{
				glm::vec2 clamped = {};
				glm::vec2 source = std::get<glm::vec2>(value);
				clampDouble(source.x, clamped.x);
				clampDouble(source.y, clamped.y);
				*static_cast<glm::vec2*>(member) = clamped;
				break;
			}
			case FieldType::Vec3:
			case FieldType::Color3:
			{
				glm::vec3 clamped = {};
				glm::vec3 source = std::get<glm::vec3>(value);
				clampDouble(source.x, clamped.x);
				clampDouble(source.y, clamped.y);
				clampDouble(source.z, clamped.z);
				*static_cast<glm::vec3*>(member) = clamped;
				break;
			}
			case FieldType::Vec4:
			case FieldType::Color4:
			{
				glm::vec4 clamped = {};
				glm::vec4 source = std::get<glm::vec4>(value);
				clampDouble(source.x, clamped.x);
				clampDouble(source.y, clamped.y);
				clampDouble(source.z, clamped.z);
				clampDouble(source.w, clamped.w);
				*static_cast<glm::vec4*>(member) = clamped;
				break;
			}
			case FieldType::Quat:
			{
				// Rule 4: quaternions are normalised on write.
				*static_cast<glm::quat*>(member) = glm::normalize(std::get<glm::quat>(value));
				break;
			}
			case FieldType::BVec3:
				*static_cast<glm::bvec3*>(member) = std::get<glm::bvec3>(value);
				break;
			case FieldType::String:
				*static_cast<std::string*>(member) = std::get<std::string>(value);
				break;
			case FieldType::Enum:
			{
				const int32_t number = std::get<int32_t>(value);
				const size_t count = Meta.EnumNames.size();
				if (count == 0 || number < 0 || static_cast<size_t>(number) >= count)
					return MakeError(ErrorCode::ValidationFailed, "field '{}' value {} is not a reflected enumerator", Name, number);
				uint64_t widened = static_cast<uint64_t>(number);
				std::memcpy(member, &widened, MemberSize == 0 ? sizeof(int32_t) : MemberSize);
				break;
			}
			case FieldType::EntityRef:
			case FieldType::AssetRef:
				*static_cast<UUID*>(member) = std::get<UUID>(value);
				break;
			case FieldType::UUIDList:
			case FieldType::AssetRefList:
				*static_cast<std::vector<UUID>*>(member) = std::get<std::vector<UUID>>(value);
				break;
			case FieldType::Custom:
				break;
		}
		return {};
	}

	bool FieldDescriptor::IsDefault(const void* component) const
	{
		if (Type == FieldType::Custom)
		{
			BS_CORE_ASSERT(CustomIsDefault != nullptr, "Custom field '{}' has no CustomIsDefault", Name);
			return CustomIsDefault(component);
		}
		BS_CORE_ASSERT(DefaultValue != nullptr, "FieldDescriptor '{}' has no default value", Name);
		const size_t size = MemberSize == 0 ? sizeof(double) : MemberSize;
		return std::memcmp(Access(const_cast<void*>(component)), DefaultValue, size) == 0;
	}
}
