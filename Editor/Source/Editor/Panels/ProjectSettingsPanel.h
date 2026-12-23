// The project settings panel, docs/design/10-Editor.md section 10.3.7.
//
// Every edit is one SetProjectSettingsCommand, which writes the `.bsproj` and can be
// undone, so the panel keeps no settings of its own: the project file is the state,
// and the widgets read it every frame.

#pragma once

#include "../Project/Project.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "EditorPanel.h"

#include <string>
#include <vector>

namespace Basalt::Editor
{
	class ProjectSettingsPanel final : public EditorPanel
	{
	public:
		[[nodiscard]] const char* GetName() const override { return "Project Settings"; }

		// Section 10.3: it starts closed, like the other panels the workspace does
		// not need on first sight.
		[[nodiscard]] bool IsOpenByDefault() const override { return false; }

		void OnImGuiRender(EditorContext& context) override;

	private:
		// Pushes `changes` as one command when it differs from the project's current
		// settings document. A failure is logged where it happens, so the caller has
		// nothing to do with the result.
		bool Commit(EditorContext& context, const Basalt::Json::Document& changes) const;

		// An integer field committed at `path`, skipped when the document already
		// holds the value so dragging past it pushes one command and not forty.
		void CommitInt(EditorContext& context, const ProjectFile& file, const char* path, int value) const;
		void CommitInt64(EditorContext& context, const ProjectFile& file, const char* path, int64_t value) const;
		void CommitFloat(EditorContext& context, const ProjectFile& file, const char* path, float value) const;

		// Section 10.3.7's Input section: the project's input actions and their bindings.
		// Every row writes the whole `Settings.Input.Actions` array back through Commit,
		// which validates it with the decoder of 03-CoreSystems.md section 3.6.4 and logs
		// a refusal, so a name or a binding the engine cannot read never reaches the file.
		void DrawInputSection(EditorContext& context, const ProjectFile& file);

		// The text field `label` at `path`, committed when the user presses Enter or
		// leaves the field. `buffer` is the field's storage and `capacity` its size.
		void DrawTextField(EditorContext& context, const char* label, const char* path, char* buffer, size_t capacity) const;

		// Section 10.2.2's Export table: the signing command the exporter runs after the
		// package is laid out (section 12.2 step 9). The buffer is a field's worth wider
		// than the limit the project file enforces, so no project that opened can have
		// its command truncated by an edit here.
		void DrawExportSection(EditorContext& context);

		// The text fields of the sections. They outlive a frame because the
		// widgets are ImGui's, and the panel outlives the project they described.
		char m_Company[128] = {};
		char m_GameVersion[64] = {};
		char m_BundleIdentifier[128] = {};
		char m_SigningCommand[Basalt::Editor::MaxSigningCommandBytes + 1] = {};
		char m_WindowTitle[160] = {};
		char m_NewLayer[64] = {};
		char m_NewAction[64] = {};
		// The name field of the action whose node is open: one buffer, seeded when a node
		// opens, because only one action is renamed at a time.
		char m_ActionName[64] = {};
		size_t m_OpenAction = static_cast<size_t>(-1);

		// Whether a field was seeded from the project since the user last typed in
		// it, so opening a different project does not show the previous one's text.
		std::string m_SeededProject;
	};
} // namespace Basalt::Editor
