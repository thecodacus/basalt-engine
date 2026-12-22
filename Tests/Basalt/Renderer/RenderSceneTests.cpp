// The extraction and the CPU half of frame setup: RenderScene (06-Renderer.md
// section 6.4.3), Scene::BuildRenderScene (section 6.4.4), frustum culling
// (section 6.4.5) and sorting with automatic instancing (section 6.4.6), with
// the RendererStats of section 6.15.
//
// Every test here is CPU-only: extraction reads the ECS and the asset registry,
// and culling, sorting and batching are arithmetic. The two tests the plan
// names for M5.2 therefore assert on the statistics of the frame setup that
// produces the draw list. SceneRenderer::Render now counts the drawIndexed
// calls of every pass that runs into RendererStats::DrawCalls (06 section 6.15),
// so these statistics are the ones a frame really issues.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Renderer/FrustumCuller.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace
{
	// The overflow id of 06-Renderer.md section 6.4.6. An item whose frame-local
	// material or mesh id is this one is drawn unbatched.
	constexpr uint32_t OverflowId = 0xFFFF;

	bool Near(float left, float right, float tolerance)
	{
		return std::abs(left - right) <= tolerance;
	}

	// Component-wise comparison with a tolerance; glm's relational helpers build
	// bvec types that a doctest macro cannot decompose.
	bool NearVec(const glm::vec3& left, const glm::vec3& right, float tolerance = 1e-4f)
	{
		return std::abs(left.x - right.x) <= tolerance && std::abs(left.y - right.y) <= tolerance &&
			std::abs(left.z - right.z) <= tolerance;
	}

	// A unit cube: 8 corners, 12 triangles, and bounds that are not degenerate
	// so that culling has something to reject. The two arrays are separate from
	// the mesh so a test can describe the same geometry as more than one submesh.
	const std::vector<glm::vec3>& CubePositions()
	{
		static const std::vector<glm::vec3> positions = {
			{ -0.5f, -0.5f, -0.5f },
            { 0.5f,  -0.5f, -0.5f },
            { 0.5f,  0.5f,  -0.5f },
            { -0.5f, 0.5f,  -0.5f },
            { -0.5f, -0.5f, 0.5f  },
			{ 0.5f,  -0.5f, 0.5f  },
            { 0.5f,  0.5f,  0.5f  },
            { -0.5f, 0.5f,  0.5f  }
		};
		return positions;
	}

	const std::vector<uint32_t>& CubeIndices()
	{
		static const std::vector<uint32_t> indices = { 0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5, 3, 7, 6, 3,
			6, 2, 0, 1, 5, 0, 5, 4 };
		return indices;
	}

	Basalt::Ref<Basalt::Mesh> MakeCubeMesh(std::vector<Basalt::AssetHandle> defaultMaterials = {})
	{
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(CubePositions(),
			{
        },
			CubeIndices(), { Basalt::Submesh{ 0, 36, 0, 8, Basalt::AABB{ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } }, "Cube_0" } },
			std::move(defaultMaterials));
		return mesh;
	}

	// AssetManagerBase::RegisterAsset is protected, because a real manager fills
	// the cache by loading. A test that wants assets in the cache without a pak
	// goes through this: it can reach the protected pair and nothing else.
	class TestAssetManager final : public Basalt::RuntimeAssetManager
	{
	public:
		using Basalt::RuntimeAssetManager::RuntimeAssetManager;

		template<typename T>
		Basalt::AssetHandle Register(const Basalt::Ref<T>& asset, Basalt::AssetType type, const std::string& path, uint32_t& nextHandle)
		{
			const Basalt::AssetHandle handle(Basalt::UUID(nextHandle++));
			Basalt::AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterAsset(asset, metadata);
			// RegisterAsset records the metadata; this puts the object in the
			// cache, which is what GetAsset then returns.
			RegisterContainerAsset(handle, asset);
			return handle;
		}
	};

	// A scene with an asset manager that has the cube and `materialCount`
	// opaque materials registered.
	struct SceneFixture
	{
		Basalt::Scene Scene;
		TestAssetManager Assets;
		Basalt::AssetHandle Cube = Basalt::AssetHandle(0);
		std::vector<Basalt::AssetHandle> Materials;

		explicit SceneFixture(uint32_t materialCount = 1)
		{
			// The built-ins give the fixture a DefaultLit and an ErrorMaterial,
			// so the fallback chain of section 6.4.4 step 2 has something real
			// at the end of it. No device: nothing here is uploaded.
			Basalt::BuiltinAssets::Register(Assets, nullptr);

			Cube = RegisterMesh(MakeCubeMesh(), "Meshes/Cube");
			for (uint32_t index = 0; index < materialCount; ++index)
			{
				auto material = Basalt::CreateRef<Basalt::Material>();
				Basalt::MaterialParameters parameters;
				parameters.Alpha = Basalt::AlphaMode::Opaque;
				material->SetParameters(parameters);
				Materials.push_back(RegisterMaterial(material, "Materials/M" + std::to_string(index)));
			}
		}

		// Extraction with this fixture's assets into a 16:9 viewport. The world
		// matrices are recomputed first, because section 6.4.4 runs after
		// TransformSystem::Update and reads WorldTransformComponent.
		Basalt::RenderScene Extract()
		{
			Basalt::TransformSystem::Update(Scene);
			Basalt::RenderScene renderScene;
			Scene.BuildRenderScene(renderScene, &Assets, 1280, 720);
			return renderScene;
		}

		Basalt::AssetHandle RegisterMesh(const Basalt::Ref<Basalt::Mesh>& mesh, const std::string& path)
		{
			return Assets.Register(mesh, Basalt::AssetType::Mesh, path, m_NextHandle);
		}

		Basalt::AssetHandle RegisterMaterial(const Basalt::Ref<Basalt::Material>& material, const std::string& path)
		{
			return Assets.Register(material, Basalt::AssetType::Material, path, m_NextHandle);
		}

	private:
		// Handles start above the built-in range, so they never collide with
		// BuiltinAssets.
		uint32_t m_NextHandle = 0x1000;
	};

	// One cube entity at `position`, using material `material`.
	Basalt::Entity AddCube(SceneFixture& fixture, const glm::vec3& position, Basalt::AssetHandle material)
	{
		Basalt::Entity entity = fixture.Scene.CreateEntity("Cube");
		auto& mesh = entity.AddComponent<Basalt::MeshComponent>();
		mesh.Mesh = fixture.Cube;
		mesh.Materials = { material };
		auto& transform = entity.GetOrAddComponent<Basalt::TransformComponent>();
		transform.Translation = position;
		fixture.Scene.NotifyTransformChanged(entity);
		return entity;
	}

	// A camera entity, optionally moved to `position`. Every test below puts it
	// at (0, 0, 10) looking down -Z, so "in front" is negative Z.
	void AddCamera(SceneFixture& fixture, const glm::vec3& position = glm::vec3(0.0f))
	{
		Basalt::Entity entity = fixture.Scene.CreateEntity("Camera");
		entity.AddComponent<Basalt::CameraComponent>();
		auto& transform = entity.GetOrAddComponent<Basalt::TransformComponent>();
		transform.Translation = position;
		fixture.Scene.NotifyTransformChanged(entity);
	}
}

TEST_SUITE("Renderer")
{
	TEST_CASE("Renderer: instancing batches identical draws")
	{
		Basalt::Testing::TestEnvironment env;

		// 200 cubes of one mesh and one submesh, over 7 materials. Nothing here
		// can batch across a material change, so 7 batches is the floor.
		SceneFixture fixture(7);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// The camera looks down -Z from z = 10, so the cubes near z = 0 sit well
		// inside a 60-degree cone at that distance.
		for (int index = 0; index < 200; ++index)
		{
			const float x = static_cast<float>(index % 20) - 9.5f;
			const float z = static_cast<float>(index) / 20.0f * 0.5f;
			AddCube(fixture, glm::vec3(x, 0.0f, -z), fixture.Materials[static_cast<size_t>(index % 7)]);
		}

		const Basalt::RenderScene renderScene = fixture.Extract();
		CHECK(renderScene.Meshes.size() == 200);

		Basalt::SceneRenderer renderer;
		renderer.Prepare(renderScene);

		const Basalt::RendererStats& stats = renderer.GetStats();
		CHECK_MESSAGE(stats.VisibleSubmeshes == 200, "every cube is on screen");
		CHECK_MESSAGE(stats.OpaqueDrawCalls <= 7, "the opaque pass issues at most one draw per material");
		CHECK_MESSAGE(stats.DrawCalls <= 7, "nothing transparent means nothing unbatched");
		CHECK_MESSAGE(stats.Instances == 200, "every cube is still drawn");
		CHECK_MESSAGE(stats.Triangles == 200 * 12, "a cube is 12 triangles");

		// The batches are contiguous runs of one instance list, so together
		// they cover every cube exactly once.
		uint32_t covered = 0;
		for (const Basalt::DrawBatch& batch : renderer.GetOpaqueBatches())
		{
			CHECK(batch.FirstInstance == covered);
			CHECK(batch.InstanceCount > 0);
			covered += batch.InstanceCount;
		}
		CHECK(covered == 200);
		CHECK(renderer.GetInstances().size() == 200);

		// Preparing the same scene again must give the same answer. The frame-local
		// ids restart at zero each frame, so a renderer that let them run on would
		// batch less well the longer it lived and eventually not at all.
		const Basalt::RendererStats second = [&]
		{
			renderer.Prepare(renderScene);
			return renderer.GetStats();
		}();
		CHECK_MESSAGE(second.OpaqueDrawCalls == stats.OpaqueDrawCalls, "the batch count does not drift between frames");
		CHECK_MESSAGE(second.Triangles == stats.Triangles, "and neither does the triangle count");
	}

	TEST_CASE("Renderer: frustum culling")
	{
		Basalt::Testing::TestEnvironment env;

		// 100 objects entirely behind the camera, which sits at the origin
		// looking down -Z.
		SceneFixture fixture(1);
		AddCamera(fixture);

		// Behind the camera at the origin looking down -Z means positive Z.
		for (int index = 0; index < 100; ++index)
		{
			const float x = static_cast<float>(index % 10) - 4.5f;
			AddCube(fixture, glm::vec3(x, 0.0f, 20.0f + static_cast<float>(index) / 10.0f), fixture.Materials[0]);
		}

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 100);

		Basalt::SceneRenderer renderer;
		renderer.Prepare(renderScene);

		const Basalt::RendererStats& stats = renderer.GetStats();
		CHECK_MESSAGE(stats.OpaqueDrawCalls == 0, "nothing behind the camera is drawn");
		CHECK_MESSAGE(stats.CulledObjects == 100, "every object was culled whole");
		CHECK_MESSAGE(stats.CulledSubmeshes == 100, "and every submesh with it");
		CHECK_MESSAGE(stats.VisibleSubmeshes == 0, "nothing survives");
		CHECK_MESSAGE(renderer.GetOpaqueBatches().empty(), "there is no batch to draw");
	}

	TEST_CASE("Renderer: frustum planes follow reversed-Z")
	{
		Basalt::Testing::TestEnvironment env;

		// A camera at the origin looking down -Z, so "in front" is negative Z.
		const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projection = Basalt::Math::PerspectiveReversedZ(1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
		const Basalt::FrustumCulling::Frustum frustum = Basalt::FrustumCulling::BuildFrustum(projection * view);

		const Basalt::FrustumCulling::AABB unit{
			{ 0.0f, 0.0f, 0.0f },
            { 0.5f, 0.5f, 0.5f }
		};
		CHECK(Basalt::FrustumCulling::IntersectsAABB(
			frustum, Basalt::FrustumCulling::TransformAABB(unit, glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, -10.0f)))));
		CHECK_FALSE(Basalt::FrustumCulling::IntersectsAABB(
			frustum, Basalt::FrustumCulling::TransformAABB(unit, glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, 10.0f)))));

		// Reversed-Z puts the near plane at depth 1 and the far at 0, which is
		// the other way round from a forward-Z projection, so a box just past
		// the far plane is culled while one just inside the near plane is not.
		CHECK_FALSE(Basalt::FrustumCulling::IntersectsAABB(
			frustum, Basalt::FrustumCulling::TransformAABB(unit, glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, -200.0f)))));
		CHECK(Basalt::FrustumCulling::IntersectsAABB(
			frustum, Basalt::FrustumCulling::TransformAABB(unit, glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, -1.0f)))));

		// Every plane normal is unit length, so a distance is a real distance.
		for (const Basalt::FrustumCulling::Plane& plane : frustum.Planes)
		{
			CHECK(std::abs(glm::length(plane.Normal) - 1.0f) < 1e-4f);
		}
	}

	TEST_CASE("Renderer: aabb transform grows with the matrix")
	{
		Basalt::Testing::TestEnvironment env;

		const Basalt::FrustumCulling::AABB unit{
			{ 1.0f, 0.0f, 0.0f },
            { 0.5f, 0.5f, 0.5f }
		};

		// A translation moves the centre and leaves the extent alone.
		const Basalt::FrustumCulling::AABB moved =
			Basalt::FrustumCulling::TransformAABB(unit, glm::translate(glm::mat4{ 1.0f }, glm::vec3(10.0f, 0.0f, 0.0f)));
		CHECK(NearVec(moved.Center, glm::vec3(11.0f, 0.0f, 0.0f)));
		CHECK(NearVec(moved.HalfExtent, glm::vec3(0.5f)));

		// A scale of 4 grows the extent by exactly 4 on every axis.
		const Basalt::FrustumCulling::AABB scaled = Basalt::FrustumCulling::TransformAABB(unit,
			glm::translate(glm::mat4{ 1.0f }, glm::vec3(1.0f, 0.0f, 0.0f)) * glm::scale(glm::mat4{ 1.0f }, glm::vec3(4.0f, 4.0f, 4.0f)));
		CHECK(NearVec(scaled.Center, glm::vec3(5.0f, 0.0f, 0.0f)));
		CHECK(NearVec(scaled.HalfExtent, glm::vec3(2.0f)));

		// A quarter turn swaps the axes, which a box aligned to neither axis
		// still covers: the extent grows, never shrinks.
		const Basalt::FrustumCulling::AABB turned =
			Basalt::FrustumCulling::TransformAABB(unit, glm::rotate(glm::mat4{ 1.0f }, 1.5707963f, glm::vec3(0.0f, 0.0f, 1.0f)));
		CHECK(NearVec(turned.Center, glm::vec3(0.0f, 1.0f, 0.0f)));
		CHECK(NearVec(turned.HalfExtent, glm::vec3(0.5f)));
	}

	TEST_CASE("Renderer: mirrored items never share a batch")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// Two cubes side by side, one mirrored. They cannot batch, because a
		// mirrored item is drawn with an inverted winding.
		AddCube(fixture, glm::vec3(0.0f, 0.0f, 0.0f), fixture.Materials[0]);
		Basalt::Entity mirroredEntity = AddCube(fixture, glm::vec3(1.0f, 0.0f, 0.0f), fixture.Materials[0]);
		auto& mirroredTransform = mirroredEntity.GetComponent<Basalt::TransformComponent>();
		mirroredTransform.Scale = glm::vec3(-1.0f, 1.0f, 1.0f);
		fixture.Scene.NotifyTransformChanged(mirroredEntity);

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 2);
		CHECK_MESSAGE((renderScene.Meshes[1].Flags & Basalt::MeshItemFlags::Mirrored) != 0, "the negative determinant sets the flag");
		CHECK_MESSAGE((renderScene.Meshes[0].Flags & Basalt::MeshItemFlags::Mirrored) == 0, "the plain one does not");

		Basalt::SceneRenderer renderer;
		renderer.Prepare(renderScene);
		CHECK_MESSAGE(renderer.GetOpaqueBatches().size() == 2, "mirrored and plain items never share a batch");
	}

	TEST_CASE("Renderer: transparent items sort back to front")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);

		// A blend material: extraction routes its items to the transparent list,
		// which is sorted by distance descending rather than batched.
		auto blend = Basalt::CreateRef<Basalt::Material>();
		Basalt::MaterialParameters parameters;
		parameters.Alpha = Basalt::AlphaMode::Blend;
		blend->SetParameters(parameters);
		const Basalt::AssetHandle blendHandle = fixture.RegisterMaterial(blend, "Materials/Blend");

		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// Three transparent cubes, added nearest first so the sort has work to
		// do: 8, 20 and 12 units from the camera.
		AddCube(fixture, glm::vec3(0.0f, 0.0f, 2.0f), blendHandle);
		AddCube(fixture, glm::vec3(0.0f, 0.0f, -10.0f), blendHandle);
		AddCube(fixture, glm::vec3(0.0f, 0.0f, -2.0f), blendHandle);

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 3);

		Basalt::SceneRenderer renderer;
		renderer.Prepare(renderScene);
		REQUIRE(renderer.GetTransparentItems().size() == 3);
		CHECK_MESSAGE(renderer.GetOpaqueBatches().empty(), "a blend item is never batched");

		// The camera is at z = 10, so the distances are 8, 20 and 12 in the order
		// the cubes were added, and back to front means 20, 12, 8.
		std::vector<float> distances;
		for (const uint32_t itemIndex : renderer.GetTransparentItems())
		{
			distances.push_back(std::abs(renderScene.Meshes[itemIndex].World[3].z - 10.0f));
		}
		CHECK_MESSAGE(distances[0] == doctest::Approx(20.0f), "the farthest cube is drawn first");
		CHECK_MESSAGE(distances[1] == doctest::Approx(12.0f), "then the middle one");
		CHECK_MESSAGE(distances[2] == doctest::Approx(8.0f), "then the nearest");
	}

	TEST_CASE("Renderer: extraction clamps the camera fields")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		Basalt::Entity camera = fixture.Scene.CreateEntity("Camera");
		auto& component = camera.AddComponent<Basalt::CameraComponent>();
		component.FieldOfView = 500.0f; // above the 179-degree clamp
		component.NearClip = 0.0f;      // below the 0.001 clamp
		component.FarClip = 0.0f;       // must stay past the near plane

		const Basalt::RenderScene renderScene = fixture.Extract();

		CHECK_MESSAGE(renderScene.Camera.VerticalFov <= 179.0f * 3.14159265f / 180.0f + 1e-5f, "the field of view is clamped");
		CHECK_MESSAGE(renderScene.Camera.VerticalFov >= 1.0f * 3.14159265f / 180.0f - 1e-5f, "and never zero");
		CHECK_MESSAGE(renderScene.Camera.NearClip >= 0.001f, "the near plane is clamped");
		CHECK_MESSAGE(renderScene.Camera.FarClip >= renderScene.Camera.NearClip + 0.01f, "and the far plane stays past it");
		CHECK(renderScene.Camera.IsOrthographic == false);
	}

	TEST_CASE("Renderer: extraction takes a named camera and its own chain")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		// The primary camera looks from z = 10 and grades the frame with a bright
		// exposure; the other looks from x = 5 and asks for a dark one.
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));
		Basalt::Entity second = fixture.Scene.CreateEntity("Side");
		auto& secondCamera = second.AddComponent<Basalt::CameraComponent>();
		secondCamera.FieldOfView = 90.0f;
		auto& secondTransform = second.GetOrAddComponent<Basalt::TransformComponent>();
		secondTransform.Translation = glm::vec3(5.0f, 0.0f, 0.0f);
		auto& secondPost = second.AddComponent<Basalt::PostProcessComponent>();
		secondPost.Vignette = 0.75f;
		fixture.Scene.NotifyTransformChanged(second);

		Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Camera.Position.z == doctest::Approx(10.0f));
		const Basalt::RenderScene before = renderScene;

		CHECK(fixture.Scene.SetRenderCamera(renderScene, second));
		CHECK_MESSAGE(renderScene.Camera.Position.x == doctest::Approx(5.0f), "the named camera's position");
		CHECK_MESSAGE(renderScene.Camera.Position.z == doctest::Approx(0.0f), "and not the primary one");
		CHECK_MESSAGE(renderScene.Camera.VerticalFov == doctest::Approx(90.0f * 3.14159265f / 180.0f), "and its field of view");
		CHECK_MESSAGE(
			renderScene.Camera.AspectRatio == doctest::Approx(before.Camera.AspectRatio), "the projection keeps the target's aspect");
		CHECK_MESSAGE(renderScene.Camera.View != before.Camera.View, "the view is the named camera's");
		CHECK_MESSAGE(renderScene.PostProcess.Vignette == doctest::Approx(0.75f), "the chain comes with the camera");

		// An entity that cannot render is refused, and the frame it was given is left
		// as it was rather than half replaced.
		// Every entity has the always-present components of section 5.2.1, so a plain
		// one is an entity with no camera.
		Basalt::Entity plain = fixture.Scene.CreateEntity("Plain");
		const Basalt::RenderScene untouched = renderScene;
		CHECK_FALSE(fixture.Scene.SetRenderCamera(renderScene, plain));
		CHECK_FALSE(fixture.Scene.SetRenderCamera(renderScene, Basalt::Entity{}));
		CHECK(renderScene.Camera.View == untouched.Camera.View);
		CHECK(renderScene.PostProcess.Vignette == untouched.PostProcess.Vignette);
	}

	TEST_CASE("Renderer: extraction skips a non-finite transform")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// A NaN in the world matrix must not reach the frustum planes, where it
		// would poison every comparison. It is written after TransformSystem,
		// because that is what would compute it, standing in for a script or a
		// physics body that produced one.
		Basalt::Entity bad = AddCube(fixture, glm::vec3(0.0f, 0.0f, 0.0f), fixture.Materials[0]);
		AddCube(fixture, glm::vec3(1.0f, 0.0f, 0.0f), fixture.Materials[0]);

		Basalt::TransformSystem::Update(fixture.Scene);
		bad.GetOrAddComponent<Basalt::WorldTransformComponent>().Matrix[3][0] = std::numeric_limits<float>::quiet_NaN();

		Basalt::RenderScene renderScene;
		fixture.Scene.BuildRenderScene(renderScene, &fixture.Assets, 1280, 720);

		CHECK_MESSAGE(renderScene.Meshes.size() == 1, "only the good cube is extracted");
		// Index 0 is the invalid placeholder, so one entity means two entries.
		CHECK_MESSAGE(renderScene.PickIdToEntity.size() == 2, "and only it gets a pick id");
	}

	TEST_CASE("Renderer: extraction keeps its defaults without a camera")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCube(fixture, glm::vec3(0.0f, 0.0f, 0.0f), fixture.Materials[0]);

		const Basalt::RenderScene renderScene = fixture.Extract();

		// Section 6.4.4 step 1: the camera stays at its defaults and the
		// renderer clears to black, rather than picking an arbitrary entity.
		CHECK_MESSAGE(renderScene.Camera.VerticalFov == doctest::Approx(1.0471976f), "the default field of view");
		CHECK_MESSAGE(renderScene.Camera.FarClip == doctest::Approx(1000.0f), "and the default far plane");
		CHECK_MESSAGE(renderScene.Camera.Position == glm::vec3(0.0f), "at the origin");
		CHECK_MESSAGE(renderScene.Meshes.size() == 1, "the meshes are still extracted");

		// A camera that is not Primary is not a fallback either (05 section
		// 5.2.3): marking one Primary is what makes a scene render.
		Basalt::Entity secondary = fixture.Scene.CreateEntity("Secondary");
		secondary.AddComponent<Basalt::CameraComponent>();
		secondary.GetComponent<Basalt::CameraComponent>().Primary = false;
		secondary.GetOrAddComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 10.0f);
		Basalt::TransformSystem::Update(fixture.Scene);

		Basalt::RenderScene withSecondary;
		fixture.Scene.BuildRenderScene(withSecondary, &fixture.Assets, 1280, 720);
		CHECK_MESSAGE(withSecondary.Camera.Position == glm::vec3(0.0f), "a non-primary camera is still not a fallback");
	}

	TEST_CASE("Renderer: extraction falls back through the material slots")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// An entity with no material slot, drawing a mesh that carries no default
		// material either, so both candidates of section 6.4.4 step 2 are absent
		// and the built-in DefaultLit is what the item ends up with.
		Basalt::Entity entity = fixture.Scene.CreateEntity("Cube");
		auto& mesh = entity.AddComponent<Basalt::MeshComponent>();
		mesh.Mesh = fixture.Cube;
		auto& transform = entity.GetOrAddComponent<Basalt::TransformComponent>();
		transform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		fixture.Scene.NotifyTransformChanged(entity);

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 1);
		REQUIRE_MESSAGE(renderScene.Meshes[0].MaterialAsset != nullptr, "the built-in DefaultLit is the last candidate");
		CHECK_MESSAGE(renderScene.Meshes[0].MaterialAsset->GetHandle() == Basalt::AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit),
			"and it is DefaultLit, not the fixture's own material");
	}

	TEST_CASE("Renderer: a mesh's default materials apply when the entity lists none")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// This is what an imported model looks like: the importer puts a model's
		// materials on the mesh, one per submesh (04 section 4.4.4), and leaves
		// every entity's slot list empty. Extraction has to reach the mesh's own
		// defaults (06 section 6.4.4 step 2) or the whole model draws in
		// DefaultLit, whatever its materials say.
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		// Two submeshes over the same eight corners, and no default for the first:
		// the default is indexed by submesh, so a missing one must not shift the
		// rest along.
		mesh->SetData(CubePositions(),
			{
        },
			CubeIndices(),
			{ Basalt::Submesh{ 0, 18, 0, 8, Basalt::AABB{ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } }, "Split_0" },
				Basalt::Submesh{ 18, 18, 0, 8, Basalt::AABB{ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } }, "Split_1" } },
			{ Basalt::AssetHandle(0), fixture.Materials[0] });
		const Basalt::AssetHandle imported = fixture.RegisterMesh(mesh, "Models/Imported");

		Basalt::Entity entity = fixture.Scene.CreateEntity("Imported");
		auto& component = entity.AddComponent<Basalt::MeshComponent>();
		component.Mesh = imported;
		REQUIRE_MESSAGE(component.Materials.empty(), "an imported entity lists no material of its own");
		entity.GetOrAddComponent<Basalt::TransformComponent>().Translation = glm::vec3(0.0f);
		fixture.Scene.NotifyTransformChanged(entity);

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 2);
		REQUIRE_MESSAGE(renderScene.Meshes[0].MaterialAsset != nullptr, "the first submesh is drawn");
		CHECK_MESSAGE(renderScene.Meshes[0].MaterialAsset->GetHandle() == Basalt::AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit),
			"a submesh with no default of its own is still DefaultLit");
		REQUIRE_MESSAGE(renderScene.Meshes[1].MaterialAsset != nullptr, "the second submesh is drawn");
		CHECK_MESSAGE(renderScene.Meshes[1].MaterialAsset->GetHandle() == fixture.Materials[0],
			"and it draws with the mesh's default, not the built-in");
		(void)entity;
	}

	TEST_CASE("Renderer: a broken material handle gives the error material")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// A valid-looking handle the registry does not know: section 6.4.4 step 2
		// says this is the error material, not a silent fall-through to the
		// built-in, so a broken reference is visible on screen.
		const Basalt::Entity entity = AddCube(fixture, glm::vec3(0.0f, 0.0f, 0.0f), Basalt::AssetHandle(0x7FFF0001));

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 1);
		REQUIRE_MESSAGE(renderScene.Meshes[0].MaterialAsset != nullptr, "something is drawn");
		CHECK_MESSAGE(renderScene.Meshes[0].MaterialAsset->GetHandle() == Basalt::AssetHandle(Basalt::BuiltinAssets::MaterialError),
			"and it is the error material");
		(void)entity;
	}

	TEST_CASE("Renderer: extraction assigns one pick id per entity")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// Two cubes, so the second entity's submeshes share one id that differs
		// from the first's, and index 0 stays invalid.
		const Basalt::Entity first = AddCube(fixture, glm::vec3(0.0f, 0.0f, 0.0f), fixture.Materials[0]);
		AddCube(fixture, glm::vec3(1.0f, 0.0f, 0.0f), fixture.Materials[0]);

		const Basalt::RenderScene renderScene = fixture.Extract();
		REQUIRE(renderScene.Meshes.size() == 2);

		// One invalid placeholder plus one entry per pickable entity.
		CHECK_MESSAGE(renderScene.PickIdToEntity.size() == 3, "one entry per pickable entity");
		CHECK_MESSAGE(renderScene.Meshes[0].PickId != renderScene.Meshes[1].PickId, "the two cubes differ");
		CHECK_MESSAGE(renderScene.Meshes[0].PickId != 0, "and neither is the invalid id");
		CHECK_MESSAGE(renderScene.PickIdToEntity[renderScene.Meshes[0].PickId] == first.GetUUID(), "the table maps back to the entity");
	}

	TEST_CASE("Renderer: a sky light whose environment has no cubes contributes no sky")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// The built-in default sky is an environment map that only carries its sizes
		// until the IBL pass can cook it (BuiltinAssets.cpp's NOTE), and the sky light of
		// a new project points at it. Sampling one would paint a skybox of unbound
		// samplers over the camera's clear colour, so frame setup must not publish it.
		auto sizesOnly = Basalt::CreateRef<Basalt::EnvironmentMap>();
		sizesOnly->SetSizes(1024, 256);
		CHECK_MESSAGE(sizesOnly->HasCubeData() == false, "sizes alone are not cube data");

		Basalt::Entity sky = fixture.Scene.CreateEntity("Sky");
		Basalt::SkyLightComponent& skyLight = sky.GetOrAddComponent<Basalt::SkyLightComponent>();
		CHECK_MESSAGE(skyLight.ShowSkybox, "the sky light wants a skybox drawn");

		skyLight.Environment = Basalt::AssetHandle(Basalt::BuiltinAssets::EnvironmentDefaultSky);
		CHECK_MESSAGE(fixture.Extract().Environment.Map == nullptr, "the built-in default sky is no environment");

		skyLight.Environment = Basalt::AssetHandle::Invalid();
		CHECK_MESSAGE(fixture.Extract().Environment.Map == nullptr, "and so is no environment at all");
	}

	TEST_CASE("Renderer: extraction converts lights and world text")
	{
		Basalt::Testing::TestEnvironment env;

		SceneFixture fixture(1);
		AddCamera(fixture, glm::vec3(0.0f, 0.0f, 10.0f));

		// A sun rotated a quarter turn about Y: +Z of its rotation, which is the
		// direction to the light, becomes +X.
		Basalt::Entity sun = fixture.Scene.CreateEntity("Sun");
		sun.GetComponent<Basalt::TransformComponent>().Rotation = glm::quat(glm::vec3(0.0f, glm::radians(90.0f), 0.0f));
		sun.GetOrAddComponent<Basalt::DirectionalLightComponent>().LightSize = 2.0f;

		Basalt::Entity point = fixture.Scene.CreateEntity("Point");
		point.GetComponent<Basalt::TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 3.0f);
		point.GetOrAddComponent<Basalt::PointLightComponent>().Intensity = 5.0f;

		Basalt::Entity spot = fixture.Scene.CreateEntity("Spot");
		spot.GetOrAddComponent<Basalt::SpotLightComponent>().OuterAngle = 200.0f;
		// Wider than the 80-degree maximum of step 3.
		spot.GetOrAddComponent<Basalt::SpotLightComponent>().InnerAngle = 100.0f;

		// A light with no intensity is skipped (step 3).
		Basalt::Entity dark = fixture.Scene.CreateEntity("Dark");
		dark.GetOrAddComponent<Basalt::PointLightComponent>().Intensity = 0.0f;

		Basalt::Entity label = fixture.Scene.CreateEntity("Label");
		Basalt::TextComponent& text = label.GetOrAddComponent<Basalt::TextComponent>();
		text.Text = "hello";
		text.Space = Basalt::TextSpace::World;
		text.WorldSize = 1.5f;

		// Screen text is not part of the render scene's world-text list.
		Basalt::Entity hud = fixture.Scene.CreateEntity("Hud");
		hud.GetOrAddComponent<Basalt::TextComponent>().Text = "hud";

		const Basalt::RenderScene renderScene = fixture.Extract();

		REQUIRE(renderScene.DirectionalLights.size() == 1);
		const Basalt::RenderDirectionalLight& light = renderScene.DirectionalLights[0];
		CHECK(NearVec(light.DirectionToLight, glm::vec3(1.0f, 0.0f, 0.0f), 0.001f));
		CHECK(Near(light.AngularDiameter, glm::radians(2.0f), 0.0001f));

		REQUIRE(renderScene.PointLights.size() == 1);
		CHECK(NearVec(renderScene.PointLights[0].Position, glm::vec3(1.0f, 2.0f, 3.0f)));
		CHECK(renderScene.SpotLights.size() == 1);
		// The spot points down its own -Z, which is still -Z here.
		CHECK(NearVec(renderScene.SpotLights[0].Direction, glm::vec3(0.0f, 0.0f, -1.0f), 0.001f));
		CHECK_MESSAGE(Near(renderScene.SpotLights[0].OuterAngle, glm::radians(80.0f), 0.0001f), "the outer cone is clamped");
		// The inner cone cannot reach past the outer one, half a degree short.
		CHECK(renderScene.SpotLights[0].InnerAngle < renderScene.SpotLights[0].OuterAngle);

		REQUIRE(renderScene.WorldTexts.size() == 1);
		CHECK_MESSAGE(renderScene.WorldTexts[0].Text == "hello", "the world text is extracted");
		CHECK_MESSAGE(renderScene.WorldTexts[0].FontAsset != nullptr, "and falls back to the default font");
		CHECK(Near(renderScene.WorldTexts[0].WorldSize, 1.5f, 0.0001f));
	}

	TEST_CASE("Renderer: overflowing frame-local ids stay unbatched")
	{
		Basalt::Testing::TestEnvironment env;

		// Section 6.4.6 gives the material and mesh ids 16 bits, so a frame with
		// more distinct assets than that must still draw correctly, just without
		// instancing. The scene is built by hand: what matters is the id space, not
		// how the scene got there.
		std::vector<Basalt::Ref<Basalt::Material>> materials;
		materials.reserve(static_cast<size_t>(OverflowId) + 2);
		for (uint32_t index = 0; index <= OverflowId + 1; ++index)
		{
			auto material = Basalt::CreateRef<Basalt::Material>();
			Basalt::MaterialParameters parameters;
			parameters.Alpha = Basalt::AlphaMode::Opaque;
			material->SetParameters(parameters);
			materials.push_back(std::move(material));
		}

		Basalt::Scene scene;
		Basalt::Mesh mesh;
		std::vector<glm::vec3> positions{
			{ -1.0f, -1.0f, 0.0f },
            { 1.0f,  -1.0f, 0.0f },
            { 0.0f,  1.0f,  0.0f }
		};
		std::vector<Basalt::VertexAttributes> attributes(positions.size());
		std::vector<uint32_t> indices{ 0, 1, 2 };
		Basalt::Submesh submesh;
		submesh.IndexCount = 3;
		submesh.VertexCount = static_cast<uint32_t>(positions.size());
		submesh.LocalBounds = Basalt::AABB{ glm::vec3(-1.0f), glm::vec3(1.0f) };
		mesh.SetData(positions, attributes, indices, { submesh }, {});

		Basalt::RenderScene renderScene;
		// Extraction always fills the projection; a default one is the identity,
		// whose frustum is degenerate and would cull everything.
		renderScene.Camera.Projection =
			Basalt::Math::PerspectiveReversedZ(glm::radians(60.0f), 16.0f / 9.0f, renderScene.Camera.NearClip, renderScene.Camera.FarClip);
		// The camera sits at z = 10 looking down -Z, so its view is the inverse
		// of that translation (section 6.4.4 step 1).
		renderScene.Camera.View = glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, -10.0f));
		renderScene.Camera.Position = glm::vec3(0.0f, 0.0f, 10.0f);
		renderScene.Meshes.reserve(materials.size());
		for (const Basalt::Ref<Basalt::Material>& material : materials)
		{
			Basalt::RenderMeshItem item;
			item.MeshAsset = &mesh;
			item.MaterialAsset = material.get();
			item.PickId = 0;
			item.World = glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, -5.0f));
			renderScene.Meshes.push_back(item);
		}
		// One item with no material at all: it must not batch with whichever item
		// legitimately gets id 0.
		Basalt::RenderMeshItem bare;
		bare.MeshAsset = &mesh;
		bare.MaterialAsset = nullptr;
		bare.World = glm::translate(glm::mat4{ 1.0f }, glm::vec3(0.0f, 0.0f, -5.0f));
		renderScene.Meshes.push_back(bare);

		Basalt::SceneRenderer renderer;
		renderer.Prepare(renderScene);

		const Basalt::RendererStats& stats = renderer.GetStats();
		CHECK_MESSAGE(stats.Instances == materials.size() + 1, "every item is still drawn exactly once");
		// The first 65535 assets each get their own id and batch; the one past the
		// limit and the material-less one are each their own batch.
		CHECK_MESSAGE(stats.OpaqueDrawCalls == static_cast<uint32_t>(materials.size()) + 1, "the overflow does not batch");
		CHECK_MESSAGE(stats.VisibleSubmeshes == materials.size() + 1, "and nothing is culled");
	}
}
