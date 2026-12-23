// PlatformUtils tests. MoveToTrash is the one that matters to the editor: the
// content browser deletes a user asset through it, so a user's file is never
// hard-deleted (docs/design/03-CoreSystems.md section 3.14).
//
// The Linux half asserts the whole freedesktop.org Trash layout, because it is
// the only layout a test can inspect. The Windows recycle bin and the macOS Trash
// are not readable through the filesystem, so there the test covers the argument
// checks the shared front end performs.

#include "Basalt/Platform/PlatformUtils.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Common/TestUtils.h"

#include <doctest.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

using Basalt::FileSystem;
using Basalt::PlatformUtils;
using Basalt::Result;
using Basalt::Testing::TestUtils::ReadTextFile;

namespace
{
	// Points $XDG_CONFIG_HOME at a directory for the duration of a test case, the
	// same way as the data home below.
	class ScopedConfigHome
	{
	public:
#if defined(BS_PLATFORM_LINUX)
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

	// Points $XDG_DATA_HOME at a directory for the duration of a test case.
	class ScopedDataHome
	{
	public:
#if defined(BS_PLATFORM_LINUX)
		explicit ScopedDataHome(const std::filesystem::path& directory)
		{
			if (const char* previous = std::getenv("XDG_DATA_HOME")) m_Previous = previous;
			::setenv("XDG_DATA_HOME", FileSystem::ToUtf8(directory).c_str(), 1);
		}

		~ScopedDataHome()
		{
			if (m_Previous.empty())
			{
				::unsetenv("XDG_DATA_HOME");
				return;
			}
			::setenv("XDG_DATA_HOME", m_Previous.c_str(), 1);
		}
#endif

	private:
		std::string m_Previous;
	};
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label (ADD_LABELS), and a case in no suite carries no label, so it
// is selected by nothing -- not by ctest -L Unit, which is every CI job's
// selection and run_all_tests.sh's.
TEST_SUITE("Unit")
{
	TEST_CASE("Platform: move to trash moves the file and writes a trash info")
	{
		Basalt::Testing::TestEnvironment environment;

		const std::filesystem::path scratch =
			std::filesystem::temp_directory_path() / ("BasaltTrashTests-" + std::to_string(PlatformUtils::GetProcessId()));
		REQUIRE(FileSystem::CreateDirectories(scratch / "Assets").IsOk());

		// The argument checks are the shared front end's, on every platform.
		CHECK(PlatformUtils::MoveToTrash({}).GetError().Code == Basalt::ErrorCode::InvalidArgument);
		CHECK(PlatformUtils::MoveToTrash(scratch / "no-such-file").GetError().Code == Basalt::ErrorCode::FileNotFound);

#if defined(BS_PLATFORM_LINUX)
		ScopedDataHome guard{ scratch / "data" };
		const std::filesystem::path source = scratch / "Assets";
		const std::filesystem::path victim = source / "Rock with spaces.fbx";
		const std::filesystem::path trash = scratch / "data" / "Trash";

		{
			std::ofstream file(victim, std::ios::binary);
			file << "mesh data";
		}

		// A relative path resolves against the working directory, and the trash info
		// stores the absolute original.
		const std::filesystem::path previousCwd = std::filesystem::current_path();
		std::filesystem::current_path(scratch);
		const Result<void> moved = PlatformUtils::MoveToTrash("Assets/Rock with spaces.fbx");
		std::filesystem::current_path(previousCwd);
		REQUIRE_MESSAGE(moved.IsOk(), moved.GetError().Message);
		CHECK_FALSE(std::filesystem::exists(victim));

		const std::filesystem::path trashed = trash / "files" / "Rock with spaces.fbx";
		REQUIRE_MESSAGE(std::filesystem::exists(trashed), "the file did not arrive in the trash");
		CHECK(ReadTextFile(trashed) == "mesh data");

		// The .trashinfo names the original location, percent-encoded, with an ISO 8601
		// deletion date.
		const std::string info = ReadTextFile(trash / "info" / "Rock with spaces.fbx.trashinfo");
		CHECK_MESSAGE(info.starts_with("[Trash Info]\nPath="), "the trash info has no header: " << info);
		// The original path is percent-encoded with the separators left literal, so the
		// spaces become %20.
		const std::string original = FileSystem::ToUtf8(std::filesystem::absolute(victim));
		std::string expectedPath;
		for (size_t index = 0; index < original.size(); ++index)
		{
			if (original[index] == ' ')
			{
				expectedPath += "%20";
				continue;
			}
			expectedPath += original[index];
		}
		CHECK_MESSAGE(info.find("Path=" + expectedPath) != std::string::npos, "the trash info does not name the original: " << info);
		CHECK(info.find("DeletionDate=") != std::string::npos);

		// A second file of the same name does not overwrite the first: the spec appends
		// " (k)".
		{
			std::ofstream again(victim, std::ios::binary);
			again << "second";
		}
		CHECK(PlatformUtils::MoveToTrash(victim).IsOk());
		CHECK(std::filesystem::exists(trash / "files" / "Rock with spaces (2).fbx"));
		CHECK(ReadTextFile(trash / "files" / "Rock with spaces.fbx") == "mesh data");

		// A directory moves as a whole.
		REQUIRE(FileSystem::CreateDirectories(source / "Sub" / "Inner").IsOk());
		std::ofstream(source / "Sub" / "Inner" / "note.txt") << "text";
		CHECK(PlatformUtils::MoveToTrash(source / "Sub").IsOk());
		CHECK(std::filesystem::exists(trash / "files" / "Sub" / "Inner" / "note.txt"));
		CHECK_FALSE(std::filesystem::exists(source / "Sub"));
#endif

		(void)FileSystem::RemoveAll(scratch);
	}

	TEST_CASE("Platform: the user data and config directories follow the environment")
	{
		Basalt::Testing::TestEnvironment environment;

		const std::filesystem::path scratch =
			std::filesystem::temp_directory_path() / ("BasaltConfigDirs-" + std::to_string(PlatformUtils::GetProcessId()));
		REQUIRE(FileSystem::CreateDirectories(scratch).IsOk());

#if defined(BS_PLATFORM_LINUX)
		// $XDG_DATA_HOME and $XDG_CONFIG_HOME win when set (03-CoreSystems.md
		// section 3.14), and the .local/share and .config fallbacks apply when they
		// are not.
		{
			ScopedDataHome dataGuard{ scratch / "data" };
			ScopedConfigHome configGuard{ scratch / "config" };
			CHECK_MESSAGE(PlatformUtils::GetUserDataDirectory() == scratch / "data", "the data directory follows XDG_DATA_HOME");
			CHECK_MESSAGE(PlatformUtils::GetUserConfigDirectory() == scratch / "config", "and the config one XDG_CONFIG_HOME");
		}

		ScopedDataHome emptyData{ "" };
		ScopedConfigHome emptyConfig{ "" };
		CHECK_MESSAGE(PlatformUtils::GetUserDataDirectory().filename() == "share", "an empty variable falls back to ~/.local/share");
		CHECK_MESSAGE(PlatformUtils::GetUserConfigDirectory().filename() == ".config", "and the config directory to ~/.config");
#endif
	}

	TEST_CASE("Platform: opening a path with the default application refuses a path that is not there")
	{
		// Section 3.14's OpenWithDefaultApplication is what hands a path to the desktop:
		// the content browser's "Show in File Manager" and the Help menu's two folder
		// items all go through it. A path that does not exist is refused before anything
		// starts, because the alternative is an error dialog the editor cannot close.
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path missing = environment.GetTempDirectory() / "no-such-thing";
		const Result<void> refused = PlatformUtils::OpenWithDefaultApplication(missing);
		CHECK_FALSE(refused.IsOk());
		CHECK(refused.GetError().Code == Basalt::ErrorCode::FileNotFound);

		// An empty path is an argument error rather than a crash.
		CHECK_FALSE(PlatformUtils::OpenWithDefaultApplication({}).IsOk());

		// Every platform has a handler: xdg-open on Linux, open on macOS, and the shell
		// itself on Windows, which needs no program name at all.
#if defined(BS_PLATFORM_LINUX)
		CHECK(std::string{ PlatformUtils::DefaultApplicationProgram() } == "xdg-open");
#elif defined(BS_PLATFORM_MACOS)
		CHECK(std::string{ PlatformUtils::DefaultApplicationProgram() } == "open");
#else
		CHECK(std::string{ PlatformUtils::DefaultApplicationProgram() }.empty());
#endif
	}

#if defined(BS_PLATFORM_LINUX)
	TEST_CASE("Platform: opening a path with the default application starts the desktop's handler")
	{
		// The refusal above is the half a test can assert anywhere. This is the other
		// half, on the one platform where a handler can be impersonated: a stand-in
		// xdg-open at the front of PATH records what it was asked to open, so the test
		// proves the path reaches the helper and not merely that the call returned.
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path folder = environment.GetTempDirectory() / "folder";
		REQUIRE(FileSystem::CreateDirectories(folder).IsOk());

		const std::filesystem::path fakeDirectory = environment.GetTempDirectory() / "bin";
		REQUIRE(FileSystem::CreateDirectories(fakeDirectory).IsOk());
		const std::filesystem::path script = fakeDirectory / "xdg-open";
		const std::filesystem::path record = environment.GetTempDirectory() / "opened.txt";
		{
			std::ofstream file(script);
			file << "#!/bin/sh\nprintf '%s' \"$1\" > " << FileSystem::ToUtf8(record) << "\n";
		}
		::chmod(FileSystem::ToUtf8(script).c_str(), 0755);

		const std::string previousPath = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
		const std::string fakePath = FileSystem::ToUtf8(fakeDirectory) + ":" + previousPath;
		::setenv("PATH", fakePath.c_str(), 1);
		const Result<void> opened = PlatformUtils::OpenWithDefaultApplication(folder);
		::setenv("PATH", previousPath.c_str(), 1);

		REQUIRE_MESSAGE(opened.IsOk(), "the helper started");
		// The helper runs in its own session, so the record appears a moment later. It is
		// read with a plain stream rather than TestUtils' helper, which fails the case
		// when the file is not there yet.
		std::string written;
		for (int attempt = 0; attempt < 300 && written.empty(); ++attempt)
		{
			std::ifstream file(record);
			if (file)
			{
				std::ostringstream contents;
				contents << file.rdbuf();
				written = contents.str();
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		REQUIRE_MESSAGE(!written.empty(), "the handler wrote what it was asked to open");
		const std::filesystem::path openedPath = std::filesystem::path{ written };
		CHECK_MESSAGE(std::filesystem::canonical(openedPath) == std::filesystem::canonical(folder),
			"the handler was asked to open the folder that was passed to it");
	}
#endif
}
