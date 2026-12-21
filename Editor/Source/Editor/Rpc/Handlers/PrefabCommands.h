// The `prefab` RPC commands, docs/design/11-AgentControl.md section 11.4.8.

#pragma once

namespace Basalt::Editor
{
	class CommandRegistry;
	class EditorLayer;

	void RegisterPrefabCommands(CommandRegistry& registry, EditorLayer& layer);
} // namespace Basalt::Editor
