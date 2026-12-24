// The viewport panel's render, docs/design/10-Editor.md section 10.3.1: the panel
// renders the edit scene through a SceneRenderer of its own with
// `PresentToBackbuffer = false`, with the editor camera of section 10.3.13 rather
// than the scene's own camera entity.
//
// What is asserted here is what the panel contributes. The renderer and the passes
// below it have their own tests; this one checks that a frame reaches them, that the
// target is the size the panel measured, and that moving the camera moves the image
// -- which is the only thing a screenshot of a black window cannot tell you.

#include "Editor/Panels/ViewportPanel.h"

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/GpuTestContext.h"
#include "Common/ImageCompare.h"
#include "Editor/AssetPipeline/EditorAssetManager.h"
#include "Editor/Common/HeadlessEditorFixture.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorLayer.h"
#include "Editor/Panels/StatsOverlay.h"
#include "Editor/Project/Project.h"

#include <doctest.h>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

using Basalt::AssetHandle;
using Basalt::AssetType;
using Basalt::Entity;
using Basalt::MeshComponent;
using Basalt::Ref;
using Basalt::Result;
using Basalt::Scene;
using Basalt::TransformComponent;
using Basalt::Editor::EditorAssetManager;
using Basalt::Editor::EditorContext;
using Basalt::Editor::ViewportPanel;
using Basalt::Testing::CountChangedPixels;
using Basalt::Testing::GpuTestContext;
using Basalt::Testing::Image;

namespace
{
	constexpr uint32_t ImageWidth = 160;
	constexpr uint32_t ImageHeight = 90;

	// The engine scheme is mounted at the executable directory (03 section 3.8.3,
	// X79), which is where the shader blobs of the viewport's renderer live.
	bool MountEngineDirectory(Basalt::VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path executableDirectory = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", executableDirectory, false).IsOk();
	}

	// One editor frame: the transform system first, because section 6.4.4 extracts
	// world matrices that TransformSystem::Update wrote, and the panel after it.
	void RenderOneFrame(ViewportPanel& panel, EditorContext& context)
	{
		if (Scene* scene = context.GetEditScene()) Basalt::TransformSystem::Update(*scene);
		panel.RenderView(context);
	}

	// The mean absolute difference per channel between two same-sized images, in
	// 0-255 units.
	double MeanAbsDifference(const Image& first, const Image& second)
	{
		if (first.Width != second.Width || first.Height != second.Height || first.Pixels.size() != second.Pixels.size()) return 255.0;
		uint64_t total = 0;
		for (size_t index = 0; index < first.Pixels.size(); ++index)
		{
			total += first.Pixels[index] > second.Pixels[index] ? first.Pixels[index] - second.Pixels[index]
																: second.Pixels[index] - first.Pixels[index];
		}
		return first.Pixels.empty() ? 0.0 : static_cast<double>(total) / static_cast<double>(first.Pixels.size());
	}

	// The number of pixels that are not black, which tells a drawn frame from a clear.
	size_t NonBlackPixels(const Image& image)
	{
		size_t count = 0;
		for (uint32_t row = 0; row < image.Height; ++row)
		{
			for (uint32_t column = 0; column < image.Width; ++column)
			{
				const size_t offset = (static_cast<size_t>(row) * image.Width + column) * 4;
				if (image.Pixels[offset + 3] != 0 || image.Pixels[offset] != 0 || image.Pixels[offset + 1] != 0 ||
					image.Pixels[offset + 2] != 0)
					++count;
			}
		}
		return count;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the viewport renders the edit scene with the editor camera")
	{
		GpuTestContext gpu;
		REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));
		const Result<void> initialized = Basalt::Renderer::Initialize(gpu.GetGraphicsDevice(), fileSystem);
		if (initialized.IsError()) FAIL(initialized.GetError().Message);
		REQUIRE(initialized.IsOk());

		Basalt::ThreadPool pool(2);
		EditorContext context(pool, &gpu.GetGraphicsDevice());

		// The viewport needs a project: its asset manager resolves the meshes and
		// materials of the scene, and an editor manager only works once it has been
		// initialised against a project (04-AssetSystem.md section 4.3.1).
		const Result<Basalt::Ref<Basalt::Editor::Project>> project =
			Basalt::Editor::Project::New(gpu.GetTempDirectory() / "Project", "ViewportProject");
		if (project.IsError()) FAIL(project.GetError().Message);
		REQUIRE(project.IsOk());

		auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
		const Result<void> initialised = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
		if (initialised.IsError()) FAIL(initialised.GetError().Message);
		REQUIRE(initialised.IsOk());
		// The built-ins carry a cube and a lit material, which is all the frame needs;
		// registering them uploads them to the device.
		Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());
		context.SetActiveProject(project.GetValue(), std::move(assets));

		Ref<Scene> scene = Basalt::CreateRef<Scene>("Viewport");
		Entity cubeEntity = scene->CreateEntity("Cube");
		auto& transform = cubeEntity.GetOrAddComponent<TransformComponent>();
		transform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		scene->NotifyTransformChanged(cubeEntity);
		// A sun, so the cube is lit rather than ambient: the frame then has an edge and
		// a shaded face to tell apart.
		Entity sun = scene->CreateEntity("Sun");
		sun.GetOrAddComponent<TransformComponent>();
		sun.AddComponent<Basalt::DirectionalLightComponent>();
		scene->NotifyTransformChanged(sun);

		MeshComponent& meshComponent = cubeEntity.AddComponent<MeshComponent>();
		meshComponent.Mesh = AssetHandle(Basalt::BuiltinAssets::MeshCube);
		meshComponent.Materials = { AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit) };
		context.SetEditScene(scene);

		ViewportPanel panel;

		SUBCASE("with no scene open the viewport has no image")
		{
			context.SetEditScene(nullptr);
			panel.SetImageSize(ImageWidth, ImageHeight);
			panel.RenderView(context);
			// The panel still owns its renderer -- it was built when the first frame
			// asked for one -- but it has nothing to draw into it.
			CHECK(panel.GetImage() == nullptr);
		}

		SUBCASE("the image is the size the panel measured")
		{
			panel.SetImageSize(ImageWidth, ImageHeight);
			const Image image = gpu.CaptureFrames(
				3, [&] { RenderOneFrame(panel, context); }, [&] { return panel.GetImage(); }, ImageWidth, ImageHeight,
				nvrhi::ResourceStates::RenderTarget);

			CHECK(image.Width == ImageWidth);
			CHECK(image.Height == ImageHeight);
			// A frame that only cleared would be uniform: the sky and the cube are not.
			CHECK_MESSAGE(NonBlackPixels(image) > image.Width * image.Height / 4, "the viewport drew almost nothing");
			REQUIRE(panel.GetSceneRenderer() != nullptr);
		}

		SUBCASE("moving the editor camera moves the image")
		{
			panel.SetImageSize(ImageWidth, ImageHeight);
			context.GetCamera().SetPose(glm::vec3(0.0f, 1.0f, 6.0f), -10.0f, 0.0f, 6.0f);
			const Image first = gpu.CaptureFrames(
				3, [&] { RenderOneFrame(panel, context); }, [&] { return panel.GetImage(); }, ImageWidth, ImageHeight,
				nvrhi::ResourceStates::RenderTarget);

			// The same direction from four times as far back: a cube seen from further
			// away is smaller, which is what the frame has to show.
			context.GetCamera().SetPose(glm::vec3(0.0f, 1.0f, 26.0f), -10.0f, 0.0f, 26.0f);
			const Image second = gpu.CaptureFrames(
				3, [&] { RenderOneFrame(panel, context); }, [&] { return panel.GetImage(); }, ImageWidth, ImageHeight,
				nvrhi::ResourceStates::RenderTarget);

			CHECK(MeanAbsDifference(first, second) > 0.5);
		}

		SUBCASE("a capture renders at the size asked for and leaves the panel alone")
		{
			panel.SetImageSize(ImageWidth, ImageHeight);
			RenderOneFrame(panel, context);

			// Section 11.4.12's whole point: a picture of exactly these pixels, which is
			// not the size the panel happens to be.
			Basalt::Editor::ViewportCaptureSpecification capture;
			capture.Width = 320;
			capture.Height = 200;
			capture.Camera = Basalt::Editor::CaptureCamera::Editor;
			const std::optional<std::vector<uint8_t>> pixels = panel.Capture(context, capture);
			REQUIRE_MESSAGE(pixels.has_value(), "the capture came back empty");
			CHECK(pixels->size() == static_cast<size_t>(320) * 200 * 4);

			// Not a clear: the scene has a cube, a sun and a sky.
			size_t nonBlack = 0;
			for (size_t offset = 0; offset < pixels->size(); offset += 4)
			{
				if ((*pixels)[offset] != 0 || (*pixels)[offset + 1] != 0 || (*pixels)[offset + 2] != 0) ++nonBlack;
			}
			CHECK_MESSAGE(nonBlack > pixels->size() / 16, "the capture drew almost nothing");

			// The panel shows the operator its own frame next, at its own size.
			REQUIRE(panel.GetSceneRenderer() != nullptr);
			CHECK(panel.GetSceneRenderer()->GetOutputWidth() == ImageWidth);
			CHECK(panel.GetSceneRenderer()->GetOutputHeight() == ImageHeight);
		}

		SUBCASE("a capture carries the game's UI, which the scripts submitted this frame")
		{
			panel.SetImageSize(ImageWidth, ImageHeight);
			RenderOneFrame(panel, context);
			REQUIRE_MESSAGE(panel.GetSceneRenderer() != nullptr, "the panel has a renderer");

			Basalt::Editor::ViewportCaptureSpecification capture;
			capture.Width = ImageWidth;
			capture.Height = ImageHeight;
			capture.Camera = Basalt::Editor::CaptureCamera::Editor;

			const auto countGreen = [&captured = capture, &panel, &context](void)
			{
				const std::optional<std::vector<uint8_t>> pixels = panel.Capture(context, captured);
				REQUIRE_MESSAGE(pixels.has_value(), "the capture came back empty");
				size_t green = 0;
				for (size_t offset = 0; offset < pixels->size(); offset += 4)
				{
					const uint8_t red = (*pixels)[offset];
					const uint8_t greenness = (*pixels)[offset + 1];
					const uint8_t blue = (*pixels)[offset + 2];
					if (greenness > 60 && greenness > red * 2 && greenness > blue * 2) ++green;
				}
				return green;
			};

			// Section 11.4.12's capture is a full frame, and section 6.13.3's pass 13 is
			// part of a frame: a game's HUD is in the picture. Nothing is drawn yet, so
			// there is nothing green to find.
			CHECK_MESSAGE(countGreen() == 0, "the frame has no UI yet");

			// What a script's UI.DrawRect puts into the overlay renderer during the frame
			// that just ran. HDR green, so it survives the tonemapper the way the overlay
			// tests' colour does.
			panel.GetSceneRenderer()->GetOverlay().DrawRect(
				glm::vec2{ 0.0f, 0.0f }, glm::vec2{ 96.0f, 48.0f }, glm::vec4(0.2f, 4.0f, 0.2f, 1.0f));

			const size_t withUi = countGreen();
			CHECK_MESSAGE(withUi > 100, std::format("the capture dropped the frame's UI; {} green pixels", withUi));
		}

		SUBCASE("a capture can be taken from a named camera")
		{
			panel.SetImageSize(ImageWidth, ImageHeight);
			RenderOneFrame(panel, context);

			// The scene's own camera, marked primary, standing where the operator's
			// camera is not: the two frames differ, which is all a named camera means.
			Entity cameraEntity = scene->CreateEntity("CaptureCamera");
			auto& view = cameraEntity.AddComponent<Basalt::CameraComponent>();
			view.Primary = true;
			view.FieldOfView = 30.0f;
			auto& cameraTransform = cameraEntity.GetOrAddComponent<TransformComponent>();
			cameraTransform.Translation = glm::vec3(0.0f, 6.0f, 12.0f);
			scene->NotifyTransformChanged(cameraEntity);
			Basalt::TransformSystem::Update(*scene);

			Basalt::Editor::ViewportCaptureSpecification fromScene;
			fromScene.Width = 160;
			fromScene.Height = 100;
			fromScene.Camera = Basalt::Editor::CaptureCamera::Entity;
			fromScene.CameraEntity = cameraEntity;
			const std::optional<std::vector<uint8_t>> named = panel.Capture(context, fromScene);
			REQUIRE(named.has_value());
			CHECK(named->size() == static_cast<size_t>(160) * 100 * 4);

			// The editor camera is somewhere else entirely, so the two frames differ:
			// that is what "from a named camera" means, and a capture that ignored the
			// name would produce this one twice.
			Basalt::Editor::ViewportCaptureSpecification fromEditor = fromScene;
			fromEditor.Camera = Basalt::Editor::CaptureCamera::Editor;
			const std::optional<std::vector<uint8_t>> other = panel.Capture(context, fromEditor);
			CHECK(other.has_value());
			CHECK_MESSAGE(other->size() == named->size(), "the same size, because the size is asked for");
			CHECK_MESSAGE(*other != *named, "the editor camera and the named camera agree on nothing");

			// An entity with no camera keeps the scene's camera, which the scene refuses
			// to replace, so the capture is still a frame.
			Entity plain = scene->CreateEntity("NotACamera");
			fromScene.CameraEntity = plain;
			CHECK(panel.Capture(context, fromScene).has_value());
		}

		if (Basalt::Editor::EditorAssetManager* openAssets = context.GetAssetManager()) openAssets->Shutdown();
		Basalt::Renderer::Shutdown();
	}
}

TEST_SUITE_BEGIN("Editor");
// The layer's half of section 6.13.3: the editor's frame loop has to begin the
// overlay frame before the frame's scripts run, exactly as the runtime's GameLayer
// does. Asserted on a whole headless editor, because the bug it guards is that no
// part of the editor begins the frame -- the panel's own render cannot be blamed for
// that, and a capture test that begins the frame by hand cannot see it either.
TEST_CASE_FIXTURE(Basalt::Testing::HeadlessEditorFixture, "Editor: the frame loop begins the overlay a game's UI draws into")
{
	Start({});
	Tick(2);

	Basalt::Editor::EditorLayer& layer = GetEditorLayer();
	ViewportPanel* panel = layer.GetViewportPanel();
	REQUIRE_MESSAGE(panel != nullptr, "the editor owns a viewport panel");

	// Headless has no ImGui layer, so nothing else would ever ask the panel for a frame
	// (10-Editor.md section 10.1); the overlay is only begun because the layer begins it.
	Basalt::SceneRenderer* renderer = panel->GetSceneRenderer();
	REQUIRE_MESSAGE(renderer != nullptr, "the editor's frames give the viewport a renderer");

	const glm::vec2 logical = renderer->GetOverlay().GetLogicalSize();
	CHECK_MESSAGE(logical.x > 0.0f, "the overlay never began, so a script's UI has nowhere to draw");
	CHECK_MESSAGE(logical.y > 0.0f, "and UI.GetScreenSize would answer 0x0");
}
TEST_SUITE_END;

TEST_SUITE_BEGIN("Editor");
// Section 10.3.1's play-mode gate: the grid, the icons, the outline, section 6.12.4's
// wireframes, the gizmo and the stats overlay are the editor's, and the exported game
// draws none of them. A running session therefore hides all of it, and the toggle in the
// viewport's toolbar -- section 10.7.1's `ShowEditorOverlaysInPlay` -- puts it back.
// Asserted on pixels, because the gate is the panel applying a setting to passes it does
// not own, and because "the game looks like the game" is a statement about the image.
TEST_CASE("Editor: a running session hides the editor's visualisation from the viewport")
{
	GpuTestContext gpu;
	REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

	Basalt::VirtualFileSystem fileSystem;
	REQUIRE(MountEngineDirectory(fileSystem));
	const Result<void> initialized = Basalt::Renderer::Initialize(gpu.GetGraphicsDevice(), fileSystem);
	if (initialized.IsError()) FAIL(initialized.GetError().Message);
	REQUIRE(initialized.IsOk());

	Basalt::ThreadPool pool(2);
	EditorContext context(pool, &gpu.GetGraphicsDevice());

	const Result<Basalt::Ref<Basalt::Editor::Project>> project =
		Basalt::Editor::Project::New(gpu.GetTempDirectory() / "PlayProject", "PlayOverlayProject");
	if (project.IsError()) FAIL(project.GetError().Message);
	REQUIRE(project.IsOk());

	auto assets = std::make_unique<Basalt::Editor::EditorAssetManager>();
	const Result<void> initialised = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
	if (initialised.IsError()) FAIL(initialised.GetError().Message);
	REQUIRE(initialised.IsOk());
	Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());
	context.SetActiveProject(project.GetValue(), std::move(assets));

	// A floor and a sun: the grid is drawn on the plane the camera looks down at, and a
	// lit cube gives the frame something the grid crosses.
	const auto buildScene = [](const char* name)
	{
		Ref<Scene> scene = Basalt::CreateRef<Scene>(name);
		Entity floor = scene->CreateEntity("Floor");
		auto& transform = floor.GetOrAddComponent<TransformComponent>();
		transform.Translation = glm::vec3(0.0f, 0.0f, 0.0f);
		scene->NotifyTransformChanged(floor);
		MeshComponent& mesh = floor.AddComponent<MeshComponent>();
		mesh.Mesh = AssetHandle(Basalt::BuiltinAssets::MeshCube);
		mesh.Materials = { AssetHandle(Basalt::BuiltinAssets::MaterialDefaultLit) };
		Entity sun = scene->CreateEntity("Sun");
		sun.GetOrAddComponent<TransformComponent>();
		sun.AddComponent<Basalt::DirectionalLightComponent>();
		scene->NotifyTransformChanged(sun);
		return scene;
	};

	Ref<Scene> editScene = buildScene("PlayOverlay");
	context.SetEditScene(editScene);

	// What the viewport renders while playing is the session's scene, not the edit one
	// (section 10.1.2's GetActiveScene), so the session below is what makes the frames
	// below comparable rather than one of them rendering nothing.
	auto session = std::make_unique<Basalt::RuntimeSession>();
	const Result<void> started = session->Start(Basalt::Scene::Copy(editScene));
	if (started.IsError()) FAIL(started.GetError().Message);
	REQUIRE(started.IsOk());
	context.SetPlaySession(std::move(session));

	ViewportPanel panel;
	panel.SetImageSize(ImageWidth, ImageHeight);
	context.GetCamera().SetPose(glm::vec3(0.0f, 2.0f, 7.0f), -12.0f, 0.0f, 2.0f);
	// A session with Simulate on renders with the editor camera (section 10.3.1), so the
	// frames compared here differ in the overlay alone and not in the camera.
	Basalt::Editor::PlaySessionOptions simulate;
	simulate.Simulate = true;
	context.SetPlayOptions(simulate);

	// Captured until two captures of one state agree exactly: a frame read back soon
	// after the panel built its renderer comes back unread, and the automatic exposure of
	// section 6.10.3 settles over the first frames, so one capture would differ over the
	// whole image -- which is the difference this test reads the grid from.
	const auto capture = [&]()
	{
		return gpu.CaptureSettledFrames([&] { RenderOneFrame(panel, context); }, [&] { return panel.GetImage(); }, ImageWidth, ImageHeight,
			8, nvrhi::ResourceStates::RenderTarget);
	};

	// A frame thrown away first: the renderer's automatic exposure of section 6.10.3
	// settles over the first frames of a state, and a state captured while it is still
	// moving differs from the next one over the whole image.
	static_cast<void>(capture());

	context.SetPlayState(Basalt::Editor::PlayState::Edit);
	const Image edit = capture();
	CHECK_MESSAGE(NonBlackPixels(edit) > ImageWidth * ImageHeight / 4, "the edit frame drew a scene");

	// Section 10.7.1's default: a session shows the game and nothing of the editor.
	context.SetPlayState(Basalt::Editor::PlayState::Playing);
	CHECK_FALSE_MESSAGE(context.GetSettings().ShowEditorOverlaysInPlay, "the setting defaults to off");
	const Image game = capture();
	CHECK_MESSAGE(NonBlackPixels(game) > ImageWidth * ImageHeight / 4, "the session renders the scene too");

	const size_t hidden = CountChangedPixels(edit, game);
	CHECK_MESSAGE(hidden > 0u, "the grid and the icons were still drawn over the running game");

	// The toolbar's toggle puts them back, and with it on a session shows exactly what
	// Edit shows -- which is also what makes the frame above a difference and not a black
	// image either time.
	context.GetSettings().ShowEditorOverlaysInPlay = true;
	const Image overlays = capture();
	CHECK_MESSAGE(CountChangedPixels(game, overlays) > 0u, "the toggle did not bring the editor's visualisation back");
	CHECK_MESSAGE(CountChangedPixels(edit, overlays) == 0u, "with the toggle on a session shows exactly what Edit shows");

	if (Basalt::Editor::EditorAssetManager* openAssets = context.GetAssetManager()) openAssets->Shutdown();
	Basalt::Renderer::Shutdown();
}

TEST_CASE("Editor: the viewport's stats overlay names the frame it measured")
{
	Basalt::RendererStats stats;
	stats.DrawCalls = 42;
	stats.Triangles = 128340;
	stats.GpuFrameMs = 3.5f;

	const std::string text = Basalt::Editor::StatsOverlay::BuildText(stats, 4.25f);
	CHECK_MESSAGE(text.find("CPU 4.25 ms") != std::string::npos, "the frame's CPU time is on it");
	CHECK_MESSAGE(text.find("GPU 3.50 ms") != std::string::npos, "and the GPU time the renderer read back");
	CHECK_MESSAGE(text.find("Draw calls 42") != std::string::npos, "and the draw calls");
	CHECK_MESSAGE(text.find("Triangles 128340") != std::string::npos, "and the triangles");
	// Three lines, drawn over the image: a fourth would push the overlay past a short
	// viewport, and the numbers of section 10.3.8's panel belong there and not here.
	CHECK_MESSAGE(std::count(text.begin(), text.end(), '\n') == 2, "the overlay is three lines");

	// A renderer that has not drawn a frame yet reports zeros, and a negative time is a
	// caller's bug; both have to print something rather than "-nan ms" over the scene.
	const std::string zeros = Basalt::Editor::StatsOverlay::BuildText(Basalt::RendererStats{}, -1.0f);
	CHECK_MESSAGE(zeros.find("CPU 0.00 ms   GPU 0.00 ms") != std::string::npos, "a negative time prints as zero");
	CHECK_MESSAGE(zeros.find("Draw calls 0") != std::string::npos, "and a frame that has not run says so");
}
TEST_SUITE_END;

namespace
{
	// Section 20.8.3's test asset manager. The editor's manager keeps its registry
	// protected (04-AssetSystem.md 4.3.1), and two materials that emit a known grey are
	// the only way to build a frame whose luminance is a number the test chose: the
	// built-in lit material's brightness depends on the lights of whatever scene it is
	// dropped into, and an auto exposure test cannot have that depend on the fixture.
	class ExposureTestAssetManager final : public Basalt::Editor::EditorAssetManager
	{
	public:
		template<typename T>
		Basalt::AssetHandle Register(
			const Basalt::Ref<T>& asset, Basalt::AssetType type, const std::string& path, Basalt::AssetHandle handle)
		{
			Basalt::AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterAsset(asset, metadata);
			return handle;
		}
	};

	// One emissive plane: a stretched built-in cube, black albedo, and a material that
	// emits `emissive` and reflects nothing. 6.10.3's histogram is fed by geometry and
	// not by the clear colour -- the clear is divided by the exposure, so a frame made
	// of nothing but the background has no fixed point -- so a known luminance has to
	// come from a surface.
	void AddEmissivePlane(Basalt::Scene& scene, const char* name, const glm::vec3& translation, float rotationDegrees, float emissive,
		Basalt::AssetHandle material)
	{
		Basalt::Entity plane = scene.CreateEntity(name);
		Basalt::TransformComponent& transform = plane.GetOrAddComponent<Basalt::TransformComponent>();
		transform.Translation = translation;
		transform.Scale = glm::vec3(40.0f, 40.0f, 0.2f);
		transform.Rotation = glm::angleAxis(glm::radians(rotationDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
		scene.NotifyTransformChanged(plane);

		Basalt::MeshComponent& mesh = plane.AddComponent<Basalt::MeshComponent>();
		mesh.Mesh = Basalt::AssetHandle(Basalt::BuiltinAssets::MeshCube);
		mesh.Materials = { material };
	}

	Basalt::AssetHandle RegisterEmissiveMaterial(Basalt::Editor::EditorAssetManager& assets, Basalt::AssetHandle handle, float emissive)
	{
		Basalt::Ref<Basalt::Material> material = Basalt::CreateRef<Basalt::Material>();
		Basalt::MaterialParameters parameters;
		parameters.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		parameters.Metallic = 0.0f;
		parameters.Roughness = 1.0f;
		parameters.Emissive = glm::vec3(emissive);
		material->SetParameters(parameters);
		return static_cast<ExposureTestAssetManager&>(assets).Register(
			material, Basalt::AssetType::Material, std::format("Materials/Exposure{}", static_cast<int>(emissive * 100.0f)), handle);
	}

	// The exposure the panel's renderer last read back, i.e. ExposureBuffer[0] two
	// frames ago (06-Renderer.md 6.15).
	float ExposureOf(const ViewportPanel& panel)
	{
		const Basalt::SceneRenderer* renderer = panel.GetSceneRenderer();
		return renderer == nullptr ? -1.0f : renderer->GetStats().Exposure;
	}
} // namespace

// The suite is what gives the case its CTest label: a case declared at the top
// level belongs to no suite, and `ctest -L Editor` therefore never ran it
// (Docs/design/13-Testing.md section 13.3).
TEST_SUITE("Editor")
{
	TEST_CASE("UI: exposure locked holds")
	{
		// 20-EditorUX.md 20.8.3. The renderer's auto exposure re-meters every time the
		// camera moves, which in the edit view means the brightness changes while someone is
		// trying to judge a light by it. Locked meters once and holds; this is the case that
		// says so, and its other half -- that Auto really does move -- is what makes "held"
		// mean something rather than "this test's exposure never worked".
		GpuTestContext gpu;
		REQUIRE_MESSAGE(gpu.GetDevice() != nullptr, "no GPU");

		Basalt::VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));
		const Result<void> initialized = Basalt::Renderer::Initialize(gpu.GetGraphicsDevice(), fileSystem);
		if (initialized.IsError()) FAIL(initialized.GetError().Message);
		REQUIRE(initialized.IsOk());

		Basalt::ThreadPool pool(2);
		EditorContext context(pool, &gpu.GetGraphicsDevice());

		const Result<Basalt::Ref<Basalt::Editor::Project>> project =
			Basalt::Editor::Project::New(gpu.GetTempDirectory() / "ExposureProject", "ExposureProject");
		if (project.IsError()) FAIL(project.GetError().Message);
		REQUIRE(project.IsOk());

		auto assets = std::make_unique<ExposureTestAssetManager>();
		const Result<void> initialised = assets->Initialize(*project.GetValue(), pool, &gpu.GetGraphicsDevice());
		if (initialised.IsError()) FAIL(initialised.GetError().Message);
		REQUIRE(initialised.IsOk());
		Basalt::BuiltinAssets::Register(*assets, &gpu.GetGraphicsDevice());
		const Basalt::AssetHandle bright = RegisterEmissiveMaterial(*assets, Basalt::AssetHandle(900), 1.0f);
		const Basalt::AssetHandle dim = RegisterEmissiveMaterial(*assets, Basalt::AssetHandle(901), 0.02f);
		context.SetActiveProject(project.GetValue(), std::move(assets));

		// Two planes on opposite sides of the origin, both facing it: the camera turns from
		// one to the other and the frame's luminance goes from 1.0 to 0.02, which is the
		// 5.6 stops 6.10.3's key value turns into a 49x exposure difference.
		Ref<Scene> scene = Basalt::CreateRef<Scene>("Exposure");
		AddEmissivePlane(*scene, "Bright", glm::vec3(0.0f, 0.0f, -6.0f), 0.0f, 1.0f, bright);
		AddEmissivePlane(*scene, "Dim", glm::vec3(0.0f, 0.0f, 6.0f), 180.0f, 0.02f, dim);
		// 20 per second, the top of 6.4.3's range: at the default 1.5 the adaptation needs
		// about seventy frames to cover five stops and the case below would be a timing
		// test rather than an exposure test.
		Basalt::PostProcessComponent& postProcess = scene->CreateEntity("Post").AddComponent<Basalt::PostProcessComponent>();
		postProcess.AdaptationSpeed = 20.0f;
		context.SetEditScene(scene);

		ViewportPanel panel;
		panel.SetImageSize(ImageWidth, ImageHeight);

		// The scene's clock is what publishes RenderScene::DeltaTime (5.1.2), and an edit
		// scene whose clock never moved holds its exposure wherever it started.
		const auto renderFrames = [&](int count)
		{
			gpu.CaptureFrames(
				count,
				[&]
				{
					scene->OnUpdateEditor(Basalt::Timestep(1.0f / 60.0f));
					panel.RenderView(context);
				},
				[&] { return panel.GetImage(); }, ImageWidth, ImageHeight, nvrhi::ResourceStates::RenderTarget);
		};

		SUBCASE("Auto re-meters when the camera turns to a darker scene")
		{
			context.GetCamera().SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f);
			renderFrames(60);
			const float onBright = ExposureOf(panel);

			context.GetCamera().SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 180.0f, 1.0f);
			renderFrames(60);
			const float onDim = ExposureOf(panel);

			CHECK_MESSAGE(std::abs(onBright - 0.183f) < 0.05f,
				"the exposure over a 1.0 frame settled at " << onBright << ", not the 0.183 the key value asks for");
			CHECK_MESSAGE(onDim > onBright * 4.0f, "turning to a 0.02 frame moved the exposure from " << onBright << " to " << onDim);
		}

		SUBCASE("Locked holds it while the camera turns")
		{
			context.GetCamera().SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f);
			renderFrames(60);
			context.GetSettings().Viewport.Exposure = Basalt::ViewExposureMode::Locked;
			// Three frames is how long the panel waits before it meters: the read-back it
			// latches is two frames behind (6.15), and the frames before that are the ones
			// the view is still adapting under.
			renderFrames(6);
			const float held = ExposureOf(panel);
			REQUIRE_MESSAGE(held > 0.0f, "a locked view metered nothing");

			context.GetCamera().SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 180.0f, 1.0f);
			renderFrames(60);
			const float afterTheTurn = ExposureOf(panel);

			CHECK_MESSAGE(std::abs(afterTheTurn - held) < 0.001f,
				"the locked exposure moved from " << held << " to " << afterTheTurn << " when the camera turned");

			// Held is not frozen: the camera still turns, and a lock that stopped the frames
			// would pass this case by drawing nothing at all.
			context.GetCamera().SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f);
			renderFrames(60);
			CHECK_MESSAGE(std::abs(ExposureOf(panel) - held) < 0.001f, "and it holds on the way back");
		}

		SUBCASE("The EV offset shifts the lock by the stops it says")
		{
			context.GetCamera().SetPose(glm::vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f);
			renderFrames(60);
			context.GetSettings().Viewport.Exposure = Basalt::ViewExposureMode::Locked;
			renderFrames(6);
			const float held = ExposureOf(panel);
			REQUIRE_MESSAGE(held > 0.0f, "a locked view metered nothing");

			// One stop up is twice the multiplier, and the renderer answers with the number
			// it drew under rather than with the setting, so this is the offset and the
			// renderer's Manual mode together and not the slider alone.
			context.GetSettings().Viewport.ExposureEvOffset = 1.0f;
			renderFrames(6);
			const float up = ExposureOf(panel);
			CHECK_MESSAGE(std::abs(up - held * 2.0f) < held * 0.02f, "one stop up moved the exposure from " << held << " to " << up);

			context.GetSettings().Viewport.ExposureEvOffset = -1.0f;
			renderFrames(6);
			const float down = ExposureOf(panel);
			CHECK_MESSAGE(std::abs(down - held * 0.5f) < held * 0.02f, "one stop down moved it to " << down);
		}

		gpu.GetGraphicsDevice().WaitIdle();
		Basalt::Renderer::Shutdown();
	}
}
