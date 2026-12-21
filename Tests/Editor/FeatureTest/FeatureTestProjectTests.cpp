// The FeatureTest project's own tests, docs/design/13-Testing.md section 13.6.2
// (component coverage) and section 13.3.3's `FeatureTest:` rows: the project is
// the gate's subject, so these cases read it the way every consumer does -- as an
// open editor with the startup scene loaded -- rather than as data on disk.
//
// `FeatureTest: every component present with non-default fields` is what makes the
// project a coverage instrument: a component that no entity carries, or a field
// that is default in every entity, is a part of the API nothing exercises. The
// round-trip is the inverse guarantee: what the project commits is exactly what
// the engine writes, so a scene the engine cannot reproduce byte for byte is
// never the scene under test.

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Renderer/DebugRenderer.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/TestUtils.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Gizmos/EditorDebugDraw.h"
#include "Editor/Selection.h"

#include <doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

using Basalt::ComponentDescriptor;
using Basalt::ComponentRegistry;
using Basalt::Entity;
using Basalt::FieldFlags;
using Basalt::Result;
using Basalt::Scene;
using Basalt::SceneSerializer;
using Basalt::Editor::EditorContext;
using Basalt::Editor::EditorLayer;
using Basalt::Editor::PlayState;
using Basalt::Testing::EditorFixtureOptions;
using Basalt::Testing::EditorTemplate;
using Basalt::Testing::HeadlessEditorFixture;

namespace
{
	// Whether `descriptor` is one every entity carries whatever the project says
	// (13-Testing.md section 13.6.2 step 1).
	bool IsAlwaysPresent(const ComponentDescriptor& descriptor)
	{
		return descriptor.Name == "ID" || descriptor.Name == "Name" || descriptor.Name == "Relationship" ||
			descriptor.Name == "WorldTransform";
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "FeatureTest: every component present with non-default fields")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* scene = context.GetEditScene();
		REQUIRE_MESSAGE(scene != nullptr, "the project opens with its startup scene");
		CHECK_MESSAGE(scene->GetEntityCount() > 0, "the startup scene is not empty");

		const std::vector<Entity> entities = scene->GetEntitiesInCreationOrder();
		REQUIRE_MESSAGE(entities.size() == scene->GetEntityCount(), "the iteration covers every entity");

		// One failure per missing item, so a run reports the whole gap and not the
		// first entry of it (section 13.6.2's last line).
		int missing = 0;

		for (const ComponentDescriptor& descriptor : ComponentRegistry::GetAll())
		{
			std::vector<Entity> carriers;
			for (Entity entity : entities)
			{
				if (descriptor.Has != nullptr && descriptor.Has(entity))
				{
					carriers.push_back(entity);
				}
			}

			if (carriers.empty())
			{
				// `Inactive` is a tag component: the registry stores no payload for
				// one and its descriptor carries no hooks (ReflectMacros.h), so its
				// presence is read the way the engine reads it -- the entity's Active
				// flag, which is what Entity::SetActive writes.
				if (descriptor.Name == "Inactive")
				{
					const bool anyInactive =
						std::any_of(entities.begin(), entities.end(), [](Entity entity) { return !entity.IsActive(); });
					if (!anyInactive)
					{
						const std::string message = "Component coverage: Inactive is on no entity";
						FAIL_CHECK(message);
						missing++;
					}
					continue;
				}
				if (IsAlwaysPresent(descriptor) == false)
				{
					const std::string message = "Component coverage: " + descriptor.Name + " is on no entity";
					FAIL_CHECK(message);
					missing++;
				}
				continue;
			}

			// Step 1: the four the engine adds itself are on every entity.
			if (IsAlwaysPresent(descriptor))
			{
				if (carriers.size() != entities.size())
				{
					const std::string message = "Component coverage: " + descriptor.Name + " is missing from some entities";
					FAIL_CHECK(message);
					missing++;
				}
				continue;
			}

			// Step 2: every serialized field is non-default on at least one entity.
			// `ID` is the random one section 13.6.2 excludes.
			for (const auto& field : descriptor.Fields)
			{
				if ((field.Flags & FieldFlags::Serialize) == FieldFlags::None)
				{
					continue;
				}
				if (descriptor.Name == "ID" && field.Name == "ID")
				{
					continue;
				}
				bool nonDefault = false;
				for (Entity entity : carriers)
				{
					void* component = descriptor.TryGet(entity);
					if (component == nullptr)
					{
						continue;
					}
					if (!field.IsDefault(component))
					{
						nonDefault = true;
						break;
					}
				}

				if (!nonDefault)
				{
					const std::string message = "Component coverage: " + descriptor.Name + "." + field.Name + " is default in every entity";
					FAIL_CHECK(message);
					missing++;
				}
			}
		}

		CHECK_MESSAGE(missing == 0, "the project leaves a part of the component API unexercised");
	}

	TEST_CASE_FIXTURE(HeadlessEditorFixture, "FeatureTest: scene round-trips")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		Scene* scene = layer.GetContext().GetEditScene();
		REQUIRE_MESSAGE(scene != nullptr, "the project opens with its startup scene");

		// What the project commits, read the way the engine reads it.
		const std::filesystem::path committed = GetProjectDirectory() / "Assets" / "Scenes" / "AllFeatures.scene";
		REQUIRE_MESSAGE(std::filesystem::exists(committed), "the committed scene file exists");
		const std::string committedText = Basalt::Testing::TestUtils::ReadTextFile(committed);

		// Serialize, write, read back, serialize again: nothing may move. The file
		// is written the way every engine file is (03 section 3.11.1).
		const std::string once = Basalt::Json::Dump(SceneSerializer::Serialize(*scene));
		const std::filesystem::path roundTrip = GetTempDirectory() / "AllFeatures.roundtrip.scene";
		{
			std::ofstream out(roundTrip, std::ios::binary | std::ios::trunc);
			REQUIRE_MESSAGE(out.is_open(), "the round-trip file can be written");
			out << once;
		}

		const std::string backText = Basalt::Testing::TestUtils::ReadTextFile(roundTrip);

		const Result<Basalt::Json::Document> parsed = Basalt::Json::Parse(backText, "AllFeatures.roundtrip.scene");
		if (!parsed.IsOk())
		{
			FAIL(("the written scene does not parse: " + parsed.GetError().Message).c_str());
		}
		const Basalt::Json::Document written = parsed.GetValue();
		const Basalt::Ref<Scene> reloaded = Basalt::CreateRef<Scene>("RoundTrip");
		const Result<void> loaded = SceneSerializer::Deserialize(written, *reloaded);
		if (!loaded.IsOk())
		{
			FAIL(("the written scene does not read back: " + loaded.GetError().Message).c_str());
		}
		const std::string twice = Basalt::Json::Dump(SceneSerializer::Serialize(*reloaded));

		CHECK_MESSAGE(once == twice, "a scene that was written and read back serializes differently");
		CHECK_MESSAGE(committedText == once, "the committed scene file is not what the engine writes for it");
	}

	// The scripted half of the play-isolation guarantee (13-Testing.md section
	// 13.3.3): the FeatureTest project's entities carry scripts that move things
	// every frame, so a session that runs 120 of them is a session that changes the
	// runtime scene on purpose -- and still may not touch the edit scene.
	TEST_CASE_FIXTURE(HeadlessEditorFixture, "Editor: play stop leaves edit scene unchanged")
	{
		EditorFixtureOptions options;
		options.Template = EditorTemplate::FeatureTest;
		Start(options);

		EditorLayer& layer = GetEditorLayer();
		EditorContext& context = layer.GetContext();
		Scene* editScene = context.GetEditScene();
		REQUIRE_MESSAGE(editScene != nullptr, "the project opens with its startup scene");

		const std::string before = Basalt::Json::Dump(SceneSerializer::Serialize(*editScene));
		const uint32_t entitiesBefore = editScene->GetEntityCount();

		const Result<void> started = layer.StartPlay();
		REQUIRE_MESSAGE(started.IsOk(), (started.IsOk() ? std::string("StartPlay") : started.GetError().Message).c_str());
		Scene* runtime = context.GetRuntimeScene().get();
		REQUIRE_MESSAGE(runtime != nullptr, "a session has a runtime scene");
		CHECK_MESSAGE(runtime != editScene, "the runtime scene is a copy");

		Tick(120);

		REQUIRE(layer.StopPlay().IsOk());
		CHECK(context.GetPlayState() == Basalt::Editor::PlayState::Edit);
		CHECK_MESSAGE(Basalt::Json::Dump(SceneSerializer::Serialize(*editScene)) == before, "120 scripted frames changed the edit scene");
		CHECK(editScene->GetEntityCount() == entitiesBefore);
	}

	// A manager that knows nothing but what the test registers, the way
	// AssetTests' stub does: the editor's manager resolves a mesh through the
	// derived-data cache (04-AssetSystem.md section 4.5) and a unit test has no
	// imported source file. The gizmo only ever sees an AssetManagerBase.
	class OutlineAssetManager : public Basalt::AssetManagerBase
	{
	protected:
		[[nodiscard]] Basalt::Ref<Basalt::Asset> LoadAssetObject(Basalt::AssetHandle handle) override
		{
			(void)handle;
			return nullptr;
		}
	};

	// Section 6.12.4 asks the viewport for every collider's wireframe, and a
	// MeshCollider's shape is its triangle list. This is the case that used to be
	// skipped with "a mesh collider has no single wireframe primitive".
	TEST_CASE("Editor: a mesh collider draws its own shape as an outline")
	{
		using namespace Basalt;

		OutlineAssetManager manager;
		BuiltinAssets::Register(manager, nullptr);
		const AssetHandle cube = AssetHandle(BuiltinAssets::MeshCube);

		Scene scene;
		Entity entity = scene.CreateEntity("MeshCollider");
		entity.AddComponent<MeshComponent>();
		entity.AddComponent<MeshColliderComponent>();

		DebugRenderer debug;
		Basalt::Editor::EditorDebugDrawOptions options;
		options.ShowAllColliders = true;
		options.Assets = &manager;
		options.ShowLights = false;
		options.ShowCameras = false;
		options.ShowAudio = false;
		const Basalt::Editor::Selection selection;

		// The component's own handle names the mesh when it names one.
		entity.GetComponent<MeshColliderComponent>().Mesh = cube;
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() > 0u, "a mesh collider with its own mesh handle drew no outline");
		const size_t cubeEdges = debug.GetVertexCount();

		// An invalid handle falls back to the entity's Mesh component (07-Physics.md
		// section 7.3.3), and the outline is the same one.
		entity.GetComponent<MeshColliderComponent>().Mesh = UUID::Invalid();
		entity.GetComponent<MeshComponent>().Mesh = cube;
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == cubeEdges, "the Mesh component's mesh is not the collider's outline");

		// The built-in Cube is 24 vertices and 36 indices, so 12 unique edges: 24
		// vertices. Every edge is emitted once, which is what makes this a wireframe and
		// not a soup -- a triangle soup would be 72.
		CHECK_MESSAGE(cubeEdges == 24u, "a mesh collider's outline is not the cube's twelve edges");

		// The shape is the mesh's own and follows the entity: a translated entity moves
		// the outline with it and keeps the same edge count.
		entity.GetComponent<TransformComponent>().Translation = glm::vec3(3.0F, 0.0F, 0.0F);
		TransformSystem::Update(scene);
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == cubeEdges, "moving the entity changed the collider's outline");

		// Section 7.3.3 makes a convex shape simulate a hull, and so does a dynamic body,
		// so both draw the hull's bounds rather than edges nobody can collide with.
		entity.GetComponent<MeshColliderComponent>().Convex = true;
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() > 0u, "a convex mesh collider contributes no outline at all");

		// An unresolvable mesh draws nothing rather than a shape the collider does not
		// have: no manager at all, and a handle nothing serves.
		options.Assets = nullptr;
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == 0u, "an unresolvable mesh collider drew a shape it cannot know");

		options.Assets = &manager;
		entity.GetComponent<MeshColliderComponent>().Convex = false;
		entity.GetComponent<MeshColliderComponent>().Mesh = AssetHandle(0x000000000000BEEFULL);
		entity.GetComponent<MeshComponent>().Mesh = AssetHandle(0x000000000000DEADULL);
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == 0u, "a mesh handle nothing serves drew a shape");
	}
}
