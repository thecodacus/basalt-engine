// Where Dear ImGui keeps the window layout, docs/design/10-Editor.md section 10.1's
// `io.IniFilename`: `<Project>/.basalt/layout.ini`, and no file at all while the
// launcher runs.
//
// Without this the editor forgets where every panel was every time it is closed,
// which is the first thing a user notices about an editor. ImGui loads an ini file
// on its first frame and saves it every five seconds after that and at shutdown, so
// pointing it at the project's file is the whole job -- except that the editor is
// already drawing frames when a project opens, so the load has to be asked for.
#pragma once

#include "Basalt/FileSystem/FileSystem.h"
#include "imgui.h"

#include <filesystem>
#include <string>

namespace Basalt::Editor
{
	// Points Dear ImGui at `path` and loads the layout it holds.
	//
	// An empty path turns saving off, which is what the launcher runs with: nothing is
	// written until a project is open. A path with no file yet is simply the place the
	// layout will be written to.
	//
	// Does nothing without an ImGui context, because `--headless` has no ImGui at all
	// (10-Editor.md section 10.1). Loading a second project's file merges into the
	// windows this session already has rather than replacing them: the panel names are
	// the same, and tearing the context down to swap one project's geometry for
	// another's would close every window the user has open.
	inline void UseLayoutFile(const std::filesystem::path& path)
	{
		ImGuiContext* context = ImGui::GetCurrentContext();
		if (context == nullptr) return;

		// ImGui holds the file name as a `const char*`, so the string it points at has
		// to outlive this call: one layout file per process, which is all the editor
		// ever has.
		static std::string held;

		if (path.empty())
		{
			held.clear();
			ImGui::GetIO().IniFilename = nullptr;
			return;
		}

		held = FileSystem::ToUtf8(path);
		ImGui::GetIO().IniFilename = held.c_str();

		// The first frame is long past by the time a project opens, and ImGui loads an
		// ini file only then -- unless it is loaded by hand, which is what this is for.
		if (FileSystem::Exists(path)) ImGui::LoadIniSettingsFromDisk(held.c_str());
	}

	// Writes the layout now instead of waiting for ImGui's five-second timer, so a
	// window the user moved is where they left it even if the process is killed.
	inline void SaveLayoutNow()
	{
		if (ImGui::GetCurrentContext() == nullptr) return;
		ImGui::SaveIniSettingsToDisk(ImGui::GetIO().IniFilename);
	}
} // namespace Basalt::Editor
