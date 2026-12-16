#include "Basalt/Renderer/SceneRenderer.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrustumCuller.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace Basalt
{
	namespace
	{
		// Section 6.4.7: the instance buffer starts at 16384 instances and doubles
		// up to a million.
		constexpr uint64_t InitialInstanceBytes = 16384ull * sizeof(InstanceData);
		constexpr uint64_t MaxInstanceBytes = 1048576ull * sizeof(InstanceData);
		constexpr uint32_t MaxInstanceCount = 1048576;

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

	// Section 6.4.7: the world matrix, the inverse-transpose of its 3x3 part
	// (which is what keeps a non-uniformly scaled mesh's normals perpendicular to
	// its surface), the pick id and the flags.
	InstanceData MakeInstanceData(const RenderMeshItem& item)
	{
		InstanceData data{};
		data.World = item.World;

		glm::mat3 linear = glm::mat3(item.World);
		glm::mat3 inverseTranspose = glm::transpose(glm::inverse(linear));
		// A zero scale makes the matrix singular and the inverse all NaN. The
		// extraction of section 6.4.4 already rejects a non-finite world matrix,
		// so this is the remaining case, and falling back to the linear part
		// gives wrong normals for one degenerate object instead of NaN over
		// every pixel it touches.
		bool finite = true;
		for (int column = 0; column < 3 && finite; ++column)
		{
			for (int row = 0; row < 3 && finite; ++row)
			{
				finite = std::isfinite(inverseTranspose[column][row]);
			}
		}
		if (!finite)
		{
			inverseTranspose = linear;
		}
		data.NormalRow0 = glm::vec4(inverseTranspose[0], 0.0f);
		data.NormalRow1 = glm::vec4(inverseTranspose[1], 0.0f);
		data.NormalRow2 = glm::vec4(inverseTranspose[2], 0.0f);
		data.PickId = item.PickId;
		data.Flags = item.Flags;
		return data;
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
		m_InstanceData.clear();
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
			m_InstanceData.push_back(MakeInstanceData(item));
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
	// Section 6.14.1, plus the asset registry PrepareMaterial needs.
	SceneRenderer::SceneRenderer(GraphicsDevice& device, AssetManagerBase& assets, const SceneRendererSpecification& specification)
		: m_Device(&device),
		  m_Assets(&assets),
		  m_Specification(specification)
	{
	}

	SceneRenderer::~SceneRenderer()
	{
		// The device is idle when a renderer goes away (section 6.1.7), and
		// dropping a handle is the release: NVRHI defers the freeing until the
		// in-flight command lists that read it have finished.
		m_Framebuffer = nullptr;
		m_ViewBindingSet = nullptr;
		m_ShadowConstants = nullptr;
		m_InstanceBuffer = nullptr;
		m_ViewConstants.clear();
		m_CommandList = nullptr;
		m_Resources.Release();
	}

	void SceneRenderer::WarnNoDeviceOnce()
	{
		if (!m_NoDeviceWarned)
		{
			m_NoDeviceWarned = true;
			BS_CORE_ERROR_TAG("Renderer", "SceneRenderer '{}' has no graphics device; the frame is skipped", m_Specification.DebugName);
		}
	}

	uint32_t SceneRenderer::GetInternalWidth() const
	{
		// Section 6.6.1: the internal resolution is the output times
		// RenderSettings::RenderScale, never below 64x64. RenderScale has no
		// milestone yet (section 6.11), so until it lands the two are equal,
		// which is what RenderScale 1.0 gives.
		// NOTE (M9.8): multiply by RenderSettings::RenderScale here.
		return std::max<uint32_t>(64, m_Specification.OutputWidth);
	}

	uint32_t SceneRenderer::GetInternalHeight() const
	{
		return std::max<uint32_t>(64, m_Specification.OutputHeight);
	}

	void SceneRenderer::SetOutputSize(uint32_t width, uint32_t height)
	{
		m_Specification.OutputWidth = width;
		m_Specification.OutputHeight = height;
	}

	void SceneRenderer::EnsureFrameResources()
	{
		const uint32_t width = GetInternalWidth();
		const uint32_t height = GetInternalHeight();
		if (m_Resources.IsValid() && m_DesiredInternalWidth == width && m_DesiredInternalHeight == height)
		{
			return;
		}

		FrameResourcesSpecification specification;
		specification.DebugName = m_Specification.DebugName;
		specification.InternalWidth = width;
		specification.InternalHeight = height;
		specification.OutputWidth = m_Specification.OutputWidth;
		specification.OutputHeight = m_Specification.OutputHeight;
		specification.EnableEntityIdPass = m_Specification.EnableEntityIdPass;

		// Section 6.14.2: on a change the handles are dropped and new ones made,
		// and no WaitIdle is needed.
		m_Resources.Release();
		m_Framebuffer = nullptr;
		if (const Result<void> created = m_Resources.Create(*m_Device, specification); created.IsError())
		{
			// Section 6.16 asks for a retry at half RenderScale down to 0.5. There
			// is no RenderScale to halve yet, so the failure is reported and the
			// frame is skipped.
			// NOTE (M9.8): halve RenderScale and retry here.
			BS_CORE_ERROR_TAG("Renderer", "frame resources of '{}' could not be created", m_Specification.DebugName);
			return;
		}
		m_DesiredInternalWidth = width;
		m_DesiredInternalHeight = height;
	}

	void SceneRenderer::CreatePerFrameBuffers()
	{
		// Section 6.4.7: one volatile view-constant buffer per frame in flight,
		// so two frames in flight never write the same one.
		for (uint32_t index = 0; index < GraphicsDevice::FramesInFlight; ++index)
		{
			nvrhi::BufferDesc description;
			description.byteSize = sizeof(ViewConstants);
			description.isConstantBuffer = true;
			description.isVolatile = true;
			// Section 6.4.7: maxVersions 16.
			description.maxVersions = 16;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = std::format("{}/ViewConstants{}", m_Specification.DebugName, index);
			m_ViewConstants.push_back(m_Device->GetDevice()->createBuffer(description));
		}

		// Section 6.4.7: b1 ShadowConstants is a volatile constant buffer written
		// once per frame. Until the shadow passes land it holds zeroes, which means
		// "no shadows" to every shader that reads it; UploadFrameConstants writes it
		// on the frame's command list, because NVRHI tracks volatile writes per
		// command list and a volatile buffer may not be bound before it has been
		// written on the list that binds it.
		// NOTE (M5.4): the shadow passes fill this every frame.
		nvrhi::BufferDesc shadowConstants;
		shadowConstants.byteSize = sizeof(ShadowConstants);
		shadowConstants.isConstantBuffer = true;
		shadowConstants.isVolatile = true;
		// Section 6.4.7: maxVersions 8.
		shadowConstants.maxVersions = 8;
		shadowConstants.debugName = std::format("{}/ShadowConstants", m_Specification.DebugName);
		m_ShadowConstants = m_Device->GetDevice()->createBuffer(shadowConstants);
		if (m_ShadowConstants == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the shadow-constant buffer of '{}' could not be created", m_Specification.DebugName);
		}

		nvrhi::BufferDesc instances;
		instances.byteSize = InitialInstanceBytes;
		instances.structStride = sizeof(InstanceData);
		instances.canHaveTypedViews = true;
		instances.initialState = nvrhi::ResourceStates::Common;
		instances.keepInitialState = true;
		instances.debugName = std::format("{}/Instances", m_Specification.DebugName);
		m_InstanceBuffer = m_Device->GetDevice()->createBuffer(instances);
		m_InstanceCapacityBytes = InitialInstanceBytes;
		if (m_InstanceBuffer == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the instance buffer of '{}' could not be created", m_Specification.DebugName);
		}
	}

	void SceneRenderer::BuildViewBindingSet()
	{
		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot >= m_ViewConstants.size() || m_ViewConstants[slot] == nullptr)
		{
			return;
		}

		nvrhi::BindingSetDesc description;
		// b0 ViewConstants is the volatile per-frame buffer; b1 ShadowConstants
		// is the ordinary one, still all zeroes until the shadow passes land.
		// Their layout items differ (VolatileConstantBuffer against
		// ConstantBuffer), so binding one buffer at both is a descriptor-type
		// mismatch, not a shortcut.
		description.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_ViewConstants[slot].Get()));
		if (m_ShadowConstants != nullptr)
		{
			description.addItem(nvrhi::BindingSetItem::ConstantBuffer(1, m_ShadowConstants.Get()));
		}
		// The push-constant range the layout declares at slot 2: 8 bytes, no
		// resource. Every draw overwrites it with setPushConstants first.
		description.addItem(nvrhi::BindingSetItem::PushConstants(2, sizeof(DrawConstants)));

		if (m_InstanceBuffer != nullptr)
		{
			description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, m_InstanceBuffer.Get()));
		}

		// Everything else in set 0 binds its section 6.3.6 substitute. A pass
		// that reads one of them adds the real resource to its own set before
		// it records.
		const DummyResources& dummies = Renderer::GetDummyResources();
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, dummies.Lights.Get()));
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, dummies.ClusterLightCounts.Get()));
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, dummies.ClusterLightIndices.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(4, dummies.CascadeShadowMap.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(5, dummies.SpotShadowAtlas.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(6, dummies.PointShadowCubes.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(7, dummies.SkyPrefiltered.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(8, dummies.BrdfLut.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(9, dummies.AmbientOcclusion.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(10, dummies.SkyRadiance.Get()));
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(11, dummies.ExposureBuffer.Get()));

		const std::span<const nvrhi::SamplerHandle> samplers = Renderer::GetViewSamplers();
		for (uint32_t index = 0; index < samplers.size(); ++index)
		{
			if (samplers[index] != nullptr)
			{
				description.addItem(nvrhi::BindingSetItem::Sampler(index, samplers[index].Get()));
			}
		}

		m_ViewBindingSet = m_Device->GetDevice()->createBindingSet(description, Renderer::GetViewSetLayout());
	}

	void SceneRenderer::FillViewConstants(const RenderScene& scene)
	{
		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot >= GraphicsDevice::FramesInFlight)
		{
			return;
		}

		const glm::mat4 view = scene.Camera.View;
		const glm::mat4 projection = scene.Camera.Projection;

		ViewConstants& constants = m_ViewConstantData[slot];
		constants = ViewConstants{};
		constants.View = view;
		constants.Projection = projection;
		constants.ViewProjection = projection * view;
		constants.InverseView = glm::inverse(view);
		constants.InverseProjection = glm::inverse(projection);
		constants.InverseViewProjection = glm::inverse(constants.ViewProjection);
		constants.CameraPosition = scene.Camera.Position;
		constants.NearClip = scene.Camera.NearClip;
		constants.FarClip = scene.Camera.FarClip;
		constants.Time = static_cast<float>(std::fmod(scene.Time, 3600.0));
		constants.FrameIndex = m_Device->GetFrameIndex();

		constants.ViewportSize = glm::vec2(static_cast<float>(GetInternalWidth()), static_cast<float>(GetInternalHeight()));
		constants.InverseViewportSize = glm::vec2(1.0f) / constants.ViewportSize;
		const float tanHalfFov = glm::tan(scene.Camera.VerticalFov * 0.5f);
		constants.ViewRayScale = scene.Camera.IsOrthographic
			? glm::vec2(scene.Camera.OrthographicHeight * scene.Camera.AspectRatio, scene.Camera.OrthographicHeight) * 0.5f
			: glm::vec2(tanHalfFov * scene.Camera.AspectRatio, tanHalfFov);
		constants.DebugView = static_cast<uint32_t>(scene.DebugView);
		// The light tables, the cluster grid and the sky are written by the
		// passes that own them.
		// NOTE (M5.4): LightCount, the cluster grid fields and DirectionalLights.
		// NOTE (M6.2): SkySH, the sky rotation and PrefilteredMaxMip.
	}

	void SceneRenderer::UploadFrameConstants(nvrhi::ICommandList* commandList)
	{
		// Section 6.4.7: ViewConstants and ShadowConstants are volatile constant
		// buffers, and nvrhi tracks volatile writes per command list, so both writes
		// are recorded on the list that binds them rather than on the upload list.
		if (commandList == nullptr)
		{
			return;
		}

		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot < m_ViewConstants.size() && m_ViewConstants[slot] != nullptr)
		{
			commandList->writeBuffer(m_ViewConstants[slot].Get(), &m_ViewConstantData[slot], sizeof(ViewConstants));
		}
		if (m_ShadowConstants != nullptr)
		{
			// NOTE (M5.4): the shadow passes write the real values here.
			commandList->writeBuffer(m_ShadowConstants.Get(), &m_ShadowConstantData, sizeof(ShadowConstants));
		}
	}

	void SceneRenderer::WriteInstances()
	{
		if (m_InstanceBuffer == nullptr || m_InstanceData.empty())
		{
			return;
		}

		// Section 6.4.7: the capacity starts at 16384 instances and doubles up to
		// a million. Recreating the buffer is rare, so a steady frame count never
		// pays for it; the excess is dropped rather than silently truncated.
		const uint64_t neededBytes = static_cast<uint64_t>(m_InstanceData.size()) * sizeof(InstanceData);
		if (neededBytes > m_InstanceCapacityBytes)
		{
			if (neededBytes > MaxInstanceBytes)
			{
				const uint64_t dropped = m_InstanceData.size() - static_cast<size_t>(MaxInstanceBytes / sizeof(InstanceData));
				BS_CORE_ERROR_TAG("Renderer", "Instance limit ({}) exceeded; {} draws dropped", MaxInstanceCount, dropped);
				return;
			}
			m_InstanceCapacityBytes =
				std::min<uint64_t>(MaxInstanceBytes, std::max<uint64_t>(InitialInstanceBytes, m_InstanceCapacityBytes * 2));
			m_InstanceCapacityBytes = std::max<uint64_t>(m_InstanceCapacityBytes, neededBytes);
			nvrhi::BufferDesc description;
			description.byteSize = m_InstanceCapacityBytes;
			description.structStride = sizeof(InstanceData);
			description.canHaveTypedViews = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = std::format("{}/Instances", m_Specification.DebugName);
			description.keepInitialState = true;
			m_InstanceBuffer = m_Device->GetDevice()->createBuffer(description);
			if (m_InstanceBuffer == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the instance buffer of '{}' could not be grown", m_Specification.DebugName);
				m_InstanceCapacityBytes = 0;
				return;
			}
		}

		nvrhi::ICommandList* uploads = m_Device->GetUploadCommandList();
		if (uploads == nullptr)
		{
			return;
		}
		uploads->beginTrackingBufferState(m_InstanceBuffer.Get(), nvrhi::ResourceStates::Common);
		uploads->writeBuffer(m_InstanceBuffer.Get(), m_InstanceData.data(), neededBytes);
	}

	nvrhi::GraphicsPipelineHandle SceneRenderer::GetDepthPrepassPipeline(uint32_t alphaMode, bool doubleSided)
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// The file name carries no extension: ShaderLibrary::Get looks up
		// engine://Shaders/<file>_<entry>.spirv.
		constexpr std::string_view file = "DepthPrepass";
		const ShaderDefine alphaModeDefine{ .Name = "ALPHA_MODE", .Value = static_cast<int32_t>(alphaMode) };
		const std::vector<ShaderDefine> defines{ alphaModeDefine };
		nvrhi::ShaderHandle vertexShader = shaders->Get(file, "DepthVS", nvrhi::ShaderType::Vertex, defines);
		nvrhi::ShaderHandle pixelShader = shaders->Get(file, "DepthPS", nvrhi::ShaderType::Pixel, defines);
		// Section 6.16: a missing blob skips the pass. Renderer::Initialize has
		// already made a missing prepass fatal, so what is left is the
		// pipeline-creation-failure case, which the cache logs once per key.
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RG16_SNORM);
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		nvrhi::RenderState state;
		// Reversed-Z (section 6.1.1): the clear value 0.0 is the far plane and
		// "closer" means "larger", so a fragment passes when it is greater.
		state.depthStencilState.setDepthTestEnable(true);
		state.depthStencilState.setDepthWriteEnable(true);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Greater);
		// Section 6.5.1: a double-sided material draws both faces, which is what
		// section 6.6.3's "cull per material" asks for.
		state.rasterState.setCullMode(doubleSided ? nvrhi::RasterCullMode::None : nvrhi::RasterCullMode::Back);
		// CCW front faces (section 6.1.3), as in the orientation test.
		state.rasterState.setFrontCounterClockwise(true);

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = Renderer::GetFullLayout();
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		key.BindingLayouts = { Renderer::GetViewSetLayout(), Renderer::GetMaterialSetLayout() };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	nvrhi::IFramebuffer* SceneRenderer::GetPrepassFramebuffer()
	{
		if (m_Framebuffer)
		{
			return m_Framebuffer.Get();
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(m_Resources.GetNormals());
		description.setDepthAttachment(m_Resources.GetDepth());
		m_Framebuffer = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_Framebuffer)
		{
			BS_CORE_ERROR_TAG("Renderer", "the prepass framebuffer of '{}' could not be created", m_Specification.DebugName);
			return nullptr;
		}
		return m_Framebuffer.Get();
	}

	uint32_t SceneRenderer::RenderDepthPrepass(nvrhi::ICommandList* commandList)
	{
		nvrhi::IFramebuffer* framebuffer = GetPrepassFramebuffer();
		if (framebuffer == nullptr)
		{
			return 0;
		}

		const float width = static_cast<float>(GetInternalWidth());
		const float height = static_cast<float>(GetInternalHeight());
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		// Section 6.6.2: pass 2 starts by clearing Depth to 0.0 (the reversed-Z
		// far value) and Normals to (0, 0). Both attachments are fully overwritten
		// by the end of the pass, so the command list declares them Common first:
		// nvrhi tracks resource states per command list, and a fresh frame has no
		// recorded state for them.
		const nvrhi::TextureSubresourceSet entire{};
		commandList->beginTrackingTextureState(m_Resources.GetDepth(), entire, nvrhi::ResourceStates::Common);
		commandList->beginTrackingTextureState(m_Resources.GetNormals(), entire, nvrhi::ResourceStates::Common);
		commandList->clearDepthStencilTexture(m_Resources.GetDepth(), entire, true, 0.0f, false, 0);
		commandList->clearTextureFloat(m_Resources.GetNormals(), entire, { 0.0f, 0.0f, 0.0f, 0.0f });

		uint32_t draws = 0;
		for (const DrawBatch& batch : m_OpaqueBatches)
		{
			const Material* material = batch.Material;
			const Mesh* mesh = batch.Mesh;
			if (material == nullptr || mesh == nullptr || batch.SubmeshIndex >= mesh->GetSubmeshes().size())
			{
				continue;
			}
			const AlphaMode alpha = material->GetParameters().Alpha;
			// Section 6.5.1: Blend items are drawn by the transparency pass, not
			// here. Nothing reaches this loop with Blend today, because Prepare
			// sorts them out, and the check keeps it true if that changes.
			if (alpha == AlphaMode::Blend)
			{
				continue;
			}
			const bool doubleSided = material->GetParameters().DoubleSided;

			nvrhi::GraphicsPipelineHandle pipeline = GetDepthPrepassPipeline(alpha == AlphaMode::Mask ? 1u : 0u, doubleSided);
			if (pipeline == nullptr)
			{
				continue;
			}

			MaterialRenderData* renderData = Renderer::PrepareMaterial(*m_Device, *material, *m_Assets);
			if (renderData == nullptr || renderData->BindingSet == nullptr)
			{
				continue;
			}

			const Submesh& submesh = mesh->GetSubmeshes()[batch.SubmeshIndex];

			nvrhi::GraphicsState state;
			state.setPipeline(pipeline);
			state.setFramebuffer(framebuffer);
			state.setViewport(viewport);
			state.addBindingSet(m_ViewBindingSet);
			state.addBindingSet(renderData->BindingSet);

			// The two streams of section 6.4.1. The stride is in the input
			// layout, not here.
			nvrhi::VertexBufferBinding positions;
			positions.setBuffer(mesh->GetPositionBuffer());
			positions.setSlot(0);
			positions.setOffset(0);
			state.addVertexBuffer(positions);

			nvrhi::VertexBufferBinding attributes;
			attributes.setBuffer(mesh->GetAttributeBuffer());
			attributes.setSlot(1);
			attributes.setOffset(0);
			state.addVertexBuffer(attributes);

			nvrhi::IndexBufferBinding indices;
			indices.setBuffer(mesh->GetIndexBuffer());
			indices.setFormat(nvrhi::Format::R32_UINT);
			indices.setOffset(0);
			state.setIndexBuffer(indices);

			commandList->setGraphicsState(state);

			DrawConstants drawConstants{};
			drawConstants.InstanceOffset = batch.FirstInstance;
			drawConstants.DrawFlags = doubleSided ? 1u : 0u;
			commandList->setPushConstants(&drawConstants, sizeof(drawConstants));

			// Section 6.3.6: startInstance is always 0, so the shader's
			// SV_InstanceID is the instance index within the batch and the
			// buffer offset comes from DrawConstants::InstanceOffset instead.
			// nvrhi::DrawArguments::vertexCount is the *index* count here,
			// because the Vulkan backend's first parameter is the index count.
			commandList->drawIndexed(nvrhi::DrawArguments()
										 .setVertexCount(submesh.IndexCount)
										 .setInstanceCount(batch.InstanceCount)
										 .setStartIndexLocation(submesh.IndexOffset));
			++draws;
		}
		return draws;
	}

	nvrhi::ITexture* SceneRenderer::GetDepth() const
	{
		return m_Resources.GetDepth();
	}

	void SceneRenderer::Render(const RenderScene& scene)
	{
		if (m_Device == nullptr || m_Assets == nullptr)
		{
			// The CPU half still runs, so the statistics of a renderer with no
			// device stay meaningful.
			Prepare(scene);
			WarnNoDeviceOnce();
			return;
		}

		EnsureFrameResources();
		if (!m_Resources.IsValid())
		{
			Prepare(scene);
			return;
		}
		if (m_ViewConstants.empty())
		{
			CreatePerFrameBuffers();
		}

		Prepare(scene);
		FillViewConstants(scene);
		WriteInstances();
		// Section 6.4.7: the instance records land on the GPU before any pass
		// reads them, so the upload list is closed and submitted here rather than
		// at the end of the frame.
		m_Device->SubmitUploadCommandList();
		BuildViewBindingSet();

		if (m_CommandList == nullptr)
		{
			m_CommandList = m_Device->GetDevice()->createCommandList();
			if (m_CommandList == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the command list of '{}' could not be created", m_Specification.DebugName);
				return;
			}
		}

		nvrhi::ICommandList* commandList = m_CommandList;
		commandList->open();

		UploadFrameConstants(commandList);

		// Pass 2: the depth/normal prepass (section 6.6.3). Passes 3 to 11 arrive
		// with M5.4 to M5.7 and join this one command list.
		const uint32_t drawn = RenderDepthPrepass(commandList);

		commandList->close();
		m_Device->GetDevice()->executeCommandList(commandList);

		// Section 6.15 counts drawIndexed calls. Pass 2 is the only pass so far,
		// so its count is the frame's; when the rest land, this becomes the sum
		// over the passes that ran.
		m_Stats.DrawCalls = drawn;
	}
} // namespace Basalt
