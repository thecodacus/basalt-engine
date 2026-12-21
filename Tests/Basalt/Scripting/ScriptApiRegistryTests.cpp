// The scripting API registry of docs/design/09-Scripting.md section 9.5.1: the
// description contract, the coverage counters and the two generated documents.

#include "Basalt/Scripting/ScriptApiRegistry.h"

#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace
{
	using Basalt::Scripting::ScriptApiEntry;
	using Basalt::Scripting::ScriptApiKind;
	using Basalt::Scripting::ScriptApiRegistry;
	using Basalt::Scripting::ScriptEngine;

	// A fully described entry, so a test that only cares about one field can
	// start from something Register accepts.
	ScriptApiEntry Describe(const std::string& module, const std::string& name, ScriptApiKind kind)
	{
		ScriptApiEntry entry;
		entry.Module = module;
		entry.Name = name;
		entry.Kind = kind;
		entry.Signature = module + "." + name + "() -> nil";
		entry.Description = "Does " + name + ".";
		entry.Example = module + "." + name + "()";
		return entry;
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest's ADD_LABELS turns
// the suite name into a CTest label, and a case in no suite has no label, so
// `ctest -L Unit` -- which is every CI job's selection -- would never run it.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: api registry entries are documented")
	{
		Basalt::Testing::TestEnvironment env;

		// The registry every module describes into. Empty today -- the first entries
		// arrive with M11.5 -- and this loop is what makes that an assertion rather
		// than an assumption: the moment a module describes something undocumented,
		// the generated reference grows a hole and this case goes red.
		ScriptEngine::InitializeGlobal();
		// Held as a count and not as a reference: the case shuts the registry down and
		// builds it again at the end, and a reference taken here would be left pointing
		// at a released registry. Reading it through the engine each time is what the
		// rest of the case does anyway.
		const std::size_t describedAtStart = ScriptEngine::GetApiRegistry().GetEntries().size();

		std::size_t described = 0;
		for (const ScriptApiEntry& entry : ScriptEngine::GetApiRegistry().GetEntries())
		{
			CAPTURE(entry.Module);
			CAPTURE(entry.Name);
			CHECK_FALSE(entry.Module.empty());
			CHECK_FALSE(entry.Name.empty());
			CHECK_FALSE(entry.Signature.empty());
			CHECK_FALSE(entry.Description.empty());
			CHECK_FALSE(entry.Example.empty());
			// The reference is indexed by ID, and section 9.5.1 promises index = ID.
			CHECK_MESSAGE(entry.ID == described, "the entry's ID is not its position in the list");
			++described;
		}
		CHECK_MESSAGE(ScriptEngine::GetApiRegistry().GetEntries().size() == described, "an entry was skipped by the check above");

		// The mechanics need entries, and the process-wide registry is the wrong
		// place to put throwaway ones: it outlives this case and every later case in
		// the binary would inherit them. A registry is an ordinary object; this is
		// what it is for.
		ScriptApiRegistry registry;
		CHECK_MESSAGE(registry.GetEntries().empty(), "a fresh registry is not empty");

		const std::uint32_t raycast = registry.Register(Describe("Physics", "Raycast", ScriptApiKind::Function));
		const std::uint32_t addForce = registry.Register(Describe("RigidBody", "AddForce", ScriptApiKind::Method));
		const std::uint32_t position = registry.Register(Describe("Entity", "Position", ScriptApiKind::PropertyRead));
		const std::uint32_t awake = registry.Register(Describe("ScriptBase", "Awake", ScriptApiKind::Callback));
		CHECK_MESSAGE(raycast == 0, "the first ID is not 0");
		CHECK_MESSAGE(addForce == 1, "the second ID is not 1");
		CHECK_MESSAGE(position == 2, "the third ID is not 2");
		CHECK_MESSAGE(awake == 3, "the fourth ID is not 3");
		CHECK_MESSAGE(
			registry.FindID("Physics", "Raycast", ScriptApiKind::Function) == raycast, "FindID did not find what Register returned");
		// The same name under a different kind is a different entry, which is what
		// makes a property's read and write halves describable side by side.
		CHECK_MESSAGE(registry.FindID("Entity", "Position", ScriptApiKind::PropertyRead) == position, "a property read was not found");

		CHECK_FALSE(registry.IsCoverageEnabled());
		// Nothing is counted while coverage is off, so a shipping game pays no
		// bookkeeping and the report is never half-filled.
		registry.Hit(raycast);
		CHECK_MESSAGE(registry.GetEntries()[raycast].CallCount == 0, "a call was counted while coverage was off");

		registry.SetCoverageEnabled(true);
		CHECK(registry.IsCoverageEnabled());
		registry.Hit(raycast);
		registry.Hit(raycast);
		registry.Hit(addForce);
		// Two hits on one entry, so the counter accumulates rather than latching.
		CHECK_MESSAGE(registry.GetEntries()[raycast].CallCount == 2, "two hits did not count as two");
		CHECK_MESSAGE(registry.GetEntries()[addForce].CallCount == 1, "a hit did not increment the counter");
		CHECK_MESSAGE(registry.GetEntries()[position].CallCount == 0, "an entry that was never called was counted");

		// An unwritten entry is the only kind the FeatureTest gate reports: a
		// callback the game never triggered is not an untested binding.
		// Awake was never called either, but it is a Callback: the scene never fired
		// it, which is not the same thing as a binding nobody tested.
		const std::vector<const ScriptApiEntry*> uncovered = registry.GetUncovered();
		REQUIRE_MESSAGE(uncovered.size() == 1, "the uncovered set is not exactly the entries that were never called");
		CHECK_MESSAGE(uncovered[0]->Name == "Position", "the uncovered entry is not the one that was never called");

		registry.ResetCounts();
		for (const ScriptApiEntry& entry : registry.GetEntries())
			CHECK_MESSAGE(entry.CallCount == 0, "ResetCounts left a counter behind");
		CHECK_MESSAGE(registry.GetUncovered().size() == 3, "after a reset only the callbacks are still excluded");

		// The reference and the stubs are generated from these entries, and both are
		// how an agent and an editor see the API.
		const std::string reference = registry.GenerateMarkdown();
		CHECK_MESSAGE(reference.find("Physics.Raycast() -> nil") != std::string::npos, "the reference lost a signature");
		CHECK_MESSAGE(reference.find("## RigidBody") != std::string::npos, "the reference lost a module heading");
		CHECK_MESSAGE(reference.find("Does AddForce.") != std::string::npos, "the reference lost a description");
		CHECK_MESSAGE(reference.find("RigidBody.AddForce()") != std::string::npos, "the reference lost an example");

		const std::string physicsOnly = registry.GenerateMarkdown("Physics");
		CHECK_MESSAGE(physicsOnly.find("## Physics") != std::string::npos, "the filtered reference lost its module");
		CHECK_MESSAGE(physicsOnly.find("## RigidBody") == std::string::npos, "the filter did not filter");

		const std::string stubs = registry.GenerateLuaLSStubs();
		CHECK_MESSAGE(stubs.find("---@meta") != std::string::npos, "the stubs are not a LuaLS meta file");
		CHECK_MESSAGE(stubs.find("---@class Physics") != std::string::npos, "the stubs lost a module class");
		CHECK_MESSAGE(stubs.find("function Physics.Raycast() end") != std::string::npos, "the stubs lost a function");
		CHECK_MESSAGE(stubs.find("---@field Position any") != std::string::npos, "the stubs lost a property");

		// Instrument is what every binding goes through, so it has to be invisible:
		// same arguments, same return value, one counted call.
		ScriptApiRegistry counted;
		const std::uint32_t id = counted.Register(Describe("Math", "Clamp", ScriptApiKind::Function));
		counted.SetCoverageEnabled(true);
		const auto clamp = Basalt::Scripting::Instrument(
			counted, id, [](int value, int low, int high) { return value < low ? low : (value > high ? high : value); });
		CHECK_MESSAGE(clamp(5, 0, 3) == 3, "the instrumented callable did not forward its arguments");
		CHECK_MESSAGE(clamp(-5, 0, 3) == 0, "the instrumented callable changed the result");
		CHECK_MESSAGE(clamp(2, 0, 3) == 2, "the instrumented callable changed a result it should pass through");
		CHECK_MESSAGE(counted.GetEntries()[id].CallCount == 3, "Instrument did not count one call per invocation");

		counted.SetCoverageEnabled(false);
		clamp(1, 0, 3);
		CHECK_MESSAGE(counted.GetEntries()[id].CallCount == 3, "Instrument counted while coverage was off");

		// Shutting down releases the registry and starting again builds a usable one.
		// Left initialized at the end rather than shut down: a later case in this
		// binary may want the process-wide registry, and InitializeGlobal is the one
		// that knows whether it is still there.
		ScriptEngine::ShutdownGlobal();
		ScriptEngine::InitializeGlobal();
		CHECK_MESSAGE(
			ScriptEngine::GetApiRegistry().GetEntries().size() == describedAtStart, "the registry did not come back the same size");
	}

	TEST_CASE("Scripting: API coverage gate")
	{
		// 13-Testing.md section 13.6.1's gate over a hand-built registry: what was
		// called leaves the uncovered set and what was not stays in it, and a callback is
		// never in it because the engine calls those and a game never does.
		ScriptApiRegistry registry;
		const std::uint32_t raycast = registry.Register(Describe("Physics", "Raycast", ScriptApiKind::Function));
		const std::uint32_t addForce = registry.Register(Describe("RigidBody", "AddForce", ScriptApiKind::Method));
		registry.Register(Describe("ScriptBase", "Awake", ScriptApiKind::Callback));
		registry.SetCoverageEnabled(true);
		registry.Hit(raycast);

		bool raycastReported = false;
		bool addForceReported = false;
		bool awakeReported = false;
		for (const ScriptApiEntry* entry : registry.GetUncovered())
		{
			if (entry->Name == "Raycast") raycastReported = true;
			if (entry->Name == "AddForce") addForceReported = true;
			if (entry->Name == "Awake") awakeReported = true;
		}
		CHECK_FALSE_MESSAGE(raycastReported, "an entry that was called is reported as uncovered");
		CHECK_MESSAGE(addForceReported, "an entry nothing called is not reported");
		CHECK_FALSE_MESSAGE(awakeReported, "a callback is reported as uncovered");
		CHECK_MESSAGE(registry.GetEntries()[addForce].CallCount == 0, "an entry nothing called was counted");

		// Counting off means nothing is counted, so everything stays uncovered: the gate
		// only means something while `--coverage` is on.
		registry.ResetCounts();
		registry.SetCoverageEnabled(false);
		CHECK_MESSAGE(registry.GetUncovered().size() == 2, "a registry with counting off reports something other than its two calls");
	}
}
