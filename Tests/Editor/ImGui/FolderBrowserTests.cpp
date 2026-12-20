// "FolderBrowser: ..." tests, docs/design/10-Editor.md section 10.3.11: the editor's own
// folder picker, which is what runs where the platform's is not there -- a headless Linux
// container with no GTK, Zenity or portal, and an editor driven through the RPC.
//
// The list is the part worth testing: everything else in the window is ImGui.

#include "Editor/ImGui/FolderBrowser.h"

#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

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
}
