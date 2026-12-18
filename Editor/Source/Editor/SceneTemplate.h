#pragma once

// The scene templates of docs/design/10-Editor.md section 10.1.2, whose contents
// section 10.2.3 item 2 gives exactly. A new scene's document is one of these,
// written by the asset manager like any other scene file.

#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <string_view>

namespace Basalt
{
	// Section 10.1.2. `Empty` is a scene with no entities; `Default3D` is the
	// section 10.2.3 template: a camera pitched -10 degrees, a sun and a sky
	// light.
	enum class SceneTemplate : uint8_t
	{
		Empty,
		Default3D,
	};

	// The scene document of one template, ready to be written: `Format`,
	// `Version`, `Name`, `Settings` and `Entities` as section 10.2.3 specifies,
	// with fresh UUIDs for the template's own entities. `sceneName` becomes the
	// document's `Name`, which is what the content browser shows.
	[[nodiscard]] Json::Document MakeSceneDocument(SceneTemplate sceneTemplate, std::string_view sceneName);
} // namespace Basalt
