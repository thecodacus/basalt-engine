#include "Basalt/Core/Log.h"

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <mutex>
#include <regex>
#include <thread>
#include <unordered_map>

namespace Basalt
{
	std::optional<LogLevel> LogLevelFromName(std::string_view name)
	{
		if (name == "trace") return LogLevel::Trace;
		if (name == "info") return LogLevel::Info;
		if (name == "warn") return LogLevel::Warn;
		if (name == "error") return LogLevel::Error;
		if (name == "critical") return LogLevel::Critical;
		return std::nullopt;
	}

	// The log state (03 section 3.2.4): file-local static data, gathered in
	// one struct so the naming rules see static data members (14 section
	// 14.2: file-local state is static, not in anonymous namespaces).
	// Every member is guarded by LogState::s_Mutex unless stated otherwise.
	struct LogState
	{
		static inline std::mutex s_Mutex;
		static inline bool s_Initialized = false;
		static inline LogLevel s_RuntimeLevel = LogLevel::Trace;
		static inline uint64_t s_Sequence = 0;

		// The fixed-capacity circular ring buffer (03 section 3.2.4 step 2).
		static inline std::vector<LogRecord> s_Ring;
		static inline uint32_t s_RingHead = 0;       // index of the oldest record
		static inline uint32_t s_RingCount = 0;      // records currently stored
		static inline uint64_t s_OldestSequence = 0; // Sequence of the oldest record still in the ring

		// The error counters (03 section 3.2.1).
		static inline uint32_t s_UnexpectedErrors = 0;
		static inline std::unordered_map<std::string, uint32_t> s_UnexpectedErrorsByTag;
		static inline std::vector<std::regex> s_ExpectedErrors; // ECMAScript regexes

		// The specification's per-sink levels (03 section 3.2.1).
		static inline LogLevel s_ConsoleLevel = LogLevel::Trace;
		static inline LogLevel s_FileLevel = LogLevel::Trace;

		static inline std::thread::id s_MainThread = std::this_thread::get_id();
		static inline std::shared_ptr<spdlog::logger> s_CoreLogger;
		static inline std::shared_ptr<spdlog::logger> s_ScriptLogger;
		static inline bool s_FlushEveryStarted = false;
	};

	// Basalt's levels map onto spdlog's, which use the same names.
	static spdlog::level::level_enum ToSpdlog(LogLevel level)
	{
		switch (level)
		{
			case LogLevel::Trace:
				return spdlog::level::trace;
			case LogLevel::Info:
				return spdlog::level::info;
			case LogLevel::Warn:
				return spdlog::level::warn;
			case LogLevel::Error:
				return spdlog::level::err;
			case LogLevel::Critical:
				return spdlog::level::critical;
		}
		return spdlog::level::info;
	}

	static const char* ToName(LogLevel level)
	{
		switch (level)
		{
			case LogLevel::Trace:
				return "Trace";
			case LogLevel::Info:
				return "Info";
			case LogLevel::Warn:
				return "Warn";
			case LogLevel::Error:
				return "Error";
			case LogLevel::Critical:
				return "Critical";
		}
		return "Info";
	}

	static uint32_t CurrentThreadIndex()
	{
		return std::this_thread::get_id() == LogState::s_MainThread ? 0u : 255u;
	}

	// True when a pushed expectation matches "<Tag>: <Message>"
	// (03 section 3.2.1, PushExpectedError).
	static bool MatchesExpectedError(std::string_view tag, const std::string& message)
	{
		const std::string combined = std::string(tag) + ": " + message;
		for (const std::regex& pattern : LogState::s_ExpectedErrors)
			if (std::regex_search(combined, pattern)) return true;
		return false;
	}

	static void RingPush(const LogRecord& record)
	{
		if (LogState::s_Ring.size() < LogState::s_Ring.capacity())
		{
			LogState::s_Ring.push_back(record);
			if (LogState::s_RingCount == 0) LogState::s_OldestSequence = record.Sequence;
			++LogState::s_RingCount;
			return;
		}
		// Full: overwrite the oldest and advance.
		LogState::s_Ring[LogState::s_RingHead] = record;
		LogState::s_RingHead = (LogState::s_RingHead + 1) % static_cast<uint32_t>(LogState::s_Ring.size());
		LogState::s_OldestSequence = LogState::s_Ring[LogState::s_RingHead].Sequence;
	}

	// Calls the callback for every stored record, oldest first.
	template<typename Callback>
	static void RingForEach(Callback&& callback)
	{
		for (uint32_t i = 0; i < LogState::s_RingCount; ++i)
			callback(LogState::s_Ring[(LogState::s_RingHead + i) % static_cast<uint32_t>(LogState::s_Ring.size())]);
	}

	// The pre-Init / post-Shutdown report: "[<level>] [<tag>] <message>"
	// on stderr with fputs, and nothing else (03 section 3.2.4).
	static void WriteUninitialized(LogLevel level, std::string_view tag, std::string_view message)
	{
		const std::string line = std::string("[") + ToName(level) + "] [" + std::string(tag) + "] " + std::string(message) + "\n";
		std::fputs(line.c_str(), stderr);
	}

	void Log::Init(const LogSpecification& specification)
	{
		std::lock_guard lock(LogState::s_Mutex);
		if (LogState::s_Initialized)
		{
			// Shutdown's body, minus the lock it does not take.
			Flush();
			spdlog::drop("Core");
			spdlog::drop("Script");
			LogState::s_CoreLogger.reset();
			LogState::s_ScriptLogger.reset();
			LogState::s_Initialized = false;
		}

		// The parent directories of the log file are created (03 section 3.2.1).
		if (!specification.LogFile.empty())
		{
			std::error_code error;
			std::filesystem::create_directories(specification.LogFile.parent_path(), error);
		}

		LogState::s_Ring.clear();
		LogState::s_Ring.reserve(specification.RingBufferCapacity);
		LogState::s_RingHead = 0;
		LogState::s_RingCount = 0;
		LogState::s_OldestSequence = 0;
		LogState::s_Sequence = 0;
		LogState::s_RuntimeLevel = LogLevel::Trace;
		LogState::s_ConsoleLevel = specification.ConsoleLevel;
		LogState::s_FileLevel = specification.FileLevel;

		auto createLogger = [&](const char* name)
		{
			std::vector<spdlog::sink_ptr> sinks;
			if (specification.EnableConsole)
			{
				auto console = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
				console->set_level(ToSpdlog(specification.ConsoleLevel));
				sinks.push_back(std::move(console));
			}
			if (!specification.LogFile.empty())
			{
				// NOTE (M1.10): spdlog's filename_t is a plain string, so the log-file
				// path needs a native narrow conversion. That is banned by
				// 14-CodeStyle.md section 14.3.2 until FileSystem::ToUtf8 lands in
				// M1.10; the marker below is the reviewed escape hatch.
				auto logFileName = specification.LogFile.string(); // check-allow: string()
				auto file = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
					logFileName, specification.MaxFileSizeBytes, specification.MaxFiles);
				file->set_level(ToSpdlog(specification.FileLevel));
				sinks.push_back(std::move(file));
			}

			auto logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
			logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] [%n] %v");
			logger->set_level(spdlog::level::trace);
			logger->flush_on(spdlog::level::warn);
			spdlog::register_logger(logger);
			return logger;
		};
		LogState::s_CoreLogger = createLogger("Core");
		LogState::s_ScriptLogger = createLogger("Script");

		if (!LogState::s_FlushEveryStarted)
		{
			spdlog::flush_every(std::chrono::seconds(2));
			LogState::s_FlushEveryStarted = true;
		}

		LogState::s_MainThread = std::this_thread::get_id();
		LogState::s_Initialized = true;
	}

	void Log::Shutdown()
	{
		std::lock_guard lock(LogState::s_Mutex);
		if (!LogState::s_Initialized) return;
		Flush();
		spdlog::drop("Core");
		spdlog::drop("Script");
		LogState::s_CoreLogger.reset();
		LogState::s_ScriptLogger.reset();
		LogState::s_Initialized = false;
	}

	const char* LogLevelToString(const LogLevel level)
	{
		switch (level)
		{
			case LogLevel::Trace:
				return "Trace";
			case LogLevel::Info:
				return "Info";
			case LogLevel::Warn:
				return "Warn";
			case LogLevel::Error:
				return "Error";
			case LogLevel::Critical:
				return "Critical";
		}
		// Unreachable: the switch covers the enumeration. Asserting here would be
		// asking the logger to log, so a value outside the enumeration answers
		// "Info", the level it is closest to.
		return "Info";
	}

	void Log::SetLevel(LogLevel level)
	{
		std::lock_guard lock(LogState::s_Mutex);
		LogState::s_RuntimeLevel = level;
	}

	LogLevel Log::GetLevel()
	{
		std::lock_guard lock(LogState::s_Mutex);
		return LogState::s_RuntimeLevel;
	}

	bool Log::IsInitialized()
	{
		std::lock_guard lock(LogState::s_Mutex);
		return LogState::s_Initialized;
	}

	// The steps 1-3 of the Write pipeline under the lock (03 section
	// 3.2.4). Returns the logger to write to, or nullptr when the record
	// is dropped or the log is not initialised.
	static std::shared_ptr<spdlog::logger> WriteRecordLocked(LogRecord& record)
	{
		if (!LogState::s_Initialized) return nullptr;
		if (record.Level < LogState::s_RuntimeLevel) return nullptr;

		// 1. Assign the sequence; 2. push into the ring buffer; the
		// mutex is held for both, so sequence order equals ring-buffer
		// order.
		record.Sequence = ++LogState::s_Sequence;
		RingPush(record);

		// 3. The error counters.
		if (record.Level >= LogLevel::Error && !MatchesExpectedError(record.Tag, record.Message))
		{
			++LogState::s_UnexpectedErrors;
			++LogState::s_UnexpectedErrorsByTag[record.Tag];
		}

		return record.Source == LogSource::Script ? LogState::s_ScriptLogger : LogState::s_CoreLogger;
	}

	void Log::Write(LogLevel level, std::string_view tag, std::string message)
	{
		if (!IsInitialized())
		{
			WriteUninitialized(level, tag, message);
			return;
		}

		LogRecord record;
		record.Time = std::chrono::system_clock::now();
		record.Level = level;
		record.Source = LogSource::Core;
		record.Tag = std::string(tag);
		record.Message = std::move(message);
		record.ThreadIndex = CurrentThreadIndex();

		std::shared_ptr<spdlog::logger> logger;
		{
			std::lock_guard lock(LogState::s_Mutex);
			logger = WriteRecordLocked(record);
			if (logger == nullptr) return;
		}

		// 4. Outside the lock: forward to spdlog (03 section 3.2.4).
		logger->log(ToSpdlog(level), "[{}] {}", record.Tag, record.Message);
	}

	void Log::WriteScript(LogLevel level, std::string_view chunkName, uint32_t line, std::string message)
	{
		if (!IsInitialized())
		{
			WriteUninitialized(level, "Script", message);
			return;
		}

		LogRecord record;
		record.Time = std::chrono::system_clock::now();
		record.Level = level;
		record.Source = LogSource::Script;
		record.Tag = "Script";
		record.Message = std::move(message);
		record.File = std::string(chunkName);
		record.Line = line;
		record.ThreadIndex = CurrentThreadIndex();

		std::shared_ptr<spdlog::logger> logger;
		{
			std::lock_guard lock(LogState::s_Mutex);
			logger = WriteRecordLocked(record);
			if (logger == nullptr) return;
		}

		logger->log(ToSpdlog(level), "[Script] {}:{}: {}", record.File, record.Line, record.Message);
	}

	LogQueryResult Log::Query(uint64_t afterSequence, LogLevel minLevel, size_t limit, std::span<const std::string> tags)
	{
		LogQueryResult result;
		std::lock_guard lock(LogState::s_Mutex);
		if (!LogState::s_Initialized) return result;

		const bool filterByTag = !tags.empty();
		RingForEach(
			[&](const LogRecord& record)
			{
				if (result.Records.size() >= limit) return;
				if (record.Sequence <= afterSequence || record.Level < minLevel) return;
				if (filterByTag && std::find(tags.begin(), tags.end(), record.Tag) == tags.end()) return;
				result.Records.push_back(record);
				result.NextSequence = record.Sequence;
			});

		if (result.Records.empty()) result.NextSequence = afterSequence;

		// True when records after the cursor were already evicted
		// (03 section 3.2.4).
		result.Truncated = LogState::s_RingCount > 0 && afterSequence + 1 < LogState::s_OldestSequence;
		return result;
	}

	uint64_t Log::GetLatestSequence()
	{
		std::lock_guard lock(LogState::s_Mutex);
		return LogState::s_Sequence;
	}

	void Log::ClearRingBuffer()
	{
		std::lock_guard lock(LogState::s_Mutex);
		LogState::s_Ring.clear();
		LogState::s_RingHead = 0;
		LogState::s_RingCount = 0;
		LogState::s_OldestSequence = 0;
	}

	uint32_t Log::GetUnexpectedErrorCount()
	{
		std::lock_guard lock(LogState::s_Mutex);
		return LogState::s_UnexpectedErrors;
	}

	uint32_t Log::GetUnexpectedErrorCount(std::string_view tag)
	{
		std::lock_guard lock(LogState::s_Mutex);
		const auto it = LogState::s_UnexpectedErrorsByTag.find(std::string(tag));
		return it == LogState::s_UnexpectedErrorsByTag.end() ? 0u : it->second;
	}

	void Log::ResetErrorCounter()
	{
		std::lock_guard lock(LogState::s_Mutex);
		LogState::s_UnexpectedErrors = 0;
		LogState::s_UnexpectedErrorsByTag.clear();
	}

	void Log::PushExpectedError(const std::string& regexPattern)
	{
		std::lock_guard lock(LogState::s_Mutex);
		LogState::s_ExpectedErrors.emplace_back(regexPattern);
	}

	void Log::PopExpectedError()
	{
		std::lock_guard lock(LogState::s_Mutex);
		if (!LogState::s_ExpectedErrors.empty()) LogState::s_ExpectedErrors.pop_back();
	}

	void Log::Flush()
	{
		spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) { logger->flush(); });
	}
}
