// Asset core tests, docs/design/13-Testing.md section 13.3.2 (Asset table).
//
// The three named cases of the table, plus one that checks the generated
// primitives stay well formed: their indices, winding inputs, normals and
// tangents are hand-written arithmetic in BuiltinMeshes.cpp, and a wrong index
// would only show up as a rendering artifact much later.

#include "Basalt/Asset/Asset.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <cmath>
#include <string>
#include <vector>

#ifndef BS_TEST_EXECUTABLE
#error "BasaltTests must be compiled with BS_TEST_EXECUTABLE"
#endif

TEST_SUITE("Unit")
{
	// A manager that knows nothing but what a test registers. Its load hook
	// always fails, which is how the unknown-handle and the type-mismatch paths
	// are exercised without a pak or an importer (those arrive in M4.2).
	class StubAssetManager : public Basalt::AssetManagerBase
	{
	protected:
		[[nodiscard]] Basalt::Ref<Basalt::Asset> LoadAssetObject(Basalt::AssetHandle handle) override
		{
			(void)handle;
			return nullptr;
		}
	};

	// A handle no project could have: above the reserved built-in range, so it
	// is neither a built-in nor something the UUID generator would draw.
	constexpr Basalt::AssetHandle UnknownHandle{ 0x0000000012345678ULL };

	TEST_CASE("Asset: missing handle resolves to error asset")
	{
		Basalt::Testing::TestEnvironment env;
		StubAssetManager manager;
		Basalt::BuiltinAssets::Register(manager, nullptr);

		CHECK_FALSE(manager.IsAssetHandleValid(UnknownHandle));

		const Basalt::Ref<Basalt::Asset> errorMaterial = manager.GetErrorAsset(Basalt::AssetType::Material);
		REQUIRE_MESSAGE(errorMaterial != nullptr, "the built-in registration has no error material");
		CHECK_MESSAGE(errorMaterial->GetAssetType() == Basalt::AssetType::Material, "the material error asset is a material");

		// Three requests for the same missing handle all get it, and the log
		// says so exactly once for the whole session (section 4.3).
		for (int request = 0; request < 3; ++request)
		{
			const Basalt::Ref<Basalt::Material> material = manager.GetAsset<Basalt::Material>(UnknownHandle);
			CHECK_MESSAGE(material != nullptr, "a missing handle still resolves to the error material");
			if (material)
			{
				CHECK(material.get() == errorMaterial.get());
			}
		}

		int warnings = 0;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Warn))
		{
			if (record.Tag == "Asset" && record.Message.find(Basalt::AssetHandleToString(UnknownHandle)) != std::string::npos)
			{
				++warnings;
			}
		}
		CHECK_MESSAGE(warnings == 1, "exactly one Asset warning for the missing handle");

		// Handle 0 means "no asset" and is the only null (section 4.3).
		CHECK(manager.GetAsset<Basalt::Material>(Basalt::AssetHandle(0)) == nullptr);
		CHECK(manager.GetAsset<Basalt::Material>(Basalt::AssetHandle(0)) == nullptr);
	}

	TEST_CASE("Asset: type mismatch returns null")
	{
		Basalt::Testing::TestEnvironment env;
		env.ExpectLogError("Asset", "is a Mesh, not a Texture2D");

		StubAssetManager manager;
		Basalt::BuiltinAssets::Register(manager, nullptr);

		const Basalt::AssetHandle cube = Basalt::AssetHandle(Basalt::BuiltinAssets::MeshCube);
		REQUIRE_MESSAGE(manager.IsAssetHandleValid(cube), "the built-in cube is registered");
		CHECK(manager.GetAssetType(cube) == Basalt::AssetType::Mesh);

		// A mesh asked for as a texture is a bug rather than a missing asset, so
		// it is null and reported rather than served as the checker texture.
		const Basalt::Ref<Basalt::Texture2D> texture = manager.GetAsset<Basalt::Texture2D>(cube);
		CHECK(texture == nullptr);

		// The untyped form still resolves it: the registry knows its type.
		const Basalt::Ref<Basalt::Asset> asset = manager.GetAsset(cube);
		REQUIRE_MESSAGE(asset != nullptr, "the cube resolves without an expected type");
		CHECK(asset->GetAssetType() == Basalt::AssetType::Mesh);
		CHECK(asset->GetHandle() == cube);

		int errors = 0;
		for (const Basalt::LogRecord& record : env.GetLogRecords(Basalt::LogLevel::Error))
		{
			if (record.Tag == "Asset")
			{
				++errors;
			}
		}
		CHECK_MESSAGE(errors == 1, "one Asset error for the mismatch");
	}

	TEST_CASE("Asset: builtin handles are fixed")
	{
		Basalt::Testing::TestEnvironment env;
		StubAssetManager manager;
		Basalt::BuiltinAssets::Register(manager, nullptr);

		// The table of 04-AssetSystem.md section 4.9, in full: every built-in is
		// found by its reserved handle and by its engine:// path.
		struct Expected
		{
			uint64_t Handle;
			const char* Path;
			Basalt::AssetType Type;
		};
		const std::vector<Expected> table = {
			{ Basalt::BuiltinAssets::MeshCube,              "engine://Meshes/Cube",             Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::MeshSphere,            "engine://Meshes/Sphere",           Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::MeshPlane,             "engine://Meshes/Plane",            Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::MeshQuad,              "engine://Meshes/Quad",             Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::MeshCapsule,           "engine://Meshes/Capsule",          Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::MeshCylinder,          "engine://Meshes/Cylinder",         Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::MeshCone,              "engine://Meshes/Cone",             Basalt::AssetType::Mesh           },
			{ Basalt::BuiltinAssets::EnvironmentDefaultSky, "engine://HDRIs/DefaultSky",        Basalt::AssetType::EnvironmentMap },
			{ Basalt::BuiltinAssets::MaterialDefaultLit,    "engine://Materials/DefaultLit",    Basalt::AssetType::Material       },
			{ Basalt::BuiltinAssets::MaterialDefaultUnlit,  "engine://Materials/DefaultUnlit",  Basalt::AssetType::Material       },
			{ Basalt::BuiltinAssets::MaterialError,         "engine://Materials/ErrorMaterial", Basalt::AssetType::Material       },
			{ Basalt::BuiltinAssets::TextureWhite,          "engine://Textures/White",          Basalt::AssetType::Texture2D      },
			{ Basalt::BuiltinAssets::TextureBlack,          "engine://Textures/Black",          Basalt::AssetType::Texture2D      },
			{ Basalt::BuiltinAssets::TextureFlatNormal,     "engine://Textures/FlatNormal",     Basalt::AssetType::Texture2D      },
			{ Basalt::BuiltinAssets::TextureChecker,        "engine://Textures/Checker",        Basalt::AssetType::Texture2D      },
			{ Basalt::BuiltinAssets::FontDefault,           "engine://Fonts/DefaultFont",       Basalt::AssetType::Font           },
			{ Basalt::BuiltinAssets::AudioSilent,           "engine://Audio/SilentClip",        Basalt::AssetType::AudioClip      },
			{ Basalt::BuiltinAssets::ScriptEmpty,           "engine://Scripts/EmptyScript",     Basalt::AssetType::Script         },
			{ Basalt::BuiltinAssets::PrefabEmpty,           "engine://Prefabs/EmptyPrefab",     Basalt::AssetType::Prefab         },
		};

		for (const Expected& expected : table)
		{
			const Basalt::AssetHandle handle(expected.Handle);
			const std::string name = std::string("builtin ") + expected.Path;
			CHECK_MESSAGE(manager.IsAssetHandleValid(handle), name);
			CHECK_MESSAGE(manager.IsAssetLoaded(handle), name);
			CHECK_MESSAGE(manager.GetAssetType(handle) == expected.Type, name);
			CHECK_MESSAGE(manager.FindAssetByPath(expected.Path) == handle, name);
			CHECK_MESSAGE(Basalt::BuiltinAssets::FindBuiltin(expected.Path) == handle, name);

			const Basalt::AssetMetadata* metadata = manager.GetMetadata(handle);
			REQUIRE_MESSAGE(metadata != nullptr, name);
			CHECK_MESSAGE(metadata->Path == expected.Path, name);
			CHECK_MESSAGE(metadata->Handle == handle, name);
			CHECK_MESSAGE(metadata->State == Basalt::AssetState::Loaded, name);

			// Every built-in is flagged Builtin, so nothing treats one as a
			// project asset it may edit, move or delete (section 4.9).
			const Basalt::Ref<Basalt::Asset> asset = manager.GetAsset(handle);
			REQUIRE_MESSAGE(asset != nullptr, name);
			CHECK_MESSAGE(asset->HasFlag(Basalt::AssetFlags::Builtin), name);
			CHECK_MESSAGE(asset->GetHandle() == handle, name);
		}

		// The error assets of section 4.8 exist for every type that has one, and
		// Scene deliberately has none.
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Mesh) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Material) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Texture2D) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::EnvironmentMap) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Font) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::AudioClip) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Script) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Prefab) != nullptr);
		CHECK(manager.GetErrorAsset(Basalt::AssetType::Scene) == nullptr);

		// The cube by path, which is what a scene's "_path" hint resolves to.
		const Basalt::Ref<Basalt::Mesh> cube = manager.GetAsset<Basalt::Mesh>(Basalt::AssetHandle(Basalt::BuiltinAssets::MeshCube));
		REQUIRE_MESSAGE(cube != nullptr, "engine://Meshes/Cube is a mesh");
		CHECK_MESSAGE(cube->GetPositions().size() == 24, "the cube has 24 vertices");
		CHECK_MESSAGE(cube->GetIndices().size() == 36, "the cube has 36 indices");
		CHECK_MESSAGE(cube->GetSubmeshes().size() == 1, "the cube has one submesh");
		CHECK_MESSAGE(cube->GetSubmeshes()[0].Name == "Cube_0", "the submesh is named Cube_0");
		CHECK_MESSAGE(glm::all(glm::equal(cube->GetBounds().Min, glm::vec3(-0.5f), 1e-6f)), "the cube spans -0.5");
		CHECK_MESSAGE(glm::all(glm::equal(cube->GetBounds().Max, glm::vec3(0.5f), 1e-6f)), "the cube spans +0.5");
	}

	TEST_CASE("Asset: builtin primitive meshes are well formed")
	{
		Basalt::Testing::TestEnvironment env;
		const std::pair<const char*, Basalt::BuiltinMeshData (*)()> primitives[] = {
			{ "Cube",     &Basalt::BuiltinMeshes::BuildCube     },
			{ "Sphere",   &Basalt::BuiltinMeshes::BuildSphere   },
			{ "Plane",    &Basalt::BuiltinMeshes::BuildPlane    },
			{ "Quad",     &Basalt::BuiltinMeshes::BuildQuad     },
			{ "Capsule",  &Basalt::BuiltinMeshes::BuildCapsule  },
			{ "Cylinder", &Basalt::BuiltinMeshes::BuildCylinder },
			{ "Cone",     &Basalt::BuiltinMeshes::BuildCone     },
		};

		for (const auto& [name, build] : primitives)
		{
			const Basalt::BuiltinMeshData data = build();
			const std::string label = std::string("builtin mesh ") + name;

			CHECK_MESSAGE(!data.Positions.empty(), label);
			CHECK_MESSAGE(data.Positions.size() == data.Attributes.size(), label);
			CHECK_MESSAGE(!data.Indices.empty(), label);
			CHECK_MESSAGE(data.Indices.size() % 3 == 0, label);
			CHECK_MESSAGE(data.Submeshes.size() == 1, label);
			// One primitive per built-in mesh, named "<Name>_0" (section 4.9).
			CHECK_MESSAGE(data.Submeshes[0].Name == std::string(name) + "_0", label);

			for (const uint32_t index : data.Indices)
			{
				CHECK_MESSAGE(index < data.Positions.size(), (label + " index in range"));
			}

			for (const Basalt::VertexAttributes& attributes : data.Attributes)
			{
				// Unit normals, and unit tangents in xyz with w = +1 (section
				// 4.9): the tangent is a vec4, so it is the xyz part that has
				// unit length.
				CHECK_MESSAGE(std::abs(glm::length(attributes.Normal) - 1.0f) < 1e-4f, (label + " unit normal"));
				CHECK_MESSAGE(std::abs(glm::length(glm::vec3(attributes.Tangent)) - 1.0f) < 1e-4f, (label + " unit tangent"));
				CHECK_MESSAGE(attributes.Tangent.w == doctest::Approx(1.0f), (label + " tangent w"));
			}

			const Basalt::AABB& bounds = data.Submeshes[0].LocalBounds;
			CHECK_MESSAGE(glm::all(glm::greaterThanEqual(bounds.Max, bounds.Min)), (label + " bounds are not inverted"));
		}
	}
}
