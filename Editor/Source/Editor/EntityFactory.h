// The Entity menu of docs/design/10-Editor.md section 10.3 and the hierarchy's
// own create menu: what a "Create Camera" or a "Create Cube" item is made of.
//
// Every item produces one scene-format entity document (05-ECS-Scene.md section
// 5.5.1) and nothing else. The caller pushes it through `CreateEntityCommand`,
// so a created entity is undoable and appears in the scene the same way one
// loaded from a file does -- the factory never touches the ECS itself.
//
// The built-in assets a primitive needs are named by the fixed handles of
// 04-AssetSystem.md section 4.9, which every asset manager registers at start
// up, so a document written here resolves in the editor and in an exported
// game alike.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace Basalt
{
	class Scene;

	// One Entity menu item. The names are the menu's; the values are the entity's.
	enum class BuiltinEntity : uint8_t
	{
		Empty = 0,
		Camera,
		DirectionalLight,
		PointLight,
		SpotLight,
		SkyLight,
		Cube,
		Sphere,
		Plane,
		Capsule,
		Cylinder,
		Cone,
		AudioSource,
		Text,
	};

	// The menu label of `kind`, exactly as section 10.3's table spells it.
	std::string_view GetBuiltinEntityMenuName(BuiltinEntity kind);

	// The name a new entity of this kind is given in `scene`: "Cube", or "Cube 1"
	// when the scene already holds a "Cube".
	std::string MakeBuiltinEntityName(Scene& scene, BuiltinEntity kind);

	// The scene-format document of one entity of `kind`: its ID, its name, its
	// parent and the components the kind is made of. `parent` is invalid for a root
	// entity.
	//
	// A primitive carries the matching built-in mesh and `MaterialDefaultLit`;
	// a sky light carries `DefaultSky`; an audio source the silent clip and text
	// the default font, because a component whose asset is the invalid handle
	// renders nothing and is meant to be replaced by the user.
	// The document carries no Transform, so the entity appears at the origin of
	// its parent's space, which is where a created entity is meant to be: the user
	// moves it with the gizmo, and the gizmo's own undo entry is the one that
	// places it.
	Json::Document MakeBuiltinEntityDocument(Scene& scene, BuiltinEntity kind, UUID parent);
} // namespace Basalt
