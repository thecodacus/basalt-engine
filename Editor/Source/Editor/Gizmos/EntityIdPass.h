#pragma once

#include "Basalt/Renderer/SceneRenderer.h"

#include <nvrhi/nvrhi.h>

namespace Basalt::Editor
{
	/// Section 6.12.1's entity ID pass, registered at `PassHookPoint::AfterPrepass`.
	///
	/// It draws the main view's geometry a second time into an R32_UINT target, one
	/// `PickId` per texel, which is what makes clicking an object a buffer read instead
	/// of a ray trace. Two things make it agree with the image the user is looking at:
	///
	///   - it depth-tests `GreaterOrEqual` against the prepass's depth and writes no
	///     depth, so a surface hidden behind another one never claims its pixels;
	///   - it draws the same batches, in the same order, with the same culling and the
	///     same `ALPHA_MODE` permutations, so the silhouette it produces is the
	///     silhouette of the frame.
	///
	/// The Blend items come last, one draw each, so a transparent object is pickable
	/// where it is the front-most surface (section 6.12.1).
	///
	/// The shader is the editor's own (`Editor/Shaders/EntityId.hlsl`) rather than the
	/// engine's: only the editor picks, so only the editor ships the blob.
	class EntityIdPass final : public Basalt::RenderPassHook
	{
	public:
		void Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context) override;

		void OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight) override;

		[[nodiscard]] const char* GetName() const override { return "EntityId"; }

		/// The draws the last Execute issued, which a test asserts on: a pass that drew
		/// nothing would leave the whole buffer at 0 and every pick would come back empty.
		[[nodiscard]] uint32_t GetLastDrawCount() const { return m_LastDraws; }

	private:
		// R32_UINT over D32, GreaterOrEqual and no depth write.
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetPipeline(uint32_t alphaMode, bool doubleSided, bool mirrored);

		// The entity ID target over the prepass's depth, rebuilt when the frame textures
		// are (section 6.14.2).
		[[nodiscard]] nvrhi::IFramebuffer* GetFramebuffer(const Basalt::RenderContext& context);

		uint32_t m_LastDraws = 0;
		nvrhi::FramebufferHandle m_Framebuffer;
		uint32_t m_Width = 0;
		uint32_t m_Height = 0;
	};
} // namespace Basalt::Editor
