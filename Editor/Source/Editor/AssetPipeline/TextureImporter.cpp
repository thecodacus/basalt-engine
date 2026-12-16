#include "TextureImporter.h"

#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "SettingsReader.h"
#include "TextureAssets.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.4.1's settings after reading them.
		struct TextureSettings
		{
			TextureUsage Usage = TextureUsage::Auto;
			bool GenerateMips = true;
			TextureFilter Filter = TextureFilter::Anisotropic;
			uint8_t MaxAnisotropy = 8;
			TextureWrap WrapU = TextureWrap::Repeat;
			TextureWrap WrapV = TextureWrap::Repeat;
			uint32_t MaxSize = 4096;
		};

		TextureFilter FilterFromString(std::string_view text)
		{
			if (text == "Nearest") return TextureFilter::Nearest;
			if (text == "Linear") return TextureFilter::Linear;
			return TextureFilter::Anisotropic;
		}

		TextureWrap WrapFromString(std::string_view text)
		{
			if (text == "ClampToEdge") return TextureWrap::ClampToEdge;
			if (text == "MirroredRepeat") return TextureWrap::MirroredRepeat;
			return TextureWrap::Repeat;
		}

		// Reads the settings with their defaults (section 4.4.1's Texture row).
		TextureSettings ReadSettings(const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
		{
			static const std::vector<std::string_view> KnownKeys = { "Usage", "GenerateMips", "Filter", "MaxAnisotropy", "WrapU", "WrapV",
				"MaxSize" };
			const SettingsReader reader(settings, assetPath, warnings);
			reader.ReportUnknownKeys(KnownKeys);

			TextureSettings result;

			const std::string usage = reader.Enum("Usage", "Auto");
			if (usage == "Color")
				result.Usage = TextureUsage::Color;
			else if (usage == "Data")
				result.Usage = TextureUsage::Data;
			else if (usage == "NormalMap")
				result.Usage = TextureUsage::NormalMap;
			else if (usage != "Auto")
			{
				reader.Warn("Usage is not one of Auto, Color, Data, NormalMap; the default is used");
				result.Usage = TextureUsage::Auto;
			}

			if (const std::optional<bool> generateMips = reader.Boolean("GenerateMips"); generateMips.has_value())
			{
				result.GenerateMips = *generateMips;
			}

			result.Filter = FilterFromString(reader.Enum("Filter", "Anisotropic"));

			if (const std::optional<int> anisotropy = reader.Integer("MaxAnisotropy"); anisotropy.has_value())
			{
				const int value = *anisotropy;
				if (value < 1 || value > 16)
				{
					reader.Warn("MaxAnisotropy is outside 1-16; clamped");
					result.MaxAnisotropy = static_cast<uint8_t>(std::clamp(value, 1, 16));
				}
				else
				{
					result.MaxAnisotropy = static_cast<uint8_t>(value);
				}
			}

			result.WrapU = WrapFromString(reader.Enum("WrapU", "Repeat"));
			result.WrapV = WrapFromString(reader.Enum("WrapV", "Repeat"));

			if (const std::optional<int> maxSize = reader.Integer("MaxSize"); maxSize.has_value())
			{
				const int value = *maxSize;
				if (value < 32)
				{
					reader.Warn("MaxSize is below 32; clamped to 32");
					result.MaxSize = 32;
				}
				else if (value > 8192)
				{
					reader.Warn("MaxSize is above 8192; clamped to 8192");
					result.MaxSize = 8192;
				}
				else if ((value & (value - 1)) != 0)
				{
					reader.Warn("MaxSize is not a power of two; rounded up to one");
					result.MaxSize = 1u << std::bit_width(static_cast<unsigned int>(value));
				}
				else
				{
					result.MaxSize = static_cast<uint32_t>(value);
				}
			}
			return result;
		}

	} // namespace

	std::span<const std::string_view> TextureImporter::GetExtensions() const
	{
		static const std::vector<std::string_view> Extensions = { ".png", ".jpg", ".jpeg", ".tga", ".bmp" };
		return Extensions;
	}

	Json::Document TextureImporter::GetDefaultSettings() const
	{
		// Section 4.4.1's Texture row.
		Json::Document settings;
		settings["Usage"] = "Auto";
		settings["GenerateMips"] = true;
		settings["Filter"] = "Anisotropic";
		settings["MaxAnisotropy"] = 8;
		settings["WrapU"] = "Repeat";
		settings["WrapV"] = "Repeat";
		settings["MaxSize"] = 4096;
		return settings;
	}

	Result<void> TextureImporter::ValidateSettings(const Json::Document& settings) const
	{
		// Reading the settings reports everything section 4.4 asks for: unknown
		// keys and clamped values as Warnings, a wrong JSON type as an Error with
		// the default. Nothing here fails an import, so validation always succeeds
		// for a texture.
		std::vector<std::string> warnings;
		(void)ReadSettings(settings, {}, warnings);
		for (const std::string& warning : warnings)
		{
			BS_CORE_WARN_TAG("Asset", "{}", warning);
		}
		return {};
	}

	Result<ImportResult> TextureImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		std::vector<std::string> warnings;
		const TextureSettings settings = ReadSettings(context.Settings, context.AssetsRelativePath, warnings);
		for (const std::string& warning : warnings)
		{
			BS_CORE_WARN_TAG("Asset", "'{}' {}", context.AssetsRelativePath, warning);
		}

		// Step 2: resolve Auto from the file name.
		const TextureUsage usage =
			settings.Usage == TextureUsage::Auto ? ResolveUsageFromName(FileSystem::ToUtf8(context.SourcePath.stem())) : settings.Usage;

		// Steps 3 to 6: the shared pixel pipeline.
		const Result<DecodedImage> image = DecodeImage(source.GetValue(), usage);
		if (image.IsError()) return MakeError(image.GetError().Code, "{}", image.GetError().Message);

		TextureBuildOptions options;
		options.GenerateMips = settings.GenerateMips;
		options.MaxSize = settings.MaxSize;
		options.Sampler.Filter = settings.Filter;
		options.Sampler.MaxAnisotropy = settings.MaxAnisotropy;
		options.Sampler.WrapU = settings.WrapU;
		options.Sampler.WrapV = settings.WrapV;
		options.CancelRequested = context.CancelRequested;

		const Result<std::vector<uint8_t>> blob = BuildTextureBlob(image.GetValue(), usage, options);
		if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		ImportResult result;
		result.Blob = blob.GetValue();
		result.Warnings = std::move(warnings);
		return result;
	}
} // namespace Basalt::Editor
