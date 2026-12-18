#include "ProjectCommands.h"

#include "../EditorContext.h"
#include "Basalt/Core/Log.h"

#include <string>
#include <string_view>
#include <utility>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.4.2: the four identity fields stay out of the command, so
		// undoing a settings change can never rename the project or change the
		// file format.
		constexpr std::string_view IdentityKeys[] = { "Format", "Version", "Name", "EngineVersion" };

		bool IsIdentityKey(std::string_view key)
		{
			for (const std::string_view identity : IdentityKeys)
			{
				if (key == identity) return true;
			}
			return false;
		}
	} // namespace

	Json::Document MakeSettingsDocument(const ProjectFile& file)
	{
		Json::Document document = Json::Document::object();
		// The full document carries the defaults; the settings document is what the
		// command stores, and a caller edits and hands back exactly what it got.
		const Json::Document full = file.ToJson(/* omitDefaults */ false);
		for (const auto& entry : full.items())
		{
			if (!IsIdentityKey(entry.key())) document[entry.key()] = entry.value();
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
			if (IsIdentityKey(entry.key())) continue;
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
