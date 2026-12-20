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

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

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
			descriptor.Type = FieldType::AssetRef;
		else
		{
			static_assert(std::is_same_v<MemberType, std::vector<UUID>>, "BS_ASSET_FIELD needs a UUID or std::vector<UUID> member");
			descriptor.Type = FieldType::AssetRefList;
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

	// Wires the generic, type-erased component hooks (05-ECS-Scene.md section
	// 5.2.7) onto a descriptor. It lives here rather than in Scene/ because it
	// is the one place the component type is still known: BS_REFLECT_COMPONENT
	// calls it from the specialization it expands to, so the hook list cannot
	// drift away from the component list.
	//
	// Two things force the shape below:
	//
	// - The hooks are templates, so they only have to compile where they are
	//   instantiated. Every expansion site includes Scene.h, whose Entity
	//   member templates are the only code allowed to name entt::.
	// - ComponentRegistry.h only forward-declares Entity, and a parameter of an
	//   incomplete class type is ill-formed even in a template body that is
	//   never instantiated. The lambdas therefore take the entity as `auto`;
	//   deduction happens when the lambda converts to the descriptor's function
	//   pointer, at the expansion.
	//
	// Value-carrying components and tag components (empty structs such as
	// InactiveTag) are split into two class template specializations rather than
	// one `if constexpr`: EnTT stores no payload for an empty type, so
	// try_get/emplace/get on it are ill-formed, and a partial specialization is
	// the construct both supported compilers are sure to leave uninstantiated.
	// Scene/Copy and the serializer move a tag through the entity's Active flag,
	// so a tag's hooks are never called and leaving them null is correct rather
	// than a special case.
	template<typename Type, bool IsEmpty>
	struct ComponentHooks
	{
		static void Wire(ComponentDescriptor& descriptor)
		{
			descriptor.Has = [](auto entity) -> bool { return entity.template HasComponent<Type>(); };
			descriptor.TryGet = [](auto entity) -> void* { return static_cast<void*>(entity.template TryGetComponent<Type>()); };
			// Strict, as 03-CoreSystems.md section 3.10.3 specifies: adding a
			// component that is already there is a programming error. A caller
			// that may meet an existing component -- the scene loader, section
			// 5.5.3 -- checks Has first.
			descriptor.Add = [](auto entity) -> void* { return static_cast<void*>(&entity.template AddComponent<Type>()); };
			// The typed counterpart of Add, so a type-erased caller -- the editor's
			// commands, the scene loader, the RPC -- can take a component away the
			// same way it put it there (03-CoreSystems.md section 3.10.3).
			descriptor.Remove = [](auto entity) { entity.template RemoveComponent<Type>(); };
			descriptor.CopyTo = [](auto source, auto destination)
			{
				// Add before taking any reference: an emplace may invalidate the
				// references already held, so nothing is added once the copy writes.
				destination.template GetOrAddComponent<Type>() = source.template GetComponent<Type>();
			};
		}
	};

	template<typename Type>
	struct ComponentHooks<Type, true>
	{
		static void Wire(ComponentDescriptor&) {}
	};

	template<typename Type>
	inline void WireComponentHooks(ComponentDescriptor& descriptor)
	{
		ComponentHooks<Type, std::is_empty_v<Type>>::Wire(descriptor);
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
			ComponentDescriptor descriptor =                                                                         \
				Detail::CollectFields(ScriptName, ComponentFlagsValue, std::vector<FieldDescriptor>{ __VA_ARGS__ }); \
			Detail::WireComponentHooks<Type>(descriptor);                                                            \
			return descriptor;                                                                                       \
		}                                                                                                            \
	}
