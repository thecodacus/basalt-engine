// `require` through the VFS, docs/design/09-Scripting.md section 9.3.2 step 3.
//
// A module is read by the engine and compiled by the engine, so what is worth
// checking is where its bytes come from -- a mounted scheme and nothing else --
// and that the standard `require` above the searchers caches, because that is the
// whole of the feature: a script that requires a module twice has one table.

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/PakArchive.h"
#include "Basalt/FileSystem/PakWriter.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
	using Basalt::FileSystem;
	using Basalt::PakArchive;
	using Basalt::PakInput;
	using Basalt::PakWriter;
	using Basalt::VirtualFileSystem;
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptSessionSettings;

	// The module the tests require. It counts its own runs through `Game`, which
	// only a session VM has, so a second `require` that ran it again reads 2.
	constexpr const char* CountingModule = R"LUA(
		Game.ModuleLoads = (Game.ModuleLoads or 0) + 1
		return { Name = "Utils.Math", Sum = function(a, b) return a + b end }
	)LUA";

	// Writes a one-file pak. A pak is what a cooked game carries, so this is how
	// the module reaches a session in the test that matters.
	Basalt::Result<void> WriteSingleFilePak(const std::filesystem::path& outPath, const std::string& path, const std::string& source)
	{
		const std::vector<uint8_t> bytes(source.begin(), source.end());
		PakInput input;
		// A raw-file entry's handle is the hash of its path with the top bit set, so
		// it cannot collide with an asset handle (04-AssetSystem.md section 4.6.3).
		input.Handle = FileSystem::HashBytes(bytes) | (uint64_t{ 1 } << 63);
		input.Path = path;
		input.Blob = bytes;
		input.Store = true;

		const std::vector<PakInput> inputs{ input };
		return PakWriter::Write(outPath, inputs);
	}

	// What a chunk came back with, or what it raised. The raise text is what the
	// not-found assertions look in.
	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	// A session with the schemes this test mounts and nothing else.
	struct Mounted
	{
		VirtualFileSystem FileSystem;
		ScriptEngine Engine;
	};
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: require resolves through vfs")
	{
		Basalt::Testing::TestEnvironment Environment;
		const std::filesystem::path PakPath = Environment.GetTempDirectory() / "Scripts.pak";
		const Basalt::Result<void> written = WriteSingleFilePak(PakPath, "Scripts/Utils/Math.lua", CountingModule);
		REQUIRE_MESSAGE(written.IsOk(), "the test pak is written");

		SUBCASE("a module is read through the mounted scheme and cached")
		{
			Mounted mounted;
			const auto pak = PakArchive::Open(PakPath);
			REQUIRE_MESSAGE(pak.IsOk(), "the test pak opens");
			REQUIRE_MESSAGE(mounted.FileSystem.MountPak("assets", pak.GetValue()).IsOk(), "the pak is mounted at assets");

			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(mounted.Engine.BeginSession(settings).IsOk(), "the session starts");

			CHECK_MESSAGE(Run(mounted.Engine, "return type(require)") == "function", "a session has require");
			CHECK_MESSAGE(Run(mounted.Engine,
							  "local a = require('Utils.Math') local b = require('Utils.Math') "
							  "return a == b and a.Name") == "Utils.Math",
				"the second call returns the first call's table");
			// The cache is what makes that true: without it the module would have run
			// twice and counted two.
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(Game.ModuleLoads)") == "1", "the module ran once");
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(require('Utils.Math').Sum(2, 3))") == "5",
				"and the table it returned is the module's own");
		}

		SUBCASE("the same module name resolves in a mounted folder")
		{
			// What a project's Assets folder is before it is cooked: the searcher
			// reads the scheme, and the mount decides what the scheme is.
			Mounted mounted;
			const std::filesystem::path root = Environment.GetTempDirectory() / "Assets";
			REQUIRE_MESSAGE(FileSystem::CreateDirectories(root / "Scripts/Utils").IsOk(), "the folder is made");
			REQUIRE_MESSAGE(FileSystem::WriteText(root / "Scripts/Utils/Math.lua", CountingModule).IsOk(), "the module is written");
			REQUIRE_MESSAGE(mounted.FileSystem.MountDirectory("assets", root, false).IsOk(), "the folder is mounted at assets");

			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(mounted.Engine.BeginSession(settings).IsOk(), "the session starts");
			CHECK_MESSAGE(Run(mounted.Engine, "return require('Utils.Math').Name") == "Utils.Math", "the module is found in the folder");
		}

		SUBCASE("a module nobody mounted is reported by the script it would have been")
		{
			Mounted mounted;
			REQUIRE_MESSAGE(mounted.FileSystem.MountDirectory("assets", Environment.GetTempDirectory(), false).IsOk(),
				"the temp folder is mounted at assets");

			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(mounted.Engine.BeginSession(settings).IsOk(), "the session starts");

			const std::string raised = Run(mounted.Engine, "return require('Nope.Missing')");
			const std::string message = "the message names the script: " + raised;
			CHECK_MESSAGE(raised.find("no script 'Scripts/Nope/Missing.lua'") != std::string::npos, message);

			// A file that is there but not under the module's scheme is not a module,
			// and nothing else is searched: there is no path to search.
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(package.path)") == "nil", "package.path is gone");
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(package.cpath)") == "nil", "package.cpath is gone");
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(package.loadlib)") == "nil", "package.loadlib is gone");
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(package.searchpath)") == "nil", "package.searchpath is gone");
			CHECK_MESSAGE(Run(mounted.Engine, "return type(package.loaded)") == "table", "package.loaded stays");
			CHECK_MESSAGE(Run(mounted.Engine, "return type(package.preload)") == "table", "package.preload stays");
			CHECK_MESSAGE(Run(mounted.Engine, "return tostring(#package.searchers)") == "2", "there are the two searchers");
		}

		SUBCASE("a session with no file system has no modules at all")
		{
			ScriptEngine engine;
			// BeginSession({}) is a session with nothing mounted. It answers every
			// module the same way rather than reaching for the file system.
			REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");
			CHECK_MESSAGE(Run(engine, "return type(require)") == "function", "require is still there");
			CHECK_MESSAGE(Run(engine, "return require('Utils.Math')").find("no script 'Scripts/Utils/Math.lua'") != std::string::npos,
				"and every module is not found");
		}

		SUBCASE("a loader installed through package.preload is used")
		{
			Mounted mounted;
			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(mounted.Engine.BeginSession(settings).IsOk(), "the session starts");
			CHECK_MESSAGE(Run(mounted.Engine,
							  "package.preload.Pre = function() return { From = 'preload' } end "
							  "return require('Pre').From") == "preload",
				"the first searcher gets its chance");
		}

		SUBCASE("a module that does not compile says which file it was")
		{
			Mounted mounted;
			const std::filesystem::path root = Environment.GetTempDirectory() / "Broken";
			REQUIRE_MESSAGE(FileSystem::CreateDirectories(root / "Scripts").IsOk(), "the folder is made");
			REQUIRE_MESSAGE(FileSystem::WriteText(root / "Scripts/Broken.lua", "local x = = 1\n").IsOk(), "the module is written");
			REQUIRE_MESSAGE(mounted.FileSystem.MountDirectory("assets", root, false).IsOk(), "the folder is mounted at assets");

			ScriptSessionSettings settings;
			settings.Vfs = &mounted.FileSystem;
			REQUIRE_MESSAGE(mounted.Engine.BeginSession(settings).IsOk(), "the session starts");

			const std::string raised = Run(mounted.Engine, "return require('Broken')");
			const std::string message = "the chunk is named after the module, so the error points at the file: " + raised;
			CHECK_MESSAGE(raised.find("Scripts/Broken.lua") != std::string::npos, message);
		}
	}
}
