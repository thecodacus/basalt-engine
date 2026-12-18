// The editor preferences panel, docs/design/10-Editor.md section 10.3.10.
//
// It edits the copy in EditorContext, which the panels and the viewport read
// every frame, and writes `.basalt/EditorSettings.json` after every change so
// a preference survives the project that holds it (section 10.7.1).

#pragma once

#include "EditorPanel.h"

#include <string>

namespace Basalt::Editor
{
	class EditorPreferencesPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Editor Preferences"; }

		// Section 10.3: closed by default; the View menu opens it.
		[[nodiscard]] bool IsOpenByDefault() const override { return false; }

		void OnImGuiRender(EditorContext& context) override;

	private:
		// Clamps, saves and tells the ImGui layer about the font size. Every widget
		// ends here, so no field can leave the struct outside its range (10.7.1).
		void Apply(EditorContext& context) const;

		char m_ScriptEditor[256] = {};
		int m_AutosaveSeconds = 120;
		// Whether the fields were seeded from the open project this frame.
		std::string m_SeededProject;
	};
} // namespace Basalt::Editor
