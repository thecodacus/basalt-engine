// ThumbnailRenderer, docs/design/10-Editor.md section 10.3.5: the offscreen
// renderer behind the thumbnails of the assets that have no source image.
//
// A texture's thumbnail is a downscaled copy of its file. A mesh, a material, a
// prefab or an environment map has nothing to downscale, so section 10.3.5 asks
// for a render of the asset itself: an isolated scene holding the asset, framed
// by a camera at 30 degrees of yaw and -20 of pitch and lit by the default sky.
// What comes back is an ordinary thumbnail -- the cache of the same section
// writes the PNG and holds the texture -- and it is what lets the content browser
// show a model before any scene that uses it is ever opened.
//
// A model file is stored as a prefab (section 4.4.4), so the model, the model
// prefab and the prefab types are one case here.

#pragma once

#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Core/Base.h"

#include <glm/vec3.hpp>
#include <nvrhi/nvrhi.h>

#include <memory>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class Scene;
	class SceneRenderer;
} // namespace Basalt

namespace Basalt::Editor
{
	class EditorAssetManager;

	// Renders one asset into RGBA8 pixels. The renderer owns a SceneRenderer of its
	// own, sized to the first request: a thumbnail is 256 px and never presents, so
	// it shares nothing with the viewport's renderer.
	class ThumbnailRenderer
	{
	public:
		// `device` may be null under --null-gpu (01-Architecture.md section 1.7), in
		// which case every Begin yields false and nothing is created.
		explicit ThumbnailRenderer(GraphicsDevice* device);
		~ThumbnailRenderer();

		ThumbnailRenderer(const ThumbnailRenderer&) = delete;
		ThumbnailRenderer& operator=(const ThumbnailRenderer&) = delete;

		// True for the asset types section 10.3.5 renders rather than downscales.
		[[nodiscard]] static bool CanRender(AssetType type);

		// Section 10.3.5's budget: at most two thumbnails a frame, and a render is
		// issued on one frame and read back this many frames later, which is the
		// schedule section 6.12.2 step 3 gives the picker and for the same reason --
		// a readback that blocks the frame it runs in stalls the GPU for work that was
		// going to be done anyway.
		static constexpr uint32_t FramesUntilReadable = 2;

		// Issues the render of `metadata` and the copy of its output into a staging
		// texture, and says whether anything was issued. Records and submits; **never
		// waits**, which is what makes this safe to call from a panel mid-frame
		// (06-Renderer.md section 6.2.7's "layers record and execute their command
		// lists").
		//
		// False when there is no device (--null-gpu, 01-Architecture.md section 1.7),
		// when `size` is below the renderer's 64 px floor, or when the asset has
		// nothing to draw: an empty prefab, a handle that resolves to nothing, or a type
		// CanRender does not list.
		[[nodiscard]] bool Begin(EditorAssetManager& assets, const AssetMetadata& metadata, uint32_t size);

		// Call every frame after Begin. Until FramesUntilReadable frames have passed it
		// does nothing and returns false; after that it waits for the copy -- by then the
		// GPU has finished it, so the wait costs nothing -- and writes `size` by `size`
		// RGBA8 bytes, rows top to bottom, into `pixels`. That order is the one a PNG and
		// an ImGui image are both drawn in.
		//
		// Ends the pending render either way: false means "this asset has no thumbnail",
		// which section 10.3.5 serves with the icon of the asset's type.
		[[nodiscard]] bool End(uint32_t size, std::vector<uint8_t>& pixels);

		// True between a Begin that issued and the End that collected it.
		[[nodiscard]] bool IsPending() const { return m_Pending; }

	private:
		// The scene to render: the asset's geometry with the camera, the sky and the
		// post-process already on it. False when the asset holds nothing to draw.
		[[nodiscard]] bool BuildScene(EditorAssetManager& assets, const AssetMetadata& metadata, Scene& scene);

		// Bounds of everything in `scene` that draws, in world space: the centre of the
		// box that holds all of it and the radius of the sphere around that centre.
		// False when nothing in the scene draws, which is an environment map.
		[[nodiscard]] bool GatherBounds(EditorAssetManager& assets, Scene& scene, glm::vec3& centre, float& radius);

		// The SceneRenderer of the requested size, created on the first call and
		// re-created when the size changes.
		bool EnsureRenderer(EditorAssetManager& assets, uint32_t size);

		// A staging texture of `size`, created once and re-created when the size changes.
		[[nodiscard]] nvrhi::IStagingTexture* GetStaging(uint32_t size);

		GraphicsDevice* m_Device = nullptr;
		std::unique_ptr<SceneRenderer> m_Renderer;
		uint32_t m_RendererSize = 0;

		// The copy in flight: its texture, its size, and how many frames have run since
		// the render was issued.
		nvrhi::StagingTextureHandle m_Staging;
		uint32_t m_StagingSize = 0;
		bool m_Pending = false;
		uint32_t m_FramesWaiting = 0;
	};
} // namespace Basalt::Editor
