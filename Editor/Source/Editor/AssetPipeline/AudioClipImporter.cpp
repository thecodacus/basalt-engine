// The audio clip importer, docs/design/04-AssetSystem.md section 4.4.6.

#include "AudioClipImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Audio/AudioProbe.h"
#include "Basalt/Core/Log.h"
#include "SettingsReader.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.4.6: LoadMode Auto streams a clip of at least this length.
		constexpr float StreamThresholdSeconds = 10.0f;

		// Section 4.4.1's AudioClip row. Nothing means Auto, which the import
		// resolves once it knows the duration; an unknown value warns and takes
		// the default.
		std::optional<AudioClip::LoadMode> ReadSettings(
			const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
		{
			static const std::vector<std::string_view> KnownKeys = { "LoadMode" };
			const SettingsReader reader(settings, assetPath, warnings);
			reader.ReportUnknownKeys(KnownKeys);

			const std::string mode = reader.Enum("LoadMode", "Auto");
			if (mode == "Decompress") return AudioClip::LoadMode::Decompress;
			if (mode == "Stream") return AudioClip::LoadMode::Stream;
			if (mode != "Auto")
			{
				reader.Warn("LoadMode is not one of Auto, Decompress, Stream; the default is used");
			}
			return std::nullopt;
		}
	} // namespace

	std::span<const std::string_view> AudioClipImporter::GetExtensions() const
	{
		static const std::vector<std::string_view> Extensions = { ".wav", ".mp3", ".flac", ".ogg" };
		return Extensions;
	}

	Json::Document AudioClipImporter::GetDefaultSettings() const
	{
		// Section 4.4.1's AudioClip row.
		Json::Document settings;
		settings["LoadMode"] = "Auto";
		return settings;
	}

	Result<void> AudioClipImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Reading the settings reports everything section 4.4 asks for, and
		// nothing here fails an import, so validation always succeeds.
		std::vector<std::string> warnings;
		(void)ReadSettings(settings, {}, warnings);
		for (const std::string& warning : warnings)
		{
			BS_CORE_WARN_TAG("Asset", "{}", warning);
		}
		return {};
	}

	Result<ImportResult> AudioClipImporter::Import(const ImportContext& context)
	{
		std::vector<std::string> warnings;
		const std::optional<AudioClip::LoadMode> requested = ReadSettings(context.Settings, context.AssetsRelativePath, warnings);

		// Steps 1 to 3: the format, the channel count and the length, with the
		// three failures of section 4.4.6 already worded the way it words them.
		const Result<AudioProbe> probe = ProbeAudioFile(context.SourcePath, context.AssetsRelativePath);
		if (probe.IsError()) return MakeError(probe.GetError().Code, "{}", probe.GetError().Message);

		// Step 4: Auto resolves now that the duration is known.
		const AudioProbe measured = probe.GetValue();
		const AudioClip::LoadMode mode = requested.value_or(
			measured.DurationSeconds >= StreamThresholdSeconds ? AudioClip::LoadMode::Stream : AudioClip::LoadMode::Decompress);

		auto clip = CreateRef<AudioClip>();
		clip->SetData("assets://" + context.AssetsRelativePath, mode, measured.DurationSeconds, measured.Channels, measured.SampleRate);

		const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*clip);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		ImportResult result;
		result.Blob = blob.GetValue();
		result.Warnings = std::move(warnings);
		// Section 4.4.9: a clip depends on its own encoded file, which the exporter
		// packs as a raw entry (section 4.6.3) rather than as a dependency.
		return result;
	}
} // namespace Basalt::Editor
