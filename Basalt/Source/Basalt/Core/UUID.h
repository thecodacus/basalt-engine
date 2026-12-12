// UUID, docs/design/03-CoreSystems.md section 3.1.2.
//
// A 64-bit identifier value type. 0 is the invalid/null UUID; random draws
// stay inside [0x10000, 0x7FFFFFFFFFFFFFFF] because the low range is reserved
// for built-in engine assets (04-AssetSystem.md) and the top bit for
// non-asset pak entries. Uniqueness inside a scene is enforced by Scene, not
// by UUID (03 section 3.1.2).

#pragma once

#include "Basalt/Core/Result.h"

#include <compare>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace Basalt
{
	// A trivially copyable 64-bit identifier, compared by value
	// (03 section 3.1.2). std::hash<Basalt::UUID> is specialized below.
	class UUID
	{
	public:
		// A fresh random value drawn from a thread-local generator; never 0
		// and never in a reserved range (03 section 3.1.2).
		UUID();

		// Wraps `value` as is; built-ins and parsing construct fixed values
		// with this (03 section 3.1.2).
		constexpr explicit UUID(uint64_t value) : m_Value(value) {}

		// The null UUID, value 0.
		static constexpr UUID Invalid() { return UUID(0); }

		constexpr uint64_t GetValue() const { return m_Value; }
		constexpr bool IsValid() const { return m_Value != 0; }

		// Exactly 16 lowercase hex characters, zero-padded
		// (03 section 3.1.2).
		std::string ToString() const;

		// Parses exactly 16 hex digits [0-9a-fA-F]; anything else is an
		// InvalidArgument error. "0000000000000000" parses to Invalid()
		// successfully: the caller decides whether null is allowed
		// (03 section 3.1.2).
		static Result<UUID> FromString(std::string_view text);

		constexpr bool operator==(const UUID& other) const = default;
		constexpr std::strong_ordering operator<=>(const UUID& other) const = default;

	private:
		uint64_t m_Value = 0;
	};
}

namespace std
{
	template<>
	struct hash<Basalt::UUID>
	{
		size_t operator()(const Basalt::UUID& uuid) const noexcept { return std::hash<uint64_t>{}(uuid.GetValue()); }
	};
}
