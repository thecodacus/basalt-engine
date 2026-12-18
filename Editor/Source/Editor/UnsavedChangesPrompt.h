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

	class UnsavedChangesPrompt
	{
	public:
		// Section 10.6.3's windowed actions. A second request while the prompt is up
		// does not restart it: the scene it names is the one the user is answering about.
		void Request(std::string sceneName)
		{
			if (m_Showing) return;
			m_Showing = true;
			m_SceneName = std::move(sceneName);
			m_Answer = UnsavedAnswer::Pending;
		}

		[[nodiscard]] bool IsShowing() const { return m_Showing; }
		[[nodiscard]] const std::string& SceneName() const { return m_SceneName; }
		[[nodiscard]] UnsavedAnswer Answer() const { return m_Answer; }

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
		UnsavedAnswer m_Answer = UnsavedAnswer::Pending;
	};
} // namespace Basalt::Editor
