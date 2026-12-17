#include "Basalt/Asset/AssetSerializer.h"

#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Math/CubeMap.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Renderer/CubeReadback.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/TextureGpu.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Serialization/BinaryStream.h"
#include "Basalt/Serialization/JsonMigrations.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The material format's version, registered before main the way
		// 03-CoreSystems.md section 3.11.2 asks for, and the way SceneSerializer
		// registers "Scene": a version set later -- by a test that installs its own
		// chain -- has to win. Version 1 has no migration steps yet.
		[[maybe_unused]] const bool MaterialFormatRegistered = []
		{
			JsonMigrations::SetCurrentVersion(MaterialFileFormat, AssetBlobVersion);
			return true;
		}();

		// Refuse what a corrupt header cannot legitimately claim, rather than
		// allocating what it asks for.
		constexpr uint32_t MaxBlobJsonBytes = 512u * 1024u * 1024u;
		constexpr uint32_t MaxBlobSourceBytes = 64u * 1024u * 1024u;
		constexpr uint32_t MaxBlobScriptErrors = 64u * 1024u;
		constexpr uint32_t MaxBlobVertices = 64u * 1024u * 1024u;
		constexpr uint32_t MaxBlobIndices = 128u * 1024u * 1024u;
		constexpr uint32_t MaxBlobSubmeshes = 64u * 1024u;
		// A charset is Ascii or Latin1 (04-AssetSystem.md section 4.4.1), so a
		// real font has well under 256 glyphs; the ceiling only stops a corrupt
		// header from asking for an absurd allocation.
		constexpr uint32_t MaxBlobGlyphs = 1u << 20;
		constexpr uint32_t MaxBlobKerningPairs = 4u * 1024u * 1024u;
		// AtlasMaxSize tops out at 4096 (section 4.4.1).
		constexpr uint64_t MaxBlobAtlasBytes = 4096ull * 4096ull;

		// The 16-byte common header (04 section 4.6.2).
		void WriteHeader(BinaryStreamWriter& writer, const char (&magic)[4], AssetType type)
		{
			writer.WriteBytes(std::span(reinterpret_cast<const uint8_t*>(magic), 4));
			writer.Write<uint32_t>(AssetBlobVersion);
			writer.Write<uint32_t>(static_cast<uint32_t>(type));
			writer.Write<uint32_t>(0);
		}

		// Reads and validates the common header. A blob holding a different
		// type than the caller asked for is refused instead of misread.
		Result<void> ReadHeader(BinaryStreamReader& reader, const char (&expectedMagic)[4], AssetType expected)
		{
			char magic[4] = {};
			for (char& byte : magic)
				byte = static_cast<char>(reader.Read<uint8_t>());
			const uint32_t version = reader.Read<uint32_t>();
			const uint32_t typeValue = reader.Read<uint32_t>();
			const uint32_t flags = reader.Read<uint32_t>();
			if (!reader.IsOk()) return MakeError(ErrorCode::CorruptAsset, "blob is shorter than a header");
			if (std::memcmp(magic, expectedMagic, 4) != 0)
				return MakeError(
					ErrorCode::CorruptAsset, "blob magic is <{:.4s}>, not <{:.4s}>", std::string(magic, 4), std::string(expectedMagic, 4));
			if (version > AssetBlobVersion)
				return MakeError(ErrorCode::VersionTooNew, "blob format version {} is newer than this build", version);
			if (typeValue != static_cast<uint32_t>(expected))
				return MakeError(
					ErrorCode::CorruptAsset, "blob holds asset type {}, asked for {}", typeValue, static_cast<uint32_t>(expected));
			if (flags != 0) return MakeError(ErrorCode::CorruptAsset, "blob header has non-zero reserved flags");
			return {};
		}

		// The u16- and u32-length-prefixed strings of section 4.6.2. The
		// reader refuses a length that runs past the end of the blob instead
		// of allocating what a corrupt header claims.
		void WriteShortString(BinaryStreamWriter& writer, std::string_view text)
		{
			writer.Write<uint16_t>(static_cast<uint16_t>(text.size()));
			writer.WriteBytes(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		}

		Result<std::string> ReadShortString(BinaryStreamReader& reader, std::span<const uint8_t> blob, std::string_view what)
		{
			const uint16_t length = reader.Read<uint16_t>();
			if (!reader.IsOk()) return MakeError(ErrorCode::CorruptAsset, "blob ends inside the {} length", what);
			if (length > reader.GetRemaining()) return MakeError(ErrorCode::CorruptAsset, "blob ends inside the {} text", what);
			std::string text;
			text.resize(length);
			if (length > 0) std::memcpy(text.data(), blob.data() + reader.GetPosition(), length);
			reader.Skip(length);
			return text;
		}

		// A JSON document as a u32 byte length plus its bytes (04 section
		// 4.6.2, the EMAT/EPFB/ESCN row).
		void WriteJson(BinaryStreamWriter& writer, const Json::Document& document)
		{
			const std::string text = Json::DumpCompact(document);
			writer.Write<uint32_t>(static_cast<uint32_t>(text.size()));
			writer.WriteBytes(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		}

		Result<Json::Document> ReadJson(BinaryStreamReader& reader, std::span<const uint8_t> blob)
		{
			const uint32_t length = reader.Read<uint32_t>();
			if (!reader.IsOk() || length > MaxBlobJsonBytes) return MakeError(ErrorCode::CorruptAsset, "blob ends inside the JSON length");
			if (length > reader.GetRemaining()) return MakeError(ErrorCode::CorruptAsset, "blob ends inside the JSON text");
			std::string text;
			text.resize(length);
			if (length > 0) std::memcpy(text.data(), blob.data() + reader.GetPosition(), length);
			reader.Skip(length);
			return Json::Parse(text, "pak blob");
		}

		std::vector<uint8_t> Uint32Bytes(std::span<const uint32_t> values)
		{
			std::vector<uint8_t> bytes(values.size() * sizeof(uint32_t));
			if (!values.empty()) std::memcpy(bytes.data(), values.data(), bytes.size());
			return bytes;
		}

		// The material document of a .mat file and of its EMAT blob alike: 04
		// section 4.2.2 names every field, section 4.6.2 stores the file content
		// and 03 section 3.11.3 writes an enum as its name. "Format" and
		// "Version" come first because JsonMigrations::Upgrade reads them.
		Json::Document MaterialToJson(const MaterialParameters& parameters)
		{
			Json::Document document;
			document["Format"] = MaterialFileFormat;
			document["Version"] = AssetBlobVersion;

			document["Shading"] = Json::FromEnum(parameters.Shading);
			document["BaseColor"] = Json::FromVec4(parameters.BaseColor);
			document["BaseColorMap"] = Json::FromUUID(parameters.BaseColorMap);
			document["Metallic"] = Json::FromFloat(parameters.Metallic);
			document["Roughness"] = Json::FromFloat(parameters.Roughness);
			document["MetallicRoughnessMap"] = Json::FromUUID(parameters.MetallicRoughnessMap);
			document["NormalMap"] = Json::FromUUID(parameters.NormalMap);
			document["NormalScale"] = Json::FromFloat(parameters.NormalScale);
			document["OcclusionMap"] = Json::FromUUID(parameters.OcclusionMap);
			document["OcclusionStrength"] = Json::FromFloat(parameters.OcclusionStrength);
			document["Emissive"] = Json::FromVec3(parameters.Emissive);
			document["EmissiveStrength"] = Json::FromFloat(parameters.EmissiveStrength);
			document["EmissiveMap"] = Json::FromUUID(parameters.EmissiveMap);
			// The field is Alpha; its key is "AlphaMode" (04 section 4.2.2).
			document["AlphaMode"] = Json::FromEnum(parameters.Alpha);
			document["AlphaCutoff"] = Json::FromFloat(parameters.AlphaCutoff);
			document["DoubleSided"] = parameters.DoubleSided;
			document["UVOffset"] = Json::FromVec2(parameters.UVOffset);
			document["UVScale"] = Json::FromVec2(parameters.UVScale);
			document["UVRotation"] = Json::FromFloat(parameters.UVRotation);
			return document;
		}

		// Fills a MaterialParameters from the document. A field the document
		// omits keeps its default, so a hand-written or agent-written file only
		// spells out what it cares about; a field that is present but malformed
		// is CorruptAsset. The caller reports the keys it does not know.
		Result<MaterialParameters> MaterialFromJson(const Json::Document& document)
		{
			if (!document.is_object()) return MakeError(ErrorCode::CorruptAsset, "a material document is not a JSON object");
			MaterialParameters parameters;

			auto readFloat = [&document](std::string_view key, float& target) -> Result<void>
			{
				if (!document.contains(key)) return {};
				const std::string path = std::string("/") + std::string(key);
				const Result<float> value = Json::ToFloat(document[key], path);
				if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
				target = value.GetValue();
				return {};
			};
			auto readVector = [&document](std::string_view key, auto& target) -> Result<void>
			{
				if (!document.contains(key) || document[key].is_null()) return {};
				const std::string path = std::string("/") + std::string(key);
				using Vec = std::decay_t<decltype(target)>;
				if constexpr (std::is_same_v<Vec, glm::vec2>)
				{
					const Result<glm::vec2> value = Json::ToVec2(document[key], path);
					if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
					target = value.GetValue();
				}
				else
				{
					const Result<glm::vec3> value = Json::ToVec3(document[key], path);
					if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
					target = value.GetValue();
				}
				return {};
			};
			auto readUuid = [&document](std::string_view key, AssetHandle& target) -> Result<void>
			{
				if (!document.contains(key) || document[key].is_null()) return {};
				const std::string path = std::string("/") + std::string(key);
				const Result<UUID> value = Json::ToUUID(document[key], path);
				if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
				target = value.GetValue();
				return {};
			};
			auto readBool = [&document](std::string_view key, bool& target) -> Result<void>
			{
				if (!document.contains(key)) return {};
				const std::string path = std::string("/") + std::string(key);
				const Result<bool> value = Json::ToBool(document[key], path);
				if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
				target = value.GetValue();
				return {};
			};
			auto readShading = [&document, &parameters]() -> Result<void>
			{
				if (!document.contains("Shading")) return {};
				const Result<ShadingModel> value = Json::ToEnum<ShadingModel>(document["Shading"], "/Shading");
				if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
				parameters.Shading = value.GetValue();
				return {};
			};
			auto readAlpha = [&document, &parameters]() -> Result<void>
			{
				if (!document.contains("AlphaMode")) return {};
				const Result<AlphaMode> value = Json::ToEnum<AlphaMode>(document["AlphaMode"], "/AlphaMode");
				if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
				parameters.Alpha = value.GetValue();
				return {};
			};

			auto readBaseColor = [&document, &parameters]() -> Result<void>
			{
				if (!document.contains("BaseColor")) return {};
				const Result<glm::vec4> value = Json::ToVec4(document["BaseColor"], "/BaseColor");
				if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
				parameters.BaseColor = value.GetValue();
				return {};
			};

			const Result<void> failed = [&]() -> Result<void>
			{
				if (const Result<void> inner = readShading(); inner.IsError()) return inner;
				if (const Result<void> inner = readBaseColor(); inner.IsError()) return inner;
				if (const Result<void> inner = readUuid("BaseColorMap", parameters.BaseColorMap); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("Metallic", parameters.Metallic); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("Roughness", parameters.Roughness); inner.IsError()) return inner;
				if (const Result<void> inner = readUuid("MetallicRoughnessMap", parameters.MetallicRoughnessMap); inner.IsError())
					return inner;
				if (const Result<void> inner = readUuid("NormalMap", parameters.NormalMap); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("NormalScale", parameters.NormalScale); inner.IsError()) return inner;
				if (const Result<void> inner = readUuid("OcclusionMap", parameters.OcclusionMap); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("OcclusionStrength", parameters.OcclusionStrength); inner.IsError()) return inner;
				if (const Result<void> inner = readVector("Emissive", parameters.Emissive); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("EmissiveStrength", parameters.EmissiveStrength); inner.IsError()) return inner;
				if (const Result<void> inner = readUuid("EmissiveMap", parameters.EmissiveMap); inner.IsError()) return inner;
				if (const Result<void> inner = readAlpha(); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("AlphaCutoff", parameters.AlphaCutoff); inner.IsError()) return inner;
				if (const Result<void> inner = readBool("DoubleSided", parameters.DoubleSided); inner.IsError()) return inner;
				if (const Result<void> inner = readVector("UVOffset", parameters.UVOffset); inner.IsError()) return inner;
				if (const Result<void> inner = readVector("UVScale", parameters.UVScale); inner.IsError()) return inner;
				if (const Result<void> inner = readFloat("UVRotation", parameters.UVRotation); inner.IsError()) return inner;
				return {};
			}();
			if (failed.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", failed.GetError().Message);
			return parameters;
		}

		// The prefab root (05 section 5.6.1): the one entity without a
		// Parent, or "Root" when the document says so.
		UUID PrefabRootFrom(const Json::Document& document)
		{
			UUID root = UUID(0);
			if (document.contains("Root"))
			{
				const Result<UUID> stated = Json::ToUUID(document["Root"], "/Root");
				if (stated.IsOk()) root = stated.GetValue();
			}
			if (document.contains("Entities") && document["Entities"].is_array())
			{
				for (const Json::Document& entity : document["Entities"])
				{
					if (!entity.is_object() || entity.contains("Parent")) continue;
					const Result<UUID> id = Json::ToUUID(entity, "/Entities/ID");
					if (!id.IsOk()) continue;
					// "Root" wins when both are present and the document is
					// self-consistent, which is the only case that matters.
					if (!root.IsValid()) root = id.GetValue();
				}
			}
			return root;
		}

		// The property schema as the array of 04 section 4.6.2 spells it.
		Json::Document PropertiesToJson(const std::vector<ScriptPropertyDesc>& properties)
		{
			Json::Document array = Json::Document::array();
			for (const ScriptPropertyDesc& property : properties)
			{
				Json::Document entry;
				entry["Name"] = property.Name;
				entry["Type"] = static_cast<uint32_t>(property.Type);
				entry["Default"] = property.Default;
				if (property.Min.has_value()) entry["Min"] = *property.Min;
				if (property.Max.has_value()) entry["Max"] = *property.Max;
				if (!property.EnumValues.empty()) entry["Values"] = property.EnumValues;
				if (!property.Tooltip.empty()) entry["Tooltip"] = property.Tooltip;
				array.push_back(std::move(entry));
			}
			return array;
		}

		Result<std::vector<ScriptPropertyDesc>> PropertiesFromJson(const Json::Document& array)
		{
			std::vector<ScriptPropertyDesc> properties;
			if (!array.is_array()) return MakeError(ErrorCode::CorruptAsset, "script blob has no property array");
			for (const Json::Document& entry : array)
			{
				ScriptPropertyDesc property;
				if (!entry.contains("Name")) return MakeError(ErrorCode::CorruptAsset, "a script property has no name");
				const Result<std::string> name = Json::ToString(entry["Name"], "/Properties/Name");
				if (name.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", name.GetError().Message);
				property.Name = name.GetValue();
				if (!entry.contains("Type")) return MakeError(ErrorCode::CorruptAsset, "a script property has no type");
				const Result<uint32_t> type = Json::ToUInt32(entry["Type"], "/Properties/Type");
				if (type.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", type.GetError().Message);
				if (type.GetValue() > static_cast<uint32_t>(ScriptPropertyType::EnvironmentMap))
					return MakeError(ErrorCode::CorruptAsset, "script blob has an unknown property type");
				property.Type = static_cast<ScriptPropertyType>(type.GetValue());
				if (entry.contains("Default")) property.Default = entry["Default"];
				if (entry.contains("Min"))
				{
					const Result<float> value = Json::ToFloat(entry["Min"], "/Properties/Min");
					if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
					property.Min = value.GetValue();
				}
				if (entry.contains("Max"))
				{
					const Result<float> value = Json::ToFloat(entry["Max"], "/Properties/Max");
					if (value.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", value.GetError().Message);
					property.Max = value.GetValue();
				}
				if (entry.contains("Values") && entry["Values"].is_array())
				{
					for (const Json::Document& value : entry["Values"])
					{
						const Result<std::string> text = Json::ToString(value, "/Properties/Values");
						if (text.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", text.GetError().Message);
						property.EnumValues.push_back(text.GetValue());
					}
				}
				if (entry.contains("Tooltip"))
				{
					const Result<std::string> text = Json::ToString(entry["Tooltip"], "/Properties/Tooltip");
					if (text.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", text.GetError().Message);
					property.Tooltip = text.GetValue();
				}
				properties.push_back(std::move(property));
			}
			return properties;
		}

		// Reads `count` floats out of the blob at the reader's position. The
		// bounds check happens before the copy, so a corrupt count cannot make
		// the loader read past the end of the blob.
		Result<std::vector<float>> ReadFloats(
			BinaryStreamReader& reader, std::span<const uint8_t> blob, size_t count, std::string_view what)
		{
			const size_t bytes = count * sizeof(float);
			if (bytes > reader.GetRemaining()) return MakeError(ErrorCode::CorruptAsset, "{}", what);
			std::vector<float> values(count);
			if (count > 0) std::memcpy(values.data(), blob.data() + reader.GetPosition(), bytes);
			reader.Skip(bytes);
			return values;
		}

		Result<std::vector<uint32_t>> ReadUInt32s(
			BinaryStreamReader& reader, std::span<const uint8_t> blob, size_t count, std::string_view what)
		{
			const size_t bytes = count * sizeof(uint32_t);
			if (bytes > reader.GetRemaining()) return MakeError(ErrorCode::CorruptAsset, "{}", what);
			std::vector<uint32_t> values(count);
			if (count > 0) std::memcpy(values.data(), blob.data() + reader.GetPosition(), bytes);
			reader.Skip(bytes);
			return values;
		}
	} // namespace

	Json::Document AssetSerializer::MaterialDocument(const MaterialParameters& parameters)
	{
		return MaterialToJson(parameters);
	}

	Result<MaterialParameters> AssetSerializer::MaterialParametersFrom(const Json::Document& document)
	{
		return MaterialFromJson(document);
	}

	Result<std::vector<uint8_t>> AssetSerializer::Serialize(const Asset& asset, GraphicsDevice* device)
	{
		BinaryStreamWriter writer;
		switch (asset.GetAssetType())
		{
			case AssetType::Material:
			{
				const auto& material = static_cast<const Material&>(asset);
				WriteHeader(writer, BlobMagicMaterial, AssetType::Material);
				WriteJson(writer, MaterialToJson(material.GetParameters()));
				return writer.GetBuffer();
			}
			case AssetType::Prefab:
			{
				const auto& prefab = static_cast<const Prefab&>(asset);
				WriteHeader(writer, BlobMagicPrefab, AssetType::Prefab);
				WriteJson(writer, prefab.GetDocument());
				return writer.GetBuffer();
			}
			case AssetType::Scene:
			{
				const auto& scene = static_cast<const SceneAsset&>(asset);
				WriteHeader(writer, BlobMagicScene, AssetType::Scene);
				WriteJson(writer, scene.GetDocument());
				return writer.GetBuffer();
			}
			case AssetType::Script:
			{
				const auto& script = static_cast<const ScriptAsset&>(asset);
				WriteHeader(writer, BlobMagicScript, AssetType::Script);
				WriteShortString(writer, script.GetChunkName());
				writer.WriteString(script.GetSource());
				const std::vector<ScriptError>& errors = script.GetErrors();
				writer.Write<uint32_t>(static_cast<uint32_t>(errors.size()));
				for (const ScriptError& error : errors)
				{
					writer.Write<uint32_t>(error.Line);
					WriteShortString(writer, error.Message);
				}
				WriteJson(writer, PropertiesToJson(script.GetProperties()));
				return writer.GetBuffer();
			}
			case AssetType::AudioClip:
			{
				const auto& clip = static_cast<const AudioClip&>(asset);
				WriteHeader(writer, BlobMagicAudioClip, AssetType::AudioClip);
				writer.Write<uint8_t>(static_cast<uint8_t>(clip.GetMode()));
				writer.Write<uint8_t>(static_cast<uint8_t>(clip.GetChannels()));
				writer.Write<uint16_t>(0);
				writer.Write<uint32_t>(clip.GetSampleRate());
				writer.Write<float>(clip.GetDuration());
				WriteShortString(writer, clip.GetVfsPath());
				return writer.GetBuffer();
			}
			case AssetType::Texture2D:
			{
				const Texture2D& texture = static_cast<const Texture2D&>(asset);
				const std::vector<std::vector<uint8_t>>& mips = texture.GetMips();
				// Section 4.6.2's ETEX: the sampler first, then every mip with
				// its size and a byte size the reader checks.
				WriteHeader(writer, BlobMagicTexture, AssetType::Texture2D);
				writer.Write<uint32_t>(texture.GetWidth());
				writer.Write<uint32_t>(texture.GetHeight());
				writer.Write<uint32_t>(static_cast<uint32_t>(mips.size()));
				writer.Write<uint32_t>(static_cast<uint32_t>(texture.GetFormat()));
				writer.Write<uint8_t>(static_cast<uint8_t>(texture.GetSamplerSettings().Filter));
				writer.Write<uint8_t>(static_cast<uint8_t>(texture.GetSamplerSettings().WrapU));
				writer.Write<uint8_t>(static_cast<uint8_t>(texture.GetSamplerSettings().WrapV));
				writer.Write<uint8_t>(texture.GetSamplerSettings().MaxAnisotropy);
				writer.Write<uint32_t>(0); // Reserved.

				const uint32_t bytesPerTexel = Texture2D::BytesPerTexel(texture.GetFormat());
				if (bytesPerTexel == 0)
					return MakeError(
						ErrorCode::UnsupportedFormat, "texture format {} has no byte size", static_cast<uint32_t>(texture.GetFormat()));
				for (uint32_t level = 0; level < mips.size(); ++level)
				{
					const std::pair<uint32_t, uint32_t> size = texture.GetMipSize(level);
					writer.Write<uint32_t>(size.first);
					writer.Write<uint32_t>(size.second);
					const size_t expected = static_cast<size_t>(size.first) * size.second * bytesPerTexel;
					if (mips[level].size() != expected)
						return MakeError(ErrorCode::CorruptAsset, "texture mip {} holds {} bytes, expected {} for {}x{}", level,
							mips[level].size(), expected, size.first, size.second);
					writer.Write<uint64_t>(mips[level].size());
					writer.WriteBytes(mips[level]);
				}
				return writer.GetBuffer();
			}
			case AssetType::Font:
			{
				const auto& font = static_cast<const Font&>(asset);
				// Section 4.6.2's EFNT: the metrics, the two tables and then the
				// atlas itself.
				WriteHeader(writer, BlobMagicFont, AssetType::Font);
				writer.Write<float>(font.GetGlyphPixelSize());
				writer.Write<float>(font.GetSdfSpread());
				writer.Write<float>(font.GetLineHeight());
				writer.Write<float>(font.GetAscent());
				writer.Write<float>(font.GetDescent());
				writer.Write<uint32_t>(font.GetAtlasWidth());
				writer.Write<uint32_t>(font.GetAtlasHeight());
				writer.Write<uint32_t>(static_cast<uint32_t>(font.GetGlyphs().size()));
				writer.Write<uint32_t>(static_cast<uint32_t>(font.GetKerning().size()));
				for (const auto& [codepoint, glyph] : font.GetGlyphs())
				{
					writer.Write<uint32_t>(codepoint);
					writer.WriteVec4(glyph.AtlasUV);
					writer.WriteVec2(glyph.Size);
					writer.WriteVec2(glyph.Bearing);
					writer.Write<float>(glyph.Advance);
				}
				for (const auto& [key, amount] : font.GetKerning())
				{
					writer.Write<uint32_t>(static_cast<uint32_t>(key >> 32));
					writer.Write<uint32_t>(static_cast<uint32_t>(key & 0xFFFFFFFFu));
					writer.Write<float>(amount);
				}
				writer.WriteBytes(font.GetAtlasPixels());
				return writer.GetBuffer();
			}
			case AssetType::Mesh:
			{
				const auto& mesh = static_cast<const Mesh&>(asset);
				const std::vector<uint32_t>& indices = mesh.GetIndices();
				const std::vector<glm::vec3>& positions = mesh.GetPositions();
				const std::vector<VertexAttributes>& attributes = mesh.GetAttributes();
				const std::vector<Submesh>& submeshes = mesh.GetSubmeshes();
				const std::vector<AssetHandle>& materials = mesh.GetDefaultMaterials();

				WriteHeader(writer, BlobMagicMesh, AssetType::Mesh);
				writer.Write<uint32_t>(static_cast<uint32_t>(positions.size()));
				writer.Write<uint32_t>(static_cast<uint32_t>(indices.size()));
				writer.Write<uint32_t>(static_cast<uint32_t>(submeshes.size()));
				writer.Write<uint32_t>(0);
				writer.WriteVec3(mesh.GetBounds().Min);
				writer.WriteVec3(mesh.GetBounds().Max);
				for (size_t index = 0; index < submeshes.size(); ++index)
				{
					const Submesh& submesh = submeshes[index];
					writer.Write<uint32_t>(submesh.IndexOffset);
					writer.Write<uint32_t>(submesh.IndexCount);
					writer.Write<uint32_t>(submesh.VertexOffset);
					writer.Write<uint32_t>(submesh.VertexCount);
					writer.WriteVec3(submesh.LocalBounds.Min);
					writer.WriteVec3(submesh.LocalBounds.Max);
					// 0 means "the default lit material" (04 section 4.6.2).
					writer.Write<uint64_t>(index < materials.size() ? materials[index].GetValue() : 0);
					WriteShortString(writer, submesh.Name);
				}
				for (const glm::vec3& position : positions)
					writer.WriteVec3(position);
				for (const VertexAttributes& vertex : attributes)
				{
					writer.WriteVec3(vertex.Normal);
					writer.WriteVec4(vertex.Tangent);
					writer.WriteVec2(vertex.UV0);
				}
				writer.WriteBytes(Uint32Bytes(indices));
				return writer.GetBuffer();
			}
			case AssetType::EnvironmentMap:
			{
				const auto& environment = static_cast<const EnvironmentMap&>(asset);
				// Section 4.6.2's EENV. The two cubes are the only part of an
				// EnvironmentMap that exists nowhere on the CPU (section 4.2.2 gives
				// it no pixel field, unlike Texture2D's Mips), so this is the one
				// codec that needs a device: it reads them back through
				// Renderer/CubeReadback.h, converting to the RGBA16_FLOAT the blob
				// stores. Without one there is nothing to write.
				if (device == nullptr)
				{
					return MakeError(
						ErrorCode::InvalidState, "an environment map can only be cooked with a graphics device, its cubes live on the GPU");
				}
				const Result<std::vector<uint8_t>> radiance =
					ReadCubeRgba16(device, environment.GetRadianceCube(), environment.GetRadianceMipCount());
				if (radiance.IsError())
				{
					return MakeError(ErrorCode::InvalidState, "the radiance cube of {} could not be read back: {}",
						AssetHandleToString(asset.GetHandle()), radiance.GetError().Message);
				}
				const Result<std::vector<uint8_t>> prefiltered =
					ReadCubeRgba16(device, environment.GetPrefilteredCube(), environment.GetPrefilteredMipCount());
				if (prefiltered.IsError())
				{
					return MakeError(ErrorCode::InvalidState, "the prefiltered cube of {} could not be read back: {}",
						AssetHandleToString(asset.GetHandle()), prefiltered.GetError().Message);
				}

				WriteHeader(writer, BlobMagicEnvironment, AssetType::EnvironmentMap);
				writer.Write<uint32_t>(environment.GetRadianceSize());
				writer.Write<uint32_t>(environment.GetRadianceMipCount());
				writer.Write<uint32_t>(environment.GetPrefilteredSize());
				writer.Write<uint32_t>(environment.GetPrefilteredMipCount());
				for (const glm::vec3& coefficient : environment.GetSH9())
				{
					writer.WriteVec3(coefficient);
				}
				writer.WriteBytes(radiance.GetValue());
				writer.WriteBytes(prefiltered.GetValue());
				return writer.GetBuffer();
			}
			default:
				return MakeError(ErrorCode::UnsupportedFormat, "'{}' has no blob codec", AssetTypeToString(asset.GetAssetType()));
		}
	}

	Result<Ref<Asset>> AssetSerializer::Deserialize(
		AssetType type, AssetHandle handle, std::span<const uint8_t> blob, GraphicsDevice* device)
	{
		BinaryStreamReader reader(blob);
		// A loaded asset carries its CPU data and, when a device is given, its
		// GPU resource too: the three blob types the renderer owns are uploaded
		// here through their Renderer helpers (04 section 4.10, 06 section
		// 6.4.7). Without a device the asset stays CPU-only and its GPU handle is
		// null, which is what the headless and editor-import paths expect.
		switch (type)
		{
			case AssetType::Material:
			{
				if (const Result<void> header = ReadHeader(reader, BlobMagicMaterial, type); header.IsError())
				{
					return MakeError(ErrorCode::CorruptAsset, "{}", header.GetError().Message);
				}
				const Result<Json::Document> document = ReadJson(reader, blob);
				if (document.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", document.GetError().Message);
				const Result<MaterialParameters> parameters = MaterialFromJson(document.GetValue());
				if (parameters.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", parameters.GetError().Message);
				auto material = CreateRef<Material>();
				material->SetHandle(handle);
				material->SetParametersForLoad(parameters.GetValue());
				Ref<Asset> result = material;
				return result;
			}
			case AssetType::Prefab:
			{
				if (const Result<void> header = ReadHeader(reader, BlobMagicPrefab, type); header.IsError())
				{
					return MakeError(ErrorCode::CorruptAsset, "{}", header.GetError().Message);
				}
				const Result<Json::Document> document = ReadJson(reader, blob);
				if (document.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", document.GetError().Message);
				auto prefab = CreateRef<Prefab>();
				prefab->SetHandle(handle);
				prefab->SetData(document.GetValue(), PrefabRootFrom(document.GetValue()));
				Ref<Asset> result = prefab;
				return result;
			}
			case AssetType::Scene:
			{
				if (const Result<void> header = ReadHeader(reader, BlobMagicScene, type); header.IsError())
				{
					return MakeError(ErrorCode::CorruptAsset, "{}", header.GetError().Message);
				}
				const Result<Json::Document> document = ReadJson(reader, blob);
				if (document.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", document.GetError().Message);
				auto scene = CreateRef<SceneAsset>();
				scene->SetHandle(handle);
				scene->SetData(document.GetValue());
				Ref<Asset> result = scene;
				return result;
			}
			case AssetType::Script:
			{
				if (const Result<void> header = ReadHeader(reader, BlobMagicScript, type); header.IsError())
				{
					return MakeError(ErrorCode::CorruptAsset, "{}", header.GetError().Message);
				}
				const Result<std::string> chunk = ReadShortString(reader, blob, "chunk name");
				if (chunk.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", chunk.GetError().Message);
				const std::string source = reader.ReadString(MaxBlobSourceBytes);
				if (!reader.IsOk()) return MakeError(ErrorCode::CorruptAsset, "script blob ends inside its source");
				const uint32_t errorCount = reader.Read<uint32_t>();
				if (!reader.IsOk() || errorCount > MaxBlobScriptErrors)
					return MakeError(ErrorCode::CorruptAsset, "script blob claims too many errors");
				std::vector<ScriptError> errors;
				errors.reserve(errorCount);
				for (uint32_t index = 0; index < errorCount; ++index)
				{
					const uint32_t line = reader.Read<uint32_t>();
					const Result<std::string> message = ReadShortString(reader, blob, "error message");
					if (message.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", message.GetError().Message);
					errors.push_back(ScriptError{ line, message.GetValue() });
				}
				// The property schema is a JSON array, so it uses the same
				// u32-length framing as every other document in a blob.
				const Result<Json::Document> properties = ReadJson(reader, blob);
				if (properties.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", properties.GetError().Message);
				const Result<std::vector<ScriptPropertyDesc>> decoded = PropertiesFromJson(properties.GetValue());
				if (decoded.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", decoded.GetError().Message);
				auto script = CreateRef<ScriptAsset>();
				script->SetHandle(handle);
				script->SetData(source, chunk.GetValue(), decoded.GetValue(), std::move(errors));
				Ref<Asset> result = script;
				return result;
			}
			case AssetType::AudioClip:
			{
				if (const Result<void> header = ReadHeader(reader, BlobMagicAudioClip, type); header.IsError())
				{
					return MakeError(ErrorCode::CorruptAsset, "{}", header.GetError().Message);
				}
				const uint8_t mode = reader.Read<uint8_t>();
				const uint8_t channels = reader.Read<uint8_t>();
				const uint16_t reserved = reader.Read<uint16_t>();
				const uint32_t sampleRate = reader.Read<uint32_t>();
				const float duration = reader.Read<float>();
				const Result<std::string> path = ReadShortString(reader, blob, "clip path");
				if (!reader.IsOk() || path.IsError()) return MakeError(ErrorCode::CorruptAsset, "audio clip blob is truncated");
				if (reserved != 0) return MakeError(ErrorCode::CorruptAsset, "audio clip blob has a non-zero reserved field");
				if (mode > static_cast<uint8_t>(AudioClip::LoadMode::Stream))
					return MakeError(ErrorCode::CorruptAsset, "audio clip blob has an unknown load mode");
				if (channels == 0 || channels > 2) return MakeError(ErrorCode::CorruptAsset, "audio clip blob has an odd channel count");
				auto clip = CreateRef<AudioClip>();
				clip->SetHandle(handle);
				clip->SetData(path.GetValue(), static_cast<AudioClip::LoadMode>(mode), duration, channels, sampleRate);
				Ref<Asset> result = clip;
				return result;
			}
			case AssetType::Texture2D:
			{
				// Section 4.6.2's ETEX. Every length is checked against what is
				// left before a single byte is copied.
				const Result<void> header = ReadHeader(reader, BlobMagicTexture, AssetType::Texture2D);
				if (header.IsError())
					return MakeError(
						ErrorCode::CorruptAsset, "texture blob for {}: {}", AssetHandleToString(handle), header.GetError().Message);

				const uint32_t width = reader.Read<uint32_t>();
				const uint32_t height = reader.Read<uint32_t>();
				const uint32_t mipCount = reader.Read<uint32_t>();
				const uint32_t formatValue = reader.Read<uint32_t>();
				const uint8_t filter = reader.Read<uint8_t>();
				const uint8_t wrapU = reader.Read<uint8_t>();
				const uint8_t wrapV = reader.Read<uint8_t>();
				const uint8_t maxAnisotropy = reader.Read<uint8_t>();
				const uint32_t reserved = reader.Read<uint32_t>();
				if (!reader.IsOk())
					return MakeError(ErrorCode::CorruptAsset, "texture blob for {}: its header is truncated", AssetHandleToString(handle));
				if (reserved != 0)
					return MakeError(ErrorCode::CorruptAsset, "texture blob for {}: non-zero reserved field", AssetHandleToString(handle));
				if (width == 0 || height == 0 || mipCount == 0 || mipCount > 16)
					return MakeError(ErrorCode::CorruptAsset, "texture blob for {}: {}x{} with {} mips", AssetHandleToString(handle), width,
						height, mipCount);

				const TextureFormat format = static_cast<TextureFormat>(formatValue);
				const uint32_t bytesPerTexel = Texture2D::BytesPerTexel(format);
				if (bytesPerTexel == 0)
					return MakeError(
						ErrorCode::CorruptAsset, "texture blob for {}: unknown format {}", AssetHandleToString(handle), formatValue);

				SamplerSettings sampler;
				sampler.Filter = static_cast<TextureFilter>(filter);
				sampler.WrapU = static_cast<TextureWrap>(wrapU);
				sampler.WrapV = static_cast<TextureWrap>(wrapV);
				sampler.MaxAnisotropy = maxAnisotropy;

				std::vector<std::vector<uint8_t>> mips;
				mips.reserve(mipCount);
				for (uint32_t level = 0; level < mipCount; ++level)
				{
					const uint32_t mipWidth = reader.Read<uint32_t>();
					const uint32_t mipHeight = reader.Read<uint32_t>();
					const uint64_t byteSize = reader.Read<uint64_t>();
					if (!reader.IsOk())
						return MakeError(
							ErrorCode::CorruptAsset, "texture blob for {}: mip {} header is truncated", AssetHandleToString(handle), level);
					if (byteSize > reader.GetRemaining())
						return MakeError(
							ErrorCode::CorruptAsset, "texture blob for {}: mip {} runs past the end", AssetHandleToString(handle), level);
					const size_t expected = static_cast<size_t>(mipWidth) * mipHeight * bytesPerTexel;
					if (byteSize != expected)
						return MakeError(ErrorCode::CorruptAsset, "texture blob for {}: mip {} holds {} bytes, expected {}",
							AssetHandleToString(handle), level, byteSize, expected);
					mips.push_back(reader.ReadBytes(static_cast<size_t>(byteSize)));
				}
				if (!reader.IsAtEnd())
					return MakeError(ErrorCode::CorruptAsset, "texture blob for {} has trailing bytes", AssetHandleToString(handle));

				auto texture = CreateRef<Texture2D>();
				texture->SetHandle(handle);
				texture->SetPixels(width, height, format, mipCount, sampler);
				texture->SetMips(std::move(mips));
				if (device != nullptr)
				{
					if (const Result<void> uploaded = TextureGpu::Upload(*device, *texture); uploaded.IsError())
						return MakeError(
							ErrorCode::DeviceError, "texture upload for {}: {}", AssetHandleToString(handle), uploaded.GetError().Message);
				}
				Ref<Asset> result = texture;
				return result;
			}
			case AssetType::EnvironmentMap:
			{
				// Section 4.6.2's EENV. The counts are the contract the renderer
				// relies on (06-Renderer.md section 6.7.1), so both are checked
				// against what the sizes imply before a byte of cube data is read,
				// and each data block is checked against what is left.
				const Result<void> header = ReadHeader(reader, BlobMagicEnvironment, type);
				if (header.IsError())
					return MakeError(
						ErrorCode::CorruptAsset, "environment blob for {}: {}", AssetHandleToString(handle), header.GetError().Message);

				const uint32_t radianceSize = reader.Read<uint32_t>();
				const uint32_t radianceMipCount = reader.Read<uint32_t>();
				const uint32_t prefilteredSize = reader.Read<uint32_t>();
				const uint32_t prefilteredMipCount = reader.Read<uint32_t>();
				if (!reader.IsOk())
					return MakeError(
						ErrorCode::CorruptAsset, "environment blob for {}: its header is truncated", AssetHandleToString(handle));

				// A count the size does not imply is corrupt even when it is in range:
				// the renderer walks the chain by the count (06 section 6.7.1).
				const auto mipCountFor = [](uint32_t size, uint32_t subtract) -> uint32_t
				{
					if (size < 8u || (size & (size - 1u)) != 0u)
					{
						return 0u;
					}
					uint32_t exponent = 0;
					for (uint32_t value = size; value > 1u; value >>= 1)
					{
						++exponent;
					}
					return exponent >= subtract ? exponent - subtract : 0u;
				};
				if (radianceMipCount != mipCountFor(radianceSize, 0) + 1u || prefilteredMipCount != mipCountFor(prefilteredSize, 2))
				{
					return MakeError(ErrorCode::CorruptAsset,
						"environment blob for {}: radiance {} with {} mips and prefiltered {} with {} mips, which the sizes do not imply",
						AssetHandleToString(handle), radianceSize, radianceMipCount, prefilteredSize, prefilteredMipCount);
				}

				std::array<glm::vec3, 9> coefficients{};
				for (glm::vec3& coefficient : coefficients)
				{
					const float x = reader.Read<float>();
					const float y = reader.Read<float>();
					const float z = reader.Read<float>();
					if (!reader.IsOk())
						return MakeError(ErrorCode::CorruptAsset, "environment blob for {}: SH9 is truncated", AssetHandleToString(handle));
					coefficient = glm::vec3(x, y, z);
				}

				const auto cubeBytes = [](uint32_t faceSize, uint32_t mipCount) -> uint64_t
				{
					uint64_t total = 0;
					for (uint32_t level = 0; level < mipCount; ++level)
					{
						const uint64_t side = static_cast<uint64_t>(faceSize >> level);
						total += Math::CubeFaceCount * side * side * 8u;
					}
					return total;
				};
				const uint64_t radianceBytes = cubeBytes(radianceSize, radianceMipCount);
				const uint64_t prefilteredBytes = cubeBytes(prefilteredSize, prefilteredMipCount);
				if (radianceBytes > reader.GetRemaining())
					return MakeError(ErrorCode::CorruptAsset, "environment blob for {}: its radiance data needs {} bytes and {} are left",
						AssetHandleToString(handle), radianceBytes, reader.GetRemaining());

				// Both blocks are copied out before anything is created, so a blob
				// that runs into its own prefiltered data fails here rather than
				// leaving a half-built asset behind.
				const std::vector<uint8_t> radianceData = reader.ReadBytes(static_cast<size_t>(radianceBytes));
				if (prefilteredBytes > reader.GetRemaining())
					return MakeError(ErrorCode::CorruptAsset,
						"environment blob for {}: its prefiltered data needs {} bytes and {} are left", AssetHandleToString(handle),
						prefilteredBytes, reader.GetRemaining());
				const std::vector<uint8_t> prefilteredData = reader.ReadBytes(static_cast<size_t>(prefilteredBytes));
				if (!reader.IsAtEnd())
					return MakeError(ErrorCode::CorruptAsset, "environment blob for {} has trailing bytes", AssetHandleToString(handle));

				auto environment = CreateRef<EnvironmentMap>();
				environment->SetHandle(handle);
				environment->SetSizes(radianceSize, prefilteredSize);
				environment->SetSH9(coefficients);
				if (device != nullptr)
				{
					const std::string name = AssetHandleToString(handle);
					const Result<nvrhi::TextureHandle> radianceCube =
						TextureGpu::CreateCubeRgba16(*device, radianceSize, radianceMipCount, radianceData, name + "/Radiance");
					if (radianceCube.IsError())
						return MakeError(ErrorCode::DeviceError, "the radiance cube of {} could not be uploaded: {}", name,
							radianceCube.GetError().Message);
					const Result<nvrhi::TextureHandle> prefilteredCube =
						TextureGpu::CreateCubeRgba16(*device, prefilteredSize, prefilteredMipCount, prefilteredData, name + "/Prefiltered");
					if (prefilteredCube.IsError())
						return MakeError(ErrorCode::DeviceError, "the prefiltered cube of {} could not be uploaded: {}", name,
							prefilteredCube.GetError().Message);
					environment->SetCubes(radianceCube.GetValue().Get(), prefilteredCube.GetValue().Get());
				}
				Ref<Asset> result = environment;
				return result;
			}
			case AssetType::Font:
			{
				// Section 4.6.2's EFNT. Every count is checked against what is
				// left in the blob before a single glyph is read.
				const Result<void> header = ReadHeader(reader, BlobMagicFont, type);
				if (header.IsError())
					return MakeError(
						ErrorCode::CorruptAsset, "font blob for {}: {}", AssetHandleToString(handle), header.GetError().Message);

				const float glyphPixelSize = reader.Read<float>();
				const float sdfSpread = reader.Read<float>();
				const float lineHeight = reader.Read<float>();
				const float ascent = reader.Read<float>();
				const float descent = reader.Read<float>();
				const uint32_t atlasWidth = reader.Read<uint32_t>();
				const uint32_t atlasHeight = reader.Read<uint32_t>();
				const uint32_t glyphCount = reader.Read<uint32_t>();
				const uint32_t kerningCount = reader.Read<uint32_t>();
				if (!reader.IsOk())
					return MakeError(ErrorCode::CorruptAsset, "font blob for {}: its header is truncated", AssetHandleToString(handle));
				if (atlasWidth == 0 || atlasHeight == 0 || glyphCount > MaxBlobGlyphs || kerningCount > MaxBlobKerningPairs)
					return MakeError(ErrorCode::CorruptAsset, "font blob for {}: {}x{} with {} glyphs and {} kerning pairs",
						AssetHandleToString(handle), atlasWidth, atlasHeight, glyphCount, kerningCount);

				const uint64_t glyphBytes = static_cast<uint64_t>(glyphCount) * 40u;
				const uint64_t kerningBytes = static_cast<uint64_t>(kerningCount) * 12u;
				const uint64_t atlasBytes = static_cast<uint64_t>(atlasWidth) * atlasHeight;
				const uint64_t limit =
					MaxBlobAtlasBytes + static_cast<uint64_t>(MaxBlobGlyphs) * 40u + static_cast<uint64_t>(MaxBlobKerningPairs) * 12u;
				if (glyphBytes + kerningBytes + atlasBytes > limit)
					return MakeError(
						ErrorCode::CorruptAsset, "font blob for {} claims more data than a font can hold", AssetHandleToString(handle));

				auto font = CreateRef<Font>();
				font->SetHandle(handle);
				font->SetMetrics(glyphPixelSize, sdfSpread, lineHeight, ascent, descent);

				std::map<uint32_t, Glyph> glyphs;
				for (uint32_t index = 0; index < glyphCount; ++index)
				{
					Glyph glyph;
					glyph.Codepoint = reader.Read<uint32_t>();
					glyph.AtlasUV = reader.ReadVec4();
					glyph.Size = reader.ReadVec2();
					glyph.Bearing = reader.ReadVec2();
					glyph.Advance = reader.Read<float>();
					if (!reader.IsOk())
						return MakeError(
							ErrorCode::CorruptAsset, "font blob for {}: glyph {} runs past the end", AssetHandleToString(handle), index);
					glyphs.emplace(glyph.Codepoint, glyph);
				}

				std::map<uint64_t, float> kerning;
				for (uint32_t index = 0; index < kerningCount; ++index)
				{
					const uint32_t left = reader.Read<uint32_t>();
					const uint32_t right = reader.Read<uint32_t>();
					const float amount = reader.Read<float>();
					if (!reader.IsOk())
						return MakeError(ErrorCode::CorruptAsset, "font blob for {}: kerning pair {} runs past the end",
							AssetHandleToString(handle), index);
					kerning.emplace(static_cast<uint64_t>(left) << 32 | right, amount);
				}
				font->SetGlyphs(std::move(glyphs), std::move(kerning));

				if (atlasBytes > reader.GetRemaining())
					return MakeError(ErrorCode::CorruptAsset, "font blob for {}: its atlas runs past the end", AssetHandleToString(handle));
				font->SetAtlasPixels(atlasWidth, atlasHeight, reader.ReadBytes(static_cast<size_t>(atlasBytes)));
				if (!reader.IsAtEnd())
					return MakeError(ErrorCode::CorruptAsset, "font blob for {} has trailing bytes", AssetHandleToString(handle));

				if (device != nullptr)
				{
					if (const Result<void> uploaded = TextureGpu::Upload(*device, *font); uploaded.IsError())
						return MakeError(ErrorCode::DeviceError, "font atlas upload for {}: {}", AssetHandleToString(handle),
							uploaded.GetError().Message);
				}
				Ref<Asset> result = font;
				return result;
			}
			case AssetType::Mesh:
			{
				if (const Result<void> header = ReadHeader(reader, BlobMagicMesh, type); header.IsError())
				{
					return MakeError(ErrorCode::CorruptAsset, "{}", header.GetError().Message);
				}
				const uint32_t vertexCount = reader.Read<uint32_t>();
				const uint32_t indexCount = reader.Read<uint32_t>();
				const uint32_t submeshCount = reader.Read<uint32_t>();
				const uint32_t reserved = reader.Read<uint32_t>();
				const glm::vec3 boundsMin = reader.ReadVec3();
				const glm::vec3 boundsMax = reader.ReadVec3();
				if (!reader.IsOk()) return MakeError(ErrorCode::CorruptAsset, "mesh blob is truncated in its header");
				if (reserved != 0) return MakeError(ErrorCode::CorruptAsset, "mesh blob has a non-zero reserved field");
				if (vertexCount > MaxBlobVertices || indexCount > MaxBlobIndices || submeshCount > MaxBlobSubmeshes)
					return MakeError(ErrorCode::CorruptAsset, "mesh blob claims too much data");

				std::vector<Submesh> submeshes;
				std::vector<AssetHandle> materials;
				submeshes.reserve(submeshCount);
				for (uint32_t index = 0; index < submeshCount; ++index)
				{
					Submesh submesh;
					submesh.IndexOffset = reader.Read<uint32_t>();
					submesh.IndexCount = reader.Read<uint32_t>();
					submesh.VertexOffset = reader.Read<uint32_t>();
					submesh.VertexCount = reader.Read<uint32_t>();
					submesh.LocalBounds.Min = reader.ReadVec3();
					submesh.LocalBounds.Max = reader.ReadVec3();
					const uint64_t materialHandle = reader.Read<uint64_t>();
					const Result<std::string> name = ReadShortString(reader, blob, "submesh name");
					if (!reader.IsOk() || name.IsError())
						return MakeError(ErrorCode::CorruptAsset, "mesh blob is truncated in its submeshes");
					submesh.Name = name.GetValue();
					submeshes.emplace_back(submesh);
					if (materialHandle != 0) materials.emplace_back(materialHandle);
				}

				const Result<std::vector<float>> positionFloats =
					ReadFloats(reader, blob, static_cast<size_t>(vertexCount) * 3, "mesh blob is shorter than its positions");
				if (positionFloats.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", positionFloats.GetError().Message);
				// Attributes are one 36-byte block per vertex (04 section 4.6.2):
				// normal f32x3, tangent f32x4, uv f32x2, in that order.
				const size_t attributeBytes = static_cast<size_t>(vertexCount) * (3 + 4 + 2) * sizeof(float);
				if (attributeBytes > reader.GetRemaining())
					return MakeError(ErrorCode::CorruptAsset, "mesh blob is shorter than its attributes");
				std::vector<uint8_t> attributeBlock(attributeBytes);
				if (attributeBytes > 0) std::memcpy(attributeBlock.data(), blob.data() + reader.GetPosition(), attributeBytes);
				reader.Skip(attributeBytes);
				std::vector<VertexAttributes> attributes(static_cast<size_t>(vertexCount));
				constexpr size_t attributeStride = (3 + 4 + 2) * sizeof(float);
				for (uint32_t index = 0; index < vertexCount; ++index)
				{
					const uint8_t* base = attributeBlock.data() + static_cast<size_t>(index) * attributeStride;
					VertexAttributes& vertex = attributes[index];
					std::memcpy(&vertex.Normal, base, sizeof(glm::vec3));
					std::memcpy(&vertex.Tangent, base + sizeof(glm::vec3), sizeof(glm::vec4));
					std::memcpy(&vertex.UV0, base + sizeof(glm::vec3) + sizeof(glm::vec4), sizeof(glm::vec2));
				}

				const Result<std::vector<uint32_t>> indices =
					ReadUInt32s(reader, blob, indexCount, "mesh blob is shorter than its indices");
				if (indices.IsError()) return MakeError(ErrorCode::CorruptAsset, "{}", indices.GetError().Message);

				const std::vector<float>& positionData = positionFloats.GetValue();
				std::vector<glm::vec3> positions(static_cast<size_t>(vertexCount));
				for (uint32_t index = 0; index < vertexCount; ++index)
				{
					const size_t triple = static_cast<size_t>(index) * 3;
					positions[index] = { positionData[triple], positionData[triple + 1], positionData[triple + 2] };
				}

				auto mesh = CreateRef<Mesh>();
				mesh->SetHandle(handle);
				mesh->SetData(std::move(positions), std::move(attributes), indices.GetValue(), std::move(submeshes), std::move(materials));
				// The bounds in the blob are a check, not the source of truth: a
				// mesh that disagrees with its own submeshes is corrupt.
				if (glm::length(mesh->GetBounds().Min - boundsMin) > 0.001f || glm::length(mesh->GetBounds().Max - boundsMax) > 0.001f)
					return MakeError(ErrorCode::CorruptAsset, "mesh blob bounds disagree with its submeshes");
				if (device != nullptr)
				{
					if (const Result<void> uploaded = MeshGpu::Upload(*device, *mesh); uploaded.IsError())
						return MakeError(ErrorCode::ValidationFailed, "mesh upload for {}: {}", AssetHandleToString(handle),
							uploaded.GetError().Message);
				}
				Ref<Asset> result = mesh;
				return result;
			}
			default:
				return MakeError(ErrorCode::UnsupportedFormat, "'{}' blobs arrive with their importer", AssetTypeToString(type));
		}
	}
} // namespace Basalt
