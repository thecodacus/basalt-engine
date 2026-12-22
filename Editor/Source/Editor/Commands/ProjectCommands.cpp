#include "ProjectCommands.h"

#include "../EditorContext.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/Log.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	// Section 10.4.2: the four identity fields stay out of the command, so undoing a
	// settings change can never rename the project or change the file format.
	constexpr std::string_view IdentityKeys[] = { "Format", "Version", "Name", "EngineVersion" };

	bool IsProjectIdentityKey(const std::string_view key)
	{
		for (const std::string_view identity : IdentityKeys)
		{
			if (key == identity) return true;
		}
		return false;
	}

	Json::Document MakeSettingsDocument(const ProjectFile& file)
	{
		Json::Document document = Json::Document::object();
		// The full document carries the defaults; the settings document is what the
		// command stores, and a caller edits and hands back exactly what it got.
		const Json::Document full = file.ToJson(/* omitDefaults */ false);
		for (const auto& entry : full.items())
		{
			if (!IsProjectIdentityKey(entry.key())) document[entry.key()] = entry.value();
		}
		return document;
	}

	Json::Document ApplySettingsChanges(const Json::Document& base, const Json::Document& changes)
	{
		Json::Document merged = Json::Document::object();
		for (const auto& entry : base.items())
		{
			if (changes.contains(entry.key())) continue; // the change replaces it
			merged[entry.key()] = entry.value();
		}
		for (const auto& entry : changes.items())
		{
			if (IsProjectIdentityKey(entry.key())) continue;
			merged[entry.key()] = entry.value();
		}
		return merged;
	}

	Json::Document GetJsonPath(const Json::Document& document, std::string_view path)
	{
		const Json::Document* current = &document;
		size_t start = 0;
		while (start <= path.size())
		{
			const size_t dot = path.find('.', start);
			const std::string_view component = path.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);

			if (!current->is_object()) return Json::Document();
			const auto found = current->find(component);
			if (found == current->end()) return Json::Document();
			current = &found.value();

			if (dot == std::string_view::npos) break;
			start = dot + 1;
		}
		return *current;
	}

	void WithJsonPath(Json::Document& document, std::string_view path, const Json::Document& value)
	{
		Json::Document* current = &document;
		size_t start = 0;
		while (true)
		{
			const size_t dot = path.find('.', start);
			const bool last = dot == std::string_view::npos;
			const std::string_view component = path.substr(start, last ? std::string_view::npos : dot - start);

			BS_CORE_ASSERT(current->is_object(), "WithJsonPath walked into a value that is not an object");
			if (!current->is_object()) return;
			if (last)
			{
				(*current)[component] = value;
				return;
			}

			// The next component has to be an object: a missing one is created, and a
			// value of another kind is the caller's mistake.
			if (!current->contains(component))
			{
				(*current)[component] = Json::Document::object();
			}
			else if (!(*current)[component].is_object())
			{
				BS_CORE_ASSERT(false, "WithJsonPath walked into the value '{}' of '{}'", component, path);
				return;
			}
			current = &(*current)[component];
			start = dot + 1;
		}
	}

	std::vector<std::string> ReadLayerNames(const Json::Document& physics)
	{
		std::vector<std::string> names;
		const Json::Document layers = GetJsonPath(physics, "Layers");
		if (!layers.is_array()) return names;
		for (const Json::Document& entry : layers)
		{
			if (entry.is_string()) names.push_back(entry.get<std::string>());
		}
		return names;
	}

	namespace
	{
		// The `Collisions` object of a `Settings.Physics` document, created when the
		// document does not have one yet. A missing object means every layer
		// collides with everything, which is also what an object with no entries
		// in it means.
		Json::Document& CollisionsOf(Json::Document& physics)
		{
			if (!physics.is_object()) return physics; // WithJsonPath asserted upstream
			if (!physics.contains("Collisions") || !physics["Collisions"].is_object()) physics["Collisions"] = Json::Document::object();
			return physics["Collisions"];
		}

		// One layer's entry: the list it names, or every other layer when it has no
		// entry -- a layer missing from `Collisions` collides with everything
		// (section 10.2.2), and a layer never collides with itself.
		std::vector<std::string> EffectiveList(const Json::Document& collisions, const std::vector<std::string>& layers, size_t index)
		{
			const Json::Document entry = GetJsonPath(collisions, layers[index]);
			if (!entry.is_array())
			{
				std::vector<std::string> everything;
				for (size_t other = 0; other < layers.size(); ++other)
				{
					if (other != index) everything.push_back(layers[other]);
				}
				return everything;
			}

			std::vector<std::string> listed;
			for (const Json::Document& name : entry)
			{
				if (name.is_string()) listed.push_back(name.get<std::string>());
			}
			return listed;
		}

		void WriteList(Json::Document& collisions, const std::string& layer, const std::vector<std::string>& names)
		{
			Json::Document list = Json::Document::array();
			for (const std::string& name : names)
				list.push_back(name);
			collisions[layer] = std::move(list);
		}
	} // namespace

	bool IsCollisionEnabled(const Json::Document& physics, const std::vector<std::string>& layers, size_t first, size_t second)
	{
		if (first >= layers.size() || second >= layers.size() || first == second) return false;

		const Json::Document collisions = GetJsonPath(physics, "Collisions");
		const Json::Document object = collisions.is_object() ? collisions : Json::Document::object();

		// The loader symmetrises, so a pair collides when either side allows it:
		// `Ghosts` listing only `Static` while `Static` has no entry at all still
		// gives Static and Ghosts a collision (section 7.9).
		const Json::Document forward = GetJsonPath(object, layers[first]);
		const Json::Document backward = GetJsonPath(object, layers[second]);
		const auto lists = [](const Json::Document& entry, const std::string& name)
		{
			if (!entry.is_array()) return true; // no entry: collides with everything
			for (const Json::Document& other : entry)
			{
				if (other.is_string() && other.get<std::string>() == name) return true;
			}
			return false;
		};

		return lists(forward, layers[second]) || lists(backward, layers[first]);
	}

	void WithCollisionPair(Json::Document& physics, const std::vector<std::string>& layers, size_t first, size_t second, bool collides)
	{
		if (first >= layers.size() || second >= layers.size() || first == second) return;

		const std::pair<size_t, size_t> pair{ std::min(first, second), std::max(first, second) };
		Json::Document& collisions = CollisionsOf(physics);

		for (size_t side = 0; side < 2; ++side)
		{
			const size_t index = side == 0 ? pair.first : pair.second;
			const std::string& other = layers[side == 0 ? pair.second : pair.first];
			std::vector<std::string> listed = EffectiveList(collisions, layers, index);

			const bool has = std::find(listed.begin(), listed.end(), other) != listed.end();
			if (collides == has) continue;

			if (collides)
				listed.push_back(other);
			else
				listed.erase(std::remove(listed.begin(), listed.end(), other), listed.end());

			WriteList(collisions, layers[index], listed);
		}
	}

	SetProjectSettingsCommand::SetProjectSettingsCommand(Json::Document oldSettings, Json::Document newSettings)
		: m_OldSettings(std::move(oldSettings)),
		  m_NewSettings(std::move(newSettings))
	{
	}

	Result<void> SetProjectSettingsCommand::Write(const Json::Document& document, EditorContext& context) const
	{
		Project* project = context.GetActiveProject();
		if (project == nullptr) return MakeError(ErrorCode::InvalidState, "no project is open");

		// The identity fields come from the project itself, so the document is a
		// complete project file again and FromJson can validate it.
		const ProjectFile& current = project->GetFile();
		Json::Document full = Json::Document::object();
		full["Format"] = ProjectFormat;
		full["Version"] = ProjectFileFormatVersion;
		full["Name"] = current.Name;
		if (!current.EngineVersion.empty()) full["EngineVersion"] = current.EngineVersion;
		for (const auto& entry : document.items())
			full[entry.key()] = entry.value();

		const Result<ProjectFile> parsed = ProjectFile::FromJson(full);
		if (parsed.IsError()) return MakeError(parsed.GetError().Code, "{}", parsed.GetError().Message);

		project->SetFile(parsed.GetValue());
		const Result<bool> written = project->Save();
		if (written.IsError()) return MakeError(written.GetError().Code, "{}", written.GetError().Message);

		// 03-CoreSystems.md section 3.6.3: the running game reads the project's input
		// actions from Input, and they are handed over when the project opens. A change
		// that adds, edits or removes an action has to hand them over again -- both
		// here and on the way back through undo -- or the new action stays unknown to
		// every script until the project is reopened.
		const Result<std::vector<InputAction>> actions = ReadInputActions(project->GetFile());
		if (actions.IsOk()) Input::SetActions(actions.GetValue());
		return {};
	}

	Result<void> SetProjectSettingsCommand::Execute(EditorContext& context)
	{
		return Write(m_NewSettings, context);
	}

	Result<void> SetProjectSettingsCommand::Undo(EditorContext& context)
	{
		return Write(m_OldSettings, context);
	}

	std::string SetProjectSettingsCommand::GetDescription() const
	{
		// The undo history names the sections the change touched, so "Set Project
		// Settings" is a floor and not the whole story.
		std::string sections;
		const auto append = [&sections](std::string_view name)
		{
			if (!sections.empty()) sections += ", ";
			sections += name;
		};

		const auto settings = m_NewSettings.find("Settings");
		if (settings != m_NewSettings.end() && settings->is_object())
		{
			for (const auto& entry : settings->items())
				append(entry.key());
		}
		for (const auto& entry : m_NewSettings.items())
		{
			if (entry.key() != "Settings") append(entry.key());
		}

		return sections.empty() ? std::string("Set Project Settings") : "Set Project Settings (" + sections + ")";
	}
} // namespace Basalt::Editor
