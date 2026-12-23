// Prefab tests, docs/design/13-Testing.md section 13.3's Prefab table, over the
// document format of 05-ECS-Scene.md section 5.6.1 and the instantiation steps of
// section 5.6.3.
//
// The cases here walk 05-ECS-Scene.md section 5.6 from instantiation (M14.1)
// through overrides and propagation (M14.2) to apply, revert, unpack and the
// nested-instance rule of section 5.6.6 (M14.3). The hook that makes a script's
// OnCreate observable is asserted on its own in RuntimeUpdateTests.cpp.

#include "Basalt/Asset/Prefab.h"

#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/PrefabSystem.h"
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

#include <cmath>
#include <set>
#include <string>
#include <utility>
#include <vector>

using Basalt::AssetHandle;
using Basalt::AssetMetadata;
using Basalt::AudioSourceComponent;
using Basalt::ComponentRegistry;
using Basalt::CreateRef;
using Basalt::Entity;
using Basalt::LogLevel;
using Basalt::LogRecord;
using Basalt::MeshComponent;
using Basalt::Prefab;
using Basalt::PrefabComponent;
using Basalt::PrefabSystem;
using Basalt::Ref;
using Basalt::Result;
using Basalt::RigidBodyComponent;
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
	Json::Document MakePrefabDocument(Scene& source, Entity root)
	{
		Json::Document entities = SceneSerializer::SerializeEntities(source, root);

		Json::Document document = Json::Document::object();
		document["Format"] = "Prefab";
		document["Version"] = 1;
		document["Root"] = root.GetUUID().ToString();
		document["Entities"] = std::move(entities);
		return document;
	}

	Ref<Prefab> MakePrefab(Scene& source, Entity root)
	{
		auto prefab = CreateRef<Prefab>();
		prefab->SetData(MakePrefabDocument(source, root), root.GetUUID());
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

	// The subtree the override and propagation cases work from: a root and a child,
	// the child carrying the Mesh and the RigidBody whose fields sections 5.6.4 and
	// 5.6.5 are about.
	struct PrefabFixture
	{
		PrefabTestAssets assets;
		Scene source{ "PrefabSource" };
		Scene scene{ "PrefabScene" };
		Ref<Prefab> prefab;
		AssetHandle prefabHandle;
		UUID sourceMaterial;
		Entity sourceRoot;
		Entity sourceChild;
		Entity sourceGrand;

		PrefabFixture() : prefabHandle(0xD1), sourceMaterial(0xD3)
		{
			// Serializing the subtree writes its components through the registry,
			// which no test main initialises, so a fixture built without this would
			// quietly produce a prefab whose entities carry nothing.
			InitRegistry();

			sourceRoot = source.CreateEntity("Root");
			sourceChild = source.CreateEntity("Child", sourceRoot);
			sourceChild.AddComponent<MeshComponent>().Materials = { sourceMaterial };
			sourceChild.AddComponent<RigidBodyComponent>().Mass = 5.0f;

			prefab = MakePrefab(source, sourceRoot);
			RegisterPrefab(assets, prefabHandle, prefab);

			// Section 5.6.3 step 1 resolves the prefab through the runtime context's
			// asset manager, so a scene that never runs still needs one.
			RuntimeContext context;
			context.Assets = &assets;
			scene.SetRuntimeContext(context);
		}

		Entity Instantiate() { return scene.InstantiatePrefab(prefabHandle); }

		// What the prefab asserts now: the source subtree re-serialised into the
		// registered asset, the way a save or a re-import replaces its contents.
		void Refresh() { prefab->SetData(MakePrefabDocument(source, sourceRoot), sourceRoot.GetUUID()); }
	};

	Entity ChildOf(Entity root)
	{
		for (const Entity& child : root.GetChildren())
		{
			if (child.GetName() == "Child")
			{
				return child;
			}
		}
		return {};
	}

	std::vector<std::string> OverridesOf(Entity entity)
	{
		const PrefabComponent* marker = entity.TryGetComponent<PrefabComponent>();
		return marker == nullptr ? std::vector<std::string>{} : marker->Overrides;
	}

	// The child's mass in the prefab document, rewritten in place: the source of truth
	// the propagation cases move underneath their instances.
	void SetPrefabMass(const Ref<Prefab>& prefab, Entity sourceRoot, double mass)
	{
		Json::Document document = prefab->GetDocument();
		for (Json::Document& entry : document["Entities"])
		{
			if (entry.value("Name", std::string()) != "Child") continue;
			entry["Components"]["RigidBody"]["Mass"] = mass;
		}
		prefab->SetData(std::move(document), sourceRoot.GetUUID());
	}

	bool CloseTo(float value, float expected)
	{
		return std::fabs(value - expected) < 0.0001f;
	}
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

	TEST_CASE("Prefab: overrides are tracked")
	{
		TestEnvironment env;
		InitRegistry();
		PrefabFixture fixture;

		Entity root = fixture.Instantiate();
		REQUIRE_MESSAGE(root.IsValid(), "the prefab instantiates");
		Entity child = ChildOf(root);
		REQUIRE_MESSAGE(child.IsValid(), "the instance carries the prefab's child");

		// Section 5.6.4's first rule needs no edit at all: an instance root's
		// Transform and Parent are instance-local, and no path is stored for them.
		CHECK_MESSAGE(PrefabSystem::IsOverridden(root, "Transform"), "the root's Transform is instance-local");
		CHECK_MESSAGE(PrefabSystem::IsOverridden(root, "Transform.Translation"), "so is a field of it");
		CHECK_MESSAGE(PrefabSystem::IsOverridden(root, "Parent"), "and so is the root's Parent");
		CHECK_MESSAGE(OverridesOf(root).empty(), "and none of the three is a stored path");
		CHECK_MESSAGE(!PrefabSystem::IsOverridden(child, "Transform.Translation"), "a child of the instance is not exempt");

		// An edit that leaves the value different from the prefab's records the path.
		child.GetComponent<MeshComponent>().Materials = { UUID(0xD4) };
		const std::vector<std::string> materialPath = { "Mesh.Materials" };
		PrefabSystem::RecordChanges(fixture.assets, child, materialPath);
		CHECK_MESSAGE(OverridesOf(child) == materialPath, "the edited path is claimed by the instance");
		CHECK_MESSAGE(PrefabSystem::IsOverridden(child, "Mesh.Materials"), "and reads as overridden");

		// Recording compares rather than remembers, so setting the value back to the
		// prefab's drops the path again without the caller saying so.
		child.GetComponent<MeshComponent>().Materials = { fixture.sourceMaterial };
		PrefabSystem::RecordChanges(fixture.assets, child, materialPath);
		CHECK_MESSAGE(OverridesOf(child).empty(), "setting the value back un-claims the path");

		// A path the reflection does not describe is not stored.
		const std::vector<std::string> unknownPath = { "Mesh.Nope" };
		PrefabSystem::RecordChanges(fixture.assets, child, unknownPath);
		CHECK_MESSAGE(OverridesOf(child).empty(), "a path the reflection does not describe is not stored");
	}

	TEST_CASE("Prefab: propagation updates non-overridden fields")
	{
		TestEnvironment env;
		InitRegistry();
		PrefabFixture fixture;

		Entity first = fixture.Instantiate();
		Entity second = fixture.Instantiate();
		REQUIRE_MESSAGE(first.IsValid(), "the first instance exists");
		REQUIRE_MESSAGE(second.IsValid(), "the second instance exists");
		Entity secondChild = ChildOf(second);
		REQUIRE_MESSAGE(secondChild.IsValid(), "the second instance carries the prefab's child");

		// The second instance claims RigidBody.Mass, the way an inspector edit would.
		secondChild.GetComponent<RigidBodyComponent>().Mass = 20.0f;
		const std::vector<std::string> massPath = { "RigidBody.Mass" };
		PrefabSystem::RecordChanges(fixture.assets, secondChild, massPath);
		REQUIRE_MESSAGE(OverridesOf(secondChild) == massPath, "the instance claims RigidBody.Mass");

		// The prefab changes underneath both instances.
		SetPrefabMass(fixture.prefab, fixture.sourceRoot, 50.0);
		const int instances = PrefabSystem::Propagate(fixture.scene, fixture.assets, fixture.prefabHandle);
		CHECK_MESSAGE(instances == 2, "both instances are propagated");

		// Re-fetched rather than held: propagation may add or remove components, which
		// invalidates every component reference in the scene.
		const float firstMass = ChildOf(first).GetComponent<RigidBodyComponent>().Mass;
		const float secondMass = ChildOf(second).GetComponent<RigidBodyComponent>().Mass;
		CHECK_MESSAGE(CloseTo(firstMass, 50.0f), "the instance that claimed nothing takes the prefab's new mass");
		CHECK_MESSAGE(CloseTo(secondMass, 20.0f), "the instance that claimed the field keeps its own");

		// Matching the prefab again drops the claim, so the next change to the prefab
		// reaches this instance too.
		secondChild.GetComponent<RigidBodyComponent>().Mass = 50.0f;
		PrefabSystem::RecordChanges(fixture.assets, secondChild, massPath);
		CHECK_MESSAGE(OverridesOf(secondChild).empty(), "matching the prefab again drops the claim");
		SetPrefabMass(fixture.prefab, fixture.sourceRoot, 80.0);
		PrefabSystem::Propagate(fixture.scene, fixture.assets, fixture.prefabHandle);
		CHECK_MESSAGE(CloseTo(ChildOf(second).GetComponent<RigidBodyComponent>().Mass, 80.0f),
			"and an instance that claims nothing follows the next change too");
	}

	TEST_CASE("Prefab: propagation adds and removes components and entities")
	{
		TestEnvironment env;
		InitRegistry();
		PrefabFixture fixture;

		Entity instance = fixture.Instantiate();
		REQUIRE_MESSAGE(instance.IsValid(), "the instance exists");
		Entity child = ChildOf(instance);
		REQUIRE_MESSAGE(child.IsValid(), "the instance carries the prefab's child");
		CHECK_MESSAGE(child.TryGetComponent<AudioSourceComponent>() == nullptr, "the child starts without an audio source");
		CHECK_MESSAGE(child.GetChildren().empty(), "and without children");

		// The prefab gains an audio source on the child and a child of its own.
		fixture.sourceChild.AddComponent<AudioSourceComponent>();
		fixture.sourceGrand = fixture.source.CreateEntity("Grandchild", fixture.sourceChild);
		fixture.Refresh();
		PrefabSystem::Propagate(fixture.scene, fixture.assets, fixture.prefabHandle);

		CHECK_MESSAGE(child.TryGetComponent<AudioSourceComponent>() != nullptr, "the component the prefab gained arrives");
		const std::vector<Entity> added = child.GetChildren();
		REQUIRE_MESSAGE(added.size() == 1, "the entity the prefab gained arrives");
		CHECK_MESSAGE(added.front().GetName() == "Grandchild", "under the right parent");
		const PrefabComponent* marker = added.front().TryGetComponent<PrefabComponent>();
		REQUIRE_MESSAGE(marker != nullptr, "and it knows which part of the prefab it is");
		CHECK_MESSAGE(marker->Prefab == fixture.prefabHandle, "pointing at that prefab");

		// Then the prefab loses both again.
		fixture.sourceChild.RemoveComponent<AudioSourceComponent>();
		fixture.source.DestroyEntity(fixture.sourceGrand);
		fixture.Refresh();
		PrefabSystem::Propagate(fixture.scene, fixture.assets, fixture.prefabHandle);

		CHECK_MESSAGE(child.TryGetComponent<AudioSourceComponent>() == nullptr, "the component the prefab dropped is removed");
		CHECK_MESSAGE(child.GetChildren().empty(), "and the entity the prefab dropped is destroyed");
	}

	TEST_CASE("Prefab: apply revert and unpack")
	{
		Basalt::Testing::TestEnvironment environment;
		PrefabFixture fixture;
		Entity root = fixture.Instantiate();
		Entity child = ChildOf(root);
		REQUIRE_MESSAGE(child.IsValid(), "the instance has the prefab's child");

		// Two claims: one field the prefab disagrees with, and a component the prefab
		// does not have.
		child.GetComponent<RigidBodyComponent>().Mass = 12.0f;
		child.AddComponent<AudioSourceComponent>();
		const std::vector<std::string> touched = { "RigidBody.Mass", "AudioSource" };
		PrefabSystem::RecordChanges(fixture.assets, child, touched);
		const std::vector<std::string> both = { "AudioSource", "RigidBody.Mass" };
		CHECK_MESSAGE(OverridesOf(child) == both, "both edits are claimed");

		// Apply: the instance writes its values into the prefab and stops claiming.
		const Result<Json::Document> applied = PrefabSystem::ApplyOverrides(fixture.scene, fixture.assets, fixture.prefabHandle, root);
		REQUIRE_MESSAGE(applied.IsOk(), "apply of an instance of a loaded prefab succeeds");
		CHECK_MESSAGE(OverridesOf(child).empty(), "apply clears the claims");
		fixture.prefab->SetData(applied.GetValue(), fixture.prefab->GetRootEntity());

		Json::Document written = fixture.prefab->GetDocument();
		Json::Document* prefabChild = nullptr;
		for (Json::Document& entry : written["Entities"])
		{
			if (entry["ID"] == fixture.sourceChild.GetUUID().ToString()) prefabChild = &entry;
		}
		REQUIRE_MESSAGE(prefabChild != nullptr, "the child is in the prefab");
		CHECK_MESSAGE((*prefabChild)["Components"]["RigidBody"]["Mass"] == 12.0, "apply wrote the field into the prefab");
		CHECK_MESSAGE((*prefabChild)["Components"].contains("AudioSource"), "and the component the instance added");

		// What the prefab now states is what the instance keeps, so propagating changes
		// nothing on it. That is what "apply" means from the instance's side.
		PrefabSystem::Propagate(fixture.scene, fixture.assets, fixture.prefabHandle);
		CHECK_MESSAGE(CloseTo(child.GetComponent<RigidBodyComponent>().Mass, 12.0f), "the applied value is what the instance keeps");

		// The prefab moves underneath a fresh claim, which is the state revert exists
		// to undo.
		fixture.sourceChild.GetComponent<RigidBodyComponent>().Mass = 1.0f;
		fixture.Refresh();
		child.GetComponent<RigidBodyComponent>().Mass = 42.0f;
		const std::vector<std::string> massOnly = { "RigidBody.Mass" };
		PrefabSystem::RecordChanges(fixture.assets, child, massOnly);
		CHECK_MESSAGE(!OverridesOf(child).empty(), "the instance claims the mass again");

		PrefabSystem::RevertOverrides(fixture.scene, fixture.assets, fixture.prefabHandle, root);
		CHECK_MESSAGE(OverridesOf(child).empty(), "revert clears every claim on the instance");
		CHECK_MESSAGE(CloseTo(child.GetComponent<RigidBodyComponent>().Mass, 1.0f), "revert restores the prefab's value");

		// Unpack: the whole subtree becomes ordinary entities.
		const Entity extra = fixture.scene.CreateEntity("Extra", root);
		PrefabSystem::Unpack(root);
		CHECK_MESSAGE(root.TryGetComponent<PrefabComponent>() == nullptr, "unpack removes the marker from the root");
		CHECK_MESSAGE(child.TryGetComponent<PrefabComponent>() == nullptr, "and from its children");
		CHECK_MESSAGE(extra.TryGetComponent<PrefabComponent>() == nullptr, "including an entity that never had one");
		CHECK_MESSAGE(PrefabSystem::IsOverridden(root, "Transform.Translation") == false,
			"and the root's transform stops counting as instance-local");
	}

	// Section 10.3.4's right-click on one overridden field reverts that field alone,
	// which is 05-ECS-Scene.md section 5.6.5's revert narrowed by path: the rest of what
	// the instance claims stays claimed.
	TEST_CASE("Scene: reverting one override path leaves the instance's other claims")
	{
		Basalt::Testing::TestEnvironment environment;
		PrefabFixture fixture;

		const Entity root = fixture.Instantiate();
		Entity child = ChildOf(root);
		REQUIRE_MESSAGE(child.IsValid(), "the prefab's child came across");

		// The prefab states a mass the instance disagrees with, plus a component the
		// prefab does not have at all.
		fixture.sourceChild.GetComponent<RigidBodyComponent>().Mass = 1.0f;
		fixture.Refresh();
		child.GetComponent<RigidBodyComponent>().Mass = 42.0f;
		child.AddComponent<AudioSourceComponent>();
		const std::vector<std::string> touched = { "RigidBody.Mass", "AudioSource" };
		PrefabSystem::RecordChanges(fixture.assets, child, touched);
		CHECK_MESSAGE(OverridesOf(child).size() == 2, "the instance claims both");

		// One field goes back to the prefab; the component stays the instance's own.
		const std::vector<std::string> massPath = { "RigidBody.Mass" };
		PrefabSystem::RevertOverrides(fixture.scene, fixture.assets, fixture.prefabHandle, root, massPath);
		CHECK_MESSAGE(CloseTo(child.GetComponent<RigidBodyComponent>().Mass, 1.0f), "the reverted field takes the prefab's value");
		const std::vector<std::string> left = { "AudioSource" };
		CHECK_MESSAGE(OverridesOf(child) == left, "and only that claim comes off");
		CHECK_MESSAGE(child.HasComponent<AudioSourceComponent>(), "the component the instance added is still there");

		// An empty list is the whole of section 5.6.5's revert, which is what it was
		// before the paths existed.
		PrefabSystem::RevertOverrides(fixture.scene, fixture.assets, fixture.prefabHandle, root);
		CHECK_MESSAGE(OverridesOf(child).empty(), "reverting with no paths clears every claim");
	}

	TEST_CASE("Prefab: nested instances are unpacked on create")
	{
		Basalt::Testing::TestEnvironment environment;
		PrefabFixture fixture;
		// A subtree that already is an instance: nesting a prefab inside a prefab is
		// not supported in 1.0 (05-ECS-Scene.md section 5.6.6).
		Entity outer = fixture.scene.CreateEntity("Outer");
		Entity inner = fixture.Instantiate();
		REQUIRE(fixture.scene.SetParent(inner, outer).IsOk());

		const Result<Json::Document> document = PrefabSystem::CreatePrefabDocument(fixture.scene, outer);
		REQUIRE_MESSAGE(document.IsOk(), "creating a prefab document from a valid entity succeeds");
		CHECK_MESSAGE(document.GetValue()["Format"] == "Prefab", "the document is a prefab");
		CHECK_MESSAGE(document.GetValue()["Root"] == outer.GetUUID().ToString(), "rooted at the entity it was made from");

		std::size_t prefabs = 0;
		for (const Json::Document& entry : document.GetValue()["Entities"])
		{
			const Json::Document* components = entry.contains("Components") ? &entry["Components"] : nullptr;
			if (components != nullptr && components->contains("Prefab")) ++prefabs;
		}
		CHECK_MESSAGE(prefabs == 0, "the nested instance was unpacked into the new prefab");

		std::size_t warnings = 0;
		for (const LogRecord& record : environment.GetLogRecords(LogLevel::Warn))
		{
			if (record.Message.find("was unpacked into the new prefab") != std::string::npos) ++warnings;
		}
		CHECK_MESSAGE(warnings == 1, "and exactly one Warn names it");

		// Section 5.6.2 step 2 is the editor's file write; step 3 is the marking, which
		// is what this asserts.
		const AssetHandle created = AssetHandle(0xD9);
		RegisterPrefab(fixture.assets, created, MakePrefab(fixture.scene, outer));
		PrefabSystem::CreatePrefabInstance(fixture.scene, outer, created);
		CHECK_MESSAGE(outer.TryGetComponent<PrefabComponent>() != nullptr, "the source root became an instance");
		CHECK_MESSAGE(inner.TryGetComponent<PrefabComponent>() != nullptr, "so did the unpacked child");
		CHECK_MESSAGE(outer.TryGetComponent<PrefabComponent>()->SourceEntity == outer.GetUUID(), "pointing at itself in the prefab");
		CHECK_MESSAGE(OverridesOf(outer).empty(), "with no claims yet");
	}
}
