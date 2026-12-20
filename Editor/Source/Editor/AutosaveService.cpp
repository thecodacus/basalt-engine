// Autosave and crash recovery, docs/design/10-Editor.md sections 10.6.1 and 10.6.2.

#include "AutosaveService.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "EditorContext.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

namespace Basalt::Editor
{
	namespace
	{
		// ISO 8601 UTC with second precision, the shape 10.6.1 and 10.6.2 name. It is
		// compared against a file's modification time, so it has to be sortable as text
		// and it has to be UTC (a session may span a daylight-saving change).
		//
		// Counted from the epoch with <chrono> rather than broken down with <ctime>:
		// the POSIX spelling of that is gmtime_r and strftime and the Microsoft one is
		// gmtime_s, and strftime's %Y is not required to pad the year to four digits,
		// which the parser below insists on. Counting has one spelling.
		std::string NowUtcIso8601()
		{
			const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
			const auto dayStart = std::chrono::floor<std::chrono::days>(now);
			const std::chrono::year_month_day calendar{ dayStart };
			const auto timeOfDay = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()) -
				std::chrono::duration_cast<std::chrono::seconds>(dayStart.time_since_epoch());
			const auto hour = std::chrono::duration_cast<std::chrono::hours>(timeOfDay).count();
			const auto minute = std::chrono::duration_cast<std::chrono::minutes>(timeOfDay).count() % 60;
			const auto second = std::chrono::duration_cast<std::chrono::seconds>(timeOfDay).count() % 60;
			char buffer[32] = {};
			std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02uT%02lld:%02lld:%02lldZ", static_cast<int>(calendar.year()),
				static_cast<unsigned>(calendar.month()), static_cast<unsigned>(calendar.day()), static_cast<long long>(hour),
				static_cast<long long>(minute), static_cast<long long>(second));
			return buffer;
		}

		// The key of a record file's name, or nothing when the name is not one. The
		// suffix has to come off in one piece: `path.stem()` would leave
		// `<key>.autosave` behind, because the key itself has no dot but the suffix has
		// two.
		std::optional<std::string> KeyFromRecordFileName(std::string_view name)
		{
			constexpr std::string_view suffix = ".autosave.json";
			if (name.size() <= suffix.size()) return std::nullopt;
			if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return std::nullopt;
			return std::string{ name.substr(0, name.size() - suffix.size()) };
		}

		// The seconds a filesystem timestamp carries. Used only to compare against an
		// autosave's second-precision time.
		double SecondsOf(const std::filesystem::file_time_type& stamp)
		{
			const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(stamp.time_since_epoch()).count();
			return static_cast<double>(seconds);
		}

		// 10.6.2: the autosave's own time as a comparable instant. Its shape is fixed
		// ("YYYY-MM-DDTHH:MM:SSZ"), so it is parsed rather than compared as text.
		std::optional<double> SecondsOfIso8601(std::string_view text)
		{
			if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' || text[16] != ':' ||
				text[19] != 'Z')
			{
				return std::nullopt;
			}
			const char* fields[6] = {
				&text[0],
				&text[5],
				&text[8],
				&text[11],
				&text[14],
				&text[17],
			};
			int values[6] = {};
			for (int index = 0; index < 6; ++index)
			{
				char* end = nullptr;
				const long parsed = std::strtol(fields[index], &end, 10);
				if (end == fields[index] || parsed < 0) return std::nullopt;
				values[index] = static_cast<int>(parsed);
			}
			// Counted rather than handed to timegm, which is called _mkgmtime on the
			// Microsoft side and does the same arithmetic either way: the proleptic
			// Gregorian day number times 86400, plus the time of day. A date that is
			// not one -- a month of 13, say -- has no day number and is rejected here
			// rather than normalised into a different day.
			const std::chrono::year_month_day calendar{ std::chrono::year{ values[0] },
				std::chrono::month{ static_cast<unsigned>(values[1]) }, std::chrono::day{ static_cast<unsigned>(values[2]) } };
			if (!calendar.ok()) return std::nullopt;
			const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::sys_days{ calendar }.time_since_epoch()) +
				std::chrono::hours{ values[3] } + std::chrono::minutes{ values[4] } + std::chrono::seconds{ values[5] };
			return static_cast<double>(seconds.count());
		}

		// The modification time of a scene file, or nothing when it does not exist.
		std::optional<double> SceneFileSeconds(const std::string& assetsRelativePath, const std::filesystem::path& projectDirectory)
		{
			if (assetsRelativePath.empty()) return std::nullopt;
			const std::filesystem::path file =
				std::filesystem::path{ projectDirectory } / "Assets" / FileSystem::FromUtf8(assetsRelativePath);
			std::error_code error;
			const std::filesystem::file_time_type stamp = std::filesystem::last_write_time(file, error);
			if (error) return std::nullopt;
			return SecondsOf(stamp);
		}
	}

	Json::Document AutosaveRecord::ToJson() const
	{
		Json::Document document = Json::Document::object();
		document["Format"] = Format;
		document["Version"] = FormatVersion;
		document["Scene"] = Scene.has_value() ? Json::Document(Scene->ToString()) : Json::Document();
		document["ScenePath"] = ScenePath;
		document["Time"] = Time;
		document["SessionPid"] = SessionPid;
		document["UndoIndex"] = UndoIndex;
		return document;
	}

	bool AutosaveRecord::FromJson(const Json::Document& document, AutosaveRecord& record)
	{
		if (!document.is_object()) return false;
		const auto format = document.find("Format");
		if (format == document.end() || !format->is_string() || format->get<std::string>() != Format) return false;
		const auto version = document.find("Version");
		if (version == document.end() || !version->is_number_unsigned() || version->get<uint64_t>() != FormatVersion)
		{
			return false;
		}

		const auto scene = document.find("Scene");
		if (scene != document.end() && scene->is_string())
		{
			const Result<UUID> handle = UUID::FromString(scene->get<std::string>());
			if (handle.IsError()) return false;
			record.Scene = handle.GetValue();
		}
		else
		{
			record.Scene.reset();
		}

		const auto path = document.find("ScenePath");
		record.ScenePath = path != document.end() && path->is_string() ? path->get<std::string>() : std::string{};

		const auto time = document.find("Time");
		if (time == document.end() || !time->is_string()) return false;
		record.Time = time->get<std::string>();

		const auto pid = document.find("SessionPid");
		record.SessionPid = pid != document.end() && pid->is_number_unsigned() ? pid->get<uint64_t>() : 0U;

		const auto index = document.find("UndoIndex");
		record.UndoIndex = index != document.end() && index->is_number_unsigned() ? index->get<uint64_t>() : 0U;
		return true;
	}

	AutosaveService::AutosaveService(ThreadPool& pool, const IClock& clock) : m_Pool(pool), m_Clock(clock)
	{
		// The interval runs from the moment the service is built, which is when the
		// project opens: an editor that has just opened a project does not autosave its
		// startup scene on the first frame.
		m_LastWriteSeconds = clock.Now();
		m_HasWritten = true;
	}

	std::filesystem::path AutosaveService::AutosaveDirectory(const std::filesystem::path& projectDirectory)
	{
		return projectDirectory / ".basalt" / "autosave";
	}

	std::string AutosaveService::KeyFor(const AssetHandle& handle)
	{
		// 10.6.1: the scene handle's hex, or `untitled`. AssetHandleToString is the
		// engine's one spelling of a handle as text.
		return handle.IsValid() ? AssetHandleToString(handle) : std::string{ "untitled" };
	}

	std::filesystem::path AutosaveService::SceneFile(const std::filesystem::path& directory, std::string_view key)
	{
		return directory / (std::string{ key } + ".scene");
	}

	std::filesystem::path AutosaveService::RecordFile(const std::filesystem::path& directory, std::string_view key)
	{
		return directory / (std::string{ key } + ".autosave.json");
	}

	bool AutosaveService::Update(EditorContext& context) const
	{
		// Section 10.6.1's "when": the interval, Edit state, dirty, and one write in
		// flight. EditorSettings clamps the interval, so 0 is the only disabled value.
		const int interval = context.GetSettings().AutosaveIntervalSeconds;
		if (interval <= 0) return false;
		if (context.IsPlaying()) return false;
		if (!context.IsProjectOpen()) return false;
		if (context.GetEditScene() == nullptr) return false;
		if (!context.GetUndoStack().IsDirty()) return false;
		if (!IsWriteSettled()) return false;

		const double now = m_Clock.Now();
		if (m_HasWritten && now - m_LastWriteSeconds < static_cast<double>(interval)) return false;

		m_LastWriteSeconds = now;
		m_HasWritten = true;
		WriteNow(context);
		return true;
	}

	void AutosaveService::WriteNow(EditorContext& context) const
	{
		Scene* scene = context.GetEditScene();
		if (scene == nullptr) return;
		const Project* project = context.GetActiveProject();
		if (project == nullptr) return;

		// Step 1: the serialisation happens here, on the main thread, because the ECS is
		// main-thread only (03 section 3.5). Everything after this point is data.
		const std::string text = Json::Dump(SceneSerializer::Serialize(*scene));

		const std::filesystem::path directory = AutosaveDirectory(project->GetDirectory());
		const std::string key = KeyFor(context.GetEditSceneHandle());

		AutosaveRecord record;
		const AssetHandle handle = context.GetEditSceneHandle();
		if (handle.IsValid())
		{
			record.Scene = handle;
			record.ScenePath = FileSystem::ToUtf8(std::filesystem::relative(context.GetEditScenePath(), project->GetDirectory()));
		}
		record.Time = NowUtcIso8601();
		record.SessionPid = PlatformUtils::GetProcessId();
		record.UndoIndex = context.GetUndoStack().GetCurrentIndex();

		const std::string recordBody = Json::Dump(record.ToJson());

		// Steps 2 and 3: one task writes both files, the scene first so a reader that
		// finds a record can trust the scene beside it.
		m_InFlightWrite = m_Pool.Submit(
			[directory, key, text, recordBody]()
			{
				const Result<void> created = FileSystem::CreateDirectories(directory);
				if (created.IsError()) return;
				// WriteText is atomic (a temp file, an fsync, a rename), so a crash
				// mid-write leaves either the old autosave or the new one.
				(void)FileSystem::WriteText(SceneFile(directory, key), text);
				(void)FileSystem::WriteText(RecordFile(directory, key), recordBody);
			});
		m_WritePending = true;
	}

	bool AutosaveService::IsWriteSettled() const
	{
		if (!m_WritePending) return true;
		const bool ready = m_InFlightWrite.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
		// A finished write clears the flag, so the next interval is not skipped by a
		// task that finished long ago.
		m_WritePending = !ready;
		return ready;
	}

	void AutosaveService::DeleteForKey(const std::filesystem::path& directory, std::string_view key)
	{
		std::error_code error;
		std::filesystem::remove(SceneFile(directory, key), error);
		std::filesystem::remove(RecordFile(directory, key), error);
	}

	void AutosaveService::DeleteThisSession(const std::filesystem::path& directory, uint64_t sessionId)
	{
		std::error_code error;
		if (!std::filesystem::is_directory(directory, error)) return;
		for (const auto& entry : std::filesystem::directory_iterator(directory, error))
		{
			if (!entry.is_regular_file()) continue;
			const std::optional<std::string> key = KeyFromRecordFileName(FileSystem::ToUtf8(entry.path().filename()));
			if (!key.has_value()) continue;
			const Result<AutosaveRecord> record = ReadRecord(directory, key.value());
			if (record.IsError()) continue;
			if (record.GetValue().SessionPid == sessionId) DeleteForKey(directory, key.value());
		}
	}

	Result<AutosaveRecord> AutosaveService::ReadRecord(const std::filesystem::path& directory, std::string_view key)
	{
		const std::filesystem::path file = RecordFile(directory, key);
		const Result<std::string> body = FileSystem::ReadText(file);
		if (body.IsError()) return MakeError(body.GetError().Code, "{}", body.GetError().Message);

		const Result<Json::Document> document = Json::Parse(body.GetValue(), FileSystem::ToUtf8(file));
		if (document.IsError()) return MakeError(document.GetError().Code, "{}", document.GetError().Message);

		AutosaveRecord record;
		if (!AutosaveRecord::FromJson(document.GetValue(), record))
		{
			return MakeError(ErrorCode::ValidationFailed, "'{}' is not an autosave record", FileSystem::ToUtf8(file));
		}
		record.Directory = directory;
		return record;
	}

	std::string AutosaveService::KeyOf(const AutosaveRecord& record)
	{
		return record.Scene.has_value() ? KeyFor(record.Scene.value()) : std::string{ "untitled" };
	}

	Result<std::string> AutosaveService::ReadSceneText(const AutosaveRecord& record)
	{
		Result<std::string> text = FileSystem::ReadText(SceneFile(record.Directory, KeyOf(record)));
		if (text.IsError()) return MakeError(text.GetError().Code, "{}", text.GetError().Message);
		return text;
	}

	std::vector<AutosaveRecord> AutosaveService::ReadAll(const std::filesystem::path& directory)
	{
		std::vector<AutosaveRecord> records;
		std::error_code error;
		if (!std::filesystem::is_directory(directory, error)) return records;

		for (const auto& entry : std::filesystem::directory_iterator(directory, error))
		{
			if (!entry.is_regular_file()) continue;
			const std::optional<std::string> key = KeyFromRecordFileName(FileSystem::ToUtf8(entry.path().filename()));
			if (!key.has_value()) continue;

			const Result<AutosaveRecord> record = ReadRecord(directory, key.value());
			// A record this build cannot read is not this build's problem: it is left
			// where it is, and Discard by key can still remove it.
			if (record.IsError()) continue;
			records.push_back(record.GetValue());
		}

		std::sort(
			records.begin(), records.end(), [](const AutosaveRecord& left, const AutosaveRecord& right) { return left.Time < right.Time; });
		return records;
	}

	std::vector<AutosaveRecord> AutosaveService::FindRecoverable(const std::filesystem::path& directory)
	{
		std::vector<AutosaveRecord> recoverable;
		const uint64_t sessionId = PlatformUtils::GetProcessId();
		for (const AutosaveRecord& candidate : ReadAll(directory))
		{
			AutosaveRecord found = candidate;

			// 10.6.2: another session's autosave, newer than the scene file it describes.
			if (found.SessionPid == sessionId) continue;
			const std::optional<double> written = SecondsOfIso8601(found.Time);
			if (!written.has_value()) continue;
			// The layout of section 10.2.1 is the only way from the autosave directory
			// back to the project it belongs to.
			const std::optional<double> onDisk = SceneFileSeconds(found.ScenePath, directory.parent_path().parent_path());
			if (onDisk.has_value() && *onDisk >= *written) continue;
			if (!FileSystem::Exists(SceneFile(directory, KeyOf(found)))) continue;

			recoverable.push_back(std::move(found));
		}
		return recoverable;
	}
}
