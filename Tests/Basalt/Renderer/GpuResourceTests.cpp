// The GPU resource layer: the upload queue and context (06-Renderer.md section
// 6.2.11), MeshGpu and TextureGpu (sections 6.4.2 and 6.4.7), the pipeline and
// sampler caches (section 6.3.5) and the material constant builders (section
// 6.3.7).
//
// Every named test comes from docs/design/13-Testing.md section 13.3.2. The
// validation and material-constant tests are CPU-only; the upload and cache
// tests need a Vulkan device, so they live in the Gpu suite like the other
// renderer tests.

#include "Basalt/Asset/Font.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MaterialRenderData.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Renderer/TextureGpu.h"
#include "Basalt/Renderer/UploadContext.h"
#include "Common/GpuTestContext.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <limits>
#include <utility>
#include <vector>

namespace
{
	// Component-wise comparison with a tolerance; glm's own relational helpers
	// build bvec types that doctest's macro cannot decompose.
	bool Near(const glm::vec3& left, const glm::vec3& right, float tolerance)
	{
		return std::abs(left.x - right.x) <= tolerance && std::abs(left.y - right.y) <= tolerance &&
			std::abs(left.z - right.z) <= tolerance;
	}

	bool Near(const glm::vec4& left, const glm::vec4& right, float tolerance)
	{
		return Near(glm::vec3(left), glm::vec3(right), tolerance) && std::abs(left.w - right.w) <= tolerance;
	}

	// A single triangle with attributes, the smallest mesh a submesh can
	// describe.
	Basalt::Ref<Basalt::Mesh> MakeTriangleMesh()
	{
		auto mesh = Basalt::CreateRef<Basalt::Mesh>();
		mesh->SetData(
			{
				{ 0.0f, 0.0f, 0.0f },
                { 1.0f, 0.0f, 0.0f },
                { 0.0f, 1.0f, 0.0f }
        },
			{ {}, {}, {} }, { 0, 1, 2 }, { Basalt::Submesh{ 0, 3, 0, 3, {}, "Triangle_0" } }, {});
		return mesh;
	}

	// The same mesh's three streams as upload data.
	Basalt::MeshData MakeTriangleData()
	{
		const Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();
		Basalt::MeshData data;
		data.Positions = mesh->GetPositions();
		data.Attributes = mesh->GetAttributes();
		data.Indices = mesh->GetIndices();
		return data;
	}

	// Bytes of one `side × side` RGBA8 mip level.
	size_t Rgba8LevelBytes(uint32_t side)
	{
		return static_cast<size_t>(side) * side * 4;
	}

	// A 4x4 RGBA8 texture with one 2x2 mip, the smallest chain that exercises
	// the mip loop.
	Basalt::TextureData MakeSmallTextureData()
	{
		Basalt::TextureData data;
		data.Width = 4;
		data.Height = 4;
		data.MipCount = 2;
		data.Format = Basalt::TextureFormat::Rgba8Srgb;
		data.Mips = { std::vector<uint8_t>(Rgba8LevelBytes(4), 0xFF), std::vector<uint8_t>(Rgba8LevelBytes(2), 0x80) };
		return data;
	}

	Basalt::Ref<Basalt::Texture2D> MakeSmallTexture()
	{
		auto texture = Basalt::CreateRef<Basalt::Texture2D>();
		texture->SetPixels(4, 4, Basalt::TextureFormat::Rgba8Srgb, 2, {});
		texture->SetMips({ std::vector<uint8_t>(Rgba8LevelBytes(4), 0xFF), std::vector<uint8_t>(Rgba8LevelBytes(2), 0x80) });
		return texture;
	}
} // namespace

// Three suites of the same pass, split by what they measure: CPU-side upload
// requests and validation, the GPU resources they become, and the material state
// that rides along. A suite name is a CTest label and CI selects by label, so all
// three are named for the pass that runs them; the test names say which of the
// three a case is in.
TEST_SUITE("Gpu")
{
	TEST_CASE("Renderer: mesh validation rejects bad input")
	{
		Basalt::Testing::TestEnvironment env;

		SUBCASE("a valid triangle validates")
		{
			CHECK(Basalt::MeshGpu::Validate(*MakeTriangleMesh()).IsOk());
		}

		SUBCASE("no vertices")
		{
			auto mesh = Basalt::CreateRef<Basalt::Mesh>();
			mesh->SetData(
				{
            },
				{}, {}, { Basalt::Submesh{ 0, 0, 0, 0, {}, "Empty_0" } }, {});
			const Basalt::Result<void> result = Basalt::MeshGpu::Validate(*mesh);
			REQUIRE(result.IsError());
			CHECK(result.GetError().Code == Basalt::ErrorCode::ValidationFailed);
		}

		SUBCASE("a non-finite position")
		{
			auto mesh = Basalt::CreateRef<Basalt::Mesh>();
			const float nan = std::numeric_limits<float>::quiet_NaN();
			mesh->SetData(
				{
					{ 0.0f, 0.0f, 0.0f },
                    { nan,  0.0f, 0.0f },
                    { 0.0f, 1.0f, 0.0f }
            },
				{ {}, {}, {} }, { 0, 1, 2 }, { Basalt::Submesh{ 0, 3, 0, 3, {}, "NaN_0" } }, {});
			CHECK(Basalt::MeshGpu::Validate(*mesh).IsError());
		}

		SUBCASE("an index past the vertex count")
		{
			auto mesh = Basalt::CreateRef<Basalt::Mesh>();
			mesh->SetData(
				{
					{ 0.0f, 0.0f, 0.0f },
                    { 1.0f, 0.0f, 0.0f },
                    { 0.0f, 1.0f, 0.0f }
            },
				{ {}, {}, {} }, { 0, 1, 7 }, { Basalt::Submesh{ 0, 3, 0, 3, {}, "Bad_0" } }, {});
			CHECK(Basalt::MeshGpu::Validate(*mesh).IsError());
		}

		SUBCASE("a submesh whose index count is not a multiple of three")
		{
			const Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();
			mesh->SetData(mesh->GetPositions(), mesh->GetAttributes(), mesh->GetIndices(),
				{
					Basalt::Submesh{ 0, 4, 0, 3, {}, "Odd_0" }
            },
				{});
			CHECK(Basalt::MeshGpu::Validate(*mesh).IsError());
		}

		SUBCASE("a submesh that runs past the index buffer")
		{
			const Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();
			mesh->SetData(mesh->GetPositions(), mesh->GetAttributes(), mesh->GetIndices(),
				{
					Basalt::Submesh{ 1, 3, 0, 3, {}, "Past_0" }
            },
				{});
			CHECK(Basalt::MeshGpu::Validate(*mesh).IsError());
		}

		SUBCASE("a submesh that runs past the vertex count")
		{
			const Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();
			mesh->SetData(mesh->GetPositions(), mesh->GetAttributes(), mesh->GetIndices(),
				{
					Basalt::Submesh{ 0, 3, 2, 3, {}, "Past_0" }
            },
				{});
			CHECK(Basalt::MeshGpu::Validate(*mesh).IsError());
		}
	}

	TEST_CASE("Renderer: upload queue drains within budget")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::UploadQueue queue;
		CHECK(queue.Empty());

		// Three identical meshes, so the byte accounting below is exact.
		std::vector<Basalt::UploadRequest> batch;
		for (int index = 0; index < 3; ++index)
		{
			Basalt::MeshUpload upload;
			upload.Target = MakeTriangleMesh();
			upload.Data = MakeTriangleData();
			batch.emplace_back(std::move(upload));
		}
		queue.Submit(batch);
		CHECK_FALSE(queue.Empty());

		// The budget takes whole requests from the front and never leaves the
		// queue empty-handed.
		const size_t oneBytes = Basalt::GetUploadRequestBytes(batch[0]);
		CHECK(queue.Drain(oneBytes).size() == 1);
		CHECK(queue.Drain(oneBytes).size() == 1);
		CHECK(queue.Drain(oneBytes).size() == 1);
		CHECK(queue.Empty());
		CHECK(queue.Drain(0).empty());

		// A budget smaller than one request still drains it, so one oversized
		// upload cannot stall everything queued behind it.
		Basalt::MeshUpload oversized;
		oversized.Target = MakeTriangleMesh();
		oversized.Data = MakeTriangleData();
		queue.Submit({ oversized });
		CHECK(queue.Drain(1).size() == 1);
		CHECK(queue.Empty());
	}

	TEST_CASE("Renderer: upload queue byte accounting")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::MeshUpload mesh;
		mesh.Target = MakeTriangleMesh();
		mesh.Data = MakeTriangleData();

		const Basalt::UploadRequest meshRequest = mesh;
		// 12 bytes a position, 36 a vertex attribute, 4 an index.
		CHECK(Basalt::GetUploadRequestBytes(meshRequest) == 3 * 12 + 3 * 36 + 3 * 4);

		Basalt::TextureUpload texture;
		texture.Target = Basalt::CreateRef<Basalt::Texture2D>();
		texture.Data = MakeSmallTextureData();

		const Basalt::UploadRequest textureRequest = texture;
		CHECK(Basalt::GetUploadRequestBytes(textureRequest) == 4 * 4 * 4 + 2 * 2 * 4);
	}
}

TEST_SUITE("Gpu")
{
	TEST_CASE("Renderer: upload context creates GPU resources")
	{
		Basalt::Testing::GpuTestContext ctx;
		Basalt::GraphicsDevice& device = ctx.GetGraphicsDevice();

		Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();
		const uint32_t versionBefore = mesh->GetVersion();

		Basalt::Ref<Basalt::Texture2D> texture = MakeSmallTexture();

		Basalt::UploadContext context = device.CreateUploadContext();
		context.AddMesh(mesh, MakeTriangleData());
		context.AddTexture(texture, MakeSmallTextureData());
		// Nothing reaches the GPU until the batch is submitted.
		CHECK(mesh->GetPositionBuffer() == nullptr);
		context.Submit();

		device.FlushUploads();

		// The handles are on the assets and both versions moved, which is what
		// tells every bound pass to rebuild (06-Renderer.md section 6.2.11).
		CHECK(mesh->GetPositionBuffer() != nullptr);
		CHECK(mesh->GetAttributeBuffer() != nullptr);
		CHECK(mesh->GetIndexBuffer() != nullptr);
		CHECK(mesh->GetVersion() == versionBefore + 1);
		CHECK(texture->GetTexture() != nullptr);

		device.WaitIdle();
	}

	TEST_CASE("Renderer: mesh upload creates buffers")
	{
		Basalt::Testing::GpuTestContext ctx;
		Basalt::GraphicsDevice& device = ctx.GetGraphicsDevice();

		Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();

		REQUIRE(Basalt::MeshGpu::Upload(device, *mesh).IsOk());
		CHECK(mesh->GetPositionBuffer() != nullptr);
		CHECK(mesh->GetAttributeBuffer() != nullptr);
		CHECK(mesh->GetIndexBuffer() != nullptr);
		// The CPU data survives: physics and raycasts read it for the asset's
		// whole life (04-AssetSystem.md section 4.6).
		CHECK(mesh->GetPositions().size() == 3);

		// A second upload replaces the buffers rather than failing.
		REQUIRE(Basalt::MeshGpu::Upload(device, *mesh).IsOk());
		CHECK(mesh->GetPositionBuffer() != nullptr);

		device.WaitIdle();
	}

	TEST_CASE("Renderer: texture upload creates textures")
	{
		Basalt::Testing::GpuTestContext ctx;
		Basalt::GraphicsDevice& device = ctx.GetGraphicsDevice();

		Basalt::Ref<Basalt::Texture2D> texture = MakeSmallTexture();

		REQUIRE(Basalt::TextureGpu::Upload(device, *texture).IsOk());
		CHECK(texture->GetTexture() != nullptr);
		// The mip chain is kept for re-serialisation and hot reload.
		CHECK(texture->GetMips().size() == 2);

		// An unsupported format fails without touching the asset. A bit pattern
		// no enumerator names is what a corrupt file yields; bit_cast states that
		// intent without pretending the value is a valid enumerator.
		Basalt::TextureData bogus = MakeSmallTextureData();
		const uint32_t noSuchFormat = static_cast<uint32_t>(Basalt::TextureFormat::R8Unorm) + 1;
		bogus.Format = std::bit_cast<Basalt::TextureFormat>(noSuchFormat);
		CHECK(Basalt::TextureGpu::Create(device, bogus, "Bogus").IsError());

		// A chain whose level count disagrees with the descriptor is rejected
		// rather than uploaded partially.
		Basalt::TextureData shortMips = MakeSmallTextureData();
		shortMips.MipCount = 3;
		CHECK(Basalt::TextureGpu::Create(device, shortMips, "ShortMips").IsError());

		device.WaitIdle();
	}

	TEST_CASE("Renderer: a texture upload is usable from a later command list")
	{
		Basalt::Testing::GpuTestContext ctx;
		Basalt::GraphicsDevice& device = ctx.GetGraphicsDevice();

		Basalt::Ref<Basalt::Texture2D> texture = MakeSmallTexture();
		REQUIRE(Basalt::TextureGpu::Upload(device, *texture).IsOk());
		device.WaitIdle();

		// The upload ran on the device's upload command list, which knows nothing about
		// the next list a frame records. Copying from the texture here -- the shape the
		// material path has, an upload in one list and a use in another -- must not make
		// nvrhi report an unknown prior state: it cannot barrier from a state it does not
		// know, and it binds an image that is still in the transfer layout, which samples
		// as black. The test environment fails the case on that error message, so the
		// absence of one is the assertion; the copy itself is checked below so the case
		// cannot pass by not copying at all.
		nvrhi::TextureDesc stagingDescription;
		stagingDescription.dimension = nvrhi::TextureDimension::Texture2D;
		stagingDescription.format = nvrhi::Format::RGBA8_UNORM;
		stagingDescription.width = 4;
		stagingDescription.height = 4;
		stagingDescription.mipLevels = 1;
		nvrhi::StagingTextureHandle staging = device.GetDevice()->createStagingTexture(stagingDescription, nvrhi::CpuAccessMode::Read);
		REQUIRE(staging != nullptr);

		nvrhi::CommandListHandle list = device.GetDevice()->createCommandList();
		REQUIRE(list != nullptr);
		list->open();
		list->copyTexture(staging.Get(), nvrhi::TextureSlice(), texture->GetTexture(), nvrhi::TextureSlice());
		list->close();
		device.GetDevice()->executeCommandList(list);
		device.WaitIdle();

		// The copy carried the real pixels: mip 0 of the source is opaque white.
		size_t rowPitch = 0;
		void* mapped = device.GetDevice()->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		REQUIRE(mapped != nullptr);
		const auto* rows = static_cast<const uint8_t*>(mapped);
		CHECK(rows[0] == 0xFF);
		CHECK(rows[3] == 0xFF);
		device.GetDevice()->unmapStagingTexture(staging);
	}

	TEST_CASE("Renderer: font upload creates the atlas")
	{
		Basalt::Testing::GpuTestContext ctx;
		Basalt::GraphicsDevice& device = ctx.GetGraphicsDevice();

		auto font = Basalt::CreateRef<Basalt::Font>();
		font->SetAtlasPixels(8, 8, std::vector<uint8_t>(static_cast<size_t>(8) * 8, 0x40));

		REQUIRE(Basalt::TextureGpu::Upload(device, *font).IsOk());
		CHECK(font->GetAtlas() != nullptr);

		device.WaitIdle();
	}

	TEST_CASE("Renderer: pipeline cache reuses pipelines")
	{
		Basalt::Testing::GpuTestContext ctx;
		nvrhi::IDevice* device = ctx.GetDevice();
		REQUIRE(device != nullptr);

		// A real pipeline: the engine's fullscreen triangle over the present
		// blit, which is the pair every post pass uses (06-Renderer.md section
		// 6.3.2). The blobs were staged next to the executable.
		Basalt::VirtualFileSystem fileSystem;
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		REQUIRE(fileSystem.MountDirectory("engine", exeDir, false).IsOk());
		Basalt::ShaderLibrary library(device, &fileSystem);

		nvrhi::ShaderHandle vertexShader = library.Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		REQUIRE_MESSAGE(vertexShader != nullptr, "FullscreenVS did not resolve");
		nvrhi::ShaderHandle pixelShader = library.Get("Present.hlsl", "PresentPS", nvrhi::ShaderType::Pixel);
		REQUIRE_MESSAGE(pixelShader != nullptr, "PresentPS did not resolve");

		// Present.hlsl declares its own set-0 resources instead of including
		// Common/Bindings.hlsli: the scene texture at t0 and a sampler at s0.
		nvrhi::BindingLayoutDesc presentLayoutDesc;
		presentLayoutDesc.setVisibility(nvrhi::ShaderType::Pixel);
		presentLayoutDesc.setRegisterSpaceAndDescriptorSet(0);
		for (const auto& [slot, type] : std::to_array<std::pair<uint32_t, nvrhi::ResourceType>>({
				 { 0, nvrhi::ResourceType::Texture_SRV },
                 { 0, nvrhi::ResourceType::Sampler     }
        }))
		{
			nvrhi::BindingLayoutItem item{};
			item.slot = slot;
			item.type = type;
			item.size = 1;
			presentLayoutDesc.addItem(item);
		}
		nvrhi::BindingLayoutHandle presentLayout = device->createBindingLayout(presentLayoutDesc);
		REQUIRE(presentLayout != nullptr);

		Basalt::PipelineCache cache(device);
		CHECK(cache.GetGraphicsCount() == 0);

		Basalt::GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = nullptr; // the fullscreen triangle reads no vertex buffer
		key.BindingLayouts[0] = presentLayout;
		// Nothing is drawn, so the empty framebuffer's missing depth attachment
		// must not be demanded.
		key.State.depthStencilState.setDepthTestEnable(false);
		key.State.depthStencilState.setDepthWriteEnable(false);

		nvrhi::GraphicsPipelineHandle first = cache.GetGraphics(key);
		REQUIRE_MESSAGE(first != nullptr, "the fullscreen pipeline did not compile");
		CHECK(cache.GetGraphicsCount() == 1);

		// The same key returns the cached pipeline: creating one costs a
		// vkCreateGraphicsPipelines, which is exactly what the cache exists to
		// avoid (06-Renderer.md section 6.3.5).
		nvrhi::GraphicsPipelineHandle second = cache.GetGraphics(key);
		CHECK(second.Get() == first.Get());
		CHECK(cache.GetGraphicsCount() == 1);

		// One field differing is a different pipeline.
		Basalt::GraphicsPipelineKey lines = key;
		lines.Topology = nvrhi::PrimitiveType::LineList;
		CHECK(cache.GetGraphics(lines).Get() != first.Get());
		CHECK(cache.GetGraphicsCount() == 2);

		// A different render state is a different pipeline even with the same
		// shaders: the state is part of the pipeline on every API. The default
		// cull mode is Back (06-Renderer.md section 6.1.3), so Front is the one
		// that differs.
		Basalt::GraphicsPipelineKey culled = key;
		culled.State.rasterState.setCullMode(nvrhi::RasterCullMode::Front);
		CHECK(cache.GetGraphics(culled).Get() != first.Get());
		CHECK(cache.GetGraphicsCount() == 3);

		// Reload drops them all; the next Get recreates lazily (section 6.3.4).
		cache.Clear();
		CHECK(cache.GetGraphicsCount() == 0);
		CHECK(cache.GetGraphics(key).Get() != nullptr);
		CHECK(cache.GetGraphicsCount() == 1);
	}

	TEST_CASE("Renderer: pipeline creation failure is logged once")
	{
		Basalt::Testing::GpuTestContext ctx;
		// 06-Renderer.md section 6.16: a key that cannot compile is remembered
		// and logged once, so a broken permutation cannot spam the log every
		// frame it is asked for.
		ctx.ExpectLogError("Renderer", "createGraphicsPipeline failed", 1);

		Basalt::PipelineCache cache(ctx.GetDevice());
		Basalt::GraphicsPipelineKey key;
		CHECK(cache.GetGraphics(key).Get() == nullptr);
		CHECK(cache.GetGraphics(key).Get() == nullptr);
		CHECK(cache.GetGraphicsCount() == 1);
	}

	TEST_CASE("Renderer: sampler cache reuses samplers")
	{
		Basalt::Testing::GpuTestContext ctx;
		nvrhi::IDevice* device = ctx.GetDevice();
		REQUIRE(device != nullptr);

		Basalt::SamplerCache cache(device);

		nvrhi::SamplerDesc description;
		description.minFilter = true;
		description.magFilter = true;
		description.addressU = nvrhi::SamplerAddressMode::Repeat;
		description.addressV = nvrhi::SamplerAddressMode::Repeat;
		description.maxAnisotropy = 8.0f;

		nvrhi::SamplerHandle first = cache.Get(description);
		REQUIRE(first);
		CHECK(cache.GetCount() == 1);

		// The same description returns the same sampler.
		CHECK(cache.Get(description).Get() == first.Get());
		CHECK(cache.GetCount() == 1);

		// One field differing is a different sampler.
		nvrhi::SamplerDesc aniso = description;
		aniso.maxAnisotropy = 16.0f;
		CHECK(cache.Get(aniso).Get() != first.Get());
		CHECK(cache.GetCount() == 2);

		cache.Clear();
		CHECK(cache.GetCount() == 0);
	}

	TEST_CASE("Renderer: frame protocol drains uploads")
	{
		Basalt::Testing::GpuTestContext ctx;
		Basalt::GraphicsDevice& device = ctx.GetGraphicsDevice();

		Basalt::Ref<Basalt::Mesh> mesh = MakeTriangleMesh();

		Basalt::UploadContext context = device.CreateUploadContext();
		context.AddMesh(mesh, MakeTriangleData());
		context.Submit();

		// BeginFrame step 5 drains the queue, so one frame is enough; the
		// budgeted path and FlushUploads must agree on the result.
		REQUIRE(device.BeginFrame());
		device.EndFrame();
		device.Present();
		CHECK(mesh->GetPositionBuffer() != nullptr);

		device.WaitIdle();
	}
}

TEST_SUITE("Gpu")
{
	TEST_CASE("Material: uv transform follows KHR_texture_transform")
	{
		Basalt::Testing::TestEnvironment env;

		// Identity: no offset, no rotation, unit scale.
		const glm::mat3 identity = Basalt::BuildUVTransform({ 0.0f, 0.0f }, 0.0f, { 1.0f, 1.0f });
		CHECK(Near(glm::vec3(identity[0]), glm::vec3(1.0f, 0.0f, 0.0f), 1e-6f));
		CHECK(Near(glm::vec3(identity[1]), glm::vec3(0.0f, 1.0f, 0.0f), 1e-6f));
		// The third row is (0, 0, 1), so the third column ends in 1.
		CHECK(Near(glm::vec3(identity[2]), glm::vec3(0.0f, 0.0f, 1.0f), 1e-6f));

		// Scale alone: each axis is scaled independently.
		const glm::mat3 scaled = Basalt::BuildUVTransform({ 0.0f, 0.0f }, 0.0f, { 2.0f, 3.0f });
		CHECK(Near(scaled * glm::vec3(1.0f, 0.0f, 1.0f), glm::vec3(2.0f, 0.0f, 1.0f), 1e-6f));
		CHECK(Near(scaled * glm::vec3(0.0f, 1.0f, 1.0f), glm::vec3(0.0f, 3.0f, 1.0f), 1e-6f));

		// A quarter turn maps (1, 0) onto +y and (0, 1) onto -x. T x R x S scales
		// first, so (1, 0) becomes (2, 0) and then (0, 2); the offset is added
		// last. cos(pi/2) is 6e-8 in float32, well inside the tolerance.
		const float quarter = 3.14159265358979323846f / 2.0f;
		const glm::mat3 turned = Basalt::BuildUVTransform({ 0.25f, 0.5f }, quarter, { 2.0f, 3.0f });
		CHECK(Near(turned * glm::vec3(1.0f, 0.0f, 1.0f), glm::vec3(0.25f, 2.5f, 1.0f), 1e-5f));
		CHECK(Near(turned * glm::vec3(0.0f, 1.0f, 1.0f), glm::vec3(-2.75f, 0.5f, 1.0f), 1e-5f));

		// The third column carries the offset, and w stays 1 through the whole
		// transform because the last row is (0, 0, 1).
		CHECK(Near(glm::vec3(turned[2]), glm::vec3(0.25f, 0.5f, 1.0f), 1e-6f));
	}

	TEST_CASE("Material: constants carry the parameters")
	{
		Basalt::Testing::TestEnvironment env;

		Basalt::MaterialParameters parameters;
		parameters.Shading = Basalt::ShadingModel::Lit;
		parameters.BaseColor = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
		parameters.Metallic = 0.25f;
		parameters.Roughness = 0.75f;
		parameters.NormalScale = 2.0f;
		parameters.OcclusionStrength = 0.5f;
		parameters.AlphaCutoff = 0.25f;
		parameters.Emissive = glm::vec3(1.0f, 0.5f, 0.0f);
		parameters.EmissiveStrength = 4.0f;
		parameters.Alpha = Basalt::AlphaMode::Mask;
		parameters.DoubleSided = true;

		const Basalt::MaterialConstants constants = Basalt::BuildMaterialConstants(parameters);

		CHECK(constants.BaseColorFactor == parameters.BaseColor);
		CHECK(glm::vec3(constants.EmissiveFactor) == parameters.Emissive);
		CHECK(constants.EmissiveStrength == 4.0f);
		CHECK(constants.Metallic == 0.25f);
		CHECK(constants.Roughness == 0.75f);
		CHECK(constants.NormalScale == 2.0f);
		CHECK(constants.OcclusionStrength == 0.5f);
		CHECK(constants.AlphaCutoff == 0.25f);

		// Bit 0 Unlit is clear (Lit), bit 1 DoubleSided is set, bits 2-3 hold
		// AlphaMode 1 (06-Renderer.md section 6.3.7).
		CHECK((constants.Flags & (1u << 0)) == 0u);
		CHECK((constants.Flags & (1u << 1)) != 0u);
		CHECK(((constants.Flags >> 2) & 0x3u) == 1u);

		// An unlit, front-facing, opaque material has only bit 0 set.
		Basalt::MaterialParameters unlit;
		unlit.Shading = Basalt::ShadingModel::Unlit;
		CHECK((Basalt::BuildMaterialConstants(unlit).Flags & 0x3Fu) == (1u << 0));

		// The default UV transform is the identity, so the two rows are
		// (1, 0, 0) and (0, 1, 0).
		const Basalt::MaterialConstants defaults = Basalt::BuildMaterialConstants(Basalt::MaterialParameters{});
		CHECK(Near(defaults.UVTransform0, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f), 1e-6f));
		CHECK(Near(defaults.UVTransform1, glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), 1e-6f));
	}
}
