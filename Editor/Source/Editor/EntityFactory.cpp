// The Entity menu's documents; see EntityFactory.h.

#include "EntityFactory.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/Scene/Scene.h"

namespace Basalt
{
	namespace
	{
		std::string HandleString(uint64_t handle)
		{
			return AssetHandleToString(AssetHandle(handle));
		}

		// The label of the Entity menu item, exactly as section 10.3's table spells
		// it, and the name the created entity is given. One table, in menu order, so
		// the menu and the naming can never disagree about what a kind is.
		struct BuiltinEntityInfo
		{
			std::string_view MenuName;
			std::string_view DefaultName;
		};

		const BuiltinEntityInfo BuiltinEntityNames[] = {
			{ "Create Empty",             "Empty Entity"      },
			{ "Create Camera",            "Main Camera"       },
			{ "Create Directional Light", "Directional Light" },
			{ "Create Point Light",       "Point Light"       },
			{ "Create Spot Light",        "Spot Light"        },
			{ "Create Sky Light",         "Sky Light"         },
			{ "Create Cube",              "Cube"              },
			{ "Create Sphere",            "Sphere"            },
			{ "Create Plane",             "Plane"             },
			{ "Create Capsule",           "Capsule"           },
			{ "Create Cylinder",          "Cylinder"          },
			{ "Create Cone",              "Cone"              },
			{ "Create Audio Source",      "Audio Source"      },
			{ "Create Text",              "Text"              },
		};

		constexpr size_t BuiltinEntityCount = std::size(BuiltinEntityNames);

		const BuiltinEntityInfo& InfoOf(BuiltinEntity kind)
		{
			const size_t index = static_cast<size_t>(kind);
			return index < BuiltinEntityCount ? BuiltinEntityNames[index] : BuiltinEntityNames[0];
		}
	} // namespace

	std::string_view GetBuiltinEntityMenuName(BuiltinEntity kind)
	{
		return InfoOf(kind).MenuName;
	}

	std::string MakeBuiltinEntityName(Scene& scene, BuiltinEntity kind)
	{
		const std::string base = std::string(InfoOf(kind).DefaultName);

		// "Cube", "Cube 1", "Cube 2" ...: the first name the scene does not use, so a
		// second Cube is told apart without renaming either.
		std::string candidate = base;
		for (int suffix = 1; !scene.FindEntitiesByName(candidate).empty(); ++suffix)
		{
			candidate = base + " " + std::to_string(suffix);
		}
		return candidate;
	}

	Json::Document MakeBuiltinEntityDocument(Scene& scene, BuiltinEntity kind, UUID parent)
	{
		Json::Document components = Json::Document::object();
		switch (kind)
		{
			case BuiltinEntity::Camera:
				// The pair the scene's primary camera always carries (section 10.2.3
				// item 2): a camera with nothing behind it renders nothing.
				components["Camera"] = Json::Document::object();
				components["PostProcess"] = Json::Document::object();
				break;
			case BuiltinEntity::DirectionalLight:
				components["DirectionalLight"] = Json::Document::object();
				break;
			case BuiltinEntity::PointLight:
				components["PointLight"] = Json::Document::object();
				break;
			case BuiltinEntity::SpotLight:
				components["SpotLight"] = Json::Document::object();
				break;
			case BuiltinEntity::SkyLight:
			{
				Json::Document skyLight = Json::Document::object();
				skyLight["Environment"] = HandleString(BuiltinAssets::EnvironmentDefaultSky);
				components["SkyLight"] = std::move(skyLight);
				break;
			}
			case BuiltinEntity::AudioSource:
			{
				Json::Document audioSource = Json::Document::object();
				audioSource["Clip"] = HandleString(BuiltinAssets::AudioSilent);
				components["AudioSource"] = std::move(audioSource);
				break;
			}
			case BuiltinEntity::Text:
			{
				Json::Document text = Json::Document::object();
				text["Font"] = HandleString(BuiltinAssets::FontDefault);
				components["Text"] = std::move(text);
				break;
			}
			case BuiltinEntity::Cube:
			case BuiltinEntity::Sphere:
			case BuiltinEntity::Plane:
			case BuiltinEntity::Capsule:
			case BuiltinEntity::Cylinder:
			case BuiltinEntity::Cone:
			{
				uint64_t mesh = BuiltinAssets::MeshCube;
				switch (kind)
				{
					case BuiltinEntity::Sphere:
						mesh = BuiltinAssets::MeshSphere;
						break;
					case BuiltinEntity::Plane:
						mesh = BuiltinAssets::MeshPlane;
						break;
					case BuiltinEntity::Capsule:
						mesh = BuiltinAssets::MeshCapsule;
						break;
					case BuiltinEntity::Cylinder:
						mesh = BuiltinAssets::MeshCylinder;
						break;
					case BuiltinEntity::Cone:
						mesh = BuiltinAssets::MeshCone;
						break;
					default:
						break;
				}

				Json::Document meshComponent = Json::Document::object();
				meshComponent["Mesh"] = HandleString(mesh);
				Json::Document materials = Json::Document::array();
				materials.push_back(HandleString(BuiltinAssets::MaterialDefaultLit));
				meshComponent["Materials"] = std::move(materials);
				components["Mesh"] = std::move(meshComponent);
				break;
			}
			case BuiltinEntity::Empty:
				// A bare entity: the serializer adds the Transform of its own.
				break;
		}

		Json::Document document = Json::Document::object();
		document["ID"] = UUID().ToString();
		document["Name"] = MakeBuiltinEntityName(scene, kind);
		document["Parent"] = parent.IsValid() ? Json::Document(parent.ToString()) : Json::Document(nullptr);
		document["Components"] = std::move(components);
		return document;
	}
} // namespace Basalt
