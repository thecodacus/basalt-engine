// SceneRenderer, docs/design/06-Renderer.md sections 6.4.5, 6.4.6, 6.6.1 and
// 6.14.
//
// One view's renderer: it owns its FrameResources, its command list and its
// per-frame buffers (section 6.14.3), and Render records and executes the whole
// frame's passes in a single command list.
//
// What M5.2 of 16-ImplementationPlan.md owns is pass 0: the CPU half of frame
// setup. It takes a RenderScene, culls it, sorts it, batches the identical
// draws into instances and fills RendererStats. M5.3 adds pass 2, the
// depth/normal prepass; the remaining passes arrive with M5.4 to M5.7.
//
// Main-thread only (section 6.1.6). Every list is a member vector cleared each
// frame with its capacity kept, so a steady frame count does not allocate.

#pragma once

#include "Basalt/Renderer/Cascades.h"
#include "Basalt/Renderer/DebugRenderer.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/OverlayRenderer.h"
#include "Basalt/Renderer/PointShadows.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/RendererStats.h"
#include "Basalt/Renderer/ShaderInterop.h"
#include "Basalt/Renderer/SpotShadows.h"
#include "Basalt/Renderer/WorldTextRenderer.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class AssetManagerBase;
	class GraphicsDevice;
	class Material;
	class Mesh;

	// Section 6.14.1. One per view; several may exist, and each renders
	// independently so an editor thumbnail does not disturb a viewport.
	struct SceneRendererSpecification
	{
		uint32_t OutputWidth = 1280;
		uint32_t OutputHeight = 720;
		bool EnableEntityIdPass = false;
		// Pass 14 (06-Renderer.md section 6.6.9): blit Output into the swapchain at
		// the end of the frame. The runtime's renderer sets it; the editor shows
		// Output in an ImGui image and renders ImGui to the swapchain instead.
		bool PresentToBackbuffer = false;
		// The prefix of every frame texture's debug name.
		std::string DebugName = "SceneRenderer";
		// Section 6.11's RenderSettings::Quality. Until M9.8 lands that section the
		// preset is a value on the specification, and this is where a test or a game
		// picks one. It decides the shadow map sizes and the PCSS sample counts of
		// section 6.10.6.
		FrameQuality Quality = FrameQuality::Medium;
	};

	// One drawIndexed's worth of work: a contiguous run of instances of the
	// same submesh, material and mesh (section 6.4.6). The instances are
	// indices into SceneRenderer::GetInstances, and a batch's run is contiguous
	// because the instance data was written in sorted order.
	struct DrawBatch
	{
		uint32_t FirstInstance = 0;
		uint32_t InstanceCount = 0;
		const Mesh* MeshAsset = nullptr;
		const Material* MaterialAsset = nullptr;
		uint32_t SubmeshIndex = 0;
		// Section 6.4.6: a mirrored item flips its triangle winding, so it draws
		// with the front-face winding inverted and never shares a batch with a
		// normal one.
		bool Mirrored = false;
		// Section 6.8.2: an item with the CastShadows flag is drawn into the cascade
		// map. Batched rather than per item, because the batcher's key already
		// partitions the items by material and mesh, and every instance of a batch
		// shares the flag's value only when the item did -- which the caster loop
		// re-reads per batch, so a batch that mixes them draws none of them.
		// NOTE (M7.1): a shadow-caster flag in the batch key.
		bool CastShadows = false;
	};

	// Section 6.6.10's four points, in the order the frame reaches them. The editor
	// registers hooks here; the runtime registers none and pays nothing.
	enum class PassHookPoint : uint8_t
	{
		// After the depth prepass: the editor's entity ID pass and icon IDs draw
		// here (06 section 6.12.1).
		AfterPrepass,
		// After the opaque and mask batches of the main view.
		AfterOpaque,
		// After the tonemap: the editor's grid, icons and selection outline draw
		// over Output here (06 sections 6.12.3 and 6.12.4).
		AfterTonemap,
		// The overlay primitives, after everything else.
		Overlay,
	};

	class FrameResources;
	struct RenderScene;

	// A read-only view of the frame a hook runs in (section 6.6.10). Valid only for
	// the duration of RenderPassHook::Execute.
	struct RenderContext
	{
		// The device every resource of the frame belongs to.
		nvrhi::IDevice* Device = nullptr;
		// The scene being rendered. Its PickIdToEntity table is what turns the
		// entity ID pass's values into entities.
		const RenderScene* Scene = nullptr;
		// The frame's textures: Depth, Normals, SceneColor, Output, and EntityId
		// when the pass is enabled.
		const FrameResources* Resources = nullptr;
		// Set 0 of the main view, which is what a fullscreen hook samples.
		nvrhi::IBindingSet* ViewBindingSet = nullptr;
		// The main view's sorted Opaque and Mask batches.
		std::span<const DrawBatch> OpaqueBatches;
		// The main view's Blend items, back to front, one batch each. Section
		// 6.12.1 draws them after the opaque ones, and a hook cannot rebuild them
		// from the scene, so the renderer hands them over too.
		//
		// NOTE (spec addition): not in section 6.6.10's table, for the same reason
		// RecordBatch is.
		std::span<const DrawBatch> TransparentBatches;
		glm::uvec2 InternalSize = glm::uvec2{ 0, 0 };
		glm::uvec2 OutputSize = glm::uvec2{ 0, 0 };

		// Records one of the frame's batches with a pipeline the hook owns: the two
		// vertex streams, the index buffer, both binding sets and the push constants.
		//
		// NOTE (spec addition): not in section 6.6.10's table, and it has to be --
		// a hook that draws the scene's own geometry, which the entity ID pass does,
		// has to bind each batch's material, and only the renderer knows how.
		// Returns false when the batch has no mesh, no material or no render data.
		std::function<bool(nvrhi::ICommandList* commandList, nvrhi::GraphicsPipelineHandle pipeline, nvrhi::IFramebuffer* framebuffer,
			const nvrhi::ViewportState& viewport, const DrawBatch& batch, bool doubleSided)>
			RecordBatch;
	};

	// One piece of work at a point of the frame (section 6.6.10). Registered with
	// SceneRenderer::AddPassHook between frames, run in insertion order at the point
	// it was registered for, and released with the renderer that holds it. Main
	// thread only.
	class RenderPassHook
	{
	public:
		virtual ~RenderPassHook() = default;

		// Records this hook's work into the frame's command list.
		virtual void Execute(nvrhi::ICommandList* commandList, const RenderContext& context) = 0;

		// Called when the frame textures are recreated (section 6.14.2), so a hook
		// that owns render targets can rebuild them.
		virtual void OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight)
		{
			(void)internalWidth;
			(void)internalHeight;
			(void)outputWidth;
			(void)outputHeight;
		}

		// The name GPU markers and the pass timers show.
		[[nodiscard]] virtual const char* GetName() const = 0;
	};

	class SceneRenderer
	{
	public:
		// The parameterless constructor exists so that the CPU half, Prepare, is
		// usable without a device; Render on such a renderer does nothing and
		// logs once. Every real renderer is built by the second constructor.
		//
		// NOTE (spec divergence): section 6.14.1 gives the constructor the device
		// and the specification only. PrepareMaterial (section 6.5.1) resolves a
		// material's texture handles, which needs an asset registry, and this is
		// the renderer that calls it.
		SceneRenderer() = default;
		SceneRenderer(GraphicsDevice& device, AssetManagerBase& assets, const SceneRendererSpecification& specification);
		~SceneRenderer();

		SceneRenderer(const SceneRenderer&) = delete;
		SceneRenderer& operator=(const SceneRenderer&) = delete;

		// Records and executes one frame (section 6.6.1). The passes that exist
		// so far run in one command list; the rest of the list is filled in by
		// M5.4 to M5.7.
		void Render(const RenderScene& scene);

		// Takes effect at the next Render (section 6.14.1).
		void SetOutputSize(uint32_t width, uint32_t height);

		// Section 6.10.6: changes the quality preset. The affected FrameResources --
		// the cascade map, the spot atlas and the point cubes, all of which are sized
		// by the preset rather than by the window -- are recreated at the next Render.
		// Takes effect at the next Render, like SetOutputSize.
		void SetQuality(FrameQuality quality);

		// The quality the frame resources were last built at, which is the preset the
		// last Render used.
		[[nodiscard]] FrameQuality GetQuality() const;

		// Section 6.6.8's debug renderer, which this owns (section 6.14.1): Lua's
		// `Debug` module and the editor's collider and light wireframes draw through it,
		// and the two debug passes of the frame (section 6.6.1 passes 8 and 13) record
		// from it. A Dist runtime turns it off (section 6.6.8's `IsEnabled`).
		[[nodiscard]] DebugRenderer& GetDebug() { return m_Debug; }

		// Section 6.13.3's overlay renderer, which this owns: the SceneRenderer runs
		// its BeginFrame before the frame's scripts, submits the scene's screen-space
		// TextComponents, and records pass 13 from it. Lua's `UI` module draws through
		// it too (section 6.13.4).
		[[nodiscard]] OverlayRenderer& GetOverlay() { return m_Overlay; }

		// Starts the frame's overlay list. Section 6.13.3 gives BeginFrame to the
		// SceneRenderer, and it does call it -- but a game's UI draws from Lua, which
		// runs *before* the layer renders, so the list has to be cleared before that
		// and not when the frame is recorded. A layer that draws UI calls this at the
		// top of its update; the SceneRenderer then sees the frame has already begun
		// and does not clear it again.
		void BeginOverlayFrame();

		// The same promise without the clearing: a caller that renders a scene it built
		// outside the frame loop -- the editor's viewport capture is one -- says that the
		// overlay list already holds this frame's UI and must not be emptied over it.
		// Without it a screenshot of a running game is the only picture of that game
		// that never shows its HUD, because Prepare would begin a fresh, empty list and
		// pass 13 would draw nothing.
		void PreserveOverlayForNextRender() { m_OverlayBegunThisFrame = true; }

		// Section 6.13.3's overlay renderer and section 6.13.5's world text, both of
		// which this owns: the first is pass 13, the second the world-text half of
		// pass 7.
		[[nodiscard]] WorldTextRenderer& GetWorldText() { return m_WorldText; }

		// The D32 depth target, at the internal resolution. Null until the first
		// successful Render.
		[[nodiscard]] nvrhi::ITexture* GetDepth() const;

		// The RGBA16_FLOAT SceneColor the opaque and transparent passes draw into,
		// at the internal resolution. Null until the first successful Render
		// (section 6.6.1 pass 5).
		[[nodiscard]] nvrhi::ITexture* GetSceneColor() const;

		// The RGBA8_UNORM Output the post chain writes at the output resolution
		// (section 6.6.1 pass 12): what the runtime blits to the swapchain
		// (section 6.6.9) and what a screenshot copies. Null until the first
		// successful Render.
		[[nodiscard]] nvrhi::ITexture* GetOutput() const;

		// The four-layer D32 cascade shadow map of section 6.8.1, at the preset's
		// resolution rather than the internal one. Null until the first successful
		// Render, and never resized by one: it does not depend on the window.
		[[nodiscard]] nvrhi::ITexture* GetCascadeShadowMap() const;

		// Pass 4's output of section 6.9.1: the RGBA32_FLOAT ambient occlusion at
		// the internal resolution, rgb the view-space bent normal and a the
		// visibility.
		// Null when the quality preset has no AO chain (section 6.10.6: Low) or
		// until the first successful Render.
		[[nodiscard]] nvrhi::ITexture* GetAmbientOcclusion() const;

		// Pass 9's chain of section 6.10.2, exposed because the tonemap composites it
		// into the image and a test that wants to see the chain itself rather than its
		// effect has to read it. Level 0 is half the internal resolution.
		[[nodiscard]] nvrhi::ITexture* GetBloomLevel(uint32_t level) const;

		// Section 6.6.10: registers a hook at a point of the frame. Hooks at
		// the same point run in insertion order, and the renderer owns them until it
		// dies. Between frames only: a hook added during Render would first run in
		// the next one.
		//
		// Returns the hook the renderer now owns, or null when it could not register it.
		// The caller keeps a pointer, because a hook it has to talk to -- the picker of
		// section 6.12.2, for one -- cannot also own it.
		[[nodiscard]] RenderPassHook* AddPassHook(PassHookPoint point, Scope<RenderPassHook> hook);

		// Section 6.6.10: creates or destroys the entity ID target of section
		// 6.12.1, which recreates the frame textures. The editor turns it on when it
		// registers an entity ID hook; the runtime never does.
		void SetEntityIdPassEnabled(bool enabled);

		// The internal resolution: output x RenderScale, at least 64x64 (section
		// 6.6.1). Public because a caller that maps a screen point onto the frame it drew --
		// the editor's click picking, section 6.12.2 -- needs it.
		[[nodiscard]] uint32_t GetInternalWidth() const;
		[[nodiscard]] uint32_t GetInternalHeight() const;

		// The size the renderer was asked to draw at, before the quality preset's
		// render scale. A caller mapping a screen point onto the frame it drew -- the
		// editor's click picking, section 6.12.2 -- needs both this and the internal size.
		[[nodiscard]] uint32_t GetOutputWidth() const { return m_Specification.OutputWidth; }
		[[nodiscard]] uint32_t GetOutputHeight() const { return m_Specification.OutputHeight; }

		// The size of the AO chain's own textures, which is half the internal
		// resolution on every preset but Ultra. Zero when there is no chain.
		[[nodiscard]] glm::uvec2 GetAmbientOcclusionResolution() const;

		// Section 6.12.1's entity ID target of the frame just rendered: one PickId
		// per texel at the internal resolution, 0 where nothing pickable was drawn.
		// Null unless the specification asked for the pass. A caller that reads it
		// resolves the value through the PickIdToEntity vector of the scene it
		// rendered, which is why that vector is not copied out.
		[[nodiscard]] nvrhi::ITexture* GetEntityId() const { return m_Resources.GetEntityId(); }

		// Section 6.8.3's fit of the frame just rendered. The splits, the four
		// matrices and the fitted spheres, which a test needs to reason about the map
		// without repeating the fit.
		[[nodiscard]] const CascadeFitOutput& GetCascadeFit() const { return m_CascadeFit; }

		// The D32 spot shadow atlas of section 6.8.1, cut into the tiles of section
		// 6.8.6. Null until the first successful Render, and never resized by
		// one, for the reason GetCascadeShadowMap gives.
		[[nodiscard]] nvrhi::ITexture* GetSpotShadowAtlas() const;

		// Section 6.8.6's allocation of the frame just rendered: which spot lights got
		// a tile and where. A test reads it to reason about the atlas without repeating
		// the allocation.
		[[nodiscard]] const SpotShadowLayout& GetSpotShadowLayout() const { return m_SpotShadowLayout; }

		// Section 6.8.7's selection for the frame just rendered: which point lights
		// got a cube and in which order, which is their cube index.
		[[nodiscard]] const PointShadowLayout& GetPointShadowLayout() const { return m_PointShadowLayout; }

		// Pass 0: cull, sort and batch `scene`, and fill GetStats.
		//
		// The indices returned by GetTransparentItems refer to
		// RenderScene::Meshes of the scene passed here, so that scene must
		// outlive every read; nothing is copied out of it.
		void Prepare(const RenderScene& scene);

		[[nodiscard]] const RendererStats& GetStats() const { return m_Stats; }

		// Section 6.15: the timer of one pass. `BeginPassTimer` returns null when
		// the device has no timestamp queries, and `EndPassTimer` accepts that.
		[[nodiscard]] nvrhi::TimerQueryHandle BeginPassTimer(nvrhi::ICommandList* commandList, std::string_view name);
		void EndPassTimer(nvrhi::ICommandList* commandList, nvrhi::TimerQueryHandle query);
		// Reads the queries of the slot this frame reuses -- the frame two frames
		// ago -- into m_PassGpuMs, and returns them to the pool.
		void PollPassTimers();

		// The batched Opaque and Mask items in draw order. Each is one
		// drawIndexed.
		[[nodiscard]] std::span<const DrawBatch> GetOpaqueBatches() const { return m_OpaqueBatches; }

		// The Blend items in back-to-front order, as indices into the scene's
		// Meshes. One draw each, never batched.
		[[nodiscard]] std::span<const uint32_t> GetTransparentItems() const { return m_TransparentItems; }

		// The instance matrices of the batched items, in sorted order.
		[[nodiscard]] std::span<const glm::mat4> GetInstances() const { return m_Instances; }

		// The full 128-byte instance records (section 6.4.7), in the same order.
		[[nodiscard]] std::span<const InstanceData> GetInstanceData() const { return m_InstanceData; }

	private:
		// Section 6.6.4: 16 x 9 x 24 clusters, 128 lights kept per cluster, and
		// 1024 point and spot lights submitted at most.
		// NOTE (M5.7): the per-cluster counts are compared against a CPU
		// reference by the 1,024-light debug scene the plan names for this
		// milestone. It needs a way to read ClusterLightCounts back, which the
		// debug-geometry pass brings with the rest of the read-back plumbing.
		static constexpr uint32_t ClusterCountX = 16;
		static constexpr uint32_t ClusterCountY = 9;
		static constexpr uint32_t ClusterCountZ = 24;
		static constexpr uint32_t ClusterTotal = ClusterCountX * ClusterCountY * ClusterCountZ;
		static constexpr uint32_t ClusterMaxLights = 128;
		// Lights are binned in batches of one groupshared sphere array.
		static constexpr uint32_t LightBatch = 128;
		static constexpr uint32_t MaxLights = 1024;
		// The counter the culling shader increments (section 6.6.4 step 4).
		static constexpr uint32_t FeedbackOverflow = 0;
		// The internal resolution: output x RenderScale, at least 64x64
		// (section 6.6.1).

		// Drops and rebuilds the frame textures when any of the four values of
		// section 6.14.2 changed.
		void EnsureFrameResources();

		// Drops every cached framebuffer, which the pass that needs one rebuilds.
		// Called whenever the frame resources are recreated: a framebuffer binds the
		// textures of the set it was built from, so one that outlived its set would
		// draw the frame into textures that are no longer the renderer's.
		void ReleaseFramebuffers();

		// Fills the ViewConstants of section 6.4.7 into this frame's slot. The
		// write to the volatile constant buffer happens on the frame's command
		// list (UploadViewConstants), because nvrhi tracks volatile writes per
		// command list.
		void FillViewConstants(const RenderScene& scene);

		// Records the volatile writes of this frame's ViewConstants and
		// ShadowConstants on the command list that binds them.
		void UploadFrameConstants(nvrhi::ICommandList* commandList);

		// Writes the instance records to the structured buffer of section 6.4.7.
		void WriteInstances();

		// Uploads the light list to the Lights buffer (section 6.6.4).
		void WriteLights();

		// Section 6.6.4, step "light list preparation": the point and spot lights
		// of the scene whose bounding sphere meets the camera frustum, capped at
		// MaxLights by radiance over distance, points first and then spots.
		void BuildLightList(const RenderScene& scene);

		// The pass-3 resources of section 6.6.4: Lights, the cluster buffers and
		// the feedback buffer with its per-frame-in-flight staging copy.
		void CreateClusterBuffers();

		// Section 6.10.3's three GPU buffers: the exposure the adaptation writes and
		// the tonemap reads, the 256-bin histogram, and the host-visible copy the
		// statistics read. None of them depends on the resolution, so they are
		// created once and survive a resize -- which is why a resize sets the reset
		// flag rather than recreating them.
		void CreateExposureBuffers();

		// Marks the cluster AABBs stale when the projection or the internal size
		// changed, since the AABBs depend on nothing else (section 6.6.1, pass 3).
		void UpdateClusterGrid(const RenderScene& scene);

		// Maps the staging copy of the slot the frame in flight is about to write,
		// which is the one BeginFrame fenced, or null when no frame has filled it
		// yet. Only that slot may be mapped: the other belongs to the frame still
		// in flight and its copy may not have landed.
		[[nodiscard]] void* MapFencedStagingSlot(const nvrhi::BufferHandle& staging) const;

		// Copies RendererFeedback to staging and reads the copy of the frame
		// in flight's slot into m_Stats.OverflowingClusters, warning at most once
		// every five seconds (section 6.6.4).
		void UpdateLightOverflow();

		// The forward pipeline of one ALPHA_MODE permutation (0 Opaque, 1 Mask,
		// 2 Blend), one cull mode and one front-face winding (sections 6.6.5 and
		// 6.6.7). The Blend variant carries the premultiplied blend state of
		// section 6.5.1. SHADOW_QUALITY is always the low variant until the shadow
		// maps exist (section 6.5.4).
		// `overdraw` is section 6.17's fragment-count view: no depth test and additive
		// blending, so the pass counts fragments instead of shading them.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetForwardPipeline(
			uint32_t alphaMode, bool doubleSided, bool mirrored, bool overdraw = false);

		// SceneColor + Depth, at the internal resolution. Cached like the prepass
		// framebuffer.
		[[nodiscard]] nvrhi::IFramebuffer* GetForwardFramebuffer();

		// Pass 5 (section 6.6.5): the Opaque and Mask batches into SceneColor.
		// Returns the drawIndexed count it recorded.
		[[nodiscard]] uint32_t RenderForwardOpaque(nvrhi::ICommandList* commandList, const RenderScene& scene);

		// Pass 6 (section 6.6.6): the skybox over the pixels the prepass left at
		// the far plane. Runs only when the scene has an environment map and asks
		// to show it. Returns true when it recorded the draw.
		bool RenderSkybox(nvrhi::ICommandList* commandList, const RenderScene& scene);

		// Pass 7 (section 6.6.7): the Blend items, one draw each and back to front,
		// into SceneColor. Returns the drawIndexed count it recorded.
		[[nodiscard]] uint32_t RenderForwardTransparent(nvrhi::ICommandList* commandList);

		// Section 6.17's wireframe view: the frame's meshes drawn again as lines, in
		// the place of 6.6.1's pass 8.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetWireframePipeline();
		[[nodiscard]] uint32_t RenderWireframe(nvrhi::ICommandList* commandList);

		// Pass 11 (section 6.10.4): SceneColor into Ldr, at the internal
		// resolution. Pass 12 (section 6.10.7): Ldr into Output, at the output
		// resolution, which is also the RenderScale resample. Pass 14 (section
		// 6.6.9): Output into the swapchain, which only the runtime's renderer
		// does.
		void RenderTonemap(nvrhi::ICommandList* commandList, const RenderScene& scene);
		void RenderAntiAliasing(nvrhi::ICommandList* commandList, const RenderScene& scene);
		void RenderPresent(nvrhi::ICommandList* commandList);

		// The pipeline of one fullscreen post pass: the shared triangle vertex
		// shader of section 6.3.8, one pixel shader, one permutation, no input
		// layout, no depth and no blending. The define is named rather than typed
		// because ShaderDefine lives in ShaderLibrary.h, which this header does not
		// include.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetPostPipeline(
			std::string_view file, std::string_view entry, std::string_view defineName, int32_t defineValue);

		// Pass 6's pipeline (section 6.6.6): the shared fullscreen triangle, whose
		// NDC z = 0 is the reversed-Z far plane, into SceneColor, depth-tested
		// against Depth without writing it.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetSkyboxPipeline();

		// The set-1 binding of one post pass, created every frame.
		[[nodiscard]] nvrhi::BindingSetHandle RecordPostInput(nvrhi::ITexture* source);

		// Pass 14's pipeline and its single-binding set (section 6.6.9).
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetPresentPipeline();
		[[nodiscard]] nvrhi::BindingSetHandle RecordPresentInput(nvrhi::ITexture* source);

		// One fullscreen pass: the triangle of section 6.3.8 into `framebuffer` at
		// the given size, reading `input`. `bindView` binds this frame's view set
		// and its push constants, which only a pass whose layouts declare them can
		// take: the present pass binds the single set of section 6.6.9 instead.
		bool RecordFullscreenPass(nvrhi::ICommandList* commandList, nvrhi::GraphicsPipelineHandle pipeline,
			nvrhi::IFramebuffer* framebuffer, float width, float height, nvrhi::IBindingSet* input, bool bindView = true);

		// SceneColor + Ldr, and Ldr + Output, both without depth.
		[[nodiscard]] nvrhi::IFramebuffer* GetTonemapFramebuffer();
		[[nodiscard]] nvrhi::IFramebuffer* GetOutputFramebuffer();

		// The volatile view-constant buffers and the instance buffer, created
		// once (section 6.4.7).
		void CreatePerFrameBuffers();

		// The prepass pipeline of one ALPHA_MODE permutation, one cull mode and one
		// front-face winding (section 6.6.3: "cull per material", section 6.4.6:
		// mirrored items invert the winding).
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetDepthPrepassPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored);

		// The set 0 of this frame: the view constants, the instance buffer and
		// the section 6.3.6 substitutes for everything else. The sky slots bind
		// the frame's environment map when there is one, which FillViewConstants
		// remembers because this runs after it and takes no scene.
		void BuildViewBindingSet();
		// The frame's set 0 with the cascade shadow map at t4 as given; the shadow
		// pass gets one that binds the substitute.
		[[nodiscard]] nvrhi::BindingSetHandle CreateViewBindingSet(
			nvrhi::ITexture* cascadeShadowMap, nvrhi::ITexture* spotShadowAtlas, nvrhi::ITexture* pointShadowCubes);

		// Normals + Depth, at the internal resolution. Cached, because a resize
		// invalidates it and everything else does too.
		[[nodiscard]] nvrhi::IFramebuffer* GetPrepassFramebuffer();

		// One drawIndexed of a batch: the two vertex streams, the index buffer,
		// both binding sets and the push constants of section 6.3.6. The prepass
		// and the forward pass draw the same batches differently, so everything
		// they share lives here. Returns false when the batch has no mesh, no
		// material or no render data.
		//
		// bindsMaterialSet says whether the pipeline declares the material's layout:
		// section 6.8.2's Opaque shadow casters do not, and nvrhi refuses a binding
		// set the pipeline does not declare.
		bool RecordBatchDraw(nvrhi::ICommandList* commandList, nvrhi::GraphicsPipelineHandle pipeline, nvrhi::IFramebuffer* framebuffer,
			const nvrhi::ViewportState& viewport, const DrawBatch& batch, bool doubleSided, bool bindsMaterialSet = true,
			nvrhi::BindingSetHandle viewBindingSet = nullptr);

		// Pass 2 (section 6.6.3). Returns the drawIndexed count it recorded.
		[[nodiscard]] uint32_t RenderDepthPrepass(nvrhi::ICommandList* commandList);

		// Runs the hooks registered at one point, in insertion order (section
		// 6.6.10). Builds the frame's RenderContext around them.
		void RunPassHooks(PassHookPoint point, nvrhi::ICommandList* commandList, const RenderScene& scene);

		// Section 6.10.6's quality row: the counts and limits that every shadow lookup
		// reads, whatever casts it. They belong to the shadow system rather than to the
		// cascade fit, because a scene with a shadowing spot and no sun still filters.
		void UpdateShadowQualityConstants();

		// Section 6.8.3: fits the directional light's cascades and writes them into
		// m_ShadowConstantData and m_CascadeFit. Runs once per frame, before the frame
		// constants are uploaded, and needs no device.
		void FitShadowCascades(const RenderScene& scene);

		// Section 6.8.6: picks the frame's shadow-casting spots, sizes and packs their
		// tiles into the atlas, and writes the result into m_ShadowConstantData and
		// m_SpotShadowLayout. Runs with FitShadowCascades, before the light list is
		// written, because a spot's ShadowIndex is the tile it was given.
		void LayoutSpotShadowMaps(const RenderScene& scene);

		// Section 6.8.7: picks the frame's shadow-casting points, in importance order
		// so that a light's place in the result is its cube index, and writes the
		// result into m_ShadowConstantData and m_PointShadowLayout. Runs with
		// LayoutSpotShadowMaps and for the same reason.
		void LayoutPointShadowMaps(const RenderScene& scene);

		// Pass 1 (section 6.8). Records every cascade's depth into its layer of the
		// frame's cascade map, then every spot light's into its tile of the atlas.
		// Returns the drawIndexed count it recorded.
		[[nodiscard]] uint32_t RenderShadowMaps(nvrhi::ICommandList* commandList);

		// Section 6.8.6: records every allocated spot light's casters into its tile of
		// the atlas. Returns the drawIndexed count it recorded.
		// Both return the draws they issue and report how many views they rendered, so
		// RendererStats::ShadowViews can count cascades, tiles and cube faces alike.
		[[nodiscard]] uint32_t RenderSpotShadowMaps(nvrhi::ICommandList* commandList, uint32_t& viewsRendered);
		// Section 6.8.7: records every shadowed point light's casters into its six
		// faces. Returns the drawIndexed count it recorded.
		[[nodiscard]] uint32_t RenderPointShadowMaps(nvrhi::ICommandList* commandList, uint32_t& viewsRendered);
		// A framebuffer over one layer of the point cubes.
		[[nodiscard]] nvrhi::IFramebuffer* GetPointShadowFramebuffer(uint32_t layer);
		// One shadow view's worth of casters into `framebuffer` through `viewport`.
		// Shared by the cascades and the spot tiles: they differ only in the two.
		// faceView inverts the winding for section 6.8.7's cube faces.
		[[nodiscard]] uint32_t DrawShadowCasters(
			nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer, const nvrhi::ViewportState& viewport, bool faceView);
		// A framebuffer over the whole spot atlas; a tile is its viewport, not a second
		// framebuffer.
		[[nodiscard]] nvrhi::IFramebuffer* GetSpotAtlasFramebuffer();

		// Section 6.8.2's caster pipeline. alphaMode 0 is the position-only variant
		// with no pixel shader; 1 adds ShadowMaskPS for the alpha-clipped materials.
		// faceView inverts the front-face winding for section 6.8.7's cube faces,
		// whose views have determinant -1 (6.1.4).
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetShadowPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored, bool faceView);

		// The framebuffer that renders into one layer of the cascade map. Created on
		// demand and kept, because a framebuffer per frame would be 4 allocations a
		// frame for something that never changes.
		[[nodiscard]] nvrhi::IFramebuffer* GetCascadeFramebuffer(uint32_t layer);

		// Pass 3 (section 6.6.4): the AABB build, when it is due, and the culling
		// dispatch. One marker covers both.
		void RenderLightCulling(nvrhi::ICommandList* commandList);

		// Pass 9, the dual-filter bloom of section 6.10.2.
		void RenderBloom(nvrhi::ICommandList* commandList, const RenderScene& scene);

		// Pass 10, the histogram and the adaptation of section 6.10.3. Two
		// dispatches under one marker, and a copy of the result into a host-visible
		// staging buffer so RendererStats can report the exposure two frames later.
		void RenderExposure(nvrhi::ICommandList* commandList, const RenderScene& scene);

		// Reads the staging copy the frame in flight's slot holds into
		// RendererStats::Exposure. Same slot rule as the cluster counter.
		void UpdateExposureStats();

		// Pass 4 (section 6.9): the depth prefilter, the horizon search, the two
		// denoise passes and the upsample. One marker covers all of them, and the
		// whole pass is skipped when the preset has no GTAO or the scene turned it
		// off -- which is what leaves the t9 binding a dummy.
		void RenderAmbientOcclusion(nvrhi::ICommandList* commandList, const RenderScene& scene);

		// Whether pass 4 will run this frame: the preset has the AO chain and the
		// scene asked for it. FillViewConstants and the t9 binding both ask.
		[[nodiscard]] bool AmbientOcclusionEnabled(const RenderScene& scene) const;

		// True when a Render was asked for without a device.
		void WarnNoDeviceOnce();

		// Member fields are declared largest-alignment first, which the padding
		// check of clang-analyzer enforces (14-CodeStyle.md section 14.6.2).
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

		// The CPU copies of the GPU constant blocks, each in its own allocation.
		//
		// ExposureConstants, ShadowConstants, GTAOConstants and ViewConstants are
		// alignas(16), because that is how the GPU lays a constant buffer out. Inline
		// they would give this class extended alignment, and a class with extended
		// alignment is padded to a multiple of it wherever a member needs placing: MSVC
		// reports that padding as C4324 and /WX makes it a build error. Arranging the
		// members does not fix it -- the sizes of the members between them differ
		// between ABIs, so which ones need padding differs too. Allocated, each block
		// is placed by an over-aligned operator new instead, and this class holds
		// nothing over-aligned: no padding for a specifier to introduce anywhere.
		// Section 6.10.4's constants for the post chain, written once per frame.
		std::unique_ptr<PostPassConstants> m_PostConstantData = std::make_unique<PostPassConstants>();
		// Section 6.10.3's constants for the exposure pass, written once per frame.
		std::unique_ptr<ExposureConstants> m_ExposureConstantData = std::make_unique<ExposureConstants>();
		std::unique_ptr<ShadowConstants> m_ShadowConstantData = std::make_unique<ShadowConstants>();
		// Section 6.10.2's constants for the ambient-occlusion pass.
		std::unique_ptr<GTAOConstants> m_AoConstantData = std::make_unique<GTAOConstants>();
		// The volatile view-constant buffer's storage, one entry per frame in
		// flight so that two frames never write the same one (section 6.4.7).
		using ViewConstantStorage = std::array<ViewConstants, GraphicsDevice::FramesInFlight>;
		std::unique_ptr<ViewConstantStorage> m_ViewConstantData = std::make_unique<ViewConstantStorage>();
		// Section 6.8.3's fit, kept for the shadow pass and for the tests: the four
		// matrices it produced and the sphere each cascade was fitted around.
		CascadeFitOutput m_CascadeFit{};
		// The direction the cascades were fitted to, for the w of ShadowViewConstants'
		// Params. Zero when nothing casts.
		glm::vec3 m_ShadowLightDirection{ 0.0f, 0.0f, 1.0f };
		// Section 6.8.6's decision for the frame, and the tile index of every spot light
		// of the scene, indexed the way RenderScene::SpotLights is. NoShadowIndex where
		// the light cast no shadow or got no tile.
		SpotShadowLayout m_SpotShadowLayout{};
		std::vector<uint32_t> m_SpotShadowIndexByLight{};
		// Section 6.8.7's decision for the frame and the cube index of every point
		// light of the scene, indexed the way RenderScene::PointLights is.
		PointShadowLayout m_PointShadowLayout{};
		std::vector<uint32_t> m_PointShadowIndexByLight{};

		GraphicsDevice* m_Device = nullptr;
		AssetManagerBase* m_Assets = nullptr;
		// Section 6.6.6: the environment map of the frame being recorded, kept for
		// BuildViewBindingSet, which binds its two cube maps at t7 and t10 and takes
		// no scene. Null when the scene has no sky.
		const class EnvironmentMap* m_FrameEnvironmentMap = nullptr;
		// One command list per renderer, reused (section 6.14.3).
		nvrhi::CommandListHandle m_CommandList;
		// Section 6.3.1: the handle owns the framebuffer, so the renderer holds a
		// handle and never a bare IFramebuffer pointer.
		nvrhi::FramebufferHandle m_Framebuffer;
		nvrhi::FramebufferHandle m_ForwardFramebuffer;
		// Section 6.6.10's hooks, one vector per point.
		std::array<std::vector<Scope<RenderPassHook>>, 4> m_PassHooks;
		nvrhi::FramebufferHandle m_TonemapFramebuffer;
		nvrhi::FramebufferHandle m_OutputFramebuffer;
		// One per cascade layer, created on demand by GetCascadeFramebuffer: section
		// 6.8.2 renders into a single layer of a four-layer array, and a framebuffer
		// binds the layer through its attachment's subresource set.
		std::array<nvrhi::FramebufferHandle, MaxCascadeCount> m_CascadeFramebuffers;
		// One for the whole spot atlas: section 6.8.2 makes a tile a viewport and a
		// scissor of the image rather than an attachment of its own.
		nvrhi::FramebufferHandle m_SpotAtlasFramebuffer{};
		// One per point shadow layer, created on demand by GetPointShadowFramebuffer.
		std::array<nvrhi::FramebufferHandle, PointShadowLayerCount> m_PointShadowFramebuffers{};
		nvrhi::BufferHandle m_PostConstants;
		uint64_t m_InstanceCapacityBytes = 0;
		nvrhi::BufferHandle m_InstanceBuffer;
		nvrhi::BufferHandle m_ShadowConstants;
		nvrhi::BufferHandle m_ShadowViewConstants;
		nvrhi::BindingSetHandle m_ViewBindingSet;
		// The same set with the substitute at t4, for the shadow pass (see
		// CreateViewBindingSet).
		nvrhi::BindingSetHandle m_ShadowViewBindingSet;
		// Pass 3's set (section 6.6.4), rebuilt whenever a cluster buffer or the
		// light list changed -- which is every frame the light count changes.
		nvrhi::BindingSetHandle m_ClusterBindingSet;
		// Section 6.6.4: Lights, 1024 entries.
		nvrhi::BufferHandle m_LightBuffer;
		// ClusterAABBs is rewritten only when the projection or the size moves.
		nvrhi::BufferHandle m_ClusterAabbs;
		nvrhi::BufferHandle m_ClusterLightCounts;
		nvrhi::BufferHandle m_ClusterLightIndices;
		nvrhi::BufferHandle m_RendererFeedback;
		nvrhi::ComputePipelineHandle m_ClusterBuildPipeline;
		nvrhi::ComputePipelineHandle m_LightCullPipeline;
		// Pass 4's five compute pipelines. PrefilterDepthCS has the two
		// permutations, so the prefilter is two handles and the other three are one
		// each; a blob that does not resolve leaves its handle null and skips that
		// dispatch every frame (section 6.16).
		std::array<nvrhi::ComputePipelineHandle, 2> m_AoPrefilterPipelines;
		nvrhi::ComputePipelineHandle m_AoMainPipeline;
		nvrhi::ComputePipelineHandle m_AoDenoisePipeline;
		nvrhi::ComputePipelineHandle m_AoUpsamplePipeline;

		// Pass 9's pipelines, and the pass-9 constants of section 6.10.2.
		nvrhi::ComputePipelineHandle m_BloomDownsamplePipelines[2];
		nvrhi::ComputePipelineHandle m_BloomUpsamplePipeline;
		nvrhi::BufferHandle m_BloomConstants;
		// The volatile b0 of the four dispatches, and the CPU copy written into it.
		// One buffer rather than one per frame in flight, because it is written on
		// the frame's command list exactly like ShadowConstants.
		nvrhi::BufferHandle m_AoConstants;
		// Section 6.6.4: the cluster-overflow warning is rate-limited to once per
		// five seconds, and the over-capacity warning to once per second. The
		// instance-overflow warning has its own clock further down.
		std::chrono::steady_clock::time_point m_LastClusterOverflowWarn{};
		std::chrono::steady_clock::time_point m_LastLightCapWarn{};
		// One host-visible staging buffer per frame in flight, so the copy of the
		// frame being submitted is never the one being read.
		std::array<nvrhi::BufferHandle, GraphicsDevice::FramesInFlight> m_FeedbackStaging{};
		// Absent until the first overflow warning, which is why it is optional
		// rather than a time_point to compare against.
		std::optional<std::chrono::steady_clock::time_point> m_LastOverflowWarn;
		// The volatile view-constant buffer, one handle per frame in flight.
		std::vector<nvrhi::BufferHandle> m_ViewConstants;
		std::vector<LightData> m_LightData;
		std::vector<InstanceData> m_InstanceData;
		// The sort scratch of section 6.4.6, one entry per surviving item. They
		// are members so that a steady frame count allocates nothing: std::sort
		// needs a contiguous container and Prepare runs every frame.
		std::vector<SortEntry> m_SortScratch;
		std::vector<TransparentEntry> m_TransparentScratch;
		std::vector<uint32_t> m_CulledByPick;
		std::vector<uint32_t> m_VisibleByPick;
		std::vector<DrawBatch> m_OpaqueBatches;
		std::vector<uint32_t> m_TransparentItems;
		// One batch per Blend item, in the same back-to-front order as
		// m_TransparentItems. Each holds a single instance, which is appended to
		// m_Instances after every opaque one, so the two passes draw out of the
		// same uploaded instance buffer.
		std::vector<DrawBatch> m_TransparentBatches;
		std::vector<glm::mat4> m_Instances;

		SceneRendererSpecification m_Specification;
		FrameResources m_Resources;
		RendererStats m_Stats;

		// Section 6.15's per-pass GPU timers: one query per pass per frame in
		// flight, read two frames later, when the slot that recorded them comes
		// round again. A device without timestamp queries leaves them all null and
		// the statistics stay empty rather than wrong.
		struct PassTimer
		{
			std::string Name;
			nvrhi::TimerQueryHandle Query;
		};
		std::array<std::vector<PassTimer>, GraphicsDevice::FramesInFlight> m_PassTimers;
		// The times of the frame that used each slot two frames ago, in pass order.
		std::array<std::vector<std::pair<std::string, float>>, GraphicsDevice::FramesInFlight> m_PassGpuMs;
		// Queries released by the read-back above, reused by the next frame rather
		// than created and destroyed every one.
		std::vector<nvrhi::TimerQueryHandle> m_FreeTimerQueries;
		// Section 6.10.3: the exposure multiplier and its log2 and average log
		// luminance, four floats, written by ExposureAdaptCS and read by the
		// tonemap at t11 of set 0.
		nvrhi::BufferHandle m_ExposureBuffer;
		// The 256-bin log-luminance histogram, cleared to zero at the start of
		// every frame.
		nvrhi::BufferHandle m_ExposureHistogram;
		// One host-visible copy of the exposure per frame in flight, as above.
		std::array<nvrhi::BufferHandle, GraphicsDevice::FramesInFlight> m_ExposureStaging{};
		// The pass's constants, one write per dispatch and two frames in flight.
		nvrhi::BufferHandle m_ExposureConstants;
		nvrhi::ComputePipelineHandle m_ExposureHistogramPipeline;
		nvrhi::ComputePipelineHandle m_ExposureAdaptPipeline;
		// The CPU copy of ExposureBuffer[0] the pass-5 clear divides by (section
		// 6.6.2). RendererStats::Exposure mirrors it for the UI and the tests; this
		// is the one the renderer itself uses, and it is never the stats' cleared
		// value. Neutral until the first read-back.
		float m_Exposure = 1.0f;
		// Section 6.6.8's debug renderer, owned per section 6.14.1. It records the two
		// debug passes from the vertices its `Draw*` calls collected this frame.
		DebugRenderer m_Debug;
		OverlayRenderer m_Overlay;
		WorldTextRenderer m_WorldText;
		bool m_OverlayBegunThisFrame = false;
		// The last internal size the frame textures were built for, so a resize
		// is detected without asking FrameResources.
		uint32_t m_DesiredInternalWidth = 0;
		uint32_t m_DesiredInternalHeight = 0;
		// The quality the live FrameResources were built at, kept apart from the
		// specification's so a SetQuality is only applied once the resources follow.
		FrameQuality m_ResourcesQuality = FrameQuality::Medium;
		// Frame-local ids, section 6.4.6: the first time a pointer is seen this
		// frame it gets the next id, counting from 0. Both maps are cleared every
		// frame along with their counter, so the ids a frame uses are always the
		// small ones and the 16-bit field never runs out in practice. Id 65535 is
		// the overflow value, which forces its item out of any batch.
		uint32_t m_NextMaterialId = 0;
		uint32_t m_NextMeshId = 0;
		std::unordered_map<const void*, uint16_t> m_MaterialIds;
		std::unordered_map<const void*, uint16_t> m_MeshIds;
		glm::vec2 m_ClusterAabbSize{ 0.0f, 0.0f };
		glm::mat4 m_ClusterAabbProjection{};
		bool m_NoDeviceWarned = false;
		bool m_ClusterAabbsDirty = true;
		// Section 6.10.3: the exposure snaps to its target on the first frame, on a
		// scene reset and after a resize. Set by Render, cleared by the dispatch that
		// consumes it.
		bool m_ExposureResetPending = true;
		// Set once when the device cannot create timer queries, and then never again.
		bool m_TimerQueriesSupported = true;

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
	};
}
