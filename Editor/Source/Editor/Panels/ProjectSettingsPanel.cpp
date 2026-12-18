#include "ProjectSettingsPanel.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../Commands/CommandUtils.h"
#include "../Commands/ProjectCommands.h"
#include "../EditorContext.h"
#include "../Project/Project.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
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

	void ProjectSettingsPanel::OnImGuiRender(EditorContext& context)
	{
		ImGui::Begin(GetName());
		Project* project = context.GetActiveProject();
		if (project == nullptr)
		{
			ImGui::TextDisabled("No project is open.");
			ImGui::End();
			return;
		}

		const ProjectFile& file = project->GetFile();

		// --- the project's own fields (section 10.2.2's top level) ---
		if (ImGui::CollapsingHeader("Project", ImGuiTreeNodeFlags_DefaultOpen))
		{
			// Seeded once per project, so opening another one does not show the text
			// of the one before it.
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
					GetJsonPath(file.Settings, "Settings.Window.Title").is_string()
						? GetJsonPath(file.Settings, "Settings.Window.Title").get<std::string>()
						: file.Name);
			}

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

			const Basalt::Json::Document window = GetJsonPath(file.Settings, "Settings.Window");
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

		// --- Physics layers ---
		if (ImGui::CollapsingHeader("Physics"))
		{
			ImGui::TextUnformatted("Layers");
			const Basalt::Json::Document layers = GetJsonPath(file.Settings, "Settings.Physics.Layers");
			std::vector<std::string> names;
			if (layers.is_array())
			{
				for (const auto& entry : layers)
				{
					if (entry.is_string()) names.push_back(entry.get<std::string>());
				}
			}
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

			// NOTE (M9.8): the collision matrix of section 10.2.2 and the rest of the
			// physics settings wait for the physics subsystem, which does not exist
			// yet; Gravity, FixedRate and the layer count are all it reads.
			ImGui::TextDisabled("Gravity and the collision matrix follow the physics subsystem.");
		}

		// NOTE (M9.8): Input, Rendering, Audio, Scripting, Test and Export are the
		// other Settings groups of section 10.2.2. Their consumers -- the input
		// actions of 03-CoreSystems.md section 3.6.4, the renderer's quality presets
		// and the exporter -- arrive with their own milestones, and a field with
		// nothing to validate it against is worse than no field.
		if (ImGui::CollapsingHeader("Input")) ImGui::TextDisabled("The action editor follows the input system.");
		if (ImGui::CollapsingHeader("Rendering")) ImGui::TextDisabled("The quality presets follow the renderer's settings.");

		ImGui::End();
	}
} // namespace Basalt::Editor
