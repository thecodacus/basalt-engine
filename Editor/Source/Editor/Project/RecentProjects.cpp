#include "RecentProjects.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <algorithm>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace Json = Basalt::Json;

	namespace
	{
		// Section 10.7.3: an entry is an absolute path to a `.bsproj`. Anything
		// else -- a relative path, a folder, a stray string -- is dropped rather
		// than shown in the launcher.
		bool IsProjectEntry(const std::filesystem::path& path)
		{
			return path.is_absolute() && FileSystem::ToUtf8(path.extension()) == ".bsproj";
		}

		std::string ToUtf8(const std::filesystem::path& path)
		{
			return FileSystem::ToUtf8(path);
		}

		std::filesystem::path FromUtf8(std::string_view text)
		{
			const std::string owned{ text };
			return std::filesystem::path{ owned };
		}
	} // namespace

	std::filesystem::path RecentProjectsPath()
	{
		return Basalt::PlatformUtils::GetUserConfigDirectory() / "BasaltEditor" / "RecentProjects.json";
	}

	std::vector<std::filesystem::path> LoadRecentProjects()
	{
		std::vector<std::filesystem::path> projects;
		const std::filesystem::path path = RecentProjectsPath();
		if (!FileSystem::Exists(path)) return projects;

		const Result<Json::Document> document = Json::ParseFile(path);
		if (document.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "RecentProjects.json could not be read and was ignored: {}", document.GetError().Message);
			return projects;
		}

		const Json::Document& root = document.GetValue();
		const auto format = root.find("Format");
		if (format == root.end() || !format->is_string() || format->get<std::string>() != RecentProjectsFormat)
		{
			BS_CORE_WARN_TAG("Editor", "RecentProjects.json is not a '{}' document and was ignored", RecentProjectsFormat);
			return projects;
		}

		// Read as the native unsigned integer type rather than a narrower one:
		// nlohmann routes a narrowing get through a conversion path that GCC's
		// -Wnull-dereference rejects at -O2 inside the header (is_number_unsigned
		// above already guarantees the value fits).
		const auto version = root.find("Version");
		const uint64_t fileVersion = version != root.end() && version->is_number_unsigned() ? version->get<uint64_t>() : 0U;
		if (fileVersion > static_cast<uint64_t>(RecentProjectsFileFormatVersion))
		{
			BS_CORE_WARN_TAG(
				"Editor", "RecentProjects.json is version {}, this build writes {}", fileVersion, RecentProjectsFileFormatVersion);
			return projects;
		}

		const auto entries = root.find("Projects");
		if (entries == root.end() || !entries->is_array()) return projects;

		for (const Json::Document& entry : *entries)
		{
			if (!entry.is_string()) continue;
			const std::filesystem::path candidate = FromUtf8(entry.get<std::string>());
			if (!IsProjectEntry(candidate)) continue;
			if (std::find(projects.begin(), projects.end(), candidate) != projects.end()) continue;
			projects.push_back(candidate);
			if (projects.size() >= RecentProjectsLimit) break;
		}
		return projects;
	}

	Result<bool> SaveRecentProjects(const std::vector<std::filesystem::path>& projects)
	{
		Json::Document entries = Json::Document::array();
		size_t written = 0;
		for (const std::filesystem::path& project : projects)
		{
			if (!IsProjectEntry(project)) continue;
			entries.push_back(ToUtf8(project));
			if (++written >= RecentProjectsLimit) break;
		}

		Json::Document document = Json::Document::object();
		document["Format"] = RecentProjectsFormat;
		document["Version"] = RecentProjectsFileFormatVersion;
		document["Projects"] = std::move(entries);

		const std::filesystem::path path = RecentProjectsPath();
		if (const Result<void> created = FileSystem::CreateDirectories(path.parent_path()); created.IsError())
		{
			return MakeError(created.GetError().Code, "{}", created.GetError().Message);
		}

		const Result<void> writtenResult = Json::WriteFile(path, document);
		if (writtenResult.IsError()) return MakeError(writtenResult.GetError().Code, "{}", writtenResult.GetError().Message);
		return written > 0;
	}

	Result<bool> RememberProject(const std::filesystem::path& project)
	{
		std::vector<std::filesystem::path> projects = LoadRecentProjects();

		// Absolute and normalised, so opening the same project through a symlinked
		// or relative path still moves one entry rather than adding one.
		const std::filesystem::path canonical = project.is_absolute() ? project : std::filesystem::absolute(project);
		const std::filesystem::path absolute = std::filesystem::weakly_canonical(canonical);
		const std::filesystem::path entry = IsProjectEntry(absolute) ? absolute : canonical;
		if (!IsProjectEntry(entry)) return MakeError(ErrorCode::ValidationFailed, "'{}' is not a .bsproj file", FileSystem::ToUtf8(entry));

		projects.erase(std::remove(projects.begin(), projects.end(), entry), projects.end());
		projects.insert(projects.begin(), entry);
		return SaveRecentProjects(projects);
	}

	Result<bool> ForgetProject(const std::filesystem::path& project)
	{
		std::vector<std::filesystem::path> projects = LoadRecentProjects();
		const size_t before = projects.size();
		projects.erase(std::remove(projects.begin(), projects.end(), project), projects.end());
		if (projects.size() == before) return true;
		return SaveRecentProjects(projects);
	}
} // namespace Basalt::Editor
