// Section 11.3.3's AssetRef, resolved, in one place.

#pragma once

#include "Basalt/Asset/AssetManagerBase.h"

#include <string_view>

namespace Basalt::Editor
{
	// The asset `reference` names, or the error to answer the caller with:
	//   - a 16-hex-digit handle;
	//   - an assets-relative path (`"Prefabs/Block.prefab"`);
	//   - a built-in path (`"engine://Meshes/Cube"`);
	//   - a sub-asset (`"Models/Helmet.glb#Mesh:Helmet"`), which the metadata
	//     registry already keys by that string.
	//
	// `param` names the parameter in the message, because the same reference reaches a
	// command through `Asset`, `Scene`, `Prefab` and inside `Fields`, and "not found"
	// without saying which of those it was about is not much of an answer.
	//
	// Which type the asset has to be is left to the caller: only the caller knows what
	// it wanted, so §11.3.3's ValidationFailed for a reference of the wrong type is a
	// check the command makes on the handle this returns.
	[[nodiscard]] Result<AssetHandle> ResolveAssetRef(AssetManagerBase& assets, std::string_view reference, std::string_view param);
} // namespace Basalt::Editor
