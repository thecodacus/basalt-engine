#include "Basalt/Renderer/MeshGpu.h"

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/UploadContext.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace Basalt
{
	namespace
	{
		// The stream sizes of 06-Renderer.md section 6.4.1: positions are
		// RGB32_FLOAT at stride 12, the attribute stream is 36 bytes per vertex
		// and indices are uint32.
		constexpr size_t PositionStride = sizeof(glm::vec3);
		constexpr size_t AttributeStride = sizeof(VertexAttributes);
		constexpr size_t IndexStride = sizeof(uint32_t);

		static_assert(AttributeStride == 36, "VertexAttributes must stay 36 bytes (06 section 6.4.1)");

		// The debug name of a stream: the asset's own name, so a RenderDoc
		// capture of a hundred meshes is still readable (06 section 6.4.2 asks
		// for "<asset path>/Positions"; a Mesh carries a handle, not a path).
		std::string StreamName(const Mesh& mesh, const char* stream)
		{
			return AssetHandleToString(mesh.GetHandle()) + "/" + stream;
		}

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}
	} // namespace

	Result<void> MeshGpu::Validate(const Mesh& mesh)
	{
		const std::vector<glm::vec3>& positions = mesh.GetPositions();
		const std::vector<uint32_t>& indices = mesh.GetIndices();
		const uint32_t vertexCount = static_cast<uint32_t>(positions.size());

		if (vertexCount == 0)
		{
			return MakeError(ErrorCode::ValidationFailed, "a mesh needs at least one vertex");
		}

		for (uint32_t index = 0; index < positions.size(); ++index)
		{
			if (!IsFinite(positions[index]))
			{
				return MakeError(
					ErrorCode::ValidationFailed, "vertex {} of {} has a non-finite position", index, AssetHandleToString(mesh.GetHandle()));
			}
		}

		for (uint32_t index = 0; index < indices.size(); ++index)
		{
			if (indices[index] >= vertexCount)
			{
				return MakeError(ErrorCode::ValidationFailed, "index {} of {} is {} but the mesh has {} vertices", index,
					AssetHandleToString(mesh.GetHandle()), indices[index], vertexCount);
			}
		}

		for (const Submesh& submesh : mesh.GetSubmeshes())
		{
			if (submesh.IndexCount % 3 != 0)
			{
				return MakeError(ErrorCode::ValidationFailed, "submesh '{}' of {} has {} indices, which is not a triangle", submesh.Name,
					AssetHandleToString(mesh.GetHandle()), submesh.IndexCount);
			}
			const uint64_t indexEnd = static_cast<uint64_t>(submesh.IndexOffset) + submesh.IndexCount;
			if (indexEnd > indices.size())
			{
				return MakeError(ErrorCode::ValidationFailed, "submesh '{}' of {} reads indices {}..{} from a {}-index mesh", submesh.Name,
					AssetHandleToString(mesh.GetHandle()), submesh.IndexOffset, indexEnd, indices.size());
			}
			const uint64_t vertexEnd = static_cast<uint64_t>(submesh.VertexOffset) + submesh.VertexCount;
			if (vertexEnd > positions.size())
			{
				return MakeError(ErrorCode::ValidationFailed, "submesh '{}' of {} reads vertices {}..{} from a {}-vertex mesh",
					submesh.Name, AssetHandleToString(mesh.GetHandle()), submesh.VertexOffset, vertexEnd, positions.size());
			}
		}

		return {};
	}

	Result<void> MeshGpu::Upload(GraphicsDevice& device, Mesh& mesh)
	{
		if (const Result<void> valid = Validate(mesh); valid.IsError())
		{
			return MakeError(valid.GetError().Code, "{}", valid.GetError().Message);
		}

		const std::vector<glm::vec3>& positions = mesh.GetPositions();
		const std::vector<VertexAttributes>& attributes = mesh.GetAttributes();
		const std::vector<uint32_t>& indices = mesh.GetIndices();
		nvrhi::IDevice* gpu = device.GetDevice();
		const std::string assetName = AssetHandleToString(mesh.GetHandle());

		// A mesh without an attribute stream still gets the buffer, filled with
		// the defaults of VertexAttributes: the Full input layout of 06 section
		// 6.4.1 reads all three attributes, and a null binding would be a
		// validation error rather than a graceful fallback.
		std::vector<VertexAttributes> attributeData = attributes;
		if (attributeData.size() != positions.size())
		{
			BS_CORE_WARN_TAG("Renderer", "Mesh {} has {} attributes for {} vertices; the defaults are uploaded", assetName,
				attributes.size(), positions.size());
			attributeData.assign(positions.size(), VertexAttributes{});
		}

		nvrhi::BufferDesc positionDesc;
		positionDesc.byteSize = positions.size() * PositionStride;
		positionDesc.isVertexBuffer = true;
		positionDesc.initialState = nvrhi::ResourceStates::VertexBuffer;
		positionDesc.keepInitialState = true;
		positionDesc.debugName = StreamName(mesh, "Positions");

		nvrhi::BufferDesc attributeDesc = positionDesc;
		attributeDesc.byteSize = attributeData.size() * AttributeStride;
		attributeDesc.debugName = StreamName(mesh, "Attributes");

		nvrhi::BufferDesc indexDesc;
		indexDesc.byteSize = indices.size() * IndexStride;
		indexDesc.isIndexBuffer = true;
		indexDesc.initialState = nvrhi::ResourceStates::IndexBuffer;
		indexDesc.keepInitialState = true;
		indexDesc.debugName = StreamName(mesh, "Indices");

		nvrhi::BufferHandle positionBuffer;
		nvrhi::BufferHandle attributeBuffer;
		nvrhi::BufferHandle indexBuffer;
		if (positionDesc.byteSize > 0) positionBuffer = gpu->createBuffer(positionDesc);
		if (attributeDesc.byteSize > 0) attributeBuffer = gpu->createBuffer(attributeDesc);
		if (indexDesc.byteSize > 0) indexBuffer = gpu->createBuffer(indexDesc);
		if (!positionBuffer || !indexBuffer)
		{
			return MakeError(ErrorCode::DeviceError, "the GPU refused the mesh buffers of {}", assetName);
		}

		nvrhi::ICommandList* commandList = device.GetUploadCommandList();
		if (!commandList) return MakeError(ErrorCode::DeviceError, "no upload command list for {}", assetName);
		if (positionDesc.byteSize > 0)
			commandList->writeBuffer(positionBuffer.Get(), positions.data(), static_cast<size_t>(positionDesc.byteSize));
		if (attributeDesc.byteSize > 0)
			commandList->writeBuffer(attributeBuffer.Get(), attributeData.data(), static_cast<size_t>(attributeDesc.byteSize));
		if (indexDesc.byteSize > 0) commandList->writeBuffer(indexBuffer.Get(), indices.data(), static_cast<size_t>(indexDesc.byteSize));
		device.SubmitUploadCommandList();

		mesh.SetBuffers(positionBuffer.Get(), attributeBuffer.Get(), indexBuffer.Get());
		return {};
	}
} // namespace Basalt
