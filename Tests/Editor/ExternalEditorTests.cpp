// The external script editor, docs/design/10-Editor.md section 10.3.5 ("Script ->
// open in the external editor") and section 10.5's `ExternalScriptEditor`.
//
// Two halves: the command line the setting holds has to split into arguments the
// way the user means it, and a command that cannot be started has to say so rather
// than leave a double-click doing nothing.

#include "Editor/ExternalEditor.h"

#include "Basalt/FileSystem/FileSystem.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using Basalt::FileSystem;
using Basalt::Editor::BuildScriptEditorCommand;
using Basalt::Editor::OpenScriptInExternalEditor;

TEST_SUITE_BEGIN("Editor");
TEST_CASE("Editor: the external script editor's command line splits the way a shell would")
{
	// Section 10.5's own example.
	const std::filesystem::path script = "/tmp/My Games/Player.lua";
	const std::vector<std::string> code = BuildScriptEditorCommand("code -g {file}:{line}", script, 12);
	REQUIRE(code.size() == 3);
	CHECK(code[0] == "code");
	CHECK(code[1] == "-g");
	// The path is one argument even with a space in it, and the placeholder inside the
	// same word is substituted in place.
	CHECK(code[2] == "/tmp/My Games/Player.lua:12");

	// A double-quoted run is one argument.
	const std::vector<std::string> quoted = BuildScriptEditorCommand("editor \"{file}\"", script, 1);
	REQUIRE(quoted.size() == 2);
	CHECK(quoted[1] == "/tmp/My Games/Player.lua");

	// Runs of whitespace separate, and a template with nothing in it means the OS
	// default application: an empty command line, which the caller reads as "open it
	// yourself".
	CHECK(BuildScriptEditorCommand("   ", script, 1).empty());
	CHECK(BuildScriptEditorCommand("", script, 1).empty());

	// Every placeholder goes, and a line of zero is written as zero rather than
	// dropping the placeholder.
	const std::vector<std::string> both = BuildScriptEditorCommand("{file} --line {line} --also {line}", script, 0);
	REQUIRE(both.size() == 5);
	CHECK(both[1] == "--line");
	CHECK(both[2] == "0");
	CHECK(both[4] == "0");
}

TEST_CASE("Editor: a script opens in the configured editor or in the OS default one")
{
	Basalt::Testing::TestEnvironment environment;

	// A configured command whose program is not installed is an error the caller
	// reports. A double-click that silently does nothing tells the user nothing.
	const std::filesystem::path script = environment.GetTempDirectory() / "Behaviour.lua";
	{
		std::ofstream file(script);
		file << "-- behaviour\n";
	}
	const Basalt::Result<void> refused = OpenScriptInExternalEditor("no-such-basalt-editor-program {file}", script, 1);
	CHECK_FALSE(refused.IsOk());
	CHECK(refused.GetError().Code == Basalt::ErrorCode::IoError);

	// With no command configured the file goes to the desktop's registered application,
	// which checks that the file exists before anything starts.
	const Basalt::Result<void> missing = OpenScriptInExternalEditor("", environment.GetTempDirectory() / "gone.lua", 1);
	CHECK_FALSE(missing.IsOk());
	CHECK(missing.GetError().Code == Basalt::ErrorCode::FileNotFound);
}
TEST_SUITE_END;
