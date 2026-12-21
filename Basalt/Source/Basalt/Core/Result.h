// Result, Error and ErrorCode, docs/design/03-CoreSystems.md section 3.1.3.
//
// Failures caused by input from outside the engine (files, JSON, user, agent
// or script input, OS calls, devices) are returned as Result<T> to the caller;
// asserts never validate such input (section 3.1.3 error policy). The caller
// logs an error once at the boundary that decides what to do; lower layers
// return errors without logging.

#pragma once

#include "Basalt/Core/Assert.h"

#include <spdlog/fmt/fmt.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace Basalt
{
	// The engine-wide error codes (03 section 3.1.3). The values are in the
	// documented order, starting at 0; ErrorCodeToString returns the exact
	// enumerator name.
	enum class ErrorCode : uint16_t
	{
		Unknown = 0,
		InvalidArgument,
		NotFound,
		FileNotFound,
		AlreadyExists,
		IoError,
		ParseError,
		VersionTooNew,
		VersionUnsupported,
		ValidationFailed,
		TypeMismatch,
		OutOfRange,
		Unsupported,
		UnsupportedFormat,
		InvalidState,
		Busy,
		DeviceError,
		GraphicsUnavailable,
		OutOfMemory,
		Timeout,
		Cancelled,
		ImportFailed,
		ScriptError,
		CorruptAsset,
		PhysicsInitFailed,
		PhysicsNoBody,
		PhysicsWrongMotionType,
		AudioInitFailed,
	};

	// The exact enumerator name of the code, e.g. "NotFound" (03 section
	// 3.1.3).
	inline const char* ErrorCodeToString(ErrorCode code)
	{
		switch (code)
		{
			case ErrorCode::Unknown:
				return "Unknown";
			case ErrorCode::InvalidArgument:
				return "InvalidArgument";
			case ErrorCode::NotFound:
				return "NotFound";
			case ErrorCode::FileNotFound:
				return "FileNotFound";
			case ErrorCode::AlreadyExists:
				return "AlreadyExists";
			case ErrorCode::IoError:
				return "IoError";
			case ErrorCode::ParseError:
				return "ParseError";
			case ErrorCode::VersionTooNew:
				return "VersionTooNew";
			case ErrorCode::VersionUnsupported:
				return "VersionUnsupported";
			case ErrorCode::ValidationFailed:
				return "ValidationFailed";
			case ErrorCode::TypeMismatch:
				return "TypeMismatch";
			case ErrorCode::OutOfRange:
				return "OutOfRange";
			case ErrorCode::Unsupported:
				return "Unsupported";
			case ErrorCode::UnsupportedFormat:
				return "UnsupportedFormat";
			case ErrorCode::InvalidState:
				return "InvalidState";
			case ErrorCode::Busy:
				return "Busy";
			case ErrorCode::DeviceError:
				return "DeviceError";
			case ErrorCode::GraphicsUnavailable:
				return "GraphicsUnavailable";
			case ErrorCode::OutOfMemory:
				return "OutOfMemory";
			case ErrorCode::Timeout:
				return "Timeout";
			case ErrorCode::Cancelled:
				return "Cancelled";
			case ErrorCode::ImportFailed:
				return "ImportFailed";
			case ErrorCode::ScriptError:
				return "ScriptError";
			case ErrorCode::CorruptAsset:
				return "CorruptAsset";
			case ErrorCode::PhysicsInitFailed:
				return "PhysicsInitFailed";
			case ErrorCode::PhysicsNoBody:
				return "PhysicsNoBody";
			case ErrorCode::PhysicsWrongMotionType:
				return "PhysicsWrongMotionType";
			case ErrorCode::AudioInitFailed:
				return "AudioInitFailed";
		}
		// Only a value outside the enumeration falls out of the switch. The
		// check does not end the function: MSVC reports the statements after a
		// [[noreturn]] call as unreachable (C4702), which /WX turns into an
		// error, and the fallback keeps the function total in Dist, where the
		// assert compiles away.
		BS_CORE_ASSERT(
			static_cast<uint16_t>(code) <= static_cast<uint16_t>(ErrorCode::CorruptAsset), "ErrorCode is outside the enumeration");
		return "Unknown";
	}

	// A failed operation: a code plus a human-readable message fragment with
	// no trailing period (03 section 3.1.3).
	struct Error
	{
		ErrorCode Code = ErrorCode::Unknown;
		std::string Message;
	};

	// Builds an Error whose message is fmt::format(format, args...)
	// (03 section 3.1.3).
	template<typename... Args>
	Error MakeError(ErrorCode code, fmt::format_string<Args...> format, Args&&... args)
	{
		return Error{ code, fmt::format(format, std::forward<Args>(args)...) };
	}

	// Holds either a T or an Error (03 section 3.1.3). The constructors from
	// either alternative are implicit, so a function returning Result<T> can
	// `return value;` or `return error;`.
	template<typename T>
	class [[nodiscard]] Result
	{
	public:
		Result(const T& value) : m_Storage(value) {}

		Result(T&& value) : m_Storage(std::move(value)) {}

		Result(const Error& error) : m_Storage(error) {}

		Result(Error&& error) : m_Storage(std::move(error)) {}

		bool IsOk() const { return std::holds_alternative<T>(m_Storage); }
		bool IsError() const { return std::holds_alternative<Error>(m_Storage); }
		explicit operator bool() const { return IsOk(); }

		// The value. Calling this on an error is a bug and fails the verify
		// (03 section 3.1.3).
		T& GetValue() &
		{
			VerifyHasValue();
			return std::get<T>(m_Storage);
		}

		const T& GetValue() const&
		{
			VerifyHasValue();
			return std::get<T>(m_Storage);
		}

		T&& GetValue() &&
		{
			VerifyHasValue();
			return std::get<T>(std::move(m_Storage));
		}

		// The error. Calling this on a success is a bug and fails the verify
		// (03 section 3.1.3).
		const Error& GetError() const
		{
			if (IsOk()) [[unlikely]]
				BS_CORE_VERIFY(false, "Result::GetError on success");
			return std::get<Error>(m_Storage);
		}

		// The value, or `fallback` when the result holds an error.
		T ValueOr(T fallback) const& { return IsError() ? std::move(fallback) : std::get<T>(m_Storage); }

	private:
		// Fails the verify when the result holds an error (03 section 3.1.3).
		void VerifyHasValue() const
		{
			if (IsError()) [[unlikely]]
				BS_CORE_VERIFY(false, "Result::GetValue on error: {}", std::get<Error>(m_Storage).Message);
		}

		std::variant<T, Error> m_Storage;
	};

	// The success-only specialization (03 section 3.1.3): default-constructed
	// is a success, and it is constructible from an Error.
	template<>
	class [[nodiscard]] Result<void>
	{
	public:
		Result() = default;

		Result(const Error& error) : m_Error(error) {}

		Result(Error&& error) : m_Error(std::move(error)) {}

		bool IsOk() const { return !m_Error.has_value(); }
		bool IsError() const { return m_Error.has_value(); }
		explicit operator bool() const { return IsOk(); }

		// The error. Calling this on a success is a bug and fails the verify
		// (03 section 3.1.3).
		const Error& GetError() const
		{
			if (IsOk()) [[unlikely]]
				BS_CORE_VERIFY(false, "Result::GetError on success");
			return *m_Error;
		}

	private:
		std::optional<Error> m_Error;
	};
}

// Returns the error of `expr` (any Result) from the enclosing function, which
// must return some Result<U>; `expr` is evaluated exactly once. The error is
// rebuilt from its code and message rather than copied out of the source
// Result's variant (03 section 3.1.3).
#define BS_RETURN_IF_ERROR(expr)                                                                           \
	do                                                                                                     \
	{                                                                                                      \
		auto&& basaltResult = (expr);                                                                      \
		if (basaltResult.IsError()) [[unlikely]]                                                           \
			return Basalt::MakeError(basaltResult.GetError().Code, "{}", basaltResult.GetError().Message); \
	} while (false)

// Evaluates `expr` (a Result<T>) once; on error it rebuilds the error from its
// code and message and returns it from the enclosing function, on success it
// move-assigns the value to the already declared `var` (03 section 3.1.3).
#define BS_TRY_ASSIGN(var, expr)                                                                           \
	do                                                                                                     \
	{                                                                                                      \
		auto&& basaltResult = (expr);                                                                      \
		if (basaltResult.IsError()) [[unlikely]]                                                           \
			return Basalt::MakeError(basaltResult.GetError().Code, "{}", basaltResult.GetError().Message); \
		(var) = std::move(basaltResult).GetValue();                                                        \
	} while (false)
