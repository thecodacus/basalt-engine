// AssetTypeToString / AssetTypeFromString, docs/design/04-AssetSystem.md
// section 4.2.1. The table is the specification's; a name that is not in it is
// None, because a .meta file or a pak header may carry a type this build has
// never heard of.

#include "Basalt/Asset/AssetTypes.h"

namespace Basalt
{
	const char* AssetTypeToString(AssetType type)
	{
		switch (type)
		{
			case AssetType::None:
				return "None";
			case AssetType::Scene:
				return "Scene";
			case AssetType::Prefab:
				return "Prefab";
			case AssetType::Model:
				return "Model";
			case AssetType::Mesh:
				return "Mesh";
			case AssetType::Material:
				return "Material";
			case AssetType::Texture2D:
				return "Texture2D";
			case AssetType::EnvironmentMap:
				return "EnvironmentMap";
			case AssetType::AudioClip:
				return "AudioClip";
			case AssetType::Font:
				return "Font";
			case AssetType::Script:
				return "Script";
		}
		return "None";
	}

	std::string AssetHandleToString(AssetHandle handle)
	{
		return handle.ToString();
	}

	AssetType AssetTypeFromString(std::string_view name)
	{
		if (name == "Scene")
		{
			return AssetType::Scene;
		}
		if (name == "Prefab")
		{
			return AssetType::Prefab;
		}
		if (name == "Model")
		{
			return AssetType::Model;
		}
		if (name == "Mesh")
		{
			return AssetType::Mesh;
		}
		if (name == "Material")
		{
			return AssetType::Material;
		}
		if (name == "Texture2D")
		{
			return AssetType::Texture2D;
		}
		if (name == "EnvironmentMap")
		{
			return AssetType::EnvironmentMap;
		}
		if (name == "AudioClip")
		{
			return AssetType::AudioClip;
		}
		if (name == "Font")
		{
			return AssetType::Font;
		}
		if (name == "Script")
		{
			return AssetType::Script;
		}
		return AssetType::None;
	}
}
