// The window layout's home, docs/design/10-Editor.md section 10.1's `io.IniFilename`
// ("<Project>/.basalt/layout.ini", and nothing at all with no project open).
//
// The test asserts the load half through ImGui's own loader and writer: a layout file
// of the shape ImGui writes is pointed at, and writing the settings back out proves
// the file was read. It needs no graphics backend, because a frame does -- and the
// build compiles ImGui with the new texture protocol only, so a context with no
// backend refuses to draw one. That half is checked in a running editor instead.

#include "Editor/ImGui/EditorLayoutFile.h"

#include "Common/TestEnvironment.h"
#include "imgui.h"

#include <doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using Basalt::FileSystem;
using Basalt::Editor::UseLayoutFile;

namespace
{
	std::string ReadFile(const std::filesystem::path& path)
	{
		std::ifstream file(path);
		std::ostringstream contents;
		contents << file.rdbuf();
		return contents.str();
	}
} // namespace

TEST_SUITE_BEGIN("Editor");
TEST_CASE("Editor: the project's layout file is the one the window layout is read from")
{
	Basalt::Testing::TestEnvironment environment;

	// No context yet: pointing at a file must not create one, because --headless has no
	// ImGui at all (10-Editor.md section 10.1).
	const std::filesystem::path early = environment.GetTempDirectory() / "early.ini";
	UseLayoutFile(early);
	CHECK(ImGui::GetCurrentContext() == nullptr);

	// A layout file of the shape ImGui writes: one window where the user put it.
	const std::filesystem::path layout = environment.GetTempDirectory() / "layout.ini";
	{
		std::ofstream file(layout);
		file << "[Window][LayoutProbe]\nPos=300,200\nSize=200,150\n";
	}

	ImGui::CreateContext();
	ImGui::GetIO().DisplaySize = ImVec2(640.0F, 480.0F);

	// Pointing at the project's file makes it the file ImGui saves to as well.
	UseLayoutFile(layout);
	CHECK(std::string{ ImGui::GetIO().IniFilename != nullptr ? ImGui::GetIO().IniFilename : "" } == FileSystem::ToUtf8(layout));

	// Writing the settings back out through ImGui's own saver proves its loader read
	// the file: the window's place survives the round trip.
	const std::filesystem::path again = environment.GetTempDirectory() / "again.ini";
	const std::string againText = FileSystem::ToUtf8(again);
	ImGui::SaveIniSettingsToDisk(againText.c_str());
	const std::string written = ReadFile(again);
	CHECK(written.find("LayoutProbe") != std::string::npos);
	CHECK(written.find("Pos=300,200") != std::string::npos);

	// A file that does not exist yet is simply where the layout will be written; the
	// pointer still points at it.
	const std::filesystem::path future = environment.GetTempDirectory() / "not-written-yet.ini";
	UseLayoutFile(future);
	CHECK(std::string{ ImGui::GetIO().IniFilename != nullptr ? ImGui::GetIO().IniFilename : "" } == FileSystem::ToUtf8(future));
	CHECK_FALSE(FileSystem::Exists(future));

	// An empty path turns saving off, which is what the launcher runs with.
	UseLayoutFile({});
	CHECK(ImGui::GetIO().IniFilename == nullptr);

	ImGui::DestroyContext();
}
TEST_SUITE_END;
