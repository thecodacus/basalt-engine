#include "EditorPreferencesPanel.h"

#include "../EditorContext.h"
#include "../EditorLayer.h"
#include "../EditorSettings.h"
#include "../ImGui/ImGuiLayer.h"
#include "../Project/Project.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.7.1's names, so the View menu and this panel agree on them.
		constexpr std::string_view GizmoModeNames[] = { "None", "Translate", "Rotate", "Scale" };
	} // namespace

	void EditorPreferencesPanel::Apply(EditorContext& context) const
	{
		EditorSettings& settings = context.GetSettings();
		settings.Clamp();

		if (Layer != nullptr)
		{
			if (ImGuiLayer* imguiLayer = Layer->GetImGuiLayer()) imguiLayer->SetFontSize(settings.FontSize);
		}

		Project* project = context.GetActiveProject();
		if (project == nullptr) return;

		const Result<void> saved = SaveEditorSettings(project->GetDirectory(), settings);
		if (saved.IsError()) BS_CORE_WARN_TAG("Editor", "preferences: {}", saved.GetError().Message);
	}

	void EditorPreferencesPanel::OnImGuiRender(EditorContext& context)
	{
		ImGui::Begin(GetName());

		const Project* project = context.GetActiveProject();
		if (project == nullptr)
		{
			ImGui::TextDisabled("No project is open; the preferences are the defaults.");
			ImGui::End();
			return;
		}

		EditorSettings& settings = context.GetSettings();

		// Seeded once per project, so opening another one does not show the previous
		// machine's text in a field the user has not touched.
		const std::string projectPath = FileSystem::ToUtf8(project->GetDirectory());
		if (m_SeededProject != projectPath)
		{
			m_SeededProject = projectPath;
			std::snprintf(m_ScriptEditor, sizeof(m_ScriptEditor), "%s", settings.ExternalScriptEditor.c_str());
			m_AutosaveSeconds = settings.AutosaveIntervalSeconds;
		}

		if (ImGui::CollapsingHeader("Interface", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragInt("Font size", &settings.FontSize, 1.0F, 10, 24)) Apply(context);
			ImGui::SameLine();
			ImGui::TextDisabled("(applies at the next frame)");

			if (ImGui::Checkbox("Show grid", &settings.ShowGrid)) Apply(context);
			if (ImGui::Checkbox("Show icons", &settings.ShowIcons)) Apply(context);
			// NOTE (M9): nothing draws the colliders yet -- 6.12.4's collider draw
			// needs the debug renderer of 6.6.8. The toggle is stored either way.
			ImGui::BeginDisabled();
			ImGui::Checkbox("Show colliders", &settings.ShowColliders);
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::TextDisabled("(needs the debug renderer)");

			if (ImGui::Checkbox("Clear the console on play", &settings.ClearConsoleOnPlay)) Apply(context);
		}

		if (ImGui::CollapsingHeader("Gizmo"))
		{
			int mode = static_cast<int>(settings.Gizmo.Mode);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::BeginCombo("Mode", std::string(GizmoModeNames[std::clamp(mode, 0, 3)]).c_str()))
			{
				for (int index = 0; index < 4; ++index)
				{
					const bool selected = index == mode;
					if (ImGui::Selectable(std::string(GizmoModeNames[index]).c_str(), selected))
					{
						settings.Gizmo.Mode = static_cast<GizmoMode>(index);
						Apply(context);
					}
					if (selected) ImGui::SetItemDefaultFocus();
				}
				ImGui::EndCombo();
			}

			if (ImGui::Checkbox("Local space", &settings.Gizmo.LocalSpace)) Apply(context);
			if (ImGui::Checkbox("Snap", &settings.Gizmo.SnapEnabled)) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Translate snap", &settings.Gizmo.TranslateSnap, 0.01F, 0.01F, 100.0F, "%.3f m")) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Rotate snap", &settings.Gizmo.RotateSnap, 0.5F, 0.5F, 90.0F, "%.1f deg")) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Scale snap", &settings.Gizmo.ScaleSnap, 0.01F, 0.01F, 10.0F, "%.3f")) Apply(context);
		}

		if (ImGui::CollapsingHeader("Camera"))
		{
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Fly speed", &settings.Camera.FlySpeed, 0.1F, 0.1F, 1000.0F)) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Boost multiplier", &settings.Camera.BoostMultiplier, 0.1F, 1.0F, 20.0F)) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Look sensitivity", &settings.Camera.LookSensitivity, 0.005F, 0.001F, 2.0F)) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Orbit sensitivity", &settings.Camera.OrbitSensitivity, 0.005F, 0.001F, 2.0F)) Apply(context);
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragFloat("Field of view", &settings.Camera.FieldOfView, 1.0F, 20.0F, 120.0F)) Apply(context);
		}

		if (ImGui::CollapsingHeader("Autosave and scripts"))
		{
			ImGui::SetNextItemWidth(160.0F);
			if (ImGui::DragInt("Autosave interval (s)", &m_AutosaveSeconds, 1.0F, 0, 3600))
			{
				// Section 10.7.1: 0 disables the autosave, otherwise the range is
				// 30-3600, so a value of 1-29 is lifted to 30 rather than refused.
				settings.AutosaveIntervalSeconds = m_AutosaveSeconds == 0 ? 0 : std::max(30, m_AutosaveSeconds);
				m_AutosaveSeconds = settings.AutosaveIntervalSeconds;
				Apply(context);
			}
			ImGui::SameLine();
			ImGui::TextDisabled("(0 disables it)");

			ImGui::TextUnformatted("External script editor");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::InputText("##ScriptEditor", m_ScriptEditor, sizeof(m_ScriptEditor), ImGuiInputTextFlags_EnterReturnsTrue) ||
				ImGui::IsItemDeactivatedAfterEdit())
			{
				settings.ExternalScriptEditor = m_ScriptEditor;
				Apply(context);
			}
			ImGui::TextDisabled("Use {file} and {line}; empty opens the OS default.");
		}

		ImGui::End();
	}
} // namespace Basalt::Editor
