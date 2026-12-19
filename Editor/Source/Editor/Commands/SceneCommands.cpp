// The scene commands, Editor/Source/Editor/Commands/SceneCommands.h.

#include "SceneCommands.h"

#include "../EditorContext.h"
#include "CommandUtils.h"

namespace Basalt::Editor
{
	// --- SetSceneSettingsCommand ---

	// Copied rather than moved: SceneSettings is trivially copyable.
	SetSceneSettingsCommand::SetSceneSettingsCommand(SceneSettings settings) : m_Request(settings)
	{
	}

	Result<void> SetSceneSettingsCommand::Execute(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));

		// Section 5.1.2's ranges, checked before anything is written: the engine's own
		// check, so a value this command takes is a value the scene file's loader takes.
		if (Result<void> checked = CheckSceneSettings(m_Request); !checked)
		{
			return checked.GetError();
		}
		if (!m_Captured)
		{
			m_Old = editScene->GetSettings();
			m_Captured = true;
		}

		m_Applied = m_Request;
		editScene->SetSettings(m_Applied);
		return {};
	}

	Result<void> SetSceneSettingsCommand::Undo(EditorContext& context)
	{
		Scene* editScene = nullptr;
		BS_TRY_ASSIGN(editScene, EditScene(context));
		editScene->SetSettings(m_Old);
		return {};
	}

	std::string SetSceneSettingsCommand::GetDescription() const
	{
		if (m_Request.FixedDeltaTime.has_value())
		{
			return "Set scene settings (fixed step " + std::to_string(m_Request.FixedDeltaTime.value()) + "s)";
		}
		return "Set scene settings";
	}
} // namespace Basalt::Editor
