// The script class model and the instances made from it: 09-Scripting.md
// sections 9.2, 9.3.1 and 9.3.5.
//
// A class is one loaded script asset: its class table, the callbacks the class
// defines and the `PausedUpdate` flag section 9.2.3 reads at load time. An instance is
// one entity's `self`: a table whose `__index` is the class table, with every
// declared property assigned from the resolved values of section 9.2.3.
//
// Sol2 appears here and only here in the engine's headers, which is what
// section 9.3.1 allows: the class table and the instance table are Lua values
// and nothing else can hold them.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Scripting/ScriptProperties.h"

#include <sol/sol.hpp>

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Basalt::Scripting
{
	// The callbacks of 09-Scripting.md section 9.3.4, in the order the section gives.
	// `Count` is the number of them, and the bitset of `ScriptClass::Callbacks`
	// has `Count` bits.
	enum class ScriptCallback : std::uint8_t
	{
		OnCreate,
		OnEnable,
		OnDisable,
		OnFixedUpdate,
		OnUpdate,
		OnLateUpdate,
		OnCollisionEnter,
		OnCollisionExit,
		OnTriggerEnter,
		OnTriggerExit,
		OnDestroy,
		OnReload,
		Count
	};

	// The Lua name of each callback, which is also the key of the class table it
	// lives under (section 9.3.4).
	inline constexpr std::array<std::string_view, static_cast<std::size_t>(ScriptCallback::Count)> ScriptCallbackNames = { "OnCreate",
		"OnEnable", "OnDisable", "OnFixedUpdate", "OnUpdate", "OnLateUpdate", "OnCollisionEnter", "OnCollisionExit", "OnTriggerEnter",
		"OnTriggerExit", "OnDestroy", "OnReload" };

	// One loaded script asset (section 9.3.1). Owned by the `ScriptEngine` that loaded
	// it, and patched in place on reload (section 9.4), which is why `Table` is a
	// reference to the VM's table and not a copy.
	struct ScriptClass
	{
		// The table goes in through the constructor: a sol2 table has no assignment
		// operator, and there is exactly one moment at which it is known.
		explicit ScriptClass(sol::table table, AssetHandle script) : Script(script), Table(std::move(table)) {}

		AssetHandle Script = UUID::Invalid();
		// The class table. Its metatable is `{ __index = ScriptBase }` (section 9.3.5
		// step 2), which M11.5 fills with the entity and component methods;
		// until then it is null and the class table stands on its own.
		sol::table Table;
		// Which callbacks the class defines: a function value under the callback's
		// name. Filled at load, because a class that defines none of them still
		// gets an instance and simply runs nothing.
		std::bitset<static_cast<std::size_t>(ScriptCallback::Count)> Callbacks;
		// section 9.2.3: read from the class table at load time, not part of the asset.
		bool PausedUpdate = false;
		// The asset's parsed schema, which is what an instance's properties are
		// assigned from (section 9.2.3). Held here so that creating an instance
		// never has to reach back into the asset manager.
		ScriptPropertySchema Properties;
	};

	// One entity's script (section 9.3.1). Created and owned only by `ScriptEngine`;
	// every accessor is read-only.
	class ScriptInstance
	{
	public:
		ScriptInstance() = default;

		[[nodiscard]] UUID GetEntityID() const { return m_EntityID; }
		[[nodiscard]] UUID GetScript() const { return m_Script; }
		// The instance table, whose `__index` is the class table (section 9.3.5 step 2).
		// Sol2's reference, so it is only ever read while its session is active.
		[[nodiscard]] const sol::table& GetSelf() const { return m_Self; }
		[[nodiscard]] bool IsFaulted() const { return m_Faulted; }
		[[nodiscard]] bool IsEnabled() const { return m_Enabled; }

	private:
		friend class ScriptEngine;

		UUID m_EntityID = UUID::Invalid();
		UUID m_Script = UUID::Invalid();
		sol::table m_Self;
		bool m_Faulted = false;
		bool m_Enabled = false;
	};
} // namespace Basalt::Scripting
