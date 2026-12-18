#include "SceneTemplate.h"

#include "Basalt/Asset/AssetTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Basalt
{
	namespace
	{
		// DefaultSky's fixed built-in handle (04-AssetSystem.md section 4.9).
		constexpr uint64_t DefaultSkyHandle = 0x000000000000000fULL;

		Json::Document MakeEntity(const UUID& id, std::string_view name, Json::Document components)
		{
			Json::Document document = Json::Document::object();
			document["ID"] = id.ToString();
			document["Name"] = std::string(name);
			document["Parent"] = nullptr;
			document["Components"] = std::move(components);
			return document;
		}

		Json::Document TransformOf(glm::vec3 translation, const glm::quat& rotation)
		{
			Json::Document transform = Json::Document::object();
			transform["Translation"] = Json::FromVec3(translation);
			transform["Rotation"] = Json::FromQuat(rotation);
			return transform;
		}

		// The section 10.2.3 item 2 template: a camera pitched -10 degrees, a sun
		// yawed 30 and pitched -50, and a sky light. Every entity gets a fresh
		// UUID, so two scenes made from the template never share one.
		Json::Document MakeDefault3DEntities()
		{
			Json::Document cameraComponents = Json::Document::object();
			cameraComponents["Transform"] = TransformOf({ 0.0F, 2.0F, 8.0F }, glm::angleAxis(glm::radians(-10.0F), glm::vec3(1, 0, 0)));
			cameraComponents["Camera"] = Json::Document::object();
			cameraComponents["PostProcess"] = Json::Document::object();

			const glm::quat lightRotation =
				glm::angleAxis(glm::radians(-50.0F), glm::vec3(1, 0, 0)) * glm::angleAxis(glm::radians(30.0F), glm::vec3(0, 1, 0));
			Json::Document lightComponents = Json::Document::object();
			lightComponents["Transform"] = TransformOf({ 0.0F, 5.0F, 0.0F }, lightRotation);
			lightComponents["DirectionalLight"] = Json::Document::object();

			Json::Document skyComponents = Json::Document::object();
			Json::Document skyLight = Json::Document::object();
			skyLight["Environment"] = AssetHandleToString(AssetHandle(DefaultSkyHandle));
			skyComponents["SkyLight"] = std::move(skyLight);

			Json::Document entities = Json::Document::array();
			entities.push_back(MakeEntity(UUID(), "Main Camera", std::move(cameraComponents)));
			entities.push_back(MakeEntity(UUID(), "Directional Light", std::move(lightComponents)));
			entities.push_back(MakeEntity(UUID(), "Sky Light", std::move(skyComponents)));
			return entities;
		}
	} // namespace

	Json::Document MakeSceneDocument(SceneTemplate sceneTemplate, std::string_view sceneName)
	{
		Json::Document entities = sceneTemplate == SceneTemplate::Default3D ? MakeDefault3DEntities() : Json::Document::array();

		Json::Document document = Json::Document::object();
		document["Format"] = "Scene";
		document["Version"] = 1;
		document["Name"] = std::string(sceneName);
		document["Settings"] = Json::Document::object();
		document["Entities"] = std::move(entities);
		return document;
	}
} // namespace Basalt
