#include "ProjectSettingsPanel.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../Commands/CommandUtils.h"
#include "../Commands/ProjectCommands.h"
#include "../EditorContext.h"
#include "../ImGui/EditorTooltips.h"
#include "../Project/Project.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Events/InputEvents.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// The scene assets of the project, by path, for the two combos. Ordered by
		// handle because that is the order the registry keeps them in.
		std::vector<std::pair<AssetHandle, std::string>> CollectScenes(EditorAssetManager* assets)
		{
			std::vector<std::pair<AssetHandle, std::string>> scenes;
			if (assets == nullptr) return scenes;
			for (const auto& [handle, entry] : assets->GetAllMetadata())
			{
				if (entry.Type == AssetType::Scene) scenes.emplace_back(handle, entry.Path);
			}
			return scenes;
		}

		// The path a handle names, or an empty string when the asset is not in the
		// project -- which is how a deleted scene file shows up here.
		std::string PathOf(const std::vector<std::pair<AssetHandle, std::string>>& scenes, AssetHandle handle)
		{
			for (const auto& [candidate, path] : scenes)
			{
				if (candidate == handle) return path;
			}
			return {};
		}

		// A handle as the index its combo needs, or -1 when it is not in the list.
		int IndexOf(const std::vector<std::pair<AssetHandle, std::string>>& scenes, AssetHandle handle)
		{
			for (size_t index = 0; index < scenes.size(); ++index)
			{
				if (scenes[index].first == handle) return static_cast<int>(index);
			}
			return -1;
		}

		std::string HandleText(AssetHandle handle)
		{
			return handle == AssetHandle(0) ? std::string{} : AssetHandleToString(handle);
		}

		// Where a row's remove button goes: at the right edge of the window's content.
		float RemoveButtonX()
		{
			return ImGui::GetWindowPos().x + ImGui::GetContentRegionAvail().x - 20.0F;
		}
	} // namespace

	namespace
	{
		// An integer field of section 10.2.2, with the default the document gets
		// when it does not carry one yet.
		int GetIntOr(const Basalt::Json::Document& document, const char* key, int fallback)
		{
			const Basalt::Json::Document value = Basalt::Editor::GetJsonPath(document, key);
			return value.is_number_integer() ? value.get<int>() : fallback;
		}

		// The same read for a key whose range is wider than an int -- `Settings.Test.Seed`
		// runs to 2^53, and narrowing it here would show the project a seed it does not hold.
		int64_t GetInt64Or(const Basalt::Json::Document& document, const char* key, int64_t fallback)
		{
			const Basalt::Json::Document value = Basalt::Editor::GetJsonPath(document, key);
			return value.is_number_integer() ? value.get<int64_t>() : fallback;
		}
	} // namespace

	bool ProjectSettingsPanel::Commit(EditorContext& context, const Basalt::Json::Document& changes) const
	{
		Project* project = context.GetActiveProject();
		if (project == nullptr) return false;

		const Basalt::Json::Document before = MakeSettingsDocument(project->GetFile());
		if (before == changes) return false; // nothing changed: no undo entry

		const Result<uint64_t> pushed = PushCommand(context, CreateScope<SetProjectSettingsCommand>(before, changes), CommandSource::UI);
		if (pushed.IsError())
		{
			BS_CORE_WARN_TAG("Editor", "project settings: {}", pushed.GetError().Message);
			return false;
		}
		return true;
	}

	void ProjectSettingsPanel::CommitInt(EditorContext& context, const ProjectFile& file, const char* path, int value) const
	{
		Basalt::Json::Document changes = MakeSettingsDocument(file);
		const Basalt::Json::Document current = GetJsonPath(changes, path);
		if (current.is_number_integer() && current.get<int>() == value) return;

		WithJsonPath(changes, path, Basalt::Json::Document(value));
		Commit(context, changes);
	}

	void ProjectSettingsPanel::CommitInt64(EditorContext& context, const ProjectFile& file, const char* path, int64_t value) const
	{
		Basalt::Json::Document changes = MakeSettingsDocument(file);
		const Basalt::Json::Document current = GetJsonPath(changes, path);
		if (current.is_number_integer() && current.get<int64_t>() == value) return;

		WithJsonPath(changes, path, Basalt::Json::Document(value));
		Commit(context, changes);
	}

	void ProjectSettingsPanel::CommitFloat(EditorContext& context, const ProjectFile& file, const char* path, float value) const
	{
		Basalt::Json::Document changes = MakeSettingsDocument(file);
		const Basalt::Json::Document current = GetJsonPath(changes, path);
		// Compared with a tolerance: the document holds what the last drag wrote, and a
		// float read back through JSON is not always bit-identical to the one written.
		if (current.is_number() && std::abs(static_cast<float>(current.get<double>()) - value) < 0.0001F) return;

		WithJsonPath(changes, path, Basalt::Json::Document(static_cast<double>(value)));
		Commit(context, changes);
	}

	void ProjectSettingsPanel::DrawTextField(
		EditorContext& context, const char* label, const char* path, char* buffer, size_t capacity) const
	{
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool committed = ImGui::InputText(label, buffer, capacity, ImGuiInputTextFlags_EnterReturnsTrue);
		if (!committed && !ImGui::IsItemDeactivatedAfterEdit()) return;

		Project* project = context.GetActiveProject();
		if (project == nullptr) return;

		Basalt::Json::Document changes = MakeSettingsDocument(project->GetFile());
		const std::string text(buffer);
		const Basalt::Json::Document current = GetJsonPath(changes, path);
		if (current.is_string() && current.get<std::string>() == text) return;

		WithJsonPath(changes, path, Basalt::Json::Document(text));
		Commit(context, changes);
	}

	void ProjectSettingsPanel::DrawExportSection(EditorContext& context)
	{
		// The section's only field, and the one thing a user can set that play mode
		// never reads: the exporter runs it after the package is laid out, so the
		// command belongs to the build rather than to the editor.
		ImGui::TextUnformatted("Signing command");
		DrawTextField(context, "##SigningCommand", "Settings.Export.SigningCommand", m_SigningCommand, sizeof(m_SigningCommand));
		ImGui::TextDisabled("Empty is no signing step.");
		ImGui::TextDisabled("The package path is the last argument.");
	}

	void ProjectSettingsPanel::ArmListen(size_t actionIndex, size_t bindingIndex)
	{
		m_Listening = ListeningRow{ actionIndex, bindingIndex };
	}

	void ProjectSettingsPanel::CommitListen(EditorContext& context, const std::string_view value)
	{
		Project* project = context.GetActiveProject();
		if (project == nullptr)
		{
			m_Listening.reset();
			return;
		}
		const ProjectFile& file = project->GetFile();
		Basalt::Json::Document actions = ReadActionsArray(GetJsonPath(MakeSettingsDocument(file), "Settings.Input"));
		const size_t actionIndex = m_Listening->Action;
		const size_t bindingIndex = m_Listening->Binding;
		if (actionIndex < ActionCount(actions) && bindingIndex < BindingCountAt(actions, actionIndex))
		{
			WithBindingValue(actions, actionIndex, bindingIndex, value);
			Basalt::Json::Document changes = MakeSettingsDocument(file);
			WithJsonPath(changes, "Settings.Input.Actions", actions);
			Commit(context, changes);
		}
		m_Listening.reset();
	}

	void ProjectSettingsPanel::OnEvent(EditorContext& context, Event& event)
	{
		if (!m_Listening.has_value()) return;
		Project* project = context.GetActiveProject();
		if (project == nullptr)
		{
			m_Listening.reset();
			return;
		}
		const ProjectFile& file = project->GetFile();
		const Basalt::Json::Document actions = ReadActionsArray(GetJsonPath(MakeSettingsDocument(file), "Settings.Input"));
		const size_t actionIndex = m_Listening->Action;
		const size_t bindingIndex = m_Listening->Binding;
		if (actionIndex >= ActionCount(actions) || bindingIndex >= BindingCountAt(actions, actionIndex))
		{
			// The row the press belongs to is gone, so nothing is listening any more.
			m_Listening.reset();
			return;
		}
		const std::string type = BindingTypeAt(actions, actionIndex, bindingIndex);

		if (event.GetEventType() == EventType::KeyPressed)
		{
			const auto& pressed = static_cast<const KeyPressedEvent&>(event);
			if (pressed.GetKey() == KeyCode::Escape)
			{
				// Escape is how a capture is given up without binding anything.
				m_Listening.reset();
				event.Handled = true;
				return;
			}
			// A key a mouse row would have to write is left alone: the user may press one
			// by accident, and swallowing it would take a shortcut with it. A held key
			// arrives as a press and then repeats, and one capture is one press.
			if (type != "Key" || pressed.GetIsRepeat()) return;
			CommitListen(context, KeyCodeToString(pressed.GetKey()));
			event.Handled = true;
			return;
		}

		if (event.GetEventType() == EventType::MouseButtonPressed && type == "MouseButton")
		{
			const auto& clicked = static_cast<const MouseButtonPressedEvent&>(event);
			CommitListen(context, MouseButtonToString(clicked.GetButton()));
			event.Handled = true;
		}
	}

	void ProjectSettingsPanel::DrawRenderingSection(EditorContext& context, const ProjectFile& file)
	{
		// 10-Editor.md section 10.2.2's `Settings.Rendering`, which the exporter copies
		// verbatim into `game.json` (12-Export.md section 12.4) and which the viewport
		// applies to its renderer and to the window every frame, so a change here is what
		// the next frame draws and what a build runs with.
		// The label sits above the control and the control takes the panel's whole width,
		// the way this panel's other fields are drawn: a legacy combo puts its label to the
		// right of its frame, which at a narrow panel leaves the value under the arrow.
		ImGui::Text("Quality");
		const std::string quality = ReadSettingsString(file, { "Rendering", "Quality" });
		const std::span<const std::string_view> presets = Basalt::Reflection::EnumTraits<FrameQuality>::Names;
		ImGui::SetNextItemWidth(-FLT_MIN);
		if (ImGui::BeginCombo("##RenderingQuality", quality.empty() ? "Medium" : quality.c_str()))
		{
			for (const std::string_view preset : presets)
			{
				const bool selected = quality == preset || (quality.empty() && preset == "Medium");
				if (ImGui::Selectable(std::string(preset).c_str(), selected))
				{
					Basalt::Json::Document changes = MakeSettingsDocument(file);
					WithJsonPath(changes, "Settings.Rendering.Quality", Basalt::Json::Document(std::string(preset)));
					Commit(context, changes);
				}
				if (selected) ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		// Wrapped rather than clipped: this panel is docked narrow by default and a hint
		// the user cannot read is not a hint.
		ImGui::TextWrapped("The preset the viewport draws with and the exported game starts at.");

		const Basalt::Json::Document rendering = GetJsonPath(MakeSettingsDocument(file), "Settings.Rendering");
		const Basalt::Json::Document vsync = GetJsonPath(rendering, "VSync");
		bool enabled = vsync.is_boolean() ? vsync.get<bool>() : true;
		if (ImGui::Checkbox("VSync", &enabled))
		{
			Basalt::Json::Document changes = MakeSettingsDocument(file);
			WithJsonPath(changes, "Settings.Rendering.VSync", Basalt::Json::Document(enabled));
			Commit(context, changes);
		}
		ImGui::TextWrapped("The window waits for the display; the swapchain is rebuilt to match.");

		// Section 10.2.2 lists four keys. `RenderScale` and `MaxShadowedPointLights` have
		// no renderer behind them yet (06-Renderer.md section 6.13.5's NOTEs), so they are
		// named rather than drawn: a field that changes nothing on screen is worse than no
		// field, and this line says why it is not there.
		ImGui::Separator();
		ImGui::TextWrapped("Render scale and the shadowed point-light cap are not applied by the renderer yet.");
	}

	void ProjectSettingsPanel::DrawInputSection(EditorContext& context, const ProjectFile& file)
	{
		// The project's own document, which is the one that carries the `Settings` key.
		Basalt::Json::Document actions = ReadActionsArray(GetJsonPath(MakeSettingsDocument(file), "Settings.Input"));
		const size_t actionCount = ActionCount(actions);

		// Writes the array back as one settings change. The command validates the section
		// with the decoder of 03 section 3.6.4 and logs a refusal, and the next frame draws
		// the project's own array again, so a name or a binding it will not read simply
		// does not stick.
		auto commitActions = [&](Basalt::Json::Document& edited)
		{
			Basalt::Json::Document changes = MakeSettingsDocument(file);
			WithJsonPath(changes, "Settings.Input.Actions", edited);
			Commit(context, changes);
		};

		for (size_t index = 0; index < actionCount; ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			const std::string name = ActionNameAt(actions, index);
			const size_t bindingCount = BindingCountAt(actions, index);
			const bool open = ImGui::TreeNodeEx("##action", ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_SpanAvailWidth,
				"%s   %zu binding%s", name.empty() ? "(unnamed)" : name.c_str(), bindingCount, bindingCount == 1 ? "" : "s");

			if (open)
			{
				// The name field is seeded when the node opens: one action is renamed at a
				// time, and reopening shows what the file holds rather than the last edit.
				if (m_OpenAction != index)
				{
					m_OpenAction = index;
					std::snprintf(m_ActionName, sizeof(m_ActionName), "%s", name.c_str());
				}

				ImGui::SetNextItemWidth(220.0F);
				ImGui::InputText("Name", m_ActionName, sizeof(m_ActionName), ImGuiInputTextFlags_EnterReturnsTrue);
				if (ImGui::IsItemDeactivatedAfterEdit() && std::string(m_ActionName) != name)
				{
					WithActionName(actions, index, m_ActionName);
					commitActions(actions);
				}

				ImGui::SameLine(RemoveButtonX());
				if (ImGui::SmallButton("x"))
				{
					RemoveAction(actions, index);
					m_OpenAction = static_cast<size_t>(-1);
					commitActions(actions);
					ImGui::PopID();
					ImGui::TreePop();
					continue;
				}

				for (size_t binding = 0; binding < bindingCount; ++binding)
				{
					ImGui::PushID(static_cast<int>(binding));
					ImGui::Indent();

					const std::string type = BindingTypeAt(actions, index, binding);
					// Section 10.3.7's Listen: a Key and a MouseButton row can capture the
					// next press instead of the user finding the name in a combo of a hundred.
					// The gamepad rows have no press to capture here, so they offer no button.
					const bool capturable = type == "Key" || type == "MouseButton";
					const bool armed = m_Listening.has_value() && m_Listening->Action == index && m_Listening->Binding == binding;

					// The row's budget, measured before anything is drawn: the remove button
					// keeps its own column so the x's line up, and what is left of the row is
					// split between the type combo, the value and whatever the type adds -- a
					// Listen button, or an axis threshold. The window is as wide as the user
					// left it, so the combos take what remains instead of a control being
					// pushed past the right edge, where not one pixel of it is visible.
					const float rowStart = ImGui::GetCursorScreenPos().x;
					const float budget = std::max(80.0F, RemoveButtonX() - rowStart - 24.0F);
					const float listenWidth = capturable ? 50.0F : 0.0F;
					const float thresholdWidth = type == "GamepadAxis" ? std::min(150.0F, budget * 0.3F) : 0.0F;
					const float comboSpace = std::max(80.0F, budget - listenWidth - thresholdWidth);
					const float typeWidth = std::min(140.0F, comboSpace * 0.55F);
					const float valueWidth = comboSpace - typeWidth;

					int typeIndex = 0;
					for (size_t candidate = 0; candidate < AllBindingTypes().size(); ++candidate)
					{
						if (AllBindingTypes()[candidate] == type) typeIndex = static_cast<int>(candidate);
					}
					ImGui::SetNextItemWidth(typeWidth);
					if (ImGui::BeginCombo("##type", AllBindingTypes()[static_cast<size_t>(typeIndex)].data()))
					{
						for (size_t candidate = 0; candidate < AllBindingTypes().size(); ++candidate)
						{
							const bool selected = static_cast<int>(candidate) == typeIndex;
							if (ImGui::Selectable(AllBindingTypes()[candidate].data(), selected)) typeIndex = static_cast<int>(candidate);
							if (selected) ImGui::SetItemDefaultFocus();
						}
						ImGui::EndCombo();
					}
					if (ImGui::IsItemDeactivatedAfterEdit())
					{
						const std::string chosen = AllBindingTypes()[static_cast<size_t>(typeIndex)].data();
						if (chosen != type)
						{
							WithBindingType(actions, index, binding, chosen);
							commitActions(actions);
						}
					}

					// The value combo lists the names the engine's own conversions know, so
					// a binding the panel can write is one 03 section 3.6.4's decoder reads.
					const std::span<const std::string_view> values = type == "MouseButton" ? AllMouseButtonNames()
						: type == "GamepadButton"                                          ? AllGamepadButtonNames()
						: type == "GamepadAxis"                                            ? AllGamepadAxisNames()
																						   : AllKeyCodeNames();
					const std::string value = BindingValueAt(actions, index, binding);
					int valueIndex = 0;
					for (size_t candidate = 0; candidate < values.size(); ++candidate)
					{
						if (values[candidate] == value) valueIndex = static_cast<int>(candidate);
					}
					ImGui::SameLine();
					ImGui::SetNextItemWidth(valueWidth);
					if (ImGui::BeginCombo("##value", valueIndex < 0 ? "" : values[static_cast<size_t>(valueIndex)].data()))
					{
						for (size_t candidate = 0; candidate < values.size(); ++candidate)
						{
							const bool selected = static_cast<int>(candidate) == valueIndex;
							if (ImGui::Selectable(values[candidate].data(), selected)) valueIndex = static_cast<int>(candidate);
							if (selected) ImGui::SetItemDefaultFocus();
						}
						ImGui::EndCombo();
					}
					if (ImGui::IsItemDeactivatedAfterEdit() && valueIndex >= 0 &&
						std::string(values[static_cast<size_t>(valueIndex)].data()) != value)
					{
						WithBindingValue(actions, index, binding, values[static_cast<size_t>(valueIndex)].data());
						commitActions(actions);
					}

					if (capturable)
					{
						ImGui::SameLine();
						// The armed button is the way to give up on a capture without
						// pressing anything the project would then bind. A button sizes
						// to its label, so the row's budget only reserves the room.
						if (ImGui::SmallButton(armed ? "Stop" : "Listen"))
						{
							if (armed)
								m_Listening.reset();
							else
								ArmListen(index, binding);
						}
					}

					if (type == "GamepadAxis")
					{
						// Section 3.6.4: |Threshold| in 0.05 to 1, positive active above the
						// axis value and negative active below it.
						float threshold = BindingThresholdAt(actions, index, binding);
						ImGui::SameLine();
						ImGui::SetNextItemWidth(thresholdWidth);
						if (ImGui::DragFloat("##threshold", &threshold, 0.01F, -1.0F, 1.0F, "%.2f"))
						{
							WithBindingThreshold(actions, index, binding, threshold);
							commitActions(actions);
						}
					}

					ImGui::SameLine(RemoveButtonX());
					if (ImGui::SmallButton("x"))
					{
						RemoveBinding(actions, index, binding);
						commitActions(actions);
						ImGui::PopID();
						ImGui::Unindent();
						// Every row after this one shifted up, and the array the project
						// now holds is drawn on the next frame.
						break;
					}

					ImGui::Unindent();
					ImGui::PopID();
				}

				if (bindingCount < 16)
				{
					ImGui::SameLine();
					if (ImGui::Button("Add Binding"))
					{
						AddBinding(actions, index);
						commitActions(actions);
					}
				}
				else
				{
					// The limit is the schema's, and a button that quietly refuses to be
					// pressed is a button nobody can report on (20-EditorUX.md 20.6.2).
					ImGui::BeginDisabled();
					ImGui::Button("Add Binding");
					if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					{
						EditorTooltips::Open(EditorTooltip{ "Add Binding", {}, "An action holds at most 16 bindings." });
					}
					ImGui::EndDisabled();
				}

				ImGui::TreePop();
			}
			else if (m_OpenAction == index)
			{
				m_OpenAction = static_cast<size_t>(-1);
			}

			ImGui::PopID();
		}

		ImGui::SetNextItemWidth(220.0F);
		ImGui::InputText("##NewActionName", m_NewAction, sizeof(m_NewAction), ImGuiInputTextFlags_EnterReturnsTrue);
		ImGui::SameLine();
		if ((ImGui::Button("Add Action") || ImGui::IsItemDeactivatedAfterEdit()) && m_NewAction[0] != '\0')
		{
			AddAction(actions);
			WithActionName(actions, ActionCount(actions) - 1, m_NewAction);
			commitActions(actions);
			m_NewAction[0] = '\0';
		}
	}

	void ProjectSettingsPanel::OnImGuiRender(EditorContext& context)
	{
		// Wide enough for section 10.3.7's binding rows -- two combos, a Listen button and
		// the remove button on one line -- the first time the window is opened. After that
		// the user's own width is kept, and the row's budget follows whatever it is.
		ImGui::SetNextWindowSize(ImVec2(460.0F, 0.0F), ImGuiCond_FirstUseEver);
		ImGui::Begin(GetName());
		Project* project = context.GetActiveProject();
		if (project == nullptr)
		{
			ImGui::TextDisabled("No project is open.");
			ImGui::End();
			return;
		}

		const ProjectFile& file = project->GetFile();

		// Every read in this panel goes through this document. It is the project file
		// without the four identity fields, so the paths below carry the `Settings` key --
		// `GetJsonPath(settings, "Settings.Window.Title")` looks for a Settings inside
		// Settings and finds nothing, which is how a section came to draw the section's
		// defaults rather than the project's own values.
		const Basalt::Json::Document settings = MakeSettingsDocument(file);

		// Every text field is seeded once per project, so opening another one does not
		// show the text of the one before it. This happens before any section is drawn
		// rather than inside the Project header: the Window and Export fields are drawn
		// by other headers, and a collapsed Project header would leave them showing the
		// previous project.
		const std::string projectPath = FileSystem::ToUtf8(project->GetFilePath());
		if (m_SeededProject != projectPath)
		{
			m_SeededProject = projectPath;
			const auto fill = [](char* buffer, size_t capacity, const std::string& text)
			{ std::snprintf(buffer, capacity, "%s", text.c_str()); };
			fill(m_Company, sizeof(m_Company), file.Company);
			fill(m_GameVersion, sizeof(m_GameVersion), file.GameVersion);
			fill(m_BundleIdentifier, sizeof(m_BundleIdentifier), file.BundleIdentifier);
			fill(m_WindowTitle, sizeof(m_WindowTitle),
				GetJsonPath(settings, "Settings.Window.Title").is_string()
					? GetJsonPath(settings, "Settings.Window.Title").get<std::string>()
					: file.Name);
			fill(m_SigningCommand, sizeof(m_SigningCommand), ReadSettingsString(file, { "Export", "SigningCommand" }));
		}

		// --- the project's own fields (section 10.2.2's top level) ---
		if (ImGui::CollapsingHeader("Project", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::TextUnformatted("Company");
			DrawTextField(context, "##Company", "Company", m_Company, sizeof(m_Company));
			ImGui::TextUnformatted("Game version");
			DrawTextField(context, "##GameVersion", "GameVersion", m_GameVersion, sizeof(m_GameVersion));
			ImGui::TextUnformatted("Bundle identifier");
			DrawTextField(context, "##Bundle", "BundleIdentifier", m_BundleIdentifier, sizeof(m_BundleIdentifier));
			ImGui::TextDisabled("Empty is derived at export as com.<company>.<name>.");

			// --- StartupScene, as a combo over the project's scenes ---
			const std::vector<std::pair<AssetHandle, std::string>> scenes = CollectScenes(context.GetAssetManager());
			std::vector<const char*> names;
			names.reserve(scenes.size());
			for (const auto& [handle, path] : scenes)
				names.push_back(path.c_str());

			int startupIndex = IndexOf(scenes, file.StartupScene);
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::BeginCombo("##StartupScene", startupIndex >= 0 ? names[static_cast<size_t>(startupIndex)] : "(none)"))
			{
				for (int index = 0; index < static_cast<int>(names.size()); ++index)
				{
					const bool selected = index == startupIndex;
					if (ImGui::Selectable(names[static_cast<size_t>(index)], selected))
					{
						Basalt::Json::Document changes = MakeSettingsDocument(file);
						WithJsonPath(
							changes, "StartupScene", Basalt::Json::Document(AssetHandleToString(scenes[static_cast<size_t>(index)].first)));
						Commit(context, changes);
					}
					if (selected) ImGui::SetItemDefaultFocus();
				}
				ImGui::EndCombo();
			}
			// Section 10.2.2: the startup scene must be one of the build scenes.
			if (std::find(file.BuildScenes.begin(), file.BuildScenes.end(), file.StartupScene) == file.BuildScenes.end())
			{
				ImGui::TextColored(ImVec4{ 1.0F, 0.8F, 0.2F, 1.0F }, "The startup scene is not in Build Scenes.");
			}

			// --- BuildScenes ---
			ImGui::TextUnformatted("Build scenes");
			for (size_t index = 0; index < file.BuildScenes.size(); ++index)
			{
				ImGui::PushID(static_cast<int>(index));
				const std::string path = PathOf(scenes, file.BuildScenes[index]);
				const bool missing = path.empty();
				if (missing) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{ 1.0F, 0.5F, 0.4F, 1.0F });
				ImGui::TextUnformatted(missing ? (HandleText(file.BuildScenes[index]) + " (missing)").c_str() : path.c_str());
				if (missing) ImGui::PopStyleColor();
				ImGui::SameLine(RemoveButtonX());
				if (ImGui::SmallButton("x") && file.BuildScenes.size() > 1)
				{
					Basalt::Json::Document scenesJson = Basalt::Json::Document::array();
					for (size_t other = 0; other < file.BuildScenes.size(); ++other)
					{
						if (other == index) continue;
						scenesJson.push_back(AssetHandleToString(file.BuildScenes[other]));
					}
					Basalt::Json::Document changes = MakeSettingsDocument(file);
					WithJsonPath(changes, "BuildScenes", scenesJson);
					Commit(context, changes);
				}
				ImGui::PopID();
			}
		}

		// --- Window ---
		if (ImGui::CollapsingHeader("Window"))
		{
			ImGui::TextUnformatted("Title");
			DrawTextField(context, "##WindowTitle", "Settings.Window.Title", m_WindowTitle, sizeof(m_WindowTitle));

			const Basalt::Json::Document window = GetJsonPath(settings, "Settings.Window");
			int width = window.contains("Width") && window["Width"].is_number() ? window["Width"].get<int>() : 1280;
			int height = window.contains("Height") && window["Height"].is_number() ? window["Height"].get<int>() : 720;
			bool fullscreen = window.contains("Fullscreen") && window["Fullscreen"].is_boolean() ? window["Fullscreen"].get<bool>() : false;
			bool resizable = window.contains("Resizable") && window["Resizable"].is_boolean() ? window["Resizable"].get<bool>() : true;

			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("##Width", &width, 1.0F, 320, 7680))
			{
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				WithJsonPath(changes, "Settings.Window.Width", Basalt::Json::Document(width));
				Commit(context, changes);
			}
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("##Height", &height, 1.0F, 240, 4320))
			{
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				WithJsonPath(changes, "Settings.Window.Height", Basalt::Json::Document(height));
				Commit(context, changes);
			}

			if (ImGui::Checkbox("Fullscreen", &fullscreen))
			{
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				WithJsonPath(changes, "Settings.Window.Fullscreen", Basalt::Json::Document(fullscreen));
				Commit(context, changes);
			}
			if (ImGui::Checkbox("Resizable", &resizable))
			{
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				WithJsonPath(changes, "Settings.Window.Resizable", Basalt::Json::Document(resizable));
				Commit(context, changes);
			}
		}

		// --- Physics ---
		if (ImGui::CollapsingHeader("Physics"))
		{
			const Basalt::Json::Document physics = GetJsonPath(settings, "Settings.Physics");
			const std::vector<std::string> names = ReadLayerNames(physics);

			// The simulation's own numbers, section 10.2.2's ranges. The document is
			// the state, so a field re-reads it every frame and the command refuses
			// an out-of-range value rather than the widget clamping it.
			const Basalt::Json::Document gravity = GetJsonPath(physics, "Gravity");
			const auto gravityAt = [&gravity](size_t index, float fallback)
			{
				return gravity.is_array() && gravity.size() > index && gravity[index].is_number()
					? static_cast<float>(gravity[index].get<double>())
					: fallback;
			};
			// One array, not three floats: DragFloat3 reads and writes three consecutive
			// floats, and nothing guarantees three separate locals sit next to each other.
			// Split into gx/gy/gz the widget shows and stores different numbers.
			float gravityValues[3] = { gravityAt(0, 0.0F), gravityAt(1, -9.81F), gravityAt(2, 0.0F) };
			ImGui::SetNextItemWidth(220.0F);
			if (ImGui::DragFloat3("##Gravity", gravityValues, 0.1F, -1000.0F, 1000.0F, "%.2f"))
			{
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				Basalt::Json::Document values = Basalt::Json::Document::array();
				for (const float axis : gravityValues)
					values.push_back(axis);
				WithJsonPath(changes, "Settings.Physics.Gravity", values);
				Commit(context, changes);
			}

			int fixedRate = GetIntOr(physics, "FixedRate", 60);
			int maxSteps = GetIntOr(physics, "MaxFixedStepsPerFrame", 5);
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Fixed rate##Physics", &fixedRate, 1.0F, 30, 240))
				CommitInt(context, file, "Settings.Physics.FixedRate", fixedRate);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Max steps##Physics", &maxSteps, 1.0F, 1, 16))
				CommitInt(context, file, "Settings.Physics.MaxFixedStepsPerFrame", maxSteps);

			int maxBodies = GetIntOr(physics, "MaxBodies", 65536);
			int maxPairs = GetIntOr(physics, "MaxBodyPairs", 65536);
			int maxContacts = GetIntOr(physics, "MaxContactConstraints", 10240);
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Max bodies##Physics", &maxBodies, 1.0F, 1024, 1048576))
				CommitInt(context, file, "Settings.Physics.MaxBodies", maxBodies);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Max pairs##Physics", &maxPairs, 1.0F, 1024, 1048576))
				CommitInt(context, file, "Settings.Physics.MaxBodyPairs", maxPairs);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Max contacts##Physics", &maxContacts, 1.0F, 1024, 1048576))
				CommitInt(context, file, "Settings.Physics.MaxContactConstraints", maxContacts);

			int allocatorMb = GetIntOr(physics, "TempAllocatorMB", 16);
			int workers = GetIntOr(physics, "WorkerThreads", -1);
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Allocator MB##Physics", &allocatorMb, 1.0F, 4, 512))
				CommitInt(context, file, "Settings.Physics.TempAllocatorMB", allocatorMb);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0F);
			if (ImGui::DragInt("Worker threads##Physics", &workers, 1.0F, -1, 64))
				CommitInt(context, file, "Settings.Physics.WorkerThreads", workers);

			ImGui::Spacing();
			ImGui::TextUnformatted("Layers");
			for (size_t index = 0; index < names.size(); ++index)
			{
				ImGui::PushID(static_cast<int>(index));
				// Section 10.2.2: the first two are the engine's and cannot be removed.
				ImGui::BeginDisabled(index < 2);
				ImGui::TextUnformatted(names[index].c_str());
				ImGui::EndDisabled();
				ImGui::SameLine(RemoveButtonX());
				if (index >= 2 && ImGui::SmallButton("x"))
				{
					Basalt::Json::Document kept = Basalt::Json::Document::array();
					for (size_t other = 0; other < names.size(); ++other)
					{
						if (other == index) continue;
						kept.push_back(names[other]);
					}
					Basalt::Json::Document changes = MakeSettingsDocument(file);
					WithJsonPath(changes, "Settings.Physics.Layers", kept);
					Commit(context, changes);
				}
				ImGui::PopID();
			}

			ImGui::SetNextItemWidth(160.0F);
			ImGui::InputText("##NewLayer", m_NewLayer, sizeof(m_NewLayer), ImGuiInputTextFlags_EnterReturnsTrue);
			if (ImGui::Button("Add") && names.size() < 16)
			{
				Basalt::Json::Document added = Basalt::Json::Document::array();
				for (const std::string& name : names)
					added.push_back(name);
				added.push_back(m_NewLayer);
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				WithJsonPath(changes, "Settings.Physics.Layers", added);
				if (Commit(context, changes)) m_NewLayer[0] = '\0';
			}

			// The collision matrix: one checkbox per pair, drawn as the lower
			// triangle so a layer never meets itself and no pair appears twice
			// (section 10.3.7).
			if (names.size() > 1)
			{
				ImGui::Spacing();
				ImGui::TextUnformatted("Collisions");
				ImGui::Columns(static_cast<int>(names.size()) + 1, "collisions", false);
				ImGui::SetColumnWidth(0, 110.0F);
				ImGui::NextColumn();
				for (const std::string& name : names)
				{
					ImGui::TextUnformatted(name.c_str());
					ImGui::NextColumn();
				}
				ImGui::Separator();

				for (size_t row = 0; row < names.size(); ++row)
				{
					ImGui::TextUnformatted(names[row].c_str());
					ImGui::NextColumn();
					for (size_t column = 0; column < names.size(); ++column)
					{
						// The upper triangle is the same pairs, so it stays empty.
						if (column <= row)
						{
							if (column < row)
							{
								bool enabled = IsCollisionEnabled(physics, names, row, column);
								ImGui::PushID(static_cast<int>(row * 100 + column));
								if (ImGui::Checkbox("##cell", &enabled))
								{
									Basalt::Json::Document edited = physics;
									WithCollisionPair(edited, names, row, column, enabled);
									Basalt::Json::Document changes = MakeSettingsDocument(file);
									WithJsonPath(changes, "Settings.Physics", edited);
									Commit(context, changes);
								}
								ImGui::PopID();
							}
						}
						ImGui::NextColumn();
					}
				}
				ImGui::Columns(1);
			}
		}

		// --- Scripting (section 9.9) ---
		// The three numbers a play session is configured with. `GameLayer` reads the
		// same ones out of an exported build's game.json, so what play mode enforces
		// is what the game will enforce.
		if (ImGui::CollapsingHeader("Scripting"))
		{
			// One field per key. The value starts at what the document holds and the
			// command skips a write that changes nothing, so dragging past the current
			// number pushes one undo step and not forty.
			const auto scriptingInt = [this, &settings, &file, &context](
										  const char* label, const char* key, int fallback, int lowest, int highest)
			{
				const std::string path = std::string{ "Settings.Scripting." } + key;
				int value = GetIntOr(GetJsonPath(settings, "Settings.Scripting"), key, fallback);
				ImGui::SetNextItemWidth(120.0F);
				ImGui::PushID(key);
				if (ImGui::DragInt(label, &value, 1.0F, lowest, highest)) CommitInt(context, file, path.c_str(), value);
				ImGui::PopID();
			};
			// One field per row: the panel is 340 px wide at its default and two fields
			// with their labels do not fit beside each other without the second label
			// running off the edge.
			ImGui::TextDisabled("Applied to the next play.");
			scriptingInt("Soft limit MB##Scripting", "SoftMemoryLimitMB", 512, 64, 8192);
			scriptingInt("Hard limit MB##Scripting", "HardMemoryLimitMB", 1024, 128, 16384);
			scriptingInt("Time budget ms##Scripting", "EditorTimeBudgetMs", 2000, 100, 60000);
			ImGui::TextDisabled("A game reads its own budget from game.json.");
		}

		// --- Test (section 9.8.2's seed) ---
		// `Seed` is the one Test key with a consumer: play mode and the exporter both
		// seed the script VM with it. `DefaultTimeoutFrames` has none yet, so it stays
		// a line rather than a field.
		if (ImGui::CollapsingHeader("Test"))
		{
			int64_t seed = GetInt64Or(GetJsonPath(settings, "Settings.Test"), "Seed", 1);
			int64_t lowest = 0;
			int64_t highest = (int64_t{ 1 } << 53) - 1;
			ImGui::SetNextItemWidth(160.0F);
			ImGui::TextDisabled("Applied to the next play.");
			if (ImGui::DragScalar("Seed##Test", ImGuiDataType_S64, &seed, 1.0, &lowest, &highest, "%lld"))
				CommitInt64(context, file, "Settings.Test.Seed", seed);
			ImGui::TextDisabled("A test file's own timeout wins over the default one.");
		}

		// --- Audio (section 8.7) ---
		// The three volumes are heard at once: SetProjectSettingsCommand hands them to
		// the engine's groups on execute and on undo alike. The rate and the voice count
		// are fixed when the engine initialises, so the panel says which moment applies
		// them rather than pretending a drag took effect. `MuteWhenUnfocused` is the
		// game's own setting -- a shipped game mutes itself when its window loses focus
		// -- so it is a checkbox with a line saying so, not an editor toggle.
		if (ImGui::CollapsingHeader("Audio"))
		{
			const auto audioFloat = [this, &settings, &file, &context](const char* label, const char* key, float fallback)
			{
				const Basalt::Json::Document node = GetJsonPath(settings, "Settings.Audio");
				const Basalt::Json::Document value = GetJsonPath(node, key);
				float volume = value.is_number() ? static_cast<float>(value.get<double>()) : fallback;
				ImGui::SetNextItemWidth(120.0F);
				ImGui::PushID(key);
				if (ImGui::DragFloat(label, &volume, 0.01F, 0.0F, 1.0F, "%.2f"))
					CommitFloat(context, file, ("Settings.Audio." + std::string{ key }).c_str(), volume);
				ImGui::PopID();
			};
			ImGui::TextDisabled("Volumes apply at once.");
			audioFloat("Master##Audio", "MasterVolume", 1.0F);
			audioFloat("Music##Audio", "MusicVolume", 1.0F);
			audioFloat("SFX##Audio", "SFXVolume", 1.0F);

			const auto audioInt = [this, &settings, &file, &context](
									  const char* label, const char* key, int fallback, int lowest, int highest)
			{
				int value = GetIntOr(GetJsonPath(settings, "Settings.Audio"), key, fallback);
				ImGui::SetNextItemWidth(120.0F);
				ImGui::PushID(key);
				if (ImGui::DragInt(label, &value, 1.0F, lowest, highest))
					CommitInt(context, file, ("Settings.Audio." + std::string{ key }).c_str(), value);
				ImGui::PopID();
			};
			ImGui::TextDisabled("Applied to the next play.");
			audioInt("Sample rate##Audio", "SampleRate", 48000, 22050, 192000);
			audioInt("One-shot voices##Audio", "MaxOneShotVoices", 64, 8, 256);

			const Basalt::Json::Document audio = GetJsonPath(settings, "Settings.Audio");
			const Basalt::Json::Document muteFlag = GetJsonPath(audio, "MuteWhenUnfocused");
			bool muteWhenUnfocused = muteFlag.is_boolean() ? muteFlag.get<bool>() : true;
			ImGui::Spacing();
			if (ImGui::Checkbox("Mute when unfocused", &muteWhenUnfocused))
			{
				Basalt::Json::Document changes = MakeSettingsDocument(file);
				WithJsonPath(changes, "Settings.Audio.MuteWhenUnfocused", Basalt::Json::Document(muteWhenUnfocused));
				Commit(context, changes);
			}
			ImGui::TextDisabled("A game mutes itself when its window loses focus.");
		}

		if (ImGui::CollapsingHeader("Export")) DrawExportSection(context);
		if (ImGui::CollapsingHeader("Input")) DrawInputSection(context, file);
		if (ImGui::CollapsingHeader("Rendering")) DrawRenderingSection(context, file);

		ImGui::End();
	}
} // namespace Basalt::Editor
