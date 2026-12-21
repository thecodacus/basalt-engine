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
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"
#include "Basalt/Physics/PhysicsSystem.h"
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
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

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

	// Jolt's process globals, as in `PhysicsBodyTests.cpp`: the collider outline
	// API builds a convex hull through Jolt (07-Physics.md section 7.3.3), and a
	// case with no Application has to bring the globals up itself. InitializeGlobal
	// is idempotent and ShutdownGlobal a no-op when nothing initialized, so the
	// guard is safe next to a fixture's own Application.
	class JoltGlobals
	{
	public:
		JoltGlobals() { Basalt::PhysicsSystem::InitializeGlobal(); }
		~JoltGlobals() { Basalt::PhysicsSystem::ShutdownGlobal(); }
		JoltGlobals(const JoltGlobals&) = delete;
		JoltGlobals& operator=(const JoltGlobals&) = delete;
	};

	// Whether `point` lies within `epsilon` of one of `points`. The hull's own
	// vertex order is not the mesh's, so the comparisons below go through this
	// rather than through an index.
	bool NearAny(const std::vector<glm::vec3>& points, const glm::vec3& point, float epsilon)
	{
		for (const glm::vec3& candidate : points)
			if (glm::length(candidate - point) < epsilon) return true;
		return false;
	}

	// Whether one of the drawn vertices lies within `epsilon` of `point`.
	bool NearVertex(std::span<const Basalt::DebugVertex> vertices, const glm::vec3& point, float epsilon)
	{
		for (const Basalt::DebugVertex& vertex : vertices)
			if (glm::length(vertex.Position - point) < epsilon) return true;
		return false;
	}

	// The collider outlines are drawn in the overlay pass (no depth, so they show
	// through the mesh they belong to), so a test that asserts their world-space
	// coordinates reads both vertex lists, depth pass and overlay pass.
	std::vector<Basalt::DebugVertex> AllDebugVertices(const Basalt::DebugRenderer& debug)
	{
		std::vector<Basalt::DebugVertex> all;
		all.assign(debug.GetVertices().begin(), debug.GetVertices().end());
		const std::span<const Basalt::DebugVertex> overlay = debug.GetOverlayVertices();
		all.insert(all.end(), overlay.begin(), overlay.end());
		return all;
	}

	// A tetrahedron: four points with volume. Its convex hull is itself -- six
	// edges, twelve drawn vertices -- where a bounding box would be twelve edges
	// and twenty-four. That difference is what tells a hull wireframe from a box.
	Basalt::Ref<Basalt::Mesh> MakeTetrahedronMesh()
	{
		const std::vector<glm::vec3> positions{
			{ 0.0F, 0.0F, 0.0F },
            { 1.0F, 0.0F, 0.0F },
            { 0.5F, 1.0F, 0.0F },
            { 0.5F, 0.5F, 1.0F }
		};
		const std::vector<uint32_t> indices{ 0, 2, 1, 0, 3, 2, 1, 3, 0, 2, 3, 1 };
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(positions, std::vector<Basalt::VertexAttributes>{}, indices, {}, {});
		return mesh;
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
	public:
		// Registers a mesh the way the editor's manager serves one: by handle, with
		// the metadata the gizmo's lookup needs. The gizmo only ever sees an
		// AssetManagerBase, so this is all the test needs (04-AssetSystem.md
		// section 4.5).
		void AddMesh(Basalt::AssetHandle handle, Basalt::Ref<Basalt::Mesh> mesh)
		{
			Basalt::AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Path = "test://Tetrahedron";
			RegisterAsset(std::move(mesh), std::move(metadata));
		}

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

		// The hull path builds the shape through Jolt, and there is no Application
		// here to bring Jolt's process globals up: the case owns the guard.
		JoltGlobals joltGlobals;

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

		// The component's own handle names the mesh when it names one. A non-convex
		// mesh collider on a static body is the triangle mesh itself (section
		// 7.3.3), so the outline is the mesh's own triangle wireframe -- the Convex
		// default is true, so the case says so rather than relying on it.
		entity.GetComponent<MeshColliderComponent>().Mesh = cube;
		entity.GetComponent<MeshColliderComponent>().Convex = false;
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

		// The built-in Cube is 24 unshared vertices -- four per face, six faces --
		// and twelve triangles. Each face contributes five unique edges, its four
		// boundary edges and its diagonal, and no edge is shared between faces, so
		// the triangle wireframe is 30 edges: 60 vertices. Every edge is emitted
		// once, which is what makes this a wireframe and not a soup -- a triangle
		// soup would be 72.
		CHECK_MESSAGE(cubeEdges == 60u, "a mesh collider's outline is not the cube's triangle wireframe");

		// The shape is the mesh's own and follows the entity: a translated entity moves
		// the outline with it and keeps the same edge count.
		entity.GetComponent<TransformComponent>().Translation = glm::vec3(3.0F, 0.0F, 0.0F);
		TransformSystem::Update(scene);
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == cubeEdges, "moving the entity changed the collider's outline");

		// Section 7.3.3 makes a convex shape simulate a hull, and so does a dynamic
		// body, so both draw the hull's own wireframe. The cube's hull is the cube:
		// eight points and twelve edges, 24 vertices -- fewer than the triangle
		// wireframe's 30, because the hull has no face diagonals.
		entity.GetComponent<MeshColliderComponent>().Convex = true;
		debug.Clear();
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == 24u, "a convex mesh collider does not draw its hull's wireframe");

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

	// The built-in cone's collider outline: the regression test for the built-in
	// mesh error asset being whichever primitive was registered last. The error
	// asset's assignment used to sit inside the primitive loop, so the cone became
	// the error asset and the gizmo's "is this the error asset?" check refused the
	// built-in cone: no outline at all, while every other primitive drew fine.
	TEST_CASE("Editor: the built-in cone's mesh collider draws its outline")
	{
		using namespace Basalt;

		OutlineAssetManager manager;
		BuiltinAssets::Register(manager, nullptr);

		// Section 4.8: the mesh error asset is a dedicated Error-flagged cube.
		const Ref<Asset> errorMesh = manager.GetErrorAsset(AssetType::Mesh);
		REQUIRE_MESSAGE(errorMesh != nullptr, "the mesh error asset is missing");
		CHECK_MESSAGE(errorMesh->HasFlag(AssetFlags::Error), "the mesh error asset is not flagged Error");
		CHECK_MESSAGE(errorMesh.get() != manager.GetAsset(AssetHandle(BuiltinAssets::MeshCone)).get(), "the cone is the mesh error asset");

		Scene scene;
		Entity entity = scene.CreateEntity("ConeCollider");
		entity.AddComponent<MeshComponent>();
		entity.AddComponent<MeshColliderComponent>();
		entity.GetComponent<MeshColliderComponent>().Mesh = AssetHandle(BuiltinAssets::MeshCone);
		entity.GetComponent<MeshColliderComponent>().Convex = false;
		entity.GetComponent<MeshComponent>().Mesh = AssetHandle(BuiltinAssets::MeshCone);

		DebugRenderer debug;
		Basalt::Editor::EditorDebugDrawOptions options;
		options.ShowAllColliders = true;
		options.Assets = &manager;
		options.ShowLights = false;
		options.ShowCameras = false;
		options.ShowAudio = false;
		const Basalt::Editor::Selection selection;

		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		// Before the fix this was 0: the gizmo took the cone for the error asset
		// and drew nothing. The outline is the cone's own triangle wireframe.
		CHECK_MESSAGE(debug.GetVertexCount() > 0u, "the built-in cone's collider drew no outline");
	}

	// A mesh collider whose mesh has positions but no usable triangle: the outline
	// API can build no geometry from it, so nothing is drawn -- and the warning
	// that explains why is emitted once per mesh, not once per frame. The outline
	// cache holds the failed result, so a second Collect cannot warn again.
	TEST_CASE("Editor: a mesh collider with no usable triangles warns once")
	{
		using namespace Basalt;
		Testing::TestEnvironment environment;

		OutlineAssetManager manager;
		auto broken = CreateRef<Mesh>();
		broken->SetData(
			std::vector<glm::vec3>{
				{ 0.0F, 0.0F, 0.0F },
                { 1.0F, 0.0F, 0.0F },
                { 0.0F, 1.0F, 0.0F }
        },
			std::vector<VertexAttributes>{}, std::vector<uint32_t>{ 99, 99, 99 }, {}, {});
		const AssetHandle brokenHandle(0x000000000000BEEFULL);
		manager.AddMesh(brokenHandle, broken);

		Scene scene;
		Entity entity = scene.CreateEntity("BrokenMesh");
		entity.AddComponent<MeshColliderComponent>();
		entity.GetComponent<MeshColliderComponent>().Mesh = brokenHandle;
		// Non-convex on a static body: the shape is the triangle mesh itself, and
		// with every index out of range it has no triangle -- the honest outline is
		// nothing at all, which is what the warning is about.
		entity.GetComponent<MeshColliderComponent>().Convex = false;

		DebugRenderer debug;
		Basalt::Editor::EditorDebugDrawOptions options;
		options.ShowAllColliders = true;
		options.Assets = &manager;
		options.ShowLights = false;
		options.ShowCameras = false;
		options.ShowAudio = false;
		const Basalt::Editor::Selection selection;

		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);
		CHECK_MESSAGE(debug.GetVertexCount() == 0u, "a mesh collider with no usable triangles drew a shape");

		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);

		size_t warnings = 0;
		for (const LogRecord& record : environment.GetLogRecords(LogLevel::Warn))
		{
			if (record.Message.find("no usable triangles") != std::string::npos) ++warnings;
		}
		CHECK_MESSAGE(warnings == 1u, "the failed-hull warning is not emitted exactly once per mesh");
	}

	// Section 7.3.3's transforms: physics builds every body from the entity's world
	// transform with the scale baked into the shape, and the outline must be that
	// same shape placed by the entity's translation and rotation and nothing else.
	// This case pins the drawn coordinates to the transform, computed here
	// independently of the gizmo.
	TEST_CASE("Editor: a collider outline follows the entity's transform")
	{
		using namespace Basalt;

		OutlineAssetManager manager;
		BuiltinAssets::Register(manager, nullptr);

		Scene scene;
		Entity entity = scene.CreateEntity("Box");
		entity.AddComponent<BoxColliderComponent>();
		BoxColliderComponent& box = entity.GetComponent<BoxColliderComponent>();
		box.HalfExtents = glm::vec3(1.0F, 0.5F, 0.25F);
		box.Offset = glm::vec3(0.5F, 0.25F, 0.0F);
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(5.0F, 2.0F, -3.0F);
		transform.Rotation = glm::angleAxis(0.7F, glm::vec3(0.0F, 1.0F, 0.0F)) * glm::angleAxis(0.3F, glm::vec3(1.0F, 0.0F, 0.0F));
		transform.Scale = glm::vec3(2.0F, 1.5F, 0.75F);
		TransformSystem::Update(scene);

		DebugRenderer debug;
		Basalt::Editor::EditorDebugDrawOptions options;
		options.ShowAllColliders = true;
		options.Assets = &manager;
		options.ShowLights = false;
		options.ShowCameras = false;
		options.ShowAudio = false;
		const Basalt::Editor::Selection selection;
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);

		// The shape physics builds: the half extents take the absolute scale, the
		// offset takes the signed one, and the body sits at the entity's translation
		// rotated by its rotation (section 7.3.3).
		const glm::vec3 halfExtents = box.HalfExtents * glm::abs(transform.Scale);
		const glm::vec3 offset = box.Offset * transform.Scale;
		std::vector<glm::vec3> corners;
		corners.reserve(8);
		for (int i = 0; i < 8; ++i)
		{
			const glm::vec3 sign{ (i & 1) != 0 ? 1.0F : -1.0F, (i & 2) != 0 ? 1.0F : -1.0F, (i & 4) != 0 ? 1.0F : -1.0F };
			corners.push_back(transform.Translation + transform.Rotation * (offset + sign * halfExtents));
		}

		const std::vector<DebugVertex> vertices = AllDebugVertices(debug);
		// A box is twelve edges: 24 vertices.
		CHECK_MESSAGE(vertices.size() == 24u, "a box collider's outline is not twelve edges");
		for (const DebugVertex& vertex : vertices)
			CHECK_MESSAGE(NearAny(corners, vertex.Position, 1.0e-3F), "the outline is not the box the entity's transform places");
		for (const glm::vec3& corner : corners)
			CHECK_MESSAGE(NearVertex(vertices, corner, 1.0e-3F), "a corner of the entity's box is not drawn");
	}

	// Section 7.5.1: the character capsule is centred on the entity's origin and
	// built without the entity's scale. The old gizmo lifted it by half the height,
	// which put the top of the capsule a full height above the entity, and it drew
	// the radius at the entity's scale.
	TEST_CASE("Editor: the character outline is centred on the entity")
	{
		using namespace Basalt;

		OutlineAssetManager manager;
		BuiltinAssets::Register(manager, nullptr);

		Scene scene;
		Entity entity = scene.CreateEntity("Character");
		entity.AddComponent<CharacterControllerComponent>();
		CharacterControllerComponent& controller = entity.GetComponent<CharacterControllerComponent>();
		controller.Height = 1.8F;
		controller.Radius = 0.3F;
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(0.0F, 0.9F, 0.0F);
		// A yaw leaves the capsule's axis vertical. The scale is ignored
		// (section 7.5.1): a gizmo that applied it would draw a capsule three times
		// too big.
		transform.Rotation = glm::angleAxis(0.6F, glm::vec3(0.0F, 1.0F, 0.0F));
		transform.Scale = glm::vec3(3.0F);
		TransformSystem::Update(scene);

		DebugRenderer debug;
		Basalt::Editor::EditorDebugDrawOptions options;
		options.ShowAllColliders = true;
		options.Assets = &manager;
		options.ShowLights = false;
		options.ShowCameras = false;
		options.ShowAudio = false;
		const Basalt::Editor::Selection selection;
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);

		const std::vector<DebugVertex> vertices = AllDebugVertices(debug);
		REQUIRE_MESSAGE(!vertices.empty(), "the character drew no outline");

		// The capsule is centred on the entity's origin: the centroid of the whole
		// wireframe is the entity's position, not half a metre above it.
		glm::vec3 centroid{ 0.0F };
		for (const DebugVertex& vertex : vertices)
			centroid += vertex.Position;
		centroid /= static_cast<float>(vertices.size());
		CHECK_MESSAGE(glm::length(centroid - transform.Translation) < 1.0e-3F, "the character capsule is not centred on the entity");

		// Nothing is further from the entity than the capsule's own top: half the
		// cylinder plus the radius, 0.9 m -- not the height, and not the height
		// scaled by the entity.
		const float extent = 0.6F + 0.3F;
		for (const DebugVertex& vertex : vertices)
			CHECK(glm::length(vertex.Position - transform.Translation) <= extent + 1.0e-3F);

		// The poles are exactly where the centred capsule puts them: 0.9 m above
		// and below the entity.
		CHECK_MESSAGE(NearVertex(vertices, glm::vec3(0.0F, 1.8F, 0.0F), 1.0e-3F), "the capsule's top pole is not at the entity's height");
		CHECK_MESSAGE(NearVertex(vertices, glm::vec3(0.0F, 0.0F, 0.0F), 1.0e-3F), "the capsule's bottom pole is not below the entity");
	}

	// Section 7.3.3: a convex MeshCollider simulates a hull, so its outline is the
	// hull's own wireframe -- the tetrahedron's six edges -- and not a bounding box
	// around it, which is what the old gizmo drew.
	TEST_CASE("Editor: a convex mesh collider draws the hull's own wireframe")
	{
		using namespace Basalt;

		// The hull is built through Jolt, and there is no Application here: the case
		// owns the guard.
		JoltGlobals joltGlobals;

		OutlineAssetManager manager;
		BuiltinAssets::Register(manager, nullptr);
		const AssetHandle tetrahedron = AssetHandle(0x0000000000007E40ULL);
		manager.AddMesh(tetrahedron, MakeTetrahedronMesh());

		Scene scene;
		Entity entity = scene.CreateEntity("Convex");
		entity.AddComponent<MeshComponent>();
		entity.AddComponent<MeshColliderComponent>();
		entity.GetComponent<MeshComponent>().Mesh = tetrahedron;
		entity.GetComponent<MeshColliderComponent>().Mesh = tetrahedron;
		entity.GetComponent<MeshColliderComponent>().Convex = true;
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(1.0F, 0.0F, -2.0F);
		transform.Scale = glm::vec3(2.0F);
		TransformSystem::Update(scene);

		DebugRenderer debug;
		Basalt::Editor::EditorDebugDrawOptions options;
		options.ShowAllColliders = true;
		options.Assets = &manager;
		options.ShowLights = false;
		options.ShowCameras = false;
		options.ShowAudio = false;
		const Basalt::Editor::Selection selection;
		Basalt::Editor::EditorDebugDraw::Collect(scene, debug, selection, options);
		debug.Update(0.0F);

		// The tetrahedron's hull is the tetrahedron: six edges, twelve vertices. A
		// bounding box would be twelve edges and twenty-four.
		CHECK_MESSAGE(debug.GetVertexCount() == 12u, "a convex mesh collider does not draw its hull's own wireframe");

		// The wireframe is the mesh's own points, scaled the way physics scales them
		// and placed by the entity's translation: every drawn vertex is one of the
		// scaled tetrahedron's four points.
		const std::vector<glm::vec3> expected{
			{ 1.0F, 0.0F, -2.0F },
            { 3.0F, 0.0F, -2.0F },
            { 2.0F, 2.0F, -2.0F },
            { 2.0F, 1.0F, 0.0F  }
		};
		for (const DebugVertex& vertex : AllDebugVertices(debug))
			CHECK_MESSAGE(NearAny(expected, vertex.Position, 1.0e-3F), "the hull wireframe is not the mesh's own points");
	}
}
