#include "SessionLock.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <libproc.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.6.2's file, under the project's own `.basalt` directory.
		std::filesystem::path LockFileOf(const std::filesystem::path& projectDirectory)
		{
			return projectDirectory / ".basalt" / FileSystem::FromUtf8("session.lock");
		}

		constexpr std::string_view LockFileName = "session.lock";

		// The ISO-8601 UTC instant section 10.6.2 asks for. A lock's start time is
		// evidence for a human reading it, so second precision is enough and a fixed
		// format keeps the file readable.
		std::string StartTimeNow()
		{
			const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());
			const std::time_t time = static_cast<std::time_t>(seconds.count());
			std::tm utc{};
#if defined(_WIN32)
			gmtime_s(&utc, &time);
#else
			gmtime_r(&time, &utc);
#endif
			return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour,
				utc.tm_min, utc.tm_sec);
		}
	} // namespace

	std::string ExecutableNameOf(int pid)
	{
		if (pid <= 0) return {};

#if defined(_WIN32)
		const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
		if (process == nullptr) return {};
		char buffer[MAX_PATH]{};
		DWORD size = static_cast<DWORD>(std::size(buffer));
		const BOOL named = ::QueryFullProcessImageNameA(process, 0, buffer, &size);
		::CloseHandle(process);
		return named ? FileSystem::ToUtf8(std::filesystem::path(buffer).filename()) : std::string{};
#elif defined(__APPLE__)
		char buffer[PROC_PIDPATHINFO_MAXSIZE]{};
		if (::proc_pidpath(pid, buffer, sizeof(buffer)) <= 0) return {};
		return FileSystem::ToUtf8(std::filesystem::path(buffer).filename());
#else
		// The path is a symlink to the executable, so reading it says both that the
		// process exists and what it runs. A process this user cannot see answers with
		// an empty name, which section 10.6.2 reads as "not an editor".
		char buffer[4096]{};
		const std::string link = std::format("/proc/{}/exe", pid);
		const ssize_t length = ::readlink(link.c_str(), buffer, sizeof(buffer) - 1);
		if (length <= 0) return {};
		const std::string target(buffer, static_cast<size_t>(length));
		return FileSystem::ToUtf8(std::filesystem::path(target).filename());
#endif
	}

	bool LockIsHeldByAnotherEditor(const SessionLockInfo& lock, std::string_view executableName, int selfPid)
	{
		if (lock.Pid <= 0 || lock.Pid == selfPid) return false;
		if (executableName.empty()) return false;
		// The executable *name* of section 10.6.2: a build of the editor is named
		// BasaltEditor, a renamed or prefixed one still starts with it, and anything
		// else is a process that cannot be holding a project open.
		return executableName.substr(0, 12) == "BasaltEditor";
	}

	Result<SessionLockInfo> ReadSessionLock(const std::filesystem::path& projectDirectory)
	{
		const std::filesystem::path file = LockFileOf(projectDirectory);
		if (!std::filesystem::exists(file))
			return MakeError(ErrorCode::NotFound, "no {} in '{}'", LockFileName, FileSystem::ToUtf8(projectDirectory));

		const Result<Json::Document> parsed = Json::ParseFile(file);
		if (parsed.IsError()) return parsed.GetError();
		const Json::Document& document = parsed.GetValue();
		if (!document.is_object()) return MakeError(ErrorCode::ValidationFailed, "'{}' is not a JSON object", FileSystem::ToUtf8(file));

		SessionLockInfo info;
		if (document.contains("Pid") && document.at("Pid").is_number_integer()) info.Pid = document.at("Pid").get<int>();
		if (document.contains("StartTime") && document.at("StartTime").is_string())
			info.StartTime = document.at("StartTime").get<std::string>();
		if (document.contains("Executable") && document.at("Executable").is_string())
			info.Executable = document.at("Executable").get<std::string>();

		// A lock with no pid names nobody: it cannot be evidence of anything, so it is
		// read as the empty lock rather than refused.
		return info;
	}

	SessionLock::~SessionLock()
	{
		Release();
	}

	Result<void> SessionLock::Acquire(
		const std::filesystem::path& projectDirectory, const std::function<std::string(int)>& executableNameOf)
	{
		Release();

		const int selfPid = static_cast<int>(PlatformUtils::GetProcessId());
		const Result<SessionLockInfo> existing = ReadSessionLock(projectDirectory);
		if (existing.IsOk() && LockIsHeldByAnotherEditor(existing.GetValue(), executableNameOf(existing.GetValue().Pid), selfPid))
		{
			return MakeError(ErrorCode::ValidationFailed, "Project is already open in another editor (pid {})", existing.GetValue().Pid);
		}
		// A lock that cannot be read is not evidence either, but saying so is the
		// difference between a project that opens and one that opens silently.
		if (existing.IsError() && existing.GetError().Code != ErrorCode::NotFound)
			BS_CORE_WARN_TAG("Editor", "Ignoring an unreadable '{}': {}", LockFileName, existing.GetError().Message);

		Json::Document document = Json::Document::object();
		document["Pid"] = selfPid;
		document["StartTime"] = StartTimeNow();
		document["Executable"] = FileSystem::ToUtf8(PlatformUtils::GetExecutablePath().filename());

		const std::filesystem::path file = LockFileOf(projectDirectory);
		const Result<void> directory = FileSystem::CreateDirectories(file.parent_path());
		if (directory.IsError()) return directory;

		const Result<void> written = FileSystem::WriteText(file, Json::Dump(document));
		if (written.IsError()) return written;

		m_File = file;
		return {};
	}

	void SessionLock::Release()
	{
		if (m_File.empty()) return;

		// Only this process's lock goes: another editor may have taken the file over
		// between the last frame and the shutdown, and deleting its evidence would
		// let a third one in.
		const Result<SessionLockInfo> current = ReadSessionLock(m_File.parent_path().parent_path());
		const bool mine = current.IsOk() && current.GetValue().Pid == static_cast<int>(PlatformUtils::GetProcessId());
		if (mine || current.IsError())
		{
			std::error_code error;
			std::filesystem::remove(m_File, error);
			if (error) BS_CORE_WARN_TAG("Editor", "Could not delete '{}': {}", FileSystem::ToUtf8(m_File), error.message());
		}
		m_File.clear();
	}
} // namespace Basalt::Editor
