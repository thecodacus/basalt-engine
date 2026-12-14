// Enum reflection, docs/design/03-CoreSystems.md section 3.10.2.
//
// EnumTraits<E> is declared but never defined, so using an unreflected enum
// is a compile error; BS_REFLECT_ENUM specializes it with the names in value
// order.

#pragma once

#include <cstddef>
#include <iterator>
#include <span>
#include <string_view>
#include <type_traits>

// Use at namespace scope inside `namespace Basalt`, right after the enum
// (03 section 3.10.2); the specialization lands in Basalt::Reflection.
#define BS_REFLECT_ENUM(EnumType, ...)                                                                 \
	template<>                                                                                         \
	struct Reflection::EnumTraits<EnumType>                                                            \
	{                                                                                                  \
		static constexpr std::string_view NamesArray[] = { __VA_ARGS__ };                              \
		static constexpr std::span<const std::string_view> Names{ NamesArray, std::size(NamesArray) }; \
	};

namespace Basalt::Reflection
{
	// Specialized by BS_REFLECT_ENUM with a constexpr span of names in value
	// order; the primary declaration is deliberately never defined
	// (03 section 3.10.2).
	template<typename E>
	struct EnumTraits;

	// The name of `value`, or nullptr when the traits were specialized with
	// too few names for it.
	template<typename E>
	std::string_view EnumName(E value)
	{
		static_assert(std::is_enum_v<E>, "EnumName needs an enum class");
		const auto underlying = static_cast<std::underlying_type_t<E>>(value);
		if (underlying < 0 || static_cast<size_t>(underlying) >= EnumTraits<E>::Names.size()) return {};
		return EnumTraits<E>::Names[static_cast<size_t>(underlying)];
	}

	// The value of `name`, or false when no enumerator carries it.
	template<typename E>
	bool EnumFromName(std::string_view name, E& out)
	{
		static_assert(std::is_enum_v<E>, "EnumFromName needs an enum class");
		const auto names = EnumTraits<E>::Names;
		for (size_t index = 0; index < names.size(); ++index)
		{
			if (names[index] == name)
			{
				using Underlying = std::underlying_type_t<E>;
				out = static_cast<E>(static_cast<Underlying>(index));
				return true;
			}
		}
		return false;
	}
}
