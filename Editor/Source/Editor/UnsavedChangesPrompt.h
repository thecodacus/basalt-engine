// The unsaved-changes prompt of docs/design/10-Editor.md section 10.6.3, as a state
// machine the ImGui code drives.
//
// The rule is small: a windowed editor asked to close, open another scene or close
// the project while the edit scene has unsaved changes asks first, and what the user
// answers decides whether the work is saved, thrown away or kept. Splitting it out of
// the drawing means the rule has a test and the modal is only a picture of it.

#pragma once

#include <string>
#include <utility>

namespace Basalt::Editor
{
	enum class UnsavedAnswer
	{
		// The modal is up and nothing has been decided.
		Pending,
		// Save the scene, then do what was asked.
		Save,
		// Do what was asked and lose the changes.
		DontSave,
		// Do nothing at all.
		Cancel,
	};

	// What the user was asked about doing. Section 10.6.3 lists the windowed actions
	// that would throw away unsaved changes; the chrome runs the one this names after a
	// Save or a Don't Save and drops it on Cancel, so the rule lives here rather than in
	// whichever menu happened to raise the prompt.
	enum class UnsavedAction
	{
		Quit,
		OpenScene,
		NewScene,
		CloseProject,
	};

	class UnsavedChangesPrompt
	{
	public:
		// Section 10.6.3's windowed actions. A second request while the prompt is up
		// does not restart it: the scene it names is the one the user is answering about.
		void Request(std::string sceneName, UnsavedAction action = UnsavedAction::Quit)
		{
			if (m_Showing) return;
			m_Showing = true;
			m_SceneName = std::move(sceneName);
			m_Action = action;
			m_Answer = UnsavedAnswer::Pending;
		}

		[[nodiscard]] bool IsShowing() const { return m_Showing; }
		[[nodiscard]] const std::string& SceneName() const { return m_SceneName; }
		[[nodiscard]] UnsavedAnswer Answer() const { return m_Answer; }
		[[nodiscard]] UnsavedAction Action() const { return m_Action; }

		// What a button does. Answering is what ends the prompt, so the caller reads
		// `Answer` on the frame it clicked and the prompt is gone on the next one.
		void AnswerWith(UnsavedAnswer answer)
		{
			m_Answer = answer;
			m_Showing = false;
			m_SceneName.clear();
		}

		// Escape and the window's own close button: the same as Cancel.
		void Dismiss() { AnswerWith(UnsavedAnswer::Cancel); }

	private:
		bool m_Showing = false;
		std::string m_SceneName;
		UnsavedAction m_Action = UnsavedAction::Quit;
		UnsavedAnswer m_Answer = UnsavedAnswer::Pending;
	};
} // namespace Basalt::Editor
