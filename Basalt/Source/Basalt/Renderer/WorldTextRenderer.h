#pragma once

// Section 6.13.5's world-space text: the same §6.13.2 layout as the overlay, at a
// size in metres, drawn in pass 7 with the transparent meshes.
//
// The quads are built here rather than in a shader. §6.13.2's layout needs the
// font's advance, bearing and kerning tables and the §6.13.2 step 6 alignment, all
// of which live on the CPU in `TextLayout`; a shader would need the whole atlas
// metrics as a buffer to repeat them, and the two would be free to disagree about
// what a missing glyph looks like. So the CPU places every glyph in the text's
// local plane and this only supplies the orientation the section asks for.

#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/RenderScene.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class PipelineCache;
	class ShaderLibrary;

	class WorldTextRenderer
	{
	public:
		// Section 6.13.5's vertex: a world-space corner, the atlas UV of one glyph,
		// and the text's linear colour. 36 bytes, four per quad.
		struct Vertex
		{
			glm::vec3 Position;
			glm::vec2 Uv;
			glm::vec4 Colour;
		};

		// Section 6.6's capacity rule: the frame's quads are bounded, the excess is
		// dropped and counted rather than growing the buffer without limit.
		static constexpr size_t MaxQuads = 8192;
		static constexpr uint32_t IndicesPerQuad = 6;

		WorldTextRenderer() = default;
		WorldTextRenderer(const WorldTextRenderer&) = delete;
		WorldTextRenderer& operator=(const WorldTextRenderer&) = delete;
		WorldTextRenderer(WorldTextRenderer&&) = delete;
		WorldTextRenderer& operator=(WorldTextRenderer&&) = delete;
		~WorldTextRenderer() = default;

		void Initialize(nvrhi::IDevice* device, ShaderLibrary* shaders, PipelineCache* pipelines);

		// Section 6.13.5's orientation: the camera basis billboards are built from,
		// the combined transform the quad corners are projected with, and the inverse
		// exposure that keeps the text at its nominal brightness.
		void SetCamera(
			const glm::vec3& position, const glm::vec3& right, const glm::vec3& up, const glm::mat4& viewProjection, float inverseExposure);

		// Builds the frame's quads from the extracted world texts and sorts them back
		// to front. Called with the RenderScene before Render; replaces the previous
		// frame's list.
		void Submit(const RenderScene& scene);

		[[nodiscard]] size_t GetQuadCount() const { return m_QuadCount; }
		[[nodiscard]] bool IsEmpty() const { return m_Vertices.empty(); }

		// Pass 7's world-text half: into SceneColor at the internal resolution,
		// depth-tested against the opaque geometry with GreaterOrEqual and no depth
		// write, blended, both faces.
		void Render(nvrhi::ICommandList* commandList, const FrameResources& resources, nvrhi::IFramebuffer* framebuffer);

	private:
		struct Block
		{
			// Distance from the camera to the block's origin, for the sort.
			float Distance = 0.0f;
			size_t FirstVertex = 0;
			size_t IndexOffset = 0;
			size_t QuadCount = 0;
			nvrhi::ITexture* Texture = nullptr;
		};

		// A stretch of the index buffer that samples one texture, in submission
		// order. Consecutive blocks that share a font share a draw.
		struct Run
		{
			size_t IndexOffset = 0;
			size_t IndexCount = 0;
			nvrhi::ITexture* Texture = nullptr;
		};

		void EnsureResources();

		nvrhi::IDevice* m_Device = nullptr;
		ShaderLibrary* m_Shaders = nullptr;
		PipelineCache* m_Pipelines = nullptr;

		nvrhi::InputLayoutHandle m_VertexLayout;
		nvrhi::BindingLayoutHandle m_ViewLayout;
		nvrhi::BindingLayoutHandle m_AtlasLayout;
		nvrhi::BindingSetHandle m_ViewSet;
		nvrhi::GraphicsPipelineHandle m_Pipeline;
		nvrhi::SamplerHandle m_Sampler;

		nvrhi::BufferHandle m_VertexBuffer;
		nvrhi::BufferHandle m_IndexBuffer;
		nvrhi::BufferHandle m_Constants;

		std::vector<Vertex> m_Vertices;
		std::vector<uint32_t> m_Indices;
		// Section 6.13.5 sorts the blocks, not the glyphs inside one.
		std::vector<Block> m_Blocks;
		std::vector<Run> m_Runs;
		size_t m_QuadCount = 0;

		glm::vec3 m_CameraPosition{ 0.0f, 0.0f, 0.0f };
		glm::vec3 m_CameraRight{ 1.0f, 0.0f, 0.0f };
		glm::vec3 m_CameraUp{ 0.0f, 1.0f, 0.0f };
		glm::mat4 m_ViewProjection{ 1.0f };
		float m_InverseExposure = 1.0f;
	};
} // namespace Basalt
