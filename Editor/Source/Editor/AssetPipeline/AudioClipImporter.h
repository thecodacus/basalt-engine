// The audio clip importer, docs/design/04-AssetSystem.md section 4.4.6: an
// encoded clip becomes a metadata-only `AudioClip`. The samples stay in the
// source file and miniaudio reads them through the VFS bridge of
// 08-Audio.md section 8.2 at play time, so an import touches no audio device.
//
// Decoding goes through Basalt::ProbeAudioFile, which is the only place in the
// engine that includes miniaudio (02-RepoAndBuild.md section 2.2.6).

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class AudioClipImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::AudioClip; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;
		// Section 4.4.6: the blob is a few numbers, so caching it would cost more
		// than decoding the header again.
		[[nodiscard]] bool UsesDerivedDataCache() const override { return false; }

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
