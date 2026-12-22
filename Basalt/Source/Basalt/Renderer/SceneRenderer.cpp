#include "Basalt/Renderer/SceneRenderer.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/EnvironmentMap.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/Cascades.h"
#include "Basalt/Renderer/FrustumCuller.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Basalt/Renderer/SpotShadows.h"
#include "Basalt/Renderer/TextLayout.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace Basalt
{
	namespace
	{
		// The indices of LinearClamp and PointClamp among the four set-0 samplers of
		// GetViewSamplers().
		constexpr uint32_t LinearClampSampler = 0;
		constexpr uint32_t PointClampSampler = 2;

		// Section 6.10.3's fixed luminance range and percentile cuts. They are not
		// settings: they are the constants the histogram's bin edges and the
		// adaptation's cuts are defined against, and a scene cannot change them.
		constexpr float MinLog2LuminanceFloor = -10.0f;
		constexpr float LuminanceRangeLog2 = 30.0f;
		constexpr float PercentileLow = 0.5f;
		constexpr float PercentileHigh = 0.95f;

		// Section 6.4.7: the instance buffer starts at 16384 instances and doubles
		// up to a million.
		constexpr uint64_t InitialInstanceBytes = 16384ull * sizeof(InstanceData);
		constexpr uint64_t MaxInstanceBytes = 1048576ull * sizeof(InstanceData);

		// Section 6.6.4: the cluster depth slices are logarithmic only up to this
		// distance, because beyond it a screen-space tile covers so much world
		// that finer slices buy nothing.
		constexpr float ClusterFarClipMetres = 500.0f;
		// A quarter turn, the angle above which a spot cone's bounding sphere
		// switches to the Wronski 2017 wide-cone form.
		constexpr float QuarterTurn = 0.78539816339744830961f;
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

	void SceneRenderer::BeginOverlayFrame()
	{
		const float scale = m_Overlay.GetContentScale();
		const float divisor = scale > 0.0f ? scale : 1.0f;
		m_Overlay.BeginFrame(
			{ static_cast<float>(m_Specification.OutputWidth) / divisor, static_cast<float>(m_Specification.OutputHeight) / divisor },
			scale);
		m_OverlayBegunThisFrame = true;
	}

	void SceneRenderer::Prepare(const RenderScene& scene)
	{
		// Section 6.13.3's "BeginFrame is called by the SceneRenderer": a frame that
		// did not begin elsewhere begins here, with a scale of one when nobody said.
		if (!m_OverlayBegunThisFrame)
		{
			BeginOverlayFrame();
		}
		m_OverlayBegunThisFrame = false;

		// Section 6.13.3's order of submission: the scene's screen-space text goes in
		// by entity creation index, so two TextComponents keep their order even if the
		// scene's iteration order changes.
		if (!scene.ScreenTexts.empty())
		{
			std::vector<const RenderScreenText*> texts;
			texts.reserve(scene.ScreenTexts.size());
			for (const RenderScreenText& text : scene.ScreenTexts)
			{
				texts.push_back(&text);
			}
			std::sort(texts.begin(), texts.end(),
				[](const RenderScreenText* left, const RenderScreenText* right) { return left->CreationIndex < right->CreationIndex; });

			for (const RenderScreenText* text : texts)
			{
				if (text->FontAsset == nullptr || text->Text.empty()) continue;
				const glm::vec2 position = TextLayout::PlaceBlock(text->Anchor, m_Overlay.GetLogicalSize(), { 0.0f, 0.0f }, text->Offset);
				m_Overlay.DrawText(text->Text, position, text->Size, text->Color, *text->FontAsset, text->Alignment);
			}
		}

		// Section 6.13.5's world text is built from the same extracted list the
		// transparent pass reads, and sorted back to front inside the renderer. The
		// billboard basis comes from this frame's camera, so it is set before the
		// quads are laid out rather than when the pass is recorded -- a basis that
		// was still zero on the frame's first render would put every vertex at NaN.
		// A view matrix's *rows* are the camera's right, up and backward axes.
		const glm::mat4 view = scene.Camera.View;
		// The exposure is the previous frames' result here too, exactly as the clear
		// colour of 6.10.6 uses it: the text is one frame behind the sky at worst.
		const float exposure = m_Exposure > 0.0f ? m_Exposure : 1.0f;
		m_WorldText.SetCamera(scene.Camera.Position, glm::normalize(glm::vec3(view[0][0], view[1][0], view[2][0])),
			glm::normalize(glm::vec3(view[0][1], view[1][1], view[2][1])), scene.Camera.Projection * view, 1.0f / exposure);
		m_WorldText.Submit(scene);

		m_MaterialIds.clear();
		m_MeshIds.clear();
		// The ids restart every frame, so the 16-bit fields of the sort key are
		// never exhausted by a long-running scene.
		m_NextMaterialId = 0;
		m_NextMeshId = 0;
		m_OpaqueBatches.clear();
		m_TransparentItems.clear();
		m_TransparentBatches.clear();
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
				m_OpaqueBatches.push_back(DrawBatch{ static_cast<uint32_t>(m_Instances.size()), 1, item.MeshAsset, item.MaterialAsset,
					item.SubmeshIndex, (item.Flags & MeshItemFlags::Mirrored) != 0, (item.Flags & MeshItemFlags::CastShadows) != 0 });
			}
			m_Instances.push_back(item.World);
			m_InstanceData.push_back(MakeInstanceData(item));
			previousKey = entry.SortKey;
			havePrevious = true;
		}

		for (const DrawBatch& batch : m_OpaqueBatches)
		{
			const uint32_t indexCount = batch.MeshAsset != nullptr && batch.MeshAsset->GetSubmeshes().size() > batch.SubmeshIndex
				? batch.MeshAsset->GetSubmeshes()[batch.SubmeshIndex].IndexCount
				: 0u;
			m_Stats.Triangles += static_cast<uint64_t>(batch.InstanceCount) * (static_cast<uint64_t>(indexCount) / 3u);
		}

		m_Stats.OpaqueDrawCalls = static_cast<uint32_t>(m_OpaqueBatches.size());

		// Back to front: the farthest item first (section 6.4.6).
		std::sort(m_TransparentScratch.begin(), m_TransparentScratch.end(),
			[](const TransparentEntry& left, const TransparentEntry& right) { return left.Distance > right.Distance; });
		m_TransparentItems.reserve(m_TransparentScratch.size());
		m_TransparentBatches.reserve(m_TransparentScratch.size());
		for (const TransparentEntry& entry : m_TransparentScratch)
		{
			const RenderMeshItem& item = scene.Meshes[entry.ItemIndex];
			m_TransparentItems.push_back(entry.ItemIndex);
			// Section 6.6.7: one draw per item, never batched, so each is a batch of
			// one instance. Its instance is appended after every opaque one, which is
			// what lets pass 7 draw out of the same uploaded buffer as pass 5.
			m_TransparentBatches.push_back(DrawBatch{ static_cast<uint32_t>(m_Instances.size()), 1, item.MeshAsset, item.MaterialAsset,
				item.SubmeshIndex, (item.Flags & MeshItemFlags::Mirrored) != 0, (item.Flags & MeshItemFlags::CastShadows) != 0 });
			m_Instances.push_back(item.World);
			m_InstanceData.push_back(MakeInstanceData(item));
		}

		// DrawCalls counts every drawIndexed and draw of the main view: one per
		// batch plus one per transparent item, which is what passes 5 and 7 issue
		// (section 6.6.1). Render refills the field from the calls it records.
		m_Stats.DrawCalls = m_Stats.OpaqueDrawCalls + static_cast<uint32_t>(m_TransparentBatches.size());
		m_Stats.Instances = static_cast<uint32_t>(m_Instances.size());
	}
	// Section 6.14.1, plus the asset registry PrepareMaterial needs.
	SceneRenderer::SceneRenderer(GraphicsDevice& device, AssetManagerBase& assets, const SceneRendererSpecification& specification)
		: m_Device(&device),
		  m_Assets(&assets),
		  m_Specification(specification)
	{
		// Section 6.6.8: the debug renderer draws through the device, which the
		// SceneRenderer owns for its lifetime.
		m_Debug.SetDevice(device.GetDevice());
		// Section 6.13.3's pass 13 draws with the same shader library and pipeline
		// cache the rest of the frame uses.
		m_Overlay.Initialize(device.GetDevice(), Renderer::GetShaderLibrary(), Renderer::GetPipelineCache());
		m_WorldText.Initialize(device.GetDevice(), Renderer::GetShaderLibrary(), Renderer::GetPipelineCache());
	}

	SceneRenderer::~SceneRenderer()
	{
		// The device is idle when a renderer goes away (section 6.1.7), and
		// dropping a handle is the release: NVRHI defers the freeing until the
		// in-flight command lists that read it have finished.
		ReleaseFramebuffers();
		m_ViewBindingSet = nullptr;
		m_ShadowViewBindingSet = nullptr;
		m_ShadowConstants = nullptr;
		m_ShadowViewConstants = nullptr;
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

	void SceneRenderer::SetQuality(FrameQuality quality)
	{
		m_Specification.Quality = quality;
	}

	FrameQuality SceneRenderer::GetQuality() const
	{
		return m_ResourcesQuality;
	}

	void SceneRenderer::ReleaseFramebuffers()
	{
		// Section 6.14.2: a framebuffer is a binding of named textures, so it belongs
		// to the set of textures it was built from and dies with it. Every one of them
		// is rebuilt on demand by the pass that needs it.
		m_Framebuffer = nullptr;
		m_ForwardFramebuffer = nullptr;
		m_TonemapFramebuffer = nullptr;
		m_OutputFramebuffer = nullptr;
		m_CascadeFramebuffers.fill(nullptr);
		m_SpotAtlasFramebuffer = nullptr;
		m_PointShadowFramebuffers.fill(nullptr);
	}

	RenderPassHook* SceneRenderer::AddPassHook(PassHookPoint point, Scope<RenderPassHook> hook)
	{
		if (hook == nullptr)
		{
			return nullptr;
		}
		RenderPassHook* registered = hook.get();
		const auto index = static_cast<size_t>(point);
		if (index >= m_PassHooks.size())
		{
			BS_CORE_ERROR_TAG("Renderer", "a pass hook was registered at a point that does not exist");
			return nullptr;
		}
		if (point == PassHookPoint::Overlay)
		{
			// Section 6.6.1's Overlay pass belongs to the debug renderer, which has not
			// landed yet, so a hook registered there would never run. Saying so beats
			// registering something that silently does nothing.
			BS_CORE_WARN_TAG("Renderer", "the Overlay pass hook point does not run yet; the hook is registered but never called");
		}
		m_PassHooks[index].push_back(std::move(hook));
		return registered;
	}

	void SceneRenderer::SetEntityIdPassEnabled(bool enabled)
	{
		if (m_Specification.EnableEntityIdPass == enabled)
		{
			return;
		}
		// Section 6.6.10: the flag is one of the four values EnsureFrameResources
		// compares, so setting it recreates the frame textures and the entity ID target
		// arrives or goes with them.
		m_Specification.EnableEntityIdPass = enabled;
		EnsureFrameResources();
	}

	void SceneRenderer::RunPassHooks(PassHookPoint point, nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		const auto index = static_cast<size_t>(point);
		if (index >= m_PassHooks.size() || m_PassHooks[index].empty())
		{
			return;
		}

		RenderContext context;
		context.Device = m_Device->GetDevice();
		context.Scene = &scene;
		context.Resources = &m_Resources;
		context.ViewBindingSet = m_ViewBindingSet.Get();
		context.OpaqueBatches = m_OpaqueBatches;
		context.TransparentBatches = m_TransparentBatches;
		context.InternalSize = glm::uvec2{ GetInternalWidth(), GetInternalHeight() };
		context.OutputSize = glm::uvec2{ m_Specification.OutputWidth, m_Specification.OutputHeight };
		context.RecordBatch = [this](nvrhi::ICommandList* list, nvrhi::GraphicsPipelineHandle pipeline, nvrhi::IFramebuffer* framebuffer,
								  const nvrhi::ViewportState& viewport, const DrawBatch& batch, bool doubleSided)
		{ return RecordBatchDraw(list, pipeline, framebuffer, viewport, batch, doubleSided); };

		// The pointers are copied out first: a hook that registers another hook is
		// mutating the container the loop would be walking.
		std::vector<RenderPassHook*> hooks;
		hooks.reserve(m_PassHooks[index].size());
		for (const Scope<RenderPassHook>& hook : m_PassHooks[index])
		{
			hooks.push_back(hook.get());
		}
		for (RenderPassHook* hook : hooks)
		{
			// Section 6.6.1: a hook's row of the pass table uses the hook's name for its
			// marker, which is what RenderDoc, the device-lost breadcrumb and the
			// statistics of a frame all key on. The renderer records it rather than the
			// hook, because the marker belongs to the list the renderer owns.
			const char* name = hook->GetName() != nullptr ? hook->GetName() : "PassHook";
			commandList->beginMarker(name);
			const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, name);
			hook->Execute(commandList, context);
			EndPassTimer(commandList, timer);
			commandList->endMarker();
		}
	}

	void SceneRenderer::EnsureFrameResources()
	{
		const uint32_t width = GetInternalWidth();
		const uint32_t height = GetInternalHeight();
		// Section 6.14.2: the set is compared against the four values it was created
		// with. The shadow maps are sized by the preset rather than by the window, so
		// a quality change recreates them too.
		// Section 6.6.1 floors the internal resolution at 64x64, so two output sizes can
		// share one internal size -- a 16x16 capture and a 64x48 one both ask for 64x64
		// internally while their Output targets differ. Comparing the internal size alone
		// would then keep the first set's Output, and the pass that draws the second size
		// into it writes outside the image it binds. The output size is therefore part of
		// the comparison as well. The output size is read from the set itself rather than
		// from a copy kept beside the internal one, which §6.6.1's floor makes ambiguous.
		if (m_Resources.IsValid() && m_DesiredInternalWidth == width && m_DesiredInternalHeight == height &&
			m_Resources.GetOutputWidth() == m_Specification.OutputWidth && m_Resources.GetOutputHeight() == m_Specification.OutputHeight &&
			m_ResourcesQuality == m_Specification.Quality && m_Resources.IsEntityIdPassEnabled() == m_Specification.EnableEntityIdPass)
		{
			return;
		}

		// Only a change is a resize: the first creation has nothing to rebuild, and a
		// hook registered after it builds its own targets on its first Execute.
		const bool replacedExistingSet = m_Resources.IsValid();

		FrameResourcesSpecification specification;
		specification.DebugName = m_Specification.DebugName;
		specification.InternalWidth = width;
		specification.InternalHeight = height;
		specification.OutputWidth = m_Specification.OutputWidth;
		specification.OutputHeight = m_Specification.OutputHeight;
		specification.EnableEntityIdPass = m_Specification.EnableEntityIdPass;
		specification.Quality = m_Specification.Quality;

		// Section 6.14.2: on a change the handles are dropped and new ones made,
		// and no WaitIdle is needed.
		m_Resources.Release();
		// Every framebuffer of the table goes with it. A framebuffer binds the
		// textures it was built from, so one that survived would keep drawing the
		// frame into the textures of the set that was just released -- which is a
		// silent wrong image, not a crash, because NVRHI keeps a released texture
		// alive until the command lists using it finish.
		ReleaseFramebuffers();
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
		m_ResourcesQuality = m_Specification.Quality;

		// Section 6.6.10: a hook that owns render targets of the frame textures owns
		// framebuffers, and a framebuffer binds the textures it was built from -- the
		// ones that were just replaced. Every hook is told, so the editor's icon, grid,
		// entity-id and outline passes draw into the new set instead of the released one.
		if (replacedExistingSet)
		{
			for (const std::vector<Scope<RenderPassHook>>& row : m_PassHooks)
			{
				for (const Scope<RenderPassHook>& hook : row)
				{
					if (hook != nullptr) hook->OnResize(width, height, m_Specification.OutputWidth, m_Specification.OutputHeight);
				}
			}
		}
		// Section 6.10.3: the exposure snaps after a resize. The buffers survive one
		// -- they do not depend on the resolution -- but a frame's histogram is of
		// the old resolution's sample count, and a scene that just changed size
		// deserves the new one's exposure at once rather than an adaptation to it.
		m_ExposureResetPending = true;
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

		// Section 6.4.7: b3 ShadowViewConstants is a volatile constant buffer written
		// before every shadow view -- up to 4 cascades, 16 spot tiles and 24 cube
		// faces, times 2 frames in flight, which is where maxVersions 128 comes from.
		nvrhi::BufferDesc shadowViewConstants;
		shadowViewConstants.byteSize = sizeof(ShadowViewConstants);
		shadowViewConstants.isConstantBuffer = true;
		shadowViewConstants.isVolatile = true;
		shadowViewConstants.maxVersions = 128;
		shadowViewConstants.debugName = std::format("{}/ShadowViewConstants", m_Specification.DebugName);
		m_ShadowViewConstants = m_Device->GetDevice()->createBuffer(shadowViewConstants);
		if (m_ShadowViewConstants == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the shadow-view constant buffer of '{}' could not be created", m_Specification.DebugName);
		}

		// Section 6.4.7: b1 ShadowConstants is a volatile constant buffer written
		// once per frame. FitShadowCascades fills its directional rows,
		// LayoutSpotShadowMaps the spot ones and LayoutPointShadowMaps the point ones,
		// and every row is written whether or not its kind of light is in the frame.
		// UploadFrameConstants writes it on
		// the frame's command list, because NVRHI tracks volatile writes per command
		// list and a volatile buffer may not be bound before it has been written on
		// the list that binds it.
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

		// Section 6.9's b0 GTAOConstants: one volatile constant buffer written once
		// per frame, on the frame's command list, by RenderAmbientOcclusion.
		nvrhi::BufferDesc aoConstants;
		aoConstants.byteSize = sizeof(GTAOConstants);
		aoConstants.isConstantBuffer = true;
		aoConstants.isVolatile = true;
		// Section 6.4.7: per-pass compute constants, 16. Pass 4 writes this buffer
		// once per dispatch rather than once per frame -- five prefilter levels and
		// two denoise passes, seven writes -- because MipLevel and DenoiseStride are
		// per-dispatch.
		aoConstants.maxVersions = 16;
		aoConstants.debugName = std::format("{}/GTAOConstants", m_Specification.DebugName);
		m_AoConstants = m_Device->GetDevice()->createBuffer(aoConstants);
		if (m_AoConstants == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the AO constant buffer of '{}' could not be created", m_Specification.DebugName);
		}

		// Section 6.10.2's b0 BloomConstants: one volatile constant buffer written
		// once per dispatch, like pass 4's, because the source and destination sizes
		// change at every level of the chain.
		nvrhi::BufferDesc bloomConstants;
		bloomConstants.byteSize = sizeof(BloomConstants);
		bloomConstants.isConstantBuffer = true;
		bloomConstants.isVolatile = true;
		// Section 6.4.7: 2L - 1 writes a frame, 11 at the deepest chain, and two
		// frames in flight keep 22 of them live at once -- so 32, not the 16 a pass
		// with fewer dispatches gets.
		bloomConstants.maxVersions = 32;
		bloomConstants.debugName = std::format("{}/BloomConstants", m_Specification.DebugName);
		m_BloomConstants = m_Device->GetDevice()->createBuffer(bloomConstants);
		if (m_BloomConstants == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the bloom-constant buffer of '{}' could not be created", m_Specification.DebugName);
		}

		// Section 6.10.4's b0 for the post chain: the tonemap's four fields and then
		// section 6.10.7's two, written once per frame on the frame's command list.
		// It replaces MaterialConstants for a post pass, which reads a texture and
		// no material.
		nvrhi::BufferDesc postConstants;
		postConstants.byteSize = sizeof(PostPassConstants);
		postConstants.isConstantBuffer = true;
		postConstants.isVolatile = true;
		postConstants.maxVersions = 16;
		postConstants.debugName = std::format("{}/PostConstants", m_Specification.DebugName);
		m_PostConstants = m_Device->GetDevice()->createBuffer(postConstants);
		if (m_PostConstants == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the post-constant buffer of '{}' could not be created", m_Specification.DebugName);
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

	nvrhi::ITexture* SceneRenderer::GetBloomLevel(uint32_t level) const
	{
		return m_Resources.GetBloomLevel(level);
	}

	nvrhi::ITexture* SceneRenderer::GetAmbientOcclusion() const
	{
		return m_Resources.GetAmbientOcclusion();
	}

	glm::uvec2 SceneRenderer::GetAmbientOcclusionResolution() const
	{
		return GetGtaoResolution(m_Specification.Quality, GetInternalWidth(), GetInternalHeight());
	}

	nvrhi::ITexture* SceneRenderer::GetSpotShadowAtlas() const
	{
		return m_Resources.GetSpotShadowAtlas();
	}

	nvrhi::ITexture* SceneRenderer::GetCascadeShadowMap() const
	{
		return m_Resources.GetCascadeShadowMap();
	}

	// The frame's set 0, with the cascade shadow map at t4 as given. Two of these are
	// built per frame: one for the passes that may read the map and one for the shadow
	// pass itself, which must not (see the t4 comment below).
	nvrhi::BindingSetHandle SceneRenderer::CreateViewBindingSet(
		nvrhi::ITexture* cascadeShadowMap, nvrhi::ITexture* spotShadowAtlas, nvrhi::ITexture* pointShadowCubes)
	{
		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot >= m_ViewConstants.size() || m_ViewConstants[slot] == nullptr)
		{
			return nullptr;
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
		// b3 ShadowViewConstants is bound unconditionally: RenderShadowMaps writes a
		// placeholder into it on a frame that fits no cascade, because a binding the
		// layout declares has to be present in the set.
		if (m_ShadowViewConstants != nullptr)
		{
			description.addItem(nvrhi::BindingSetItem::ConstantBuffer(3, m_ShadowViewConstants.Get()));
		}
		// The push-constant range the layout declares at slot 2: 8 bytes, no
		// resource. Every draw overwrites it with setPushConstants first.
		description.addItem(nvrhi::BindingSetItem::PushConstants(2, sizeof(DrawConstants)));

		if (m_InstanceBuffer != nullptr)
		{
			description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, m_InstanceBuffer.Get()));
		}

		// Section 6.3.6: everything else in set 0 binds its substitute. A pass that
		// reads one of them adds the real resource to its own set before it records.
		// The three sky slots are the exception: the environment map is a real asset
		// with a real lifetime, so the frame's map replaces them when there is one.
		const DummyResources& dummies = Renderer::GetDummyResources();
		nvrhi::ITexture* skyPrefiltered = dummies.SkyPrefiltered.Get();
		nvrhi::ITexture* skyRadiance = dummies.SkyRadiance.Get();
		if (m_FrameEnvironmentMap != nullptr)
		{
			if (m_FrameEnvironmentMap->GetPrefilteredCube() != nullptr)
			{
				skyPrefiltered = m_FrameEnvironmentMap->GetPrefilteredCube();
			}
			if (m_FrameEnvironmentMap->GetRadianceCube() != nullptr)
			{
				skyRadiance = m_FrameEnvironmentMap->GetRadianceCube();
			}
		}
		// The BrdfLut is not a per-scene resource: Renderer::Initialize generates it
		// once (section 6.7.6), so every frame binds the real table and the
		// neutral (1, 0) substitute is only the fallback for a device that failed to
		// build it.
		nvrhi::TextureHandle brdfLut = Renderer::GetBrdfLut();

		// t0 to t2, the light list and the cluster lists: the frame's own buffers, and
		// the dummies only until CreateClusterBuffers has run. These are not
		// substitutes in section 6.3.6's sense -- that is for a resource a pass cannot
		// bind, like the shadow map in the shadow pass -- and binding them here is the
		// only way a point or a spot light reaches the forward pass at all.
		description.addItem(
			nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_LightBuffer != nullptr ? m_LightBuffer.Get() : dummies.Lights.Get()));
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
			1, m_ClusterLightCounts != nullptr ? m_ClusterLightCounts.Get() : dummies.ClusterLightCounts.Get()));
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
			2, m_ClusterLightIndices != nullptr ? m_ClusterLightIndices.Get() : dummies.ClusterLightIndices.Get()));
		// t4, the cascade shadow map: the frame's passes bind the real one, the shadow
		// pass binds the substitute. Binding the real map in the shadow pass would put
		// one image in a sampled descriptor and in a depth attachment of the same
		// render pass, which is a feedback loop: nvrhi transitions a bound texture to
		// ShaderResource when it sets the graphics state, so the render pass would
		// begin with the image in DEPTH_STENCIL_READ_ONLY and the validation layer
		// reports VUID-vkCmdBeginRendering-pRenderingInfo-09588.
		nvrhi::ITexture* cascade = cascadeShadowMap != nullptr ? cascadeShadowMap : dummies.CascadeShadowMap.Get();
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(4, cascade));
		// t5, the spot atlas: the same rule as t4, and for the same reason. Section
		// 6.8.6's tiles are written by the shadow pass and read by the forward pass,
		// and a frame that allocates no tile leaves it untouched.
		nvrhi::ITexture* atlas = spotShadowAtlas != nullptr ? spotShadowAtlas : dummies.SpotShadowAtlas.Get();
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(5, atlas));
		nvrhi::ITexture* cubes = pointShadowCubes != nullptr ? pointShadowCubes : dummies.PointShadowCubes.Get();
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(6, cubes));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(7, skyPrefiltered));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(8, brdfLut != nullptr ? brdfLut.Get() : dummies.BrdfLut.Get()));
		// t9, the ambient-occlusion target of section 6.9.1. A Low frame builds no AO
		// chain, and that is a resource that genuinely may not exist rather than one
		// that has not been written yet, so it is the one place the substitute stays
		// the right answer: ForwardPS reads a white visibility from it.
		nvrhi::ITexture* ambientOcclusion = m_Resources.HasGtao() ? m_Resources.GetAmbientOcclusion() : dummies.AmbientOcclusion.Get();
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(9, ambientOcclusion));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(10, skyRadiance));
		// t11, the exposure of section 6.10.3, which TonemapPS reads at step 3. It is
		// the renderer's own buffer once it exists: the substitute is only for a frame
		// whose exposure buffers failed to be created, and binding it then would put a
		// neutral 1 between the adaptation and the image it is supposed to expose.
		nvrhi::IBuffer* exposureBuffer = m_ExposureBuffer != nullptr ? m_ExposureBuffer.Get() : dummies.ExposureBuffer.Get();
		description.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(11, exposureBuffer));
		// t12, the finest level of section 6.10.2's bloom chain, which TonemapPS
		// reads. Like t9 it is a resource that genuinely may not exist: a renderer
		// whose resource set failed to build has no chain to bind.
		nvrhi::ITexture* bloom = m_Resources.HasBloom() ? m_Resources.GetBloomLevel(0) : dummies.BloomChain.Get();
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(12, bloom));

		const std::span<const nvrhi::SamplerHandle> samplers = Renderer::GetViewSamplers();
		for (uint32_t index = 0; index < samplers.size(); ++index)
		{
			if (samplers[index] != nullptr)
			{
				description.addItem(nvrhi::BindingSetItem::Sampler(index, samplers[index].Get()));
			}
		}

		return m_Device->GetDevice()->createBindingSet(description, Renderer::GetViewSetLayout());
	}

	void SceneRenderer::BuildViewBindingSet()
	{
		m_ViewBindingSet =
			CreateViewBindingSet(m_Resources.GetCascadeShadowMap(), m_Resources.GetSpotShadowAtlas(), m_Resources.GetPointShadowCubes());
		// The shadow pass draws into the map, so it binds the substitute: binding the
		// real image as a sampled descriptor in the same pass that uses it as a depth
		// attachment is a feedback loop.
		m_ShadowViewBindingSet = CreateViewBindingSet(nullptr, nullptr, nullptr);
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

		ViewConstants& constants = (*m_ViewConstantData)[slot];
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

		// Section 6.3.7, bits of ViewConstants::Flags. The orthographic bit is the
		// one the cluster binning reads, so it is always written. HasSky is the
		// environment map of section 6.6.6: with one, the ambient term of 6.5.5 is
		// the split-sum IBL rather than a flat colour.
		const RenderEnvironment& environment = scene.Environment;
		m_FrameEnvironmentMap = environment.Map;
		uint32_t flags = scene.Camera.IsOrthographic ? ViewFlag::Orthographic : 0u;
		if (environment.Map != nullptr)
		{
			flags |= ViewFlag::HasSky;
		}
		// Section 6.3.7 bit 2: there is something to sample this frame. The fit and
		// the spot allocation both ran before this point, so the counts are this
		// frame's -- and a frame with no sun but a shadowing spot light still has
		// something to sample.
		if (m_CascadeFit.CascadeCount > 0 || m_ShadowConstantData->SpotShadowCount > 0 || m_ShadowConstantData->PointShadowCount > 0)
		{
			flags |= ViewFlag::Shadows;
		}
		// Section 6.3.7 bit 1: pass 4 ran this frame, so AmbientOcclusion holds a
		// measured visibility rather than the white dummy. The intensity is written
		// whether or not the pass runs, for the same reason the sky below is: a
		// stale value in a constant buffer is a worse bug than one nobody reads.
		if (AmbientOcclusionEnabled(scene))
		{
			flags |= ViewFlag::AmbientOcclusion;
		}
		constants.AOIntensity = glm::clamp(scene.PostProcess.AOIntensity, 0.1f, 4.0f);
		constants.Flags = flags;

		// Section 6.3.7: the ambient term of 6.5.5 step 10 and the directional
		// lights, which live in the view constants rather than in a buffer. The
		// first four are the ones the shaders can read; a scene with more is a
		// mistake the extraction does not make, and the rest would need a buffer.
		constants.AmbientColor = environment.AmbientColor;
		constants.SkyIntensity = environment.Intensity;
		constants.DirectionalLightCount = std::min<uint32_t>(static_cast<uint32_t>(scene.DirectionalLights.size()), 4);
		for (uint32_t index = 0; index < constants.DirectionalLightCount; ++index)
		{
			const RenderDirectionalLight& light = scene.DirectionalLights[index];
			DirectionalLightGpu& target = constants.DirectionalLights[index];
			target.DirectionToLight = glm::normalize(light.DirectionToLight);
			target.Radiance = light.Color * light.Intensity;
			target.TanHalfAngularDiameter = std::tan(std::max(light.AngularDiameter, 0.0f) * 0.5f);
			// Section 6.5.4: ShadowIndex 0 means the cascades and
			// NoShadowIndex means no shadow at all. Only the first
			// shadow-casting directional light owns them, and only when this
			// frame's fit produced at least one cascade; FitShadowCascades has
			// already run for this frame. Nothing samples the map yet -- section
			// 6.8.5's lookup is M7.2 -- so what a shader does with a 0 today is
			// nothing at all.
			const bool firstLightCasts = index == 0 && light.CastShadows;
			target.ShadowIndex = (firstLightCasts && m_CascadeFit.CascadeCount > 0) ? 0u : NoShadowIndex;
		}

		// Section 6.6.4: the cluster grid, and the light count of the list
		// BuildLightList produced.
		constants.LightCount = static_cast<uint32_t>(m_LightData.size());
		UpdateClusterGrid(scene);

		// Section 6.3.7: the sky, which only means something when the scene has an
		// environment map. Without one the HasSky bit is off, the shaders take the
		// AmbientColor branch of 6.5.5 step 10 and none of this is read; it is still
		// written, because a stale value in a constant buffer is a worse bug than a
		// value nobody looks at.
		if (const EnvironmentMap* map = environment.Map)
		{
			const std::array<glm::vec3, 9>& coefficients = map->GetSH9();
			for (uint32_t index = 0; index < 9; ++index)
			{
				constants.SkySH[index] = glm::vec4(coefficients[index], 0.0f);
			}
			// Section 6.3.7 stores the rotation negated, because 6.5.5 step 1
			// rotates the lookup directions by -Rotation.
			const float radians = -environment.Rotation;
			constants.SkyRotationCos = std::cos(radians);
			constants.SkyRotationSin = std::sin(radians);
			// The last mip of the prefiltered cube, which is what a roughness of 1
			// samples and what the skybox blur scales (section 6.6.6).
			const uint32_t mipCount = map->GetPrefilteredMipCount();
			constants.PrefilteredMaxMip = static_cast<float>(mipCount > 0 ? mipCount - 1 : 0);
		}
		constants.SkyboxBlur = environment.SkyboxBlur;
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
			commandList->writeBuffer(m_ViewConstants[slot].Get(), &(*m_ViewConstantData)[slot], sizeof(ViewConstants));
		}
		if (m_ShadowConstants != nullptr)
		{
			// NOTE (M5.4): the shadow passes write the real values here.
			commandList->writeBuffer(m_ShadowConstants.Get(), m_ShadowConstantData.get(), sizeof(ShadowConstants));
		}
	}

	void SceneRenderer::WriteLights()
	{
		if (m_LightBuffer == nullptr || m_Device == nullptr)
		{
			return;
		}
		// Written on the upload list like the instance records: the buffer is not
		// volatile, so any list may write it and the render list picks up the
		// transition when it binds it.
		nvrhi::ICommandList* uploads = m_Device->GetUploadCommandList();
		if (uploads != nullptr && !m_LightData.empty())
		{
			uploads->writeBuffer(m_LightBuffer.Get(), m_LightData.data(), m_LightData.size() * sizeof(LightData));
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

	nvrhi::GraphicsPipelineHandle SceneRenderer::GetDepthPrepassPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored)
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
		// CCW front faces (section 6.1.3), as in the orientation test. Section
		// 6.4.6: a mirrored item has a negative-determinant world matrix, which
		// flips the winding of every triangle, so it draws with the front-face
		// winding inverted. The flag is part of the pipeline key, so the two
		// variants are separate cache entries.
		state.rasterState.setFrontCounterClockwise(!mirrored);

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

	bool SceneRenderer::AmbientOcclusionEnabled(const RenderScene& scene) const
	{
		// Section 6.10.6 gives the Low preset no GTAO, so FrameResources builds no
		// AO chain for it and GetAmbientOcclusion is null; a scene that asks for AO
		// on a Low frame gets none and the forward pass falls back to material AO
		// alone.
		return m_Resources.HasGtao() && scene.PostProcess.AmbientOcclusion;
	}

	void SceneRenderer::RenderAmbientOcclusion(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		nvrhi::ITexture* depthMips = m_Resources.GetAoDepthMips();
		nvrhi::ITexture* raw = m_Resources.GetAoRaw();
		nvrhi::ITexture* ping = m_Resources.GetAoPing();
		nvrhi::ITexture* ambientOcclusion = m_Resources.GetAmbientOcclusion();
		nvrhi::ITexture* depth = m_Resources.GetDepth();
		nvrhi::ITexture* normals = m_Resources.GetNormals();
		if (depthMips == nullptr || raw == nullptr || ping == nullptr || ambientOcclusion == nullptr || depth == nullptr ||
			normals == nullptr || m_AoConstants == nullptr)
		{
			return;
		}

		const uint32_t aoWidth = m_Resources.GetAoWidth();
		const uint32_t aoHeight = m_Resources.GetAoHeight();
		const uint32_t internalWidth = GetInternalWidth();
		const uint32_t internalHeight = GetInternalHeight();
		// Every dispatch of the pass is over its own output, in groups of 8x8x1
		// (section 6.9.1), and the upsample is the only one dispatched over the
		// internal resolution.
		const uint32_t aoGroupsX = (aoWidth + 7u) / 8u;
		const uint32_t aoGroupsY = (aoHeight + 7u) / 8u;
		const uint32_t internalGroupsX = (internalWidth + 7u) / 8u;
		const uint32_t internalGroupsY = (internalHeight + 7u) / 8u;

		const FrameQuality quality = m_Specification.Quality;
		const GtaoPreset preset = GetGtaoPreset(quality);
		const bool orthographic = scene.Camera.IsOrthographic;

		// Section 6.9.1's derived constants. RadiusToPixels is the factor that turns
		// a world-space radius into AO texels at unit view depth; dividing it by the
		// texel's own depth then gives the radius for that texel, which is what
		// GTAOMainCS does per pixel.
		const float tanHalfFov = glm::tan(scene.Camera.VerticalFov * 0.5f);
		const float radiusToPixels = orthographic ? static_cast<float>(aoHeight) / (2.0f * scene.Camera.OrthographicHeight)
												  : static_cast<float>(aoHeight) / (2.0f * tanHalfFov);
		const float radius = glm::clamp(scene.PostProcess.AORadius, 0.05f, 5.0f);
		// The falloff is a saturating ramp from Radius * (1 - 0.615) to Radius, so a
		// sample near the radius contributes nothing and a sample close to the
		// surface contributes fully.
		const float falloffRange = 0.615f * radius;
		const float falloffFrom = radius * (1.0f - 0.615f);

		GTAOConstants& constants = *m_AoConstantData;
		constants = GTAOConstants{};
		constants.AOResSize = glm::vec2(static_cast<float>(aoWidth), static_cast<float>(aoHeight));
		constants.InvAOResSize = glm::vec2(1.0f) / constants.AOResSize;
		constants.FullResSize = glm::vec2(static_cast<float>(internalWidth), static_cast<float>(internalHeight));
		constants.InvFullResSize = glm::vec2(1.0f) / constants.FullResSize;
		constants.ViewRayScale = orthographic
			? glm::vec2(scene.Camera.OrthographicHeight * scene.Camera.AspectRatio, scene.Camera.OrthographicHeight) * 0.5f
			: glm::vec2(tanHalfFov * scene.Camera.AspectRatio, tanHalfFov);
		constants.Radius = radius;
		constants.RadiusToPixels = radiusToPixels;
		constants.FalloffMul = -1.0f / falloffRange;
		constants.FalloffAdd = falloffFrom / falloffRange + 1.0f;
		constants.SliceCount = preset.SliceCount;
		constants.StepsPerSlice = preset.StepsPerSlice;
		constants.IsOrthographic = orthographic ? 1u : 0u;
		constants.MaxRadiusPixels = 0.25f * constants.AOResSize.y;
		constants.NearClip = scene.Camera.NearClip;
		constants.FarClip = scene.Camera.FarClip;

		nvrhi::IDevice* device = m_Device->GetDevice();
		commandList->writeBuffer(m_AoConstants.Get(), &constants, sizeof(GTAOConstants));

		// Section 6.6.1: pass 4 is one marker over all five dispatches.
		commandList->beginMarker("GTAO");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "GTAO");

		// The search reads every level of the pyramid; nothing writes it here, so all
		// of it can be one sampled view.
		const nvrhi::TextureSubresourceSet everyMip(0, GtaoMipCount, 0, 1);

		nvrhi::BindingLayoutHandle prefilterLayout = Renderer::GetGtaoPrefilterLayout();
		nvrhi::BindingLayoutHandle resolveLayout = Renderer::GetGtaoLayout();
		if (prefilterLayout == nullptr || resolveLayout == nullptr)
		{
			commandList->endMarker();
			return;
		}

		// Step 1, mip 0 from the frame's depth buffer and then levels 1..4 from the
		// level below. The two permutations differ in the pipeline and in which
		// level the SRV half of the pyramid points at: the whole pyramid would put
		// one subresource in a sampled descriptor and in a UAV descriptor of the same
		// dispatch, and a subresource has one layout.
		for (uint32_t mip = 0; mip < GtaoMipCount; ++mip)
		{
			const uint32_t permutation = mip == 0u ? 1u : 0u;
			if (m_AoPrefilterPipelines[permutation] == nullptr)
			{
				continue;
			}
			// For mip 0 the shader reads the frame's depth buffer at t1 and never
			// touches t0; the layout still needs the binding, so it gets the smallest
			// level, which this dispatch does not write.
			const uint32_t sourceMip = mip == 0u ? GtaoMipCount - 1u : mip - 1u;
			nvrhi::BindingSetDesc prefilterDescription;
			prefilterDescription.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_AoConstants.Get()));
			prefilterDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(
				0, depthMips, nvrhi::Format::R32_FLOAT, nvrhi::TextureSubresourceSet(sourceMip, 1, 0, 1)));
			prefilterDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(1, depth, nvrhi::Format::D32));
			prefilterDescription.addItem(
				nvrhi::BindingSetItem::Texture_UAV(0, depthMips, nvrhi::Format::R32_FLOAT, nvrhi::TextureSubresourceSet(mip, 1, 0, 1)));
			const nvrhi::BindingSetHandle set = device->createBindingSet(prefilterDescription, prefilterLayout);

			nvrhi::ComputeState state;
			state.setPipeline(m_AoPrefilterPipelines[permutation].Get());
			state.addBindingSet(set.Get());
			commandList->setComputeState(state);
			constants.MipLevel = mip;
			commandList->writeBuffer(m_AoConstants.Get(), &constants, sizeof(GTAOConstants));
			commandList->dispatch(aoGroupsX, aoGroupsY, 1);
		}

		// The three passes that follow differ in the pipeline, in which AO image they
		// read and in which they write, so the set is rebuilt around each of them.
		const auto dispatch = [&](nvrhi::ComputePipelineHandle pipeline, nvrhi::ITexture* source, nvrhi::ITexture* destination,
								  uint32_t groupsX, uint32_t groupsY)
		{
			if (pipeline == nullptr || source == nullptr || destination == nullptr)
			{
				return;
			}
			nvrhi::BindingSetDesc bindingDescription;
			bindingDescription.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_AoConstants.Get()));
			bindingDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(0, depthMips, nvrhi::Format::R32_FLOAT, everyMip));
			bindingDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(1, depth, nvrhi::Format::D32));
			bindingDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(2, normals, nvrhi::Format::RG16_SNORM));
			// The AO images are 32-bit float because a typed storage image's view has
			// to be the format the shader declares; see FrameResources::Create.
			bindingDescription.addItem(nvrhi::BindingSetItem::Texture_SRV(3, source, nvrhi::Format::RGBA32_FLOAT));
			bindingDescription.addItem(
				nvrhi::BindingSetItem::Texture_UAV(0, destination, nvrhi::Format::RGBA32_FLOAT, nvrhi::TextureSubresourceSet(0, 1, 0, 1)));
			const nvrhi::BindingSetHandle set = device->createBindingSet(bindingDescription, resolveLayout);
			nvrhi::ComputeState state;
			state.setPipeline(pipeline.Get());
			state.addBindingSet(set.Get());
			commandList->setComputeState(state);
			commandList->dispatch(groupsX, groupsY, 1);
		};

		// Step 2, the horizon search, into AORaw.
		dispatch(m_AoMainPipeline, ping, raw, aoGroupsX, aoGroupsY);

		// Steps 3 and 4a: the two atrous denoise passes, AORaw into AOPing and back
		// again. On Ultra the second one writes the internal resolution and the
		// upsample does not run.
		constants.DenoiseStride = 1u;
		commandList->writeBuffer(m_AoConstants.Get(), &constants, sizeof(GTAOConstants));
		dispatch(m_AoDenoisePipeline, raw, ping, aoGroupsX, aoGroupsY);

		constants.DenoiseStride = 2u;
		commandList->writeBuffer(m_AoConstants.Get(), &constants, sizeof(GTAOConstants));
		if (preset.FullRes)
		{
			dispatch(m_AoDenoisePipeline, ping, ambientOcclusion, internalGroupsX, internalGroupsY);
		}
		else
		{
			dispatch(m_AoDenoisePipeline, ping, raw, aoGroupsX, aoGroupsY);

			// Step 4b, the joint bilateral upsample to the internal resolution.
			dispatch(m_AoUpsamplePipeline, raw, ambientOcclusion, internalGroupsX, internalGroupsY);
		}

		EndPassTimer(commandList, timer);
		commandList->endMarker();
	}

	// Pass 9 (section 6.10.2): the dual-filter bloom. One downsample per level, then
	// one upsample per level below the last, each writing the level it reads.
	void SceneRenderer::RenderBloom(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		nvrhi::IDevice* device = m_Device->GetDevice();
		if (!scene.PostProcess.Bloom)
		{
			// Section 6.10.2: the chain is skipped, not zeroed. The tonemap reads
			// BloomEnabled and composites nothing when it is off, so whatever the
			// levels hold from an earlier frame never reaches the image.
			return;
		}

		const uint32_t levels = m_Resources.GetBloomLevelCount();
		nvrhi::ITexture* source = m_Resources.GetSceneColor();
		if (levels == 0 || source == nullptr || m_BloomConstants == nullptr || m_Resources.GetBloomLevel(levels - 1) == nullptr)
		{
			return;
		}

		nvrhi::BindingLayoutHandle downsampleLayout = Renderer::GetBloomDownsampleLayout();
		nvrhi::BindingLayoutHandle upsampleLayout = Renderer::GetBloomUpsampleLayout();
		if (downsampleLayout == nullptr || upsampleLayout == nullptr)
		{
			return;
		}

		nvrhi::ISampler* sampler = nullptr;
		const std::span<const nvrhi::SamplerHandle> samplers = Renderer::GetViewSamplers();
		if (!samplers.empty())
		{
			sampler = samplers[LinearClampSampler].Get();
		}

		commandList->beginMarker("Bloom");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "Bloom");

		// Section 6.10.2's "bloom = U(0) / L". The finest level's upsample is the
		// last writer of level 0 and nothing reads it after that dispatch.
		constexpr float kChainNormalise = 1.0f;
		BloomConstants constants{};
		constants.ResultScale = kChainNormalise;
		const auto dispatchDownsample = [&](nvrhi::ITexture* from, nvrhi::ITexture* to, uint32_t permutation)
		{
			const uint32_t width = to->getDesc().width;
			const uint32_t height = to->getDesc().height;
			constants.InvSourceSize =
				glm::vec2(1.0f / static_cast<float>(from->getDesc().width), 1.0f / static_cast<float>(from->getDesc().height));
			constants.InvDestSize = glm::vec2(1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
			constants.DestSize = glm::vec2(static_cast<float>(width), static_cast<float>(height));
			commandList->writeBuffer(m_BloomConstants.Get(), &constants, sizeof(BloomConstants));

			nvrhi::BindingSetDesc description;
			description.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_BloomConstants.Get()));
			// The source's own format, not one named here: the first dispatch reads
			// SceneColor, which is half-float, and every dispatch after it reads a level,
			// which is full float.
			description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, from, from->getDesc().format));
			if (sampler != nullptr)
			{
				description.addItem(nvrhi::BindingSetItem::Sampler(0, sampler));
			}
			description.addItem(nvrhi::BindingSetItem::Texture_UAV(0, to, to->getDesc().format));
			const nvrhi::BindingSetHandle set = device->createBindingSet(description, downsampleLayout);
			if (!set)
			{
				return;
			}

			nvrhi::ComputeState state;
			state.setPipeline(m_BloomDownsamplePipelines[permutation].Get());
			state.addBindingSet(set.Get());
			commandList->setComputeState(state);
			commandList->dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
		};

		// Down: SceneColor into level 0 with the Karis average, then every level into
		// the one below it.
		dispatchDownsample(source, m_Resources.GetBloomLevel(0), 1u);
		for (uint32_t level = 1; level < levels; ++level)
		{
			dispatchDownsample(m_Resources.GetBloomLevel(level - 1), m_Resources.GetBloomLevel(level), 0u);
		}

		// Up: the coarsest level is its own finest, and every level below it adds a
		// tent of the level above. Each dispatch writes the level it reads as its
		// base and samples the next one finer, so no texel is read as a neighbour of
		// the texel it writes.
		const auto dispatchUpsample = [&](uint32_t level)
		{
			nvrhi::ITexture* destination = m_Resources.GetBloomLevel(level);
			nvrhi::ITexture* finer = m_Resources.GetBloomLevel(level + 1);
			const uint32_t width = destination->getDesc().width;
			const uint32_t height = destination->getDesc().height;
			constants.InvSourceSize = glm::vec2(
				1.0f / static_cast<float>(destination->getDesc().width), 1.0f / static_cast<float>(destination->getDesc().height));
			constants.InvDestSize = constants.InvSourceSize;
			constants.DestSize = glm::vec2(static_cast<float>(width), static_cast<float>(height));
			constants.ResultScale = level == 0u ? 1.0f / static_cast<float>(levels) : kChainNormalise;
			commandList->writeBuffer(m_BloomConstants.Get(), &constants, sizeof(BloomConstants));

			nvrhi::BindingSetDesc description;
			description.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_BloomConstants.Get()));
			description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, finer, finer->getDesc().format));
			if (sampler != nullptr)
			{
				description.addItem(nvrhi::BindingSetItem::Sampler(0, sampler));
			}
			description.addItem(nvrhi::BindingSetItem::Texture_UAV(0, destination, destination->getDesc().format));
			const nvrhi::BindingSetHandle set = device->createBindingSet(description, upsampleLayout);
			if (!set)
			{
				return;
			}

			nvrhi::ComputeState state;
			state.setPipeline(m_BloomUpsamplePipeline.Get());
			state.addBindingSet(set.Get());
			commandList->setComputeState(state);
			commandList->dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1);
		};

		// The finest level is its own result. A chain of one level has nothing finer
		// to add to it, and would read the level it writes as both base and
		// neighbour, so it stops.
		if (levels > 1u)
		{
			for (uint32_t level = levels - 2u;; --level)
			{
				dispatchUpsample(level);
				if (level == 0u)
				{
					break;
				}
			}
		}

		EndPassTimer(commandList, timer);
		commandList->endMarker();
	}

	void SceneRenderer::RenderLightCulling(nvrhi::ICommandList* commandList)
	{
		nvrhi::IDevice* device = m_Device->GetDevice();
		if (m_ClusterAabbs == nullptr || m_ClusterLightCounts == nullptr || m_ClusterLightIndices == nullptr ||
			m_RendererFeedback == nullptr || m_LightBuffer == nullptr)
		{
			return;
		}

		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot >= m_ViewConstants.size() || m_ViewConstants[slot] == nullptr)
		{
			return;
		}

		// Section 6.6.4: the counter is per frame, so it starts at zero and the
		// dispatch adds to it. ClusterLightCounts is not cleared: every cluster
		// thread writes its own count (section 6.6.2).
		commandList->clearBufferUInt(m_RendererFeedback.Get(), 0);

		// Section 6.6.1: one marker covers both dispatches.
		commandList->beginMarker("LightCulling");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "LightCulling");

		// The two dispatches bind the same set, so it is built once and reused;
		// only the pipeline differs.
		nvrhi::BindingSetDesc bindingDescription;
		bindingDescription.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_ViewConstants[slot].Get()));
		bindingDescription.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_LightBuffer.Get()));
		bindingDescription.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_ClusterAabbs.Get()));
		bindingDescription.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_ClusterAabbs.Get()));
		bindingDescription.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_ClusterLightCounts.Get()));
		bindingDescription.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_ClusterLightIndices.Get()));
		bindingDescription.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, m_RendererFeedback.Get()));
		const nvrhi::BindingSetHandle set = device->createBindingSet(bindingDescription, Renderer::GetClusterLayout());

		if (m_ClusterAabbsDirty && m_ClusterBuildPipeline != nullptr)
		{
			nvrhi::ComputeState state;
			state.setPipeline(m_ClusterBuildPipeline.Get());
			state.addBindingSet(set.Get());
			commandList->setComputeState(state);
			// 3456 clusters over 64 threads per group.
			commandList->dispatch((ClusterTotal + 63u) / 64u, 1, 1);
			m_ClusterAabbsDirty = false;
		}

		if (m_LightCullPipeline == nullptr)
		{
			commandList->endMarker();
			return;
		}

		nvrhi::ComputeState state;
		state.setPipeline(m_LightCullPipeline.Get());
		state.addBindingSet(set.Get());
		commandList->setComputeState(state);
		// 3456 clusters over 128 threads per group.
		commandList->dispatch((ClusterTotal + LightBatch - 1u) / LightBatch, 1, 1);
		EndPassTimer(commandList, timer);
		commandList->endMarker();

		// The copy is read two frames later (UpdateLightOverflow), so the buffer
		// is a copy destination only and its state never changes.
		if (m_FeedbackStaging[slot] != nullptr)
		{
			commandList->copyBuffer(m_FeedbackStaging[slot].Get(), 0, m_RendererFeedback.Get(), 0, 16);
		}
	}

	bool SceneRenderer::RecordBatchDraw(nvrhi::ICommandList* commandList, nvrhi::GraphicsPipelineHandle pipeline,
		nvrhi::IFramebuffer* framebuffer, const nvrhi::ViewportState& viewport, const DrawBatch& batch, bool doubleSided,
		bool bindsMaterialSet, nvrhi::BindingSetHandle viewBindingSet)
	{
		const Material* material = batch.MaterialAsset;
		const Mesh* mesh = batch.MeshAsset;
		if (material == nullptr || mesh == nullptr || batch.SubmeshIndex >= mesh->GetSubmeshes().size())
		{
			return false;
		}

		MaterialRenderData* renderData = Renderer::PrepareMaterial(*m_Device, *material, *m_Assets);
		if (renderData == nullptr || renderData->BindingSet == nullptr)
		{
			return false;
		}

		const Submesh& submesh = mesh->GetSubmeshes()[batch.SubmeshIndex];

		nvrhi::GraphicsState state;
		state.setPipeline(pipeline);
		state.setFramebuffer(framebuffer);
		state.setViewport(viewport);
		// Section 6.6.1: set 0 is the view of this frame and set 1 the material. The
		// shadow pass passes its own set, which binds the substitute at t4.
		state.addBindingSet(viewBindingSet != nullptr ? viewBindingSet : m_ViewBindingSet);
		if (bindsMaterialSet)
		{
			state.addBindingSet(renderData->BindingSet);
		}

		// The two streams of section 6.4.1. The stride is in the input layout, not
		// here.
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

		// Section 6.3.6: startInstance is always 0, so the shader's SV_InstanceID
		// is the instance index within the batch and the buffer offset comes from
		// DrawConstants::InstanceOffset instead.
		// nvrhi::DrawArguments::vertexCount is the *index* count here, because the
		// Vulkan backend's first parameter is the index count.
		commandList->drawIndexed(nvrhi::DrawArguments()
									 .setVertexCount(submesh.IndexCount)
									 .setInstanceCount(batch.InstanceCount)
									 .setStartIndexLocation(submesh.IndexOffset));
		return true;
	}

	namespace
	{
		// The light the cascades are fitted to: the first directional light that
		// casts. Section 6.8.3's fit is per directional light and one shadow map is
		// fitted to one light, so a scene with two suns uses the first and leaves the
		// other unshadowed; section 6.8.3 does not describe more than one, and a
		// second map: spot and point lights carry their own (sections 6.8.6 and
		// 6.8.7), so one directional light per frame stands.
		const RenderDirectionalLight* FindShadowCastingDirectionalLight(const RenderScene& scene)
		{
			for (const RenderDirectionalLight& candidate : scene.DirectionalLights)
			{
				if (candidate.CastShadows)
				{
					return &candidate;
				}
			}
			return nullptr;
		}
	} // namespace

	void SceneRenderer::FitShadowCascades(const RenderScene& scene)
	{
		const RenderDirectionalLight* light = FindShadowCastingDirectionalLight(scene);
		if (light == nullptr || m_Resources.GetCascadeResolution() == 0)
		{
			m_CascadeFit = {};
			m_ShadowLightDirection = glm::vec3{ 0.0f, 0.0f, 1.0f };
			m_ShadowConstantData->CascadeCount = 0;
			m_ShadowConstantData->ShadowDistance = 0.0f;
			return;
		}

		const ShadowPreset preset = GetShadowPreset(m_Resources.GetQuality());
		const RenderCamera& camera = scene.Camera;
		CascadeFitInput input;
		input.View = camera.View;
		input.IsOrthographic = camera.IsOrthographic;
		input.VerticalFov = camera.VerticalFov;
		input.OrthographicHeight = camera.OrthographicHeight;
		input.AspectRatio = camera.AspectRatio;
		input.NearClip = camera.NearClip;
		input.FarClip = camera.FarClip;
		// Section 6.8.3 step 4 negates this to get the direction light travels.
		input.DirectionToLight = light->DirectionToLight;
		// Section 6.11's ShadowDistance, which the directional light carries so that
		// a scene can shadow a small area tightly and a large one loosely.
		input.ShadowDistance = light->ShadowDistance;
		// The light asks for 1..4 and the preset of section 6.10.6 may cap it.
		input.CascadeCount = std::min(light->CascadeCount, preset.CascadeCap);
		input.CascadeResolution = m_Resources.GetCascadeResolution();

		CascadeFitOutput fit{};
		FitCascades(input, fit);
		m_CascadeFit = fit;
		m_ShadowLightDirection = glm::normalize(light->DirectionToLight);

		ShadowConstants& constants = *m_ShadowConstantData;
		// The counter is an int because that is what glm's element access takes; a
		// uint32_t index would narrow on every CascadeSplits and friends use.
		for (int index = 0; index < static_cast<int>(MaxCascadeCount); ++index)
		{
			constants.CascadeViewProjection[index] = fit.ViewProjection[index];
			constants.CascadeSplits[index] = fit.Splits[index];
			constants.CascadeTexelWorldSize[index] = fit.TexelWorldSize[index];
			constants.CascadeDepthRange[index] = fit.DepthRange[index];
		}
		constants.CascadeCount = fit.CascadeCount;
		constants.ShadowDistance = fit.ShadowDistance;
		// Section 6.8.4's fade: the last tenth of the shadow distance, so a caster
		// leaving the fitted region does so without a visible edge.
		constants.ShadowFadeStart = fit.ShadowDistance * 0.9f;
		// Section 6.8.4's two directional biases, in the units of 6.8.5.
		constants.DirectionalNormalBias = light->NormalBias;
		constants.DirectionalConstantBias = light->ShadowBias;
	}

	void SceneRenderer::UpdateShadowQualityConstants()
	{
		// Section 6.10.6's PCSS sample counts and MaxPenumbraTexels. Every shadow
		// lookup reads these, including the spot one, so they are written every frame
		// here rather than from FitShadowCascades: a scene with a shadowing spot and no
		// sun never fits a cascade, and a blocker count left at zero would run the
		// blocker search zero times and report every fragment as lit.
		const ShadowPreset preset = GetShadowPreset(m_Resources.GetQuality());
		ShadowConstants& constants = *m_ShadowConstantData;
		constants.BlockerSampleCount = preset.BlockerSampleCount;
		constants.FilterSampleCount = preset.FilterSampleCount;
		constants.MaxPenumbraTexels = static_cast<float>(preset.MaxPenumbraTexels);
		constants.CascadeResolution = static_cast<float>(m_Resources.GetCascadeResolution());
	}

	void SceneRenderer::LayoutSpotShadowMaps(const RenderScene& scene)
	{
		m_SpotShadowLayout = {};
		m_SpotShadowIndexByLight.assign(scene.SpotLights.size(), NoShadowIndex);
		ShadowConstants& constants = *m_ShadowConstantData;
		constants.SpotShadowCount = 0;

		const uint32_t atlasResolution = m_Resources.GetSpotAtlasResolution();
		if (atlasResolution == 0u || m_Resources.GetSpotShadowAtlas() == nullptr)
		{
			return;
		}
		const ShadowPreset preset = GetShadowPreset(m_Resources.GetQuality());
		if (preset.SpotShadowCap == 0u)
		{
			return;
		}

		// Section 6.8.6's candidates: shadow-casting spots inside the camera frustum.
		// The frustum test uses the same conservative cone sphere the light list uses,
		// so a light the frame cannot see never reaches the allocator.
		const RenderCamera& camera = scene.Camera;
		const FrustumCulling::Frustum frustum = FrustumCulling::BuildFrustum(camera.Projection * camera.View);
		// Section 6.8.6's importance: the light's bounding sphere against the screen's
		// half height, which is what decides whether it gets a quarter, an eighth or a
		// sixteenth of the atlas.
		const float tanHalfFov = camera.IsOrthographic ? 0.0f : std::tan(0.5f * camera.VerticalFov);
		const float orthoHalfHeight = 0.5f * camera.OrthographicHeight;

		struct Candidate
		{
			SpotShadowRequest Request;
			uint32_t LightIndex = 0;
		};
		std::vector<Candidate> candidates;
		for (uint32_t index = 0; index < scene.SpotLights.size(); ++index)
		{
			const RenderSpotLight& light = scene.SpotLights[index];
			if (!light.CastShadows || light.Range <= 0.0f)
			{
				continue;
			}
			const float cosOuter = std::cos(light.OuterAngle);
			glm::vec3 sphereCenter = light.Position;
			float sphereRadius = light.Range;
			if (light.OuterAngle > QuarterTurn)
			{
				sphereCenter = light.Position + light.Direction * (light.Range * cosOuter);
				sphereRadius = light.Range * std::sin(light.OuterAngle);
			}
			else if (std::abs(cosOuter) > 0.0f)
			{
				const float reach = light.Range / (2.0f * cosOuter);
				sphereCenter = light.Position + light.Direction * reach;
				sphereRadius = reach;
			}
			if (!FrustumCulling::IntersectsSphere(frustum, sphereCenter, sphereRadius))
			{
				continue;
			}

			const glm::vec3 offset = sphereCenter - camera.Position;
			// Section 6.8.6's 0.01 floor, so a light the camera sits inside does not
			// ask for a tile the size of the atlas.
			const float distance = std::max(glm::length(offset), 0.01f);
			// An orthographic camera has no perspective to divide by: the sphere's
			// share of the screen is its radius against the visible half height, at
			// any distance.
			const float fraction =
				camera.IsOrthographic ? sphereRadius / std::max(orthoHalfHeight, 0.0001f) : sphereRadius / (distance * tanHalfFov);

			SpotShadowRequest request;
			request.Position = light.Position;
			request.Direction = glm::length(light.Direction) > 0.0f ? glm::normalize(light.Direction) : glm::vec3{ 0.0f, 0.0f, -1.0f };
			request.OuterAngle = light.OuterAngle;
			request.InnerAngle = light.InnerAngle;
			request.Range = light.Range;
			request.SourceRadius = light.SourceRadius;
			request.Importance = std::clamp(fraction, 0.0f, 1.0f);
			request.LightIndex = index;
			candidates.push_back(Candidate{ request, index });
		}

		// Section 6.8.6: most important first, so that the atlas fills with the lights
		// that cover the most of the screen. The sort is stable, so two lights of equal
		// importance keep their scene order and a frame is reproducible.
		std::stable_sort(candidates.begin(), candidates.end(),
			[](const Candidate& left, const Candidate& right) { return left.Request.Importance > right.Request.Importance; });

		std::vector<SpotShadowRequest> requests;
		requests.reserve(candidates.size());
		for (const Candidate& candidate : candidates)
		{
			requests.push_back(candidate.Request);
		}
		m_SpotShadowLayout = LayoutSpotShadows(requests, atlasResolution, preset.SpotShadowCap);

		for (const SpotAtlasAllocation& allocation : m_SpotShadowLayout.Allocations)
		{
			if (allocation.RequestIndex >= candidates.size())
			{
				continue;
			}
			const SpotShadowRequest& request = requests[allocation.RequestIndex];
			const SpotShadowView view = BuildSpotShadowView(request);
			const float resolution = static_cast<float>(atlasResolution);

			SpotShadowGpu& gpu = constants.SpotShadows[constants.SpotShadowCount];
			gpu.ViewProjection = view.ViewProjection;
			// Section 6.8.6 step 3: atlasUV = tileUV * scale + offset, where the scale
			// is the tile's share of the atlas and the offset its origin.
			gpu.AtlasScaleOffset =
				glm::vec4(static_cast<float>(allocation.Size) / resolution, static_cast<float>(allocation.Size) / resolution,
					static_cast<float>(allocation.Left) / resolution, static_cast<float>(allocation.Top) / resolution);
			gpu.NearClip = view.NearClip;
			gpu.FarClip = view.FarClip;
			// Section 6.8.6's LightSizeUV: the source radius as a fraction of the tile,
			// which is what steps 5 and 6 scale their search and penumbra radii by. The
			// range does not enter: a UV of the tile is an angle, not a distance.
			gpu.LightSizeUV = view.TanHalfFov > 0.0f ? request.SourceRadius / (2.0f * view.TanHalfFov) : 0.0f;
			gpu.TanHalfFov = view.TanHalfFov;

			m_SpotShadowIndexByLight[request.LightIndex] = constants.SpotShadowCount;
			++constants.SpotShadowCount;
		}
		constants.SpotAtlasResolution = static_cast<float>(atlasResolution);

		// Section 6.8.6's last step: a light that got no tile is drawn without a shadow
		// and logged. Trace, because a scene with more spot lights than the preset
		// shadows is a scene that asked for it, not a fault.
		for (const uint32_t request : m_SpotShadowLayout.Unshadowed)
		{
			if (request < candidates.size())
			{
				BS_CORE_TRACE_TAG("Renderer", "spot light {} has no shadow tile: the atlas is full", candidates[request].LightIndex);
			}
		}
	}

	void SceneRenderer::LayoutPointShadowMaps(const RenderScene& scene)
	{
		m_PointShadowLayout = {};
		m_PointShadowIndexByLight.assign(scene.PointLights.size(), NoShadowIndex);
		ShadowConstants& constants = *m_ShadowConstantData;
		constants.PointShadowCount = 0;

		const uint32_t faceResolution = m_Resources.GetPointResolution();
		if (faceResolution == 0u || m_Resources.GetPointShadowCubes() == nullptr)
		{
			return;
		}
		// NOTE (M8): RenderSettings' MaxShadowedPointLights of section 6.11 does not
		// exist yet, so the cap is the preset's alone. When the settings arrive they
		// combine with this by taking the minimum.
		const ShadowPreset preset = GetShadowPreset(m_Resources.GetQuality());
		const uint32_t cap = preset.PointShadowCap;
		if (cap == 0u)
		{
			return;
		}

		const RenderCamera& camera = scene.Camera;
		const FrustumCulling::Frustum frustum = FrustumCulling::BuildFrustum(camera.Projection * camera.View);

		std::vector<PointShadowRequest> candidates;
		for (uint32_t index = 0; index < scene.PointLights.size(); ++index)
		{
			const RenderPointLight& light = scene.PointLights[index];
			if (!light.CastShadows || light.Range <= 0.0f)
			{
				continue;
			}
			if (!FrustumCulling::IntersectsSphere(frustum, light.Position, light.Range))
			{
				continue;
			}

			// Section 6.8.7's importance: how bright the light is and how much of the
			// frame its range covers, the second through the inverse-square law the
			// light itself is attenuated by.
			const glm::vec3 offset = light.Position - camera.Position;
			const float distance = std::max(glm::length(offset), 0.01f);
			const float coverage = std::min(1.0f, (light.Range * light.Range) / (distance * distance));
			const float brightest = std::max({ light.Color.r, light.Color.g, light.Color.b, 0.0f });

			PointShadowRequest request;
			request.Position = light.Position;
			request.Range = light.Range;
			request.SourceRadius = light.SourceRadius;
			request.Importance = std::clamp(light.Intensity * brightest * coverage, 0.0f, 1.0f);
			request.LightIndex = index;
			candidates.push_back(request);
		}

		m_PointShadowLayout = SelectPointShadows(candidates, cap);

		for (const PointShadowRequest& request : m_PointShadowLayout.Shadowed)
		{
			PointShadowGpu& gpu = constants.PointShadows[constants.PointShadowCount];
			gpu.Position = request.Position;
			gpu.NearClip = PointShadowNearClip(request.Range);
			gpu.FarClip = request.Range;
			gpu.SourceRadius = request.SourceRadius;
			gpu.CubeIndex = constants.PointShadowCount;
			// Section 6.8.7 step 1: a face covers 90 degrees, so one texel subtends
			// two faces' ninetieths, and the receiver's world texel is that angle
			// times its distance along the major axis.
			gpu.TexelAngle = 2.0f / static_cast<float>(faceResolution);

			m_PointShadowIndexByLight[request.LightIndex] = constants.PointShadowCount;
			++constants.PointShadowCount;
		}

		// The attribute is what keeps the dist preset building: its trace macros
		// expand to nothing, and an unused loop variable is an error under -Werror.
		for ([[maybe_unused]] const uint32_t lightIndex : m_PointShadowLayout.Unshadowed)
		{
			BS_CORE_TRACE_TAG("Renderer", "point light {} has no shadow cube: the cap of {} was reached", lightIndex, cap);
		}
	}

	nvrhi::GraphicsPipelineHandle SceneRenderer::GetShadowPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored, bool faceView)
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// The file name carries no extension: ShaderLibrary::Get looks up
		// engine://Shaders/<file>_<entry>.spirv.
		constexpr std::string_view file = "Shadow";
		const ShaderDefine alphaModeDefine{ .Name = "ALPHA_MODE", .Value = static_cast<int32_t>(alphaMode) };
		const std::vector<ShaderDefine> defines{ alphaModeDefine };
		nvrhi::ShaderHandle vertexShader = shaders->Get(file, "ShadowVS", nvrhi::ShaderType::Vertex, defines);
		// Section 6.8.2's second row: an alpha-clipped material runs ShadowMaskPS and
		// discards below the material's cutoff, so its pipeline carries the full
		// attribute layout and the material set, while an opaque caster draws with
		// position only and binds no material at all.
		const bool needsPixelShader = alphaMode != 0;
		nvrhi::ShaderHandle pixelShader =
			needsPixelShader ? shaders->Get(file, "ShadowMaskPS", nvrhi::ShaderType::Pixel, defines) : nvrhi::ShaderHandle();
		// Section 6.16 asks for the error rather than a degraded frame; here that
		// means skipping the caster, because Renderer::Initialize treats a missing
		// shadow blob as fatal only for the prepass.
		if (vertexShader == nullptr || (needsPixelShader && pixelShader == nullptr))
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		nvrhi::RenderState state;
		// Section 6.8.2: reversed-Z like the prepass, so a fragment nearer the light
		// writes a larger depth and passes a Greater test.
		state.depthStencilState.setDepthTestEnable(true);
		state.depthStencilState.setDepthWriteEnable(true);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Greater);
		// Section 6.8.2's -2.0 with no clamp. Under Greater the bias has to move the
		// fragment's depth towards the light for a caster to win against itself, which
		// is what keeps a grazing surface from shadowing itself in acne; a negative
		// slope-scaled bias does that.
		// NOTE (measured, does nothing on Vulkan): NVRHI only sets depthBiasEnable
		// when the integer constant bias is non-zero, so the slope factor below never
		// reaches the pipeline. It is kept because the spec asks for this state and
		// because a backend that does honour it should get it, but the grazing-angle
		// compensation the section wants cannot come from here: switching the stage on
		// with any slope that helps a grazing face (tested at -1 to -8) erases the
		// shadow of a caster resting on the ground, and "Shadows: contact hardening"
		// fails at every one of them. 6.8.5 step 4 does the compensation on the
		// receiver instead, where it can be scaled by the incidence angle.
		state.rasterState.setSlopeScaleDepthBias(-2.0f);
		state.rasterState.setDepthBiasClamp(0.0f);
		// Section 6.8.2: cull back faces unless the material is double-sided.
		state.rasterState.setCullMode(doubleSided ? nvrhi::RasterCullMode::None : nvrhi::RasterCullMode::Back);
		// CCW front faces (section 6.1.3). A mirrored item's world matrix has a
		// negative determinant, which flips the winding of every triangle, so it
		// draws with the winding inverted; the flag is part of the pipeline key, so
		// the two variants are separate cache entries. faceView flips it again for
		// section 6.8.7's cube faces, whose views have determinant -1 (6.1.4): a face's
		// triangles wind the other way in screen space, so keeping the usual winding
		// would cull the near side of every caster and draw the far one instead.
		state.rasterState.setFrontCounterClockwise(mirrored == faceView);

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = needsPixelShader ? Renderer::GetFullLayout() : Renderer::GetPositionOnlyLayout();
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		// The material set is in the key only when it is bound, so the two rows of
		// section 6.8.2 are separate cache entries.
		key.BindingLayouts = { Renderer::GetViewSetLayout(),
			needsPixelShader ? Renderer::GetMaterialSetLayout() : nvrhi::BindingLayoutHandle() };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	nvrhi::IFramebuffer* SceneRenderer::GetCascadeFramebuffer(uint32_t layer)
	{
		if (layer >= MaxCascadeCount)
		{
			return nullptr;
		}
		if (m_CascadeFramebuffers[layer])
		{
			return m_CascadeFramebuffers[layer].Get();
		}

		nvrhi::ITexture* map = m_Resources.GetCascadeShadowMap();
		if (map == nullptr)
		{
			return nullptr;
		}

		// One layer of the four-layer array, selected through the attachment's
		// subresource set.
		nvrhi::FramebufferDesc description;
		const nvrhi::TextureSubresourceSet slice(0, 1, layer, 1);
		description.setDepthAttachment(map, slice);

		m_CascadeFramebuffers[layer] = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_CascadeFramebuffers[layer])
		{
			BS_CORE_ERROR_TAG("Renderer", "the cascade-{} framebuffer of '{}' could not be created", layer, m_Specification.DebugName);
			return nullptr;
		}
		return m_CascadeFramebuffers[layer].Get();
	}

	uint32_t SceneRenderer::DrawShadowCasters(
		nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer, const nvrhi::ViewportState& viewport, bool faceView)
	{
		if (framebuffer == nullptr)
		{
			return 0;
		}

		uint32_t draws = 0;
		// NOTE (spec divergence): per-view culling. Section 6.8.2's Casters row and
		// section 6.4.6 both ask for a caster list per shadow view, culled against
		// that view's frustum. Nothing schedules one -- 16's M7 rows are the fit, PCSS,
		// transitions, spot, point and presets -- and no named test needs it, so every
		// shadow view draws every shadow-casting item. That is correct and only
		// slower: the map holds what the view's volume contains either way, because
		// anything outside it lands outside the clip volume and is discarded by the
		// rasteriser.
		for (const DrawBatch& batch : m_OpaqueBatches)
		{
			const Material* material = batch.MaterialAsset;
			if (material == nullptr || !batch.CastShadows)
			{
				continue;
			}
			// Section 6.8.2's two rows. A blended material casts nothing: there is no
			// alpha cutoff to discard at and a translucent surface that shadowed
			// everything behind it would be wrong far more often than right.
			const AlphaMode alpha = material->GetParameters().Alpha;
			if (alpha == AlphaMode::Blend)
			{
				continue;
			}
			const bool doubleSided = material->GetParameters().DoubleSided;
			nvrhi::GraphicsPipelineHandle pipeline =
				GetShadowPipeline(alpha == AlphaMode::Mask ? 1u : 0u, doubleSided, batch.Mirrored, faceView);
			if (pipeline == nullptr)
			{
				continue;
			}
			// Only the Mask row declares the material's layout: the Opaque row draws
			// with the position-only layout and no pixel shader, and nvrhi refuses a
			// binding set the pipeline does not declare.
			if (RecordBatchDraw(
					commandList, pipeline, framebuffer, viewport, batch, doubleSided, alpha == AlphaMode::Mask, m_ShadowViewBindingSet))
			{
				++draws;
			}
		}
		return draws;
	}

	uint32_t SceneRenderer::RenderShadowMaps(nvrhi::ICommandList* commandList)
	{
		if (m_ShadowViewConstants == nullptr)
		{
			return 0;
		}

		// Section 6.3.6 requires every binding the layout declares to be present in
		// the frame's set, so b3 is bound on every frame -- and nvrhi requires a
		// volatile constant buffer to be written before it is bound. A frame with no
		// shadow-casting light therefore writes a placeholder here rather than
		// skipping the binding: nothing samples it, because the shadow pass draws
		// nothing either.
		{
			const ShadowViewConstants placeholder{};
			commandList->writeBuffer(m_ShadowViewConstants.Get(), &placeholder, sizeof(placeholder));
		}

		uint32_t draws = 0;
		const uint32_t count = m_CascadeFit.CascadeCount;
		// A frame can have spot shadows and no sun, so the two halves are guarded
		// separately rather than by one early out.
		if (count > 0 && m_Resources.GetCascadeShadowMap() != nullptr)
		{
			const float edge = static_cast<float>(m_Resources.GetCascadeResolution());

			// The same treatment the prepass gives its attachments: nvrhi tracks
			// resource states per command list, so a layer that more than one frame
			// touches needs its prior state declared or the first pass to use it
			// reports an unknown one. The clear below then records a real transition
			// instead of suppressing one, and starting from Common discards last
			// frame's map, which is what section 6.6.2 wants.
			const nvrhi::TextureSubresourceSet entire(0, 1, 0, CascadeShadowLayerCount);
			commandList->beginTrackingTextureState(m_Resources.GetCascadeShadowMap(), entire, nvrhi::ResourceStates::Common);
			// Clearing the whole array in one call, before any render pass opens, is
			// the same work as clearing a layer per cascade and keeps the four layers
			// in one barrier.
			commandList->clearDepthStencilTexture(m_Resources.GetCascadeShadowMap(), entire, true, 0.0f, false, 0);

			for (uint32_t cascade = 0; cascade < count; ++cascade)
			{
				nvrhi::IFramebuffer* framebuffer = GetCascadeFramebuffer(cascade);
				if (framebuffer == nullptr)
				{
					break;
				}

				// Section 6.6.2: clear to 0.0, the far plane under reversed-Z, so a
				// texel nothing wrote is "infinitely far" and every surface is shadowed
				// by nothing there.
				nvrhi::ViewportState viewport;
				viewport.addViewportAndScissorRect(nvrhi::Viewport(edge, edge));

				// Section 6.4.7: b3 is written before every shadow view, so each
				// cascade gets its own write of the volatile buffer with its own
				// matrices.
				ShadowViewConstants view{};
				view.ViewProjection = m_CascadeFit.ViewProjection[cascade];
				// Section 6.8.2's Params: the light direction the cascade was fitted
				// to, and the cascade index, which section 6.8.5's lookup needs to
				// pick a layer.
				view.Params = glm::vec4(m_ShadowLightDirection, static_cast<float>(cascade));
				commandList->writeBuffer(m_ShadowViewConstants.Get(), &view, sizeof(view));

				draws += DrawShadowCasters(commandList, framebuffer, viewport, false);
			}
		}

		// Section 6.8.6's tiles share the pass: the same casters seen from each spot
		// light, into another atlas. And 6.8.7's cube faces, six per shadowed point
		// light.
		uint32_t spotViews = 0;
		uint32_t pointViews = 0;
		draws += RenderSpotShadowMaps(commandList, spotViews);
		draws += RenderPointShadowMaps(commandList, pointViews);

		// RendererStats.h: cascades plus spot tiles plus cube faces.
		m_Stats.ShadowViews = count + spotViews + pointViews;
		return draws;
	}

	nvrhi::IFramebuffer* SceneRenderer::GetSpotAtlasFramebuffer()
	{
		if (m_SpotAtlasFramebuffer)
		{
			return m_SpotAtlasFramebuffer.Get();
		}
		nvrhi::ITexture* atlas = m_Resources.GetSpotShadowAtlas();
		if (atlas == nullptr)
		{
			return nullptr;
		}

		// The whole atlas is the attachment and the tile is the viewport: section
		// 6.8.2 asks for the atlas tile's rectangle as both viewport and scissor,
		// which needs one framebuffer for the image and a rectangle per tile rather
		// than one framebuffer per tile.
		nvrhi::FramebufferDesc description;
		description.setDepthAttachment(atlas);
		m_SpotAtlasFramebuffer = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_SpotAtlasFramebuffer)
		{
			BS_CORE_ERROR_TAG("Renderer", "the spot atlas framebuffer of '{}' could not be created", m_Specification.DebugName);
			return nullptr;
		}
		return m_SpotAtlasFramebuffer.Get();
	}

	uint32_t SceneRenderer::RenderSpotShadowMaps(nvrhi::ICommandList* commandList, uint32_t& viewsRendered)
	{
		viewsRendered = 0;
		if (m_SpotShadowLayout.Allocations.empty() || m_ShadowViewConstants == nullptr)
		{
			return 0;
		}
		nvrhi::IFramebuffer* framebuffer = GetSpotAtlasFramebuffer();
		if (framebuffer == nullptr)
		{
			return 0;
		}

		// The whole atlas is cleared in one call, before any tile's viewport is set.
		// nvrhi's clear takes a subresource range and not a rectangle, so clearing
		// per tile would mean a render pass each; one clear of the image is a single
		// barrier and discards the tiles the allocator did not use this frame, which
		// is what a shared atlas has to do anyway.
		const nvrhi::TextureSubresourceSet entire{};
		commandList->beginTrackingTextureState(m_Resources.GetSpotShadowAtlas(), entire, nvrhi::ResourceStates::Common);
		commandList->clearDepthStencilTexture(m_Resources.GetSpotShadowAtlas(), entire, true, 0.0f, false, 0);

		uint32_t draws = 0;
		for (const SpotAtlasAllocation& allocation : m_SpotShadowLayout.Allocations)
		{
			const float size = static_cast<float>(allocation.Size);
			nvrhi::ViewportState viewport;
			// Section 6.8.2: the viewport is the tile's rectangle and the scissor is
			// the same rectangle, so a draw from one light cannot reach into its
			// neighbour's tile.
			viewport.addViewportAndScissorRect(
				nvrhi::Viewport(static_cast<float>(allocation.Left), static_cast<float>(allocation.Left) + size,
					static_cast<float>(allocation.Top), static_cast<float>(allocation.Top) + size, 0.0f, 1.0f));

			// Section 6.4.7: b3 is written before every shadow view.
			ShadowViewConstants view{};
			view.ViewProjection = m_ShadowConstantData->SpotShadows[allocation.RequestIndex].ViewProjection;
			commandList->writeBuffer(m_ShadowViewConstants.Get(), &view, sizeof(view));

			draws += DrawShadowCasters(commandList, framebuffer, viewport, false);
			++viewsRendered;
		}
		return draws;
	}

	nvrhi::IFramebuffer* SceneRenderer::GetPointShadowFramebuffer(uint32_t layer)
	{
		if (layer >= PointShadowLayerCount)
		{
			return nullptr;
		}
		if (m_PointShadowFramebuffers[layer])
		{
			return m_PointShadowFramebuffers[layer].Get();
		}
		nvrhi::ITexture* cubes = m_Resources.GetPointShadowCubes();
		if (cubes == nullptr)
		{
			return nullptr;
		}

		// One layer at a time, the way GetCascadeFramebuffer takes one cascade: the
		// array slice is cube * 6 + face (6.8.1), and a framebuffer binds its layer
		// through the attachment's subresource set.
		nvrhi::FramebufferDesc description;
		const nvrhi::TextureSubresourceSet slice(0, 1, layer, 1);
		description.setDepthAttachment(cubes, slice);
		m_PointShadowFramebuffers[layer] = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_PointShadowFramebuffers[layer])
		{
			BS_CORE_ERROR_TAG(
				"Renderer", "the point shadow layer {} framebuffer of '{}' could not be created", layer, m_Specification.DebugName);
			return nullptr;
		}
		return m_PointShadowFramebuffers[layer].Get();
	}

	uint32_t SceneRenderer::RenderPointShadowMaps(nvrhi::ICommandList* commandList, uint32_t& viewsRendered)
	{
		viewsRendered = 0;
		if (m_PointShadowLayout.Shadowed.empty() || m_ShadowViewConstants == nullptr)
		{
			return 0;
		}
		nvrhi::ITexture* cubes = m_Resources.GetPointShadowCubes();
		if (cubes == nullptr)
		{
			return 0;
		}

		// All 24 layers in one call, before any face's render pass opens: a clear per
		// layer would be 24 barriers where one is enough, and it discards the cubes
		// the cap left unused this frame. The subresource set has to name every
		// slice: a default one covers the first layer only, and the passes that bind
		// a cube the allocator skipped then report an unknown prior state.
		const nvrhi::TextureSubresourceSet entire(0, 1, 0, PointShadowLayerCount);
		commandList->beginTrackingTextureState(cubes, entire, nvrhi::ResourceStates::Common);
		commandList->clearDepthStencilTexture(cubes, entire, true, 0.0f, false, 0);

		const float edge = static_cast<float>(m_Resources.GetPointResolution());
		uint32_t draws = 0;
		for (uint32_t cube = 0; cube < m_PointShadowLayout.Shadowed.size(); ++cube)
		{
			const PointShadowRequest& request = m_PointShadowLayout.Shadowed[cube];
			for (uint32_t face = 0; face < PointShadowFaceCount; ++face)
			{
				nvrhi::IFramebuffer* framebuffer = GetPointShadowFramebuffer(cube * PointShadowFaceCount + face);
				if (framebuffer == nullptr)
				{
					continue;
				}

				nvrhi::ViewportState viewport;
				viewport.addViewportAndScissorRect(nvrhi::Viewport(0.0f, edge, 0.0f, edge, 0.0f, 1.0f));

				// Section 6.4.7: b3 is written before every shadow view, and a point
				// face is a shadow view like any other. Only its view-projection is
				// read by ShadowVS.
				ShadowViewConstants view{};
				view.ViewProjection = BuildPointFaceViewProjection(static_cast<Math::CubeFace>(face), request.Position, request.Range);
				commandList->writeBuffer(m_ShadowViewConstants.Get(), &view, sizeof(view));

				draws += DrawShadowCasters(commandList, framebuffer, viewport, true);
				++viewsRendered;
			}
		}
		return draws;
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
		// nvrhi tracks resource states per command list, and the previous frame left
		// both in a render-pass attachment layout, which a barrier outside a render
		// pass may not transition from (VUID-VkImageMemoryBarrier2-oldLayout-01209).
		// Declaring Common makes the clears' barriers start from UNDEFINED, which
		// discards what the previous frame wrote and is what section 6.6.2 wants
		// anyway.
		const nvrhi::TextureSubresourceSet entire{};
		commandList->beginTrackingTextureState(m_Resources.GetDepth(), entire, nvrhi::ResourceStates::Common);
		commandList->beginTrackingTextureState(m_Resources.GetNormals(), entire, nvrhi::ResourceStates::Common);
		commandList->clearDepthStencilTexture(m_Resources.GetDepth(), entire, true, 0.0f, false, 0);
		commandList->clearTextureFloat(m_Resources.GetNormals(), entire, { 0.0f, 0.0f, 0.0f, 0.0f });

		uint32_t draws = 0;
		for (const DrawBatch& batch : m_OpaqueBatches)
		{
			const Material* material = batch.MaterialAsset;
			if (material == nullptr)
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

			nvrhi::GraphicsPipelineHandle pipeline =
				GetDepthPrepassPipeline(alpha == AlphaMode::Mask ? 1u : 0u, doubleSided, batch.Mirrored);
			if (pipeline == nullptr)
			{
				continue;
			}

			if (RecordBatchDraw(commandList, pipeline, framebuffer, viewport, batch, doubleSided))
			{
				++draws;
			}
		}
		return draws;
	}

	nvrhi::GraphicsPipelineHandle SceneRenderer::GetForwardPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored, bool overdraw)
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		// Section 6.3.3: the forward pass has three permutation axes. SHADOW_QUALITY
		// comes from the preset of section 6.10.6, so the low quality draws the 3x3
		// PCF of 6.8.4 and the other three draw PCSS.
		constexpr std::string_view file = "ForwardLit";
		const std::vector<ShaderDefine> defines{
			{ .Name = "ALPHA_MODE",     .Value = static_cast<int32_t>(alphaMode)                                               },
            { .Name = "UNLIT",          .Value = 0                                                                             },
			{ .Name = "SHADOW_QUALITY", .Value = static_cast<int32_t>(GetShadowPreset(m_Resources.GetQuality()).ShadowQuality) }
		};
		nvrhi::ShaderHandle vertexShader = shaders->Get(file, "ForwardVS", nvrhi::ShaderType::Vertex, defines);
		nvrhi::ShaderHandle pixelShader = shaders->Get(file, "ForwardPS", nvrhi::ShaderType::Pixel, defines);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA16_FLOAT);
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		nvrhi::RenderState state;
		// Section 6.5.1: the depth test is GreaterOrEqual against the prepass's
		// depth and never writes it.
		state.depthStencilState.setDepthTestEnable(true);
		state.depthStencilState.setDepthWriteEnable(false);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		if (alphaMode == static_cast<uint32_t>(AlphaMode::Blend))
		{
			// Section 6.6.7: premultiplied blending. The shader has already
			// multiplied the colour by the alpha, so the source factor is One on
			// both colour and alpha and the destination is OneMinusSrcAlpha.
			state.blendState.setRenderTarget(0,
				nvrhi::BlendState::RenderTarget()
					.enableBlend()
					.setSrcBlend(nvrhi::BlendFactor::One)
					.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
					.setSrcBlendAlpha(nvrhi::BlendFactor::One)
					.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));
		}
		state.rasterState.setCullMode(doubleSided ? nvrhi::RasterCullMode::None : nvrhi::RasterCullMode::Back);
		// The winding rule of section 6.4.6, the same one the prepass uses, so the
		// two passes agree on which fragments are inside.
		state.rasterState.setFrontCounterClockwise(!mirrored);
		if (overdraw)
		{
			// Section 6.17's overdraw view counts fragments rather than shading
			// them: no depth test, so every surface of a pixel is drawn, and additive
			// blending, so the one tenth the shader writes per fragment accumulates.
			state.depthStencilState.setDepthTestEnable(false);
			state.blendState.setRenderTarget(0,
				nvrhi::BlendState::RenderTarget().enableBlend().setSrcBlend(nvrhi::BlendFactor::One).setDestBlend(nvrhi::BlendFactor::One));
		}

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

	nvrhi::IFramebuffer* SceneRenderer::GetForwardFramebuffer()
	{
		if (m_ForwardFramebuffer)
		{
			return m_ForwardFramebuffer.Get();
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(m_Resources.GetSceneColor());
		description.setDepthAttachment(m_Resources.GetDepth());
		m_ForwardFramebuffer = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_ForwardFramebuffer)
		{
			BS_CORE_ERROR_TAG("Renderer", "the forward framebuffer of '{}' could not be created", m_Specification.DebugName);
			return nullptr;
		}
		return m_ForwardFramebuffer.Get();
	}

	uint32_t SceneRenderer::RenderForwardOpaque(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		nvrhi::IFramebuffer* framebuffer = GetForwardFramebuffer();
		if (framebuffer == nullptr)
		{
			return 0;
		}

		const float width = static_cast<float>(GetInternalWidth());
		const float height = static_cast<float>(GetInternalHeight());
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		commandList->beginMarker("ForwardOpaque");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "ForwardOpaque");

		// Section 6.6.2: SceneColor is cleared to the camera's clear colour divided
		// by the frame's exposure, so a sky-less frame displays its clear colour at
		// its nominal value however the exposure adapted -- the tonemap multiplies
		// the frame by the same number the clear was divided by. When the sky draws
		// over every far-plane pixel there is nothing to see behind it, so the clear
		// is black and the sky's own cost is the only one paid.
		//
		// The exposure is the CPU copy of the previous frames' result, two frames
		// behind the GPU's (section 6.15's read-back lag); the clear is one number
		// out of the frame's whole HDR range and a two-frame-old multiplier is
		// indistinguishable from a current one at any adaptation speed.
		//
		// No beginTracking here: the frame resources are created with the state they
		// live in between frames (section 6.3.6.1), so NVRHI's tracker already knows
		// what the clear has to transition from.
		const nvrhi::TextureSubresourceSet entire{};
		glm::vec4 clear{ 0.0f, 0.0f, 0.0f, 1.0f };
		if (scene.Environment.Map == nullptr || !scene.Environment.ShowSkybox)
		{
			float exposure = m_Exposure;
			const bool usable = std::isfinite(exposure) && exposure > 0.0f;
			if (!usable)
			{
				exposure = 1.0f;
			}
			// Section 6.17's overdraw view is a count of fragments, and the tonemap
			// that displays it bypasses the exposure multiply of 6.10.6 step 3: the
			// number that multiply would produce is the answer, not a scale. The clear
			// then stays black. The camera's colour divided by an exposure nothing
			// multiplies back out is a colour that drifts with the adaptation, under a
			// ramp whose black is black.
			const glm::vec4 colour =
				scene.DebugView == DebugViewMode::Overdraw ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f) : scene.Camera.ClearColor;
			clear = glm::vec4(colour.x / exposure, colour.y / exposure, colour.z / exposure, colour.w);
		}
		commandList->clearTextureFloat(m_Resources.GetSceneColor(), entire, nvrhi::Color(clear.x, clear.y, clear.z, clear.w));

		uint32_t draws = 0;
		for (const DrawBatch& batch : m_OpaqueBatches)
		{
			const Material* material = batch.MaterialAsset;
			if (material == nullptr)
			{
				continue;
			}
			const AlphaMode alpha = material->GetParameters().Alpha;
			if (alpha == AlphaMode::Blend)
			{
				continue;
			}
			const bool doubleSided = material->GetParameters().DoubleSided;

			// Section 6.6.5: Opaque and Mask, in the prepass's order. The
			// permutation repeats the clip, which keeps derivatives consistent.
			// Section 6.17's overdraw view changes the render state of this pass and
			// nothing else about it.
			nvrhi::GraphicsPipelineHandle pipeline = GetForwardPipeline(
				alpha == AlphaMode::Mask ? 1u : 0u, doubleSided, batch.Mirrored, scene.DebugView == DebugViewMode::Overdraw);
			if (pipeline == nullptr)
			{
				continue;
			}

			if (RecordBatchDraw(commandList, pipeline, framebuffer, viewport, batch, doubleSided))
			{
				++draws;
			}
		}

		EndPassTimer(commandList, timer);
		commandList->endMarker();
		return draws;
	}

	// Section 6.6.6: the skybox pass.
	//
	// The vertex stage is the shared Common/Fullscreen.hlsl one: the fullscreen
	// triangle sits at NDC z = 0, which is the far plane in this engine's reversed-Z
	// (section 6.1.3), so depth-testing GreaterOrEqual against a Depth buffer cleared
	// to 0.0 lets the sky through exactly where nothing drew. Moving the triangle to a
	// negative NDC z would push it outside the range the projection can address and
	// the whole pass would rasterise nothing.
	nvrhi::GraphicsPipelineHandle SceneRenderer::GetSkyboxPipeline()
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		nvrhi::ShaderHandle vertexShader = shaders->Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = shaders->Get("Skybox.hlsl", "SkyboxPS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		// Section 6.6.2: the skybox draws into SceneColor, which is RGBA16_FLOAT, and
		// depth-tests against the prepass's depth attachment.
		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA16_FLOAT);
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		nvrhi::RenderState state;
		// Reversed-Z (section 6.1.1): the depth clear 0.0 is the far plane, so a
		// fragment is nearer when it is greater, and a pixel nothing drew still holds
		// 0.0 and passes a GreaterOrEqual test. The triangle itself is at NDC z = 0,
		// which is that same far plane (section 6.1.3).
		state.depthStencilState.setDepthTestEnable(true);
		// Never written: the skybox is the last thing behind everything else, and a
		// depth write here would make the transparent pass's own depth test fail.
		state.depthStencilState.setDepthWriteEnable(false);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		// A full-screen triangle has no winding to cull (section 6.6.6).
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		state.blendState.setRenderTarget(0, nvrhi::BlendState::RenderTarget().disableBlend());

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = nullptr;
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State = state;
		// Set 0 only: the skybox reads the view constants and nothing else, so a
		// material set would be a layout the pipeline never declares.
		key.BindingLayouts = { Renderer::GetViewSetLayout() };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	bool SceneRenderer::RenderSkybox(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		if (commandList == nullptr || m_ViewBindingSet == nullptr)
		{
			return false;
		}
		// Section 6.6.6: a scene with no environment map has no sky to draw, and one
		// that asks not to show it draws none either. Either way the pixels behind
		// stay whatever SceneColor was cleared to.
		if (scene.Environment.Map == nullptr || !scene.Environment.ShowSkybox)
		{
			return false;
		}
		// Section 6.17's overdraw view counts the fragments of the meshes and nothing
		// else, and a sky drawn behind them would add one to every pixel of the frame.
		if (scene.DebugView == DebugViewMode::Overdraw)
		{
			return false;
		}
		nvrhi::GraphicsPipelineHandle pipeline = GetSkyboxPipeline();
		nvrhi::IFramebuffer* framebuffer = GetForwardFramebuffer();
		if (pipeline == nullptr || framebuffer == nullptr)
		{
			return false;
		}

		commandList->beginMarker("Skybox");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "Skybox");
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(
			nvrhi::Viewport(static_cast<float>(GetInternalWidth()), static_cast<float>(GetInternalHeight())));

		nvrhi::GraphicsState state;
		state.setPipeline(pipeline);
		state.setFramebuffer(framebuffer);
		state.setViewport(viewport);
		state.addBindingSet(m_ViewBindingSet);
		commandList->setGraphicsState(state);

		// The view layout declares the 8-byte push-constant range of section 6.3.6,
		// so the validation layer wants it set after every setGraphicsState even
		// though no skybox shader reads it.
		const DrawConstants drawConstants{};
		commandList->setPushConstants(&drawConstants, sizeof(drawConstants));

		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		EndPassTimer(commandList, timer);
		commandList->endMarker();
		return true;
	}

	uint32_t SceneRenderer::RenderForwardTransparent(nvrhi::ICommandList* commandList)
	{
		nvrhi::IFramebuffer* framebuffer = GetForwardFramebuffer();
		if (framebuffer == nullptr)
		{
			return 0;
		}

		const float width = static_cast<float>(GetInternalWidth());
		const float height = static_cast<float>(GetInternalHeight());
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		commandList->beginMarker("ForwardTransparent");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "ForwardTransparent");

		// Section 6.6.7: the Blend items one at a time, back to front, which is the
		// order Prepare sorted them into. The framebuffer is SceneColor and Depth,
		// the same one pass 5 drew into, and neither is cleared here: a transparent
		// surface blends over whatever the opaque pass left behind.
		uint32_t draws = 0;
		for (const DrawBatch& batch : m_TransparentBatches)
		{
			const Material* material = batch.MaterialAsset;
			if (material == nullptr)
			{
				continue;
			}
			const bool doubleSided = material->GetParameters().DoubleSided;

			nvrhi::GraphicsPipelineHandle pipeline =
				GetForwardPipeline(static_cast<uint32_t>(AlphaMode::Blend), doubleSided, batch.Mirrored);
			if (pipeline == nullptr)
			{
				continue;
			}

			if (RecordBatchDraw(commandList, pipeline, framebuffer, viewport, batch, doubleSided))
			{
				++draws;
			}
		}

		// NOTE (M14.4): the world texts of section 6.13.5 are drawn here too,
		// sorted back to front among themselves after every transparent mesh. Text
		// rendering is M14.4 of 16-ImplementationPlan.md.
		EndPassTimer(commandList, timer);
		commandList->endMarker();
		return draws;
	}

	// Section 6.17's wireframe view: the frame's meshes drawn again as lines over the
	// lit result. The vertex stage is the forward one, so the instances, the meshes
	// and the materials are the very ones pass 5 drew; only the pixel stage and the
	// rasteriser's fill mode differ.
	nvrhi::GraphicsPipelineHandle SceneRenderer::GetWireframePipeline()
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		const std::vector<ShaderDefine> defines{
			{ .Name = "ALPHA_MODE",     .Value = 0																			 },
            { .Name = "UNLIT",          .Value = 0                                                                             },
			{ .Name = "SHADOW_QUALITY", .Value = static_cast<int32_t>(GetShadowPreset(m_Resources.GetQuality()).ShadowQuality) }
		};
		nvrhi::ShaderHandle vertexShader = shaders->Get("ForwardLit.hlsl", "ForwardVS", nvrhi::ShaderType::Vertex, defines);
		nvrhi::ShaderHandle pixelShader = shaders->Get("Wireframe.hlsl", "WireframePS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA16_FLOAT);
		framebufferInfo.depthFormat = nvrhi::Format::D32;

		nvrhi::RenderState state;
		// The same depth test as the forward pass, so a line hidden behind geometry
		// stays hidden, and no depth write, so the overlay cannot corrupt the depth
		// the next frame's passes read.
		state.depthStencilState.setDepthTestEnable(true);
		state.depthStencilState.setDepthWriteEnable(false);
		state.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		state.rasterState.setFillMode(nvrhi::RasterFillMode::Wireframe);
		state.rasterState.setCullMode(nvrhi::RasterCullMode::None);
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

	uint32_t SceneRenderer::RenderWireframe(nvrhi::ICommandList* commandList)
	{
		nvrhi::IFramebuffer* framebuffer = GetForwardFramebuffer();
		nvrhi::GraphicsPipelineHandle pipeline = GetWireframePipeline();
		if (framebuffer == nullptr || pipeline == nullptr)
		{
			return 0;
		}

		const float width = static_cast<float>(GetInternalWidth());
		const float height = static_cast<float>(GetInternalHeight());
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		commandList->beginMarker("Wireframe");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "Wireframe");

		uint32_t draws = 0;
		// Every visible mesh, opaque and transparent alike: the view is about the
		// shape of the frame's geometry, and a transparent surface is geometry too.
		for (const std::vector<DrawBatch>* batches : { &m_OpaqueBatches, &m_TransparentBatches })
		{
			for (const DrawBatch& batch : *batches)
			{
				const Material* material = batch.MaterialAsset;
				if (material == nullptr)
				{
					continue;
				}
				const bool doubleSided = material->GetParameters().DoubleSided;
				if (RecordBatchDraw(commandList, pipeline, framebuffer, viewport, batch, doubleSided))
				{
					++draws;
				}
			}
		}

		EndPassTimer(commandList, timer);
		commandList->endMarker();
		return draws;
	}

	nvrhi::ITexture* SceneRenderer::GetDepth() const
	{
		return m_Resources.GetDepth();
	}

	nvrhi::ITexture* SceneRenderer::GetOutput() const
	{
		return m_Resources.GetOutput();
	}

	nvrhi::GraphicsPipelineHandle SceneRenderer::GetPostPipeline(
		std::string_view file, std::string_view entry, std::string_view defineName, int32_t defineValue)
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		nvrhi::ShaderHandle vertexShader = shaders->Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		const std::vector<ShaderDefine> permutations{
			{ .Name = std::string(defineName), .Value = defineValue }
		};
		nvrhi::ShaderHandle pixelShader = shaders->Get(file, entry, nvrhi::ShaderType::Pixel, permutations);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		// Section 6.3.8: the fullscreen triangle reads no vertex buffers, so the
		// key carries no input layout. Both post targets are RGBA8_UNORM and
		// neither pass has depth or blending (section 6.6.1 passes 11 and 12).
		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA8_UNORM);

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = nullptr;
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State.blendState.setRenderTarget(0, nvrhi::BlendState::RenderTarget().disableBlend());
		key.State.depthStencilState.setDepthTestEnable(false);
		key.State.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		// A post pass reads no material, so set 1 is its own constants and its input
		// texture rather than the material layout (section 6.3.6).
		key.BindingLayouts = { Renderer::GetViewSetLayout(), Renderer::GetPostSetLayout() };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	nvrhi::IFramebuffer* SceneRenderer::GetTonemapFramebuffer()
	{
		if (m_TonemapFramebuffer)
		{
			return m_TonemapFramebuffer.Get();
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(m_Resources.GetLdr());
		m_TonemapFramebuffer = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_TonemapFramebuffer)
		{
			BS_CORE_ERROR_TAG("Renderer", "the tonemap framebuffer of '{}' could not be created", m_Specification.DebugName);
			return nullptr;
		}
		return m_TonemapFramebuffer.Get();
	}

	nvrhi::IFramebuffer* SceneRenderer::GetOutputFramebuffer()
	{
		if (m_OutputFramebuffer)
		{
			return m_OutputFramebuffer.Get();
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(m_Resources.GetOutput());
		m_OutputFramebuffer = m_Device->GetDevice()->createFramebuffer(description);
		if (!m_OutputFramebuffer)
		{
			BS_CORE_ERROR_TAG("Renderer", "the output framebuffer of '{}' could not be created", m_Specification.DebugName);
			return nullptr;
		}
		return m_OutputFramebuffer.Get();
	}

	// The set-1 binding of a post pass. Section 6.10.4 binds a pass's input in the
	// BaseColorMap slot, so the set is built against the material layout. A binding
	// set has to carry every binding its layout declares (NVRHI's validation layer
	// rejects a partial one), so the four slots a post pass has no use for get the
	// section 6.3.6 fallbacks: the built-in White and FlatNormal textures with a
	// linear sampler each, and a zeroed MaterialConstants that no post shader reads.
	//
	// The set is created every frame and never cached. NVRHI places a binding set's
	// SRV barriers only when the set differs from the one currently bound, and a
	// post pass's input is a frame target that earlier passes in the same frame used
	// as a colour attachment: a cached set would be recognised as already bound and
	// sample the image while it is still in its attachment layout.
	nvrhi::BindingSetHandle SceneRenderer::RecordPostInput(nvrhi::ITexture* source)
	{
		if (source == nullptr || m_PostConstants == nullptr)
		{
			return nullptr;
		}

		// Set 1 of a post pass is its own layout: the pass's constants and the one
		// texture it reads. It binds no sampler and no material, so unlike the mesh
		// passes there is nothing here that needs a substitute.
		nvrhi::BindingSetDesc description;
		description.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_PostConstants.Get()));
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, source));

		nvrhi::BindingSetHandle set = m_Device->GetDevice()->createBindingSet(description, Renderer::GetPostSetLayout());
		if (!set)
		{
			BS_CORE_ERROR_TAG("Renderer", "the post input set of '{}' could not be created", m_Specification.DebugName);
			return nullptr;
		}
		// The command list holds a reference to a bound set until it runs
		// (BindingSetDesc::trackLiveness), so the previous frame's set stays alive
		// until then even though this overwrites the member.
		return set;
	}

	// Records one fullscreen pass: the triangle of section 6.3.8 over `framebuffer`
	// at `width` x `height`, reading `source` through `input`.
	bool SceneRenderer::RecordFullscreenPass(nvrhi::ICommandList* commandList, nvrhi::GraphicsPipelineHandle pipeline,
		nvrhi::IFramebuffer* framebuffer, float width, float height, nvrhi::IBindingSet* input, bool bindView)
	{
		if (pipeline == nullptr || framebuffer == nullptr || input == nullptr)
		{
			return false;
		}

		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		nvrhi::GraphicsState state;
		state.setPipeline(pipeline);
		state.setFramebuffer(framebuffer);
		state.setViewport(viewport);
		// Section 6.6.1: set 0 is still this frame's view, so a post pass reads the
		// same view constants and samplers as a mesh pass. The present pass is the
		// exception: its layouts are those of section 6.6.9.
		if (bindView)
		{
			state.addBindingSet(m_ViewBindingSet);
		}
		state.addBindingSet(input);
		commandList->setGraphicsState(state);

		if (bindView)
		{
			// The view layout declares the 8-byte push-constant range of section
			// 6.3.6, so the validation layer wants it set after every
			// setGraphicsState even though no fullscreen shader reads it.
			const DrawConstants drawConstants{};
			commandList->setPushConstants(&drawConstants, sizeof(drawConstants));
		}

		// The vertex shader emits three vertices from SV_VertexID alone.
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		return true;
	}

	void SceneRenderer::RenderTonemap(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		// Section 6.10.4's step 2 settings. A post pass binds nothing of set 0, so
		// they travel in a constant buffer of set 1, written here on the frame's
		// command list.
		m_PostConstantData->Tonemap.BloomEnabled = scene.PostProcess.Bloom ? 1u : 0u;
		m_PostConstantData->Tonemap.BloomIntensity = scene.PostProcess.BloomIntensity;
		m_PostConstantData->Tonemap.Vignette = scene.PostProcess.Vignette;
		// Section 6.17: the three views that are not pictures of the frame bypass
		// steps 2 to 5 with this number, which is the same one ViewConstants carries.
		m_PostConstantData->Tonemap.DebugView = static_cast<uint32_t>(scene.DebugView);
		m_PostConstantData->Fxaa.InputTexelSize = { 1.0f / static_cast<float>(GetInternalWidth()),
			1.0f / static_cast<float>(GetInternalHeight()) };
		m_PostConstantData->Fxaa.Unused = { 0.0f, 0.0f };
		if (m_PostConstants != nullptr)
		{
			commandList->writeBuffer(m_PostConstants.Get(), m_PostConstantData.get(), sizeof(PostPassConstants));
		}

		nvrhi::IFramebuffer* framebuffer = GetTonemapFramebuffer();
		const nvrhi::BindingSetHandle input = RecordPostInput(m_Resources.GetSceneColor());
		if (framebuffer == nullptr || !input)
		{
			return;
		}

		commandList->beginMarker("Tonemap");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "Tonemap");

		// Section 6.10.4's step 4, whose selection is a permutation rather than a
		// branch: one pipeline per tonemapper, taken from the scene's setting, so a
		// scene that leaves it at ACES compiles no AgX. The enum's values are the
		// permutation's (Common/Permutations.hlsli), and GetPostPipeline caches one
		// pipeline per define value.
		RecordFullscreenPass(commandList,
			GetPostPipeline("Tonemap.hlsl", "TonemapPS", "TONEMAPPER", static_cast<int32_t>(scene.PostProcess.ToneMapper)), framebuffer,
			static_cast<float>(GetInternalWidth()), static_cast<float>(GetInternalHeight()), input);

		EndPassTimer(commandList, timer);
		commandList->endMarker();
	}

	void SceneRenderer::RenderAntiAliasing(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		nvrhi::IFramebuffer* framebuffer = GetOutputFramebuffer();
		const nvrhi::BindingSetHandle input = RecordPostInput(m_Resources.GetLdr());
		if (framebuffer == nullptr || !input)
		{
			return;
		}

		commandList->beginMarker("AntiAliasing");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "AntiAliasing");

		// Section 6.10.7's choice is a permutation for the same reason the
		// tonemapper's is: FXAA off has to stay a plain bilinear copy so that the
		// RenderScale resample is not filtered, and a scene that never turns it on
		// should not pay for the search. The shader reads the texture it searches in
		// the same slot the tonemap's input sat in, so the texel size written above
		// is this pass's too.
		// FxaaPermutationOff and FxaaPermutationOn of ShaderInterop.h, which are
		// Common/Permutations.hlsli's two values. AntiAliasingMode has no values in
		// common with them, so the permutation is chosen rather than cast.
		const int32_t fxaa = scene.PostProcess.AA == AntiAliasingMode::FXAA ? static_cast<int32_t>(FxaaPermutationOn)
																			: static_cast<int32_t>(FxaaPermutationOff);
		RecordFullscreenPass(commandList, GetPostPipeline("Fxaa.hlsl", "FxaaPS", "FXAA", fxaa), framebuffer,
			static_cast<float>(m_Resources.GetOutputWidth()), static_cast<float>(m_Resources.GetOutputHeight()), input);

		EndPassTimer(commandList, timer);
		commandList->endMarker();
	}

	// Pass 14 (section 6.6.9): Output into the swapchain image, a 1:1 copy that
	// also does the RGBA to BGRA swizzle. Only the runtime's renderer runs it; the
	// editor shows Output in an ImGui image instead.
	void SceneRenderer::RenderPresent(nvrhi::ICommandList* commandList)
	{
		nvrhi::IFramebuffer* framebuffer = m_Device->GetBackbufferFramebuffer();
		nvrhi::ITexture* backbuffer = m_Device->GetBackbuffer();
		if (framebuffer == nullptr || backbuffer == nullptr)
		{
			return;
		}

		const nvrhi::BindingSetHandle input = RecordPresentInput(m_Resources.GetOutput());
		if (input == nullptr)
		{
			return;
		}

		// The swapchain image was just acquired and is in an undefined layout with
		// no access (section 6.2.7 step 7), and this command list has no record of
		// it, so it is declared Common: the pass overwrites every pixel and a
		// barrier from UNDEFINED is the only legal one here.
		commandList->beginTrackingTextureState(backbuffer, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);

		commandList->beginMarker("Present");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "Present");
		RecordFullscreenPass(commandList, GetPresentPipeline(), framebuffer, static_cast<float>(m_Device->GetBackbufferWidth()),
			static_cast<float>(m_Device->GetBackbufferHeight()), input, false);
		EndPassTimer(commandList, timer);
		commandList->endMarker();
	}

	nvrhi::GraphicsPipelineHandle SceneRenderer::GetPresentPipeline()
	{
		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return nullptr;
		}

		nvrhi::ShaderHandle vertexShader = shaders->Get("Common/Fullscreen.hlsl", "FullscreenVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle pixelShader = shaders->Get("Present.hlsl", "PresentPS", nvrhi::ShaderType::Pixel);
		if (vertexShader == nullptr || pixelShader == nullptr)
		{
			return nullptr;
		}

		// The key carries the swapchain format, which is BGRA8_UNORM windowed and
		// RGBA8_UNORM headless (section 6.2.4), so the two do not share a pipeline.
		nvrhi::FramebufferInfo framebufferInfo;
		framebufferInfo.colorFormats.push_back(m_Device->GetBackbufferFormat());

		GraphicsPipelineKey key;
		key.VertexShader = vertexShader;
		key.PixelShader = pixelShader;
		key.InputLayout = nullptr;
		key.Topology = nvrhi::PrimitiveType::TriangleList;
		key.State.blendState.setRenderTarget(0, nvrhi::BlendState::RenderTarget().disableBlend());
		key.State.depthStencilState.setDepthTestEnable(false);
		key.State.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		key.BindingLayouts = { Renderer::GetPresentLayout(), nullptr };
		key.FramebufferInfo = framebufferInfo;
		return pipelines->GetGraphics(key);
	}

	// The single binding of section 6.6.9: Output in t0 and PointClamp in s0. Like
	// a post input set it is created every frame, because NVRHI places a set's
	// barriers only when the set differs from the one bound before.
	nvrhi::BindingSetHandle SceneRenderer::RecordPresentInput(nvrhi::ITexture* source)
	{
		const std::span<const nvrhi::SamplerHandle> samplers = Renderer::GetViewSamplers();
		if (source == nullptr || samplers.empty())
		{
			return nullptr;
		}

		nvrhi::BindingSetDesc description;
		description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, source));
		description.addItem(nvrhi::BindingSetItem::Sampler(0, samplers[PointClampSampler].Get()));

		nvrhi::BindingSetHandle set = m_Device->GetDevice()->createBindingSet(description, Renderer::GetPresentLayout());
		if (!set)
		{
			BS_CORE_ERROR_TAG("Renderer", "the present input set of '{}' could not be created", m_Specification.DebugName);
		}
		return set;
	}

	nvrhi::ITexture* SceneRenderer::GetSceneColor() const
	{
		return m_Resources.GetSceneColor();
	}

	void SceneRenderer::BuildLightList(const RenderScene& scene)
	{
		m_LightData.clear();
		if (scene.PointLights.empty() && scene.SpotLights.empty())
		{
			return;
		}

		const glm::mat4 viewProjection = scene.Camera.Projection * scene.Camera.View;
		const FrustumCulling::Frustum frustum = FrustumCulling::BuildFrustum(viewProjection);

		// One entry per light, kept with the priority that decides who survives
		// the cap: Intensity * max(Color) / max(distance^2, 1), section 6.6.4.
		struct Candidate
		{
			LightData Data;
			float Priority;
			bool IsSpot;
		};

		std::vector<Candidate> candidates;
		candidates.reserve(scene.PointLights.size() + scene.SpotLights.size());

		auto radiance = [](const glm::vec3& color, float intensity)
		{ return glm::vec3(color.r * intensity, color.g * intensity, color.b * intensity); };
		auto priority = [&](const glm::vec3& color, float intensity, const glm::vec3& position)
		{
			const float brightest = std::max({ color.r, color.g, color.b, 0.0f });
			const glm::vec3 offset = position - scene.Camera.Position;
			const float distanceSquared = glm::dot(offset, offset);
			return intensity * brightest / std::max(distanceSquared, 1.0f);
		};

		for (uint32_t lightIndex = 0; lightIndex < scene.PointLights.size(); ++lightIndex)
		{
			const RenderPointLight& light = scene.PointLights[lightIndex];
			// A light with no range lights nothing, so it is not submitted.
			if (light.Range <= 0.0f)
			{
				continue;
			}
			if (!FrustumCulling::IntersectsSphere(frustum, light.Position, light.Range))
			{
				continue;
			}
			LightData data{};
			data.Position = light.Position;
			data.Range = light.Range;
			data.Radiance = radiance(light.Color, light.Intensity);
			data.SourceRadius = light.SourceRadius;
			data.Type = static_cast<uint32_t>(LightType::Point);
			// Section 6.8.7's ShadowIndex: the cube LayoutPointShadowMaps gave this
			// light, or NoShadowIndex when it casts nothing or the cap was reached.
			data.ShadowIndex = lightIndex < m_PointShadowIndexByLight.size() ? m_PointShadowIndexByLight[lightIndex] : NoShadowIndex;
			data.InverseRangeSquared = 1.0f / (light.Range * light.Range);
			candidates.push_back(Candidate{ data, priority(light.Color, light.Intensity, light.Position), false });
		}

		for (uint32_t lightIndex = 0; lightIndex < scene.SpotLights.size(); ++lightIndex)
		{
			const RenderSpotLight& light = scene.SpotLights[lightIndex];
			if (light.Range <= 0.0f)
			{
				continue;
			}
			// The conservative bounding sphere of the cone (Wronski 2017): a
			// narrow cone reaches further than its range in one direction, so the
			// sphere is bigger than the range when the cone is narrow.
			const float cosOuter = std::cos(light.OuterAngle);
			glm::vec3 sphereCenter = light.Position;
			float sphereRadius = light.Range;
			if (light.OuterAngle > QuarterTurn)
			{
				sphereCenter = light.Position + light.Direction * (light.Range * cosOuter);
				sphereRadius = light.Range * std::sin(light.OuterAngle);
			}
			else if (std::abs(cosOuter) > 0.0f)
			{
				const float reach = light.Range / (2.0f * cosOuter);
				sphereCenter = light.Position + light.Direction * reach;
				sphereRadius = reach;
			}
			if (!FrustumCulling::IntersectsSphere(frustum, sphereCenter, sphereRadius))
			{
				continue;
			}
			LightData data{};
			data.Position = light.Position;
			data.Range = light.Range;
			data.Radiance = radiance(light.Color, light.Intensity);
			data.SourceRadius = light.SourceRadius;
			data.Direction = glm::normalize(light.Direction);
			data.CosOuterAngle = cosOuter;
			data.CosInnerAngle = std::cos(light.InnerAngle);
			data.Type = static_cast<uint32_t>(LightType::Spot);
			// Section 6.8.6's ShadowIndex: the tile LayoutSpotShadowMaps gave this
			// light, or NoShadowIndex when it casts nothing or the atlas was full.
			data.ShadowIndex = lightIndex < m_SpotShadowIndexByLight.size() ? m_SpotShadowIndexByLight[lightIndex] : NoShadowIndex;
			data.InverseRangeSquared = 1.0f / (light.Range * light.Range);
			candidates.push_back(Candidate{ data, priority(light.Color, light.Intensity, light.Position), true });
		}

		if (candidates.size() > MaxLights)
		{
			// Keep the brightest MaxLights (section 6.6.4), then Warn once per
			// second rather than once per frame.
			std::nth_element(candidates.begin(), candidates.begin() + MaxLights, candidates.end(),
				[](const Candidate& left, const Candidate& right) { return left.Priority > right.Priority; });
			candidates.erase(candidates.begin() + MaxLights, candidates.end());

			const auto now = std::chrono::steady_clock::now();
			if (now - m_LastLightCapWarn > std::chrono::seconds(1))
			{
				m_LastLightCapWarn = now;
				BS_CORE_WARN_TAG("Renderer", "more than {} lights are visible in '{}'; the {} least important were dropped", MaxLights,
					m_Specification.DebugName, scene.PointLights.size() + scene.SpotLights.size() - MaxLights);
			}
		}

		// Points first, then spots (section 6.6.4), so a forward pass can walk
		// the point range and the spot range without testing the type. The groups
		// are rebuilt in order rather than partitioned in place: Candidate holds a
		// 16-byte-aligned LightData, and std::stable_partition allocates its
		// temporary buffer through aligned_storage, which MSVC refuses to give an
		// extended alignment unless the whole build opts into it.
		std::vector<Candidate> ordered;
		ordered.reserve(candidates.size());
		for (const Candidate& candidate : candidates)
		{
			if (!candidate.IsSpot)
			{
				ordered.push_back(candidate);
			}
		}
		for (const Candidate& candidate : candidates)
		{
			if (candidate.IsSpot)
			{
				ordered.push_back(candidate);
			}
		}
		candidates = std::move(ordered);

		m_LightData.reserve(candidates.size());
		for (const Candidate& candidate : candidates)
		{
			m_LightData.push_back(candidate.Data);
		}
		m_Stats.Lights = static_cast<uint32_t>(m_LightData.size());
	}

	void SceneRenderer::CreateClusterBuffers()
	{
		if (m_Device == nullptr)
		{
			return;
		}

		nvrhi::IDevice* device = m_Device->GetDevice();

		// Section 6.6.4: Lights, at most 1024 entries. It is read by the culling
		// dispatch and later by every pass, so it never needs a UAV view.
		{
			nvrhi::BufferDesc description;
			description.byteSize = MaxLights * sizeof(LightData);
			description.structStride = sizeof(LightData);
			description.canHaveTypedViews = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.keepInitialState = true;
			description.debugName = std::format("{}/Lights", m_Specification.DebugName);
			m_LightBuffer = device->createBuffer(description);
			if (m_LightBuffer == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the light buffer of '{}' could not be created", m_Specification.DebugName);
			}
		}

		// ClusterAABBs is written by ClusterBuildCS and read by LightCullingCS, so
		// it needs both a UAV and an SRV view.
		{
			nvrhi::BufferDesc description;
			description.byteSize = ClusterTotal * sizeof(ClusterAABB);
			description.structStride = sizeof(ClusterAABB);
			description.canHaveTypedViews = true;
			description.canHaveUAVs = true;
			description.initialState = nvrhi::ResourceStates::UnorderedAccess;
			description.keepInitialState = true;
			description.debugName = std::format("{}/ClusterAABBs", m_Specification.DebugName);
			m_ClusterAabbs = device->createBuffer(description);
			if (m_ClusterAabbs == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the cluster AABB buffer of '{}' could not be created", m_Specification.DebugName);
			}
		}

		{
			nvrhi::BufferDesc description;
			description.byteSize = ClusterTotal * sizeof(uint32_t);
			description.structStride = sizeof(uint32_t);
			description.canHaveTypedViews = true;
			description.canHaveUAVs = true;
			description.initialState = nvrhi::ResourceStates::UnorderedAccess;
			description.keepInitialState = true;
			description.debugName = std::format("{}/ClusterLightCounts", m_Specification.DebugName);
			m_ClusterLightCounts = device->createBuffer(description);
			if (m_ClusterLightCounts == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the cluster light-count buffer of '{}' could not be created", m_Specification.DebugName);
			}
		}

		{
			nvrhi::BufferDesc description;
			description.byteSize = static_cast<uint64_t>(ClusterTotal) * ClusterMaxLights * sizeof(uint32_t);
			description.structStride = sizeof(uint32_t);
			description.canHaveTypedViews = true;
			description.canHaveUAVs = true;
			description.initialState = nvrhi::ResourceStates::UnorderedAccess;
			description.keepInitialState = true;
			description.debugName = std::format("{}/ClusterLightIndices", m_Specification.DebugName);
			m_ClusterLightIndices = device->createBuffer(description);
			if (m_ClusterLightIndices == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the cluster light-index buffer of '{}' could not be created", m_Specification.DebugName);
			}
		}

		// RendererFeedback is the four counters of section 6.6.4. Only [0] is
		// written so far; the rest are for the passes that follow.
		{
			nvrhi::BufferDesc description;
			description.byteSize = 16;
			description.structStride = sizeof(uint32_t);
			description.canHaveTypedViews = true;
			description.canHaveUAVs = true;
			description.initialState = nvrhi::ResourceStates::UnorderedAccess;
			description.keepInitialState = true;
			description.debugName = std::format("{}/RendererFeedback", m_Specification.DebugName);
			m_RendererFeedback = device->createBuffer(description);
			if (m_RendererFeedback == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the renderer feedback buffer of '{}' could not be created", m_Specification.DebugName);
			}
		}

		// The staging copies are read from the CPU, so the buffer asks for CPU
		// read access and NVRHI's allocator puts it in HOST_VISIBLE | HOST_CACHED
		// memory. It is a copy destination only, so its state never changes.
		for (uint32_t index = 0; index < GraphicsDevice::FramesInFlight; ++index)
		{
			nvrhi::BufferDesc description;
			description.byteSize = 16;
			description.cpuAccess = nvrhi::CpuAccessMode::Read;
			description.initialState = nvrhi::ResourceStates::CopyDest;
			description.keepInitialState = true;
			description.debugName = std::format("{}/RendererFeedbackStaging{}", m_Specification.DebugName, index);
			m_FeedbackStaging[index] = device->createBuffer(description);
			if (m_FeedbackStaging[index] == nullptr)
			{
				BS_CORE_ERROR_TAG(
					"Renderer", "the feedback staging buffer {} of '{}' could not be created", index, m_Specification.DebugName);
			}
		}

		// The read-back lags the copy by a frame, so the first frames read a
		// staging buffer nothing has written yet. Freshly allocated host memory is
		// not zero, and a garbage counter here becomes a warning about a hundred
		// million overflowing clusters, so both are cleared to zero once.
		if (nvrhi::ICommandList* uploads = m_Device->GetUploadCommandList())
		{
			const uint32_t zero[4] = { 0, 0, 0, 0 };
			for (uint32_t index = 0; index < GraphicsDevice::FramesInFlight; ++index)
			{
				if (m_FeedbackStaging[index] != nullptr)
				{
					uploads->writeBuffer(m_FeedbackStaging[index].Get(), zero, sizeof(zero));
				}
			}
			m_Device->SubmitUploadCommandList();
		}

		// Both compute pipelines of pass 3. A blob that does not resolve is an
		// error logged once here and the dispatch is skipped every frame
		// (section 6.16), rather than a retry every frame.
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (shaders == nullptr)
		{
			return;
		}
		nvrhi::BindingLayoutHandle layout = Renderer::GetClusterLayout();
		if (nvrhi::ShaderHandle buildShader = shaders->Get("ClusterBuild", "ClusterBuildCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = buildShader.Get();
			description.addBindingLayout(layout.Get());
			m_ClusterBuildPipeline = device->createComputePipeline(description);
			if (m_ClusterBuildPipeline == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the cluster-build pipeline of '{}' could not be created", m_Specification.DebugName);
			}
		}
		else
		{
			BS_CORE_ERROR_TAG("Renderer", "the ClusterBuild shader of '{}' did not resolve", m_Specification.DebugName);
		}
		if (nvrhi::ShaderHandle cullShader = shaders->Get("LightCulling", "LightCullingCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = cullShader.Get();
			description.addBindingLayout(layout.Get());
			m_LightCullPipeline = device->createComputePipeline(description);
			if (m_LightCullPipeline == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the light-culling pipeline of '{}' could not be created", m_Specification.DebugName);
			}
		}
		else
		{
			BS_CORE_ERROR_TAG("Renderer", "the LightCulling shader of '{}' did not resolve", m_Specification.DebugName);
		}

		// Pass 4's five compute pipelines (section 6.9), in two shader files: the
		// prefilter and the three passes that read its pyramid. PrefilterDepthCS is
		// built twice, once per permutation of its MIP0 axis.
		nvrhi::BindingLayoutHandle gtaoPrefilterLayout = Renderer::GetGtaoPrefilterLayout();
		nvrhi::BindingLayoutHandle gtaoLayout = Renderer::GetGtaoLayout();
		if (gtaoPrefilterLayout == nullptr || gtaoLayout == nullptr)
		{
			return;
		}
		for (uint32_t permutation = 0; permutation < 2u; ++permutation)
		{
			// The MIP0 axis of Shaders.cfg: 1 builds the pyramid's base from the
			// frame's depth buffer, 0 subsamples the level below.
			const ShaderDefine mip0Define{ .Name = "MIP0", .Value = static_cast<int32_t>(permutation) };
			const std::vector<ShaderDefine> mip0Defines{ mip0Define };
			if (nvrhi::ShaderHandle prefilter = shaders->Get("GTAO", "PrefilterDepthCS", nvrhi::ShaderType::Compute, mip0Defines))
			{
				nvrhi::ComputePipelineDesc description;
				description.CS = prefilter.Get();
				description.addBindingLayout(gtaoPrefilterLayout.Get());
				m_AoPrefilterPipelines[permutation] = device->createComputePipeline(description);
			}
		}
		if (nvrhi::ShaderHandle main = shaders->Get("GTAOResolve", "GTAOMainCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = main.Get();
			description.addBindingLayout(gtaoLayout.Get());
			m_AoMainPipeline = device->createComputePipeline(description);
		}
		if (nvrhi::ShaderHandle denoise = shaders->Get("GTAOResolve", "GTAODenoiseCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = denoise.Get();
			description.addBindingLayout(gtaoLayout.Get());
			m_AoDenoisePipeline = device->createComputePipeline(description);
		}
		if (nvrhi::ShaderHandle upsample = shaders->Get("GTAOResolve", "GTAOUpsampleCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = upsample.Get();
			description.addBindingLayout(gtaoLayout.Get());
			m_AoUpsamplePipeline = device->createComputePipeline(description);
		}

		// Pass 9's three compute pipelines (section 6.10.2). BloomDownsampleCS is
		// built twice, once per permutation of its KARIS axis.
		nvrhi::BindingLayoutHandle bloomDownsampleLayout = Renderer::GetBloomDownsampleLayout();
		nvrhi::BindingLayoutHandle bloomUpsampleLayout = Renderer::GetBloomUpsampleLayout();
		if (bloomDownsampleLayout == nullptr || bloomUpsampleLayout == nullptr)
		{
			return;
		}
		for (uint32_t permutation = 0; permutation < 2u; ++permutation)
		{
			// The KARIS axis of Shaders.cfg: 1 weights the first level's boxes by
			// their luminance, 0 averages them.
			const ShaderDefine karisDefine{ .Name = "KARIS", .Value = static_cast<int32_t>(permutation) };
			const std::vector<ShaderDefine> karisDefines{ karisDefine };
			if (nvrhi::ShaderHandle downsample = shaders->Get("Bloom", "BloomDownsampleCS", nvrhi::ShaderType::Compute, karisDefines))
			{
				nvrhi::ComputePipelineDesc description;
				description.CS = downsample.Get();
				description.addBindingLayout(bloomDownsampleLayout.Get());
				m_BloomDownsamplePipelines[permutation] = device->createComputePipeline(description);
			}
		}
		if (nvrhi::ShaderHandle upsample = shaders->Get("Bloom", "BloomUpsampleCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = upsample.Get();
			description.addBindingLayout(bloomUpsampleLayout.Get());
			m_BloomUpsamplePipeline = device->createComputePipeline(description);
		}
	}

	void SceneRenderer::CreateExposureBuffers()
	{
		if (m_Device == nullptr)
		{
			return;
		}
		nvrhi::IDevice* device = m_Device->GetDevice();

		// Section 6.10.3: ExposureBuffer is four floats and the tonemap reads it as a
		// typed SRV at t11, so it needs a typed view as well as the UAV the adaptation
		// writes through. It starts Common rather than UnorderedAccess: the first thing
		// to happen to it is the view set reading it, on the frame it is created.
		{
			nvrhi::BufferDesc description;
			description.byteSize = 4 * sizeof(float);
			description.structStride = sizeof(float);
			description.canHaveTypedViews = true;
			description.canHaveUAVs = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.keepInitialState = true;
			description.debugName = std::format("{}/ExposureBuffer", m_Specification.DebugName);
			m_ExposureBuffer = device->createBuffer(description);
			if (m_ExposureBuffer == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the exposure buffer of '{}' could not be created", m_Specification.DebugName);
			}
			else if (nvrhi::ICommandList* uploads = m_Device->GetUploadCommandList())
			{
				// Section 6.10.3: "initialised to {1, 0, 0, 0}". Nothing reads it before
				// the first pass 10 writes it, but a buffer whose first read is of
				// whatever the allocator left behind is one step away from a black
				// frame, and the value it starts at is the neutral exposure anyway.
				const float initial[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
				uploads->beginTrackingBufferState(m_ExposureBuffer.Get(), nvrhi::ResourceStates::Common);
				uploads->writeBuffer(m_ExposureBuffer.Get(), initial, sizeof(initial));
			}
		}

		// The histogram is only ever a UAV: one dispatch clears it, one fills it and one
		// reads it, so it never needs a typed view.
		{
			nvrhi::BufferDesc description;
			description.byteSize = 256 * sizeof(uint32_t);
			description.structStride = sizeof(uint32_t);
			description.canHaveUAVs = true;
			description.initialState = nvrhi::ResourceStates::UnorderedAccess;
			description.keepInitialState = true;
			description.debugName = std::format("{}/ExposureHistogram", m_Specification.DebugName);
			m_ExposureHistogram = device->createBuffer(description);
			if (m_ExposureHistogram == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the exposure histogram of '{}' could not be created", m_Specification.DebugName);
			}
		}

		// Section 6.10.3's constants, one write per dispatch. Section 6.4.7's 16 versions
		// cover two frames in flight of both dispatches with room to spare.
		nvrhi::BufferDesc constants;
		constants.byteSize = sizeof(ExposureConstants);
		constants.isConstantBuffer = true;
		constants.isVolatile = true;
		constants.maxVersions = 16;
		constants.debugName = std::format("{}/ExposureConstants", m_Specification.DebugName);
		m_ExposureConstants = device->createBuffer(constants);
		if (m_ExposureConstants == nullptr)
		{
			BS_CORE_ERROR_TAG("Renderer", "the exposure constants of '{}' could not be created", m_Specification.DebugName);
		}

		// The same host-visible staging the cluster counters use, so RendererStats can
		// report the exposure without a fence. As there, freshly allocated host memory is
		// not zero, so the copies start at the neutral exposure of section 6.10.3 rather
		// than at whatever the allocator left behind.
		for (uint32_t index = 0; index < GraphicsDevice::FramesInFlight; ++index)
		{
			nvrhi::BufferDesc description;
			description.byteSize = 4 * sizeof(float);
			description.cpuAccess = nvrhi::CpuAccessMode::Read;
			description.initialState = nvrhi::ResourceStates::CopyDest;
			description.keepInitialState = true;
			description.debugName = std::format("{}/ExposureStaging{}", m_Specification.DebugName, index);
			m_ExposureStaging[index] = device->createBuffer(description);
			if (m_ExposureStaging[index] == nullptr)
			{
				BS_CORE_ERROR_TAG(
					"Renderer", "the exposure staging buffer {} of '{}' could not be created", index, m_Specification.DebugName);
			}
		}
		if (nvrhi::ICommandList* uploads = m_Device->GetUploadCommandList())
		{
			const float neutral[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
			for (const nvrhi::BufferHandle& staging : m_ExposureStaging)
			{
				if (staging != nullptr)
				{
					uploads->beginTrackingBufferState(staging.Get(), nvrhi::ResourceStates::CopyDest);
					uploads->writeBuffer(staging.Get(), neutral, sizeof(neutral));
				}
			}
			m_Device->SubmitUploadCommandList();
		}

		// The two compute pipelines of section 6.10.3. Neither resolves a permutation.
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (shaders == nullptr)
		{
			return;
		}
		nvrhi::BindingLayoutHandle histogramLayout = Renderer::GetExposureHistogramLayout();
		nvrhi::BindingLayoutHandle adaptLayout = Renderer::GetExposureAdaptLayout();
		if (nvrhi::ShaderHandle histogram = shaders->Get("Exposure", "HistogramCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = histogram.Get();
			description.addBindingLayout(histogramLayout.Get());
			m_ExposureHistogramPipeline = device->createComputePipeline(description);
			if (m_ExposureHistogramPipeline == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the exposure histogram pipeline of '{}' could not be created", m_Specification.DebugName);
			}
		}
		if (nvrhi::ShaderHandle adapt = shaders->Get("Exposure", "ExposureAdaptCS", nvrhi::ShaderType::Compute))
		{
			nvrhi::ComputePipelineDesc description;
			description.CS = adapt.Get();
			description.addBindingLayout(adaptLayout.Get());
			m_ExposureAdaptPipeline = device->createComputePipeline(description);
			if (m_ExposureAdaptPipeline == nullptr)
			{
				BS_CORE_ERROR_TAG("Renderer", "the exposure adaptation pipeline of '{}' could not be created", m_Specification.DebugName);
			}
		}
	}

	void SceneRenderer::RenderExposure(nvrhi::ICommandList* commandList, const RenderScene& scene)
	{
		nvrhi::IDevice* device = m_Device->GetDevice();
		nvrhi::ITexture* source = m_Resources.GetSceneColor();
		if (m_ExposureBuffer == nullptr || m_ExposureHistogram == nullptr || m_ExposureConstants == nullptr ||
			m_ExposureHistogramPipeline == nullptr || m_ExposureAdaptPipeline == nullptr || source == nullptr)
		{
			return;
		}
		nvrhi::BindingLayoutHandle histogramLayout = Renderer::GetExposureHistogramLayout();
		nvrhi::BindingLayoutHandle adaptLayout = Renderer::GetExposureAdaptLayout();
		if (histogramLayout == nullptr || adaptLayout == nullptr)
		{
			return;
		}

		commandList->beginMarker("AutoExposure");
		const nvrhi::TimerQueryHandle timer = BeginPassTimer(commandList, "AutoExposure");

		// Section 6.10.3: the histogram is cleared every frame, so a frame's bins are
		// that frame's samples alone.
		commandList->clearBufferUInt(m_ExposureHistogram.Get(), 0);

		m_ExposureConstantData->MinLog2Luminance = MinLog2LuminanceFloor;
		m_ExposureConstantData->Log2LuminanceRange = LuminanceRangeLog2;
		m_ExposureConstantData->LowPercentile = PercentileLow;
		m_ExposureConstantData->HighPercentile = PercentileHigh;
		m_ExposureConstantData->DeltaTime = scene.DeltaTime;
		m_ExposureConstantData->AdaptationSpeed = scene.PostProcess.AdaptationSpeed;
		m_ExposureConstantData->ExposureCompensation = scene.PostProcess.ExposureCompensation;
		m_ExposureConstantData->Mode = static_cast<uint32_t>(scene.PostProcess.Exposure);
		m_ExposureConstantData->ManualExposure = scene.PostProcess.ManualExposure;
		// The histogram's grid is half the source's, so that is how many samples it
		// takes. Informational, as section 6.10.3 says: the adaptation reads the
		// histogram's total, not this.
		m_ExposureConstantData->SampleCount = ((source->getDesc().width + 1u) / 2u) * ((source->getDesc().height + 1u) / 2u);
		m_ExposureConstantData->Reset = (m_ExposureResetPending || scene.ResetTemporalState) ? 1u : 0u;
		m_ExposureConstantData->Padding = 0.0f;
		commandList->writeBuffer(m_ExposureConstants.Get(), m_ExposureConstantData.get(), sizeof(ExposureConstants));

		{
			nvrhi::BindingSetDesc description;
			description.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_ExposureConstants.Get()));
			description.addItem(nvrhi::BindingSetItem::Texture_SRV(0, source, source->getDesc().format));
			description.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_ExposureHistogram.Get()));
			const nvrhi::BindingSetHandle set = device->createBindingSet(description, histogramLayout);
			if (set != nullptr)
			{
				nvrhi::ComputeState state;
				state.setPipeline(m_ExposureHistogramPipeline.Get());
				state.addBindingSet(set.Get());
				commandList->setComputeState(state);
				// Groups of 16 x 16 over the half-resolution grid.
				const uint32_t gridWidth = (source->getDesc().width + 1u) / 2u;
				const uint32_t gridHeight = (source->getDesc().height + 1u) / 2u;
				commandList->dispatch((gridWidth + 15u) / 16u, (gridHeight + 15u) / 16u, 1);
			}
		}

		{
			nvrhi::BindingSetDesc description;
			description.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_ExposureConstants.Get()));
			description.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_ExposureBuffer.Get()));
			description.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_ExposureHistogram.Get()));
			const nvrhi::BindingSetHandle set = device->createBindingSet(description, adaptLayout);
			if (set != nullptr)
			{
				nvrhi::ComputeState state;
				state.setPipeline(m_ExposureAdaptPipeline.Get());
				state.addBindingSet(set.Get());
				commandList->setComputeState(state);
				// One group of 256 threads (section 6.10.3).
				commandList->dispatch(1, 1, 1);
			}
		}

		// The copy the statistics read, on the frame in flight's staging slot.
		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot < m_ExposureStaging.size() && m_ExposureStaging[slot] != nullptr)
		{
			commandList->copyBuffer(m_ExposureStaging[slot].Get(), 0, m_ExposureBuffer.Get(), 0, 4 * sizeof(float));
		}

		// Both of the reset's causes are spent: the next frame adapts from the exposure
		// this one just wrote.
		m_ExposureResetPending = false;

		EndPassTimer(commandList, timer);
		commandList->endMarker();
	}

	void SceneRenderer::UpdateExposureStats()
	{
		if (m_Device == nullptr)
		{
			return;
		}
		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot >= m_ExposureStaging.size())
		{
			return;
		}

		// The slot of the frame in flight, whose copy BeginFrame fenced: the one the
		// frame before it wrote. See MapFencedStagingSlot.
		void* mapped = MapFencedStagingSlot(m_ExposureStaging[slot]);
		if (mapped != nullptr)
		{
			const float* values = static_cast<const float*>(mapped);
			m_Stats.Exposure = values[0];
			m_Exposure = values[0];
			m_Device->GetDevice()->unmapBuffer(m_ExposureStaging[slot].Get());
		}
	}

	void* SceneRenderer::MapFencedStagingSlot(const nvrhi::BufferHandle& staging) const
	{
		if (m_Device == nullptr || staging == nullptr)
		{
			return nullptr;
		}

		// A staging slot is written once every FramesInFlight frames, and BeginFrame
		// waits for the fence of the frame that used this slot before this one may
		// submit to it, so the copy in the slot of the frame in flight is complete by
		// the time this frame reads it. The other slot belongs to the frame still in
		// flight: mapping it returns whatever the copy has not overwritten yet. The
		// read-back counters this replaced walked the slots on their own, so on half
		// the frames they mapped the busy one and the renderer took its exposure from
		// a buffer no frame had ever written -- 1.5e-05, which divided the frame down
		// to black -- and its cluster count from a half-copied one.
		//
		// Until FramesInFlight frames have been presented no slot has been written,
		// and a staging buffer starts out holding nothing at all.
		if (m_Device->GetFrameIndex() < GraphicsDevice::FramesInFlight)
		{
			return nullptr;
		}
		return m_Device->GetDevice()->mapBuffer(staging.Get(), nvrhi::CpuAccessMode::Read);
	}

	void SceneRenderer::UpdateClusterGrid(const RenderScene& scene)
	{
		const uint32_t width = GetInternalWidth();
		const uint32_t height = GetInternalHeight();

		const glm::mat4 projection = scene.Camera.Projection;
		const bool sizeChanged = static_cast<float>(width) != m_ClusterAabbSize.x || static_cast<float>(height) != m_ClusterAabbSize.y;
		// Compared element by element: glm has no notEqual, and an exact test is
		// what we want, because the AABBs are a pure function of the projection.
		bool projectionChanged = false;
		for (int column = 0; column < 4 && !projectionChanged; ++column)
		{
			projectionChanged = projection[column] != m_ClusterAabbProjection[column];
		}
		m_ClusterAabbSize = glm::vec2(static_cast<float>(width), static_cast<float>(height));
		m_ClusterAabbProjection = projection;

		// Section 6.6.4: the depth slices are logarithmic up to min(FarClip,
		// 500 m) for a perspective camera and linear for an orthographic one.
		const float near = scene.Camera.NearClip;
		const float far = std::min(scene.Camera.FarClip, ClusterFarClipMetres);
		ViewConstants& constants = (*m_ViewConstantData)[m_Device->GetFrameInFlightIndex()];
		constants.ClusterCountX = ClusterCountX;
		constants.ClusterCountY = ClusterCountY;
		constants.ClusterCountZ = ClusterCountZ;
		constants.ClusterTileSizeX = std::ceil(static_cast<float>(width) / static_cast<float>(ClusterCountX));
		constants.ClusterTileSizeY = std::ceil(static_cast<float>(height) / static_cast<float>(ClusterCountY));

		if (near <= 0.0f || far <= near)
		{
			// A degenerate near/far pair has no valid slice mapping; leaving the
			// scale and bias at zero keeps the shaders from dividing by zero.
			constants.ClusterSliceScale = 0.0f;
			constants.ClusterSliceBias = 0.0f;
			return;
		}

		if (scene.Camera.IsOrthographic)
		{
			constants.ClusterSliceScale = static_cast<float>(ClusterCountZ) / (far - near);
			constants.ClusterSliceBias = -near * constants.ClusterSliceScale;
		}
		else
		{
			const float logRatio = std::log(far / near);
			if (logRatio > 0.0f)
			{
				constants.ClusterSliceScale = static_cast<float>(ClusterCountZ) / logRatio;
				constants.ClusterSliceBias = -static_cast<float>(ClusterCountZ) * std::log(near) / logRatio;
			}
		}

		if (sizeChanged || projectionChanged)
		{
			// Section 6.6.1: the AABBs only depend on the projection and the
			// internal size, so a still camera never rebuilds them.
			m_ClusterAabbsDirty = true;
		}
	}

	void SceneRenderer::UpdateLightOverflow()
	{
		if (m_Device == nullptr || m_RendererFeedback == nullptr)
		{
			return;
		}

		const uint32_t slot = m_Device->GetFrameInFlightIndex();
		if (slot >= m_FeedbackStaging.size())
		{
			return;
		}

		// Section 6.6.4: the counter is read from the slot of the frame in flight,
		// the one BeginFrame fenced -- see MapFencedStagingSlot.
		void* mapped = MapFencedStagingSlot(m_FeedbackStaging[slot]);
		if (mapped != nullptr)
		{
			const uint32_t* counters = static_cast<const uint32_t*>(mapped);
			m_Stats.OverflowingClusters = counters[FeedbackOverflow];
			m_Device->GetDevice()->unmapBuffer(m_FeedbackStaging[slot].Get());
		}

		if (m_Stats.OverflowingClusters > 0)
		{
			const auto now = std::chrono::steady_clock::now();
			if (now - m_LastClusterOverflowWarn >= std::chrono::seconds(5))
			{
				m_LastClusterOverflowWarn = now;
				BS_CORE_WARN_TAG("Renderer", "{} clusters exceeded {} lights; extra lights ignored in those clusters",
					m_Stats.OverflowingClusters, ClusterMaxLights);
			}
		}
	}

	// Section 6.15: the timer of one pass, which EndPassTimer takes. It is null when
	// the device has no timestamp queries, and the pass runs either way. The queries
	// live in the slot of the
	// frame being recorded, so the frame two frames ago -- the one whose slot this
	// is -- has already been read back by PollPassTimers before this frame starts.
	nvrhi::TimerQueryHandle SceneRenderer::BeginPassTimer(nvrhi::ICommandList* commandList, std::string_view name)
	{
		if (commandList == nullptr || !m_TimerQueriesSupported)
		{
			return nullptr;
		}

		const size_t slot = m_Device->GetFrameInFlightIndex();
		std::vector<PassTimer>& timers = m_PassTimers[slot];
		PassTimer timer;
		timer.Name = name;
		if (!m_FreeTimerQueries.empty())
		{
			timer.Query = m_FreeTimerQueries.back();
			m_FreeTimerQueries.pop_back();
		}
		else
		{
			timer.Query = m_Device->GetDevice()->createTimerQuery();
			if (timer.Query == nullptr)
			{
				// A device without timestamp queries is not an error: the statistics
				// panel simply has no times. One warning, then the timers stay off for
				// the life of the renderer.
				m_TimerQueriesSupported = false;
				timers.clear();
				BS_CORE_WARN("Renderer: the device has no timestamp queries; per-pass GPU timings are off");
				return nullptr;
			}
		}

		commandList->beginTimerQuery(timer.Query);
		timers.push_back(timer);
		return timer.Query;
	}

	void SceneRenderer::EndPassTimer(nvrhi::ICommandList* commandList, nvrhi::TimerQueryHandle query)
	{
		if (commandList == nullptr || query == nullptr)
		{
			return;
		}
		commandList->endTimerQuery(query);
	}

	void SceneRenderer::PollPassTimers()
	{
		if (!m_TimerQueriesSupported)
		{
			return;
		}

		const size_t slot = m_Device->GetFrameInFlightIndex();
		std::vector<std::pair<std::string, float>>& times = m_PassGpuMs[slot];
		times.clear();
		for (PassTimer& timer : m_PassTimers[slot])
		{
			if (m_Device->GetDevice()->pollTimerQuery(timer.Query))
			{
				// Seconds, as nvrhi returns them; a pass that did not run between the
				// two calls measures 0 rather than failing.
				times.emplace_back(timer.Name, m_Device->GetDevice()->getTimerQueryTime(timer.Query) * 1000.0f);
			}
			else
			{
				// Not resolved yet. The query stays where it is and the frame's times
				// simply miss that pass, which is what a stall looks like anyway.
				continue;
			}
			m_FreeTimerQueries.push_back(timer.Query);
			m_Device->GetDevice()->resetTimerQuery(timer.Query);
		}
		m_PassTimers[slot].clear();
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

		// Section 6.15: read the queries of the frame that used this slot two frames
		// ago before this frame records into the same slot. Nothing is recorded before
		// here, so the slot is free.
		PollPassTimers();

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
		if (m_LightBuffer == nullptr)
		{
			CreateClusterBuffers();
		}
		if (m_ExposureBuffer == nullptr)
		{
			CreateExposureBuffers();
		}

		// Prepare clears the statistics, so the read-back of two frames ago
		// happens after it: a frame that overflows reports it two frames later
		// and never in the frame that caused it.
		Prepare(scene);
		// Section 6.15's two-frame-old times. Prepare clears the statistics, so this
		// lands after it, and GpuFrameMs is the sum of the same entries.
		m_Stats.PassGpuMs = m_PassGpuMs[m_Device->GetFrameInFlightIndex()];
		for (const auto& [name, milliseconds] : m_Stats.PassGpuMs)
		{
			static_cast<void>(name);
			m_Stats.GpuFrameMs += milliseconds;
		}
		BuildLightList(scene);
		// Section 6.8.3's fit first: FillViewConstants decides which light's
		// ShadowIndex means "the cascades", and that depends on the fit having
		// produced at least one cascade.
		UpdateShadowQualityConstants();
		FitShadowCascades(scene);
		// Section 6.8.6's allocation, before WriteLights: a spot light's ShadowIndex is
		// the tile the allocator gave it, and the light list is where that lands.
		LayoutSpotShadowMaps(scene);
		LayoutPointShadowMaps(scene);
		FillViewConstants(scene);
		WriteInstances();
		WriteLights();
		UpdateLightOverflow();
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

		// NVRHI tracks resource states per command list and forgets them when the
		// list is submitted, so a target that more than one frame touches needs its
		// state declared, or the first pass to use it reports an unknown prior state.
		// The prepass declares Depth and Normals; what is left are the three targets
		// of the post chain. All three are written over completely every frame, so
		// declaring them Common is both legal on the frame they are created (a barrier
		// may always start from UNDEFINED) and right for every frame after it: it
		// discards the previous frame's contents, which nothing reads.
		{
			// A set that was recreated after the previous frame -- a resize, or
			// section 6.10.6's quality change -- has no state at all yet, so it
			// declares Common for all of its textures before the block below declares
			// it for the handful the passes bind.
			if (m_Resources.HasPendingStateDeclaration())
			{
				m_Resources.DeclareInitialState(commandList);
			}
			const nvrhi::TextureSubresourceSet entire{};
			// The cascade shadow map is here too: the frame's set 0 binds it at t4 on
			// every frame, and a frame that fits no cascade never touches it, so its
			// prior state would otherwise be unknown the first time a pass binds it.
			commandList->beginTrackingTextureState(m_Resources.GetCascadeShadowMap(),
				nvrhi::TextureSubresourceSet(0, 1, 0, CascadeShadowLayerCount), nvrhi::ResourceStates::Common);
			// The spot atlas is bound at t5 on every frame for the same reason.
			commandList->beginTrackingTextureState(
				m_Resources.GetSpotShadowAtlas(), nvrhi::TextureSubresourceSet{}, nvrhi::ResourceStates::Common);
			// And the point cubes at t6, all 24 slices of them.
			commandList->beginTrackingTextureState(m_Resources.GetPointShadowCubes(),
				nvrhi::TextureSubresourceSet(0, 1, 0, PointShadowLayerCount), nvrhi::ResourceStates::Common);
			// The four AO targets of section 6.9.1 join them. They are bound twice a
			// frame each -- once as the SRV half of a compute pass's binding and once
			// as the UAV half -- and nvrhi forgets a texture's state when the command
			// list is submitted, so the one-shot declaration of a freshly created set
			// would cover only the first frame.
			if (m_Resources.HasGtao())
			{
				// Every level of the pyramid: a default-constructed subresource set is
				// the first mip of the first layer, which would leave the other four
				// untracked and the search would report an unknown prior state.
				commandList->beginTrackingTextureState(
					m_Resources.GetAoDepthMips(), nvrhi::TextureSubresourceSet(0, GtaoMipCount, 0, 1), nvrhi::ResourceStates::Common);
				commandList->beginTrackingTextureState(m_Resources.GetAoRaw(), entire, nvrhi::ResourceStates::Common);
				commandList->beginTrackingTextureState(m_Resources.GetAoPing(), entire, nvrhi::ResourceStates::Common);
				commandList->beginTrackingTextureState(m_Resources.GetAmbientOcclusion(), entire, nvrhi::ResourceStates::Common);
			}
			// Section 6.10.2's chain joins them. nvrhi forgets a texture's state when
			// the command list is submitted, and the frame ends with the tonemap
			// sampling level 0, so every level is declared here rather than by the
			// pass that writes it.
			if (m_Resources.HasBloom())
			{
				for (uint32_t level = 0; level < m_Resources.GetBloomLevelCount(); ++level)
				{
					commandList->beginTrackingTextureState(m_Resources.GetBloomLevel(level), entire, nvrhi::ResourceStates::Common);
				}
			}
			commandList->beginTrackingTextureState(m_Resources.GetSceneColor(), entire, nvrhi::ResourceStates::Common);
			commandList->beginTrackingTextureState(m_Resources.GetLdr(), entire, nvrhi::ResourceStates::Common);
			commandList->beginTrackingTextureState(m_Resources.GetOutput(), entire, nvrhi::ResourceStates::Common);
			// The environment map's two cubes join them, and they are the only resources
			// here that no pass of this frame creates: an EnvironmentMap is an asset, its
			// cubes were uploaded by Renderer/TextureGpu.cpp on the device's upload
			// command list, and set 0 binds them at t7 and t10 on every frame that has an
			// environment map (06-Renderer.md section 6.6.6) whether or not the skybox
			// pass runs. Declaring Common is what Renderer/CubeReadback.cpp declares for
			// the same cubes: an asset's image may have been written, read back or sampled
			// by a command list this one knows nothing about, so Common -- "whatever it
			// is, a barrier may start from there" -- is the only honest claim.
			if (scene.Environment.Map != nullptr)
			{
				// Every mip of both cubes: a default-constructed subresource set is the
				// first mip of the first face, and the prefiltered chain has nine levels
				// the split-sum search walks.
				const uint32_t mipLevels =
					std::max(scene.Environment.Map->GetRadianceMipCount(), scene.Environment.Map->GetPrefilteredMipCount());
				const nvrhi::TextureSubresourceSet allMips(
					0, static_cast<nvrhi::MipLevel>(mipLevels), 0, static_cast<nvrhi::ArraySlice>(Math::CubeFaceCount));
				if (scene.Environment.Map->GetRadianceCube() != nullptr)
				{
					commandList->beginTrackingTextureState(
						scene.Environment.Map->GetRadianceCube(), allMips, nvrhi::ResourceStates::Common);
				}
				if (scene.Environment.Map->GetPrefilteredCube() != nullptr)
				{
					commandList->beginTrackingTextureState(
						scene.Environment.Map->GetPrefilteredCube(), allMips, nvrhi::ResourceStates::Common);
				}
			}
		}

		UploadFrameConstants(commandList);

		// Pass 1: the shadow maps (section 6.8). Before the prepass, because the
		// prepass writes the depth the shadowed forward pass reads and the shadow map
		// has to be complete before anything samples it -- which in this frame is
		// nothing yet, M7.2's lookup being the first reader.
		const uint32_t shadowDraws = RenderShadowMaps(commandList);

		// Pass 2: the depth/normal prepass (section 6.6.3). Passes 4, 6 and 8 to 11
		// arrive with M5.7 and later and join this one command list.
		const uint32_t prepassDraws = RenderDepthPrepass(commandList);

		// Section 6.6.10's first hook point. The editor registers the entity ID pass
		// of 6.12.1 here, right after the prepass wrote the depth it tests against.
		RunPassHooks(PassHookPoint::AfterPrepass, commandList, scene);

		// Pass 3: the cluster AABB build and the light culling (section 6.6.4).
		RenderLightCulling(commandList);

		// Pass 4: GTAO (section 6.9). After the prepass, which writes the depth and
		// the normals it reads, and before the forward pass, which reads its output.
		if (AmbientOcclusionEnabled(scene))
		{
			RenderAmbientOcclusion(commandList, scene);
		}

		// Pass 5: the forward opaque pass (section 6.6.5), which reads the depth
		// the prepass wrote and the clusters pass 3 produced.
		const uint32_t forwardDraws = RenderForwardOpaque(commandList, scene);

		// Section 6.6.10's second hook point, after the main view's opaque and mask
		// batches and before the skybox paints behind them.
		RunPassHooks(PassHookPoint::AfterOpaque, commandList, scene);

		// Pass 6: the skybox (section 6.6.6), over the pixels the prepass left at the
		// far plane. It draws only when the scene has an environment map and asks to
		// show it, so it is one draw at most.
		const bool drewSkybox = RenderSkybox(commandList, scene);

		// Pass 7: the transparent items (section 6.6.7), blended over what pass 5
		// drew and pass 6 painted behind.
		const uint32_t transparentDraws = RenderForwardTransparent(commandList);

		// Section 6.13.5's world-space text: the transparent meshes' pass, after them
		// and sorted back to front, into the same framebuffer and against the same
		// depth.
		m_WorldText.Render(commandList, m_Resources, GetForwardFramebuffer());

		// Pass 8w: section 6.17's wireframe view, which is the only thing that draws
		// here. The debug-geometry pass of 6.6.1's table arrives with the debug
		// renderer of M9.6 and shares this place in the frame.
		if (scene.DebugView == DebugViewMode::Wireframe && m_Device->GetGpuInfo().SupportsWireframe)
		{
			static_cast<void>(RenderWireframe(commandList));
		}

		// Section 6.6.8's debug geometry pass (pass 8), depth-tested into SceneColor.
		// The debug renderer ages its timed primitives here, once per frame, and records
		// the depth-tested half. The overlay half is recorded at pass 13, below.
		m_Debug.Update(scene.DeltaTime);
		m_Debug.Render(commandList, m_Resources, m_ViewBindingSet.Get(), false);

		// Pass 9: the bloom chain (section 6.10.2). It reads SceneColor, which the
		// transparent pass has just finished writing.
		RenderBloom(commandList, scene);
		UpdateExposureStats();

		// Pass 10: the exposure (section 6.10.3). It reads the same SceneColor the
		// bloom did, and the tonemap reads its result at t11.
		RenderExposure(commandList, scene);

		// Pass 11 and pass 12: the tonemap and the resolve into Output.
		RenderTonemap(commandList, scene);
		RenderAntiAliasing(commandList, scene);

		// Section 6.6.10's third hook point, over the finished Output: the editor's
		// grid, icons and selection outline composite here.
		RunPassHooks(PassHookPoint::AfterTonemap, commandList, scene);

		// Pass 13 (section 6.6.1 and 6.13.3): the overlay -- the screen-space text and
		// UI quads collected this frame, then the debug renderer's overlay half -- over
		// the finished Output and with no depth. The overlay goes first, so a UI draws
		// over a debug line rather than the reverse.
		m_Overlay.Render(commandList, m_Resources);
		m_Debug.Render(commandList, m_Resources, m_ViewBindingSet.Get(), true);

		// Pass 14 exists only in the runtime (section 6.6.1).
		if (m_Specification.PresentToBackbuffer)
		{
			RenderPresent(commandList);
		}

		commandList->close();
		m_Device->GetDevice()->executeCommandList(commandList);

		// Section 6.15: DrawCalls counts every draw the frame issued -- the shadow
		// cascades, the prepass and the skybox included, because a cascade map is a
		// real render-target pass and 6.15 excludes none of them. OpaqueDrawCalls is
		// pass 5 alone.
		m_Stats.DrawCalls = shadowDraws + prepassDraws + forwardDraws + (drewSkybox ? 1u : 0u) + transparentDraws;
		m_Stats.OpaqueDrawCalls = forwardDraws;
	}
} // namespace Basalt
