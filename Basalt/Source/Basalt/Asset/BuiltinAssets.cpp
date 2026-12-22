// The built-in engine assets, docs/design/04-AssetSystem.md section 4.9.
//
// The registration order matters for one reason only: the error assets of
// section 4.8 must be in place before anything else can ask for an asset, so
// every object is built, kept, registered, and only then mapped to the type it
// stands in for. Everything here is CPU-side; the GPU uploads arrive with the
// texture importer and with the renderer's mesh buffers.

#include "Basalt/Asset/BuiltinAssets.h"

#include "Basalt/Asset/Asset.h"
#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/FontBaker.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Asset/ScriptAsset.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Assert.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/TextureGpu.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Basalt
{
	namespace
	{
		// A registry entry for a built-in: loaded from the start, no importer and
		// no settings (section 4.2.3 -- those two fields are editor-only). The
		// handle here becomes the object's handle when the manager registers it.
		AssetMetadata MakeBuiltinMetadata(AssetHandle handle, AssetType type, const std::string& path)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			metadata.State = AssetState::Loaded;
			return metadata;
		}

		// Every built-in path with the handle it is registered under, in the
		// order of the section 4.9 table.
		const std::pair<std::string_view, AssetHandle> BuiltinPathTable[] = {
			{ "engine://Meshes/Cube",             AssetHandle(BuiltinAssets::MeshCube)              },
			{ "engine://Meshes/Sphere",           AssetHandle(BuiltinAssets::MeshSphere)            },
			{ "engine://Meshes/Plane",            AssetHandle(BuiltinAssets::MeshPlane)             },
			{ "engine://Meshes/Quad",             AssetHandle(BuiltinAssets::MeshQuad)              },
			{ "engine://Meshes/Capsule",          AssetHandle(BuiltinAssets::MeshCapsule)           },
			{ "engine://Meshes/Cylinder",         AssetHandle(BuiltinAssets::MeshCylinder)          },
			{ "engine://Meshes/Cone",             AssetHandle(BuiltinAssets::MeshCone)              },
			{ "engine://Meshes/ErrorCube",        AssetHandle(BuiltinAssets::MeshError)             },
			{ "engine://HDRIs/DefaultSky",        AssetHandle(BuiltinAssets::EnvironmentDefaultSky) },
			{ "engine://Materials/DefaultLit",    AssetHandle(BuiltinAssets::MaterialDefaultLit)    },
			{ "engine://Materials/DefaultUnlit",  AssetHandle(BuiltinAssets::MaterialDefaultUnlit)  },
			{ "engine://Materials/ErrorMaterial", AssetHandle(BuiltinAssets::MaterialError)         },
			{ "engine://Textures/White",          AssetHandle(BuiltinAssets::TextureWhite)          },
			{ "engine://Textures/Black",          AssetHandle(BuiltinAssets::TextureBlack)          },
			{ "engine://Textures/FlatNormal",     AssetHandle(BuiltinAssets::TextureFlatNormal)     },
			{ "engine://Textures/Checker",        AssetHandle(BuiltinAssets::TextureChecker)        },
			{ "engine://Fonts/DefaultFont",       AssetHandle(BuiltinAssets::FontDefault)           },
			{ "engine://Audio/SilentClip",        AssetHandle(BuiltinAssets::AudioSilent)           },
			{ "engine://Scripts/EmptyScript",     AssetHandle(BuiltinAssets::ScriptEmpty)           },
			{ "engine://Prefabs/EmptyPrefab",     AssetHandle(BuiltinAssets::PrefabEmpty)           },
		};

		// The default material of every built-in primitive (section 4.9).
		AssetHandle DefaultLitHandle()
		{
			return AssetHandle(BuiltinAssets::MaterialDefaultLit);
		}

		// One built-in primitive. Its submeshes are already named "<Name>_0" by
		// the builders in BuiltinMeshes.cpp, so the name is not passed here.
		Ref<Mesh> MakeMesh(BuiltinMeshData data)
		{
			Ref<Mesh> mesh = CreateRef<Mesh>();
			std::vector<AssetHandle> materials{ DefaultLitHandle() };
			mesh->SetData(std::move(data.Positions), std::move(data.Attributes), std::move(data.Indices), std::move(data.Submeshes),
				std::move(materials));
			return mesh;
		}

		// A built-in material's parameters are set without clamping: they are
		// already inside every documented range, and a built-in must not be able
		// to log a clamp warning.
		Ref<Material> MakeMaterial(const MaterialParameters& parameters)
		{
			Ref<Material> material = CreateRef<Material>();
			material->SetParametersForLoad(parameters);
			return material;
		}

		Ref<Texture2D> MakeTexture(uint32_t width, uint32_t height, TextureFormat format, const SamplerSettings& sampler)
		{
			Ref<Texture2D> texture = CreateRef<Texture2D>();
			// The GPU state of a built-in is attached by the renderer: the
			// generated pixels go up in Renderer::Initialize (06-Renderer.md
			// section 6.10.5), because the device may not exist when the asset
			// manager is built. So MakeTexture is called without a device.
			texture->SetPixels(width, height, format, 1, sampler);
			return texture;
		}
	}

	namespace BuiltinAssets
	{
		void Register(AssetManagerBase& manager, GraphicsDevice* device, VirtualFileSystem* fileSystem)
		{
			// Section 4.8: the object each type falls back to. The mesh's error
			// asset is a dedicated cube (ErrorCube) rather than one of the seven
			// primitives below: an error asset has to be an object no legitimate
			// asset is, or a consumer that compares a resolved mesh against it --
			// like the editor's collider-outline gizmo -- would reject a legitimate
			// mesh too.
			std::map<AssetType, Ref<Asset>> errorAssets;

			// The seven primitives (section 4.9).
			struct Primitive
			{
				uint64_t Handle;
				const char* Name;
			};
			const std::pair<Primitive, BuiltinMeshData (*)()> primitives[] = {
				{ { MeshCube, "Cube" },         &BuiltinMeshes::BuildCube     },
				{ { MeshSphere, "Sphere" },     &BuiltinMeshes::BuildSphere   },
				{ { MeshPlane, "Plane" },       &BuiltinMeshes::BuildPlane    },
				{ { MeshQuad, "Quad" },         &BuiltinMeshes::BuildQuad     },
				{ { MeshCapsule, "Capsule" },   &BuiltinMeshes::BuildCapsule  },
				{ { MeshCylinder, "Cylinder" }, &BuiltinMeshes::BuildCylinder },
				{ { MeshCone, "Cone" },         &BuiltinMeshes::BuildCone     },
			};
			for (const auto& [primitive, build] : primitives)
			{
				const std::string path = std::string("engine://Meshes/") + primitive.Name;
				Ref<Mesh> mesh = MakeMesh(build());
				// The primitives have complete CPU data, so they get their GPU
				// buffers here. --null-gpu passes a null device and every mesh keeps
				// its CPU data only, which physics and raycasts do not care about.
				if (device != nullptr)
				{
					if (const Result<void> uploaded = MeshGpu::Upload(*device, *mesh); uploaded.IsError())
						BS_CORE_WARN_TAG(
							"Asset", "Built-in mesh {} could not be uploaded: {}", primitive.Name, uploaded.GetError().Message);
				}
				manager.RegisterAsset(mesh, MakeBuiltinMetadata(AssetHandle(primitive.Handle), AssetType::Mesh, path), AssetFlags::Builtin);
			}

			// Section 4.8's mesh error asset. This assignment used to sit inside the
			// primitive loop above, so every primitive overwrote it and the last one
			// -- the cone -- became the error asset: the editor's gizmo then refused
			// the built-in cone's own collider, and a failed mesh load would have
			// rendered a cone instead of the error stand-in.
			{
				Ref<Mesh> errorCube = MakeMesh(BuiltinMeshes::BuildCube());
				if (device != nullptr)
				{
					if (const Result<void> uploaded = MeshGpu::Upload(*device, *errorCube); uploaded.IsError())
						BS_CORE_WARN_TAG("Asset", "Built-in error mesh could not be uploaded: {}", uploaded.GetError().Message);
				}
				manager.RegisterAsset(errorCube, MakeBuiltinMetadata(AssetHandle(MeshError), AssetType::Mesh, "engine://Meshes/ErrorCube"),
					AssetFlags::Builtin | AssetFlags::Error);
				errorAssets[AssetType::Mesh] = errorCube;
			}

			// The three built-in materials. ErrorMaterial has a role of its own
			// (section 4.8), so it is flagged Error; the two defaults are ordinary
			// assets.
			{
				MaterialParameters lit;
				lit.Shading = ShadingModel::Lit;
				lit.BaseColor = glm::vec4(1.0f);
				lit.Metallic = 0.0f;
				lit.Roughness = 0.5f;
				Ref<Material> material = MakeMaterial(lit);
				manager.RegisterAsset(material,
					MakeBuiltinMetadata(
						AssetHandle(BuiltinAssets::MaterialDefaultLit), AssetType::Material, "engine://Materials/DefaultLit"),
					AssetFlags::Builtin);

				MaterialParameters unlit;
				unlit.Shading = ShadingModel::Unlit;
				unlit.BaseColor = glm::vec4(1.0f);
				material = MakeMaterial(unlit);
				manager.RegisterAsset(material,
					MakeBuiltinMetadata(
						AssetHandle(BuiltinAssets::MaterialDefaultUnlit), AssetType::Material, "engine://Materials/DefaultUnlit"),
					AssetFlags::Builtin);

				MaterialParameters error;
				error.Shading = ShadingModel::Unlit;
				error.BaseColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
				material = MakeMaterial(error);
				errorAssets[AssetType::Material] = material;
				manager.RegisterAsset(material,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::MaterialError), AssetType::Material, "engine://Materials/ErrorMaterial"),
					AssetFlags::Builtin | AssetFlags::Error);
			}

			// The four built-in textures. The section 4.9 table documents the
			// filter of White only; the rest keep the SamplerSettings defaults.
			{
				SamplerSettings linear;
				linear.Filter = TextureFilter::Linear;
				linear.MaxAnisotropy = 1; // a 1x1 texture has nothing to resolve
				Ref<Texture2D> texture = MakeTexture(1, 1, TextureFormat::Rgba8Srgb, linear);
				manager.RegisterAsset(texture,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::TextureWhite), AssetType::Texture2D, "engine://Textures/White"),
					AssetFlags::Builtin);

				SamplerSettings nearest;
				nearest.Filter = TextureFilter::Nearest;
				nearest.MaxAnisotropy = 1;
				texture = MakeTexture(1, 1, TextureFormat::Rgba8Srgb, nearest);
				manager.RegisterAsset(texture,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::TextureBlack), AssetType::Texture2D, "engine://Textures/Black"),
					AssetFlags::Builtin);

				texture = MakeTexture(1, 1, TextureFormat::Rgba8Unorm, nearest);
				manager.RegisterAsset(texture,
					MakeBuiltinMetadata(
						AssetHandle(BuiltinAssets::TextureFlatNormal), AssetType::Texture2D, "engine://Textures/FlatNormal"),
					AssetFlags::Builtin);

				// The error texture of section 4.8: magenta and black 8-pixel
				// squares, nearest-filtered so the squares stay crisp.
				texture = MakeTexture(64, 64, TextureFormat::Rgba8Srgb, nearest);
				errorAssets[AssetType::Texture2D] = texture;
				manager.RegisterAsset(texture,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::TextureChecker), AssetType::Texture2D, "engine://Textures/Checker"),
					AssetFlags::Builtin | AssetFlags::Error);
			}

			// The default environment map, whose sizes are section 4.2.2's defaults.
			// The cubes and the SH9 come from Basalt/Resources/HDRIs/DefaultSky.hdr:
			// the editor cooks that file into this very asset through
			// EditorAssetManager::CookDefaultSky, which runs the IBL passes of
			// 06-Renderer.md section 6.7 with the shader library the editor was given.
			// A process with no device (the runtime before Basalt.pak exists, and the
			// tests that run under --null-gpu) keeps the sizes alone, which
			// EnvironmentMap::HasCubeData reports and Scene::BuildRenderScene then
			// treats as "no environment" rather than as a sky with no texture.
			{
				Ref<EnvironmentMap> sky = CreateRef<EnvironmentMap>();
				sky->SetSizes(1024, 256);
				errorAssets[AssetType::EnvironmentMap] = sky;
				manager.RegisterAsset(sky,
					MakeBuiltinMetadata(
						AssetHandle(BuiltinAssets::EnvironmentDefaultSky), AssetType::EnvironmentMap, "engine://HDRIs/DefaultSky"),
					AssetFlags::Builtin);
			}

			// The default font is baked from the engine's own resource by the
			// same baker the editor's font importer uses (section 4.4.7), so a
			// project that names no font still gets text. A manager with no
			// engine scheme mounted -- a test that builds one by hand -- keeps
			// the error font, and a font that fails to bake logs once and does
			// the same rather than taking the application down.
			{
				Ref<Font> font = CreateRef<Font>();
				if (fileSystem != nullptr)
				{
					const Result<std::vector<uint8_t>> bytes = fileSystem->ReadBytes("engine://Resources/Fonts/Inter-Regular.ttf");
					if (bytes.IsError())
					{
						BS_CORE_WARN_TAG("Asset", "the default font could not be read: {}", bytes.GetError().Message);
					}
					else
					{
						const FontBakeSettings settings;
						const Result<Ref<Font>> baked = BakeFont(bytes.GetValue(), settings, "engine://Resources/Fonts/Inter-Regular.ttf");
						if (baked.IsError())
						{
							BS_CORE_WARN_TAG("Asset", "the default font could not be baked: {}", baked.GetError().Message);
						}
						else
						{
							font = baked.GetValue();
							// The baker produces pixels; the atlas a scene can bind is
							// made here, from the device this call was handed (06
							// section 6.4.7). Without it every `DrawText` finds a null
							// atlas and the game draws no text at all.
							if (device != nullptr)
							{
								const Result<void> uploaded = TextureGpu::Upload(*device, *font);
								if (uploaded.IsError())
									BS_CORE_WARN_TAG(
										"Asset", "the default font's atlas could not be uploaded: {}", uploaded.GetError().Message);
							}
						}
					}
				}
				errorAssets[AssetType::Font] = font;
				manager.RegisterAsset(font,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::FontDefault), AssetType::Font, "engine://Fonts/DefaultFont"),
					AssetFlags::Builtin);
			}

			// The silent clip: no path and no duration, flagged Error, so the
			// audio engine reads it as "nothing playable" (08 section 8.3.2).
			{
				Ref<AudioClip> clip = CreateRef<AudioClip>();
				errorAssets[AssetType::AudioClip] = clip;
				manager.RegisterAsset(clip,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::AudioSilent), AssetType::AudioClip, "engine://Audio/SilentClip"),
					AssetFlags::Builtin | AssetFlags::Error);
			}

			// The empty script: a valid chunk returning an empty table, so a
			// missing script instance is a no-op rather than an error.
			{
				Ref<ScriptAsset> script = CreateRef<ScriptAsset>();
				script->SetData("return {}", "engine://Scripts/EmptyScript", {}, {});
				errorAssets[AssetType::Script] = script;
				manager.RegisterAsset(script,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::ScriptEmpty), AssetType::Script, "engine://Scripts/EmptyScript"),
					AssetFlags::Builtin);
			}

			// The empty prefab: one entity named "Empty" and nothing else
			// (section 4.9). Its ID is prefab-local and fixed so the document is
			// identical every run; 0 is not usable because the scene format
			// rejects an all-zero ID.
			{
				Ref<Prefab> prefab = CreateRef<Prefab>();
				Json::Document entity;
				entity["ID"] = "0000000000000070";
				entity["Name"] = "Empty";
				entity["Components"] = Json::Document::object();

				Json::Document entities = Json::Document::array();
				entities.push_back(std::move(entity));

				Json::Document document;
				document["Format"] = "Prefab";
				document["Version"] = 1;
				document["Root"] = "0000000000000070";
				document["Entities"] = std::move(entities);

				const UUID root = UUID(0x0000000000000070ULL);
				prefab->SetData(std::move(document), root);
				errorAssets[AssetType::Prefab] = prefab;
				manager.RegisterAsset(prefab,
					MakeBuiltinMetadata(AssetHandle(BuiltinAssets::PrefabEmpty), AssetType::Prefab, "engine://Prefabs/EmptyPrefab"),
					AssetFlags::Builtin);
			}

			// Scene has no error asset (section 4.8): a missing scene fails the
			// load instead of standing in for another scene.
			for (const auto& [type, asset] : errorAssets)
			{
				manager.SetErrorAsset(type, asset);
			}
		}

		AssetHandle FindBuiltin(std::string_view path)
		{
			for (const auto& [candidate, handle] : BuiltinPathTable)
			{
				if (candidate == path)
				{
					return handle;
				}
			}
			return AssetHandle(0);
		}
	}
}
