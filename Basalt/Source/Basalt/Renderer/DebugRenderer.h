// DebugRenderer, docs/design/06-Renderer.md section 6.6.8.
//
// One place every debug line goes: the Lua `Debug` module, the editor's collider
// and light wireframes and anything else that wants to draw a shape in the world.
// Primitives are collected as vertices and aged by `Update`; the SceneRenderer
// records pass 8 (depth-tested, into SceneColor) and pass 13 (overlay, into
// Output with no depth) from them.
//
// Main thread only, like the rest of section 6.1's renderer classes.

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <span>
#include <vector>

namespace nvrhi
{
	class ICommandList;
	class IDevice;
	class IBindingSet;
}

namespace Basalt
{
	class FrameResources;

	// Section 6.6.8's vertex: a world-space position and a linear colour. The
	// stride is 28 bytes and the input layout is built around it.
	struct DebugVertex
	{
		glm::vec3 Position;
		glm::vec4 Colour;
	};

	class DebugRenderer
	{
	public:
		DebugRenderer() = default;
		DebugRenderer(const DebugRenderer&) = delete;
		DebugRenderer& operator=(const DebugRenderer&) = delete;

		// Section 6.6.8's `IsEnabled`: false in a Dist runtime, where every `Draw*`
		// returns immediately. The SceneRenderer turns it off for those builds.
		void SetEnabled(bool enabled) { m_Enabled = enabled; }
		[[nodiscard]] bool IsEnabled() const { return m_Enabled; }

		// The device the frame's buffers and pipeline are made from. Set once by the
		// SceneRenderer that owns this renderer; null until then.
		void SetDevice(nvrhi::IDevice* device) { m_Device = device; }

		// Section 6.6.8's `Update`: ages the timed primitives, drops the expired
		// ones and rebuilds the frame's vertices, once per frame before the render.
		// A primitive drawn with a duration of zero lives for this frame only, so it
		// goes at the next Update.
		void Update(float unscaledDeltaTime);

		// Section 6.6.8's `Clear`: drops every primitive and empties the built vertex
		// lists, so a cleared renderer reports no geometry until the next frame draws.
		void Clear()
		{
			m_Primitives.clear();
			BuildFrameVertices();
		}

		// Section 6.6.8's seven operations. `duration` is unscaled seconds the
		// primitive stays up for, 0 meaning this frame only, and `overlay` draws it
		// in pass 13 over the finished image instead of depth-tested into the scene.

		void DrawLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& colour, float duration = 0.0F, bool overlay = false);
		void DrawRay(
			const glm::vec3& origin, const glm::vec3& direction, const glm::vec4& colour, float duration = 0.0F, bool overlay = false);
		void DrawBox(const glm::vec3& centre, const glm::vec3& halfExtents, const glm::quat& rotation, const glm::vec4& colour,
			float duration = 0.0F, bool overlay = false);
		void DrawSphere(const glm::vec3& centre, float radius, const glm::vec4& colour, float duration = 0.0F, bool overlay = false);
		void DrawCapsule(const glm::vec3& centre, const glm::quat& rotation, float radius, float halfHeight, const glm::vec4& colour,
			float duration = 0.0F, bool overlay = false);
		void DrawCone(const glm::vec3& apex, const glm::vec3& direction, float length, float halfAngleRadians, const glm::vec4& colour,
			float duration = 0.0F, bool overlay = false);
		void DrawFrustum(const glm::mat4& inverseViewProjection, const glm::vec4& colour, float duration = 0.0F, bool overlay = false);

		// How many vertices the frame holds, which is what a test asserts a shape
		// produced rather than what a screenshot shows.
		[[nodiscard]] size_t GetVertexCount() const { return m_DepthVertices.size() + m_OverlayVertices.size(); }

		// The frame's depth-tested vertices, in the order BuildFrameVertices laid
		// them out: a test asserts a gizmo's world-space geometry, not just a count.
		[[nodiscard]] std::span<const DebugVertex> GetVertices() const { return { m_DepthVertices.data(), m_DepthVertices.size() }; }

		// The frame's overlay-pass vertices (pass 13, no depth): the editor's collider
		// outlines live here, so a test asserting their coordinates reads this too.
		[[nodiscard]] std::span<const DebugVertex> GetOverlayVertices() const
		{
			return { m_OverlayVertices.data(), m_OverlayVertices.size() };
		}

		// Records one of the frame's two debug passes. `forOverlayPass` picks pass 13
		// (over Output, no depth) or pass 8 (into SceneColor, depth-tested). `viewSet`
		// is the frame's set-0 binding set, which carries ViewConstants and the
		// exposure buffer the shader reads. Called by the SceneRenderer at the two
		// points of section 6.6.1; does nothing when that pass collected no vertices
		// or the device is gone.
		void Render(nvrhi::ICommandList* commandList, const FrameResources& resources, nvrhi::IBindingSet* viewSet, bool forOverlayPass);

		// Section 6.6.8's capacity. A frame that collects more is truncated, with one
		// Warn a second rather than one per primitive.
		static constexpr size_t MaxVerticesPerFrame = 262144;

	private:
		struct Primitive
		{
			std::vector<DebugVertex> Vertices;
			// Unscaled seconds the primitive has been alive, and the seconds it lives for.
			// Zero duration is "this frame only": it is drawn once and dropped by the next
			// Update (see DebugRenderer::Update).
			float AgeSeconds = 0.0F;
			float DurationSeconds = 0.0F;
			bool Overlay = false;
		};

		// Splits the live primitives into the two vertex lists the two passes draw,
		// which is also where the capacity is applied.
		void BuildFrameVertices();

		// Section 6.6.8's shapes, as line segments appended to `out`.
		void AppendBox(std::vector<DebugVertex>& out, const glm::vec3& centre, const glm::vec3& halfExtents, const glm::quat& rotation,
			const glm::vec4& colour) const;
		void AppendSphere(std::vector<DebugVertex>& out, const glm::vec3& centre, float radius, const glm::vec4& colour) const;
		void AppendCapsule(std::vector<DebugVertex>& out, const glm::vec3& centre, const glm::quat& rotation, float radius,
			float halfHeight, const glm::vec4& colour) const;
		void AppendCone(std::vector<DebugVertex>& out, const glm::vec3& apex, const glm::vec3& direction, float length,
			float halfAngleRadians, const glm::vec4& colour) const;

		nvrhi::IDevice* m_Device = nullptr;
		// The frame's time in milliseconds, for throttling the capacity warning.
		uint64_t m_CapacityWarnAtMilliseconds = 0;

		bool m_Enabled = true;
		std::vector<Primitive> m_Primitives;
		std::vector<DebugVertex> m_DepthVertices;
		std::vector<DebugVertex> m_OverlayVertices;

		// The device-lifetime resources, built on the first Render and cached.
		bool m_ResourcesBuilt = false;
		nvrhi::InputLayoutHandle m_InputLayout;
		nvrhi::GraphicsPipelineHandle m_DepthPipeline;
		nvrhi::GraphicsPipelineHandle m_OverlayPipeline;
		// The two line buffers, one per pass, and the framebuffers they draw into.
		nvrhi::BufferHandle m_DepthBuffer;
		nvrhi::BufferHandle m_OverlayBuffer;
		nvrhi::FramebufferHandle m_SceneFramebuffer;
		nvrhi::FramebufferHandle m_OutputFramebuffer;
		// The sizes and attachment textures the cached framebuffers were built for, so a
		// resize -- or a frame resource the view layer recreated at the same size --
		// rebuilds them rather than drawing into a stale attachment whose state this
		// command list never tracked.
		uint32_t m_FramebufferWidth = 0;
		uint32_t m_FramebufferHeight = 0;
		uint32_t m_OutputFramebufferWidth = 0;
		uint32_t m_OutputFramebufferHeight = 0;
		nvrhi::ITexture* m_FramebufferSceneColor = nullptr;
		nvrhi::ITexture* m_FramebufferDepth = nullptr;
		nvrhi::ITexture* m_OutputFramebufferTexture = nullptr;

		// Builds the input layout, the two pipelines and nothing else, once.
		void EnsureResources();
		// The framebuffer over `colour` (and `depth`, null for the overlay pass),
		// rebuilt when the size changed.
		nvrhi::FramebufferHandle GetFramebuffer(bool forOverlayPass, const FrameResources& resources);
	};
} // namespace Basalt
