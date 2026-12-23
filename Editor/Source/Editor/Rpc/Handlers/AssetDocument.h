#pragma once

// The document side of the `asset` RPC namespace, section 11.4.7 of
// 11-AgentControl.md. `asset.getData` answers with what this reads and `asset.setData`
// writes it back, so the two have to agree on what "the file content with defaults
// filled in" means -- which is why it lives in one place rather than in each handler.

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string>

namespace Basalt::Editor
{
	class EditorAssetManager;

	// The types whose file is a document the RPC surface can read and write. Everything
	// else has a blob the editor does not author as text: a mesh, a texture, audio.
	[[nodiscard]] bool HasReadableDocument(AssetType type);

	// The asset's file as `{ Data: object }`, with every field the file omits at its
	// default: a Material through the codec that fills them, and a Scene or a Prefab as
	// the file's own document plus the two header keys a reader needs. Fails with
	// `ValidationFailed` for a type with no document, and with whatever the read itself
	// answered.
	[[nodiscard]] Result<Json::Document> ReadAssetDocument(const EditorAssetManager& assets, const AssetMetadata& metadata);
} // namespace Basalt::Editor
