// GpuTestContext, docs/design/13-Testing.md section 13.2.2.
//
// A TestEnvironment that owns a headless graphics device, renders capture
// routines into an offscreen target and compares the results with the golden
// images of Tests/Goldens (13 sections 13.5.1 and 13.5.3). There are two
// capture paths: CaptureScene steps a SceneRenderer through real frames and
// reads back its SceneColor, and RenderAndCapture records a routine into a
// target the context owns, for the tests that drive nvrhi directly.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Common/ImageCompare.h"
#include "Common/TestEnvironment.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>

namespace Basalt
{
	class GraphicsDevice;
	class SceneRenderer;
	class Window;
}

namespace Basalt::Testing
{
	// Reads a file as an RGBA8 image, rows top to bottom, with stb_image;
	// the channel count is forced to four whatever the file stores (13
	// section 13.5.1). Fails the test when the file cannot be read.
	Image ReadImageFile(const std::filesystem::path& path);

	// Writes `image` as an RGBA8 PNG with stb_image_write (13 section 13.5.1).
	// Fails the test when the write fails.
	void WriteImageFile(const std::filesystem::path& path, const Image& image);

	// What RenderAndCapture renders into: an RGBA8 colour target, a D32
	// depth attachment and the framebuffer that binds both. The pointers are
	// non-owning; RenderAndCapture owns the textures and the framebuffer and
	// keeps them alive for every routine call.
	struct CaptureTarget
	{
		nvrhi::ITexture* Color = nullptr;
		nvrhi::ITexture* Depth = nullptr;
		nvrhi::IFramebuffer* Framebuffer = nullptr;
		uint32_t Width = 0;
		uint32_t Height = 0;
	};

	// One frame of a capture: record the clears, draws and copies of the
	// frame into `commandList`. After the last frame GpuTestContext copies
	// target.Color into the readback staging texture.
	using CaptureRoutine = std::function<void(nvrhi::ICommandList& commandList, const CaptureTarget& target)>;

	// One frame of a SceneRenderer capture: build and return the RenderScene of
	// frame `frameNumber`, stepping the caller's own scene first if it has one.
	// The context runs the whole frame protocol of 06-Renderer.md section 6.2.7
	// around it.
	using SceneRendererFrame = std::function<RenderScene(uint32_t frameNumber)>;

	class GpuTestContext : public TestEnvironment
	{
	public:
		GpuTestContext();
		~GpuTestContext();

		GpuTestContext(const GpuTestContext&) = delete;
		GpuTestContext& operator=(const GpuTestContext&) = delete;
		GpuTestContext(GpuTestContext&&) = delete;
		GpuTestContext& operator=(GpuTestContext&&) = delete;

		// The validation-enabled device, two frames in flight, chosen by
		// --gpu (13 section 13.2.2).
		nvrhi::IDevice* GetDevice() const;

		// The device itself, for the tests that exercise Basalt's own device API
		// (the upload context, the pipeline and sampler caches) rather than raw
		// nvrhi. Defined in the .cpp so this header keeps the device forward
		// declared.
		[[nodiscard]] Basalt::GraphicsDevice& GetGraphicsDevice() const;

		// Renders frames 1 to `frame` of `routine` at the given size and
		// returns the final presented image: RGBA8, rows top to bottom,
		// sRGB-encoded (13 section 13.2.2). All frames record into one
		// command list; the static M2 scenes render the same image every
		// frame, so the final frame is what the readback returns.
		Image RenderAndCapture(const CaptureRoutine& routine, uint32_t width = 640, uint32_t height = 360, int frame = 60);

		// Renders `frame` frames through `renderer` and returns what it drew into
		// SceneColor: an RGBA8 image of the size `renderer` was given, with the
		// linear colour encoded by the sRGB OETF (13 sections 13.2.2 and 13.5.1).
		//
		// The OETF lives here rather than in a pass because the output passes
		// (tonemap and sRGB encode) arrive later than the passes this captures;
		// when they land, the capture has to go through them instead.
		// NOTE (M5.7): route the capture through the temporary output pass.
		//
		// `renderer` must have been constructed with an output size of width by
		// height, and the scene of every frame must describe the same view, or the
		// image is whatever the last frame drew.
		Image CaptureScene(
			SceneRenderer& renderer, const SceneRendererFrame& sceneOfFrame, uint32_t width, uint32_t height, int frame = 60);

		// Renders `frame` frames through `renderer` and reads back `texture`
		// instead of SceneColor, as an RGBA8 image of the size given. It exists for
		// the passes whose output nothing presents: pass 4 writes
		// SceneRenderer::GetAmbientOcclusion(), which the forward pass samples and no
		// framebuffer owns, so the only way to assert on it is to read it.
		//
		// The texture is copied as it is, so an RGBA8 target comes back with no
		// encoding applied -- unlike CaptureScene, which encodes SceneColor's linear
		// half floats on the CPU.
		// `priorState` is the layout the frame's last pass leaves the texture in, which
		// is not a property of the texture: it is ShaderResource for a target some pass
		// samples afterwards -- the AO target the forward pass reads at t9 -- and
		// RenderTarget for one the frame ends by drawing into, such as Output when
		// nothing presents it. Declaring the wrong one emits a barrier whose old layout
		// is wrong, which the validation layers reject the whole frame for.
		Image CaptureRendererTexture(SceneRenderer& renderer, const SceneRendererFrame& sceneOfFrame, nvrhi::ITexture* texture,
			uint32_t width, uint32_t height, int frame = 60, nvrhi::ResourceStates priorState = nvrhi::ResourceStates::ShaderResource);

		// Renders `frame` frames of work that drives a SceneRenderer of its own, and
		// reads back what `textureOfFrame` returns. It exists for the code that owns
		// both its renderer and its camera -- an editor viewport (10-Editor.md section
		// 10.3.1) -- whose scene a per-frame routine cannot describe, because building
		// that scene is the work being tested.
		//
		// The texture is asked for *after* the last frame: the code under test creates
		// its target on its first frame, so there is nothing to name before them.
		//
		// `priorState` is the layout the last frame leaves the texture in, for the same
		// reason CaptureRendererTexture takes it.
		Image CaptureFrames(int frame, const std::function<void()>& renderFrame, const std::function<nvrhi::ITexture*()>& textureOfFrame,
			uint32_t width, uint32_t height, nvrhi::ResourceStates priorState = nvrhi::ResourceStates::ShaderResource);

		// CaptureFrames until two captures of the same state agree exactly, and
		// returns that image. A frame read back soon after a renderer is built can come
		// back unread -- black, or the white of memory nothing has written -- and two
		// captures taken apart then differ over the whole frame, which has nothing to do
		// with what the test measures (06-Renderer.md section 6.12.2 step 3's readback
		// lags the frame that wrote it). A state that never settles fails the test rather
		// than being compared around.
		//
		// `maxAttempts` bounds the whole loop, readback included.
		Image CaptureSettledFrames(const std::function<void()>& renderFrame, const std::function<nvrhi::ITexture*()>& textureOfFrame,
			uint32_t width, uint32_t height, int maxAttempts = 6, nvrhi::ResourceStates priorState = nvrhi::ResourceStates::ShaderResource);

		// Compares `image` with Tests/Goldens/<goldenName>.png using the
		// current golden mode (13 sections 13.2.2 and 13.5.3). On a mismatch
		// it writes <build>/test-results/Goldens/<goldenName>.actual.png and
		// <goldenName>.diff.png and fails with the comparison statistics.
		// With --update-goldens <dir> it writes <dir>/<goldenName>.png and
		// passes. Tools/update_goldens.sh also rewrites manifest.json; this
		// class only writes the images.
		void CheckGolden(const Image& image, std::string_view goldenName);

	private:
		// The readback half of CaptureRendererTexture and CaptureFrames: copies
		// `texture` into a staging texture and converts it to an RGBA8 image.
		Image ReadbackTexture(nvrhi::ITexture* texture, uint32_t width, uint32_t height, nvrhi::ResourceStates priorState);

		// Declaration order matters: the device borrows the window and must
		// not outlive it (06-Renderer.md section 6.2.1), and members are
		// destroyed in reverse declaration order, device first.
		Basalt::Scope<Basalt::Window> m_Window;
		Basalt::Scope<Basalt::GraphicsDevice> m_Device;
	};
}
