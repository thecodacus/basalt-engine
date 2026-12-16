// Mesh, docs/design/04-AssetSystem.md section 4.2.2.
//
// A mesh keeps its CPU positions and indices for the whole life of the object:
// physics mesh shapes and the edit-mode raycast test read them every time they
// run, and re-uploading from the GPU is not an option. The GPU buffers are
// separate streams (positions, vertex attributes, indices) so a mesh can be
// drawn without touching the CPU copies.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Basalt
{
	// Axis-aligned bounds in metres, mesh space (section 4.2.2).
	struct AABB
	{
		glm::vec3 Min{ 0.0f };
		glm::vec3 Max{ 0.0f };
	};

	// The GPU attribute stream, 36 bytes per vertex, matching the renderer's
	// Attributes layout (06-Renderer.md section 6.4).
	struct VertexAttributes
	{
		glm::vec3 Normal{ 0.0f, 0.0f, 1.0f };        // offset 0, 12 bytes
		glm::vec4 Tangent{ 0.0f, 0.0f, 0.0f, 1.0f }; // offset 12, 16 bytes; w is the bitangent sign
		glm::vec2 UV0{ 0.0f };                       // offset 28, 8 bytes; (0,0) is the image's top-left
	};

	struct Submesh
	{
		uint32_t IndexOffset = 0;
		uint32_t IndexCount = 0; // a multiple of 3
		uint32_t VertexOffset = 0;
		uint32_t VertexCount = 0;
		AABB LocalBounds;
		std::string Name; // "<meshName>_<primitiveIndex>"
	};

	class Mesh : public Asset
	{
	public:
		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::Mesh; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::Mesh, "Mesh::ReplaceContents needs a Mesh");
			const Mesh& other = static_cast<const Mesh&>(source);
			m_Submeshes = other.m_Submeshes;
			m_DefaultMaterials = other.m_DefaultMaterials;
			m_Bounds = other.m_Bounds;
			m_Positions = other.m_Positions;
			m_Indices = other.m_Indices;
			m_Attributes = other.m_Attributes;
			m_PositionBuffer = other.m_PositionBuffer;
			m_AttributeBuffer = other.m_AttributeBuffer;
			m_IndexBuffer = other.m_IndexBuffer;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::Mesh; }

		[[nodiscard]] const std::vector<Submesh>& GetSubmeshes() const { return m_Submeshes; }
		[[nodiscard]] const std::vector<AssetHandle>& GetDefaultMaterials() const { return m_DefaultMaterials; }
		[[nodiscard]] const AABB& GetBounds() const { return m_Bounds; }
		[[nodiscard]] const std::vector<glm::vec3>& GetPositions() const { return m_Positions; }
		[[nodiscard]] const std::vector<uint32_t>& GetIndices() const { return m_Indices; }
		[[nodiscard]] const std::vector<VertexAttributes>& GetAttributes() const { return m_Attributes; }

		// Null until the buffers are uploaded (section 4.2.2).
		[[nodiscard]] nvrhi::IBuffer* GetPositionBuffer() const { return m_PositionBuffer; }
		[[nodiscard]] nvrhi::IBuffer* GetAttributeBuffer() const { return m_AttributeBuffer; }
		[[nodiscard]] nvrhi::IBuffer* GetIndexBuffer() const { return m_IndexBuffer; }

		// Filled by AssetSerializer, the importers and BuiltinAssets. Setting
		// the CPU data also recomputes Bounds as the union of the submeshes.
		void SetData(std::vector<glm::vec3> positions, std::vector<VertexAttributes> attributes, std::vector<uint32_t> indices,
			std::vector<Submesh> submeshes, std::vector<AssetHandle> defaultMaterials)
		{
			m_Positions = std::move(positions);
			m_Attributes = std::move(attributes);
			m_Indices = std::move(indices);
			m_Submeshes = std::move(submeshes);
			m_DefaultMaterials = std::move(defaultMaterials);
			RecomputeBounds();
		}

		// The union of the submesh bounds, and the zero AABB for an empty mesh.
		// The first submesh seeds it: starting from zero would pull the union
		// towards the origin, which is wrong for a mesh that never crosses it.
		void RecomputeBounds()
		{
			if (m_Submeshes.empty())
			{
				m_Bounds = AABB{};
				return;
			}
			m_Bounds.Min = m_Submeshes.front().LocalBounds.Min;
			m_Bounds.Max = m_Submeshes.front().LocalBounds.Max;
			for (size_t index = 1; index < m_Submeshes.size(); ++index)
			{
				const Submesh& submesh = m_Submeshes[index];
				m_Bounds.Min = glm::min(m_Bounds.Min, submesh.LocalBounds.Min);
				m_Bounds.Max = glm::max(m_Bounds.Max, submesh.LocalBounds.Max);
			}
		}

		// The GPU buffers are uploaded by MeshGpu::Upload
		// (06-Renderer.md section 6.4.2), which keeps the buffers alive through
		// these handles. A mesh with no device carries its CPU data only, so
		// physics and raycasts work without one.
		void SetBuffers(nvrhi::IBuffer* positions, nvrhi::IBuffer* attributes, nvrhi::IBuffer* indices)
		{
			m_PositionBuffer = positions;
			m_AttributeBuffer = attributes;
			m_IndexBuffer = indices;
		}

	private:
		std::vector<Submesh> m_Submeshes;
		std::vector<AssetHandle> m_DefaultMaterials;
		AABB m_Bounds;
		std::vector<glm::vec3> m_Positions;
		std::vector<uint32_t> m_Indices;
		std::vector<VertexAttributes> m_Attributes;
		nvrhi::BufferHandle m_PositionBuffer;
		nvrhi::BufferHandle m_AttributeBuffer;
		nvrhi::BufferHandle m_IndexBuffer;
	};
}
