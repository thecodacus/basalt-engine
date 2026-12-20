// The script importer, docs/design/04-AssetSystem.md section 4.4.8.
//
// The property schema itself is `Basalt/Scripting/ScriptProperties.h`: section 9.2.3
// converts values when an instance is created, which is runtime work, and 13-Testing.md
// section 13.3.2 places `Scripting: property schema` in `BasaltTests`, which links the
// engine and not the editor. What is left here is the asset-pipeline half of section
// 4.4.8 -- the source text, the chunk name, the blob, and the console line section
// 9.2.2 asks for.

#include "ScriptImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scripting/ScriptProperties.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		constexpr std::string_view Extensions[] = { ".lua" };
	} // namespace

	std::span<const std::string_view> ScriptImporter::GetExtensions() const
	{
		return Extensions;
	}

	Json::Document ScriptImporter::GetDefaultSettings() const
	{
		return Json::Document::object();
	}

	Result<void> ScriptImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Section 4.4.1 gives a script no settings at all.
		for (const auto& entry : settings.items())
		{
			BS_CORE_WARN_TAG("Asset", "the script importer has no setting '{}'; ignored", entry.key());
		}
		return {};
	}

	Result<ImportResult> ScriptImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		std::string text(source.GetValue().begin(), source.GetValue().end());
		// A byte-order mark is not part of the source: it would open the chunk with
		// an invisible character and make the first line unparsable.
		if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);

		const std::string chunkName = "@" + context.AssetsRelativePath;
		ScriptSchemaResult schema = ParseScriptSchema(text, chunkName);

		// Section 9.2.2: the console shows every reason under the path of the
		// script it belongs to.
		for (const ScriptError& error : schema.Errors)
		{
			BS_CORE_ERROR_TAG("Asset", "{}: {}", context.AssetsRelativePath, error.Message);
		}

		ImportResult result;
		result.Warnings = schema.Warnings;

		auto script = CreateRef<ScriptAsset>();
		script->SetData(std::move(text), chunkName, std::move(schema.Properties), std::move(schema.Errors));

		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*script);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		result.Blob = blob.GetValue();
		// Section 4.4.9: a script has no dependencies.
		return result;
	}
} // namespace Basalt::Editor
