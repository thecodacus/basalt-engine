// Asset core tests, docs/design/13-Testing.md section 13.3.2 (Asset table).
//
// The three named cases of the table, plus one that checks the generated
// primitives stay well formed: their indices, winding inputs, normals and
// tangents are hand-written arithmetic in BuiltinMeshes.cpp, and a wrong index
// would only show up as a rendering artifact much later.

#include "Basalt/Asset/Asset.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Asset/SceneAsset.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/PakWriter.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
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
			{ Basalt::BuiltinAssets::MeshError,             "engine://Meshes/ErrorCube",        Basalt::AssetType::Mesh           },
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

		// The mesh error asset is a dedicated Error-flagged cube (section 4.8), not
		// one of the seven primitives. When its assignment sat inside the primitive
		// loop, the last primitive -- the cone -- became the error asset, and
		// consumers that compare a resolved mesh against the error asset (the
		// editor's collider gizmo) refused to draw the built-in cone's own collider.
		const Basalt::Ref<Basalt::Asset> errorMesh = manager.GetErrorAsset(Basalt::AssetType::Mesh);
		REQUIRE(errorMesh != nullptr);
		CHECK(errorMesh->HasFlag(Basalt::AssetFlags::Error));
		CHECK(errorMesh.get() != manager.GetAsset(Basalt::AssetHandle(Basalt::BuiltinAssets::MeshCone)).get());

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

			// No zero-area triangle. Three coincident vertices make a triangle that rasterises
			// to nothing, so the surface has a hole in it that no amount of shading can hide:
			// it reads as a lit patch in the middle of the sphere's own shadow.
			uint32_t degenerate = 0;
			for (size_t index = 0; index + 2 < data.Indices.size(); index += 3)
			{
				const glm::vec3& a = data.Positions[data.Indices[index]];
				const glm::vec3& b = data.Positions[data.Indices[index + 1]];
				const glm::vec3& c = data.Positions[data.Indices[index + 2]];
				const float area = 0.5f * glm::length(glm::cross(b - a, c - a));
				if (area < 1e-9f)
				{
					++degenerate;
				}
			}
			CHECK_MESSAGE(degenerate == 0u, (label + " has no zero-area triangle"));
		}
	}

	TEST_CASE("Asset: builtin closed primitives are watertight")
	{
		// Section 4.9 lists the primitives. Every one of these except the Plane and the Quad is
		// a closed surface, so every edge belongs to exactly two triangles. Edges are compared
		// by position, not by index: a UV seam duplicates a vertex and a pole row is one vertex
		// per segment all sitting at the same point, and neither is a hole.
		const std::pair<const char*, Basalt::BuiltinMeshData (*)()> closed[] = {
			{ "Cube",     &Basalt::BuiltinMeshes::BuildCube     },
			{ "Sphere",   &Basalt::BuiltinMeshes::BuildSphere   },
			{ "Capsule",  &Basalt::BuiltinMeshes::BuildCapsule  },
			{ "Cylinder", &Basalt::BuiltinMeshes::BuildCylinder },
			{ "Cone",     &Basalt::BuiltinMeshes::BuildCone     },
		};

		for (const auto& [name, build] : closed)
		{
			const Basalt::BuiltinMeshData data = build();
			const std::string label = std::string("closed builtin mesh ") + name;

			auto edgeKey = [&data](uint32_t from, uint32_t to)
			{
				const glm::vec3& a = data.Positions[from];
				const glm::vec3& b = data.Positions[to];
				std::array<int64_t, 3> keys{ std::llround(a.x * 1.0e5f), std::llround(a.y * 1.0e5f), std::llround(a.z * 1.0e5f) };
				std::array<int64_t, 3> other{ std::llround(b.x * 1.0e5f), std::llround(b.y * 1.0e5f), std::llround(b.z * 1.0e5f) };
				return keys < other ? std::make_pair(keys, other) : std::make_pair(other, keys);
			};

			std::map<decltype(edgeKey(0, 0)), uint32_t> counts;
			for (size_t index = 0; index + 2 < data.Indices.size(); index += 3)
			{
				for (int side = 0; side < 3; ++side)
				{
					const uint32_t from = data.Indices[index + static_cast<size_t>(side)];
					const uint32_t to = data.Indices[index + static_cast<size_t>((side + 1) % 3)];
					if (glm::length(data.Positions[from] - data.Positions[to]) < 1e-6f)
					{
						// A degenerate edge, from two vertices at one point. Not a surface edge.
						continue;
					}
					counts[edgeKey(from, to)]++;
				}
			}

			uint32_t boundary = 0;
			uint32_t nonmanifold = 0;
			for (const auto& [edge, count] : counts)
			{
				boundary += (count == 1u) ? 1u : 0u;
				nonmanifold += (count > 2u) ? 1u : 0u;
			}
			CHECK_MESSAGE(boundary == 0u, (label + " has no boundary edge"));
			CHECK_MESSAGE(nonmanifold == 0u, (label + " has no non-manifold edge"));

			// Every one of these is convex, so the bounds centre is inside it and a
			// correctly wound closed surface faces away from that point. A folded or
			// inverted patch points into the shape and fails this: the capsule's
			// bottom hemisphere once ran its rings pole-first, folding the cap inside
			// itself while staying watertight.
			const Basalt::AABB bounds = data.Submeshes[0].LocalBounds;
			const glm::vec3 interior = (bounds.Min + bounds.Max) * 0.5f;
			uint32_t inward = 0;
			for (size_t index = 0; index + 2 < data.Indices.size(); index += 3)
			{
				const glm::vec3& a = data.Positions[data.Indices[index]];
				const glm::vec3& b = data.Positions[data.Indices[index + 1]];
				const glm::vec3& c = data.Positions[data.Indices[index + 2]];
				const float area = glm::length(glm::cross(b - a, c - a));
				if (area < 1e-9f) continue;
				const glm::vec3 outward = (a + b + c) / 3.0f - interior;
				if (glm::length(outward) < 1e-6f) continue;
				if (glm::dot(glm::normalize(glm::cross(b - a, c - a)), glm::normalize(outward)) < 0.0f) ++inward;
			}
			CHECK_MESSAGE(inward == 0u, (label + " has no inward-facing triangle"));
		}
	}

	TEST_CASE("Asset: mesh bounds are the union of the submeshes")
	{
		// Section 4.2.2: Bounds is the union of the submesh bounds. A union that
		// started from the zero AABB would drag every mesh that never crosses the
		// origin towards it.
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();

		mesh->SetData({}, {}, {}, {}, {});
		const bool emptyIsZero = mesh->GetBounds().Min.x == 0.0f && mesh->GetBounds().Max.x == 0.0f;
		CHECK_MESSAGE(emptyIsZero, "an empty mesh has the zero AABB");

		const std::vector<glm::vec3> positions{
			{ -4.0f, -3.0f, -2.0f },
            { -1.0f, -1.0f, -1.0f }
		};
		const std::vector<glm::vec3> other{
			{ -8.0f, 0.5f, -0.25f }
		};

		std::vector<glm::vec3> all = positions;
		all.insert(all.end(), other.begin(), other.end());

		Basalt::Submesh first;
		first.IndexOffset = 0;
		first.IndexCount = 3;
		first.VertexCount = 2;
		first.LocalBounds.Min = glm::vec3(-4.0f, -3.0f, -2.0f);
		first.LocalBounds.Max = glm::vec3(-1.0f, -1.0f, -1.0f);
		first.Name = "Away_0";

		Basalt::Submesh second;
		second.IndexOffset = 3;
		second.IndexCount = 3;
		second.VertexOffset = 2;
		second.VertexCount = 1;
		second.LocalBounds.Min = glm::vec3(-8.0f, 0.5f, -0.25f);
		second.LocalBounds.Max = glm::vec3(-8.0f, 0.5f, -0.25f);
		second.Name = "Away_1";

		mesh->SetData(all, {}, { 0, 1, 2 }, { first, second }, {});
		const Basalt::AABB& bounds = mesh->GetBounds();
		CHECK_MESSAGE(glm::all(glm::equal(bounds.Min, glm::vec3(-8.0f, -3.0f, -2.0f))), "the union's minimum is wrong");
		CHECK_MESSAGE(glm::all(glm::equal(bounds.Max, glm::vec3(-1.0f, 0.5f, -0.25f))), "the union's maximum is wrong");

		// The single submesh keeps its own bounds.
		mesh->SetData(all, {}, { 0, 1, 2 }, { first }, {});
		const bool singleMatches = glm::all(glm::equal(mesh->GetBounds().Min, first.LocalBounds.Min)) &&
			glm::all(glm::equal(mesh->GetBounds().Max, first.LocalBounds.Max));
		CHECK_MESSAGE(singleMatches, "one submesh gives its own bounds");
	}

	TEST_CASE("Asset: runtime manager loads from pak")
	{
		Basalt::Testing::TestEnvironment env;
		const std::filesystem::path pakPath = env.GetTempDirectory() / "Game.pak";

		// A material and a prefab, cooked exactly the way the exporter cooks
		// them (section 4.6): one AssetSerializer blob per asset, written by
		// PakWriter into a single pak.
		constexpr Basalt::AssetHandle materialHandle{ 0x000000000000a11fULL };
		constexpr Basalt::AssetHandle prefabHandle{ 0x000000000000b22eULL };
		constexpr const char* prefabRoot = "0000000000000071";

		Basalt::MaterialParameters parameters;
		parameters.BaseColor = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
		parameters.Metallic = 0.9f;
		parameters.Roughness = 0.1f;
		parameters.DoubleSided = true;
		auto source = Basalt::CreateRef<Basalt::Material>();
		source->SetParametersForLoad(parameters);
		const Basalt::Result<std::vector<uint8_t>> materialBlob = Basalt::AssetSerializer::Serialize(*source);
		REQUIRE_MESSAGE(
			materialBlob.IsOk(), (std::string("material blob: ") + (materialBlob.IsOk() ? "" : materialBlob.GetError().Message)));

		Basalt::Json::Document document;
		document["Format"] = "Prefab";
		document["Version"] = 1;
		document["Root"] = prefabRoot;
		Basalt::Json::Document entity;
		entity["ID"] = prefabRoot;
		entity["Name"] = "Block";
		entity["Components"] = Basalt::Json::Document::object();
		document["Entities"] = Basalt::Json::Document::array();
		document["Entities"].push_back(entity);
		auto prefab = Basalt::CreateRef<Basalt::Prefab>();
		const Basalt::Result<Basalt::UUID> rootId = Basalt::UUID::FromString(prefabRoot);
		REQUIRE_MESSAGE(rootId.IsOk(), "the test's prefab root is a valid UUID");
		prefab->SetData(document, rootId.GetValue());
		const Basalt::Result<std::vector<uint8_t>> prefabBlob = Basalt::AssetSerializer::Serialize(*prefab);
		REQUIRE_MESSAGE(prefabBlob.IsOk(), (std::string("prefab blob: ") + (prefabBlob.IsOk() ? "" : prefabBlob.GetError().Message)));

		std::vector<Basalt::PakInput> inputs;
		inputs.push_back({ materialHandle.GetValue(), static_cast<uint32_t>(Basalt::AssetType::Material), "Materials/Brass.mat",
			materialBlob.GetValue() });
		inputs.push_back(
			{ prefabHandle.GetValue(), static_cast<uint32_t>(Basalt::AssetType::Prefab), "Prefabs/Block.prefab", prefabBlob.GetValue() });
		const Basalt::Result<void> written = Basalt::PakWriter::Write(pakPath, inputs);
		REQUIRE_MESSAGE(written.IsOk(), (std::string("pak write: ") + (written.IsOk() ? "" : written.GetError().Message)));

		Basalt::RuntimeAssetManager manager;
		const std::filesystem::path paks[] = { pakPath };
		const Basalt::Result<void> initialized = manager.Initialize(paks);
		REQUIRE_MESSAGE(initialized.IsOk(), (std::string("pak mount: ") + (initialized.IsOk() ? "" : initialized.GetError().Message)));

		// Both assets are known by path before anything is loaded (section
		// 4.3.2: the metadata of every pak entry is registered at mount).
		CHECK_MESSAGE(manager.FindAssetByPath("Materials/Brass.mat") == materialHandle, "the material is found by path");
		CHECK_MESSAGE(manager.FindAssetByPath("Prefabs/Block.prefab") == prefabHandle, "the prefab is found by path");
		CHECK_FALSE(manager.IsAssetLoaded(materialHandle));

		// Load 1: the material by handle.
		const Basalt::Ref<Basalt::Material> loadedMaterial = manager.GetAsset<Basalt::Material>(materialHandle);
		REQUIRE_MESSAGE(loadedMaterial != nullptr, "the material loads from the pak");
		CHECK_MESSAGE(loadedMaterial->GetHandle() == materialHandle, "the object carries the pak's handle");
		CHECK_MESSAGE(glm::length(loadedMaterial->GetParameters().BaseColor - parameters.BaseColor) < 1e-6f,
			"the base colour survives the round trip");
		CHECK_MESSAGE(loadedMaterial->GetParameters().Metallic == doctest::Approx(0.9f), "the metallic survives");
		CHECK_MESSAGE(loadedMaterial->GetParameters().Roughness == doctest::Approx(0.1f), "the roughness survives");
		CHECK_MESSAGE(loadedMaterial->GetParameters().DoubleSided, "the double-sided flag survives");
		CHECK_MESSAGE(manager.IsAssetLoaded(materialHandle), "the material is loaded");
		CHECK_MESSAGE(manager.GetAssetType(materialHandle) == Basalt::AssetType::Material, "the type is the pak's type");
		const Basalt::AssetMetadata* metadata = manager.GetMetadata(materialHandle);
		REQUIRE_MESSAGE(metadata != nullptr, "the pak entry has metadata");
		CHECK_MESSAGE(metadata->Path == "Materials/Brass.mat", "the metadata keeps the pak's path");

		// Load 2: the same material by path, which must hit the cache.
		const Basalt::AssetHandle materialByPath = manager.FindAssetByPath("Materials/Brass.mat");
		const Basalt::Ref<Basalt::Material> materialAgain = manager.GetAsset<Basalt::Material>(materialByPath);
		CHECK_MESSAGE(materialAgain == loadedMaterial, "the second load is the cached object");

		// Load 3: the prefab by handle, root entity included.
		const Basalt::Ref<Basalt::Prefab> loadedPrefab = manager.GetAsset<Basalt::Prefab>(prefabHandle);
		REQUIRE_MESSAGE(loadedPrefab != nullptr, "the prefab loads from the pak");
		CHECK_MESSAGE(loadedPrefab->GetRootEntity() == rootId.GetValue(), "the prefab keeps its root entity");
		CHECK_MESSAGE(loadedPrefab->GetDocument().contains("Entities"), "the prefab keeps its entities");

		// Load 4: the same prefab by path.
		const Basalt::AssetHandle prefabByPath = manager.FindAssetByPath("Prefabs/Block.prefab");
		const Basalt::Ref<Basalt::Prefab> prefabAgain = manager.GetAsset<Basalt::Prefab>(prefabByPath);
		CHECK_MESSAGE(prefabAgain == loadedPrefab, "the prefab by path is the cached object");

		// A handle the pak does not hold serves the error asset, as everywhere
		// else (section 4.8), and the manager unloads cleanly.
		CHECK_MESSAGE(manager.GetAsset<Basalt::Material>(UnknownHandle) != nullptr, "an unknown handle falls back");
		manager.Shutdown();
		CHECK_MESSAGE(!manager.IsAssetLoaded(materialHandle), "shutdown drops the cache");
	}

	// The runtime blob codecs of 04-AssetSystem.md section 4.6.2 are shared by
	// every manager, so a field that silently disappears here would ship in a
	// cooked game. This is the codec's own safety net for the types the pak
	// test does not cover.
	TEST_CASE("Asset: cooked blobs round trip every cooked type")
	{
		Basalt::Testing::TestEnvironment env;
		constexpr Basalt::AssetHandle meshHandle{ 0x000000000000c33dULL };
		constexpr Basalt::AssetHandle scriptHandle{ 0x000000000000d44cULL };
		constexpr Basalt::AssetHandle clipHandle{ 0x000000000000e55bULL };
		constexpr Basalt::AssetHandle sceneHandle{ 0x000000000000f66aULL };

		// Mesh: the built-in cube, so the geometry is the well-formed one.
		const Basalt::BuiltinMeshData cube = Basalt::BuiltinMeshes::BuildCube();
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes,
			std::vector<Basalt::AssetHandle>{ Basalt::AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit) });
		const Basalt::Result<std::vector<uint8_t>> meshBlob = Basalt::AssetSerializer::Serialize(*mesh);
		REQUIRE_MESSAGE(meshBlob.IsOk(), std::string(meshBlob.IsOk() ? "mesh cooked" : meshBlob.GetError().Message));
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> meshBack =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Mesh, meshHandle, meshBlob.GetValue(), nullptr);
		REQUIRE_MESSAGE(meshBack.IsOk(), std::string(meshBack.IsOk() ? "mesh decoded" : meshBack.GetError().Message));
		const Basalt::Ref<Basalt::Mesh> decodedMesh = std::static_pointer_cast<Basalt::Mesh>(meshBack.GetValue());
		CHECK_MESSAGE(decodedMesh->GetHandle() == meshHandle, "the decoded mesh carries the handle it was given");
		CHECK_MESSAGE(decodedMesh->GetPositions() == mesh->GetPositions(), "the positions survive");
		CHECK_MESSAGE(decodedMesh->GetIndices() == mesh->GetIndices(), "the indices survive");
		CHECK_MESSAGE(decodedMesh->GetAttributes().size() == mesh->GetAttributes().size(), "the attributes survive");
		CHECK_MESSAGE(decodedMesh->GetAttributes()[0].Normal == mesh->GetAttributes()[0].Normal, "the first normal survives");
		CHECK_MESSAGE(decodedMesh->GetAttributes()[0].Tangent == mesh->GetAttributes()[0].Tangent, "the first tangent survives");
		CHECK_MESSAGE(decodedMesh->GetSubmeshes()[0].Name == "Cube_0", "the submesh name survives");
		CHECK_MESSAGE(decodedMesh->GetDefaultMaterials().size() == 1, "the default material survives");
		CHECK_MESSAGE(!decodedMesh->GetDefaultMaterials().empty(), "the default material is there to compare");
		if (!decodedMesh->GetDefaultMaterials().empty())
		{
			CHECK_MESSAGE(decodedMesh->GetDefaultMaterials()[0] == Basalt::AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit),
				"the default material is the lit one");
		}
		CHECK_MESSAGE(glm::length(decodedMesh->GetBounds().Min - mesh->GetBounds().Min) < 1e-6f, "the bounds survive");

		// Script: source, chunk name, one error and one property schema.
		auto script = Basalt::CreateRef<Basalt::ScriptAsset>();
		Basalt::ScriptPropertyDesc property;
		property.Name = "Speed";
		property.Type = Basalt::ScriptPropertyType::Float;
		property.Default = 3.5;
		property.Min = 0.0;
		property.Max = 10.0;
		property.Tooltip = "metres per second";
		script->SetData("return {}", "game/player",
			{
				property
        },
			{ Basalt::ScriptError{ 4, "expected ')'" } });
		const Basalt::Result<std::vector<uint8_t>> scriptBlob = Basalt::AssetSerializer::Serialize(*script);
		REQUIRE_MESSAGE(scriptBlob.IsOk(), std::string(scriptBlob.IsOk() ? "script cooked" : scriptBlob.GetError().Message));
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> scriptBack =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Script, scriptHandle, scriptBlob.GetValue(), nullptr);
		REQUIRE_MESSAGE(scriptBack.IsOk(), std::string(scriptBack.IsOk() ? "script decoded" : scriptBack.GetError().Message));
		const Basalt::Ref<Basalt::ScriptAsset> decodedScript = std::static_pointer_cast<Basalt::ScriptAsset>(scriptBack.GetValue());
		CHECK_MESSAGE(decodedScript->GetSource() == "return {}", "the source survives");
		CHECK_MESSAGE(decodedScript->GetChunkName() == "game/player", "the chunk name survives");
		CHECK_MESSAGE(decodedScript->GetProperties().size() == 1, "one property survives");
		CHECK_MESSAGE(decodedScript->GetProperties()[0].Name == "Speed", "the property name survives");
		CHECK_MESSAGE(decodedScript->GetProperties()[0].Type == Basalt::ScriptPropertyType::Float, "the property type survives");
		CHECK_MESSAGE(decodedScript->GetProperties()[0].Tooltip == "metres per second", "the tooltip survives");
		CHECK_MESSAGE(decodedScript->GetErrors().size() == 1, "the error list survives");
		CHECK_MESSAGE(decodedScript->GetErrors()[0].Line == 4, "the error line survives");
		CHECK_MESSAGE(decodedScript->GetErrors()[0].Message == "expected ')'", "the error message survives");

		// AudioClip: metadata only, the encoded file is a raw pak entry.
		auto clip = Basalt::CreateRef<Basalt::AudioClip>();
		clip->SetData("assets://Audio/LineClear.ogg", Basalt::AudioClip::LoadMode::Stream, 1.25f, 2, 48000);
		const Basalt::Result<std::vector<uint8_t>> clipBlob = Basalt::AssetSerializer::Serialize(*clip);
		REQUIRE_MESSAGE(clipBlob.IsOk(), std::string(clipBlob.IsOk() ? "clip cooked" : clipBlob.GetError().Message));
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> clipBack =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::AudioClip, clipHandle, clipBlob.GetValue(), nullptr);
		REQUIRE_MESSAGE(clipBack.IsOk(), std::string(clipBack.IsOk() ? "clip decoded" : clipBack.GetError().Message));
		const Basalt::Ref<Basalt::AudioClip> decodedClip = std::static_pointer_cast<Basalt::AudioClip>(clipBack.GetValue());
		CHECK_MESSAGE(decodedClip->GetVfsPath() == "assets://Audio/LineClear.ogg", "the clip path survives");
		CHECK_MESSAGE(decodedClip->GetMode() == Basalt::AudioClip::LoadMode::Stream, "the load mode survives");
		CHECK_MESSAGE(decodedClip->GetDuration() == doctest::Approx(1.25f), "the duration survives");
		CHECK_MESSAGE(decodedClip->GetChannels() == 2, "the channel count survives");
		CHECK_MESSAGE(decodedClip->GetSampleRate() == 48000, "the sample rate survives");

		// Texture2D: the pixel chain of section 4.6.2's ETEX, mip by mip.
		constexpr Basalt::AssetHandle textureHandle{ 0x000000000000b44eULL };
		auto texture = Basalt::CreateRef<Basalt::Texture2D>();
		texture->SetPixels(2, 2, Basalt::TextureFormat::Rgba8Srgb, 2, Basalt::SamplerSettings{});
		texture->SetMips({
			{ 0x10, 0x20, 0x30, 0xff, 0x40, 0x50, 0x60, 0xff, 0x70, 0x80, 0x90, 0xff, 0xa0, 0xb0, 0xc0, 0xff },
			{ 0xd0, 0xe0, 0xf0, 0xff }
        });
		const Basalt::Result<std::vector<uint8_t>> textureBlob = Basalt::AssetSerializer::Serialize(*texture);
		REQUIRE_MESSAGE(textureBlob.IsOk(), std::string(textureBlob.IsOk() ? "texture cooked" : textureBlob.GetError().Message));
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> textureBack =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Texture2D, textureHandle, textureBlob.GetValue(), nullptr);
		REQUIRE_MESSAGE(textureBack.IsOk(), std::string(textureBack.IsOk() ? "texture decoded" : textureBack.GetError().Message));
		const Basalt::Ref<Basalt::Texture2D> decodedTexture = std::static_pointer_cast<Basalt::Texture2D>(textureBack.GetValue());
		CHECK_MESSAGE(decodedTexture->GetWidth() == 2, "the width survives");
		CHECK_MESSAGE(decodedTexture->GetHeight() == 2, "the height survives");
		CHECK_MESSAGE(decodedTexture->GetFormat() == Basalt::TextureFormat::Rgba8Srgb, "the format survives");
		CHECK_MESSAGE(decodedTexture->GetMipCount() == 2, "the mip count survives");
		const bool baseSurvives = std::equal(
			texture->GetMip(0).begin(), texture->GetMip(0).end(), decodedTexture->GetMip(0).begin(), decodedTexture->GetMip(0).end());
		const bool topSurvives = std::equal(
			texture->GetMip(1).begin(), texture->GetMip(1).end(), decodedTexture->GetMip(1).begin(), decodedTexture->GetMip(1).end());
		CHECK_MESSAGE(baseSurvives, "the base level survives");
		CHECK_MESSAGE(topSurvives, "the top level survives");

		// Scene: the document is carried verbatim.
		Basalt::Json::Document sceneDocument;
		sceneDocument["Format"] = "Scene";
		sceneDocument["Version"] = 1;
		sceneDocument["Entities"] = Basalt::Json::Document::array();
		auto scene = Basalt::CreateRef<Basalt::SceneAsset>();
		scene->SetData(sceneDocument);
		const Basalt::Result<std::vector<uint8_t>> sceneBlob = Basalt::AssetSerializer::Serialize(*scene);
		REQUIRE_MESSAGE(sceneBlob.IsOk(), std::string(sceneBlob.IsOk() ? "scene cooked" : sceneBlob.GetError().Message));
		const Basalt::Result<Basalt::Ref<Basalt::Asset>> sceneBack =
			Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Scene, sceneHandle, sceneBlob.GetValue(), nullptr);
		REQUIRE_MESSAGE(sceneBack.IsOk(), std::string(sceneBack.IsOk() ? "scene decoded" : sceneBack.GetError().Message));
		const Basalt::Ref<Basalt::SceneAsset> decodedScene = std::static_pointer_cast<Basalt::SceneAsset>(sceneBack.GetValue());
		CHECK_MESSAGE(decodedScene->GetDocument() == sceneDocument, "the scene document survives verbatim");

		// Corruption is refused, never guessed at.
		std::vector<uint8_t> wrongMagic = meshBlob.GetValue();
		wrongMagic[0] = 'X';
		CHECK_MESSAGE(Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Mesh, meshHandle, wrongMagic, nullptr).IsError(),
			"a foreign magic is corrupt");
		CHECK_MESSAGE(Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Scene, sceneHandle, meshBlob.GetValue(), nullptr).IsError(),
			"a mesh blob is not a scene");
		std::vector<uint8_t> shortMip = textureBlob.GetValue();
		// Truncate inside the base level: the reader must refuse the size.
		shortMip.resize(shortMip.size() - 8);
		CHECK_MESSAGE(Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Texture2D, textureHandle, shortMip, nullptr).IsError(),
			"a texture blob with a short mip is corrupt");
		const std::vector<uint8_t> truncated(meshBlob.GetValue().begin(), meshBlob.GetValue().begin() + 8);
		CHECK_MESSAGE(Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Mesh, meshHandle, truncated, nullptr).IsError(),
			"a truncated blob is corrupt");
		std::vector<uint8_t> empty;
		CHECK_MESSAGE(Basalt::AssetSerializer::Deserialize(Basalt::AssetType::Mesh, meshHandle, empty, nullptr).IsError(),
			"an empty blob is corrupt");
		CHECK_MESSAGE(Basalt::AssetSerializer::Serialize(*mesh).IsOk(), "the cube still cooks");
	}
}
