#include "TextureImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 4.4.2 step 2's name suffixes.
		bool EndsWithAny(std::string_view stem, std::span<const std::string_view> suffixes)
		{
			return std::any_of(suffixes.begin(), suffixes.end(), [stem](std::string_view suffix) { return stem.ends_with(suffix); });
		}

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

		// Section 4.4's split: an out-of-range value is clamped with a Warn, a
		// value of the wrong JSON type is an Error and the default is used. Both
		// name the setting and the asset, because the read runs on a worker.
		struct SettingsReader
		{
			SettingsReader(const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
				: Settings(settings),
				  AssetPath(assetPath),
				  Warnings(warnings)
			{
			}

			void Warn(std::string message) const { Warnings.emplace_back(std::move(message)); }

			void WrongType(std::string_view key, std::string_view expected) const
			{
				BS_CORE_ERROR_TAG("Asset", "'{}' {} is not {}; the default is used", AssetPath, key, expected);
			}

			std::string Enum(std::string_view key, std::string_view fallback) const
			{
				const Json::Document::const_iterator found = Settings.find(key);
				if (found == Settings.end()) return std::string(fallback);
				if (!found->is_string())
				{
					WrongType(key, "a string");
					return std::string(fallback);
				}
				return found->get<std::string>();
			}

			// The value as an integer, or nullopt when the key is absent or of
			// the wrong type; the caller decides what out of range means.
			std::optional<int> Integer(std::string_view key) const
			{
				const Json::Document::const_iterator found = Settings.find(key);
				if (found == Settings.end()) return std::nullopt;
				if (!found->is_number_integer())
				{
					WrongType(key, "an integer");
					return std::nullopt;
				}
				return found->get<int>();
			}

			std::optional<bool> Boolean(std::string_view key) const
			{
				const Json::Document::const_iterator found = Settings.find(key);
				if (found == Settings.end()) return std::nullopt;
				if (!found->is_boolean())
				{
					WrongType(key, "a boolean");
					return std::nullopt;
				}
				return found->get<bool>();
			}

			// Section 4.4: an unknown key is ignored with a Warn.
			void ReportUnknownKeys(const std::vector<std::string_view>& known) const
			{
				for (const auto& [key, value] : Settings.items())
				{
					(void)value;
					const std::string_view name = key;
					if (std::find(known.begin(), known.end(), name) == known.end())
					{
						Warn(std::string(name) + " is not a texture setting; ignored");
					}
				}
			}

			const Json::Document& Settings;
			std::string_view AssetPath;
			std::vector<std::string>& Warnings;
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

		uint32_t BytesPerTexelOf(TextureFormat format)
		{
			return Texture2D::BytesPerTexel(format);
		}

		// One texel of a stored level as a float in [0, 1]: the sRGB transfer
		// function is undone for colour data, so the whole chain can average in
		// linear space (section 4.4.2 step 6).
		std::vector<float> ToWorkingSpace(const std::vector<uint8_t>& level, TextureFormat format, TextureUsage usage)
		{
			const bool sixteenBit = BytesPerTexelOf(format) == 8;
			// Four floats per texel, however the source is stored.
			const size_t texels = level.size() / (sixteenBit ? 8u : 4u);
			std::vector<float> working(texels * 4);
			for (size_t index = 0; index < texels; ++index)
			{
				for (uint32_t channel = 0; channel < 4; ++channel)
				{
					float value = 0.0f;
					if (sixteenBit)
					{
						uint16_t sample = 0;
						const size_t offset = index * 8u + static_cast<size_t>(channel) * 2u;
						std::memcpy(&sample, level.data() + offset, sizeof(sample));
						value = static_cast<float>(sample) / 65535.0f;
					}
					else
					{
						value = static_cast<float>(level[index * 4 + channel]) / 255.0f;
					}
					if (usage == TextureUsage::Color && !sixteenBit) value = TextureImporter::SrgbToLinear(value);
					working[index * 4 + channel] = value;
				}
			}
			return working;
		}

		// The same texels back into storage.
		std::vector<uint8_t> FromWorkingSpace(const std::vector<float>& working, TextureFormat format, TextureUsage usage)
		{
			const bool sixteenBit = BytesPerTexelOf(format) == 8;
			std::vector<uint8_t> level(working.size() * (sixteenBit ? 2u : 1u));
			for (size_t index = 0; index < working.size() / 4; ++index)
			{
				for (uint32_t channel = 0; channel < 4; ++channel)
				{
					float value = working[index * 4 + channel];
					if (usage == TextureUsage::Color && !sixteenBit) value = TextureImporter::LinearToSrgb(value);
					if (sixteenBit)
					{
						const uint16_t sample = static_cast<uint16_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 65535.0f));
						const size_t offset = index * 8u + static_cast<size_t>(channel) * 2u;
						std::memcpy(level.data() + offset, &sample, sizeof(sample));
					}
					else
					{
						level[index * 4 + channel] = static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
					}
				}
			}
			return level;
		}

		// Section 4.4.2 step 6's box filter: destination texel (x, y) averages
		// the source texels (2x..2x+1, 2y..2y+1), clamped to the source extent
		// so an odd size averages fewer texels. Colour data averages in linear
		// space, data averages raw values and a normal map renormalises.
		std::vector<float> AverageLevel(const std::vector<float>& source, uint32_t sourceWidth, uint32_t sourceHeight,
			uint32_t destinationWidth, uint32_t destinationHeight, TextureUsage usage)
		{
			std::vector<float> destination(static_cast<size_t>(destinationWidth) * destinationHeight * 4, 0.0f);
			for (uint32_t y = 0; y < destinationHeight; ++y)
			{
				for (uint32_t x = 0; x < destinationWidth; ++x)
				{
					const size_t target = (static_cast<size_t>(y) * destinationWidth + x) * 4;

					if (usage == TextureUsage::NormalMap)
					{
						// n = rgb * 2 - 1, average, renormalise, re-encode.
						glm::vec3 normal(0.0f);
						float alphaSum = 0.0f;
						uint32_t count = 0;
						for (uint32_t offsetY = 0; offsetY < 2; ++offsetY)
						{
							for (uint32_t offsetX = 0; offsetX < 2; ++offsetX)
							{
								const uint32_t sx = x * 2 + offsetX;
								const uint32_t sy = y * 2 + offsetY;
								if (sx >= sourceWidth || sy >= sourceHeight) continue;
								const size_t src = (static_cast<size_t>(sy) * sourceWidth + sx) * 4;
								normal +=
									glm::vec3(source[src] * 2.0f - 1.0f, source[src + 1] * 2.0f - 1.0f, source[src + 2] * 2.0f - 1.0f);
								alphaSum += source[src + 3];
								++count;
							}
						}
						if (count == 0) continue;
						normal /= static_cast<float>(count);
						const float length = glm::length(normal);
						if (length > 0.0f) normal /= length;
						destination[target] = std::clamp(normal.x * 0.5f + 0.5f, 0.0f, 1.0f);
						destination[target + 1] = std::clamp(normal.y * 0.5f + 0.5f, 0.0f, 1.0f);
						destination[target + 2] = std::clamp(normal.z * 0.5f + 0.5f, 0.0f, 1.0f);
						destination[target + 3] = std::clamp(alphaSum / static_cast<float>(count), 0.0f, 1.0f);
						continue;
					}

					for (uint32_t channel = 0; channel < 4; ++channel)
					{
						float sum = 0.0f;
						uint32_t count = 0;
						for (uint32_t offsetY = 0; offsetY < 2; ++offsetY)
						{
							for (uint32_t offsetX = 0; offsetX < 2; ++offsetX)
							{
								const uint32_t sx = x * 2 + offsetX;
								const uint32_t sy = y * 2 + offsetY;
								if (sx >= sourceWidth || sy >= sourceHeight) continue;
								sum += source[(static_cast<size_t>(sy) * sourceWidth + sx) * 4 + channel];
								++count;
							}
						}
						destination[target + channel] = count > 0 ? sum / static_cast<float>(count) : 0.0f;
					}
				}
			}
			return destination;
		}
	} // namespace

	TextureUsage ResolveUsageFromName(std::string_view fileStem)
	{
		std::string lower(fileStem.begin(), fileStem.end());
		std::transform(
			lower.begin(), lower.end(), lower.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });

		// Section 4.4.2 step 2's suffix lists.
		static const std::vector<std::string_view> NormalSuffixes = { "_n", "_nrm", "_normal", "_normalgl" };
		static const std::vector<std::string_view> DataSuffixes = { "_rough", "_roughness", "_metal", "_metallic", "_mr", "_orm", "_arm",
			"_ao", "_occlusion", "_mask", "_height", "_disp", "_displacement", "_spec", "_gloss" };
		if (EndsWithAny(lower, NormalSuffixes)) return TextureUsage::NormalMap;
		if (EndsWithAny(lower, DataSuffixes)) return TextureUsage::Data;
		return TextureUsage::Color;
	}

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

	float TextureImporter::SrgbToLinear(float value)
	{
		// Section 4.4.2 step 6's piecewise function.
		if (value <= 0.04045f) return value / 12.92f;
		return std::pow((value + 0.055f) / 1.055f, 2.4f);
	}

	float TextureImporter::LinearToSrgb(float linear)
	{
		const float clamped = std::clamp(linear, 0.0f, 1.0f);
		if (clamped <= 0.0031308f) return clamped * 12.92f;
		return 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
	}

	Result<ImportResult> TextureImporter::Import(const ImportContext& context)
	{
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (!source.IsOk()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		std::vector<std::string> warnings;
		const TextureSettings settings = ReadSettings(context.Settings, context.AssetsRelativePath, warnings);
		for (const std::string& warning : warnings)
		{
			BS_CORE_WARN_TAG("Asset", "'{}' {}", context.AssetsRelativePath, warning);
		}

		// Step 1: what stb sees.
		int infoChannels = 0;
		const int infoWidth =
			stbi_info_from_memory(source.GetValue().data(), static_cast<int>(source.GetValue().size()), &infoChannels, nullptr, nullptr);
		if (infoWidth <= 0) return MakeError(ErrorCode::UnsupportedFormat, "stb cannot read the image: {}", stbi_failure_reason());
		const bool is16Bit = stbi_is_16_bit_from_memory(source.GetValue().data(), static_cast<int>(source.GetValue().size())) == 1;

		// Step 2: resolve Auto from the file name.
		const TextureUsage usage =
			settings.Usage == TextureUsage::Auto ? ResolveUsageFromName(FileSystem::ToUtf8(context.SourcePath.stem())) : settings.Usage;
		const bool isColor = usage == TextureUsage::Color;

		// Step 3: decode. A 16-bit source stays 16-bit for data and normal
		// maps; colour data is decoded to 8 bits.
		int width = 0;
		int height = 0;
		std::vector<uint8_t> pixels;
		bool sixteenBit = false;
		if (is16Bit && !isColor)
		{
			// stb hands back 16-bit samples through its own typedef.
			stbi_us* decoded =
				stbi_load_16_from_memory(source.GetValue().data(), static_cast<int>(source.GetValue().size()), &width, &height, nullptr, 4);
			if (decoded == nullptr)
				return MakeError(ErrorCode::UnsupportedFormat, "stb cannot decode the image: {}", stbi_failure_reason());
			sixteenBit = true;
			const uint8_t* bytes = reinterpret_cast<const uint8_t*>(decoded);
			pixels.assign(bytes, bytes + static_cast<size_t>(width) * height * 8);
			stbi_image_free(decoded);
		}
		else
		{
			unsigned char* decoded =
				stbi_load_from_memory(source.GetValue().data(), static_cast<int>(source.GetValue().size()), &width, &height, nullptr, 4);
			if (decoded == nullptr)
				return MakeError(ErrorCode::UnsupportedFormat, "stb cannot decode the image: {}", stbi_failure_reason());
			pixels.assign(decoded, decoded + static_cast<size_t>(width) * height * 4);
			stbi_image_free(decoded);
		}

		// Level 0's size: what MaxSize leaves behind is the base of the chain.
		uint32_t baseWidth = static_cast<uint32_t>(width);
		uint32_t baseHeight = static_cast<uint32_t>(height);

		const TextureFormat format = sixteenBit ? TextureFormat::Rgba16Unorm
			: isColor                           ? TextureFormat::Rgba8Srgb
												: TextureFormat::Rgba8Unorm;

		uint32_t currentWidth = static_cast<uint32_t>(width);
		uint32_t currentHeight = static_cast<uint32_t>(height);

		// Step 5: MaxSize, halved with the box filter of step 6.
		std::vector<float> working = ToWorkingSpace(pixels, format, usage);
		while (std::max(currentWidth, currentHeight) > settings.MaxSize)
		{
			const uint32_t nextWidth = std::max(1u, currentWidth / 2);
			const uint32_t nextHeight = std::max(1u, currentHeight / 2);
			working = AverageLevel(working, currentWidth, currentHeight, nextWidth, nextHeight, usage);
			currentWidth = nextWidth;
			currentHeight = nextHeight;
			// Level 0 is the decoded source unless MaxSize forced a downscale,
			// in which case the downscaled image is level 0.
			pixels = FromWorkingSpace(working, format, usage);
		}

		// Step 6: the chain down to 1x1.
		std::vector<std::vector<uint8_t>> mips;
		mips.push_back(pixels);
		std::vector<float> levelWorking = working;
		while ((currentWidth > 1 || currentHeight > 1) && settings.GenerateMips)
		{
			const uint32_t nextWidth = std::max(1u, currentWidth / 2);
			const uint32_t nextHeight = std::max(1u, currentHeight / 2);
			levelWorking = AverageLevel(levelWorking, currentWidth, currentHeight, nextWidth, nextHeight, usage);
			mips.push_back(FromWorkingSpace(levelWorking, format, usage));
			currentWidth = nextWidth;
			currentHeight = nextHeight;
			if (context.CancelRequested != nullptr && context.CancelRequested->load())
				return MakeError(ErrorCode::Cancelled, "the import was cancelled");
		}

		// Steps 4 and 7: the format and the sampler come from the settings.
		SamplerSettings sampler;
		sampler.Filter = settings.Filter;
		sampler.MaxAnisotropy = settings.MaxAnisotropy;
		sampler.WrapU = settings.WrapU;
		sampler.WrapV = settings.WrapV;

		// The blob carries no handle (section 4.6.2's header is magic, version,
		// type and flags), so the temporary object only describes the pixels.
		Texture2D texture;
		texture.SetPixels(baseWidth, baseHeight, format, static_cast<uint32_t>(mips.size()), sampler);
		texture.SetMips(std::move(mips));

		// Step 8: the blob (section 4.6.2's ETEX).
		Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(texture);
		if (!blob.IsOk()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

		ImportResult result;
		result.Blob = std::move(blob).GetValue();
		result.Warnings = std::move(warnings);
		return result;
	}
} // namespace Basalt::Editor
