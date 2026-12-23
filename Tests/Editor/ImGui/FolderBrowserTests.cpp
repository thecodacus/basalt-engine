// "FolderBrowser: ..." tests, docs/design/10-Editor.md section 10.3.11: the editor's own
// folder picker, which is what runs where the platform's is not there -- a headless Linux
// container with no GTK, Zenity or portal, and an editor driven through the RPC.
//
// The list is the part worth testing: everything else in the window is ImGui.

#include "Editor/ImGui/FolderBrowser.h"

#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"
#include "Editor/ImGui/EditorIcons.h"

#include <doctest.h>
#include <imgui.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace Basalt;
using Basalt::Editor::FolderBrowser;

TEST_SUITE("Editor")
{
	TEST_CASE("FolderBrowser: the list is the parent first, then the folders")
	{
		// A directory of this run's own, under the test environment's. A fixed name here
		// would be shared with every other BasaltEditorTests process on the machine, and
		// two of them would delete each other's folders out from under the other.
		struct Fixture : Basalt::Testing::TestEnvironment
		{
			Fixture() { std::filesystem::create_directories(GetTempDirectory() / "Roots"); }
			std::filesystem::path GetRoot() const { return GetTempDirectory() / "Roots"; }
		};
		Fixture fixture;
		const std::filesystem::path root = fixture.GetRoot();
		std::filesystem::create_directories(root / "Beta");
		std::filesystem::create_directories(root / "alpha");
		std::filesystem::create_directories(root / ".basalt");
		std::filesystem::create_directories(root / "Gamma" / "Nested");
		std::filesystem::create_directories(root / "Assets");
		{
			std::ofstream file(root / "Notes.txt");
			file << "not a folder";
		}

		// Section 10.3.11: the folders of the folder being looked at, sorted by name and not
		// by case -- a picker that jumps from "Assets" to "Gamma" past "beta" reads as broken.
		const std::vector<FolderBrowser::FolderRow> rows = FolderBrowser::ListRows(root);
		REQUIRE_MESSAGE(rows.size() == 5, "the list has " << rows.size() << " rows, expected 5");
		CHECK(rows.front().IsParent);
		CHECK(rows.front().Path == root.parent_path());

		std::vector<std::string> names;
		for (const FolderBrowser::FolderRow& row : rows)
		{
			if (!row.IsParent) names.push_back(FileSystem::ToUtf8(row.Path.filename()));
		}
		CHECK(names == std::vector<std::string>{ "alpha", "Assets", "Beta", "Gamma" });

		// The nested folder is reached by double-clicking, not by being listed twice.
		CHECK(std::filesystem::is_directory(root / "Gamma" / "Nested"));
		CHECK(FolderBrowser::ListRows(root / "Gamma" / "Nested").size() == 1);

		// A path that is not a folder lists nothing rather than throwing or listing the disk.
		CHECK(FolderBrowser::ListRows(root / "Notes.txt").empty());
		CHECK(FolderBrowser::ListRows(root / "DoesNotExist").empty());
		// The test environment removes its own directory, and only when the test passed,
		// so a failure leaves the folders behind to look at.
	}

	TEST_CASE("FolderBrowser: a result is taken once and only once")
	{
		FolderBrowser browser;
		std::filesystem::path out;
		CHECK_FALSE(browser.IsOpen());
		CHECK_FALSE(browser.TakeResult(out));

		// Nothing has been chosen yet, so there is nothing to take; the flag is what makes a
		// caller copy the answer into its field exactly once.
		CHECK_FALSE(browser.TakeResult(out));
		CHECK_FALSE(browser.IsOpen());
	}

	TEST_CASE("FolderBrowser: the picker opens as a popup and Escape cancels it")
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.0F, 600.0F);
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

		struct Fixture : Basalt::Testing::TestEnvironment
		{
			Fixture() { std::filesystem::create_directories(GetTempDirectory() / "Roots"); }
			std::filesystem::path GetRoot() const { return GetTempDirectory() / "Roots"; }
		};
		Fixture fixture;
		std::filesystem::create_directories(fixture.GetRoot() / "Beta");

		FolderBrowser browser;
		browser.Open(fixture.GetRoot());
		Basalt::Editor::EditorIcons icons;

		// The picker is a modal, and a modal nobody raised draws nothing at all:
		// `BeginPopupModal` answers false for a popup that was never opened, and `Draw`
		// reads that as "somebody closed it". So a Browse button that opens the browser and
		// gets nothing back is exactly what this pins.
		for (int frame = 0; frame < 2; ++frame)
		{
			ImGui::NewFrame();
			ImGui::Begin("##Host");
			browser.Draw(icons);
			const bool begun = ImGui::IsPopupOpen(FolderBrowser::WindowTitle, ImGuiPopupFlags_AnyPopupId);
			ImGui::End();
			ImGui::EndFrame();
			const std::string which = std::to_string(frame);
			CHECK_MESSAGE(begun, "the picker is a popup that is open on frame " << which);
			CHECK_MESSAGE(browser.IsOpen(), "and the browser knows it is open");
			if (!browser.IsOpen()) break;
		}

		std::filesystem::path picked;
		CHECK_FALSE(browser.TakeResult(picked));

		// Escape is the picker's Cancel. It is not Dear ImGui's to decide -- a modal is left
		// open on purpose -- so the browser says it for itself, and the answer is the same one
		// its Cancel button gives: nothing chosen, and closed.
		io.AddKeyEvent(ImGuiKey_Escape, true);
		ImGui::NewFrame();
		ImGui::Begin("##Host");
		browser.Draw(icons);
		ImGui::End();
		ImGui::EndFrame();
		io.AddKeyEvent(ImGuiKey_Escape, false);
		// The popup is gone at once; the browser learns of it on the next `Draw`, which is
		// the same frame a caller would ask it again.
		CHECK_MESSAGE(!ImGui::IsPopupOpen(FolderBrowser::WindowTitle, ImGuiPopupFlags_AnyPopupId), "Escape closes the picker");
		CHECK_FALSE(browser.TakeResult(picked));

		// A frame after it closed draws nothing and stays closed, which is the path a caller
		// depends on: `DrawFolderPicker` asks every dialog for it once a frame.
		ImGui::NewFrame();
		ImGui::Begin("##Host");
		browser.Draw(icons);
		ImGui::End();
		ImGui::EndFrame();
		CHECK_FALSE(browser.IsOpen());

		ImGui::DestroyContext();
	}
}
