// The built-in engine assets, docs/design/04-AssetSystem.md section 4.9.
//
// Created in code at application start, before any project asset is loaded, in
// the editor and at runtime alike: seven primitive meshes, three materials, four
// textures, the default sky, the default font, a silent clip, an empty script
// and an empty prefab, each at the fixed handle of the section 4.9 table.
//
// The table is also where the error assets of section 4.8 come from: for most
// types the built-in doubles as the error asset (the error mesh is the Cube,
// drawn with the ErrorMaterial; the error texture is the Checker), and only the
// Material needs a dedicated instance.
//
// File-backed built-ins (DefaultFont, DefaultSky) are imported from
// Basalt/Resources/ by the editor and read from Basalt.pak at runtime; until
// those importers exist (M4.5, M4.6, M4.9) they are registered with their
// metadata and default parameters, so every handle of the table resolves.

#pragma once

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetTypes.h"

#include <string_view>

namespace Basalt
{
	class GraphicsDevice;
	class VirtualFileSystem;

	namespace BuiltinAssets
	{
		// The fixed handles of section 4.9. The reserved range ends at
		// BuiltinHandleLimit, and the UUID generator never draws a value in it.
		inline constexpr uint64_t MeshCube = 0x0000000000000001ULL;
		inline constexpr uint64_t MeshSphere = 0x0000000000000002ULL;
		inline constexpr uint64_t MeshPlane = 0x0000000000000003ULL;
		inline constexpr uint64_t MeshQuad = 0x0000000000000004ULL;
		inline constexpr uint64_t MeshCapsule = 0x0000000000000005ULL;
		inline constexpr uint64_t MeshCylinder = 0x0000000000000006ULL;
		inline constexpr uint64_t MeshCone = 0x0000000000000007ULL;
		inline constexpr uint64_t MeshError = 0x0000000000000008ULL;
		inline constexpr uint64_t EnvironmentDefaultSky = 0x000000000000000fULL;
		inline constexpr uint64_t MaterialDefaultLit = 0x0000000000000010ULL;
		inline constexpr uint64_t MaterialDefaultUnlit = 0x0000000000000011ULL;
		inline constexpr uint64_t MaterialError = 0x0000000000000012ULL;
		inline constexpr uint64_t TextureWhite = 0x0000000000000020ULL;
		inline constexpr uint64_t TextureBlack = 0x0000000000000021ULL;
		inline constexpr uint64_t TextureFlatNormal = 0x0000000000000022ULL;
		inline constexpr uint64_t TextureChecker = 0x0000000000000023ULL;
		inline constexpr uint64_t FontDefault = 0x0000000000000030ULL;
		inline constexpr uint64_t AudioSilent = 0x0000000000000050ULL;
		inline constexpr uint64_t ScriptEmpty = 0x0000000000000060ULL;
		inline constexpr uint64_t PrefabEmpty = 0x0000000000000070ULL;

		// Registers every built-in and its error asset into `manager`. Called
		// once per manager, first thing at start-up. `device` uploads GPU data
		// where there is any; null with --null-gpu, where the CPU description of
		// the asset is all there is.
		//
		// `fileSystem` reads the engine's own font resource so the default font is
		// baked rather than empty (section 4.9); null leaves it the error font,
		// which is what a manager with no engine scheme mounted gets.
		void Register(AssetManagerBase& manager, GraphicsDevice* device, VirtualFileSystem* fileSystem = nullptr);

		// The handle of a built-in path such as "engine://Meshes/Cube", or 0.
		// Used by the runtime pak reader, which resolves paths to handles.
		AssetHandle FindBuiltin(std::string_view path);
	}
}
