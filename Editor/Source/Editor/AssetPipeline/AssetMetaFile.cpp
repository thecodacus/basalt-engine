#include "AssetMetaFile.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/FileSystem.h"

#include <algorithm>

namespace Basalt::Editor
{
	namespace
	{
		std::string Lowercase(std::string_view text)
		{
			std::string result;
			result.reserve(text.size());
			for (const char character : text)
				result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
			return result;
		}
	} // namespace

	std::filesystem::path MetaPathFor(const std::filesystem::path& sourcePath)
	{
		// Section 14.3.2: a path never turns into a std::string and a path is
		// never built from one; the UTF-8 round trip is the reviewed form, as in
		// FileSystem.cpp's own temp-file naming.
		return FileSystem::FromUtf8(FileSystem::ToUtf8(sourcePath) + ".meta");
	}

	std::filesystem::path SourcePathForMeta(std::filesystem::path metaPath)
	{
		const std::string name = FileSystem::ToUtf8(metaPath.filename());
		if (name.size() > 5 && name.ends_with(".meta")) metaPath.replace_filename(FileSystem::FromUtf8(name.substr(0, name.size() - 5)));
		return metaPath;
	}

	AssetType AssetMetaFile::TypeForExtension(const std::filesystem::path& sourcePath)
	{
		// Section 4.1's table, case-insensitive.
		static const std::pair<std::string_view, AssetType> ExtensionTypes[] = {
			{ ".gltf",   AssetType::Model          },
			{ ".glb",    AssetType::Model          },
			{ ".png",    AssetType::Texture2D      },
			{ ".jpg",    AssetType::Texture2D      },
			{ ".jpeg",   AssetType::Texture2D      },
			{ ".tga",    AssetType::Texture2D      },
			{ ".bmp",    AssetType::Texture2D      },
			{ ".hdr",    AssetType::EnvironmentMap },
			{ ".exr",    AssetType::EnvironmentMap },
			{ ".wav",    AssetType::AudioClip      },
			{ ".mp3",    AssetType::AudioClip      },
			{ ".flac",   AssetType::AudioClip      },
			{ ".ogg",    AssetType::AudioClip      },
			{ ".ttf",    AssetType::Font           },
			{ ".otf",    AssetType::Font           },
			{ ".lua",    AssetType::Script         },
			{ ".scene",  AssetType::Scene          },
			{ ".prefab", AssetType::Prefab         },
			{ ".mat",    AssetType::Material       },
		};

		const std::string extension = Lowercase(FileSystem::ToUtf8(sourcePath.extension()));
		for (const auto& [suffix, type] : ExtensionTypes)
			if (extension == suffix) return type;
		return AssetType::None;
	}

	const std::vector<std::string>& ImportableExtensions()
	{
		static const std::vector<std::string> ExtensionList = {
			".gltf",
			".glb",
			".png",
			".jpg",
			".jpeg",
			".tga",
			".bmp",
			".hdr",
			".exr",
			".wav",
			".mp3",
			".flac",
			".ogg",
			".ttf",
			".otf",
			".lua",
			".scene",
			".prefab",
			".mat",
		};
		return ExtensionList;
	}

	Json::Document AssetMetaFile::ToJson() const
	{
		Json::Document document = Json::Document::object();
		document["Format"] = AssetMetaFormat;
		document["Version"] = AssetMetaVersion;
		document["Handle"] = AssetHandleToString(Handle);
		document["Type"] = AssetTypeToString(Type);
		document["ImporterVersion"] = ImporterVersion;
		document["Settings"] = Settings;

		// `SubAssets` only appears for a Model (section 4.1.1), and its keys
		// are sorted; `std::map` already keeps them sorted.
		if (Type == AssetType::Model && !SubAssets.empty())
		{
			Json::Document subAssets = Json::Document::object();
			for (const auto& [key, handle] : SubAssets)
				subAssets[key] = AssetHandleToString(handle);
			document["SubAssets"] = std::move(subAssets);
		}
		return document;
	}

	Result<AssetMetaFile> AssetMetaFile::ReadFile(const std::filesystem::path& path)
	{
		if (!FileSystem::Exists(path)) return MakeError(ErrorCode::FileNotFound, "'{}' does not exist", FileSystem::ToUtf8(path));

		Result<Json::Document> parsed = Json::ParseFile(path);
		if (parsed.IsError())
			return MakeError(parsed.GetError().Code, "Meta '{}': {}", FileSystem::ToUtf8(path), parsed.GetError().Message);

		const Json::Document& document = parsed.GetValue();
		if (!document.is_object()) return MakeError(ErrorCode::CorruptAsset, "Meta '{}' is not a JSON object", FileSystem::ToUtf8(path));

		const std::string format =
			document.contains("Format") && document["Format"].is_string() ? document["Format"].get<std::string>() : "";
		if (format != AssetMetaFormat)
			return MakeError(
				ErrorCode::CorruptAsset, "Meta '{}' has Format '{}', expected '{}'", FileSystem::ToUtf8(path), format, AssetMetaFormat);

		// Version is checked before the rest: a newer file must be left
		// untouched and registered as Failed (section 4.8).
		if (document.contains("Version"))
		{
			Result<uint32_t> version = Json::ToUInt32(document["Version"], "Version");
			if (version.IsError()) return MakeError(ErrorCode::CorruptAsset, "Meta '{}' has an invalid Version", FileSystem::ToUtf8(path));
			if (version.GetValue() > AssetMetaVersion)
				return MakeError(ErrorCode::VersionTooNew, "Meta format version {} is newer than this editor supports", version.GetValue());
		}

		AssetMetaFile meta;

		if (!document.contains("Handle") || !document["Handle"].is_string())
			return MakeError(ErrorCode::CorruptAsset, "Meta '{}' has no Handle", FileSystem::ToUtf8(path));
		Result<UUID> handle = Json::ToUUID(document["Handle"], "Handle");
		if (handle.IsError())
			return MakeError(ErrorCode::CorruptAsset, "Meta '{}' has an invalid Handle '{}'", FileSystem::ToUtf8(path),
				document["Handle"].get<std::string>());
		meta.Handle = handle.GetValue();

		if (!document.contains("Type") || !document["Type"].is_string())
			return MakeError(ErrorCode::CorruptAsset, "Meta '{}' has no Type", FileSystem::ToUtf8(path));
		const std::string typeName = document["Type"].get<std::string>();
		meta.Type = AssetTypeFromString(typeName);
		if (meta.Type == AssetType::None)
			return MakeError(ErrorCode::CorruptAsset, "Meta '{}' has unknown Type '{}'", FileSystem::ToUtf8(path), typeName);

		if (document.contains("ImporterVersion"))
		{
			Result<uint32_t> importerVersion = Json::ToUInt32(document["ImporterVersion"], "ImporterVersion");
			if (importerVersion.IsError())
				return MakeError(
					importerVersion.GetError().Code, "Meta '{}': {}", FileSystem::ToUtf8(path), importerVersion.GetError().Message);
			meta.ImporterVersion = importerVersion.GetValue();
		}

		if (document.contains("Settings") && document["Settings"].is_object()) meta.Settings = document["Settings"];

		if (document.contains("SubAssets") && document["SubAssets"].is_object())
			for (const auto& [key, value] : document["SubAssets"].items())
				if (value.is_string())
				{
					Result<UUID> subHandle = UUID::FromString(value.get<std::string>());
					if (subHandle.IsOk()) meta.SubAssets[key] = subHandle.GetValue();
				}

		return meta;
	}

	Result<void> AssetMetaFile::WriteFile(const std::filesystem::path& path) const
	{
		BS_RETURN_IF_ERROR(FileSystem::CreateDirectories(path.parent_path()));
		return Json::WriteFile(path, ToJson());
	}
} // namespace Basalt::Editor
