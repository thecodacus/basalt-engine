// Prefab tests, docs/design/13-Testing.md section 13.3's Prefab table, over the
// document format of 05-ECS-Scene.md section 5.6.1 and the instantiation steps of
// section 5.6.3.
//
// The four cases here are the ones M14.1 owns: fresh UUIDs, the remap of
// references that point inside the prefab, the spawn params and the forced ids a
// command replays, and the rule that a script's OnCreate runs only once the whole
// instance exists. The override, propagation, apply, revert, unpack and
// nested-instance rows below them in the table are the source asset's own
// lifecycle and arrive with the prefab system (16-ImplementationPlan.md M14.2 and
// M14.3). The hook that makes the last one possible is asserted on its own in
// RuntimeUpdateTests.cpp.

#include "Basalt/Asset/Prefab.h"

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/RuntimeContext.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scripting/ScriptClass.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptProperties.h"
#include "Common/RecordingScript.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <sol/sol.hpp>

#include <set>
#include <string>
#include <utility>
#include <vector>

using Basalt::AssetHandle;
using Basalt::AssetMetadata;
using Basalt::ComponentRegistry;
using Basalt::CreateRef;
using Basalt::Entity;
using Basalt::Prefab;
using Basalt::PrefabComponent;
using Basalt::Ref;
using Basalt::RuntimeContext;
using Basalt::Scene;
using Basalt::SceneSerializer;
using Basalt::ScriptAsset;
using Basalt::ScriptComponent;
using Basalt::TransformComponent;
using Basalt::UUID;
using Basalt::Testing::RecordingScriptAssets;
using Basalt::Testing::TestEnvironment;
namespace Json = Basalt::Json;

namespace
{
	// The serializer walks the component registry, which no test main
	// initialises. A prefab whose components were all dropped would serialise to
	// empty `Components` objects and every case below would pass while asserting
	// nothing, so each one starts from a registry it knows.
	void InitRegistry()
	{
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();
	}

	// RegisterAsset is protected, so a test that needs a registered asset of a
	// second kind subclasses the manager the way every real loader does. The
	// prefab handle names a Prefab asset, which is what section 5.6.3 step 1
	// loads.
	class PrefabTestAssets : public RecordingScriptAssets
	{
	public:
		using RecordingScriptAssets::RecordingScriptAssets;

		void AddPrefab(const Ref<Prefab>& prefab, AssetMetadata metadata) { RegisterAsset(prefab, std::move(metadata)); }
	};

	// The prefab document of `root`'s subtree, in the shape of section 5.6.1: the
	// same entity objects a scene file holds plus `Root`, with the UUIDs left as
	// they are, because inside a prefab a scene's IDs are the prefab-local IDs
	// (section 5.6.2 step 1).
	Ref<Prefab> MakePrefab(Scene& source, Entity root)
	{
		Json::Document entities = SceneSerializer::SerializeEntities(source, root);

		Json::Document document = Json::Document::object();
		document["Format"] = "Prefab";
		document["Version"] = 1;
		document["Root"] = root.GetUUID().ToString();
		document["Entities"] = std::move(entities);

		auto prefab = CreateRef<Prefab>();
		prefab->SetData(std::move(document), root.GetUUID());
		return prefab;
	}

	void RegisterPrefab(PrefabTestAssets& assets, const AssetHandle handle, const Ref<Prefab>& prefab)
	{
		AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = Basalt::AssetType::Prefab;
		metadata.Path = "Prefabs/Test.prefab";
		assets.AddPrefab(prefab, std::move(metadata));
	}

	// Registers a script asset whose schema `source` declares, the way the script
	// importer does. `RemapScriptEntityProperties` reads the schema back out of
	// the registered asset, so a reference-remap test has to go through the same
	// entry point a project would.
	void RegisterScript(PrefabTestAssets& assets, const AssetHandle handle, const std::string& source, const std::string& path)
	{
		const Basalt::ScriptSchemaResult parsed = Basalt::ParseScriptSchema(source, "@" + path);

		auto script = CreateRef<ScriptAsset>();
		script->SetData(source, "@" + path, parsed.Properties, parsed.Errors);

		AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Type = Basalt::AssetType::Script;
		metadata.Path = path;
		assets.Add(script, std::move(metadata));
	}

	// `root`'s subtree in pre-order, as UUIDs. Section 5.6.1's rule that prefab-local
	// UUIDs never appear in a scene as entity IDs is checkable only by comparing
	// these against what the instances got.
	std::vector<UUID> SubtreeUUIDs(Entity root)
	{
		std::vector<Entity> subtree;
		SceneSerializer::CollectSubtree(root, subtree);

		std::vector<UUID> uuids;
		uuids.reserve(subtree.size());
		for (const Entity& entity : subtree)
		{
			uuids.push_back(entity.GetUUID());
		}
		return uuids;
	}

	// The child of the runtime case: it asks its own entity for the parent and the
	// parent's children, which is exactly what section 5.6.3 step 6 promises will
	// work. A script whose OnCreate ran before the subtree was attached would read a
	// nil parent here -- the failure this case exists to catch.
	const char* ChildScript = R"LUA(
local Class = {}
Class.Log = {}

local function Record(text)
	Class.Log[#Class.Log + 1] = text
end

function Class:OnCreate()
	local parent = self.Entity:GetParent()
	if parent == nil then
		Record("noparent")
		return
	end
	Record("parent:" .. parent.Name)
	for _, sibling in ipairs(parent:GetChildren()) do
		Record("sibling:" .. sibling.Name)
	end
end

return Class
)LUA";
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label, so it is selected
// by nothing.
TEST_SUITE("Unit")
{
	TEST_CASE("Prefab: instantiate assigns fresh uuids")
	{
		TestEnvironment env;
		InitRegistry();
		PrefabTestAssets assets;

		Scene source("PrefabSource");
		Entity sourceRoot = source.CreateEntity("Root");
		Entity sourceChild = source.CreateEntity("Child", sourceRoot);

		const AssetHandle prefabHandle(0xA1);
		RegisterPrefab(assets, prefabHandle, MakePrefab(source, sourceRoot));

		// Section 5.6.3 step 1 resolves the prefab through the runtime context's
		// asset manager, so a scene that never runs still needs one; the editor
		// hands its own over when it opens a project.
		Scene scene("Prefabs");
		RuntimeContext context;
		context.Assets = &assets;
		scene.SetRuntimeContext(context);

		Entity first = scene.InstantiatePrefab(prefabHandle);
		Entity second = scene.InstantiatePrefab(prefabHandle);
		REQUIRE_MESSAGE(first.IsValid(), "the first instance has a root");
		REQUIRE_MESSAGE(second.IsValid(), "the second instance has a root");

		std::vector<UUID> seen = SubtreeUUIDs(sourceRoot);
		const std::vector<UUID> firstIds = SubtreeUUIDs(first);
		const std::vector<UUID> secondIds = SubtreeUUIDs(second);
		seen.insert(seen.end(), firstIds.begin(), firstIds.end());
		seen.insert(seen.end(), secondIds.begin(), secondIds.end());

		// Section 5.6.3 step 2: every entity gets a fresh random UUID, or the id a
		// command recorded. Nothing the two instances share, and nothing shared with
		// the prefab's own local ids.
		const std::set<UUID> distinct(seen.begin(), seen.end());
		CHECK_MESSAGE(distinct.size() == seen.size(), "no UUID repeats across the prefab and its two instances");
		CHECK_MESSAGE(firstIds.size() == 2, "the first instance holds the prefab's two entities");
		CHECK_MESSAGE(secondIds.size() == 2, "the second instance holds the prefab's two entities");
		CHECK(firstIds[0] != secondIds[0]);

		// Section 5.6.1: the prefab-local IDs survive as PrefabComponent.SourceEntity
		// and nowhere else, so the instance still says which part of the prefab it
		// came from.
		const std::vector<Entity> firstChildren = first.GetChildren();
		REQUIRE_MESSAGE(firstChildren.size() == 1, "the instance's root has the prefab's one child");
		const PrefabComponent* firstRoot = first.TryGetComponent<PrefabComponent>();
		const PrefabComponent* firstChild = firstChildren.front().TryGetComponent<PrefabComponent>();
		REQUIRE_MESSAGE(firstRoot != nullptr, "the instance's root carries a Prefab component");
		REQUIRE_MESSAGE(firstChild != nullptr, "the instance's child carries a Prefab component");
		CHECK_MESSAGE(firstRoot->Prefab == prefabHandle, "the root names the prefab it came from");
		CHECK_MESSAGE(firstRoot->SourceEntity == sourceRoot.GetUUID(), "the root keeps the prefab-local id of its source");
		CHECK_MESSAGE(firstChild->SourceEntity == sourceChild.GetUUID(), "the child keeps the prefab-local id of its source");
	}

	TEST_CASE("Prefab: instantiate remaps internal refs")
	{
		TestEnvironment env;
		InitRegistry();
		PrefabTestAssets assets;

		// The reference section 5.4.2 step 4 and section 5.6.3 step 3 name is an
		// Entity-typed script property, which is why the prefab's root has to carry a
		// script whose schema declares one.
		RegisterScript(assets, AssetHandle(0xB1),
			"local Class = {}\n"
			"Class.Properties = { Target = { Type = \"Entity\" } }\n"
			"return Class\n",
			"Scripts/Target.lua");

		Scene source("RefSource");
		Entity sourceRoot = source.CreateEntity("Root");
		Entity sourceChild = source.CreateEntity("Child", sourceRoot);

		ScriptComponent& script = sourceRoot.AddComponent<ScriptComponent>();
		script.Script = AssetHandle(0xB1);
		script.Properties["Target"] = sourceChild.GetUUID().ToString();

		const AssetHandle prefabHandle(0xB2);
		RegisterPrefab(assets, prefabHandle, MakePrefab(source, sourceRoot));

		Scene scene("RefScene");
		RuntimeContext context;
		context.Assets = &assets;
		scene.SetRuntimeContext(context);

		Entity instance = scene.InstantiatePrefab(prefabHandle);
		REQUIRE_MESSAGE(instance.IsValid(), "the prefab instantiates");

		const ScriptComponent* copied = instance.TryGetComponent<ScriptComponent>();
		REQUIRE_MESSAGE(copied != nullptr, "the instance keeps the Script component");
		const auto target = copied->Properties.find("Target");
		REQUIRE_MESSAGE(target != copied->Properties.end(), "the instance keeps the property");

		const std::vector<Entity> children = instance.GetChildren();
		REQUIRE_MESSAGE(children.size() == 1, "the instance has the prefab's one child");
		CHECK_MESSAGE(target->second.get<std::string>() == children.front().GetUUID().ToString(),
			"the property resolves to the instance's own child");
		CHECK_MESSAGE(children.front().GetUUID() != sourceChild.GetUUID(), "the child is a new entity, not the prefab's own");
	}

	TEST_CASE("Prefab: spawn params and forced ids")
	{
		TestEnvironment env;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize();
		PrefabTestAssets assets;

		Scene source("SpawnSource");
		Entity sourceRoot = source.CreateEntity("Root");
		source.CreateEntity("Child", sourceRoot);
		sourceRoot.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 3.0f);
		sourceRoot.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 2.0f, 2.0f);

		const AssetHandle prefabHandle(0xD1);
		RegisterPrefab(assets, prefabHandle, MakePrefab(source, sourceRoot));

		Scene scene("SpawnScene");
		RuntimeContext context;
		context.Assets = &assets;
		scene.SetRuntimeContext(context);
		const Entity container = scene.CreateEntity("Container");

		// Section 5.6.3 step 4: a field the spawn params set replaces the prefab
		// root's own, and one they leave out keeps it.
		Scene::PrefabSpawnParams spawn;
		spawn.Translation = glm::vec3(4.0f, 0.0f, 0.0f);
		spawn.Name = "Spawned";
		spawn.Parent = container;

		Entity root = scene.InstantiatePrefab(prefabHandle, spawn);
		REQUIRE_MESSAGE(root.IsValid(), "the prefab instantiates");
		CHECK_MESSAGE(root.GetName() == "Spawned", "the Name spawn param lands");
		CHECK(root.GetParent() == container);
		CHECK_MESSAGE(
			root.GetComponent<TransformComponent>().Translation == glm::vec3(4.0f, 0.0f, 0.0f), "the Translation spawn param lands");
		CHECK_MESSAGE(root.GetComponent<TransformComponent>().Scale == glm::vec3(2.0f, 2.0f, 2.0f),
			"the field no spawn param set keeps the prefab's own value");

		// Section 5.6.3 step 2: forcedIds are the pre-order UUIDs the instantiate
		// command recorded on its first execution, so redoing it recreates the same
		// entities rather than a second set.
		std::vector<UUID> recorded;
		recorded.push_back(UUID());
		recorded.push_back(UUID());

		Entity redo = scene.InstantiatePrefab(prefabHandle, Scene::PrefabSpawnParams{}, recorded);
		REQUIRE_MESSAGE(redo.IsValid(), "the prefab instantiates with forced ids");
		const std::vector<UUID> redoIds = SubtreeUUIDs(redo);
		REQUIRE_MESSAGE(redoIds.size() == 2, "the redo holds the prefab's two entities");
		CHECK(redo.GetUUID() == recorded[0]);
		CHECK(redoIds[1] == recorded[1]);
		CHECK_MESSAGE(redo.GetUUID() != root.GetUUID(), "the forced ids are not the ones the first instance got");
	}

	TEST_CASE("Prefab: runtime instantiate calls OnCreate after subtree exists")
	{
		TestEnvironment env;
		InitRegistry();
		PrefabTestAssets assets;
		RuntimeContext context;
		context.Assets = &assets;
		Basalt::Scripting::ScriptEngine engine;
		const Basalt::Scripting::ScriptSessionSettings settings{};
		context.Scripts = &engine;

		RegisterScript(assets, AssetHandle(0xC1), ChildScript, "Scripts/Child.lua");

		// The scripted child sits beside a sibling, so the parent's children the
		// script reads in OnCreate include both itself and the other one.
		Scene source("RuntimeSource");
		Entity sourceRoot = source.CreateEntity("Root");
		Entity sourceChild = source.CreateEntity("Child", sourceRoot);
		source.CreateEntity("Sibling", sourceRoot);

		ScriptComponent& script = sourceChild.AddComponent<ScriptComponent>();
		script.Script = AssetHandle(0xC1);

		const AssetHandle prefabHandle(0xC2);
		RegisterPrefab(assets, prefabHandle, MakePrefab(source, sourceRoot));

		Scene scene("RuntimeScene");
		CHECK_MESSAGE(engine.BeginSession(settings).IsOk(), "the session starts");
		CHECK_MESSAGE(scene.OnRuntimeStart(context).IsOk(), "the scene starts");

		// Section 5.6.3 steps 5 and 6: the instance is created while the scene is
		// running, its script is queued, and the queue drains only once the outermost
		// instantiation has deserialized the whole subtree.
		Entity instance = scene.InstantiatePrefab(prefabHandle);
		REQUIRE_MESSAGE(instance.IsValid(), "the prefab instantiates at runtime");

		const std::vector<Entity> children = instance.GetChildren();
		REQUIRE_MESSAGE(children.size() == 2, "the instance has the prefab's child and sibling");

		Entity child;
		for (const Entity& entity : children)
		{
			if (entity.GetName() == "Child")
			{
				child = entity;
			}
		}
		REQUIRE_MESSAGE(child.IsValid(), "the instance carries the scripted child");

		const sol::table log = Basalt::Testing::ScriptLogOf(engine, child);
		REQUIRE_MESSAGE(log.valid(), "the child has a script instance");

		const std::vector<std::string> expected = { "parent:Root", "sibling:Child", "sibling:Sibling" };
		CHECK_MESSAGE(Basalt::Testing::ReadScriptLog(log) == expected, "OnCreate saw the finished subtree");
	}
}
