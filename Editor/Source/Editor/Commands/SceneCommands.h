// The scene commands of docs/design/10-Editor.md section 10.4.2 that act on the
// scene rather than on an entity: SetSceneSettingsCommand.
//
// Like the rest of section 10.4.2's commands it validates in Execute and changes
// nothing when the input is invalid, and every value Undo needs is captured at the
// first Execute so a redo recreates exactly what the first one did (section 10.4.1
// rule 7).

#pragma once

#include "../EditorContext.h"
#include "Basalt/Scene/Scene.h"
#include "EditorCommand.h"

#include <string>

namespace Basalt::Editor
{
	// Writes the scene's section 5.1.2 settings: gravity, ambient colour and the fixed
	// step. A `FixedDeltaTime` with no value clears the override and puts the project's
	// rate back.
	//
	// The ranges are §5.1.2's, the same ones the `.scene` loader checks, because the
	// inspector, the RPC of 11-AgentControl.md section 11.4.4 and a Lua script all reach
	// this command and only one of them has to know what a legal gravity is.
	class SetSceneSettingsCommand : public EditorCommand
	{
	public:
		explicit SetSceneSettingsCommand(SceneSettings settings);

		[[nodiscard]] Result<void> Execute(EditorContext& context) override;
		[[nodiscard]] Result<void> Undo(EditorContext& context) override;
		[[nodiscard]] std::string GetDescription() const override;

		// The values the command wrote, captured on a successful Execute. The RPC
		// reports these rather than the request, so a value that was refused is
		// visible somewhere instead of quietly not happening.
		[[nodiscard]] const SceneSettings& GetApplied() const { return m_Applied; }

	private:
		SceneSettings m_Request;
		SceneSettings m_Applied;
		SceneSettings m_Old;
		bool m_Captured = false;
	};
} // namespace Basalt::Editor
