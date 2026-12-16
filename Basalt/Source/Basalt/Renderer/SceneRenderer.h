// SceneRenderer, docs/design/06-Renderer.md sections 6.4.5, 6.4.6 and 6.6.1.
//
// What M5.2 of 16-ImplementationPlan.md owns is pass 0: the CPU half of frame
// setup. It takes a RenderScene, culls it, sorts it, batches the identical
// draws into instances and fills RendererStats. The GPU half, which records the
// passes into one command list, lands with M5.3.
//
// Main-thread only (section 6.1.6). Every list is a member vector cleared each
// frame with its capacity kept, so a steady frame count does not allocate.

#pragma once

#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/RendererStats.h"

#include <glm/glm.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class Material;
	class Mesh;

	// One drawIndexed's worth of work: a contiguous run of instances of the
	// same submesh, material and mesh (section 6.4.6). The instances are
	// indices into SceneRenderer::GetInstances, and a batch's run is contiguous
	// because the instance data was written in sorted order.
	struct DrawBatch
	{
		uint32_t FirstInstance = 0;
		uint32_t InstanceCount = 0;
		const Mesh* Mesh = nullptr;
		const Material* Material = nullptr;
		uint32_t SubmeshIndex = 0;
	};

	class SceneRenderer
	{
	public:
		SceneRenderer() = default;

		SceneRenderer(const SceneRenderer&) = delete;
		SceneRenderer& operator=(const SceneRenderer&) = delete;

		// NOTE (M5.3): Initialize and Render arrive with the passes. Render
		// records the whole frame into one nvrhi command list.

		// Pass 0: cull, sort and batch `scene`, and fill GetStats.
		//
		// The indices returned by GetTransparentItems refer to
		// RenderScene::Meshes of the scene passed here, so that scene must
		// outlive every read; nothing is copied out of it.
		void Prepare(const RenderScene& scene);

		[[nodiscard]] const RendererStats& GetStats() const { return m_Stats; }

		// The batched Opaque and Mask items in draw order. Each is one
		// drawIndexed.
		[[nodiscard]] std::span<const DrawBatch> GetOpaqueBatches() const { return m_OpaqueBatches; }

		// The Blend items in back-to-front order, as indices into the scene's
		// Meshes. One draw each, never batched.
		[[nodiscard]] std::span<const uint32_t> GetTransparentItems() const { return m_TransparentItems; }

		// The instance matrices of the batched items, in sorted order.
		[[nodiscard]] std::span<const glm::mat4> GetInstances() const { return m_Instances; }

	private:
		// Frame-local ids, section 6.4.6: the first time a pointer is seen this
		// frame it gets the next id, counting from 0. Both maps are cleared every
		// frame along with their counter, so the ids a frame uses are always the
		// small ones and the 16-bit field never runs out in practice. Id 65535 is
		// the overflow value, which forces its item out of any batch.
		template<typename T>
		uint16_t AssignFrameId(const T* asset, std::unordered_map<const void*, uint16_t>& ids, uint32_t& nextId);

		uint16_t GetMaterialId(const Material* material) { return AssignFrameId(material, m_MaterialIds, m_NextMaterialId); }

		uint16_t GetMeshId(const Mesh* mesh) { return AssignFrameId(mesh, m_MeshIds, m_NextMeshId); }

		// The sort key of section 6.4.6.
		static uint64_t MakeSortKey(
			uint32_t alphaMode, bool mirrored, uint32_t pipelineId, uint16_t materialId, uint16_t meshId, uint32_t submeshIndex);

		// The overflow warning is logged at most once a second, so a scene that
		// genuinely exceeds the id space cannot flood the log.
		void WarnOverflowIfDue();

		uint32_t m_NextMaterialId = 0;
		uint32_t m_NextMeshId = 0;
		std::unordered_map<const void*, uint16_t> m_MaterialIds;
		std::unordered_map<const void*, uint16_t> m_MeshIds;
		// Absent until the first overflow warning, which is why it is optional
		// rather than a time_point to compare against.
		std::optional<std::chrono::steady_clock::time_point> m_LastOverflowWarn;

		// The sort scratch of section 6.4.6, one entry per surviving item. They
		// are members so that a steady frame count allocates nothing: std::sort
		// needs a contiguous container and Prepare runs every frame.
		struct SortEntry
		{
			uint32_t ItemIndex = 0;
			uint64_t SortKey = 0;
			uint16_t MaterialId = 0;
			uint16_t MeshId = 0;
		};
		struct TransparentEntry
		{
			uint32_t ItemIndex = 0;
			float Distance = 0.0f;
		};

		RendererStats m_Stats;
		std::vector<SortEntry> m_SortScratch;
		std::vector<TransparentEntry> m_TransparentScratch;
		std::vector<uint32_t> m_CulledByPick;
		std::vector<uint32_t> m_VisibleByPick;
		std::vector<DrawBatch> m_OpaqueBatches;
		std::vector<uint32_t> m_TransparentItems;
		std::vector<glm::mat4> m_Instances;
	};
}
