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
#include "Basalt/Scene/Entity.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	class AssetManagerBase;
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
		// `root` and its whole subtree in pre-order. Public because the editor commands
		// walk an instance the same way propagation does.
		static void CollectPrefabSubtree(Entity root, std::vector<Entity>& out);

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
		// scene untouched. `only` limits the run to one instance root, which is what
		// section 5.6.5's revert asks for; invalid means every instance.
		static int Propagate(Scene& scene, AssetManagerBase& assets, AssetHandle prefab, Entity only = {});

		// Section 5.6.2's step 1: the prefab document of `root`'s subtree, in the
		// shape section 5.6.1 gives. Any nested instance inside the subtree is
		// unpacked on the way, one Warn each, because nesting is not supported in 1.0
		// (section 5.6.6).
		//
		// Step 2 -- the file write -- is not here: section 5.6.2 names
		// `EditorAssetManager::CreateAsset`, and the engine writes no asset file. The
		// caller creates the asset with it and then calls CreatePrefabInstance.
		[[nodiscard]] static Result<Json::Document> CreatePrefabDocument(Scene& scene, Entity root);

		// Section 11.4.7's default for `asset.create` of a Prefab, and section 10.3.5's
		// "Create > Prefab": an empty prefab is one root entity named after the file, and
		// nothing else. The document is 5.6.2's for a scene holding that entity alone.
		[[nodiscard]] static Result<Json::Document> CreateEmptyPrefabDocument(std::string_view rootName);

		// Section 5.6.2's step 3: turn `root`'s subtree into an instance of `prefab`.
		static void CreatePrefabInstance(Scene& scene, Entity root, AssetHandle prefab);

		// Section 5.6.5's apply, steps 1 to 3: every claim on `entity`'s instance is
		// written into the prefab document, the entities the instance added without a
		// PrefabComponent join it, and the claims are cleared.
		//
		// Returns the document the caller saves -- step 2's write, which is the
		// caller's for the same reason CreatePrefabDocument's is -- and then propagates
		// it, which is step 4's remainder. An instance of `prefab` or an entity that is
		// not one is an error.
		[[nodiscard]] static Result<Json::Document> ApplyOverrides(
			Scene& scene, AssetManagerBase& assets, AssetHandle prefab, Entity entity);

		// Section 5.6.5's revert: clear the claims on every entity of `entity`'s
		// instance, destroy the entities its subtree holds without a PrefabComponent,
		// and propagate to that instance alone. Returns 0 when `entity` is not an
		// instance.
		//
		// `paths` narrows it to the override paths of 05-ECS-Scene.md section 5.6.4:
		// only those claims come off, and everything else the instance claims stays.
		// Empty means every claim, which is the whole of section 5.6.5's revert; the
		// inspector's "Revert to Prefab" on one field is the other case.
		static int RevertOverrides(
			Scene& scene, AssetManagerBase& assets, AssetHandle prefab, Entity entity, std::span<const std::string> paths = {});

		// Section 5.6.5's unpack: the Prefab component comes off `root`'s whole
		// subtree, and the entities become ordinary ones.
		static void Unpack(Entity root);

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
