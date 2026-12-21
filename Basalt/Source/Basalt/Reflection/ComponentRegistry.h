// Component descriptor and registry, docs/design/03-CoreSystems.md section
// 3.10.3. One registration per component type drives scene JSON, the
// inspector, Lua, RPC and the coverage tests. The Scene and Entity hooks
// forward-declare Scene/Scene.h and Scene/Entity.h, which arrive with the ECS
// milestone; until then they are always null.

#pragma once

#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/FieldDescriptor.h"

#include <nlohmann/json.hpp>

#include <bit>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <typeindex>
#include <vector>

namespace Basalt
{
	class Scene;
	class Entity;
}

namespace Basalt
{
	// The index of a component in the registry, assigned in registration
	// order (03 section 3.10.3).
	using ComponentTypeId = uint16_t;

	enum class ComponentFlags : uint8_t
	{
		None = 0,
		Required = 1u << 0,
		Internal = 1u << 1,
		RuntimeOnly = 1u << 2,
		HeaderField = 1u << 3,
	};

	// Combining flags yields a bit pattern that is not a single enumerator.
	// Rebuilding the enum through std::bit_cast (rather than static_cast) keeps
	// clang-analyzer's EnumCastOutOfRange from flagging legitimate combinations
	// such as Required | HeaderField as out-of-range values.
	constexpr ComponentFlags operator&(ComponentFlags left, ComponentFlags right)
	{
		return std::bit_cast<ComponentFlags>(static_cast<uint8_t>(static_cast<uint8_t>(left) & static_cast<uint8_t>(right)));
	}
	constexpr ComponentFlags operator|(ComponentFlags left, ComponentFlags right)
	{
		return std::bit_cast<ComponentFlags>(static_cast<uint8_t>(static_cast<uint8_t>(left) | static_cast<uint8_t>(right)));
	}
	constexpr ComponentFlags operator^(ComponentFlags left, ComponentFlags right)
	{
		return std::bit_cast<ComponentFlags>(static_cast<uint8_t>(static_cast<uint8_t>(left) ^ static_cast<uint8_t>(right)));
	}
	constexpr ComponentFlags operator~(ComponentFlags value)
	{
		return std::bit_cast<ComponentFlags>(static_cast<uint8_t>(~static_cast<uint8_t>(value)));
	}

	// One registered component type (03 section 3.10.3). The function
	// pointers are main-thread only and null until the ECS milestone wires
	// them up.
	struct ComponentDescriptor
	{
		std::string Name;     // script/JSON name, e.g. "RigidBody"
		std::string TypeName; // C++ name, e.g. "RigidBodyComponent"
		ComponentTypeId Id = 0;
		ComponentFlags Flags = ComponentFlags::None;
		std::vector<FieldDescriptor> Fields; // declaration order

		Result<void> (*CanAdd)(Scene& scene, Entity entity) = nullptr;
		bool (*Has)(Entity entity) = nullptr;
		void* (*TryGet)(Entity entity) = nullptr;
		void* (*Add)(Entity entity) = nullptr;
		void (*Remove)(Entity entity) = nullptr;
		void (*CopyTo)(Entity source, Entity destination) = nullptr;
		void (*OnAdded)(Scene& scene, Entity entity) = nullptr;
		void (*OnRemoved)(Scene& scene, Entity entity) = nullptr;
		void (*OnChanged)(Scene& scene, Entity entity, std::span<const std::string> changedFields) = nullptr;

		const FieldDescriptor* FindField(std::string_view name) const;
	};

	// Declared but never defined; BS_REFLECT_COMPONENT specializes it per
	// component (03 section 3.10.4). Describe lives in Basalt::Reflection.
	namespace Reflection
	{
		template<typename T>
		ComponentDescriptor Describe();
	} // namespace Reflection

	// Who writes a patch; ReadOnly is enforced for every source except
	// Internal (03 section 3.10.3).
	enum class PatchSource : uint8_t
	{
		Internal = 0,
		Editor,
		Script,
		Rpc,
	};

	struct PatchResult
	{
		std::vector<std::string> ChangedFields;
		// Values outside the range that were clamped; each is logged at Warn.
		std::vector<std::string> ClampedFields;
	};

	// All static, main thread only except where 03 section 3.11.2 says
	// otherwise.
	class ComponentRegistry
	{
	public:
		// Registers the engine components (none until their milestones);
		// Shutdown clears everything so tests can register again.
		static void Initialize();
		static void Shutdown();

		// Builds the descriptor with Describe<T>(); asserts on a duplicate
		// name and on a field that combines RuntimeOnly with Serialize.
		template<typename T>
		static ComponentTypeId Register();

		// Asserts that T is registered.
		template<typename T>
		static const ComponentDescriptor& Get();

		// The same lookup as Get(), but answers nullptr for a type the registry does
		// not hold instead of asserting. The section 5.7.1 runtime hooks use it, so a
		// component the registry does not know -- a test-local one, or a registry that
		// has not been initialised -- skips the hook rather than aborting.
		template<typename T>
		static const ComponentDescriptor* Find();

		static const ComponentDescriptor* FindByName(std::string_view name);
		const ComponentDescriptor& GetById(ComponentTypeId id);
		static std::span<const ComponentDescriptor> GetAll();

		// JSON object of the Serialize fields in declaration order; with
		// omitDefaults, fields equal to their default are left out.
		static nlohmann::ordered_json Serialize(const ComponentDescriptor& descriptor, const void* component, bool omitDefaults);

		// Validates the whole patch first and applies nothing when anything
		// is invalid (03 section 3.10.3 rules); numeric values outside
		// [Min, Max] are clamped and reported.
		// One field's JSON value in both directions (03 section 3.10.3 rule 2 and
		// 3.11.3). Public so that the editor's inspector, the JSON-RPC layer and
		// the Lua proxies all go through one conversion: a rule added to one
		// without the others is a divergence, and 09 section 9.5.5 says a script
		// writes a component field exactly the way the inspector does.
		//
		// `problem` receives "<Field>: <what>" on failure.
		[[nodiscard]] static Result<FieldValue> DecodeField(
			const FieldDescriptor& field, const nlohmann::ordered_json& value, std::string& problem);
		[[nodiscard]] static nlohmann::ordered_json EncodeField(const FieldDescriptor& field, const FieldValue& value);

		static Result<PatchResult> ApplyPatch(
			const ComponentDescriptor& descriptor, void* component, const nlohmann::ordered_json& patch, PatchSource source);

		// A patch object with a non-default, valid value for every Serialize
		// field (03 section 3.10.3 rules).
		static nlohmann::ordered_json GetTestValues(const ComponentDescriptor& descriptor);

		// Installs one descriptor hook that is not the component type's own: the
		// behaviour hooks of 05-ECS-Scene.md section 5.2.7's list, which live in
		// Scene/ because they need `Entity` and `Scene` to be complete.
		// `ComponentHooks::Wire` cannot set them -- this header only
		// forward-declares both types, and a function pointer to a lambda over an
		// incomplete type is ill-formed -- so the registration does it here, where
		// the descriptor is still reachable for writing.
		template<typename T>
		static void SetOnChanged(void (*hook)(Scene&, Entity, std::span<const std::string>));

	private:
		// Implementation detail of the Register/Get class templates.
		static inline std::vector<ComponentDescriptor> s_Descriptors;
		static inline std::vector<std::type_index> s_Types;
	};

	template<typename T>
	ComponentTypeId ComponentRegistry::Register()
	{
		ComponentDescriptor descriptor = Reflection::Describe<T>();
		[[maybe_unused]] const ComponentDescriptor* const existing = FindByName(descriptor.Name);
		BS_CORE_ASSERT(existing == nullptr, "component '{}' is already registered", descriptor.Name);
		// Maybe-unused: the loop body is an assert, and in Dist the assert and
		// with it every use of the loop variable compiles to nothing.
		for ([[maybe_unused]] const FieldDescriptor& field : descriptor.Fields)
			BS_CORE_ASSERT(
				(field.Flags & FieldFlags::RuntimeOnly) == FieldFlags::None || (field.Flags & FieldFlags::Serialize) == FieldFlags::None,
				"field '{}.{}' combines RuntimeOnly with Serialize", descriptor.Name, field.Name);

		descriptor.Id = static_cast<ComponentTypeId>(s_Descriptors.size());
		s_Types.push_back(std::type_index(typeid(T)));
		s_Descriptors.push_back(std::move(descriptor));
		return static_cast<ComponentTypeId>(s_Descriptors.size() - 1);
	}

	template<typename T>
	void ComponentRegistry::SetOnChanged(void (*hook)(Scene&, Entity, std::span<const std::string>))
	{
		const std::type_index type(typeid(T));
		for (size_t index = 0; index < s_Types.size(); ++index)
		{
			if (s_Types[index] != type) continue;
			s_Descriptors[index].OnChanged = hook;
			return;
		}
		BS_CORE_ASSERT(false, "component type {} is not registered", typeid(T).name());
	}

	template<typename T>
	const ComponentDescriptor& ComponentRegistry::Get()
	{
		const std::type_index type(typeid(T));
		for (size_t index = 0; index < s_Types.size(); ++index)
		{
			if (s_Types[index] == type) return s_Descriptors[index];
		}
		BS_CORE_ASSERT(false, "component type {} is not registered", typeid(T).name());
		return s_Descriptors.front();
	}

	template<typename T>
	const ComponentDescriptor* ComponentRegistry::Find()
	{
		const std::type_index type(typeid(T));
		for (size_t index = 0; index < s_Types.size(); ++index)
		{
			if (s_Types[index] == type) return &s_Descriptors[index];
		}
		return nullptr;
	}
}
