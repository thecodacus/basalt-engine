#pragma once

#include "Basalt/Core/UUID.h"
#include "Basalt/Renderer/SceneRenderer.h"

#include <nvrhi/nvrhi.h>

#include <vector>

namespace Basalt
{
	struct RenderScene;
	class Scene;
	class GraphicsDevice;
} // namespace Basalt

namespace Basalt::Editor
{
	class Selection;

	/// Section 6.12.3: the ring the editor draws around the selection, as a pass hook
	/// at `PassHookPoint::AfterTonemap`.
	///
	/// It is a fullscreen pass over the frame's `Output`, reading two resources: the
	/// entity ID buffer the picker's pass filled, and a mask of one `uint` per PickId
	/// saying whether that entity is selected, is a descendant of a selected one, or is
	/// neither. Reading the mask rather than a list of entities is what keeps the pass
	/// at one texture fetch per pixel: the shader indexes it with the ID in front of it
	/// and never looks at the selection.
	///
	/// Main thread only. Not for the runtime, which has no selection and registers no
	/// hooks.
	class SelectionOutlinePass final : public Basalt::RenderPassHook
	{
	public:
		/// Rebuilds the mask of section 6.12.3 from the selection and the scene's
		/// hierarchy: a selected entity is 1, a descendant of one is 2, everything else
		/// is 0. Call it once per frame, before the frame renders.
		///
		/// The walk is here rather than in the panel because it needs the hierarchy, and
		/// the hierarchy is not the panel's to know about.
		void Update(Basalt::Scene& scene, const Basalt::RenderScene& frame, const Selection& selection);

		/// Section 6.6.10. Does nothing until a mask has been handed in.
		void Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context) override;

		// Section 6.6.10: the framebuffer binds Output, which a resize replaces, so
		// this one goes with it.
		void OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight) override;

		/// Section 6.6.10: the marker name of the pass, which is also its name in
		/// `stats.get` (section 6.6.1: the editor's outline hook is `SelectionOutline`).
		[[nodiscard]] const char* GetName() const override { return "SelectionOutline"; }

		/// Section 10.3.1's play-mode gate: a running session hides the editor's own
		/// visualisation, and the selection outline is one of them. A hidden pass draws
		/// nothing rather than unregistering itself, the way the grid pass does.
		void SetVisible(bool visible) { m_Visible = visible; }

		[[nodiscard]] bool IsVisible() const { return m_Visible; }

		/// True when the last `Execute` drew. A test asserts on it to tell "the mask was
		/// empty" from "the pass did not run".
		[[nodiscard]] bool DidDraw() const { return m_Drew; }

	private:
		// The buffer of the mask, sized to `mask.size()`. Recreated when the scene's
		// pick table changes size, which is the only thing that changes it.
		[[nodiscard]] nvrhi::IBuffer* GetMaskBuffer(nvrhi::IDevice& device, size_t count);

		// Section 6.12.3's two bindings: the ID buffer in t0 and the mask in t1.
		[[nodiscard]] nvrhi::BindingLayoutHandle GetLayout(nvrhi::IDevice& device);

		// The pipeline: the shared fullscreen triangle over `Output`, blended.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetPipeline(nvrhi::Format outputFormat);

		// A framebuffer over `Output` at the output resolution.
		[[nodiscard]] nvrhi::IFramebuffer* GetFramebuffer(nvrhi::IDevice& device, nvrhi::ITexture* output);

		std::vector<uint32_t> m_Mask;
		nvrhi::BufferHandle m_MaskBuffer;
		size_t m_MaskBufferCount = 0;
		// What the buffer holds, so the upload happens only when the selection moved: a
		// per-frame write would stage a copy every frame for a value that sits still
		// until the user clicks.
		std::vector<uint32_t> m_UploadedMask;
		nvrhi::BindingLayoutHandle m_Layout;
		nvrhi::GraphicsPipelineHandle m_Pipeline;
		nvrhi::FramebufferHandle m_Framebuffer;
		bool m_Visible = true;
		bool m_Drew = false;
	};
} // namespace Basalt::Editor
