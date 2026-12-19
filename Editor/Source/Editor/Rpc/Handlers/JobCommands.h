#pragma once

// The `job` RPC namespace, section 11.4.21 of 11-AgentControl.md: what a
// job-returning command started, and how an agent waits for it.
//
// A command flagged J answers `{"JobID": "<uuid>"}` at once and the work happens
// here. `job.wait` is flagged F because it spans frames: it registers a
// continuation the dispatcher calls once per frame until the job finishes, so
// the HTTP connection stays open for as long as the job takes rather than
// occupying a main-thread frame while it does.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	// Registers `job.status`, `job.wait`, `job.cancel` and `job.list`. Call once, at
	// start-up, before the server starts. None of them needs the layer.
	void RegisterJobCommands(CommandRegistry& registry);
} // namespace Basalt::Editor
