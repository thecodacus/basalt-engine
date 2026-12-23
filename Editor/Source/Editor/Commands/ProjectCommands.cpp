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

	namespace
	{
		// Section 3.6.4: the four binding types and the key each carries its value under.
		constexpr std::string_view BindingValueKeyOf(std::string_view type)
		{
			if (type == "Key") return "Key";
			if (type == "MouseButton" || type == "GamepadButton") return "Button";
			if (type == "GamepadAxis") return "Axis";
			return "Key";
		}
		// The first value of each type, which is what a new or retyped binding holds.
		constexpr std::string_view BindingDefaultValueOf(std::string_view type)
		{
			if (type == "MouseButton") return "Left";
			if (type == "GamepadAxis") return "LeftY";
			return "A";
		}

		Json::Document* ActionAt(Json::Document& actions, size_t index)
		{
			if (!actions.is_array() || index >= actions.size()) return nullptr;
			return &actions[index];
		}

		const Json::Document* ActionAt(const Json::Document& actions, size_t index)
		{
			if (!actions.is_array() || index >= actions.size()) return nullptr;
			return &actions[index];
		}

		Json::Document* BindingAt(Json::Document& actions, size_t actionIndex, size_t bindingIndex)
		{
			Json::Document* action = ActionAt(actions, actionIndex);
			if (action == nullptr) return nullptr;
			const auto bindings = action->find("Bindings");
			if (bindings == action->end() || !bindings->is_array() || bindingIndex >= bindings->size()) return nullptr;
			return &(*bindings)[bindingIndex];
		}

		const Json::Document* BindingAt(const Json::Document& actions, size_t actionIndex, size_t bindingIndex)
		{
			const Json::Document* action = ActionAt(actions, actionIndex);
			if (action == nullptr) return nullptr;
			const auto bindings = action->find("Bindings");
			if (bindings == action->end() || !bindings->is_array() || bindingIndex >= bindings->size()) return nullptr;
			return &(*bindings)[bindingIndex];
		}

		// A binding the decoder would read: one Type, one value key and, for an axis,
		// the Threshold of section 3.6.4.
		Json::Document MakeBinding(std::string_view type)
		{
			Json::Document binding = Json::Document::object();
			binding["Type"] = std::string(type);
			binding[BindingValueKeyOf(type)] = std::string(BindingDefaultValueOf(type));
			if (type == "GamepadAxis") binding["Threshold"] = 0.5;
			return binding;
		}

		Json::Document* BindingsOf(Json::Document& actions, size_t actionIndex)
		{
			Json::Document* action = ActionAt(actions, actionIndex);
			if (action == nullptr) return nullptr;
			const auto bindings = action->find("Bindings");
			if (bindings != action->end() && bindings->is_array()) return &(*bindings);
			// An action with no Bindings is a document the decoder refuses, and the
			// panel only ever edits an array it has just made one of.
			(*action)["Bindings"] = Json::Document::array();
			return &(*action)["Bindings"];
		}
	} // namespace

	std::span<const std::string_view> AllBindingTypes()
	{
		// The four types of section 3.6.4, in the order the panel's combo offers them.
		static constexpr std::string_view Types[] = { "Key", "MouseButton", "GamepadButton", "GamepadAxis" };
		return Types;
	}

	Json::Document ReadActionsArray(const Json::Document& input)
	{
		const auto list = input.find("Actions");
		if (list == input.end() || !list->is_array()) return Json::Document::array();
		return *list;
	}

	size_t ActionCount(const Json::Document& actions)
	{
		return actions.is_array() ? actions.size() : 0;
	}

	std::string ActionNameAt(const Json::Document& actions, const size_t index)
	{
		const Json::Document* action = ActionAt(actions, index);
		if (action == nullptr) return {};
		const auto name = action->find("Name");
		return (name != action->end() && name->is_string()) ? name->get<std::string>() : std::string{};
	}

	size_t BindingCountAt(const Json::Document& actions, const size_t actionIndex)
	{
		const Json::Document* action = ActionAt(actions, actionIndex);
		if (action == nullptr) return 0;
		const auto bindings = action->find("Bindings");
		if (bindings == action->end() || !bindings->is_array()) return 0;
		return bindings->size();
	}

	void WithActionName(Json::Document& actions, const size_t index, const std::string_view name)
	{
		Json::Document* action = ActionAt(actions, index);
		if (action == nullptr) return;
		(*action)["Name"] = std::string(name);
	}

	void AddAction(Json::Document& actions)
	{
		if (!actions.is_array()) actions = Json::Document::array();

		// Action<N> with the first N no action already takes, so two new actions never
		// collide and a renamed one frees its number again.
		size_t candidate = 1;
		for (;;)
		{
			const std::string name = "Action" + std::to_string(candidate);
			bool taken = false;
			for (const Json::Document& action : actions)
			{
				const auto existing = action.find("Name");
				if (existing != action.end() && existing->is_string() && existing->get<std::string>() == name)
				{
					taken = true;
					break;
				}
			}
			if (!taken)
			{
				Json::Document action = Json::Document::object();
				action["Name"] = name;
				action["Bindings"] = Json::Document::array({ MakeBinding("Key") });
				actions.push_back(std::move(action));
				return;
			}
			++candidate;
		}
	}

	void RemoveAction(Json::Document& actions, const size_t index)
	{
		if (!actions.is_array() || index >= actions.size()) return;
		const auto begin = actions.begin();
		actions.erase(begin + static_cast<long>(index));
	}

	void AddBinding(Json::Document& actions, const size_t actionIndex)
	{
		Json::Document* bindings = BindingsOf(actions, actionIndex);
		if (bindings == nullptr) return;
		// Section 3.6.4 allows at most 16 bindings an action, and the decoder refuses the
		// seventeenth, so the widget stops at the limit rather than writing a document
		// the project file could not hold.
		if (bindings->size() >= 16) return;
		bindings->push_back(MakeBinding("Key"));
	}

	void RemoveBinding(Json::Document& actions, const size_t actionIndex, const size_t bindingIndex)
	{
		Json::Document* bindings = BindingsOf(actions, actionIndex);
		if (bindings == nullptr || bindingIndex >= bindings->size()) return;
		const auto begin = bindings->begin();
		bindings->erase(begin + static_cast<long>(bindingIndex));
	}

	std::string BindingTypeAt(const Json::Document& actions, const size_t actionIndex, const size_t bindingIndex)
	{
		const Json::Document* binding = BindingAt(actions, actionIndex, bindingIndex);
		if (binding == nullptr) return {};
		const auto type = binding->find("Type");
		return (type != binding->end() && type->is_string()) ? type->get<std::string>() : std::string{};
	}

	std::string BindingValueAt(const Json::Document& actions, const size_t actionIndex, const size_t bindingIndex)
	{
		const Json::Document* binding = BindingAt(actions, actionIndex, bindingIndex);
		if (binding == nullptr) return {};
		const auto value = binding->find(BindingValueKeyOf(BindingTypeAt(actions, actionIndex, bindingIndex)));
		if (value == binding->end() || !value->is_string()) return {};
		return value->get<std::string>();
	}

	float BindingThresholdAt(const Json::Document& actions, const size_t actionIndex, const size_t bindingIndex)
	{
		const Json::Document* binding = BindingAt(actions, actionIndex, bindingIndex);
		if (binding == nullptr) return 0.5F;
		const auto threshold = binding->find("Threshold");
		if (threshold == binding->end() || !threshold->is_number()) return 0.5F;
		return static_cast<float>(threshold->get<double>());
	}

	void WithBindingType(Json::Document& actions, const size_t actionIndex, const size_t bindingIndex, const std::string_view type)
	{
		Json::Document* binding = BindingAt(actions, actionIndex, bindingIndex);
		if (binding == nullptr) return;
		// A new binding of the type, not the old one with a key added: section 3.6.4
		// allows exactly one value key, so a Key binding that kept an "Axis" would be a
		// document the decoder refuses for a stray key.
		*binding = MakeBinding(type);
	}

	void WithBindingValue(Json::Document& actions, const size_t actionIndex, const size_t bindingIndex, const std::string_view value)
	{
		Json::Document* binding = BindingAt(actions, actionIndex, bindingIndex);
		if (binding == nullptr) return;
		const std::string type = BindingTypeAt(actions, actionIndex, bindingIndex);
		(*binding)[BindingValueKeyOf(type)] = std::string(value);
	}

	void WithBindingThreshold(Json::Document& actions, const size_t actionIndex, const size_t bindingIndex, const float threshold)
	{
		Json::Document* binding = BindingAt(actions, actionIndex, bindingIndex);
		if (binding == nullptr) return;
		(*binding)["Threshold"] = threshold;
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

		// 08-Audio.md section 8.6's three group volumes, for the same reason and the
		// same two paths: they are heard rather than read at the next play, so a volume
		// the user drags in the Project Settings panel is audible on the next frame, and
		// project.setSettings gives the engine the same answer the panel does. The rate
		// and the voice count are not applied here -- 08-Audio.md section 8.1.2 fixes
		// those at Initialize, and a drag would re-open the device on every step.
		context.ApplyProjectAudioVolumes(ReadAudioSettings(project->GetFile()));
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
