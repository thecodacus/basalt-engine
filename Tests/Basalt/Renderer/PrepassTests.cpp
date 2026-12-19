// Prepass tests (06-Renderer.md section 6.6.3, 13-Testing.md section 13.6.2).
//
// The depth/normal prepass writes Depth (D32) and Normals (RG16_SNORM, holding
// the octahedral-encoded view-space normal of section 6.6.3) at the internal
// resolution. Two things are checked here.
//
// The first is the ordinary one: the frame resources have the sizes and formats
// section 6.6.1 names, and a frame drawn into them runs.
//
// The second is that the pass is *validation clean*, which is what "Renderer:
// every pass runs validation clean" is about. NVRHI's validation layer checks
// descriptor-set contents, layout agreement and barriers; those messages reach
// the engine log and nowhere else, so the test reads the log ring buffer after
// the frames and fails on anything the renderer logged as an error.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/EngineTestArgs.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
	using namespace Basalt;

	// Two handles the test registers itself; 1 and 2 are free (0 is invalid).
	constexpr AssetHandle MeshHandle(1);
	constexpr AssetHandle MaterialHandle(2);

	// AssetManagerBase::RegisterAsset is protected, because a real manager fills
	// its cache by loading. A test that wants assets in the cache without a pak
	// goes through this (the same trick RenderSceneTests uses).
	class TestAssetManager final : public RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		template<typename T>
		AssetHandle Register(const Ref<T>& asset, AssetType type, const std::string& path, AssetHandle handle)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterAsset(asset, metadata);
			return handle;
		}
	};

	using Basalt::Testing::GpuTestContext;

	// The blobs were staged next to the executable by bs_copy_runtime_files
	// (section 13.2.2), so the engine mount is the executable's directory.
	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	// Every record logged at Warn or above while `body` runs, tagged or not.
	// A validation error is logged, not thrown, so a test that only checks for a
	// crash would pass on a frame that drew nothing.
	std::vector<std::string> CaptureLog(LogLevel atLeast, const std::function<void()>& body)
	{
		Log::ClearRingBuffer();
		const uint64_t before = Log::GetLatestSequence();
		body();
		Log::Flush();

		std::vector<std::string> messages;
		uint64_t after = before;
		for (uint32_t guard = 0; guard < 32; ++guard)
		{
			const LogQueryResult result = Log::Query(after, atLeast, 256);
			for (const LogRecord& record : result.Records)
			{
				messages.push_back(std::format("[{}] {}", record.Tag, record.Message));
			}
			if (result.Records.empty() || result.NextSequence == 0)
			{
				break;
			}
			after = result.NextSequence;
		}
		return messages;
	}
} // namespace

TEST_SUITE("Renderer")
{
	TEST_CASE("Renderer: prepass frame resources have the documented formats")
	{
		// Section 6.6.1: Depth is D32 and Normals is RG16_SNORM, both at the
		// internal resolution, which is what the output resolution times
		// RenderScale gives (section 6.6.1). Section 6.14.2: changing the output
		// size does not change the internal one.
		SUBCASE("sizes and formats")
		{
			GpuTestContext context;
			REQUIRE(context.GetDevice() != nullptr);

			FrameResources resources;
			FrameResourcesSpecification specification;
			specification.DebugName = "PrepassResources";
			specification.InternalWidth = 128;
			specification.InternalHeight = 64;
			specification.OutputWidth = 256;
			specification.OutputHeight = 128;
			REQUIRE(resources.Create(context.GetGraphicsDevice(), specification).IsOk());

			CHECK(resources.IsValid());
			CHECK(resources.GetInternalWidth() == 128);
			CHECK(resources.GetInternalHeight() == 64);
			CHECK(resources.GetOutputWidth() == 256);
			CHECK(resources.GetOutputHeight() == 128);
			REQUIRE(resources.GetDepth() != nullptr);
			REQUIRE(resources.GetNormals() != nullptr);
			CHECK(resources.GetDepth()->getDesc().width == 128);
			CHECK(resources.GetDepth()->getDesc().height == 64);
			CHECK(resources.GetDepth()->getDesc().format == nvrhi::Format::D32);
			CHECK(resources.GetNormals()->getDesc().width == 128);
			CHECK(resources.GetNormals()->getDesc().format == nvrhi::Format::RG16_SNORM);
		}
	}

	TEST_CASE("Renderer: every pass runs validation clean")
	{
		// 13-Testing.md section 13.6.2: a render scene with every feature on,
		// five frames, and no validation error logged.
		//
		// NOTE (M5.4-M5.7): the frame grows from here -- light culling, opaque
		// lighting, transparency and the output passes -- and this case grows with
		// it. What it asserts today is that every pass that does run is clean,
		// which is the whole of the gate for the passes that exist.
		//
		// M8.6 added it the debug views of 06 section 6.17, which are the part of the
		// frame most likely to break a pipeline: the overdraw view draws the opaque
		// pass with the depth test off and additive blending, and the wireframe view
		// draws it again with a wireframe fill mode. Both are new states of an
		// existing shader, which is exactly what a validation layer catches.
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		CHECK(initialized.IsOk());
		if (initialized.IsError())
		{
			// Section 6.16: a missing core blob is fatal, so a frame cannot be
			// drawn at all. The failure is the finding, not a reason to skip.
			Renderer::Shutdown();
			FAIL_CHECK("Renderer::Initialize failed; the core shaders are not staged");
		}

		// A real asset manager, because the mesh has to be uploaded to the device
		// and section 6.4.4 resolves the entity's handles through one.
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());
		const BuiltinMeshData ground = BuiltinMeshes::BuildQuad();
		const Ref<Mesh> mesh = CreateRef<Mesh>();
		mesh->SetData(ground.Positions, ground.Attributes, ground.Indices, ground.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *mesh).IsOk());

		const Ref<Material> material = CreateRef<Material>();
		MaterialParameters parameters;
		parameters.Alpha = AlphaMode::Opaque;
		material->SetParameters(parameters);

		assets.Register(mesh, AssetType::Mesh, "Meshes/Ground", MeshHandle);
		assets.Register(material, AssetType::Material, "Materials/Ground", MaterialHandle);

		Scene scene;
		Entity entity = scene.CreateEntity("Quad");
		entity.GetOrAddComponent<TransformComponent>().Translation = { 0.0f, 0.0f, 0.0f };
		scene.NotifyTransformChanged(entity);
		MeshComponent& meshComponent = entity.AddComponent<MeshComponent>();
		meshComponent.Mesh = MeshHandle;
		meshComponent.Materials = { MaterialHandle };

		// Section 6.4.4 takes the camera from the scene, so the render camera
		// below is only a fallback for a scene without one.
		Entity camera = scene.CreateEntity("Camera");
		camera.AddComponent<CameraComponent>();
		camera.GetOrAddComponent<TransformComponent>().Translation = { 0.0f, 0.0f, 4.0f };
		scene.NotifyTransformChanged(camera);

		SceneRendererSpecification specification;
		specification.DebugName = "PrepassTest";
		specification.OutputWidth = 64;
		specification.OutputHeight = 64;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		const auto drawOneFrame = [&](DebugViewMode view)
		{
			RenderScene renderScene;
			renderScene.DebugView = view;
			// The ambient-occlusion view reads what pass 4 wrote, and the shadow-cascade
			// view reads the cascade index, so both are only exercised with the pass on.
			renderScene.PostProcess.AmbientOcclusion = true;
			renderScene.Camera.View = glm::lookAtLH(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			renderScene.Camera.Projection = glm::perspectiveLH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
			renderScene.Camera.Position = { 0.0f, 0.0f, 4.0f };
			renderScene.Camera.VerticalFov = glm::radians(60.0f);
			renderScene.Camera.AspectRatio = 1.0f;
			renderScene.Camera.NearClip = 0.1f;
			renderScene.Camera.FarClip = 100.0f;

			// The whole frame protocol of 06 section 6.2.7, not just the draw: the
			// fence slot is only reset by BeginFrame, and the frame index only
			// advances in Present, so a test that skips either one exercises a
			// protocol the engine never runs.
			REQUIRE(context.GetGraphicsDevice().BeginFrame());
			Basalt::TransformSystem::Update(scene);
			scene.BuildRenderScene(renderScene, &assets, 64, 64);
			sceneRenderer.Render(renderScene);
			context.GetGraphicsDevice().EndFrame();
			context.GetGraphicsDevice().Present();
		};

		// 13-Testing.md section 13.6.2: five frames per debug view, the first of
		// which warms every lazy path (pipeline creation, the prepass framebuffer,
		// the binding sets) and the rest exercise the steady state, which is where a
		// stale resource state or a reused descriptor would show up. Every view runs,
		// because a view that never drew would pass this gate by never happening.
		const DebugViewMode views[] = { DebugViewMode::Lit, DebugViewMode::Normals, DebugViewMode::AmbientOcclusion,
			DebugViewMode::ShadowCascades, DebugViewMode::Overdraw, DebugViewMode::Wireframe };
		const std::vector<std::string> messages = CaptureLog(LogLevel::Warn,
			[&]()
			{
				for (const DebugViewMode view : views)
				{
					for (int frame = 0; frame < 5; ++frame)
					{
						drawOneFrame(view);
					}
				}
			});
		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();

		for (const std::string& message : messages)
		{
			// NVRHI's validation layer prefixes with "VALIDATION" and Vulkan
			// validation ids look like "[VUID-..."; either one is a bug.
			CAPTURE(message);
			CHECK(message.find("VALIDATION") == std::string::npos);
			CHECK(message.find("VUID") == std::string::npos);
			CHECK(message.find("could not be created") == std::string::npos);
			CHECK(message.find("failed") == std::string::npos);
		}
	}

	// Section 6.14.2 recreates the frame textures on a size change, and a hook that
	// owns render targets owns framebuffers built from them. Section 6.6.10's OnResize
	// is how the renderer tells such a hook; without the call the hook keeps drawing
	// into the textures that were just released, which is a blank frame rather than a
	// crash, and it is what the editor's docked viewport hit the first time the panels
	// resized it (10-Editor.md section 10.3).
	TEST_CASE("Renderer: a resize tells the pass hooks to rebuild their targets")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());

		SceneRendererSpecification specification;
		specification.DebugName = "ResizeHookTest";
		specification.OutputWidth = 64;
		specification.OutputHeight = 64;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// The shape of the editor's icon pass: a framebuffer over one of the frame
		// textures, kept until the textures are replaced.
		struct FramebufferHook : Basalt::RenderPassHook
		{
			mutable nvrhi::FramebufferHandle framebuffer;
			nvrhi::ITexture* boundColour = nullptr;
			int resizeCalls = 0;
			uint32_t lastWidth = 0;
			uint32_t lastHeight = 0;

			[[nodiscard]] const char* GetName() const override { return "ResizeHook"; }

			void Execute(nvrhi::ICommandList*, const Basalt::RenderContext& renderContext) override
			{
				nvrhi::ITexture* output = renderContext.Resources != nullptr ? renderContext.Resources->GetOutput() : nullptr;
				if (output == nullptr || renderContext.Device == nullptr) return;
				if (framebuffer && boundColour == output) return;

				nvrhi::FramebufferDesc description;
				description.addColorAttachment(output);
				framebuffer = renderContext.Device->createFramebuffer(description);
				boundColour = framebuffer ? output : nullptr;
			}

			void OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t, uint32_t) override
			{
				++resizeCalls;
				lastWidth = internalWidth;
				lastHeight = internalHeight;
				framebuffer = nullptr;
				boundColour = nullptr;
			}
		};

		FramebufferHook* hook = static_cast<FramebufferHook*>(
			sceneRenderer.AddPassHook(Basalt::PassHookPoint::AfterTonemap, Basalt::CreateScope<FramebufferHook>()));
		REQUIRE(hook != nullptr);

		RenderScene renderScene;
		renderScene.Camera.View = glm::lookAtLH(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		renderScene.Camera.Projection = glm::perspectiveLH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
		renderScene.Camera.Position = { 0.0f, 0.0f, 4.0f };
		renderScene.Camera.VerticalFov = glm::radians(60.0f);
		renderScene.Camera.AspectRatio = 1.0f;

		const auto drawOneFrame = [&]()
		{
			REQUIRE(context.GetGraphicsDevice().BeginFrame());
			sceneRenderer.Render(renderScene);
			context.GetGraphicsDevice().EndFrame();
			context.GetGraphicsDevice().Present();
		};

		drawOneFrame();
		drawOneFrame();
		CHECK_MESSAGE(hook->framebuffer != nullptr, "the hook built a framebuffer over the frame's output");
		CHECK_MESSAGE(hook->resizeCalls == 0, "a frame at the size it was created at resizes nothing");
		nvrhi::ITexture* before = hook->boundColour;
		REQUIRE(before != nullptr);

		// Section 10.3.1's deferred resize: the panel measures a new size and the
		// renderer recreates its frame textures on the next frame.
		sceneRenderer.SetOutputSize(96, 64);
		drawOneFrame();
		drawOneFrame();

		CHECK_MESSAGE(hook->resizeCalls == 1, "the hook was told exactly once");
		CHECK_MESSAGE(hook->lastWidth == 96, "with the width the frame was recreated at");
		CHECK_MESSAGE(hook->lastHeight == 64, "and its height");
		CHECK_MESSAGE(hook->boundColour != before, "and it draws into the output of the new set, not the released one");

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}

	// Section 6.6.1 floors the internal resolution at 64x64, so a size below it does not
	// move the internal size at all. Two output sizes that share one internal size have to
	// be told apart anyway, because the Output target is created at the *output* size: with
	// the internal size as the only comparison, the second size keeps the first set's
	// Output and the pass that draws it writes outside the image -- which is what the
	// editor's viewport screenshot ran into at 16x16 after a 64x48 frame (11-AgentControl.md
	// section 11.4.12).
	TEST_CASE("Renderer: an output size below the internal floor still recreates the frame")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		REQUIRE(Renderer::Initialize(context.GetGraphicsDevice(), fileSystem).IsOk());

		SceneRendererSpecification specification;
		specification.DebugName = "OutputFloorTest";
		specification.OutputWidth = 64;
		specification.OutputHeight = 48;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		RenderScene renderScene;
		renderScene.Camera.View = glm::lookAtLH(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		renderScene.Camera.Projection = glm::perspectiveLH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
		renderScene.Camera.Position = { 0.0f, 0.0f, 4.0f };
		renderScene.Camera.VerticalFov = glm::radians(60.0f);
		renderScene.Camera.AspectRatio = 1.0f;

		sceneRenderer.Render(renderScene);
		nvrhi::ITexture* output = sceneRenderer.GetOutput();
		REQUIRE(output != nullptr);
		CHECK(output->getDesc().width == 64);
		CHECK(output->getDesc().height == 48);

		// Both sizes below the floor land on the same internal resolution.
		sceneRenderer.SetOutputSize(16, 16);
		sceneRenderer.Render(renderScene);
		CHECK(sceneRenderer.GetInternalWidth() == 64);
		CHECK(sceneRenderer.GetInternalHeight() == 64);
		output = sceneRenderer.GetOutput();
		REQUIRE_MESSAGE(output != nullptr, "the frame still has an output");
		CHECK_MESSAGE(output->getDesc().width == 16, "the output is the size that was asked for, not the one before it");
		CHECK_MESSAGE(output->getDesc().height == 16, "in both directions");

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}
}
