// ImGuiRendererNvrhi, docs/design/10-Editor.md section 10.1.5.
//
// Draws Dear ImGui's ImDrawData with NVRHI: the engine's own renderer backend,
// not imgui_impl_vulkan, because the engine has no Vulkan object of its own to
// hand out and ImGui's backend would then have to know about the swapchain, the
// frame protocol and Basalt's shader loading.
//
// It speaks ImGui's new texture protocol (ImGuiBackendFlags_RendererHasTextures
// and ImTextureData), so the font atlas is a texture ImGui owns and the backend
// only uploads it; engine textures go through GetTextureID and are aged out of
// the cache three frames after their last use.
//
// Main thread only, like every NVRHI command list in the engine (06 section
// 6.1.6).

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <imgui.h>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <map>
#include <vector>

namespace Basalt
{
	class ShaderLibrary;
} // namespace Basalt

namespace Basalt::Editor
{
	/// ImGui's draw data, drawn with NVRHI. Created once by ImGuiLayer in
	/// windowed mode and destroyed at shutdown.
	class ImGuiRendererNvrhi
	{
	public:
		ImGuiRendererNvrhi(const ImGuiRendererNvrhi&) = delete;
		ImGuiRendererNvrhi& operator=(const ImGuiRendererNvrhi&) = delete;
		ImGuiRendererNvrhi(ImGuiRendererNvrhi&&) = delete;
		ImGuiRendererNvrhi& operator=(ImGuiRendererNvrhi&&) = delete;

		// Both arguments are non-owning and must outlive the renderer. The shader
		// library reads its blobs through the virtual file system itself, so the
		// backend needs none of its own.
		ImGuiRendererNvrhi(nvrhi::IDevice* device, Basalt::ShaderLibrary& shaders);
		~ImGuiRendererNvrhi();

		/// Creates the shaders, the input and binding layouts, the sampler and
		/// the pipeline. Fails with DeviceError when a blob or an NVRHI object
		/// is missing (10 section 10.1.5).
		[[nodiscard]] Result<void> Initialize(nvrhi::IFramebuffer* target);

		/// Releases every ImGui-owned texture ImGui no longer references, then
		/// the cache and the backend flags. Safe to call twice.
		void Shutdown();

		/// Draws `drawData` into `target`, which is `width` by `height` pixels: an
		/// NVRHI framebuffer does not carry its own extent, so the caller says.
		/// A no-op when the display size is zero in either axis (a minimized
		/// window) or either extent is zero.
		void Render(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* target, ImDrawData* drawData, uint32_t width, uint32_t height);

		/// The ImTextureID of an engine texture shown with ImGui::Image.
		[[nodiscard]] ImTextureID GetTextureID(nvrhi::ITexture* texture);

		/// Declares the state a texture the backend did not create was left in, so
		/// that the frame's command list can bind it (10-Editor.md section 10.1.5).
		/// NVRHI refuses a texture whose prior state it does not know, and only the
		/// code that wrote it knows: a viewport's Output ends a frame as a render
		/// target because the editor never presents it, an asset texture is a shader
		/// resource. Declarations last for the frame that makes them.
		void DeclareTextureState(nvrhi::ITexture* texture, nvrhi::ResourceStates priorState);

		/// Ages the cache: entries unused for more than three frames and not
		/// owned by ImGui go. Called once per rendered frame.
		void EndFrame();

		[[nodiscard]] bool IsInitialized() const { return m_Device != nullptr; }

		// The size of the texture cache and whether it holds one ImTextureID.
		// Nothing in a frame reads these; they exist so the cache ageing and the
		// atlas tests of 10 section 10.1.5 can assert on what the cache holds.
		[[nodiscard]] uint32_t GetCachedTextureCount() const { return static_cast<uint32_t>(m_Cache.size()); }
		[[nodiscard]] bool HasCachedTexture(ImTextureID id) const { return m_Cache.find(id) != m_Cache.end(); }

	private:
		// One entry of the texture cache (10 section 10.1.5). The handle keeps
		// the texture alive while it is cached; a pinned entry belongs to ImGui
		// and is never aged.
		struct CacheEntry
		{
			nvrhi::TextureHandle Texture;
			nvrhi::BindingSetHandle Bindings;
			uint32_t LastUsedFrame = 0;
			bool Pinned = false;
			// True for a texture this backend created; an engine texture is
			// released by its owner, so Shutdown must not touch one.
			bool Owned = false;
		};

		// The pipeline is rebuilt when the target's framebuffer info differs from
		// the one it was built for (section 10.1.5).
		void EnsurePipeline(nvrhi::IFramebuffer* target);

		// Uploads or creates what ImGui's texture list asks for.
		void ProcessTextureRequests(nvrhi::ICommandList* commandList, const ImDrawData* drawData);

		// The cache entry of an ImTextureID, creating a pinned ImGui-owned one
		// when the ID is one of ImGui's. Null when the ID names nothing.
		CacheEntry* GetOrCreateEntry(ImTextureID id, bool pinned);

		// Grows this frame's buffers to the next power of two when a frame needs
		// more than they hold; they never shrink.
		void EnsureBuffers(size_t vertexCount, size_t indexCount);

		nvrhi::IDevice* m_Device = nullptr;
		Basalt::ShaderLibrary* m_Shaders = nullptr;

		nvrhi::ShaderHandle m_VertexShader;
		nvrhi::ShaderHandle m_PixelShader;
		nvrhi::InputLayoutHandle m_InputLayout;
		nvrhi::BindingLayoutHandle m_BindingLayout;
		nvrhi::SamplerHandle m_Sampler;

		// The pipeline and the framebuffer info it was built for; a null handle
		// means "rebuild".
		nvrhi::GraphicsPipelineDesc m_PipelineDescription;
		nvrhi::GraphicsPipelineHandle m_Pipeline;
		// The pipeline is rebuilt when the target's formats or sample count change
		// (IFramebuffer::getFramebufferInfo returns the extended info, which also
		// carries the extent; the pipeline does not depend on it).
		nvrhi::FramebufferInfoEx m_PipelineFramebufferInfo;
		bool m_HavePipelineFramebufferInfo = false;

		// Two frames in flight (06 section 6.2.1), vertex and index buffers
		// each, sized 65536 vertices and 131072 indices to start with.
		static constexpr uint32_t FramesInFlight = 2;
		static constexpr uint32_t InitialVertexCapacity = 65536;
		static constexpr uint32_t InitialIndexCapacity = 131072;
		struct FrameBuffers
		{
			nvrhi::BufferHandle Vertices;
			nvrhi::BufferHandle Indices;
			uint32_t VertexCapacity = 0;
			uint32_t IndexCapacity = 0;
		};
		FrameBuffers m_Buffers[FramesInFlight];

		std::map<ImTextureID, CacheEntry> m_Cache;
		// The prior states declared for this frame, applied to the command list before
		// the draw list samples anything.
		std::map<nvrhi::ITexture*, nvrhi::ResourceStates> m_DeclaredStates;
		uint32_t m_FrameIndex = 0;

		// The identity the reset-render-state callback is compared against
		// (section 10.1.5). ImGui compares function pointers, so it has to be a
		// function with an address of its own; the marker function below is that
		// address and is never called for anything else.
		static void ResetRenderStateMarker(const ImDrawList* drawList, const ImDrawCmd* command);
	};
} // namespace Basalt::Editor
