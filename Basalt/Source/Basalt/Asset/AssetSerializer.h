// AssetSerializer: the runtime blob codecs of 04-AssetSystem.md section
// 4.6.2. The exporter cooks every asset into one of these blobs and
// RuntimeAssetManager reads them back; the editor writes the same JSON to
// .mat and .prefab files through the asset classes themselves.
//
// Every blob is little-endian with no implicit padding and starts with the
// 16-byte common header: magic, format version, asset type and reserved
// flags. Strings are UTF-8 without a terminator, prefixed by their byte
// length; the length width is part of each layout.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;

	// The "Format" of a .mat file and of the EMAT blob that carries one
	// (03-CoreSystems.md section 3.11.3).
	inline constexpr const char* MaterialFileFormat = "Material";

	// The blob format version written by 1.0 (04 section 4.6.2).
	inline constexpr uint32_t AssetBlobVersion = 1;

	// The per-type magics, in the order the section 4.6.2 tables list them.
	inline constexpr char BlobMagicTexture[4] = { 'E', 'T', 'E', 'X' };
	inline constexpr char BlobMagicEnvironment[4] = { 'E', 'E', 'N', 'V' };
	inline constexpr char BlobMagicMesh[4] = { 'E', 'M', 'S', 'H' };
	inline constexpr char BlobMagicMaterial[4] = { 'E', 'M', 'A', 'T' };
	inline constexpr char BlobMagicPrefab[4] = { 'E', 'P', 'F', 'B' };
	inline constexpr char BlobMagicScene[4] = { 'E', 'S', 'C', 'N' };
	inline constexpr char BlobMagicScript[4] = { 'E', 'S', 'C', 'R' };
	inline constexpr char BlobMagicAudioClip[4] = { 'E', 'A', 'U', 'D' };
	inline constexpr char BlobMagicFont[4] = { 'E', 'F', 'N', 'T' };

	// Encodes and decodes runtime blobs. Both directions are pure: no file
	// access, no state, and no logging except through the returned errors.
	class AssetSerializer
	{
	public:
		// One blob for `asset`, ready for PakWriter.
		//
		// `device` is only used by EnvironmentMap, whose two cubes exist nowhere on
		// the CPU (04-AssetSystem.md section 4.2.2 gives it no pixel field): its
		// codec reads them back through Renderer/CubeReadback.h. Every other type is
		// pure CPU data and ignores it. Serialising an EnvironmentMap without one is
		// InvalidState rather than a silent empty blob.
		[[nodiscard]] static Result<std::vector<uint8_t>> Serialize(const Asset& asset, GraphicsDevice* device = nullptr);

		// Reads one blob into a fresh asset of `type`. The handle comes from
		// the pak, never from the blob: a blob is content, not identity.
		//
		// `device` uploads GPU resources; with --null-gpu it is null, and
		// the CPU-side fields are filled while the GPU handles stay null.
		//
		// A blob that is too short, has the wrong magic, a newer format
		// version, or a size that contradicts its header is CorruptAsset.
		[[nodiscard]] static Result<Ref<Asset>> Deserialize(
			AssetType type, AssetHandle handle, std::span<const uint8_t> blob, GraphicsDevice* device);

		// The document of a material: 04-AssetSystem.md section 4.2.2's field
		// names at the top level, enums as names (03 section 3.11.3), "Format"
		// and "Version" first because JsonMigrations::Upgrade reads them. A .mat
		// file and the EMAT blob of section 4.6.2 are this same document, the
		// first pretty-printed and the second compact.
		[[nodiscard]] static Json::Document MaterialDocument(const MaterialParameters& parameters);

		// The inverse. A field the document omits keeps its default; a field
		// that is present but malformed, or an enumerator that does not exist,
		// is CorruptAsset. Keys the material does not define are ignored here and
		// reported by whoever owns the file.
		[[nodiscard]] static Result<MaterialParameters> MaterialParametersFrom(const Json::Document& document);
	};
} // namespace Basalt
