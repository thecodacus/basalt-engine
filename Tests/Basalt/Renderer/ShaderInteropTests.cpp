// "ShaderInterop: layouts", docs/design/13-Testing.md section 13.3.2: the
// sizes and offsets of every structure shared with the shaders
// (06-Renderer.md section 6.3.7) are checked at compile time by
// Renderer/ShaderInterop.h; this test verifies the field order empirically.
// Each struct is filled leaf by leaf with the value i + 1 in declaration
// order, ShaderInteropTest.hlsl copies every field into an output buffer, and
// the readback must be 1, 2, 3, ... A wrong offsetof or a reordering in one
// of the two languages shows up as a mismatch here. These need a Vulkan
// device and the BasaltShaders blobs, so they live in the Gpu suite.

#include "Basalt/Renderer/ShaderInterop.h"

#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// Fills one struct's leaves with the running value i + 1: every leaf is one
	// 4-byte scalar and the leaf order is ShaderInteropTest.hlsl's declaration
	// order, so a flat float array is exactly the struct's memory image.
	std::vector<float> FillLeaves(uint32_t leafCount, float& next)
	{
		std::vector<float> leaves(leafCount, 0.0f);
		for (float& leaf : leaves)
		{
			leaf = next++;
		}
		return leaves;
	}

	// BindingLayoutItem's bitfields make brace aggregation fragile; assign.
	nvrhi::BindingLayoutItem MakeLayoutItem(uint32_t slot, nvrhi::ResourceType type)
	{
		nvrhi::BindingLayoutItem item{};
		item.slot = slot;
		item.type = type;
		item.size = 1;
		return item;
	}

	// Creates a buffer, binds nothing (non-virtual NVRHI buffers allocate
	// their memory in createBuffer) and optionally fills it. The handle must
	// outlive the dispatch: NVRHI releases the resource when the last handle
	// dies.
	nvrhi::BufferHandle CreateTestBuffer(nvrhi::IDevice* device, const std::string& debugName, const void* data, size_t size,
		uint32_t structStride, bool isUav, nvrhi::CpuAccessMode cpuAccess)
	{
		nvrhi::BufferDesc desc;
		desc.setByteSize(size);
		desc.setStructStride(structStride);
		desc.setDebugName(debugName);
		if (isUav)
		{
			desc.setCanHaveUAVs(true);
		}
		desc.setCpuAccess(cpuAccess);
		nvrhi::BufferHandle buffer = device->createBuffer(desc);
		if (buffer == nullptr || data == nullptr)
		{
			return buffer;
		}
		void* mapped = device->mapBuffer(buffer, nvrhi::CpuAccessMode::Write);
		CHECK(mapped != nullptr);
		if (mapped != nullptr)
		{
			std::memcpy(mapped, data, size);
			device->unmapBuffer(buffer);
		}
		return buffer;
	}

}

TEST_SUITE("Gpu")
{
	TEST_CASE("ShaderInterop: layouts")
	{
		// Compile-time half of the contract (13-Testing.md section 13.3.2).
		static_assert(sizeof(Basalt::ViewConstants) == 200 * sizeof(float));
		static_assert(sizeof(Basalt::ShadowConstants) == 504 * sizeof(float));
		static_assert(sizeof(Basalt::DirectionalLightGpu) == 8 * sizeof(float));
		static_assert(sizeof(Basalt::LightData) == 16 * sizeof(float));
		static_assert(sizeof(Basalt::SpotShadowGpu) == 24 * sizeof(float));
		static_assert(sizeof(Basalt::PointShadowGpu) == 8 * sizeof(float));
		static_assert(sizeof(Basalt::InstanceData) == 32 * sizeof(float));
		static_assert(sizeof(Basalt::MaterialConstants) == 24 * sizeof(float));
		static_assert(sizeof(Basalt::ClusterAABB) == 8 * sizeof(float));
		static_assert(sizeof(Basalt::IblConstants) == 8 * sizeof(float));

		Basalt::Testing::TestEnvironment env;

		Basalt::WindowSpecification windowSpec;
		windowSpec.Title = "ShaderInteropTest";
		windowSpec.Width = 640;
		windowSpec.Height = 480;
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

		// One buffer per shared struct, filled leaf i = i + 1 in declaration
		// order (the shader reads each at index 0).
		float next = 1.0f;
		const std::vector<float> viewLeaves = FillLeaves(200, next);
		const std::vector<float> shadowLeaves = FillLeaves(504, next);
		const std::vector<float> directionalLeaves = FillLeaves(8, next);
		const std::vector<float> lightLeaves = FillLeaves(16, next);
		const std::vector<float> spotLeaves = FillLeaves(24, next);
		const std::vector<float> pointLeaves = FillLeaves(8, next);
		const std::vector<float> instanceLeaves = FillLeaves(32, next);
		const std::vector<float> materialLeaves = FillLeaves(24, next);
		const std::vector<float> clusterLeaves = FillLeaves(8, next);
		const std::vector<float> iblLeaves = FillLeaves(8, next);
		// The budget is the sum of the counts above rather than a number of its own:
		// a struct that grows has to change its FillLeaves count here and nowhere
		// else, and this then says so instead of silently disagreeing with it.
		const uint32_t totalLeaves = static_cast<uint32_t>(viewLeaves.size() + shadowLeaves.size() + directionalLeaves.size() +
			lightLeaves.size() + spotLeaves.size() + pointLeaves.size() + instanceLeaves.size() + materialLeaves.size() +
			clusterLeaves.size() + iblLeaves.size());
		CHECK(next == static_cast<float>(totalLeaves) + 1.0f);

		nvrhi::BufferHandle viewBuffer = CreateTestBuffer(nvrhiDevice, "ViewConstants", viewLeaves.data(),
			viewLeaves.size() * sizeof(float), sizeof(Basalt::ViewConstants), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle shadowBuffer = CreateTestBuffer(nvrhiDevice, "ShadowConstants", shadowLeaves.data(),
			shadowLeaves.size() * sizeof(float), sizeof(Basalt::ShadowConstants), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle directionalBuffer = CreateTestBuffer(nvrhiDevice, "DirectionalLightGpu", directionalLeaves.data(),
			directionalLeaves.size() * sizeof(float), sizeof(Basalt::DirectionalLightGpu), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle lightBuffer = CreateTestBuffer(nvrhiDevice, "LightData", lightLeaves.data(), lightLeaves.size() * sizeof(float),
			sizeof(Basalt::LightData), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle spotBuffer = CreateTestBuffer(nvrhiDevice, "SpotShadowGpu", spotLeaves.data(),
			spotLeaves.size() * sizeof(float), sizeof(Basalt::SpotShadowGpu), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle pointBuffer = CreateTestBuffer(nvrhiDevice, "PointShadowGpu", pointLeaves.data(),
			pointLeaves.size() * sizeof(float), sizeof(Basalt::PointShadowGpu), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle instanceBuffer = CreateTestBuffer(nvrhiDevice, "InstanceData", instanceLeaves.data(),
			instanceLeaves.size() * sizeof(float), sizeof(Basalt::InstanceData), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle materialBuffer = CreateTestBuffer(nvrhiDevice, "MaterialConstants", materialLeaves.data(),
			materialLeaves.size() * sizeof(float), sizeof(Basalt::MaterialConstants), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle clusterBuffer = CreateTestBuffer(nvrhiDevice, "ClusterAABB", clusterLeaves.data(),
			clusterLeaves.size() * sizeof(float), sizeof(Basalt::ClusterAABB), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle iblBuffer = CreateTestBuffer(nvrhiDevice, "IblConstants", iblLeaves.data(), iblLeaves.size() * sizeof(float),
			sizeof(Basalt::IblConstants), false, nvrhi::CpuAccessMode::Write);
		nvrhi::BufferHandle leafBuffer =
			CreateTestBuffer(nvrhiDevice, "Leaves", nullptr, totalLeaves * sizeof(float), sizeof(float), true, nvrhi::CpuAccessMode::Read);
		REQUIRE(viewBuffer != nullptr);
		REQUIRE(shadowBuffer != nullptr);
		REQUIRE(directionalBuffer != nullptr);
		REQUIRE(lightBuffer != nullptr);
		REQUIRE(spotBuffer != nullptr);
		REQUIRE(pointBuffer != nullptr);
		REQUIRE(instanceBuffer != nullptr);
		REQUIRE(materialBuffer != nullptr);
		REQUIRE(clusterBuffer != nullptr);
		REQUIRE(iblBuffer != nullptr);
		REQUIRE(leafBuffer != nullptr);

		// The shader reads t0..t9 (one StructuredBuffer per struct) and writes
		// u0 (06-Renderer.md section 6.3.7 test shader).
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.setVisibility(nvrhi::ShaderType::Compute);
		layoutDesc.setRegisterSpaceAndDescriptorSet(0);
		for (uint32_t slot = 0; slot < 10; ++slot)
		{
			layoutDesc.addItem(MakeLayoutItem(slot, nvrhi::ResourceType::StructuredBuffer_SRV));
		}
		layoutDesc.addItem(MakeLayoutItem(0, nvrhi::ResourceType::StructuredBuffer_UAV));
		nvrhi::BindingLayoutHandle layout = nvrhiDevice->createBindingLayout(layoutDesc);
		REQUIRE(layout != nullptr);

		nvrhi::BindingSetDesc setDesc;
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, viewBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, shadowBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, directionalBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, lightBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, spotBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(5, pointBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, instanceBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(7, materialBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(8, clusterBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(9, iblBuffer));
		setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, leafBuffer));
		nvrhi::BindingSetHandle bindingSet = nvrhiDevice->createBindingSet(setDesc, layout);
		REQUIRE(bindingSet != nullptr);

		// The blobs were staged next to the executable by bs_copy_runtime_files.
		Basalt::VirtualFileSystem fileSystem;
		std::error_code code;
		// bs_copy_runtime_files puts the blobs in <exe dir>/Shaders.
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		Basalt::Result<void> mountResult = fileSystem.MountDirectory("engine", exeDir, false);
		REQUIRE(mountResult.IsOk());
		Basalt::ShaderLibrary library(nvrhiDevice, &fileSystem);
		nvrhi::ShaderHandle shader = library.Get("ShaderInteropTest.hlsl", "ShaderInteropLayoutCS", nvrhi::ShaderType::Compute);
		REQUIRE(shader != nullptr);

		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.CS = shader;
		pipelineDesc.bindingLayouts.push_back(layout);
		nvrhi::ComputePipelineHandle pipeline = nvrhiDevice->createComputePipeline(pipelineDesc);
		REQUIRE(pipeline != nullptr);

		nvrhi::CommandListParameters parameters;
		nvrhi::CommandListHandle commandList = nvrhiDevice->createCommandList(parameters);
		REQUIRE(commandList != nullptr);
		commandList->open();
		commandList->setComputeState(nvrhi::ComputeState().setPipeline(pipeline).addBindingSet(bindingSet));
		commandList->dispatch(1, 1, 1);
		commandList->close();
		nvrhiDevice->executeCommandList(commandList);
		nvrhiDevice->waitForIdle();

		// The readback: 1, 2, 3, ... in declaration order.
		void* mapped = nvrhiDevice->mapBuffer(leafBuffer, nvrhi::CpuAccessMode::Read);
		REQUIRE(mapped != nullptr);
		if (mapped != nullptr)
		{
			const float* leaves = static_cast<const float*>(mapped);
			for (uint32_t leaf = 0; leaf < totalLeaves; ++leaf)
			{
				CHECK_MESSAGE(leaves[leaf] == static_cast<float>(leaf) + 1.0f,
					"Leaf " << leaf << " is " << leaves[leaf] << ", expected " << (leaf + 1));
			}
			nvrhiDevice->unmapBuffer(leafBuffer);
		}

		device->WaitIdle();
	}
}
