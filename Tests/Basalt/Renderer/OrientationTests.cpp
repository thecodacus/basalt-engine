// "Renderer: clip-space orientation and winding", docs/design/06-Renderer.md
// section 6.1.5 (summarised by docs/design/13-Testing.md section 13.3.2).
// Headless 256x256 renders prove the engine's orientation conventions in a
// real pipeline: Y-up/X-right with CCW front faces surviving back-face
// culling, reversed-Z depth (GreaterOrEqual against a 0.0 clear) and UV
// (0, 0) at the top-left. NVRHI normalizes Vulkan's Y-down NDC to Y-up with
// a negative viewport height, so the projection never flips Y and no pass
// flips it twice (06-Renderer.md section 6.1.1). The quads go through
// OrientationTest.hlsl and the real ViewConstants path; the texture render
// pairs Common/Fullscreen.hlsl's FullscreenVS with Present.hlsl's PresentPS.
// NOTE (M2.7): CI runs this test before the other GPU tests and skips them
// when it fails; the ordering lives in the CI job, not in this file.
// These need a Vulkan device and the BasaltShaders blobs, so they live in
// the Gpu suite.

#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Math/Projection.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderInterop.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

namespace
{
	constexpr uint32_t Extent = 256;
	constexpr float Pi = 3.14159265358979323846f;

	// One quad vertex: POSITION (float3) then COLOR0 (float4), 28 bytes,
	// matching OrientationTest.hlsl's OrientationVSInput.
	struct OrientationVertex
	{
		float Position[3];
		float Color[4];
	};

	// Appends one axis-aligned quad centred at (centerX, centerY, z) with the
	// given half-size and colour. Counter-clockwise quads wind as seen from
	// +Z (the camera side); clockwise ones wind the other way. glTF front
	// faces are CCW from the front (06-Renderer.md section 6.1.3).
	void AppendQuad(std::vector<OrientationVertex>& vertices, float centerX, float centerY, float z, float halfSize, const float color[4],
		bool counterClockwise)
	{
		const OrientationVertex corners[4] = {
			{ { centerX - halfSize, centerY - halfSize, z }, { color[0], color[1], color[2], color[3] } },
			{ { centerX + halfSize, centerY - halfSize, z }, { color[0], color[1], color[2], color[3] } },
			{ { centerX + halfSize, centerY + halfSize, z }, { color[0], color[1], color[2], color[3] } },
			{ { centerX - halfSize, centerY + halfSize, z }, { color[0], color[1], color[2], color[3] } },
		};
		// CCW seen from +Z: bottom-left, bottom-right, top-right, top-left.
		const std::array<uint32_t, 6> counterClockwiseOrder{ 0, 1, 2, 0, 2, 3 };
		const std::array<uint32_t, 6> clockwiseOrder{ 0, 2, 1, 0, 3, 2 };
		const std::array<uint32_t, 6>& order = counterClockwise ? counterClockwiseOrder : clockwiseOrder;
		for (const uint32_t index : order)
		{
			vertices.push_back(corners[index]);
		}
	}

	// Reads one pixel of an RGBA8 row-major readback (row 0 = top).
	const uint8_t* Pixel(const uint8_t* rows, size_t rowPitch, uint32_t x, uint32_t y)
	{
		return rows + static_cast<size_t>(y) * rowPitch + static_cast<size_t>(x) * 4;
	}
}

TEST_SUITE("Gpu")
{
	TEST_CASE("Renderer: clip-space orientation and winding")
	{
		// TestEnvironment fails the test on any Error/Critical log the test did
		// not declare (13-Testing.md section 13.2.1); Vulkan validation errors
		// are always bugs.
		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "OrientationTest";
		windowSpec.Width = Extent;
		windowSpec.Height = Extent;
		Basalt::Result<Basalt::Scope<Basalt::Window>> windowResult = Basalt::Window::Create(windowSpec, true);
		REQUIRE(windowResult.IsOk());
		Basalt::Scope<Basalt::Window> window = std::move(windowResult).GetValue();

		Basalt::GraphicsDeviceSpecification deviceSpec;
		deviceSpec.EnableValidation = true;
		Basalt::Result<Basalt::Scope<Basalt::GraphicsDevice>> deviceResult = Basalt::GraphicsDevice::Create(*window, deviceSpec);
		REQUIRE(deviceResult.IsOk());
		Basalt::Scope<Basalt::GraphicsDevice> device = std::move(deviceResult).GetValue();
		nvrhi::IDevice* nvrhiDevice = device->GetDevice();
		REQUIRE(nvrhiDevice != nullptr);

		// The blobs were staged next to the executable by bs_copy_runtime_files.
		Basalt::VirtualFileSystem fileSystem;
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", exeDir, false);
		REQUIRE(mountResult.IsOk());
		Basalt::ShaderLibrary library(nvrhiDevice, &fileSystem);

		// REQUIRE_MESSAGE, not INFO plus REQUIRE: doctest keeps INFO messages
		// declared along until the end of the test case, so an INFO on a
		// successful lookup would attach to any later, unrelated failure.
		nvrhi::ShaderHandle orientationVS = library.Get("OrientationTest.hlsl", "OrientationVS", nvrhi::ShaderType::Vertex);
		REQUIRE_MESSAGE(orientationVS != nullptr, "OrientationVS did not resolve");
		nvrhi::ShaderHandle orientationPS = library.Get("OrientationTest.hlsl", "OrientationPS", nvrhi::ShaderType::Pixel);
		REQUIRE_MESSAGE(orientationPS != nullptr, "OrientationPS did not resolve");
		nvrhi::ShaderHandle fullscreenVS = library.Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		REQUIRE_MESSAGE(fullscreenVS != nullptr, "FullscreenVS did not resolve");
		nvrhi::ShaderHandle presentPS = library.Get("Present.hlsl", "PresentPS", nvrhi::ShaderType::Pixel);
		REQUIRE_MESSAGE(presentPS != nullptr, "PresentPS did not resolve");

		// The 6.1.5 camera: perspective at (0, 0, 5) looking at the origin,
		// fov 60 degrees; the target is square, so the aspect is 1.
		const glm::mat4 view = Basalt::Math::LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projection = Basalt::Math::PerspectiveReversedZ(60.0f / 180.0f * Pi, 1.0f, 1.0f, 100.0f);

		// The 6.1.5 scene. The red and green quads are 0.5 m half-wide so the
		// asserted pixels land on them. The blue quad is larger than the white
		// one and still reaches behind the asserted white pixel (192, 64), so
		// that pixel proves the depth test while blue stays partially visible
		// around the white quad.
		const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
		const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
		const float blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
		const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		std::vector<OrientationVertex> vertices;
		AppendQuad(vertices, -1.0f, 1.0f, 0.0f, 0.5f, red, true);    // Kept: CCW from +Z.
		AppendQuad(vertices, 1.0f, -1.0f, 0.0f, 0.5f, green, false); // Culled: CW from +Z.
		AppendQuad(vertices, 1.0f, 1.0f, -1.0f, 0.9f, blue, true);   // Behind the white quad.
		AppendQuad(vertices, 1.0f, 1.0f, 0.0f, 0.5f, white, true);   // Wins the depth test.
		REQUIRE(vertices.size() == 24);

		// ViewConstants with the real ViewProjection at offset 128
		// (Renderer/ShaderInterop.h), uploaded as the b0 set-0 cbuffer that
		// Common/Bindings.hlsli declares.
		Basalt::ViewConstants constants{};
		constants.View = view;
		constants.Projection = projection;
		constants.ViewProjection = projection * view;
		constants.CameraPosition = glm::vec3(0.0f, 0.0f, 5.0f);
		constants.NearClip = 1.0f;
		constants.FarClip = 100.0f;
		nvrhi::BufferDesc constantsDesc;
		constantsDesc.setByteSize(sizeof(Basalt::ViewConstants));
		constantsDesc.setDebugName("OrientationViewConstants");
		constantsDesc.setIsConstantBuffer(true);
		constantsDesc.setCpuAccess(nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle constantsBuffer = nvrhiDevice->createBuffer(constantsDesc);
		REQUIRE(constantsBuffer != nullptr);
		void* mappedConstants = nvrhiDevice->mapBuffer(constantsBuffer, nvrhi::CpuAccessMode::Write);
		REQUIRE(mappedConstants != nullptr);
		if (mappedConstants != nullptr)
		{
			std::memcpy(mappedConstants, &constants, sizeof(constants));
			nvrhiDevice->unmapBuffer(constantsBuffer);
		}

		nvrhi::BufferDesc vertexDesc;
		vertexDesc.setByteSize(vertices.size() * sizeof(OrientationVertex));
		vertexDesc.setDebugName("OrientationQuads");
		vertexDesc.setIsVertexBuffer(true);
		// CPU-filled test geometry, like the interop test's buffers: NVRHI
		// state tracking skips CPU-visible buffers (host-visible memory needs
		// no barrier), which is exactly right for this upload-once pattern.
		vertexDesc.setCpuAccess(nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle vertexBuffer = nvrhiDevice->createBuffer(vertexDesc);
		REQUIRE(vertexBuffer != nullptr);
		void* mappedVertices = nvrhiDevice->mapBuffer(vertexBuffer, nvrhi::CpuAccessMode::Write);
		REQUIRE(mappedVertices != nullptr);
		if (mappedVertices != nullptr)
		{
			std::memcpy(mappedVertices, vertices.data(), vertices.size() * sizeof(OrientationVertex));
			nvrhiDevice->unmapBuffer(vertexBuffer);
		}

		// Binding layout: the one cbuffer OrientationVS reads. The binding set
		// below binds a regular (non-volatile) buffer, so the layout item is a
		// ConstantBuffer.
		nvrhi::BindingLayoutDesc constantsLayoutDesc;
		constantsLayoutDesc.setVisibility(nvrhi::ShaderType::Vertex);
		constantsLayoutDesc.setRegisterSpaceAndDescriptorSet(0);
		{
			nvrhi::BindingLayoutItem item{};
			item.slot = 0;
			item.type = nvrhi::ResourceType::ConstantBuffer;
			item.size = 1;
			constantsLayoutDesc.addItem(item);
		}
		nvrhi::BindingLayoutHandle constantsLayout = nvrhiDevice->createBindingLayout(constantsLayoutDesc);
		REQUIRE(constantsLayout != nullptr);

		nvrhi::BindingSetDesc constantsSetDesc;
		constantsSetDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, constantsBuffer));
		nvrhi::BindingSetHandle constantsSet = nvrhiDevice->createBindingSet(constantsSetDesc, constantsLayout);
		REQUIRE(constantsSet != nullptr);

		// Input layout: NVRHI assigns the SPIR-V locations by attribute order
		// (POSITION = 0, COLOR0 = 1), as in ShaderLibraryTests.
		nvrhi::VertexAttributeDesc attributes[2];
		attributes[0].name = "POSITION";
		attributes[0].format = nvrhi::Format::RGB32_FLOAT;
		attributes[0].offset = 0;
		attributes[0].elementStride = sizeof(OrientationVertex);
		attributes[1].name = "COLOR0";
		attributes[1].format = nvrhi::Format::RGBA32_FLOAT;
		attributes[1].offset = 3 * sizeof(float);
		attributes[1].elementStride = sizeof(OrientationVertex);
		nvrhi::InputLayoutHandle inputLayout = nvrhiDevice->createInputLayout(attributes, 2);
		REQUIRE(inputLayout != nullptr);

		// The orientation pipeline: back-face culling with CCW front faces
		// (06-Renderer.md section 6.1.3) and reversed-Z depth - GreaterOrEqual
		// against a 0.0 clear, where "closer" means "larger" (section 6.1.1).
		nvrhi::GraphicsPipelineDesc orientationPipelineDesc;
		orientationPipelineDesc.VS = orientationVS;
		orientationPipelineDesc.PS = orientationPS;
		orientationPipelineDesc.inputLayout = inputLayout;
		orientationPipelineDesc.bindingLayouts.push_back(constantsLayout);
		orientationPipelineDesc.renderState.rasterState.setCullMode(nvrhi::RasterCullMode::Back);
		orientationPipelineDesc.renderState.rasterState.setFrontCounterClockwise(true);
		orientationPipelineDesc.renderState.depthStencilState.setDepthTestEnable(true);
		orientationPipelineDesc.renderState.depthStencilState.setDepthWriteEnable(true);
		orientationPipelineDesc.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);

		// The texture pipeline: the engine's fullscreen triangle plus the
		// present blit, which samples t0 with the s0 point-clamp sampler.
		nvrhi::BindingLayoutDesc textureLayoutDesc;
		textureLayoutDesc.setVisibility(nvrhi::ShaderType::Pixel);
		textureLayoutDesc.setRegisterSpaceAndDescriptorSet(0);
		{
			nvrhi::BindingLayoutItem textureItem{};
			textureItem.slot = 0;
			textureItem.type = nvrhi::ResourceType::Texture_SRV;
			textureItem.size = 1;
			textureLayoutDesc.addItem(textureItem);
			nvrhi::BindingLayoutItem samplerItem{};
			samplerItem.slot = 0;
			samplerItem.type = nvrhi::ResourceType::Sampler;
			samplerItem.size = 1;
			textureLayoutDesc.addItem(samplerItem);
		}
		nvrhi::BindingLayoutHandle textureLayout = nvrhiDevice->createBindingLayout(textureLayoutDesc);
		REQUIRE(textureLayout != nullptr);

		nvrhi::GraphicsPipelineDesc texturePipelineDesc;
		texturePipelineDesc.VS = fullscreenVS;
		texturePipelineDesc.PS = presentPS;
		// FullscreenVS reads SV_VertexID only: no vertex buffer and no input
		// layout (NVRHI accepts a null one).
		texturePipelineDesc.bindingLayouts.push_back(textureLayout);
		texturePipelineDesc.renderState.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		texturePipelineDesc.renderState.depthStencilState.setDepthTestEnable(true);
		texturePipelineDesc.renderState.depthStencilState.setDepthWriteEnable(true);
		texturePipelineDesc.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);

		// The 256x256 render target and its D32_FLOAT depth attachment.
		nvrhi::TextureDesc colorDesc;
		colorDesc.setDebugName("OrientationColor");
		colorDesc.setWidth(Extent);
		colorDesc.setHeight(Extent);
		colorDesc.setFormat(nvrhi::Format::RGBA8_UNORM);
		colorDesc.isShaderResource = false; // Public field: there is no setter.
		colorDesc.setIsRenderTarget(true);
		nvrhi::TextureHandle colorTexture = nvrhiDevice->createTexture(colorDesc);
		REQUIRE(colorTexture != nullptr);

		nvrhi::TextureDesc depthDesc;
		depthDesc.setDebugName("OrientationDepth");
		depthDesc.setWidth(Extent);
		depthDesc.setHeight(Extent);
		depthDesc.setFormat(nvrhi::Format::D32);
		depthDesc.isShaderResource = false;
		depthDesc.setIsRenderTarget(true);
		nvrhi::TextureHandle depthTexture = nvrhiDevice->createTexture(depthDesc);
		REQUIRE(depthTexture != nullptr);

		nvrhi::FramebufferDesc framebufferDesc;
		framebufferDesc.addColorAttachment(colorTexture);
		framebufferDesc.setDepthAttachment(depthTexture);
		nvrhi::FramebufferHandle framebuffer = nvrhiDevice->createFramebuffer(framebufferDesc);
		REQUIRE(framebuffer != nullptr);
		const nvrhi::FramebufferInfo framebufferInfo(framebufferDesc);

		nvrhi::GraphicsPipelineHandle orientationPipeline = nvrhiDevice->createGraphicsPipeline(orientationPipelineDesc, framebufferInfo);
		REQUIRE(orientationPipeline != nullptr);
		nvrhi::GraphicsPipelineHandle texturePipeline = nvrhiDevice->createGraphicsPipeline(texturePipelineDesc, framebufferInfo);
		REQUIRE(texturePipeline != nullptr);

		// The 2x2 test texture: yellow at texel (0, 0) - the top-left corner
		// (06-Renderer.md section 6.1.1) - magenta, cyan and black elsewhere.
		const uint8_t texels[16] = {
			// Row 0 (v = 0, the top): yellow at (0, 0), magenta at (1, 0).
			255,
			255,
			0,
			255,
			255,
			0,
			255,
			255,
			// Row 1: cyan at (0, 1), black at (1, 1).
			0,
			255,
			255,
			255,
			0,
			0,
			0,
			255,
		};
		nvrhi::TextureDesc testTextureDesc;
		testTextureDesc.setDebugName("OrientationTestTexture");
		testTextureDesc.setWidth(2);
		testTextureDesc.setHeight(2);
		testTextureDesc.setFormat(nvrhi::Format::RGBA8_UNORM);
		// isShaderResource defaults to true.
		nvrhi::TextureHandle testTexture = nvrhiDevice->createTexture(testTextureDesc);
		REQUIRE(testTexture != nullptr);

		nvrhi::SamplerDesc samplerDesc;
		samplerDesc.setAllFilters(false); // Point, like Present.hlsl's g_PointClamp.
		samplerDesc.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);
		nvrhi::SamplerHandle sampler = nvrhiDevice->createSampler(samplerDesc);
		REQUIRE(sampler != nullptr);

		nvrhi::BindingSetDesc textureSetDesc;
		textureSetDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, testTexture));
		textureSetDesc.addItem(nvrhi::BindingSetItem::Sampler(0, sampler));
		nvrhi::BindingSetHandle textureSet = nvrhiDevice->createBindingSet(textureSetDesc, textureLayout);
		REQUIRE(textureSet != nullptr);

		// The readback target.
		nvrhi::TextureDesc stagingDesc;
		stagingDesc.setDebugName("OrientationReadback");
		stagingDesc.setWidth(Extent);
		stagingDesc.setHeight(Extent);
		stagingDesc.setFormat(nvrhi::Format::RGBA8_UNORM);
		nvrhi::StagingTextureHandle staging = nvrhiDevice->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
		REQUIRE(staging != nullptr);

		const nvrhi::Color clearGrey(0.25f, 0.25f, 0.25f, 1.0f);
		nvrhi::CommandListParameters commandListParameters;

		// --- First render: the four quads through the real projection. ---
		nvrhi::CommandListHandle commandList = nvrhiDevice->createCommandList(commandListParameters);
		REQUIRE(commandList != nullptr);
		commandList->open();
		// NVRHI state tracking: all three textures are fresh images, so they
		// start in ResourceStates::Common (the UNDEFINED layout with no
		// access). The clears and writeTexture below then transition them to
		// CopyDest with a real UNDEFINED-to-TRANSFER_DST barrier; tracking them
		// as CopyDest instead would suppress that first barrier and leave the
		// images in a layout the barriers do not match.
		commandList->beginTrackingTextureState(colorTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->beginTrackingTextureState(depthTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->beginTrackingTextureState(testTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->clearTextureFloat(colorTexture, nvrhi::TextureSubresourceSet(), clearGrey);
		commandList->clearDepthStencilTexture(depthTexture, nvrhi::TextureSubresourceSet(), true, 0.0f, false, 0);
		commandList->writeTexture(testTexture, 0, 0, texels, 2 * sizeof(uint32_t));
		nvrhi::GraphicsState orientationState;
		orientationState.setPipeline(orientationPipeline);
		orientationState.setFramebuffer(framebuffer);
		orientationState.setViewport(
			nvrhi::ViewportState().addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(Extent), static_cast<float>(Extent))));
		orientationState.addBindingSet(constantsSet);
		nvrhi::VertexBufferBinding vertexBinding;
		vertexBinding.setBuffer(vertexBuffer);
		vertexBinding.setSlot(0);
		vertexBinding.setOffset(0);
		orientationState.addVertexBuffer(vertexBinding);
		commandList->setGraphicsState(orientationState);
		commandList->draw(nvrhi::DrawArguments().setVertexCount(static_cast<uint32_t>(vertices.size())));
		commandList->copyTexture(staging, nvrhi::TextureSlice(), colorTexture, nvrhi::TextureSlice());
		commandList->close();
		nvrhiDevice->executeCommandList(commandList);
		nvrhiDevice->waitForIdle();

		size_t rowPitch = 0;
		void* mappedPixels = nvrhiDevice->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		REQUIRE(mappedPixels != nullptr);
		if (mappedPixels != nullptr)
		{
			const uint8_t* pixels = static_cast<const uint8_t*>(mappedPixels);

			// 1. Pixel (64, 64) is red: Y-up, X-right and front-face culling
			//    keep CCW triangles, and world +Y lands in the top rows.
			const uint8_t* redPixel = Pixel(pixels, rowPitch, 64, 64);
			const bool redIsRed = redPixel[0] == 255 && redPixel[1] == 0 && redPixel[2] == 0 && redPixel[3] == 255;
			CHECK_MESSAGE(redIsRed, "pixel (64, 64) must be the red quad");

			// 2. No pixel is green: the clockwise quad is culled everywhere.
			bool foundGreen = false;
			for (uint32_t y = 0; y < Extent && !foundGreen; ++y)
			{
				for (uint32_t x = 0; x < Extent; ++x)
				{
					const uint8_t* pixel = Pixel(pixels, rowPitch, x, y);
					foundGreen = pixel[1] > 200 && pixel[0] < 60 && pixel[2] < 60;
					if (foundGreen)
					{
						break;
					}
				}
			}
			CHECK_MESSAGE(!foundGreen, "the clockwise green quad must be culled");

			// 3. Pixel (192, 64) is white: reversed-Z depth (GreaterOrEqual
			//    against a 0.0 clear) keeps the nearer quad over the farther.
			const uint8_t* whitePixel = Pixel(pixels, rowPitch, 192, 64);
			const bool whiteIsWhite = whitePixel[0] == 255 && whitePixel[1] == 255 && whitePixel[2] == 255 && whitePixel[3] == 255;
			CHECK_MESSAGE(whiteIsWhite, "pixel (192, 64) must be the white quad, not the blue one behind it");

			// The blue quad must still be partially visible around the white
			// one, or check 3 would prove nothing about depth.
			bool foundBlue = false;
			for (uint32_t y = 0; y < Extent && !foundBlue; ++y)
			{
				for (uint32_t x = 0; x < Extent; ++x)
				{
					const uint8_t* pixel = Pixel(pixels, rowPitch, x, y);
					foundBlue = pixel[2] > 200 && pixel[0] < 60 && pixel[1] < 60;
					if (foundBlue)
					{
						break;
					}
				}
			}
			CHECK_MESSAGE(foundBlue, "the blue quad must be partially visible around the white one");
		}
		nvrhiDevice->unmapStagingTexture(staging);

		// --- Second render: the 2x2 texture on the fullscreen triangle. ---
		commandList = nvrhiDevice->createCommandList(commandListParameters);
		REQUIRE(commandList != nullptr);
		commandList->open();
		// NVRHI state tracking, second command list: each texture starts in the
		// state render one left it in - the color attachment as a copy source
		// (the readback copy), the depth attachment as DepthWrite, the test
		// texture as a copy destination (never bound in render one). The clear,
		// framebuffer and binding-set barriers then transition from there.
		commandList->beginTrackingTextureState(colorTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::CopySource);
		commandList->beginTrackingTextureState(depthTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::DepthWrite);
		commandList->beginTrackingTextureState(testTexture, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::CopyDest);
		commandList->clearTextureFloat(colorTexture, nvrhi::TextureSubresourceSet(), clearGrey);
		commandList->clearDepthStencilTexture(depthTexture, nvrhi::TextureSubresourceSet(), true, 0.0f, false, 0);
		nvrhi::GraphicsState textureState;
		textureState.setPipeline(texturePipeline);
		textureState.setFramebuffer(framebuffer);
		textureState.setViewport(
			nvrhi::ViewportState().addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(Extent), static_cast<float>(Extent))));
		textureState.addBindingSet(textureSet);
		commandList->setGraphicsState(textureState);
		// FullscreenVS emits one triangle from SV_VertexID: no vertex buffer.
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		commandList->copyTexture(staging, nvrhi::TextureSlice(), colorTexture, nvrhi::TextureSlice());
		commandList->close();
		nvrhiDevice->executeCommandList(commandList);
		nvrhiDevice->waitForIdle();

		mappedPixels = nvrhiDevice->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		REQUIRE(mappedPixels != nullptr);
		if (mappedPixels != nullptr)
		{
			const uint8_t* pixels = static_cast<const uint8_t*>(mappedPixels);

			// 4. Pixel (0, 0) is yellow: texel (0, 0) is the top-left corner
			//    and nothing flips Y between texture space and the framebuffer.
			const uint8_t* topLeft = Pixel(pixels, rowPitch, 0, 0);
			const bool topLeftIsYellow = topLeft[0] == 255 && topLeft[1] == 255 && topLeft[2] == 0 && topLeft[3] == 255;
			CHECK_MESSAGE(topLeftIsYellow, "pixel (0, 0) must sample the yellow top-left texel");

			// The other three corners pin the full orientation: a Y or X flip
			// would move them.
			const uint8_t* topRight = Pixel(pixels, rowPitch, Extent - 1, 0);
			const bool topRightIsMagenta = topRight[0] == 255 && topRight[1] == 0 && topRight[2] == 255 && topRight[3] == 255;
			CHECK_MESSAGE(topRightIsMagenta, "pixel (255, 0) must sample the magenta top-right texel");
			const uint8_t* bottomLeft = Pixel(pixels, rowPitch, 0, Extent - 1);
			const bool bottomLeftIsCyan = bottomLeft[0] == 0 && bottomLeft[1] == 255 && bottomLeft[2] == 255 && bottomLeft[3] == 255;
			CHECK_MESSAGE(bottomLeftIsCyan, "pixel (0, 255) must sample the cyan bottom-left texel");
			const uint8_t* bottomRight = Pixel(pixels, rowPitch, Extent - 1, Extent - 1);
			const bool bottomRightIsBlack = bottomRight[0] == 0 && bottomRight[1] == 0 && bottomRight[2] == 0 && bottomRight[3] == 255;
			CHECK_MESSAGE(bottomRightIsBlack, "pixel (255, 255) must sample the black bottom-right texel");
		}
		nvrhiDevice->unmapStagingTexture(staging);

		device->WaitIdle();
	}
}
