// The screen-space overlay, docs/design/06-Renderer.md section 6.13.3.
//
// Pass 13's whole content: solid rectangles, textured quads and text, in
// submission order, over the finished image and with no depth. The SceneRenderer
// calls BeginFrame before the frame's script update so a `UI.*` call from Lua
// lands in this frame, then submits the scene's screen-space TextComponents and
// finally Render.
//
// Units are logical pixels -- framebuffer pixels divided by the window's content
// scale -- with the origin at the top-left of the game view, +X right and +Y
// down. The vertex the shader takes is in output framebuffer pixels, so the
// conversion happens here at BeginFrame and Render is the only place that knows
// about the scale.
//
// Main thread only, like the rest of section 6.1's renderer classes.

#pragma once

#include "Basalt/Renderer/TextLayout.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace nvrhi
{
	class ICommandList;
	class IDevice;
	class IFramebuffer;
}

namespace Basalt
{
	class Font;
	class FrameResources;
	class PipelineCache;
	class ShaderLibrary;
	class Texture2D;
	class FrameResources;

	class OverlayRenderer
	{
	public:
		// Section 6.13.3's vertex: 36 bytes. POSITION is in output framebuffer
		// pixels, so a quad written in logical pixels is scaled on the way in.
		struct Vertex
		{
			glm::vec2 Position;
			glm::vec2 Uv;
			glm::vec4 Colour;
			uint32_t Mode;
		};

		// Section 6.13.3's capacity. A frame that asks for more drops the excess
		// quads and warns once a second, rather than growing without bound: the
		// buffer is sized once and a runaway UI is a bug to see, not to absorb.
		static constexpr uint32_t MaxQuads = 16384;
		// Six indices per quad, one index buffer for the whole frame.
		static constexpr uint32_t IndicesPerQuad = 6;

		OverlayRenderer() = default;
		OverlayRenderer(const OverlayRenderer&) = delete;
		OverlayRenderer& operator=(const OverlayRenderer&) = delete;

		// The device, shader library and pipeline cache the frame's resources are
		// made from. Set once by the SceneRenderer that owns this renderer.
		void Initialize(nvrhi::IDevice* device, ShaderLibrary* shaders, PipelineCache* pipelines);

		// Section 6.13.3's BeginFrame: records the logical size and the content
		// scale and clears the quad list. Called by the SceneRenderer once per
		// frame, before the scripts run.
		void BeginFrame(glm::vec2 logicalSize, float contentScale);

		// The size BeginFrame was given, which is what `UI.GetScreenSize` returns.
		[[nodiscard]] glm::vec2 GetLogicalSize() const { return m_LogicalSize; }

		// Section 6.13.3's SetContentScale: the display's scale, so logical-pixel
		// units survive on a HiDPI screen and a headless one stays at 1.
		void SetContentScale(float scale) { m_ContentScale = scale; }
		[[nodiscard]] float GetContentScale() const { return m_ContentScale; }

		// Section 6.13.3's four draw operations. Every position and size is in
		// logical pixels and every colour is linear RGBA. A draw past
		// MaxQuads is dropped with one warning a second.
		void DrawRect(const glm::vec2& position, const glm::vec2& size, const glm::vec4& colour);
		void DrawImage(const Texture2D& texture, const glm::vec2& position, const glm::vec2& size,
			const glm::vec4& tint = { 1.0f, 1.0f, 1.0f, 1.0f }, const glm::vec2& uvMin = { 0.0f, 0.0f },
			const glm::vec2& uvMax = { 1.0f, 1.0f });
		void DrawText(std::string_view text, const glm::vec2& position, float size, const glm::vec4& colour, const Font& font,
			OverlayAlign align = OverlayAlign::Left);

		// Section 6.13.2 step 7. Const: it does not touch the quad list.
		[[nodiscard]] glm::vec2 MeasureText(std::string_view text, float size, const Font& font) const;

		// How many quads the frame is holding, which is what a test asserts on
		// and what the render stats report.
		[[nodiscard]] uint32_t GetQuadCount() const { return static_cast<uint32_t>(m_Vertices.size() / 4); }
		[[nodiscard]] bool IsEmpty() const { return m_Vertices.empty(); }

		// Section 6.13.3's Render: pass 13, into the frame's Output, with no depth.
		// Draws nothing when the list is empty.
		void Render(nvrhi::ICommandList* commandList, const FrameResources& resources);

	private:
		// Four vertices and six indices for one quad, or nothing when the frame is
		// full. `texture` is what the quad samples, null for a solid one.
		void AppendQuad(const glm::vec2& topLeft, const glm::vec2& bottomRight, const glm::vec4& colour, const glm::vec4& uv, uint32_t mode,
			nvrhi::ITexture* texture);

		void EnsureResources(nvrhi::ICommandList* commandList);

		// Pass 13's framebuffer, cached until the output changes (section 6.13.3
		// draws into Output with no depth attachment).
		[[nodiscard]] nvrhi::FramebufferHandle GetFramebuffer(const FrameResources& resources);

		nvrhi::IDevice* m_Device = nullptr;
		ShaderLibrary* m_Shaders = nullptr;
		PipelineCache* m_Pipelines = nullptr;

		glm::vec2 m_LogicalSize{ 0.0f, 0.0f };
		float m_ContentScale = 1.0f;

		std::vector<Vertex> m_Vertices;
		std::vector<uint32_t> m_Indices;

		nvrhi::BindingLayoutHandle m_AtlasLayout;
		// The pipeline has two layouts, so every draw binds set 1 -- including a
		// solid run, whose quads never sample. Those bind this one-channel white
		// pixel instead of an atlas, which is why the run loop needs no special
		// case for "no texture".
		nvrhi::TextureHandle m_Placeholder;
		nvrhi::BindingSetHandle m_PlaceholderSet;

		// Which texture every quad in the frame samples, in submission order.
		std::vector<nvrhi::ITexture*> m_QuadTextures;

		nvrhi::InputLayoutHandle m_VertexLayout;
		nvrhi::BindingLayoutHandle m_ConstantLayout;
		nvrhi::BindingSetHandle m_ConstantSet;
		nvrhi::GraphicsPipelineHandle m_Pipeline;
		// Section 6.4.7's volatile constant buffer: one per frame in flight is what
		// a scene pass needs; the overlay writes it once per frame and draws in the
		// same frame, so one is enough.
		nvrhi::BufferHandle m_Constants;
		nvrhi::BufferHandle m_VertexBuffer;
		nvrhi::BufferHandle m_IndexBuffer;
		nvrhi::SamplerHandle m_Sampler;

		// Pass 13's framebuffer: Output alone, no depth. Rebuilt when the output
		// changes size, which is what SetOutputSize does after a resize.
		nvrhi::FramebufferHandle m_OutputFramebuffer;
		uint32_t m_FramebufferWidth = 0;
		uint32_t m_FramebufferHeight = 0;
		nvrhi::ITexture* m_FramebufferOutput = nullptr;

		// The counters the three "this could not be drawn" paths report. Each
		// warns once and then counts, so a per-frame UI does not fill the log.
		uint64_t m_DroppedQuads = 0;
		uint64_t m_DroppedImages = 0;
		uint64_t m_DroppedText = 0;
		uint64_t m_LastOverflowWarnNs = 0;
	};
} // namespace Basalt
