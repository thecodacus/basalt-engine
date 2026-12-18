// The viewport's world-space icons, docs/design/06-Renderer.md section 6.12.4.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace Basalt
{
	class Entity;
	class FrameResources;
	class Scene;
	class VirtualFileSystem;
} // namespace Basalt

namespace Basalt::Editor
{
	// Which of the five icon textures an entity is drawn with.
	enum class IconKind : uint8_t
	{
		DirectionalLight,
		PointLight,
		SpotLight,
		Camera,
		AudioSource,
		Count
	};

	/// One 32x32 logical-pixel camera-facing quad per entity that has a light, a camera
	/// or an audio source, drawn twice over (section 6.12.4).
	///
	/// A light has no geometry, so it is invisible and, until this draws it,
	/// unselectable: the icon is what the light *is* in the viewport, and the pass the
	/// icon is drawn in decides whether the cursor can reach it. One instance is
	/// registered at `PassHookPoint::AfterPrepass` with `Target::EntityId`, which is
	/// what makes the icon pickable, and a second at `PassHookPoint::AfterTonemap` with
	/// `Target::Frame`, which is where it is seen.
	///
	/// The quads are built here and not in the vertex shader: their size grows with the
	/// distance so that they cover the same pixels however far away the entity is, and
	/// their axes are the camera's, which is what makes them face it.
	///
	/// Main thread only. The runtime registers no hooks.
	class IconPass final : public Basalt::RenderPassHook
	{
	public:
		/// Which target the instance draws into.
		enum class Target : uint8_t
		{
			/// The entity ID buffer, at the internal resolution: the icon writes its
			/// entity's pick id and the alpha test of section 6.12.1.
			EntityId,
			/// The frame's `Output`, over the post chain, tinted and depth-tested
			/// against the frame.
			Frame
		};

		/// `fileSystem` reads the icon textures out of the engine directory; the pass
		/// keeps a pointer to it and the caller outlives it.
		IconPass(Target target, Basalt::VirtualFileSystem& fileSystem);
		~IconPass() override;

		/// Section 6.6.10. Does nothing while `SetVisible(false)` holds, when the scene
		/// holds nothing to draw, or when no texture loaded.
		void Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context) override;

		// Section 6.6.10: the framebuffer of the visible instance binds `Output`, which
		// a resize replaces, so it goes with it.
		void OnResize(uint32_t internalWidth, uint32_t internalHeight, uint32_t outputWidth, uint32_t outputHeight) override;

		/// Section 6.6.10, and section 6.6.1's list of hook names: `Icons` where the
		/// icon is seen and `IconsId` where it is picked.
		[[nodiscard]] const char* GetName() const override;

		/// Section 10.3.9's "Show Icons", which the View menu drives. A hidden pass
		/// draws nothing rather than unregistering itself, so the frame keeps its hook
		/// list and its timing rows.
		void SetVisible(bool visible) { m_Visible = visible; }

		[[nodiscard]] bool IsVisible() const { return m_Visible; }

		/// Collects the icons of `scene` and hands `renderScene` the frame's pick-id
		/// table they need.
		///
		/// Call it after `Scene::BuildRenderScene` and before `SceneRenderer::Render`:
		/// the quads are sized from the camera, and the pick ids are appended to the
		/// table extraction fills, which is also what the picker reads back and the
		/// outline's mask is indexed by.
		///
		/// Extraction gives a pick id to an entity only when it draws something, and a
		/// light draws nothing -- so the ids of the icon entities are added here, and
		/// the same entity keeps the same id frame after frame because the scene's
		/// creation order does.
		void Update(Basalt::Scene& scene, Basalt::RenderScene& renderScene);

		/// The geometry of one frame. Public because the pass's buffers are typed with
		/// these two types and the code that fills them lives in the .cpp.
		struct IconVertex
		{
			glm::vec3 Position;
			float U, V;
			glm::vec4 Colour;
			float PickId;
		};

		/// One icon: what to draw, where, and for whom.
		struct Icon
		{
			IconKind Kind = IconKind::DirectionalLight;
			glm::vec3 Centre = glm::vec3{ 0.0f };
			glm::vec4 Tint = glm::vec4{ 1.0f };
			uint32_t PickId = 0;
		};

	private:
		// The quads of every icon, grouped by kind so that one draw call covers all the
		// icons of one texture. Returns false when there is nothing to draw.
		bool BuildQuads(const Basalt::RenderScene& renderScene, uint32_t outputHeight);

		// Uploads this frame's quads into the instance's own buffers, and grows them
		// when there are more icons than last frame.
		bool Upload(nvrhi::IDevice& device, nvrhi::ICommandList* commandList);

		[[nodiscard]] nvrhi::InputLayoutHandle GetInputLayout(nvrhi::IDevice& device);
		[[nodiscard]] nvrhi::BindingLayoutHandle GetLayout(nvrhi::IDevice& device);
		// Linear and clamped, and the pass's own: an icon is drawn at the size it was made
		// for but not exactly, and none of the view set's four samplers is one for this.
		[[nodiscard]] nvrhi::ISampler* GetSampler(nvrhi::IDevice& device);
		[[nodiscard]] nvrhi::TextureHandle GetIconTexture(nvrhi::IDevice& device, nvrhi::ICommandList* commandList, IconKind kind);
		[[nodiscard]] nvrhi::GraphicsPipelineHandle GetPipeline(nvrhi::IDevice& device, bool entityIdTarget);
		[[nodiscard]] nvrhi::IFramebuffer* GetFramebuffer(nvrhi::IDevice& device, const Basalt::FrameResources& resources);

		Target m_Target;
		Basalt::VirtualFileSystem* m_FileSystem;
		bool m_Visible = true;

		std::vector<Icon> m_Icons;
		// The frame's pick-id table looked up by entity, so an entity the extraction
		// already gave an id to keeps it. Kept across frames so the map is not rebuilt.
		std::unordered_map<UUID, uint32_t> m_PickIds;
		std::vector<IconVertex> m_Vertices;
		std::vector<uint32_t> m_Indices;
		// The first index of each kind's run of quads, indexed by IconKind: -1 where the
		// kind has no icons this frame. One draw call per kind reads its run from here.
		std::vector<int32_t> m_FirstIndex;
		bool m_GeometryValid = false;

		nvrhi::BufferHandle m_VertexBuffer;
		nvrhi::BufferHandle m_IndexBuffer;
		nvrhi::InputLayoutHandle m_InputLayout;
		nvrhi::BindingLayoutHandle m_Layout;
		nvrhi::SamplerHandle m_Sampler;
		nvrhi::FramebufferHandle m_Framebuffer;
		// The five textures, loaded on first use and kept for the life of the pass.
		std::array<nvrhi::TextureHandle, static_cast<size_t>(IconKind::Count)> m_Textures;
	};
} // namespace Basalt::Editor
