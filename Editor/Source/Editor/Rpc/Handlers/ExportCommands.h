#pragma once

// The `export` RPC commands, section 11.4.20 of 11-AgentControl.md.
//
// `export.validate` runs section 12.2.1's rules and answers with the messages; it is
// frame-spanning because the load test of E008 starts a scene and steps it, and a
// project with several build scenes should not freeze a frame per scene.
// `export.build` and the rest of the pipeline of section 12.2 arrive with M15.2.

#include "Editor/Rpc/CommandRegistry.h"

namespace Basalt::Editor
{
	class EditorLayer;

	// Registers the `export` commands. Call once, at start-up, before the server starts.
	void RegisterExportCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
