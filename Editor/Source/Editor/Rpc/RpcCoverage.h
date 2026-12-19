// The process-wide RPC command coverage counters, docs/design/13-Testing.md
// section 13.6.3.
//
// Section 11.10's rule is that every registered command needs one successful
// call and one error-path call in the tests, and the gate that enforces it runs
// after the whole suite. Every test that starts an editor builds its own
// `CommandRegistry`, and that registry is gone by the time the gate runs, so the
// counters live here instead: one process, one set of numbers, every registry
// that ever existed contributing to them.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>
#include <vector>

namespace Basalt::Editor
{
	struct RpcCoverageEntry
	{
		std::string Method;
		uint64_t Success = 0;
		uint64_t Error = 0;
	};

	// A command that cannot succeed yet, because the subsystem it needs is unbuilt:
	// `play.waitUntil` evaluates a Lua chunk, and this build has no Lua VM. Section
	// 13.6.3 asks for one successful call per command, which such a command cannot
	// have, so it is listed here with the milestone that unblocks it instead.
	//
	// The list is not a way to skip work. A test has to pin the command to the answer
	// it gives while deferred -- for `play.waitUntil`, that it answers Unsupported --
	// so that the day the command starts working that test fails and the entry comes
	// off this list with it.
	struct RpcCoverageDeferral
	{
		std::string Method;
		std::string Until;
		std::string Reason;
	};

	struct RpcCoverageSummary
	{
		// Every method some registry registered in this process, sorted.
		std::vector<RpcCoverageEntry> Entries;
		// The methods that never had a successful call or an error-path call, one line
		// per method saying which of the two is missing.
		std::vector<std::string> Incomplete;
		// The deferred ones, sorted by method.
		std::vector<RpcCoverageDeferral> Deferred;
	};

	// Called at start-up by whatever lists a deferred command.
	void DeferRpcCoverage(std::string method, std::string until, std::string reason);

	// Called by `CommandRegistry::Register` for the method it registers: this is
	// what makes the list of commands complete, because a command no test ever
	// called has no counter of its own to be found in.
	void RecordRpcMethod(const std::string& method);

	// Called once per dispatch that answered. A parse error and an unknown method
	// are not the command's fault and are not recorded (section 13.6.3).
	void RecordRpcCall(const std::string& method, bool success);

	[[nodiscard]] RpcCoverageSummary SummarizeRpcCoverage();

	// Section 13.6.3's report: the fields of 13.6.1 with `Format` "RpcCoverage"
	// and `Missing` entries like "prefab.unpack (Error)".
	[[nodiscard]] Json::Document BuildRpcCoverageReport(const RpcCoverageSummary& summary);
} // namespace Basalt::Editor
