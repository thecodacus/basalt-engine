// The environment-map importer, docs/design/04-AssetSystem.md section 4.4.3:
// an equirectangular `.hdr` or `.exr` becomes the sanitised float RGB image the
// IBL passes of 06-Renderer.md section 6.7 process at import time.
//
// Only the CPU half of section 4.4.3 is here. The radiance cube, the prefiltered
// cube and the SH9 come from `ImportResult::GpuStage`. `Renderer/IblGenerator.h`
// now does the equirect-to-cube conversion of 06-Renderer.md section 6.7.2 steps 2
// and 3, but an `ImportContext` carries no device, so calling it from the importer
// needs the derived-data plumbing of M6.6 (the `EnvironmentMap` asset and its
// EENV blob); until then the importer produces no blob and the manager does not
// register it.
//
// `.hdr` is decoded with stb and `.exr` with tinyexr, both editor-only
// dependencies (02-RepoAndBuild.md section 2.3.2).

#pragma once

#include "Importer.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Basalt::Editor
{
	// Section 4.4.3's CPU output.
	struct DecodedRadiance
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		// Three floats per texel, rows top-to-bottom as the source stores them, so
		// UV (0,0) is the top-left texel like every other decoded image (section
		// 4.4.2 step 3).
		std::vector<float> Rgb;
	};

	// What section 4.4.3's sanitise step touched. A count, because both situations
	// are reported as one Warning each rather than one per texel.
	struct SanitiseReport
	{
		uint32_t NonFinite = 0;
		uint32_t Clamped = 0;
	};

	class EnvironmentMapImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::EnvironmentMap; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		[[nodiscard]] uint32_t GetVersion() const override { return 1; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;
		// Section 4.5 caches an import's blob, and until the GPU stage is wired up there
		// is none: caching an empty blob would cost a file write and read on every
		// re-import for nothing.
		// NOTE (M9): true again with the GPU stage. The blob itself is
		// Basalt/Asset/EnvironmentMapBlob.h's CookEnvironmentMapBlob; what is missing is
		// the ShaderLibrary it needs, which 01-Architecture.md section 1.6.1 steps 9 and
		// 12 give the editor and which the editor does not implement yet.
		[[nodiscard]] bool UsesDerivedDataCache() const override { return false; }

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;

		// Section 4.4.3's CPU part on its own: read the file, check the aspect
		// ratio, decode and sanitise. `Import` runs it, and so do the tests of
		// 13-Testing.md section 13.3, which have no processed pixels to look at
		// until M6.6.
		//
		// `extension` decides the decoder and is compared lowercased with the dot.
		[[nodiscard]] static Result<DecodedRadiance> DecodeRadiance(
			const std::vector<uint8_t>& source, std::string_view extension, float fireflyClamp, SanitiseReport& report);

		// The sanitise step of section 4.4.3 on its own: NaN and Inf to 0, then
		// every texel whose luminance exceeds `fireflyClamp` scaled down to exactly
		// that luminance. Public because no RGBE file can carry a NaN, so a test of
		// the first half needs a float buffer rather than a source file.
		static SanitiseReport SanitiseRadiance(std::span<float> rgb, float fireflyClamp);
	};
} // namespace Basalt::Editor
