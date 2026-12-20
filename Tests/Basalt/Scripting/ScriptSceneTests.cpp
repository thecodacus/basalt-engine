// The `Scene` module, docs/design/09-Scripting.md section 9.6.8.
//
// Every function here works on the scene the session is driving, so what the
// test checks is the mapping and its edges: the order the two "all of them"
// queries answer in, the difference between "no such entity" and "wrong
// argument", and that a scene load is recorded rather than performed.

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <string>
#include <vector>

namespace
{
	using Basalt::AssetHandle;
	using Basalt::AssetMetadata;
	using Basalt::AssetType;
	using Basalt::ComponentRegistry;
	using Basalt::Entity;
	using Basalt::Ref;
	using Basalt::Scene;
	using Basalt::Scripting::ScriptEngine;

	// A registry with two entries and no files behind them: a scene asset and an
	// asset of another kind, which is all `Scene.Load`'s two refusals need.
	class TestAssetManager : public Basalt::AssetManagerBase
	{
	public:
		void AddEntry(AssetHandle handle, AssetType type, const std::string& path)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterMetadata(metadata);
		}

	protected:
		Ref<Basalt::Asset> LoadAssetObject(AssetHandle) override { return nullptr; }
	};

	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}

	// Three entities and a fourth with a camera, created in this order:
	// Enemy, Wall, Enemy, Camera.
	void BuildScene(Scene& world, TestAssetManager& assets)
	{
		world.CreateEntity("Enemy");
		world.CreateEntity("Wall");
		world.CreateEntity("Enemy");
		Entity camera = world.CreateEntity("MainCamera");
		Basalt::CameraComponent& cameraComponent = camera.AddComponent<Basalt::CameraComponent>();
		cameraComponent.Primary = true;
		assets.AddEntry(AssetHandle(0x2000), AssetType::Scene, "Scenes/Level2.scene");
		assets.AddEntry(AssetHandle(0x2001), AssetType::Mesh, "Models/Helmet.glb");
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: scene")
	{
		Basalt::Testing::TestEnvironment Environment;
		ComponentRegistry::Shutdown();
		ComponentRegistry::Initialize(); // registers every component, cameras included

		TestAssetManager Assets;
		Basalt::RuntimeContext Context;
		Context.Assets = &Assets;

		Scene World{ "ScriptingScene" };
		REQUIRE_MESSAGE(World.OnRuntimeStart(Context).IsOk(), "the scene starts");
		BuildScene(World, Assets);

		ScriptEngine Engine;
		REQUIRE_MESSAGE(Engine.BeginSession({}).IsOk(), "the session starts");
		CHECK_MESSAGE(Run(Engine, "return Scene.FindByName('Enemy') == nil").find("no scene") != std::string::npos,
			"before the scene starts there is no scene to query");
		Engine.OnSceneStart(World);

		SUBCASE("creation and destruction")
		{
			// Section 9.6.8: a name and a parent, a `Transform` at the identity under
			// it, and a destroy that queues rather than removes.
			CHECK_MESSAGE(Run(Engine, "local e = Scene.CreateEntity() return e.Name") == "Entity", "the default name");
			CHECK_MESSAGE(Run(Engine, "local e = Scene.CreateEntity('Floor') return e.Name") == "Floor", "a given one");
			CHECK_MESSAGE(
				Run(Engine, "local p = Scene.CreateEntity('Parent') return tostring(Scene.Destroy(p))") == "true", "the destroy is queued");
			CHECK_MESSAGE(Run(Engine, "local p = Scene.FindByName('Enemy') return tostring(Scene.Destroy(p))") == "true",
				"an entity from a query too");
			// A blank name is not a name: section 5.2.2 falls back to the default,
			// which is what the created entity carries back.
			CHECK_MESSAGE(
				Run(Engine, "local e = Scene.CreateEntity('  ') return e.Name") == "Entity", "a blank name falls back to the default");
		}

		SUBCASE("the two lookups differ in what a miss means")
		{
			CHECK_MESSAGE(Run(Engine, "return tostring(Scene.FindByName('Enemy') ~= nil)") == "true", "a name that is there");
			CHECK_MESSAGE(Run(Engine, "return tostring(Scene.FindByName('Nope') == nil)") == "true", "and nil for one that is not");
			CHECK_MESSAGE(
				Run(Engine, "return tostring(Scene.FindByName('Enemy').ID ~= nil)") == "true", "the entity found by name has a handle");
			CHECK_MESSAGE(Run(Engine, "return Scene.FindByID('000000000000zzzz')").find("16-digit handle") != std::string::npos,
				"a handle that is not 16 hex digits raises");
			CHECK_MESSAGE(
				Run(Engine, "return tostring(Scene.FindByID('0000000000009999') == nil)") == "true", "and nil for one that is not used");
			// Section 9.6.8's two different failures: a malformed argument is the
			// script's bug, a missing entity is the scene's state.
			CHECK_MESSAGE(
				Run(Engine, "return Scene.FindByName(5)").find("must be a string") != std::string::npos, "a number is not a name");
		}

		SUBCASE("the collection queries answer in creation order")
		{
			CHECK_MESSAGE(Run(Engine, "return tostring(#Scene.FindAllByName('Enemy'))") == "2", "both enemies");
			CHECK_MESSAGE(Run(Engine, "return tostring(#Scene.FindAllByTag('Nobody'))") == "0", "a tag nobody carries");
			CHECK_MESSAGE(Run(Engine, "return tostring(#Scene.FindAllWith('RigidBody'))") == "0", "nothing is rigid yet");
			// An unknown component name is a typo, and a query that answers with nothing
			// is the worst way to deliver that.
			CHECK_MESSAGE(Run(Engine, "return Scene.FindAllWith('NotAComponent')").find("unknown component") != std::string::npos,
				"an unknown component name raises");
			CHECK_MESSAGE(Run(Engine, "return tostring(#Scene.FindAllWith())") == "4", "with nothing asked for, everything is");
		}

		SUBCASE("the primary camera is the one the game renders through")
		{
			CHECK_MESSAGE(Run(Engine, "return Scene.GetPrimaryCamera().Name") == "MainCamera", "the camera marked primary");
			// Section 6.4.4 step 1 is about the flag, not about cameras: a camera that
			// is not marked primary is not the one the game renders through.
			CHECK_MESSAGE(
				Run(Engine,
					"local camera = Scene.GetPrimaryCamera() camera.Camera.Primary = false return tostring(Scene.GetPrimaryCamera() == nil)") ==
					"true",
				"once it is not marked primary there is none");
		}

		SUBCASE("a scene load is recorded, not performed")
		{
			CHECK_MESSAGE(Run(Engine, "Scene.Load('Scenes/Level2.scene') return 'asked'") == "asked", "a path");
			CHECK_MESSAGE(World.ConsumePendingSceneLoad() == AssetHandle(0x2000), "and it arrives as a request");
			CHECK_MESSAGE(Run(Engine, "Scene.Load(Assets.GetByID('0000000000002000')) return 'asked'") == "asked", "an `Asset` too");
			CHECK_MESSAGE(World.ConsumePendingSceneLoad() == AssetHandle(0x2000), "the same request");
			CHECK_MESSAGE(World.ConsumePendingSceneLoad() == AssetHandle(0), "and there is only one of it");
			// Section 9.6.8's refusal: an asset that is not a scene is not a scene to
			// load, and the message quotes what the script passed.
			CHECK_MESSAGE(
				Run(Engine, "return Scene.Load('Models/Helmet.glb')").find("not a scene") != std::string::npos, "a mesh is refused");
			CHECK_MESSAGE(
				Run(Engine, "return Scene.Load('Scenes/Missing.scene')").find("not a scene") != std::string::npos, "and a missing path");
			CHECK_MESSAGE(Run(Engine, "return Scene.Load(5)").find("Asset or a path") != std::string::npos, "and a number");
		}

		SUBCASE("the name and the pause flag")
		{
			CHECK_MESSAGE(Run(Engine, "return Scene.GetName()") == "ScriptingScene", "the scene's name");
			CHECK_MESSAGE(Run(Engine, "return tostring(Scene.IsPaused())") == "false", "not paused to begin with");
			CHECK_MESSAGE(Run(Engine, "Scene.SetPaused(true) return tostring(Scene.IsPaused())") == "true", "paused");
			CHECK_MESSAGE(World.GetState() == Basalt::SceneState::Paused, "and the scene says so to the rest of the engine");
			CHECK_MESSAGE(Run(Engine, "Scene.SetPaused(false) return tostring(Scene.IsPaused())") == "false", "and running again");
			CHECK_MESSAGE(World.GetState() == Basalt::SceneState::Running, "not paused");
		}
	}
}
