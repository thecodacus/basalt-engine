#include "Basalt/Renderer/SceneRenderer.h"

#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrustumCuller.h"

#include <algorithm>
#include <cmath>

namespace Basalt
{
	namespace
	{
		// The overflow id of section 6.4.6. An item that gets it is drawn
		// unbatched, so a frame with more distinct assets than the sort key can
		// hold still renders correctly, just without instancing.
		constexpr uint16_t OverflowId = 0xFFFF;

		// The field positions of the section 6.4.6 sort key.
		constexpr uint32_t AlphaModeBit = 62;
		constexpr uint32_t MirroredBit = 61;
		constexpr uint32_t PipelineIdBit = 48;
		constexpr uint32_t MaterialIdBit = 32;
		constexpr uint32_t MeshIdBit = 16;
		constexpr uint32_t PipelineIdBits = 13;
		constexpr uint32_t SubmeshIndexBits = 16;

		// The centre/half-extent form of an asset AABB (04-AssetSystem.md
		// section 4.2.2), which is what the culler's transform needs. It lives
		// here rather than beside the culler so that the culler does not have to
		// know about the asset layer.
		FrustumCulling::AABB ToCenterForm(const AABB& box)
		{
			const glm::vec3 half = (box.Max - box.Min) * 0.5f;
			return FrustumCulling::AABB{ box.Min + half, half };
		}
	}

	uint64_t SceneRenderer::MakeSortKey(
		uint32_t alphaMode, bool mirrored, uint32_t pipelineId, uint16_t materialId, uint16_t meshId, uint32_t submeshIndex)
	{
		uint64_t key = 0;
		key |= static_cast<uint64_t>(alphaMode & 0x3u) << AlphaModeBit;
		key |= static_cast<uint64_t>(mirrored ? 1u : 0u) << MirroredBit;
		key |= static_cast<uint64_t>(pipelineId & ((1u << PipelineIdBits) - 1u)) << PipelineIdBit;
		key |= static_cast<uint64_t>(materialId) << MaterialIdBit;
		key |= static_cast<uint64_t>(meshId) << MeshIdBit;
		key |= static_cast<uint64_t>(submeshIndex & ((1u << SubmeshIndexBits) - 1u));
		return key;
	}

	template<typename T>
	uint16_t SceneRenderer::AssignFrameId(const T* asset, std::unordered_map<const void*, uint16_t>& ids, uint32_t& nextId)
	{
		// A null asset cannot share a batch with anything, including the item that
		// legitimately gets id 0, so it takes the overflow value.
		if (asset == nullptr)
		{
			return OverflowId;
		}
		if (const auto found = ids.find(asset); found != ids.end())
		{
			return found->second;
		}
		const uint32_t id = nextId++;
		const uint16_t stored = id >= OverflowId ? OverflowId : static_cast<uint16_t>(id);
		ids.emplace(asset, stored);
		return stored;
	}

	void SceneRenderer::WarnOverflowIfDue()
	{
		const auto now = std::chrono::steady_clock::now();
		if (m_LastOverflowWarn.has_value() && now - *m_LastOverflowWarn < std::chrono::seconds(1))
		{
			return;
		}
		m_LastOverflowWarn = now;
		BS_CORE_WARN_TAG("Renderer", "a frame used more than {} distinct materials or meshes; the excess is drawn unbatched", OverflowId);
	}

	void SceneRenderer::Prepare(const RenderScene& scene)
	{
		m_MaterialIds.clear();
		m_MeshIds.clear();
		// The ids restart every frame, so the 16-bit fields of the sort key are
		// never exhausted by a long-running scene.
		m_NextMaterialId = 0;
		m_NextMeshId = 0;
		m_OpaqueBatches.clear();
		m_TransparentItems.clear();
		m_Instances.clear();
		m_SortScratch.clear();
		m_TransparentScratch.clear();
		m_Stats.Clear();

		m_Stats.Lights = static_cast<uint32_t>(scene.DirectionalLights.size() + scene.PointLights.size() + scene.SpotLights.size());

		const FrustumCulling::Frustum frustum = FrustumCulling::BuildFrustum(scene.Camera.Projection * scene.Camera.View);

		// PickIdToEntity keeps its placeholder at index 0, so an id is its index
		// and 0 stays "not pickable" (section 6.4.3). The two tallies let
		// CulledObjects count the entities *all* of whose submeshes were culled.
		const size_t pickCount = scene.PickIdToEntity.size();
		m_VisibleByPick.assign(pickCount, 0);
		m_CulledByPick.assign(pickCount, 0);

		bool overflowed = false;

		for (uint32_t index = 0; index < scene.Meshes.size(); ++index)
		{
			const RenderMeshItem& item = scene.Meshes[index];
			if (item.MeshAsset == nullptr || item.SubmeshIndex >= item.MeshAsset->GetSubmeshes().size())
			{
				continue;
			}
			const Submesh& submesh = item.MeshAsset->GetSubmeshes()[item.SubmeshIndex];

			// Cull against the submesh's own box rather than the whole mesh, so a
			// large mesh of which only one part is on screen still draws that part.
			const FrustumCulling::AABB worldBox = FrustumCulling::TransformAABB(ToCenterForm(submesh.LocalBounds), item.World);
			const bool pickable = item.PickId != 0 && item.PickId < pickCount;
			if (!FrustumCulling::IntersectsAABB(frustum, worldBox))
			{
				++m_Stats.CulledSubmeshes;
				if (pickable)
				{
					++m_CulledByPick[item.PickId];
				}
				continue;
			}

			++m_Stats.VisibleSubmeshes;
			if (pickable)
			{
				++m_VisibleByPick[item.PickId];
			}

			const uint32_t alphaMode =
				item.MaterialAsset != nullptr ? static_cast<uint32_t>(item.MaterialAsset->GetParameters().Alpha) : 0u;
			const uint16_t materialId = GetMaterialId(item.MaterialAsset);
			const uint16_t meshId = GetMeshId(item.MeshAsset);
			overflowed = overflowed || materialId == OverflowId || meshId == OverflowId;

			if (alphaMode == static_cast<uint32_t>(AlphaMode::Blend))
			{
				// One draw each, ordered by distance below.
				m_TransparentScratch.push_back({ index, glm::length(worldBox.Center - scene.Camera.Position) });
				continue;
			}

			// NOTE (M5.3): the key's PipelineId field is the dense id of the item's
			// forward pipeline variant, which PipelineCache hands out. Until the
			// passes exist the pipeline is identified by the material, which
			// partitions the items exactly the way the batcher groups them, so the
			// order is unchanged; M5.3 substitutes the cache's id.
			const bool mirrored = (item.Flags & MeshItemFlags::Mirrored) != 0;
			m_SortScratch.push_back(
				{ index, MakeSortKey(alphaMode, mirrored, materialId, materialId, meshId, item.SubmeshIndex), materialId, meshId });
		}

		for (size_t pick = 0; pick < pickCount; ++pick)
		{
			if (m_CulledByPick[pick] > 0 && m_VisibleByPick[pick] == 0)
			{
				++m_Stats.CulledObjects;
			}
		}
		if (overflowed)
		{
			WarnOverflowIfDue();
		}

		// Ascending, which puts Opaque (alpha mode 0) before Mask (1).
		std::sort(m_SortScratch.begin(), m_SortScratch.end(),
			[](const SortEntry& left, const SortEntry& right) { return left.SortKey < right.SortKey; });

		// Batch: a new batch starts when the mirrored flag, the material, the mesh
		// or the submesh changes (section 6.4.6). Those four are exactly the fields
		// of the key that identify an item, so two consecutive items with an equal
		// key are one batch. An overflowing item is always its own batch, because
		// its id says nothing about what it shares with its neighbour.
		m_Instances.reserve(m_SortScratch.size());
		uint64_t previousKey = 0;
		bool havePrevious = false;
		for (const SortEntry& entry : m_SortScratch)
		{
			const RenderMeshItem& item = scene.Meshes[entry.ItemIndex];
			const bool overflowedItem = entry.MaterialId == OverflowId || entry.MeshId == OverflowId;
			if (havePrevious && !overflowedItem && entry.SortKey == previousKey)
			{
				m_OpaqueBatches.back().InstanceCount += 1;
			}
			else
			{
				m_OpaqueBatches.push_back(
					DrawBatch{ static_cast<uint32_t>(m_Instances.size()), 1, item.MeshAsset, item.MaterialAsset, item.SubmeshIndex });
			}
			m_Instances.push_back(item.World);
			previousKey = entry.SortKey;
			havePrevious = true;
		}

		for (const DrawBatch& batch : m_OpaqueBatches)
		{
			const uint32_t indexCount = batch.Mesh != nullptr && batch.SubmeshIndex < batch.Mesh->GetSubmeshes().size()
				? batch.Mesh->GetSubmeshes()[batch.SubmeshIndex].IndexCount
				: 0u;
			m_Stats.Triangles += static_cast<uint64_t>(batch.InstanceCount) * (static_cast<uint64_t>(indexCount) / 3u);
		}

		m_Stats.OpaqueDrawCalls = static_cast<uint32_t>(m_OpaqueBatches.size());

		// Back to front: the farthest item first.
		std::sort(m_TransparentScratch.begin(), m_TransparentScratch.end(),
			[](const TransparentEntry& left, const TransparentEntry& right) { return left.Distance > right.Distance; });
		m_TransparentItems.reserve(m_TransparentScratch.size());
		for (const TransparentEntry& entry : m_TransparentScratch)
		{
			m_TransparentItems.push_back(entry.ItemIndex);
		}

		// DrawCalls counts every drawIndexed and draw of the main view: one per
		// batch plus one per transparent item. This is the count pass 5 and pass 7
		// will issue (section 6.6.1); when they land, Render fills the field from
		// the calls it actually records and the number is the same.
		m_Stats.DrawCalls = m_Stats.OpaqueDrawCalls + static_cast<uint32_t>(m_TransparentItems.size());
		m_Stats.Instances = static_cast<uint32_t>(m_Instances.size()) + static_cast<uint32_t>(m_TransparentItems.size());
	}
}
