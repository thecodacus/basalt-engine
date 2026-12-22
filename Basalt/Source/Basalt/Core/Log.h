// Basalt logging, docs/design/03-CoreSystems.md section 3.2.
//
// Two spdlog loggers ("Core" and "Script"), each with a console sink and a
// rotating file sink, plus a fixed-capacity ring buffer that the editor and
// the tests query. Writes are thread-safe; Log::Init and Log::Shutdown are
// main-thread only.
//
// Tags are a closed list (03 section 3.2.3): Core, Platform, Renderer,
// Vulkan, Asset, Scene, Physics, Audio, Script, Editor, Rpc, Export, Test,
// Input, FileSystem. A new tag requires adding it to that list.

#pragma once

#include <spdlog/fmt/fmt.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	enum class LogLevel : uint8_t
	{
		Trace = 0,
		Info,
		Warn,
		Error,
		Critical
	};

	enum class LogSource : uint8_t
	{
		Core = 0,
		Script
	};

	// The exact enumerator name of a level: "Trace", "Error", "Critical". The
	// console's filter and the RPC layer's log level both report it, so it is spelled
	// once.
	[[nodiscard]] const char* LogLevelToString(LogLevel level);

	// One log record, as stored in the ring buffer (03 section 3.2.1).
	struct LogRecord
	{
		uint64_t Sequence = 0;                        // 1, 2, 3, ... per process; never reused
		std::chrono::system_clock::time_point Time{}; // when Write was called
		LogLevel Level = LogLevel::Info;
		LogSource Source = LogSource::Core;
		std::string Tag; // one of the closed tag list; "Script" for Lua
		std::string Message;
		std::string File;         // Lua chunk name for script records, else empty
		uint32_t Line = 0;        // Lua line for script records, else 0
		uint32_t ThreadIndex = 0; // 0 = main thread, 255 = any other thread
	};

	// The result of Log::Query (03 section 3.2.1).
	struct LogQueryResult
	{
		std::vector<LogRecord> Records; // oldest first
		uint64_t NextSequence = 0;      // pass as afterSequence next time
		bool Truncated = false;         // true if records after the cursor were already evicted
	};

	// Everything Log::Init needs (03 section 3.2.1).
	struct LogSpecification
	{
		std::filesystem::path LogFile; // full path; parent directories are created
		LogLevel ConsoleLevel = LogLevel::Trace;
		LogLevel FileLevel = LogLevel::Trace;
		bool EnableConsole = true; // false in Dist
		uint32_t RingBufferCapacity = 10000;
		uint32_t MaxFileSizeBytes = 5u * 1024u * 1024u; // 5 MiB per rotating file
		uint32_t MaxFiles = 5;                          // rotated files kept
	};

	// The name of `level` as a command line spells it ("warn"), or null when the
	// text names no level. 03 section 3.2.1's `--log-level`.
	[[nodiscard]] std::optional<LogLevel> LogLevelFromName(std::string_view name);

	// The log facade. All static; thread-safe unless stated (03 section 3.2.1).
	class Log
	{
	public:
		// Main thread only; first thing after command-line parsing. Calling
		// it again shuts the previous configuration down first.
		static void Init(const LogSpecification& specification);

		// Main thread only; last thing before exit; flushes.
		static void Shutdown();

		static void SetLevel(LogLevel level);
		static LogLevel GetLevel();

		// tag must be a string literal or otherwise outlive the call.
		static void Write(LogLevel level, std::string_view tag, std::string message);

		// As Write, with Source = Script, Tag = "Script", File = chunkName, Line = line.
		static void WriteScript(LogLevel level, std::string_view chunkName, uint32_t line, std::string message);

		// Ring-buffer read (03 section 3.2.4).
		static LogQueryResult Query(uint64_t afterSequence, LogLevel minLevel, size_t limit, std::span<const std::string> tags = {});

		// The last assigned sequence, 0 if none.
		static uint64_t GetLatestSequence();

		// Empties the ring buffer; sequence numbers keep increasing.
		static void ClearRingBuffer();

		// Error and Critical records not matched by an expectation, total or for one tag.
		static uint32_t GetUnexpectedErrorCount();
		static uint32_t GetUnexpectedErrorCount(std::string_view tag);

		static void ResetErrorCounter();

		// A stack of ECMAScript regexes, matched against "<Tag>: <Message>".
		static void PushExpectedError(const std::string& regexPattern);
		static void PopExpectedError();

		// Flushes all spdlog sinks.
		static void Flush();

		// True between Init and Shutdown.
		static bool IsInitialized();
	};
}

// The logging macros (03 section 3.2.2). Trace compiles out in Dist, so its
// arguments are not evaluated there.

#if BS_DIST
#define BS_CORE_TRACE(...) ((void)0)
#define BS_CORE_TRACE_TAG(tag, ...) ((void)0)
#else
#define BS_CORE_TRACE(...) ::Basalt::Log::Write(::Basalt::LogLevel::Trace, "Core", fmt::format(__VA_ARGS__))
#define BS_CORE_TRACE_TAG(tag, ...) ::Basalt::Log::Write(::Basalt::LogLevel::Trace, tag, fmt::format(__VA_ARGS__))
#endif

#define BS_CORE_INFO(...) ::Basalt::Log::Write(::Basalt::LogLevel::Info, "Core", fmt::format(__VA_ARGS__))
#define BS_CORE_WARN(...) ::Basalt::Log::Write(::Basalt::LogLevel::Warn, "Core", fmt::format(__VA_ARGS__))
#define BS_CORE_ERROR(...) ::Basalt::Log::Write(::Basalt::LogLevel::Error, "Core", fmt::format(__VA_ARGS__))
#define BS_CORE_CRITICAL(...) ::Basalt::Log::Write(::Basalt::LogLevel::Critical, "Core", fmt::format(__VA_ARGS__))

#define BS_CORE_INFO_TAG(tag, ...) ::Basalt::Log::Write(::Basalt::LogLevel::Info, tag, fmt::format(__VA_ARGS__))
#define BS_CORE_WARN_TAG(tag, ...) ::Basalt::Log::Write(::Basalt::LogLevel::Warn, tag, fmt::format(__VA_ARGS__))
#define BS_CORE_ERROR_TAG(tag, ...) ::Basalt::Log::Write(::Basalt::LogLevel::Error, tag, fmt::format(__VA_ARGS__))
#define BS_CORE_CRITICAL_TAG(tag, ...) ::Basalt::Log::Write(::Basalt::LogLevel::Critical, tag, fmt::format(__VA_ARGS__))
