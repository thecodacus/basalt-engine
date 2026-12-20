// The glTF importer, docs/design/04-AssetSystem.md section 4.4.4: a `.glb` or
// `.gltf` becomes one `Mesh` sub-asset per referenced glTF mesh, one `Material`
// per referenced material, one `Texture2D` per distinct texture slot, and one
// `Prefab` reproducing the node hierarchy.
//
// The importer produces the sub-asset blobs and the `EMDL` manifest of section
// 4.6.2; it never touches the registry or the GPU.

#pragma once

#include "Importer.h"

#include <span>
#include <string_view>

namespace Basalt::Editor
{
	class GltfImporter final : public Importer
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Model; }
		[[nodiscard]] std::span<const std::string_view> GetExtensions() const override;
		// Version 2 builds the mip chain for a sampler key the file omits (section
		// 4.4.4's defaults), which changes every texture blob of a file that says
		// nothing about filtering, so cached imports have to be invalidated.
		[[nodiscard]] uint32_t GetVersion() const override { return 2; }
		[[nodiscard]] Json::Document GetDefaultSettings() const override;
		[[nodiscard]] Result<void> ValidateSettings(const Json::Document& settings) const override;

		[[nodiscard]] Result<ImportResult> Import(const ImportContext& context) override;
	};
} // namespace Basalt::Editor
