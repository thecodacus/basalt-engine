// RecentProjects.json and the per-user directories it lives in,
// docs/design/10-Editor.md section 10.7.3.

#include "Editor/Project/RecentProjects.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using Basalt::FileSystem;
using Basalt::PlatformUtils;
using Basalt::Result;
using Basalt::Editor::ForgetProject;
using Basalt::Editor::LoadRecentProjects;
using Basalt::Editor::RecentProjectsLimit;
using Basalt::Editor::RecentProjectsPath;
using Basalt::Editor::RememberProject;
using Basalt::Editor::SaveRecentProjects;
using Basalt::Testing::TestEnvironment;

namespace
{
	// Points the environment at a directory for the duration of a test case, so the
	// list under test is the one in the scratch directory. Every non-Windows
	// GetUserConfigDirectory reads $XDG_CONFIG_HOME first; Windows reads %APPDATA%,
	// which is the same idea under another name.
	class ScopedConfigHome
	{
	public:
#if defined(BS_PLATFORM_WINDOWS)
		explicit ScopedConfigHome(const std::filesystem::path& directory)
		{
			char* previous = nullptr;
			if (::_dupenv_s(&previous, nullptr, "APPDATA") == 0 && previous != nullptr) m_Previous = previous;
			::_free(previous);
			::_putenv_s("APPDATA", FileSystem::ToUtf8(directory).c_str());
		}

		~ScopedConfigHome() { ::_putenv_s("APPDATA", m_Previous.c_str()); }
#else
		explicit ScopedConfigHome(const std::filesystem::path& directory)
		{
			if (const char* previous = std::getenv("XDG_CONFIG_HOME")) m_Previous = previous;
			::setenv("XDG_CONFIG_HOME", FileSystem::ToUtf8(directory).c_str(), 1);
		}

		~ScopedConfigHome()
		{
			if (m_Previous.empty())
			{
				::unsetenv("XDG_CONFIG_HOME");
				return;
			}
			::setenv("XDG_CONFIG_HOME", m_Previous.c_str(), 1);
		}
#endif

	private:
		std::string m_Previous;
	};

	// Every subcase re-enters this test case with the same scratch directory, so
	// each one starts from no list at all.
	void ClearList()
	{
		std::filesystem::remove(RecentProjectsPath());
	}

	std::string ReadFile(const std::filesystem::path& path)
	{
		const Result<std::string> text = FileSystem::ReadText(path);
		return text.IsOk() ? text.GetValue() : std::string{};
	}
} // namespace

TEST_CASE("Editor: the recent projects list keeps the newest project first")
{
	TestEnvironment environment;

	const std::filesystem::path scratch =
		std::filesystem::temp_directory_path() / ("BasaltRecentProjects-" + std::to_string(PlatformUtils::GetProcessId()));
	REQUIRE(FileSystem::CreateDirectories(scratch).IsOk());
	ScopedConfigHome guard{ scratch };

	// The guard is a Linux-only convenience, so on the other platforms the test
	// would write to the developer's real list; 13-Testing.md section 13.3 keeps
	// the case Linux-only for the same reason as the trash test.
#if defined(BS_PLATFORM_LINUX)
	const std::filesystem::path first = scratch / "One" / "One.bsproj";
	const std::filesystem::path second = scratch / "Two" / "Two.bsproj";
	const std::filesystem::path third = scratch / "Three" / "Three.bsproj";

	SUBCASE("a missing file is an empty list")
	{
		ClearList();
		CHECK_FALSE(FileSystem::Exists(RecentProjectsPath()));
		CHECK(LoadRecentProjects().empty());
	}

	SUBCASE("remembering moves a project to the front and writes the file")
	{
		ClearList();
		REQUIRE(RememberProject(first).IsOk());
		REQUIRE(RememberProject(second).IsOk());
		CHECK_MESSAGE(LoadRecentProjects().front() == second, "the newest is first");
		CHECK(LoadRecentProjects().size() == 2);

		REQUIRE(RememberProject(first).IsOk());
		const std::vector<std::filesystem::path> projects = LoadRecentProjects();
		CHECK_MESSAGE(projects.front() == first, "opening an older one moves it to the front");
		CHECK_MESSAGE(projects.size() == 2, "rather than adding a second entry for it");
		CHECK_MESSAGE(ReadFile(RecentProjectsPath()).find("RecentProjects") != std::string::npos, "the file names its format");
	}

	SUBCASE("entries that are not projects are dropped")
	{
		ClearList();
		REQUIRE(RememberProject(first).IsOk());
		CHECK_MESSAGE(RememberProject(scratch / "notes.txt").IsError(), "a .txt is not a project");
		CHECK(LoadRecentProjects().size() == 1);
	}

	SUBCASE("forgetting removes one entry and leaves the rest alone")
	{
		ClearList();
		REQUIRE(RememberProject(first).IsOk());
		REQUIRE(RememberProject(second).IsOk());

		REQUIRE(ForgetProject(first).IsOk());
		CHECK_MESSAGE(LoadRecentProjects() == std::vector<std::filesystem::path>{ second }, "only the other one is left");
		CHECK_MESSAGE(ForgetProject(third).IsOk(), "forgetting what is not there still succeeds");
		CHECK(LoadRecentProjects().size() == 1);
	}

	SUBCASE("the list never grows past the limit")
	{
		ClearList();
		std::vector<std::filesystem::path> everything;
		for (size_t index = 0; index < RecentProjectsLimit + 5; ++index)
		{
			const std::filesystem::path project = scratch / ("Project" + std::to_string(index)) / "P.bsproj";
			everything.push_back(project);
			REQUIRE(RememberProject(project).IsOk());
		}

		const std::vector<std::filesystem::path> projects = LoadRecentProjects();
		CHECK_MESSAGE(projects.size() == RecentProjectsLimit, "the list is capped");
		CHECK_MESSAGE(projects.front() == everything.back(), "and the newest survived");
		CHECK_MESSAGE(projects.back() == everything[everything.size() - RecentProjectsLimit], "the oldest entries fell off");
	}

	SUBCASE("a file this build cannot read is ignored, not fatal")
	{
		ClearList();
		REQUIRE(RememberProject(first).IsOk());

		// A relative path is not an absolute .bsproj path, so section 10.7.3's
		// launcher has nothing to show for it.
		std::ofstream broken(RecentProjectsPath());
		broken << R"({ "Format": "SomethingElse", "Version": 1, "Projects": [ "relative/P.bsproj" ] })";
		broken.close();

		CHECK(LoadRecentProjects().empty());

		// And the next remember replaces the bad file.
		REQUIRE(RememberProject(second).IsOk());
		CHECK(LoadRecentProjects() == std::vector<std::filesystem::path>{ second });
	}

	SUBCASE("saving writes at most the limit and skips what is not a project")
	{
		ClearList();
		std::vector<std::filesystem::path> many;
		for (size_t index = 0; index < RecentProjectsLimit + 3; ++index)
			many.push_back(scratch / ("Save" + std::to_string(index)) / "P.bsproj");
		many.push_back(scratch / "notes.txt");

		REQUIRE(SaveRecentProjects(many).IsOk());
		CHECK(LoadRecentProjects().size() == RecentProjectsLimit);
	}
#endif
}
