// Basalt base types and macros, docs/design/03-CoreSystems.md section 3.1.1.
// Ownership aliases, the BIT/flag macros and BS_DEBUGBREAK. Platform
// #ifdefs are allowed here (14 section 14.5).

#pragma once

#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace Basalt
{
	// Single-owner pointer.
	template<typename T>
	using Scope = std::unique_ptr<T>;

	// Creates a Scope<T>, perfect-forwarding the constructor arguments.
	template<typename T, typename... Args>
	constexpr Scope<T> CreateScope(Args&&... args)
	{
		return std::make_unique<T>(std::forward<Args>(args)...);
	}

	// Shared-owner pointer.
	template<typename T>
	using Ref = std::shared_ptr<T>;

	// Creates a Ref<T>, perfect-forwarding the constructor arguments.
	template<typename T, typename... Args>
	constexpr Ref<T> CreateRef(Args&&... args)
	{
		return std::make_shared<T>(std::forward<Args>(args)...);
	}

	// Non-owning observer of a Ref.
	template<typename T>
	using WeakRef = std::weak_ptr<T>;
}

// Expands to x; the MSVC __VA_ARGS__ forwarding helper.
#define BS_EXPAND_MACRO(x) x

// Stringifies x.
#define BS_STRINGIFY_MACRO(x) #x

// Bit n as an unsigned mask. The only non-BS_ macro name (14 section 3.2).
#define BIT(x) (1u << (x))

// A lambda capturing this that perfect-forwards all of its arguments to the
// member function fn and returns its result. Usage: BS_BIND_EVENT_FN(Application::OnEvent).
#define BS_BIND_EVENT_FN(fn) [this](auto&&... args) -> decltype(auto) { return (this->*fn)(std::forward<decltype(args)>(args)...); }

#ifdef _MSC_VER
#define BS_DEBUGBREAK() __debugbreak()
#else
// Clang and GCC both understand this one.
#include <csignal>
#define BS_DEBUGBREAK() static_cast<void>(std::raise(SIGTRAP))
#endif

// Defines, for an enum class used as a bit set, the constexpr operators |,
// &, ~, |= and &= working on the underlying type, plus HasFlag(value, flag),
// true when every bit of flag is set in value. Placed at namespace scope
// right after the enum (03 section 3.1.1).
//
// Every generated function is a template constrained to EnumType, so the
// macro argument only ever appears in template-argument positions: the call
// syntax and the semantics are unchanged, but bugprone-macro-parentheses no
// longer flags the type positions (a parenthesised type is not valid C++
// there, so the check can never be satisfied for a plain type parameter).
#define BS_DEFINE_ENUM_FLAG_OPERATORS(EnumType)                                                    \
	template<typename EnumFlag>                                                                    \
		requires std::is_same_v<EnumFlag, EnumType>                                                \
	constexpr EnumFlag operator|(EnumFlag lhs, EnumFlag rhs)                                       \
	{                                                                                              \
		using Underlying = std::underlying_type_t<EnumType>;                                       \
		return static_cast<EnumFlag>(static_cast<Underlying>(lhs) | static_cast<Underlying>(rhs)); \
	}                                                                                              \
	template<typename EnumFlag>                                                                    \
		requires std::is_same_v<EnumFlag, EnumType>                                                \
	constexpr EnumFlag operator&(EnumFlag lhs, EnumFlag rhs)                                       \
	{                                                                                              \
		using Underlying = std::underlying_type_t<EnumType>;                                       \
		return static_cast<EnumFlag>(static_cast<Underlying>(lhs) & static_cast<Underlying>(rhs)); \
	}                                                                                              \
	template<typename EnumFlag>                                                                    \
		requires std::is_same_v<EnumFlag, EnumType>                                                \
	constexpr EnumFlag operator~(EnumFlag value)                                                   \
	{                                                                                              \
		using Underlying = std::underlying_type_t<EnumType>;                                       \
		return static_cast<EnumFlag>(~static_cast<Underlying>(value));                             \
	}                                                                                              \
	template<typename EnumFlag>                                                                    \
		requires std::is_same_v<EnumFlag, EnumType>                                                \
	constexpr EnumFlag& operator|=(EnumFlag& lhs, EnumFlag rhs)                                    \
	{                                                                                              \
		lhs = lhs | rhs;                                                                           \
		return lhs;                                                                                \
	}                                                                                              \
	template<typename EnumFlag>                                                                    \
		requires std::is_same_v<EnumFlag, EnumType>                                                \
	constexpr EnumFlag& operator&=(EnumFlag& lhs, EnumFlag rhs)                                    \
	{                                                                                              \
		lhs = lhs & rhs;                                                                           \
		return lhs;                                                                                \
	}                                                                                              \
	template<typename EnumFlag>                                                                    \
		requires std::is_same_v<EnumFlag, EnumType>                                                \
	constexpr bool HasFlag(EnumFlag value, EnumFlag flag)                                          \
	{                                                                                              \
		return (value & flag) == flag;                                                             \
	}
