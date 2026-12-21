// Field model, docs/design/03-CoreSystems.md section 3.10.1.
//
// One reflected field type table drives scene JSON, the inspector, Lua, RPC
// and the coverage tests. This header owns FieldType, FieldFlags, FieldMeta,
// FieldValue and FieldDescriptor; the macro layer (BS_FIELD and friends)
// lives in ReflectMacros.h and the registry in ComponentRegistry.h.

#pragma once

#include "Basalt/Core/Result.h"
#include "Basalt/Core/UUID.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <bit>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace Basalt
{
	// The member type table of 03 section 3.10.1, in the spec's order.
	enum class FieldType : uint8_t
	{
		Bool = 0,
		Int32,
		UInt32,
		Float,
		Vec2,
		Vec3,
		Vec4,
		Quat,
		Color3,
		Color4,
		BVec3,
		String,
		Enum,
		EntityRef,
		UUIDList,
		// The asset-handle kinds are `AssetRef`, not `AssetHandle`: GCC's -Wshadow reads
		// a scoped enumerator as shadowing the namespace-scope `AssetHandle` alias of
		// AssetTypes.h, which every component header includes. The name a field's type
		// is reported under stays "AssetHandle" (FieldTypeName), because that is the
		// type members are declared with (03-CoreSystems.md section 3.10.1).
		AssetRef,
		AssetRefList,
		Custom,
	};

	// A short name for error messages, e.g. "Vec3".
	std::string_view FieldTypeName(FieldType type);

	enum class FieldFlags : uint16_t
	{
		None = 0,
		Serialize = 1u << 0,
		EditorVisible = 1u << 1,
		ReadOnly = 1u << 2,
		ScriptReadable = 1u << 3,
		ScriptWritable = 1u << 4,
		RuntimeOnly = 1u << 5,
		Default = Serialize | EditorVisible | ScriptReadable | ScriptWritable,
	};

	// Combining flags yields a bit pattern that is not a single enumerator.
	// Rebuilding the enum through std::bit_cast (rather than static_cast) keeps
	// clang-analyzer's EnumCastOutOfRange from flagging legitimate combinations
	// such as Serialize | EditorVisible as out-of-range values.
	constexpr FieldFlags operator&(FieldFlags left, FieldFlags right)
	{
		return std::bit_cast<FieldFlags>(static_cast<uint16_t>(static_cast<uint16_t>(left) & static_cast<uint16_t>(right)));
	}
	constexpr FieldFlags operator|(FieldFlags left, FieldFlags right)
	{
		return std::bit_cast<FieldFlags>(static_cast<uint16_t>(static_cast<uint16_t>(left) | static_cast<uint16_t>(right)));
	}
	constexpr FieldFlags operator^(FieldFlags left, FieldFlags right)
	{
		return std::bit_cast<FieldFlags>(static_cast<uint16_t>(static_cast<uint16_t>(left) ^ static_cast<uint16_t>(right)));
	}
	constexpr FieldFlags operator~(FieldFlags value)
	{
		return std::bit_cast<FieldFlags>(static_cast<uint16_t>(~static_cast<uint16_t>(value)));
	}

	// The optional per-field metadata of 03 section 3.10.1, filled by the
	// Range/Step/Units/Tooltip/DisplayName/TestValue helpers.
	struct FieldMeta
	{
		std::optional<double> Min;
		std::optional<double> Max;
		double Step = 0;
		std::string Units;
		std::string Tooltip;
		std::string DisplayName;
		uint32_t AssetKind = 0; // AssetType; None until the asset system lands
		std::span<const std::string_view> EnumNames;
		std::string TestValue;
	};

	// The runtime value of a reflected field (03 section 3.10.1): enum
	// values travel as int32_t, colors as vec3/vec4, entity and asset
	// references as UUID, lists as vector<UUID>.
	using FieldValue = std::variant<bool, int32_t, uint32_t, float, glm::vec2, glm::vec3, glm::vec4, glm::quat, glm::bvec3, std::string,
		UUID, std::vector<UUID>>;

	// The optional meta helpers live in Basalt::Reflection (03 section 3.10.4).
	namespace Reflection
	{
		// The metadata of the optional meta helpers (03 section 3.10.4).
		struct Range
		{
			double Min;
			double Max;
		};
		struct Step
		{
			double Value;
		};
		struct Units
		{
			const char* Text;
		};
		struct Tooltip
		{
			const char* Text;
		};
		struct DisplayName
		{
			const char* Text;
		};
		struct TestValue
		{
			const char* Json;
		};
	} // namespace Reflection

	// One reflected field (03 section 3.10.1). Get, Set and IsDefault are
	// implemented per FieldType in FieldDescriptor.cpp; Set validates and
	// clamps by the ApplyPatch rules of 03 section 3.10.3.
	struct FieldDescriptor
	{
		std::string Name;
		FieldType Type = FieldType::Float;
		FieldFlags Flags = FieldFlags::Default;
		FieldMeta Meta;

		// Returns the address of the member inside a component.
		void* (*Access)(void* component) = nullptr;
		// The member's address inside a static default-constructed instance.
		const void* DefaultValue = nullptr;

		// Implementation detail for BS_FIELD (03 section 3.10.4), not part of
		// the 03 section 3.10.1 table: the member's storage size. Get needs it
		// to widen enum underlying integers into the int32_t variant slot and
		// IsDefault to compare bytes.
		size_t MemberSize = 0;

		std::function<nlohmann::ordered_json(const void* member)> CustomSerialize;
		std::function<Result<void>(void* member, const nlohmann::ordered_json& value)> CustomDeserialize;
		std::function<bool(const void* member)> CustomIsDefault;

		FieldValue Get(const void* component) const;
		// The default, read from the member address DefaultValue names. Get cannot
		// answer this: DefaultValue is the address of the member inside the static
		// default instance, not a pointer to the instance itself. A Custom field has
		// no FieldValue; its default comes from CustomSerialize instead.
		FieldValue GetDefault() const;
		// ValidationFailed on a wrong variant type or a malformed value;
		// numeric values outside [Min, Max] are clamped (03 section 3.10.3).
		Result<void> Set(void* component, const FieldValue& value) const;
		bool IsDefault(const void* component) const;
	};

	// "LinearDamping" -> "Linear Damping", the DisplayName default of
	// 03 section 3.10.1.
	std::string SplitCamelCase(std::string_view name);

	namespace Detail
	{
		// Fires the spec's compile error for unreflected member types.
		template<typename... T>
		struct AlwaysFalse : std::false_type
		{
		};

		// Maps a member type to its FieldType; the primary form is the
		// compile error of 03 section 3.10.4, specializations are provided
		// for the table of 03 section 3.10.1 and for reflected enums.
		template<typename T>
		struct FieldTypeOf
		{
			static_assert(AlwaysFalse<T>::value, "Unsupported reflected field type; use BS_CUSTOM_FIELD");
		};
	} // namespace Detail

#define BS_DEFINE_FIELD_TYPE(Type, FieldTypeValue)             \
	namespace Detail                                           \
	{                                                          \
		template<>                                             \
		struct FieldTypeOf<Type>                               \
		{                                                      \
			static constexpr FieldType Value = FieldTypeValue; \
		};                                                     \
	}

	BS_DEFINE_FIELD_TYPE(bool, FieldType::Bool)
	BS_DEFINE_FIELD_TYPE(int32_t, FieldType::Int32)
	BS_DEFINE_FIELD_TYPE(uint32_t, FieldType::UInt32)
	BS_DEFINE_FIELD_TYPE(float, FieldType::Float)
	BS_DEFINE_FIELD_TYPE(glm::vec2, FieldType::Vec2)
	BS_DEFINE_FIELD_TYPE(glm::vec3, FieldType::Vec3)
	BS_DEFINE_FIELD_TYPE(glm::vec4, FieldType::Vec4)
	BS_DEFINE_FIELD_TYPE(glm::quat, FieldType::Quat)
	BS_DEFINE_FIELD_TYPE(glm::bvec3, FieldType::BVec3)
	BS_DEFINE_FIELD_TYPE(std::string, FieldType::String)
	BS_DEFINE_FIELD_TYPE(UUID, FieldType::EntityRef)
	BS_DEFINE_FIELD_TYPE(std::vector<UUID>, FieldType::UUIDList)

#undef BS_DEFINE_FIELD_TYPE

	namespace Detail
	{
		// Any enum class needs EnumTraits (03 section 3.10.2); BS_FIELD
		// accepts it and records FieldType::Enum.
		template<typename T>
			requires std::is_enum_v<T>
		struct FieldTypeOf<T>
		{
			static constexpr FieldType Value = FieldType::Enum;
		};
	} // namespace Detail

	template<typename T>
	concept ReflectedFieldType = requires { Detail::FieldTypeOf<T>::Value; };
}
