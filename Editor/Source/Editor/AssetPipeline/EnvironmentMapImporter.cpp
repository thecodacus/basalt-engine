// The environment-map importer, docs/design/04-AssetSystem.md section 4.4.3.

#include "EnvironmentMapImporter.h"

#include "Basalt/Asset/EnvironmentMapBlob.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "SettingsReader.h"

#include <stb_image.h>
#include <tinyexr.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.4.3: a texel's luminance, the Rec. 700 weights.
		constexpr float LumaRed = 0.2126f;
		constexpr float LumaGreen = 0.7152f;
		constexpr float LumaBlue = 0.0722f;

		// Section 4.4.1's EnvironmentMap row after reading it.
		struct EnvironmentMapSettings
		{
			uint32_t RadianceSize = 1024;
			uint32_t PrefilteredSize = 256;
			float FireflyClamp = 64.0f;
		};

		// One of a fixed set of sizes: an unknown value warns and takes the
		// default, the way every other enum setting of section 4.4 does.
		uint32_t ReadSize(const SettingsReader& reader, std::string_view key, std::initializer_list<uint32_t> allowed, uint32_t fallback)
		{
			const std::optional<int> value = reader.Integer(key);
			if (!value.has_value()) return fallback;
			for (const uint32_t candidate : allowed)
			{
				if (static_cast<uint32_t>(*value) == candidate) return candidate;
			}
			std::string message = std::string(key) + " is not one of";
			for (const uint32_t candidate : allowed)
			{
				message += " " + std::to_string(candidate);
			}
			reader.Warn(message + "; the default is used");
			return fallback;
		}

		EnvironmentMapSettings ReadSettings(const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
		{
			static const std::vector<std::string_view> KnownKeys = { "RadianceSize", "PrefilteredSize", "FireflyClamp" };
			const SettingsReader reader(settings, assetPath, warnings);
			reader.ReportUnknownKeys(KnownKeys);

			EnvironmentMapSettings result;
			result.RadianceSize = ReadSize(reader, "RadianceSize", { 512, 1024, 2048 }, result.RadianceSize);
			result.PrefilteredSize = ReadSize(reader, "PrefilteredSize", { 128, 256, 512 }, result.PrefilteredSize);

			// A range rather than a set, so an out-of-range value is clamped into
			// it (section 4.4).
			if (const std::optional<float> clamp = reader.Float("FireflyClamp"); clamp.has_value())
			{
				const float value = *clamp;
				if (!std::isfinite(value) || value < 1.0f)
				{
					reader.Warn("FireflyClamp is below 1; it is clamped to 1");
					result.FireflyClamp = 1.0f;
				}
				else if (value > 65504.0f)
				{
					reader.Warn("FireflyClamp is above 65504; it is clamped to 65504");
					result.FireflyClamp = 65504.0f;
				}
				else
				{
					result.FireflyClamp = value;
				}
			}
			return result;
		}

		// The `.hdr` half of section 4.4.3: stb gives float RGB directly.
		Result<DecodedRadiance> DecodeHdr(const std::vector<uint8_t>& source)
		{
			int width = 0;
			int height = 0;
			int channels = 0;
			float* pixels = stbi_loadf_from_memory(source.data(), static_cast<int>(source.size()), &width, &height, &channels, 3);
			if (pixels == nullptr)
			{
				const char* reason = stbi_failure_reason();
				return MakeError(
					ErrorCode::UnsupportedFormat, "could not read the HDR file: {}", reason != nullptr ? reason : "stb reported no reason");
			}

			DecodedRadiance decoded;
			decoded.Width = static_cast<uint32_t>(width);
			decoded.Height = static_cast<uint32_t>(height);
			decoded.Rgb.assign(pixels, pixels + static_cast<size_t>(width) * static_cast<size_t>(height) * 3);
			stbi_image_free(pixels);
			return decoded;
		}

		// tinyexr hands back a `malloc`ed RGBA buffer and leaves the freeing to the
		// caller, so the pointer gets an owning type. The `free` inside it is the
		// library's contract (04-AssetSystem.md section 2.3.2 names this API) and no
		// container can express it; see 14-CodeStyle.md section 14.6.2.
		struct ExrPixelsDeleter
		{
			void operator()(float* pixels) const { std::free(pixels); } // NOLINT(cppcoreguidelines-no-malloc)
		};
		using ExrPixels = std::unique_ptr<float, ExrPixelsDeleter>;

		// The `.exr` half of section 4.4.3. tinyexr orders its own output as RGBA
		// whatever order the file's channels are in, so the alpha is the only thing
		// to drop here.
		Result<DecodedRadiance> DecodeExr(const std::vector<uint8_t>& source)
		{
			float* loaded = nullptr;
			int width = 0;
			int height = 0;
			const char* error = nullptr;
			const int result = LoadEXRFromMemory(&loaded, &width, &height, source.data(), source.size(), &error);
			// Owned from here on. A failure deep inside tinyexr can return before it
			// stores the pointer in `out_rgba`, which loses that buffer inside the
			// library; there is nothing to take ownership of here.
			const ExrPixels pixels(loaded);
			if (result != TINYEXR_SUCCESS)
			{
				const std::string message = error != nullptr ? std::string(error) : "tinyexr reported no error";
				// The error text is ours to free (section 4.4.3).
				if (error != nullptr) FreeEXRErrorMessage(error);
				return MakeError(ErrorCode::UnsupportedFormat, "could not read the EXR file: {}", message);
			}

			DecodedRadiance decoded;
			decoded.Width = static_cast<uint32_t>(width);
			decoded.Height = static_cast<uint32_t>(height);
			const size_t texelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
			decoded.Rgb.reserve(texelCount * 3);
			for (size_t index = 0; index < texelCount; ++index)
			{
				const float* source4 = pixels.get() + index * 4;
				decoded.Rgb.push_back(source4[0]);
				decoded.Rgb.push_back(source4[1]);
				decoded.Rgb.push_back(source4[2]);
			}
			return decoded;
		}
	} // namespace

	std::span<const std::string_view> EnvironmentMapImporter::GetExtensions() const
	{
		static const std::vector<std::string_view> Extensions = { ".hdr", ".exr" };
		return Extensions;
	}

	Json::Document EnvironmentMapImporter::GetDefaultSettings() const
	{
		// Section 4.4.1's EnvironmentMap row.
		Json::Document settings;
		settings["RadianceSize"] = 1024;
		settings["PrefilteredSize"] = 256;
		settings["FireflyClamp"] = 64.0;
		return settings;
	}

	Result<void> EnvironmentMapImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Reading the settings reports everything section 4.4 asks for and
		// nothing here fails an import, so validation always succeeds.
		std::vector<std::string> warnings;
		(void)ReadSettings(settings, {}, warnings);
		for (const std::string& warning : warnings)
		{
			BS_CORE_WARN_TAG("Asset", "{}", warning);
		}
		return {};
	}

	SanitiseReport EnvironmentMapImporter::SanitiseRadiance(std::span<float> rgb, float fireflyClamp)
	{
		SanitiseReport report;
		for (size_t index = 0; index + 2 < rgb.size(); index += 3)
		{
			float& red = rgb[index];
			float& green = rgb[index + 1];
			float& blue = rgb[index + 2];
			if (!std::isfinite(red) || !std::isfinite(green) || !std::isfinite(blue))
			{
				red = 0.0f;
				green = 0.0f;
				blue = 0.0f;
				++report.NonFinite;
				continue;
			}

			const float luminance = red * LumaRed + green * LumaGreen + blue * LumaBlue;
			if (luminance > fireflyClamp && luminance > 0.0f)
			{
				// Scaled, not clipped, so the colour keeps its hue and the texel
				// ends up at exactly the clamp (section 4.4.3).
				const float scale = fireflyClamp / luminance;
				red *= scale;
				green *= scale;
				blue *= scale;
				++report.Clamped;
			}
		}
		return report;
	}

	Result<DecodedRadiance> EnvironmentMapImporter::DecodeRadiance(
		const std::vector<uint8_t>& source, std::string_view extension, float fireflyClamp, SanitiseReport& report)
	{
		// The extension decides the decoder; the manager only ever hands this
		// importer the two extensions GetExtensions lists.
		Result<DecodedRadiance> result = extension == ".exr" ? DecodeExr(source) : DecodeHdr(source);
		if (result.IsError()) return MakeError(result.GetError().Code, "{}", result.GetError().Message);

		DecodedRadiance image = std::move(result).GetValue();

		// Section 4.4.3: an equirectangular source is 2:1 within one pixel, which
		// is what lets a 2048x1024 and a 2049x1024 file both pass.
		const uint32_t height = image.Height;
		if (height == 0 || (image.Width != 2 * height && image.Width != 2 * height - 1 && image.Width != 2 * height + 1))
		{
			return MakeError(ErrorCode::ImportFailed, "Environment map must be equirectangular (2:1), got {}x{}", image.Width, height);
		}

		report = SanitiseRadiance(image.Rgb, fireflyClamp);
		return image;
	}

	Result<ImportResult> EnvironmentMapImporter::Import(const ImportContext& context)
	{
		// Lowercased, because a file system may hand back ".HDR".
		std::string extension = FileSystem::ToUtf8(context.SourcePath.extension());
		std::transform(extension.begin(), extension.end(), extension.begin(),
			[](unsigned char character) { return static_cast<char>(std::tolower(character)); });

		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		// The warnings travel in the result rather than being logged here: section
		// 4.4 has the manager log every one of them with the asset's path, and this
		// importer runs on a worker thread where a second log line would only repeat
		// it.
		std::vector<std::string> warnings;
		const EnvironmentMapSettings settings = ReadSettings(context.Settings, context.AssetsRelativePath, warnings);

		if (context.CancelRequested != nullptr && context.CancelRequested->load())
		{
			return MakeError(ErrorCode::Cancelled, "the import was cancelled");
		}

		SanitiseReport report;
		Result<DecodedRadiance> decoded = DecodeRadiance(source.GetValue(), extension, settings.FireflyClamp, report);
		if (decoded.IsError()) return MakeError(decoded.GetError().Code, "{}", decoded.GetError().Message);

		if (report.NonFinite > 0)
		{
			warnings.push_back(std::to_string(report.NonFinite) + " texels had a non-finite radiance and were set to 0");
		}
		if (report.Clamped > 0)
		{
			warnings.push_back(std::to_string(report.Clamped) + " texels exceeded the firefly clamp of " +
				std::to_string(settings.FireflyClamp) + " and were scaled down");
		}

		// The blob of section 4.4.3 is the EENV of 04-AssetSystem.md section 4.6.2, and
		// section 6.7.2's GPU stage that produces it is Asset/EnvironmentMapBlob.h's
		// CookEnvironmentMapBlob: exactly the image decoded above plus the two sizes the
		// `.meta` carries. It runs on the main thread, so the image travels with it.
		ImportResult result;
		result.Warnings = std::move(warnings);
		const uint32_t width = decoded.GetValue().Width;
		const uint32_t height = decoded.GetValue().Height;
		std::vector<float> pixels;
		pixels.swap(decoded.GetValue().Rgb);
		result.GpuStage = [pixels = std::move(pixels), width, height, radianceSize = settings.RadianceSize,
							  prefilteredSize = settings.PrefilteredSize](
							  GraphicsDevice& device, ShaderLibrary* shaders) -> Result<std::vector<uint8_t>>
		{
			if (shaders == nullptr)
			{
				return MakeError(ErrorCode::InvalidState, "the IBL passes are shaders and need a shader library");
			}
			const RadianceImage radianceImage{ width, height, std::span<const float>(pixels) };
			return CookEnvironmentMapBlob(device, *shaders, radianceImage, radianceSize, prefilteredSize);
		};
		return result;
	}
} // namespace Basalt::Editor
