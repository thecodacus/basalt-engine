#pragma once

#include <cstdint>

namespace Basalt
{
	// The asset kind of an asset (04-AssetSystem.md section 4.2.1).
	//
	// These values are written into .pak headers, so they are never renumbered; new
	// kinds are only ever appended.
	enum class AssetType : uint16_t
	{
		None = 0,
		Scene = 1,
		Prefab = 2,
		Model = 3,
		Mesh = 4,
		Material = 5,
		Texture2D = 6,
		EnvironmentMap = 7,
		AudioClip = 8,
		Font = 9,
		Script = 10
	};

	// NOTE (M4): AssetTypeToString / AssetTypeFromString live in the asset module.
}
