#include "ProjectCommands.h"

#include "../EditorContext.h"

#include <string>
#include <string_view>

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
