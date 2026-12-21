// DebugRenderer, docs/design/06-Renderer.md section 6.6.8. See the header.

#include "DebugRenderer.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/PipelineCache.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/ShaderInterop.h"
#include "Basalt/Renderer/ShaderLibrary.h"

#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/quaternion_transform.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt
{
	namespace
	{
		// Section 6.6.8's segment counts.
		constexpr int kSphereSegments = 32;
		constexpr int kCapsuleSegments = 32;
		constexpr int kConeSegments = 32;
		constexpr int kCapSegments = 16;

		// A line is two vertices of one primitive; the vertex buffer is drawn as a
		// list of them (section 6.6.8's LineList topology).
		void AppendSegment(std::vector<DebugVertex>& out, const glm::vec3& a, const glm::vec3& b, const glm::vec4& colour)
		{
			out.push_back(DebugVertex{ .Position = a, .Colour = colour });
			out.push_back(DebugVertex{ .Position = b, .Colour = colour });
		}

		// A closed polyline through `points`, which is how every circle in the shapes
		// below is emitted: the last point repeats the first, so the loop closes.
		void AppendLoop(std::vector<DebugVertex>& out, const std::vector<glm::vec3>& points, const glm::vec4& colour)
		{
			if (points.size() < 2)
			{
				return;
			}
			for (size_t i = 0; i < points.size(); ++i)
			{
				const size_t next = (i + 1) % points.size();
				AppendSegment(out, points[i], points[next], colour);
			}
		}

		// A circle of `segments` points in the plane spanned by the two orthonormal
		// basis vectors `u` and `v`, at `centre` with `radius`.
		std::vector<glm::vec3> Circle(const glm::vec3& centre, const glm::vec3& u, const glm::vec3& v, float radius, int segments)
		{
			std::vector<glm::vec3> points;
			points.reserve(static_cast<size_t>(segments));
			for (int i = 0; i < segments; ++i)
			{
				const float angle = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(segments);
				points.push_back(centre + radius * (std::cos(angle) * u + std::sin(angle) * v));
			}
			return points;
		}
	} // namespace

	void DebugRenderer::Update(float unscaledDeltaTime)
	{
		// Drop what has lived out its duration, build this frame's vertices from the rest,
		// then age the survivors for the next frame. A zero-duration primitive ("this frame
		// only") is at age 0 == duration 0 here, so it is drawn this frame and, once aged,
		// is older than its duration and dropped by the next Update -- exactly one frame.
		// Aging after the build, and testing `>` rather than `>=`, is what makes a primitive
		// drawn this frame appear in it however short its life, and an Update(0) a no-op.
		m_Primitives.erase(std::remove_if(m_Primitives.begin(), m_Primitives.end(),
							   [](const Primitive& primitive) { return primitive.AgeSeconds > primitive.DurationSeconds; }),
			m_Primitives.end());

		BuildFrameVertices();

		for (Primitive& primitive : m_Primitives)
		{
			primitive.AgeSeconds += unscaledDeltaTime;
		}
	}

	void DebugRenderer::DrawLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& colour, float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		std::vector<DebugVertex> vertices;
		AppendSegment(vertices, a, b, colour);
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::DrawRay(const glm::vec3& origin, const glm::vec3& direction, const glm::vec4& colour, float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		std::vector<DebugVertex> vertices;
		AppendSegment(vertices, origin, origin + direction, colour);
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::AppendBox(std::vector<DebugVertex>& out, const glm::vec3& centre, const glm::vec3& halfExtents,
		const glm::quat& rotation, const glm::vec4& colour) const
	{
		// The eight corners in local space, then rotated into the world.
		glm::vec3 corners[8];
		const glm::mat3 rotationMatrix(glm::mat3_cast(rotation));
		for (int i = 0; i < 8; ++i)
		{
			const float sx = (i & 1) == 0 ? -halfExtents.x : halfExtents.x;
			const float sy = (i & 2) == 0 ? -halfExtents.y : halfExtents.y;
			const float sz = (i & 4) == 0 ? -halfExtents.z : halfExtents.z;
			corners[i] = centre + rotationMatrix * glm::vec3(sx, sy, sz);
		}
		// The twelve edges of the box: the bit index that differs is the axis the edge
		// runs along, so pairs (0,1) (2,3) (4,5) (6,7) run along X, and so on.
		static constexpr int Edges[12][2] = {
			{ 0, 1 },
            { 2, 3 },
            { 4, 5 },
            { 6, 7 }, // along local X
			{ 0, 2 },
            { 1, 3 },
            { 4, 6 },
            { 5, 7 }, // along local Y
			{ 0, 4 },
            { 1, 5 },
            { 2, 6 },
            { 3, 7 }, // along local Z
		};
		for (const auto& [from, to] : Edges)
		{
			AppendSegment(out, corners[from], corners[to], colour);
		}
	}

	void DebugRenderer::AppendSphere(std::vector<DebugVertex>& out, const glm::vec3& centre, float radius, const glm::vec4& colour) const
	{
		const glm::vec3 xAxis{ 1.0F, 0.0F, 0.0F };
		const glm::vec3 yAxis{ 0.0F, 1.0F, 0.0F };
		const glm::vec3 zAxis{ 0.0F, 0.0F, 1.0F };
		// Section 6.6.8's three great circles: XY, YZ and XZ.
		AppendLoop(out, Circle(centre, xAxis, yAxis, radius, kSphereSegments), colour);
		AppendLoop(out, Circle(centre, yAxis, zAxis, radius, kSphereSegments), colour);
		AppendLoop(out, Circle(centre, xAxis, zAxis, radius, kSphereSegments), colour);
	}

	void DebugRenderer::AppendCapsule(std::vector<DebugVertex>& out, const glm::vec3& centre, const glm::quat& rotation, float radius,
		float halfHeight, const glm::vec4& colour) const
	{
		// Section 6.6.8: the axis is the capsule's rotated local Y.
		const glm::vec3 axis = glm::mat3_cast(rotation) * glm::vec3(0.0F, 1.0F, 0.0F);
		// Two orthonormal vectors perpendicular to the axis, for the two end circles
		// and the two axial half-circle planes.
		glm::vec3 u = std::abs(axis.y) < 0.9F ? glm::normalize(glm::cross(axis, glm::vec3{ 1.0F, 0.0F, 0.0F }))
											  : glm::normalize(glm::cross(axis, glm::vec3{ 0.0F, 0.0F, 1.0F }));
		const glm::vec3 v = glm::normalize(glm::cross(axis, u));

		const glm::vec3 top = centre + axis * halfHeight;
		const glm::vec3 bottom = centre - axis * halfHeight;

		// The two end circles, in the plane perpendicular to the axis.
		AppendLoop(out, Circle(top, u, v, radius, kCapsuleSegments), colour);
		AppendLoop(out, Circle(bottom, u, v, radius, kCapsuleSegments), colour);

		// Four side lines at 90 degrees around the axis.
		const glm::vec3 sideDirections[4] = { u, v, -u, -v };
		for (const glm::vec3& side : sideDirections)
		{
			AppendSegment(out, top + side * radius, bottom + side * radius, colour);
		}

		// Two 16-segment half-circle caps at each end, one per axial plane (the
		// u-axis plane and the v-axis plane). Each cap sweeps from a point on the
		// cylinder side, over the rounded end, to the opposite side, so the wireframe
		// closes onto the end circles above.
		for (int plane = 0; plane < 2; ++plane)
		{
			const glm::vec3 radial = plane == 0 ? u : v;
			// The top cap: centre `top`, bulging along +axis, from `top + radius*radial`
			// over `top + radius*axis` to `top - radius*radial`.
			std::vector<glm::vec3> topCap;
			topCap.reserve(static_cast<size_t>(kCapSegments) + 1);
			for (int i = 0; i <= kCapSegments; ++i)
			{
				const float angle = glm::pi<float>() * static_cast<float>(i) / static_cast<float>(kCapSegments);
				topCap.push_back(top + radius * (std::cos(angle) * radial + std::sin(angle) * axis));
			}
			for (size_t i = 0; i + 1 < topCap.size(); ++i)
			{
				AppendSegment(out, topCap[i], topCap[i + 1], colour);
			}
			// The bottom cap: centre `bottom`, bulging along -axis.
			std::vector<glm::vec3> bottomCap;
			bottomCap.reserve(static_cast<size_t>(kCapSegments) + 1);
			for (int i = 0; i <= kCapSegments; ++i)
			{
				const float angle = glm::pi<float>() * static_cast<float>(i) / static_cast<float>(kCapSegments);
				bottomCap.push_back(bottom + radius * (std::cos(angle) * radial - std::sin(angle) * axis));
			}
			for (size_t i = 0; i + 1 < bottomCap.size(); ++i)
			{
				AppendSegment(out, bottomCap[i], bottomCap[i + 1], colour);
			}
		}
	}

	void DebugRenderer::AppendCone(std::vector<DebugVertex>& out, const glm::vec3& apex, const glm::vec3& direction, float length,
		float halfAngleRadians, const glm::vec4& colour) const
	{
		const float dirLength = glm::length(direction);
		const glm::vec3 axis = dirLength > 0.0F ? direction / dirLength : glm::vec3{ 0.0F, -1.0F, 0.0F };
		const float radius = length * std::tan(halfAngleRadians);
		const glm::vec3 baseCentre = apex + axis * length;

		// Two orthonormal vectors perpendicular to the axis for the base circle.
		glm::vec3 u = std::abs(axis.y) < 0.9F ? glm::normalize(glm::cross(axis, glm::vec3{ 1.0F, 0.0F, 0.0F }))
											  : glm::normalize(glm::cross(axis, glm::vec3{ 0.0F, 0.0F, 1.0F }));
		const glm::vec3 v = glm::normalize(glm::cross(axis, u));

		AppendLoop(out, Circle(baseCentre, u, v, radius, kConeSegments), colour);

		// Four apex lines at 90 degrees around the axis.
		const glm::vec3 sideDirections[4] = { u, v, -u, -v };
		for (const glm::vec3& side : sideDirections)
		{
			AppendSegment(out, apex, baseCentre + side * radius, colour);
		}
	}

	void DebugRenderer::DrawBox(const glm::vec3& centre, const glm::vec3& halfExtents, const glm::quat& rotation, const glm::vec4& colour,
		float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		std::vector<DebugVertex> vertices;
		AppendBox(vertices, centre, halfExtents, rotation, colour);
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::DrawSphere(const glm::vec3& centre, float radius, const glm::vec4& colour, float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		std::vector<DebugVertex> vertices;
		AppendSphere(vertices, centre, radius, colour);
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::DrawCapsule(const glm::vec3& centre, const glm::quat& rotation, float radius, float halfHeight,
		const glm::vec4& colour, float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		std::vector<DebugVertex> vertices;
		AppendCapsule(vertices, centre, rotation, radius, halfHeight, colour);
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::DrawCone(const glm::vec3& apex, const glm::vec3& direction, float length, float halfAngleRadians,
		const glm::vec4& colour, float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		std::vector<DebugVertex> vertices;
		AppendCone(vertices, apex, direction, length, halfAngleRadians, colour);
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::DrawFrustum(const glm::mat4& inverseViewProjection, const glm::vec4& colour, float duration, bool overlay)
	{
		if (!m_Enabled)
		{
			return;
		}
		// Section 6.6.8: the eight NDC corners of the frustum are transformed back
		// into world space by the inverse view-projection, and the twelve frustum
		// edges drawn. The near and far corners are transformed with w and divided
		// through to recover the world position.
		auto unproject = [&inverseViewProjection](float x, float y, float z)
		{
			glm::vec4 clip{ x, y, z, 1.0F };
			glm::vec4 world = inverseViewProjection * clip;
			if (std::abs(world.w) > 0.0F)
			{
				world /= world.w;
			}
			return glm::vec3{ world.x, world.y, world.z };
		};

		// NDC corners, z in [-1, 1] (Vulkan depth is [0,1], so pass 0 is near, 1 is far).
		glm::vec3 nearCorners[4];
		glm::vec3 farCorners[4];
		const float xs[4] = { -1.0F, 1.0F, 1.0F, -1.0F };
		const float ys[4] = { -1.0F, -1.0F, 1.0F, 1.0F };
		for (int i = 0; i < 4; ++i)
		{
			nearCorners[i] = unproject(xs[i], ys[i], -1.0F);
			farCorners[i] = unproject(xs[i], ys[i], 1.0F);
		}

		std::vector<DebugVertex> vertices;
		// The near and far rectangles.
		for (int i = 0; i < 4; ++i)
		{
			const int next = (i + 1) % 4;
			AppendSegment(vertices, nearCorners[i], nearCorners[next], colour);
			AppendSegment(vertices, farCorners[i], farCorners[next], colour);
			// The four edges joining near to far.
			AppendSegment(vertices, nearCorners[i], farCorners[i], colour);
		}
		m_Primitives.push_back(Primitive{ .Vertices = std::move(vertices), .DurationSeconds = duration, .Overlay = overlay });
	}

	void DebugRenderer::BuildFrameVertices()
	{
		m_DepthVertices.clear();
		m_OverlayVertices.clear();
		size_t total = 0;
		for (const Primitive& primitive : m_Primitives)
		{
			std::vector<DebugVertex>& target = primitive.Overlay ? m_OverlayVertices : m_DepthVertices;
			const size_t room = total >= MaxVerticesPerFrame ? 0 : std::min(primitive.Vertices.size(), MaxVerticesPerFrame - total);
			if (room < primitive.Vertices.size())
			{
				const uint64_t now = static_cast<uint64_t>(
					std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
				if (now >= m_CapacityWarnAtMilliseconds)
				{
					BS_CORE_WARN_TAG("Renderer", "debug geometry hit its {}-vertex budget; the rest of this frame is not drawn",
						static_cast<unsigned long long>(MaxVerticesPerFrame));
					m_CapacityWarnAtMilliseconds = now + 1000ULL;
				}
			}
			if (room == 0)
			{
				continue;
			}
			target.insert(target.end(), primitive.Vertices.begin(), primitive.Vertices.begin() + static_cast<ptrdiff_t>(room));
			total += room;
		}
	}

	void DebugRenderer::EnsureResources()
	{
		if (m_ResourcesBuilt || m_Device == nullptr)
		{
			return;
		}
		m_ResourcesBuilt = true;

		PipelineCache* pipelines = Renderer::GetPipelineCache();
		ShaderLibrary* shaders = Renderer::GetShaderLibrary();
		if (pipelines == nullptr || shaders == nullptr)
		{
			return;
		}

		// The input layout: POSITION (world space) then COLOR0 (linear RGBA), the order
		// the shader declares them and the stride of section 6.6.8's vertex.
		nvrhi::VertexAttributeDesc attributes[2];
		attributes[0].name = "POSITION";
		attributes[0].format = nvrhi::Format::RGB32_FLOAT;
		attributes[0].offset = 0;
		attributes[0].elementStride = sizeof(DebugVertex);
		attributes[1].name = "COLOR0";
		attributes[1].format = nvrhi::Format::RGBA32_FLOAT;
		attributes[1].offset = offsetof(DebugVertex, Colour);
		attributes[1].elementStride = sizeof(DebugVertex);
		m_InputLayout = m_Device->createInputLayout(attributes, 2);
		if (!m_InputLayout)
		{
			BS_CORE_ERROR_TAG("Renderer", "the debug line input layout could not be created");
			return;
		}

		// The file name carries no extension: ShaderLibrary::Get looks up
		// engine://Shaders/DebugLines_DebugLinesVS.spirv, which the BasaltShaders target
		// builds from Basalt/Shaders/DebugLines.hlsl.
		constexpr std::string_view file = "DebugLines";
		const std::vector<ShaderDefine> depthDefines{
			{ .Name = "OVERLAY", .Value = 0 }
		};
		const std::vector<ShaderDefine> overlayDefines{
			{ .Name = "OVERLAY", .Value = 1 }
		};
		nvrhi::ShaderHandle vertexShader = shaders->Get(file, "DebugLinesVS", nvrhi::ShaderType::Vertex);
		nvrhi::ShaderHandle depthPixel = shaders->Get(file, "DebugLinesPS", nvrhi::ShaderType::Pixel, depthDefines);
		nvrhi::ShaderHandle overlayPixel = shaders->Get(file, "DebugLinesPS", nvrhi::ShaderType::Pixel, overlayDefines);
		if (vertexShader == nullptr || depthPixel == nullptr || overlayPixel == nullptr)
		{
			// Section 6.16: a missing blob skips the pass rather than failing the frame.
			return;
		}

		// Both passes blend the line over what is there with alpha, and neither writes
		// depth. Pass 8 tests depth (reversed-Z, so GreaterOrEqual is "in front"), the
		// overlay does not.
		nvrhi::RenderState depthState;
		depthState.depthStencilState.setDepthTestEnable(true);
		depthState.depthStencilState.setDepthWriteEnable(false);
		depthState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
		depthState.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		depthState.blendState.setRenderTarget(0,
			nvrhi::BlendState::RenderTarget()
				.enableBlend()
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));

		nvrhi::RenderState overlayState;
		overlayState.depthStencilState.setDepthTestEnable(false);
		overlayState.depthStencilState.setDepthWriteEnable(false);
		overlayState.rasterState.setCullMode(nvrhi::RasterCullMode::None);
		overlayState.blendState.setRenderTarget(0,
			nvrhi::BlendState::RenderTarget()
				.enableBlend()
				.setSrcBlend(nvrhi::BlendFactor::SrcAlpha)
				.setDestBlend(nvrhi::BlendFactor::OneMinusSrcAlpha)
				.setSrcBlendAlpha(nvrhi::BlendFactor::One)
				.setDestBlendAlpha(nvrhi::BlendFactor::OneMinusSrcAlpha));

		// The debug geometry reads the view set alone, so set 1 is null.
		{
			nvrhi::FramebufferInfo framebufferInfo;
			framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA16_FLOAT);
			framebufferInfo.depthFormat = nvrhi::Format::D32;
			GraphicsPipelineKey key;
			key.VertexShader = vertexShader;
			key.PixelShader = depthPixel;
			key.InputLayout = m_InputLayout;
			key.Topology = nvrhi::PrimitiveType::LineList;
			key.State = depthState;
			key.BindingLayouts = { Renderer::GetViewSetLayout(), nullptr };
			key.FramebufferInfo = framebufferInfo;
			m_DepthPipeline = pipelines->GetGraphics(key);
		}
		{
			nvrhi::FramebufferInfo framebufferInfo;
			framebufferInfo.colorFormats.push_back(nvrhi::Format::RGBA8_UNORM);
			GraphicsPipelineKey key;
			key.VertexShader = vertexShader;
			key.PixelShader = overlayPixel;
			key.InputLayout = m_InputLayout;
			key.Topology = nvrhi::PrimitiveType::LineList;
			key.State = overlayState;
			key.BindingLayouts = { Renderer::GetViewSetLayout(), nullptr };
			key.FramebufferInfo = framebufferInfo;
			m_OverlayPipeline = pipelines->GetGraphics(key);
		}
	}

	nvrhi::FramebufferHandle DebugRenderer::GetFramebuffer(bool forOverlayPass, const FrameResources& resources)
	{
		if (forOverlayPass)
		{
			const uint32_t width = resources.GetOutputWidth();
			const uint32_t height = resources.GetOutputHeight();
			if (m_OutputFramebuffer && m_OutputFramebufferWidth == width && m_OutputFramebufferHeight == height &&
				m_OutputFramebufferTexture == resources.GetOutput())
			{
				return m_OutputFramebuffer;
			}
			nvrhi::FramebufferDesc description;
			description.addColorAttachment(resources.GetOutput());
			m_OutputFramebuffer = m_Device->createFramebuffer(description);
			m_OutputFramebufferWidth = width;
			m_OutputFramebufferHeight = height;
			m_OutputFramebufferTexture = resources.GetOutput();
			return m_OutputFramebuffer;
		}
		const uint32_t width = resources.GetInternalWidth();
		const uint32_t height = resources.GetInternalHeight();
		if (m_SceneFramebuffer && m_FramebufferWidth == width && m_FramebufferHeight == height &&
			m_FramebufferSceneColor == resources.GetSceneColor() && m_FramebufferDepth == resources.GetDepth())
		{
			return m_SceneFramebuffer;
		}
		nvrhi::FramebufferDesc description;
		description.addColorAttachment(resources.GetSceneColor());
		description.setDepthAttachment(resources.GetDepth());
		m_SceneFramebuffer = m_Device->createFramebuffer(description);
		m_FramebufferWidth = width;
		m_FramebufferHeight = height;
		m_FramebufferSceneColor = resources.GetSceneColor();
		m_FramebufferDepth = resources.GetDepth();
		return m_SceneFramebuffer;
	}

	void DebugRenderer::Render(
		nvrhi::ICommandList* commandList, const FrameResources& resources, nvrhi::IBindingSet* viewSet, const bool forOverlayPass)
	{
		if (m_Device == nullptr || commandList == nullptr || !m_Enabled)
		{
			return;
		}
		EnsureResources();

		const std::vector<DebugVertex>& vertices = forOverlayPass ? m_OverlayVertices : m_DepthVertices;
		const nvrhi::GraphicsPipelineHandle pipeline = forOverlayPass ? m_OverlayPipeline : m_DepthPipeline;
		if (vertices.empty() || pipeline == nullptr)
		{
			return;
		}

		// The line buffer, written through the frame's list. Grown to fit, then uploaded.
		const size_t bytes = vertices.size() * sizeof(DebugVertex);
		nvrhi::BufferHandle& cached = forOverlayPass ? m_OverlayBuffer : m_DepthBuffer;
		if (!cached || cached->getDesc().byteSize < bytes)
		{
			nvrhi::BufferDesc description;
			description.byteSize = bytes;
			description.isVertexBuffer = true;
			description.initialState = nvrhi::ResourceStates::Common;
			description.debugName = forOverlayPass ? "DebugOverlayVertices" : "DebugVertices";
			cached = m_Device->createBuffer(description);
		}
		if (!cached)
		{
			return;
		}
		commandList->beginTrackingBufferState(cached.Get(), nvrhi::ResourceStates::Common);
		commandList->writeBuffer(cached.Get(), vertices.data(), bytes);

		nvrhi::IFramebuffer* framebuffer = GetFramebuffer(forOverlayPass, resources);
		if (framebuffer == nullptr)
		{
			return;
		}

		const float width = static_cast<float>(forOverlayPass ? resources.GetOutputWidth() : resources.GetInternalWidth());
		const float height = static_cast<float>(forOverlayPass ? resources.GetOutputHeight() : resources.GetInternalHeight());
		nvrhi::ViewportState viewport;
		viewport.addViewportAndScissorRect(nvrhi::Viewport(width, height));

		commandList->beginMarker(forOverlayPass ? "Overlay" : "DebugGeometry");

		nvrhi::GraphicsState state;
		state.setPipeline(pipeline);
		state.setFramebuffer(framebuffer);
		state.setViewport(viewport);
		if (viewSet != nullptr)
		{
			state.addBindingSet(viewSet);
		}
		nvrhi::VertexBufferBinding verticesBinding;
		verticesBinding.setBuffer(cached.Get());
		verticesBinding.setSlot(0);
		verticesBinding.setOffset(0);
		state.addVertexBuffer(verticesBinding);
		commandList->setGraphicsState(state);

		// The view layout declares section 6.3.6's 8-byte push-constant range, so the
		// validation layer wants it set after every setGraphicsState even though no debug
		// shader reads it.
		const DrawConstants pushConstants{};
		commandList->setPushConstants(&pushConstants, sizeof(pushConstants));

		commandList->draw(nvrhi::DrawArguments().setVertexCount(static_cast<uint32_t>(vertices.size())));
		commandList->endMarker();
	}
} // namespace Basalt
