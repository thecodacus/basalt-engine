// Prefab overrides and propagation, docs/design/05-ECS-Scene.md sections 5.6.4
// and 5.6.5.
//
// An override is a path that names a value an instance holds for itself rather
// than taking from the prefab it came from. Recording is a *comparison*: after
// an edit, the instance value is compared with the prefab entity's value and the
// path is added or dropped accordingly, so setting a field back to the prefab's
// value un-overrides it without the caller having to say so. Propagation runs
// the other way: it writes the prefab's values into every instance, skipping the
// paths the instance has claimed.
//
// Every entry point is static and main-thread only, like SceneSerializer, and
// reaches into Scene through the public Entity and Scene API.
#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <span>
#include <string>
#include <string_view>

namespace Basalt
{
	class AssetManagerBase;
	class Entity;
	class Prefab;
	class Scene;

	class PrefabSystem
	{
	public:
		// Section 5.6.4: is `path` instance-local for `entity`? True for a path the
		// entity's PrefabComponent lists in `Overrides`, and for the two paths that
		// are always instance-local and therefore never stored -- the `Transform`
		// and the `Parent` of an instance root. False for an entity that is not an
		// instance at all.
		[[nodiscard]] static bool IsOverridden(Entity entity, std::string_view path);

		// Section 5.6.4's recording rule for one entity, run after the edit rather
		// than as part of it: every path in `touched` is compared between the
		// instance and its prefab entity and added to or dropped from `Overrides`.
		// A `touched` entry is `"Name"`, `"Active"`, a bare component name,
		// `"<Component>.<Field>"` or `"Script.Properties.<name>"`.
		//
		// Does nothing when `entity` is not an instance, when its prefab cannot be
		// loaded, or when the touched path names something the reflection does not
		// describe. The list is kept sorted and unique.
		static void RecordChanges(AssetManagerBase& assets, Entity entity, std::span<const std::string> touched);

		// Section 5.6.5: propagate `prefab` into every instance of it in `scene` --
		// entities the prefab dropped are destroyed, entities the prefab gained are
		// created with fresh UUIDs, and the values of every path the instance has not
		// overridden are copied from the prefab. Returns the number of instances.
		//
		// `assets` resolves the prefab handle; an unresolvable prefab leaves the
		// scene untouched.
		static int Propagate(Scene& scene, AssetManagerBase& assets, AssetHandle prefab);

	private:
		// Section 5.6.5 steps 3.2 to 3.5 for one instance root. A member rather than a
		// file-local function because step 3.3 builds entities the way instantiation
		// does, which needs Scene's private runtime-state helpers, and friendship covers
		// a class's members but not the free functions beside them.
		static void PropagateInstance(Scene& scene, AssetManagerBase& assets, AssetHandle prefabHandle, Entity root, const Prefab& prefab);

		// Section 5.6.5 step 3.5.
		static void ReorderChildren(Scene& scene, const Json::Document& entities, Entity root);
	};
} // namespace Basalt
