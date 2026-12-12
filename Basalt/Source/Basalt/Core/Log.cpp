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
	namespace
	{
		// The log state, owned by Log's statics (03 section 3.2.4). Every
		// member here is guarded by s_Mutex unless stated otherwise.
		std::mutex s_Mutex;
		bool s_Initialized = false;
		LogLevel s_RuntimeLevel = LogLevel::Trace;
		uint64_t s_Sequence = 0;

		// The fixed-capacity circular ring buffer (03 section 3.2.4 step 2).
		std::vector<LogRecord> s_Ring;
		uint32_t s_RingHead = 0;       // index of the oldest record
		uint32_t s_RingCount = 0;      // records currently stored
		uint64_t s_OldestSequence = 0; // Sequence of the oldest record still in the ring

		// The error counters (03 section 3.2.1).
		uint32_t s_UnexpectedErrors = 0;
		std::unordered_map<std::string, uint32_t> s_UnexpectedErrorsByTag;
		std::vector<std::regex> s_ExpectedErrors; // ECMAScript regexes

		// The specification's per-sink levels (03 section 3.2.1).
		LogLevel s_ConsoleLevel = LogLevel::Trace;
		LogLevel s_FileLevel = LogLevel::Trace;

		std::thread::id s_MainThread = std::this_thread::get_id();
		std::shared_ptr<spdlog::logger> s_CoreLogger;
		std::shared_ptr<spdlog::logger> s_ScriptLogger;
		bool s_FlushEveryStarted = false;

		// Basalt's levels map onto spdlog's, which use the same names.
		spdlog::level::level_enum ToSpdlog(LogLevel level)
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

		const char* ToName(LogLevel level)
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

		uint32_t CurrentThreadIndex()
		{
			return std::this_thread::get_id() == s_MainThread ? 0u : 255u;
		}

		// True when a pushed expectation matches "<Tag>: <Message>"
		// (03 section 3.2.1, PushExpectedError).
		bool MatchesExpectedError(std::string_view tag, const std::string& message)
		{
			const std::string combined = std::string(tag) + ": " + message;
			for (const std::regex& pattern : s_ExpectedErrors)
				if (std::regex_search(combined, pattern)) return true;
			return false;
		}

		void RingPush(const LogRecord& record)
		{
			if (s_Ring.size() < s_Ring.capacity())
			{
				s_Ring.push_back(record);
				if (s_RingCount == 0) s_OldestSequence = record.Sequence;
				++s_RingCount;
				return;
			}
			// Full: overwrite the oldest and advance.
			s_Ring[s_RingHead] = record;
			s_RingHead = (s_RingHead + 1) % static_cast<uint32_t>(s_Ring.size());
			s_OldestSequence = s_Ring[s_RingHead].Sequence;
		}

		// Calls the callback for every stored record, oldest first.
		template<typename Callback>
		void RingForEach(Callback&& callback)
		{
			for (uint32_t i = 0; i < s_RingCount; ++i)
				callback(s_Ring[(s_RingHead + i) % static_cast<uint32_t>(s_Ring.size())]);
		}

		// The pre-Init / post-Shutdown report: "[<level>] [<tag>] <message>"
		// on stderr with fputs, and nothing else (03 section 3.2.4).
		void WriteUninitialized(LogLevel level, std::string_view tag, std::string_view message)
		{
			const std::string line = std::string("[") + ToName(level) + "] [" + std::string(tag) + "] " + std::string(message) + "\n";
			std::fputs(line.c_str(), stderr);
		}
	}

	void Log::Init(const LogSpecification& specification)
	{
		std::lock_guard lock(s_Mutex);
		if (s_Initialized)
		{
			// Shutdown's body, minus the lock it does not take.
			Flush();
			spdlog::drop("Core");
			spdlog::drop("Script");
			s_CoreLogger.reset();
			s_ScriptLogger.reset();
			s_Initialized = false;
		}

		// The parent directories of the log file are created (03 section 3.2.1).
		if (!specification.LogFile.empty())
		{
			std::error_code error;
			std::filesystem::create_directories(specification.LogFile.parent_path(), error);
		}

		s_Ring.clear();
		s_Ring.reserve(specification.RingBufferCapacity);
		s_RingHead = 0;
		s_RingCount = 0;
		s_OldestSequence = 0;
		s_Sequence = 0;
		s_RuntimeLevel = LogLevel::Trace;
		s_ConsoleLevel = specification.ConsoleLevel;
		s_FileLevel = specification.FileLevel;

		auto CreateLogger = [&](const char* name)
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
		s_CoreLogger = CreateLogger("Core");
		s_ScriptLogger = CreateLogger("Script");

		if (!s_FlushEveryStarted)
		{
			spdlog::flush_every(std::chrono::seconds(2));
			s_FlushEveryStarted = true;
		}

		s_MainThread = std::this_thread::get_id();
		s_Initialized = true;
	}

	void Log::Shutdown()
	{
		std::lock_guard lock(s_Mutex);
		if (!s_Initialized) return;
		Flush();
		spdlog::drop("Core");
		spdlog::drop("Script");
		s_CoreLogger.reset();
		s_ScriptLogger.reset();
		s_Initialized = false;
	}

	void Log::SetLevel(LogLevel level)
	{
		std::lock_guard lock(s_Mutex);
		s_RuntimeLevel = level;
	}

	LogLevel Log::GetLevel()
	{
		std::lock_guard lock(s_Mutex);
		return s_RuntimeLevel;
	}

	bool Log::IsInitialized()
	{
		std::lock_guard lock(s_Mutex);
		return s_Initialized;
	}

	namespace
	{
		// The steps 1-3 of the Write pipeline under the lock (03 section
		// 3.2.4). Returns the logger to write to, or nullptr when the record
		// is dropped or the log is not initialised.
		std::shared_ptr<spdlog::logger> WriteRecordLocked(LogRecord& record)
		{
			if (!s_Initialized) return nullptr;
			if (record.Level < s_RuntimeLevel) return nullptr;

			// 1. Assign the sequence; 2. push into the ring buffer; the
			// mutex is held for both, so sequence order equals ring-buffer
			// order.
			record.Sequence = ++s_Sequence;
			RingPush(record);

			// 3. The error counters.
			if (record.Level >= LogLevel::Error && !MatchesExpectedError(record.Tag, record.Message))
			{
				++s_UnexpectedErrors;
				++s_UnexpectedErrorsByTag[record.Tag];
			}

			return record.Source == LogSource::Script ? s_ScriptLogger : s_CoreLogger;
		}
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
			std::lock_guard lock(s_Mutex);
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
			std::lock_guard lock(s_Mutex);
			logger = WriteRecordLocked(record);
			if (logger == nullptr) return;
		}

		logger->log(ToSpdlog(level), "[Script] {}:{}: {}", record.File, record.Line, record.Message);
	}

	LogQueryResult Log::Query(uint64_t afterSequence, LogLevel minLevel, size_t limit, std::span<const std::string> tags)
	{
		LogQueryResult result;
		std::lock_guard lock(s_Mutex);
		if (!s_Initialized) return result;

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
		result.Truncated = s_RingCount > 0 && afterSequence + 1 < s_OldestSequence;
		return result;
	}

	uint64_t Log::GetLatestSequence()
	{
		std::lock_guard lock(s_Mutex);
		return s_Sequence;
	}

	void Log::ClearRingBuffer()
	{
		std::lock_guard lock(s_Mutex);
		s_Ring.clear();
		s_RingHead = 0;
		s_RingCount = 0;
		s_OldestSequence = 0;
	}

	uint32_t Log::GetUnexpectedErrorCount()
	{
		std::lock_guard lock(s_Mutex);
		return s_UnexpectedErrors;
	}

	uint32_t Log::GetUnexpectedErrorCount(std::string_view tag)
	{
		std::lock_guard lock(s_Mutex);
		const auto it = s_UnexpectedErrorsByTag.find(std::string(tag));
		return it == s_UnexpectedErrorsByTag.end() ? 0u : it->second;
	}

	void Log::ResetErrorCounter()
	{
		std::lock_guard lock(s_Mutex);
		s_UnexpectedErrors = 0;
		s_UnexpectedErrorsByTag.clear();
	}

	void Log::PushExpectedError(std::string regexPattern)
	{
		std::lock_guard lock(s_Mutex);
		s_ExpectedErrors.emplace_back(std::move(regexPattern));
	}

	void Log::PopExpectedError()
	{
		std::lock_guard lock(s_Mutex);
		if (!s_ExpectedErrors.empty()) s_ExpectedErrors.pop_back();
	}

	void Log::Flush()
	{
		spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) { logger->flush(); });
	}
}
