#pragma once

#include "Basalt/Renderer/SceneRenderer.h"

#include <nvrhi/nvrhi.h>

namespace Basalt::Editor
{
	/// Section 6.12.4's ground grid, as a pass hook at `PassHookPoint::AfterTonemap`.
	///
	/// It is a fullscreen pass over the frame's `Output`: every pixel unprojects itself
	/// to the plane y = 0 and is then depth-tested against the scene, so the grid reads
	/// as a floor the objects stand on rather than a film over the frame. It reads the
	/// frame's depth buffer and nothing else -- the view constants come from the view
	/// set it binds, which is also where its point sampler comes from.
	///
	/// Main thread only. The runtime registers no hooks, and a game does not want an
	/// editor's floor.
	class ViewportGridPass final : public Basalt::RenderPassHook
	{
	public:
		/// Section 6.6.10. Does nothing while `SetVisible(false)` holds.
		void Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context) override;

		// Section 6.6.10: the framebuffer binds Output, which a resize replaces, so
		// this one goes with it.
		void OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight) override;

		/// Section 6.6.10: the marker name of the pass, which is also its name in
		/// `stats.get` (section 6.6.1: the editor's grid hook is `Grid`).
		[[nodiscard]] const char* GetName() const override { return "Grid"; }

		/// Section 10.3.9's "Show Grid": the View menu drives this, and a hidden pass
		/// draws nothing rather than unregistering itself, so the frame keeps its hook
		/// list and its timing rows.
		void SetVisible(bool visible) { m_Visible = visible; }

		[[nodiscard]] bool IsVisible() const { return m_Visible; }

	private:
		// Section 6.12.4's one binding: the frame's depth buffer, in t0 of set 1. Set 0
		// is the view set, whose b0 and s2 the shader also reads.
		[[nodiscard]] nvrhi::BindingLayoutHandle GetLayout(nvrhi::IDevice& device);

		// The pipeline: the shared fullscreen triangle over `Output`, blended.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetPipeline(nvrhi::Format outputFormat);

		// A framebuffer over `Output` at the output resolution.
		[[nodiscard]] nvrhi::IFramebuffer* GetFramebuffer(nvrhi::IDevice& device, nvrhi::ITexture* output);

		nvrhi::BindingLayoutHandle m_Layout;
		nvrhi::GraphicsPipelineHandle m_Pipeline;
		nvrhi::FramebufferHandle m_Framebuffer;
		bool m_Visible = true;
	};
} // namespace Basalt::Editor
