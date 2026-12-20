// The `Storage` module, docs/design/09-Scripting.md section 9.6.15.
//
// The module is a copy of one file, so what matters is that the copy is exact in
// both directions -- a settings value that comes back a different number is a
// settings system nobody can use -- and that the two ways a store goes wrong are
// handled: one past the limit, and one that will not parse.

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <filesystem>
#include <string>

namespace
{
	using Basalt::FileSystem;
	using Basalt::Scripting::ScriptEngine;
	using Basalt::Scripting::ScriptSessionSettings;

	// What a chunk came back with, or what it raised.
	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	// A session bound to `storagePath`. A store that will not parse is not a session
	// that fails to start (section 9.3.2 step 9), so this checks only that the
	// session itself came up.
	void StartSession(ScriptEngine& engine, const std::filesystem::path& storagePath)
	{
		ScriptSessionSettings settings;
		settings.StoragePath = storagePath;
		const Basalt::Result<void> started = engine.BeginSession(settings);
		REQUIRE_MESSAGE(started.IsOk(), "the session starts");
	}

	// Every subcase starts from no file at all: the store is loaded when the session
	// starts and written when it ends, so one subcase's data would otherwise be the
	// next one's starting point.
	void ClearStore(const std::filesystem::path& store, const std::filesystem::path& corrupt, const std::filesystem::path& other)
	{
		const Basalt::Result<void> removed = FileSystem::Remove(store);
		const Basalt::Result<void> removedCorrupt = FileSystem::Remove(corrupt);
		const Basalt::Result<void> removedOther = FileSystem::Remove(other);
		CHECK(removed.IsOk());
		CHECK(removedCorrupt.IsOk());
		CHECK(removedOther.IsOk());
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: storage")
	{
		Basalt::Testing::TestEnvironment Environment;
		const std::filesystem::path StorePath = Environment.GetTempDirectory() / "Storage.json";
		const std::filesystem::path CorruptPath = Environment.GetTempDirectory() / "Storage.json.corrupt";
		const std::filesystem::path OtherPath = Environment.GetTempDirectory() / "Other.json";

		SUBCASE("every storable value round-trips exactly")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			ScriptEngine engine;
			StartSession(engine, StorePath);

			CHECK_MESSAGE(Run(engine, "Storage.Set('flag', true) return tostring(Storage.Get('flag'))") == "true", "a boolean");
			CHECK_MESSAGE(Run(engine, "Storage.Set('count', 7) return tostring(Storage.Get('count'))") == "7", "an integer");
			CHECK_MESSAGE(
				Run(engine, "Storage.Set('ratio', 0.1) return tostring(Storage.Get('ratio'))") == "0.1", "a number that is not whole");
			CHECK_MESSAGE(Run(engine, "Storage.Set('name', 'Ada') return Storage.Get('name')") == "Ada", "a string");
			CHECK_MESSAGE(Run(engine, "Storage.Set('named', { Speed = 3, Label = 'x' }) return Storage.Get('named').Label") == "x",
				"a table of named values");
			CHECK_MESSAGE(
				Run(engine, "Storage.Set('list', { 10, 20, 30 }) return #Storage.Get('list') .. ':' .. Storage.Get('list')[2]") == "3:20",
				"an array");

			// The copy is the script's to change, which is what section 9.6.15's
			// "a deep copy" is for.
			CHECK_MESSAGE(
				Run(engine, "local table = Storage.Get('named') table.Label = 'changed' return Storage.Get('named').Label") == "x",
				"and what came back is a copy");

			CHECK_MESSAGE(Run(engine, "return Storage.Get('missing', 'fallback')") == "fallback", "a default answers for a missing key");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Get('missing'))") == "nil", "and nil without one");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Has('flag'))") == "true", "Has");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Delete('flag'))") == "true", "Delete says it was there");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Delete('flag'))") == "false", "and is false the second time");
		}

		SUBCASE("the file is the store")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			{
				ScriptEngine writer;
				StartSession(writer, StorePath);
				CHECK_MESSAGE(Run(writer, "Storage.Set('survivor', 'yes') return tostring(Storage.Save())") == "true", "it saves");
			}
			// The engine is gone here, which is also section 9.6.15's automatic save
			// at the end of a session.
			CHECK_MESSAGE(FileSystem::Exists(StorePath), "and the file is there");

			ScriptEngine reader;
			StartSession(reader, StorePath);
			CHECK_MESSAGE(Run(reader, "return Storage.Get('survivor')") == "yes", "the next session reads it back");
		}

		SUBCASE("two sessions do not share one store")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			// The store belongs to the session that made it: an engine that wrote
			// another's data over its file would lose settings silently.
			ScriptEngine first;
			ScriptEngine second;
			StartSession(first, StorePath);
			StartSession(second, OtherPath);
			CHECK_MESSAGE(Run(first, "Storage.Set('mine', 1) return 'stored'") == "stored", "both take their writes");
			CHECK_MESSAGE(Run(second, "Storage.Set('theirs', 2) return 'stored'") == "stored", "each to its own file");
			CHECK_MESSAGE(Run(first, "return tostring(Storage.Get('theirs'))") == "nil", "and neither can see the other's");
			CHECK_MESSAGE(Run(second, "return tostring(Storage.Get('mine'))") == "nil", "in either direction");

			// Saved explicitly, the two files hold what their own session wrote.
			CHECK_MESSAGE(Run(first, "return tostring(Storage.Save())") == "true", "the first saves");
			CHECK_MESSAGE(Run(second, "return tostring(Storage.Save())") == "true", "and the second");
			CHECK_MESSAGE(
				FileSystem::ReadText(StorePath).ValueOr("").find("mine") != std::string::npos, "the first file has the first's data");
			CHECK_MESSAGE(FileSystem::ReadText(OtherPath).ValueOr("").find("theirs") != std::string::npos, "the second has the second's");
			CHECK_MESSAGE(FileSystem::ReadText(OtherPath).ValueOr("").find("mine") == std::string::npos, "and neither has the other's");
		}

		SUBCASE("the 1 MB limit is enforced")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			ScriptEngine engine;
			StartSession(engine, StorePath);
			CHECK_MESSAGE(Run(engine, "Storage.Set('big', string.rep('x', 600 * 1024)) return tostring(Storage.Save())") == "true",
				"a store just under the limit saves");

			const std::string refused = Run(engine, "Storage.Set('tooBig', string.rep('x', 600 * 1024)) return 'stored'");
			const std::string refusedMessage = "one past it is refused: " + refused;
			CHECK_MESSAGE(refused.find("larger than 1 MB") != std::string::npos, refusedMessage);
			// The refusal leaves the store as it was rather than half-written.
			CHECK_MESSAGE(Run(engine, "return tostring(#Storage.Get('big'))") == "614400", "and what was there stays");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Has('tooBig'))") == "false", "and what was refused is not in it");
		}

		SUBCASE("a file that will not parse is renamed and the store starts empty")
		{
			const Basalt::Result<void> written = FileSystem::WriteText(StorePath, "{ this is not a store");
			REQUIRE_MESSAGE(written.IsOk(), "the corrupt file is written");

			ScriptEngine engine;
			StartSession(engine, StorePath);
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Get('anything'))") == "nil", "the store is empty");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Has('anything'))") == "false", "and nothing is in it");
			CHECK_MESSAGE(FileSystem::Exists(CorruptPath), "the unreadable file is out of the way");
			CHECK_MESSAGE(!FileSystem::Exists(StorePath), "and the session did not read it as its own");

			// What the session writes from here is a store of its own.
			CHECK_MESSAGE(Run(engine, "Storage.Set('fresh', 1) return tostring(Storage.Save())") == "true", "it saves over the top");
		}

		SUBCASE("a file that is not a store is renamed too")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			// Valid JSON is not enough: the store is an object of key-value pairs.
			const Basalt::Result<void> written = FileSystem::WriteText(StorePath, "[1, 2, 3]");
			REQUIRE_MESSAGE(written.IsOk(), "the array file is written");

			ScriptEngine engine;
			StartSession(engine, StorePath);
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Has('anything'))") == "false", "the store starts empty");
			CHECK_MESSAGE(FileSystem::Exists(CorruptPath), "the file is out of the way");
		}

		SUBCASE("a save that cannot write says so and returns false")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			// A directory that does not exist: the write fails, and the script is told
			// by the return value and by one Error log rather than by a raise.
			Environment.ExpectLogError("Script", "Storage.Save", 2);
			const std::filesystem::path unwritable = Environment.GetTempDirectory() / "NoDirectory" / "Storage.json";
			ScriptEngine engine;
			StartSession(engine, unwritable);
			CHECK_MESSAGE(Run(engine, "Storage.Set('key', 1) return tostring(Storage.Save())") == "false", "the save reports the failure");
			CHECK_MESSAGE(Run(engine, "return tostring(Storage.Get('key'))") == "1", "and the store still holds what the script wrote");
			// The engine ends the session here, which tries again and fails again --
			// the second of the two expected records.
		}

		SUBCASE("a value the store cannot hold raises")
		{
			ClearStore(StorePath, CorruptPath, OtherPath);
			ScriptEngine engine;
			StartSession(engine, StorePath);

			CHECK_MESSAGE(Run(engine, "return Storage.Set('k', print)").find("not a storable value") != std::string::npos,
				"a function is not a value");
			CHECK_MESSAGE(
				Run(engine, "return Storage.Set(1, 'x')").find("key must be a string") != std::string::npos, "a number is not a key");
			CHECK_MESSAGE(Run(engine, "return Storage.Set('', 'x')").find("1-256 bytes") != std::string::npos, "an empty key is not a key");
			CHECK_MESSAGE(Run(engine, "return Storage.Set('k', { [1] = 1, [3] = 3 })").find("no holes") != std::string::npos,
				"an array with a hole is not an array");
			CHECK_MESSAGE(Run(engine, "return Storage.Set('k', { 1, name = 'x' })").find("not both") != std::string::npos,
				"a table that is both is neither");
			CHECK_MESSAGE(Run(engine, "return Storage.Set('k', { [true] = 1 })").find("array index") != std::string::npos,
				"a key of no kind is not a key");
			// Section 9.6.15: tables nest at most 8 levels deep. The loop hangs
			// levels under the table being stored, so 7 of them is 8 in all and 8 is 9.
			CHECK_MESSAGE(
				Run(engine, "local t = {} local n = t for i = 1, 7 do n.v = {} n = n.v end Storage.Set('deep', t) return 'stored'") ==
					"stored",
				"eight levels is inside the limit");
			const std::string nineLevels =
				Run(engine, "local t = {} local n = t for i = 1, 8 do n.v = {} n = n.v end return Storage.Set('deeper', t)");
			const std::string nineLevelsMessage = "nine is not: " + nineLevels;
			CHECK_MESSAGE(nineLevels.find("8 levels") != std::string::npos, nineLevelsMessage);
		}

		SUBCASE("a session with no storage path has no Storage")
		{
			ScriptEngine engine;
			REQUIRE_MESSAGE(engine.BeginSession({}).IsOk(), "the session starts");
			// Nothing to save means no module rather than one that throws its writes
			// away: reading the global then says what happened.
			CHECK_MESSAGE(Run(engine, "return Storage").find("undeclared global 'Storage'") != std::string::npos,
				"and a script that asks is told so");
		}
	}
}
