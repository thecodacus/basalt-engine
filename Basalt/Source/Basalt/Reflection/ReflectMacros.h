// Reflection macros, docs/design/03-CoreSystems.md section 3.10.4.
//
// BS_FIELD, BS_COLOR_FIELD, BS_ASSET_FIELD and BS_CUSTOM_FIELD each expand to
// a call that builds one FieldDescriptor from the member of a static
// default-constructed instance named `defaults`, which BS_REFLECT_COMPONENT
// declares. BS_REFLECT_COMPONENT specializes Describe<T>() for the component.

#pragma once

#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Reflection/FieldDescriptor.h"

#include <type_traits>
#include <utility>

namespace Basalt::Detail
{
	// Applies one meta helper to the metadata (03 section 3.10.4); an
	// argument of another type has no overload and is a compile error.
	inline void ApplyMeta(FieldMeta& meta, const Reflection::Range& helper)
	{
		meta.Min = helper.Min;
		meta.Max = helper.Max;
	}
	inline void ApplyMeta(FieldMeta& meta, const Reflection::Step& helper)
	{
		meta.Step = helper.Value;
	}
	inline void ApplyMeta(FieldMeta& meta, const Reflection::Units& helper)
	{
		meta.Units = helper.Text;
	}
	inline void ApplyMeta(FieldMeta& meta, const Reflection::Tooltip& helper)
	{
		meta.Tooltip = helper.Text;
	}
	inline void ApplyMeta(FieldMeta& meta, const Reflection::DisplayName& helper)
	{
		meta.DisplayName = helper.Text;
	}
	inline void ApplyMeta(FieldMeta& meta, const Reflection::TestValue& helper)
	{
		meta.TestValue = helper.Json;
	}

	// Builds one field descriptor for `MemberPtr`; T is the component type and
	// `MemberPtr` a member pointer of T. The enum names come from EnumTraits
	// (03 section 3.10.2): an unreflected enum fails to compile there.
	//
	// The member pointer travels as a non-type template parameter so the
	// Access closure needs no capture: the spec table of 03 section 3.10.1
	// fixes Access to a plain `void* (*)(void*)`.
	template<typename T, typename Member, Member T::*MemberPtr>
	FieldDescriptor MakeField(const T& defaults, std::string_view name, FieldFlags flags)
	{
		using MemberType = std::remove_cvref_t<Member>;

		FieldDescriptor descriptor;
		descriptor.Name = std::string(name);
		descriptor.Type = FieldTypeOf<MemberType>::Value;
		descriptor.Flags = flags;

		FieldMeta& meta = descriptor.Meta;
		if constexpr (std::is_enum_v<MemberType>) meta.EnumNames = Reflection::EnumTraits<MemberType>::Names;
		if (meta.DisplayName.empty()) meta.DisplayName = SplitCamelCase(name);

		descriptor.Access = [](void* component) -> void* { return &(static_cast<T*>(component)->*MemberPtr); };
		descriptor.DefaultValue = &(defaults.*MemberPtr);
		descriptor.MemberSize = sizeof(MemberType);
		return descriptor;
	}

	// BS_FIELD with the optional meta helpers of 03 section 3.10.4.
	template<typename T, typename Member, Member T::*MemberPtr, typename... Helpers>
	FieldDescriptor MakeFieldWithMeta(const T& defaults, std::string_view name, FieldFlags flags, Helpers... helpers)
	{
		FieldDescriptor descriptor = MakeField<T, Member, MemberPtr>(defaults, name, flags);
		(ApplyMeta(descriptor.Meta, helpers), ...);
		if (descriptor.Meta.DisplayName.empty()) descriptor.Meta.DisplayName = SplitCamelCase(name);
		return descriptor;
	}

	// BS_COLOR_FIELD: Color3 for a glm::vec3, Color4 for a glm::vec4
	// (03 section 3.10.4).
	template<typename T, typename Member, Member T::*MemberPtr, typename... Helpers>
	FieldDescriptor MakeColorField(const T& defaults, std::string_view name, FieldFlags flags, Helpers... helpers)
	{
		using MemberType = std::remove_cvref_t<Member>;
		static_assert(std::is_same_v<MemberType, glm::vec3> || std::is_same_v<MemberType, glm::vec4>,
			"BS_COLOR_FIELD needs a glm::vec3 or glm::vec4 member");

		FieldDescriptor descriptor = MakeFieldWithMeta<T, Member, MemberPtr>(defaults, name, flags, helpers...);
		descriptor.Type = std::is_same_v<MemberType, glm::vec3> ? FieldType::Color3 : FieldType::Color4;
		return descriptor;
	}

	// BS_ASSET_FIELD: AssetHandle for a UUID, AssetHandleList for a
	// vector<UUID>, with Meta.AssetKind set (03 section 3.10.4).
	template<typename T, typename Member, Member T::*MemberPtr, typename... Helpers>
	FieldDescriptor MakeAssetField(const T& defaults, uint32_t assetKind, std::string_view name, FieldFlags flags, Helpers... helpers)
	{
		using MemberType = std::remove_cvref_t<Member>;

		FieldDescriptor descriptor = MakeFieldWithMeta<T, Member, MemberPtr>(defaults, name, flags, helpers...);
		if constexpr (std::is_same_v<MemberType, UUID>)
			descriptor.Type = FieldType::AssetHandle;
		else
		{
			static_assert(std::is_same_v<MemberType, std::vector<UUID>>, "BS_ASSET_FIELD needs a UUID or std::vector<UUID> member");
			descriptor.Type = FieldType::AssetHandleList;
		}
		descriptor.Meta.AssetKind = assetKind;
		return descriptor;
	}

	// BS_CUSTOM_FIELD: Custom with the three callbacks of 03 section 3.10.1;
	// they take the member's address (03 section 3.10.4).
	template<typename T, typename Member, Member T::*MemberPtr, typename SerializeFn, typename DeserializeFn, typename IsDefaultFn,
		typename... Helpers>
	FieldDescriptor MakeCustomField(const T& defaults, std::string_view name, FieldFlags flags, SerializeFn serializeFn,
		DeserializeFn deserializeFn, IsDefaultFn isDefaultFn, Helpers... helpers)
	{
		using MemberType = std::remove_cvref_t<Member>;

		FieldDescriptor descriptor;
		descriptor.Name = std::string(name);
		descriptor.Type = FieldType::Custom;
		descriptor.Flags = flags;
		(ApplyMeta(descriptor.Meta, helpers), ...);
		if (descriptor.Meta.DisplayName.empty()) descriptor.Meta.DisplayName = SplitCamelCase(name);

		void* (*access)(void*) = [](void* component) -> void* { return &(static_cast<T*>(component)->*MemberPtr); };
		descriptor.Access = access;
		descriptor.DefaultValue = &(defaults.*MemberPtr);
		descriptor.MemberSize = sizeof(MemberType);
		descriptor.CustomSerialize = [serializeFn, access](const void* component)
		{ return serializeFn(access(const_cast<void*>(component))); };
		descriptor.CustomDeserialize = [deserializeFn, access](void* component, const nlohmann::ordered_json& value)
		{ return deserializeFn(access(component), value); };
		descriptor.CustomIsDefault = [isDefaultFn, access](const void* component)
		{ return isDefaultFn(access(const_cast<void*>(component))); };
		return descriptor;
	}

	// Collects the field descriptors BS_REFLECT_COMPONENT passes to it.
	inline ComponentDescriptor CollectFields(std::string_view scriptName, ComponentFlags flags, std::vector<FieldDescriptor> fields)
	{
		ComponentDescriptor descriptor;
		descriptor.Name = std::string(scriptName);
		descriptor.Flags = flags;
		descriptor.Fields = std::move(fields);
		return descriptor;
	}
}

// BS_FIELD deduces the FieldType from the member type (03 section 3.10.4);
// `defaults` is the static default-constructed component of
// BS_REFLECT_COMPONENT.
#define BS_DEFAULTS_TYPE std::remove_cv_t<std::remove_reference_t<decltype(defaults)>>

#define BS_FIELD(member, flags, ...)                                                                                    \
	Basalt::Detail::MakeFieldWithMeta<BS_DEFAULTS_TYPE, decltype(BS_DEFAULTS_TYPE::member), &BS_DEFAULTS_TYPE::member>( \
		defaults, #member, flags __VA_OPT__(, ) __VA_ARGS__)

#define BS_COLOR_FIELD(member, flags, ...)                                                                           \
	Basalt::Detail::MakeColorField<BS_DEFAULTS_TYPE, decltype(BS_DEFAULTS_TYPE::member), &BS_DEFAULTS_TYPE::member>( \
		defaults, #member, flags __VA_OPT__(, ) __VA_ARGS__)

#define BS_ASSET_FIELD(member, assetType, flags, ...)                                                                \
	Basalt::Detail::MakeAssetField<BS_DEFAULTS_TYPE, decltype(BS_DEFAULTS_TYPE::member), &BS_DEFAULTS_TYPE::member>( \
		defaults, assetType, #member, flags __VA_OPT__(, ) __VA_ARGS__)

#define BS_CUSTOM_FIELD(member, flags, serializeFn, deserializeFn, isDefaultFn, ...)                                  \
	Basalt::Detail::MakeCustomField<BS_DEFAULTS_TYPE, decltype(BS_DEFAULTS_TYPE::member), &BS_DEFAULTS_TYPE::member>( \
		defaults, #member, flags, serializeFn, deserializeFn, isDefaultFn __VA_OPT__(, ) __VA_ARGS__)

// One specialization per component at namespace scope inside namespace
// Basalt (03 section 3.10.4). The descriptor is built once; its DefaultValue
// pointers refer to the static `defaults` instance below.
// The specialization opens the relative `Reflection` namespace: inside
// `namespace Basalt` a qualified `namespace Basalt::Reflection` would not
// reopen the real one.
#define BS_REFLECT_COMPONENT(Type, ScriptName, ComponentFlagsValue, ...)                                             \
	namespace Reflection                                                                                             \
	{                                                                                                                \
		template<>                                                                                                   \
		inline ComponentDescriptor Describe<Type>()                                                                  \
		{                                                                                                            \
			[[maybe_unused]] static const Type defaults{};                                                           \
			static const ComponentDescriptor descriptor =                                                            \
				Detail::CollectFields(ScriptName, ComponentFlagsValue, std::vector<FieldDescriptor>{ __VA_ARGS__ }); \
			return descriptor;                                                                                       \
		}                                                                                                            \
	}
