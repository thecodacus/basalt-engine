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
			// Khronos PBR Neutral and not the ACES default of 06-Renderer.md section 6.10.4,
			// because ACES desaturates a bright sky: its highlight roll-off pulls a blue sky
			// toward white, and the first thing a new project sees is a grey haze. Over the
			// viewport's sky band the same radiance measures 0.098 saturation under ACES and
			// 0.160 under Khronos Neutral, with a wider spread of luma as well. AgX is worse
			// still (0.074); it is the right curve for a frame with a sun in it and the wrong
			// one for a sky.
			//
			// A stop and a half over the metered exposure on top of that. Auto exposure of
			// 06-Renderer.md section 6.10.3 puts the average of a frame on middle grey, and a
			// partly cloudy sky photographs at close to that value already, so the meter reads
			// a bright sky, decides the frame is over exposed and pulls it down to grey. The
			// tone curve above keeps the contrast of the photograph, so what is left to choose
			// is only how bright the sky is: a stop and a half reads as an overcast-free day
			// without the clouds closing on white. Both are scene values rather than engine
			// defaults, so a game that wants its own look edits or removes them.
			Json::Document postProcess = Json::Document::object();
			postProcess["ExposureCompensation"] = 1.5F;
			postProcess["Tonemapper"] = "KhronosNeutral";
			cameraComponents["PostProcess"] = std::move(postProcess);

			const glm::quat lightRotation =
				glm::angleAxis(glm::radians(-50.0F), glm::vec3(1, 0, 0)) * glm::angleAxis(glm::radians(30.0F), glm::vec3(0, 1, 0));
			Json::Document lightComponents = Json::Document::object();
			lightComponents["Transform"] = TransformOf({ 0.0F, 5.0F, 0.0F }, lightRotation);
			lightComponents["DirectionalLight"] = Json::Document::object();

			Json::Document skyComponents = Json::Document::object();
			Json::Document skyLight = Json::Document::object();
			// The sky a third brighter than its radiance: the built-in sky is a photograph of a
			// real sky, whose zenith measures well under the sun it was photographed next to, and a
			// scene lit by it alone looks underexposed against the direction light's own default of
			// 3. This is the multiplier of section 6.4.3 and not the exposure: it changes what the
			// sky is worth next to other lights, and a frame made of nothing but sky is unchanged
			// by it, because auto exposure follows it up by the same factor.
			skyLight["Environment"] = AssetHandleToString(AssetHandle(DefaultSkyHandle));
			skyLight["Intensity"] = 1.33F;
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
