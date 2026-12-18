// The viewport icons, docs/design/06-Renderer.md section 6.12.4: a 32x32 logical-pixel
// camera-facing quad at every entity that has a light, a camera or an audio source,
// drawn into the entity ID buffer so the cursor can reach it and over the frame so the
// eye can see it.
//
// What the test pins down is what a picture cannot: that the pass reaches Output at all,
// that the quad is tinted with the colour of the light it stands for rather than drawn
// white, that the pixel under the icon picks the light's entity -- which is the whole
// point of drawing an icon twice -- and that the icon covers a patch of the frame and
// not all of it.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/GpuTestContext.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/Gizmos/EntityIdPass.h"
#include "Editor/Gizmos/EntityPicker.h"
#include "Editor/Gizmos/IconPass.h"
#include "Editor/Project/Project.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

using Basalt::Entity;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::TransformComponent;
using Basalt::Editor::EntityPicker;
using Basalt::Editor::IconPass;
using Basalt::Testing::GpuTestContext;
using Basalt::Testing::Image;

namespace
{
	constexpr uint32_t FrameWidth = 200;
	constexpr uint32_t FrameHeight = 120;
	constexpr float FieldOfView = 50.0f;
	constexpr float NearClip = 0.1f;
	constexpr float FarClip = 200.0f;
	// The camera looks straight at the light from six metres back, so the icon covers the
	// middle of the frame and the geometry behind it is plain to see.
	const glm::vec3 CameraEye(0.0f, 0.0f, 6.0f);
	const glm::vec3 CameraTarget(0.0f, 0.0f, 0.0f);
	// The light's colour (section 6.12.4: the icon is tinted with it).
	const glm::vec3 LightColour(1.0f, 0.2f, 0.2f);

	// The engine scheme is mounted at the executable directory (03 section 3.8.3, X79),
	// which is where the shader blobs and the editor's resources live.
	bool MountEngineDirectory(Basalt::VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", executableDirectory, false).IsOk();
	}

	size_t CountChanged(const Image& first, const Image& second)
	{
		size_t count = 0;
		for (size_t pixel = 0; pixel < first.Width * first.Height; ++pixel)
		{
			const uint8_t* a = &first.Pixels[pixel * 4];
			const uint8_t* b = &second.Pixels[pixel * 4];
			count += (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) ? 1u : 0u;
		}
		return count;
	}

	// Whether a pixel is dominated by its red channel, which is how a red icon is told
	// apart from the grey it was drawn over. The margin keeps a pixel that only brightened
	// out of the answer.
	bool RedDominates(const Image& image, size_t pixel, uint32_t margin)
	{
		const uint8_t* found = &image.Pixels[pixel * 4];
		if (found[0] < margin)
		{
			return false;
		}
		return found[1] + margin <= found[0] && found[2] + margin <= found[0];
	}

	glm::ivec2 PixelOf(const glm::mat4& viewProjection, const glm::vec3& world)
	{
		const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / clip.w;
		return { static_cast<glm::ivec2>(glm::vec2{ (ndc.x * 0.5f + 0.5f) * FrameWidth, (0.5f - ndc.y * 0.5f) * FrameHeight }) };
	}
} // namespace

TEST_CASE("Editor: viewport icons")
{
	GpuTestContext gpu;
	REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

	Basalt::VirtualFileSystem fileSystem;
	REQUIRE(MountEngineDirectory(fileSystem));
	const Result<void> initialized = Basalt::Renderer::Initialize(gpu.GetGraphicsDevice(), fileSystem);
	if (initialized.IsError()) FAIL(initialized.GetError().Message);
	REQUIRE(initialized.IsOk());

	Basalt::ThreadPool pool(2);
	const Result<Ref<Basalt::Editor::Project>> project = Basalt::Editor::Project::New(gpu.GetTempDirectory() / "Project", "IconProject");
	if (project.IsError()) FAIL(project.GetError().Message);
	REQUIRE(project.IsOk());

	auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
	const Result<void> assetsReady = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
	if (assetsReady.IsError()) FAIL(assetsReady.GetError().Message);
	REQUIRE(assetsReady.IsOk());
	Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());

	Ref<Scene> scene = Basalt::CreateRef<Scene>("Icons");
	Entity lightEntity = scene->CreateEntity("Light");
	TransformComponent& lightTransform = lightEntity.GetOrAddComponent<TransformComponent>();
	lightTransform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
	Basalt::PointLightComponent& light = lightEntity.AddComponent<Basalt::PointLightComponent>();
	light.Color = LightColour;
	light.Intensity = 10.0f;
	light.Range = 10.0f;
	Basalt::TransformSystem::Update(*scene);

	Basalt::SceneRendererSpecification specification;
	specification.OutputWidth = FrameWidth;
	specification.OutputHeight = FrameHeight;
	specification.DebugName = "IconTest";
	specification.PresentToBackbuffer = false;
	// Section 6.12.1: the icon writes its pick id into the entity ID buffer, so this view
	// renders one.
	specification.EnableEntityIdPass = true;
	Basalt::SceneRenderer renderer(gpu.GetGraphicsDevice(), *assets, specification);
	static_cast<void>(renderer.AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<Basalt::Editor::EntityIdPass>()));
	IconPass& iconId = *static_cast<IconPass*>(
		renderer.AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<IconPass>(IconPass::Target::EntityId, fileSystem)));
	EntityPicker& picker =
		*static_cast<EntityPicker*>(renderer.AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<EntityPicker>()));
	IconPass& iconVisible = *static_cast<IconPass*>(
		renderer.AddPassHook(Basalt::PassHookPoint::AfterTonemap, std::make_unique<IconPass>(IconPass::Target::Frame, fileSystem)));
	// The two instances are separate rows of the pass timers, so each has its own name.
	const bool named = iconId.GetName() != nullptr && iconVisible.GetName() != nullptr;
	CHECK_MESSAGE(named, "both instances have a name for the timers");
	CHECK_MESSAGE(std::string(iconId.GetName()) != std::string(iconVisible.GetName()), "the two instances are told apart in the timings");

	const float aspect = static_cast<float>(FrameWidth) / static_cast<float>(FrameHeight);
	const float fieldOfView = FieldOfView * 0.017453292519943295f;
	const glm::mat4 view = glm::lookAt(CameraEye, CameraTarget, glm::vec3(0.0f, 1.0f, 0.0f));
	const glm::mat4 projection = Basalt::Math::PerspectiveReversedZ(fieldOfView, aspect, NearClip, FarClip);

	Basalt::RenderScene renderScene;
	// BuildRenderScene clears the frame it fills, the camera and the post chain included,
	// and this scene has no camera entity: both are handed back every frame.
	const auto renderFrame = [&]()
	{
		scene->BuildRenderScene(renderScene, assets.get(), FrameWidth, FrameHeight);
		renderScene.Camera.View = view;
		renderScene.Camera.Projection = projection;
		renderScene.Camera.Position = CameraEye;
		renderScene.Camera.AspectRatio = aspect;
		renderScene.Camera.VerticalFov = fieldOfView;
		renderScene.Camera.NearClip = NearClip;
		renderScene.Camera.FarClip = FarClip;
		// An empty scene is its own grey, and the automatic exposure of section 6.10.3
		// settles over the first frames: two frames captured apart would then differ
		// everywhere, which is exactly the difference the test reads the icon from.
		renderScene.PostProcess.Exposure = Basalt::ExposureMode::Manual;
		iconId.Update(*scene, renderScene);
		iconVisible.Update(*scene, renderScene);
		renderer.Render(renderScene);
	};
	const auto capture = [&]()
	{
		return gpu.CaptureFrames(
			2, renderFrame, [&] { return renderer.GetOutput(); }, FrameWidth, FrameHeight, nvrhi::ResourceStates::RenderTarget);
	};

	// The icon of the light, appended to the frame's pick-id table: extraction gives an id
	// only to what it draws, and a light draws nothing. Index 0 is the table's placeholder
	// for "not pickable" (section 6.4.3), so the light lands at 1.
	scene->BuildRenderScene(renderScene, assets.get(), FrameWidth, FrameHeight);
	renderScene.Camera.View = view;
	renderScene.Camera.Projection = projection;
	iconId.Update(*scene, renderScene);
	CHECK_MESSAGE(renderScene.PickIdToEntity.size() == 2u, "the light's icon appended one pick id after the placeholder");
	CHECK_MESSAGE(renderScene.PickIdToEntity.at(1) == lightEntity.GetUUID(), "the pick id the icon appended is the light's own");

	// A frame read back soon after a renderer is built can come back unread -- black, or
	// the white of memory nothing has written -- and two captures taken apart then differ
	// over the whole frame, which has nothing to do with the icon. So each state is
	// captured until two captures of it agree exactly, and a state that never settles is
	// a failure rather than something to compare around.
	const auto captureSettled = [&](bool showIcon)
	{
		iconId.SetVisible(showIcon);
		iconVisible.SetVisible(showIcon);
		Image previous = capture();
		for (int attempt = 0; attempt < 6 && previous.Width != FrameWidth; ++attempt)
		{
			previous = capture();
		}
		for (int attempt = 0; attempt < 6; ++attempt)
		{
			const Image current = capture();
			if (CountChanged(previous, current) == 0u)
			{
				return current;
			}
			previous = current;
		}
		FAIL("two captures of one state never agreed: the frame does not settle");
		return Image{};
	};

	const Image withoutIcon = captureSettled(false);
	REQUIRE_MESSAGE(withoutIcon.Width == FrameWidth, "the frame did not come back at its own width");
	REQUIRE_MESSAGE(withoutIcon.Height == FrameHeight, "the frame did not come back at its own height");

	const Image withIcon = captureSettled(true);
	const size_t changed = CountChanged(withoutIcon, withIcon);
	CHECK_MESSAGE(changed > 0u, "the icon was not drawn at all");
	// A 32-pixel square in a 200x120 frame is 1024 pixels, and the icon is smaller than
	// that once its transparent corners are cut: a quarter of the frame is the most it
	// could cover and still be an icon rather than a full-screen quad.
	CHECK_MESSAGE(changed < FrameWidth * FrameHeight / 4, "the icon covered the whole frame");

	SUBCASE("the icon is tinted with the light's colour")
	{
		// Section 6.12.4's tint. The pixel in the middle of the frame is where the light
		// is, and the icon's own art is white there, so the frame carries the light's red.
		const glm::ivec2 centre = PixelOf(projection * view, glm::vec3(0.0f, 0.0f, 0.0f));
		bool foundRed = false;
		for (int dy = -6; dy <= 6; ++dy)
		{
			for (int dx = -6; dx <= 6; ++dx)
			{
				const int x = centre.x + dx;
				const int y = centre.y + dy;
				if (x < 0 || y < 0 || x >= static_cast<int>(FrameWidth) || y >= static_cast<int>(FrameHeight))
				{
					continue;
				}
				foundRed = RedDominates(withIcon, static_cast<size_t>(y) * FrameWidth + static_cast<size_t>(x), 40);
				if (foundRed)
				{
					break;
				}
			}
			if (foundRed)
			{
				break;
			}
		}
		CHECK_MESSAGE(foundRed, "the icon was not tinted with the light's colour");
	}

	SUBCASE("the icon is pickable")
	{
		// Section 6.12.1: the icon writes its entity's pick id, so a click on it selects
		// the light. The pixel is the middle of the frame, where the light is.
		const glm::ivec2 centre = PixelOf(projection * view, glm::vec3(0.0f, 0.0f, 0.0f));
		const Basalt::UUID picked =
			picker.PickImmediate(renderer, renderScene, static_cast<uint32_t>(centre.x), static_cast<uint32_t>(centre.y));
		CHECK_MESSAGE(picked == lightEntity.GetUUID(), "the pixel under the icon did not pick the light");

		// And a pixel in the corner is still empty space: the icon is a patch, not the
		// frame, and nothing else in the scene draws.
		const Basalt::UUID corner = picker.PickImmediate(renderer, renderScene, 2, 2);
		CHECK_MESSAGE(corner == Basalt::UUID::Invalid(), "a corner pixel picked something");
	}

	Basalt::Renderer::Shutdown();
}
