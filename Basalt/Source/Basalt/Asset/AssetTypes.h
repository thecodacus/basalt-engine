// Asset types, flags and handles, docs/design/04-AssetSystem.md sections 4.1
// and 4.2.1.
//
// The AssetType values are written into .pak headers and cooked blobs, so they
// are never renumbered; new kinds are only ever appended.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace Basalt
{
	// 04 section 4.1: a handle is a UUID, 0 is null, and everything below
	// 0x10000 belongs to the built-in engine assets (section 4.9).
	using AssetHandle = UUID;

	// The reserved range of section 4.9. The UUID generator re-rolls any
	// random value below it, so a project asset can never collide with a
	// built-in by accident.
	inline constexpr uint64_t BuiltinHandleLimit = 0x0000000000010000ULL;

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

	// The name exactly as the section 4.2.1 table spells it, and the reverse;
	// an unknown name is None. Defined in AssetTypes.cpp.
	const char* AssetTypeToString(AssetType type);
	AssetType AssetTypeFromString(std::string_view name);

	// A handle as 16 lowercase hex digits, the form the logs and the .meta
	// files use. Defined in AssetTypes.cpp so every message spells it the
	// same way.
	std::string AssetHandleToString(AssetHandle handle);

	// Section 4.2.1. None is first, and the bitwise operators come from the
	// project's flag macro (14-CodeStyle.md section 14.1.1).
	enum class AssetFlags : uint32_t
	{
		None = 0,
		Builtin = 1u << 0,
		Error = 1u << 1,
		SubAsset = 1u << 2
	};
	BS_DEFINE_ENUM_FLAG_OPERATORS(AssetFlags)
}
