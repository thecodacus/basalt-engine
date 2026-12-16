// GpuTestContext, docs/design/13-Testing.md section 13.2.2.
//
// A TestEnvironment that owns a headless graphics device, renders capture
// routines into an offscreen target and compares the results with the golden
// images of Tests/Goldens (13 sections 13.5.1 and 13.5.3). NOTE (M5): the
// SceneRenderer access and the RenderScene overload of RenderAndCapture
// arrive with the renderer; today the context renders whatever a capture
// routine records.

#pragma once

#include "Basalt/Core/Base.h"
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
	// NOTE (M5): the SceneRenderer overload of RenderAndCapture replaces
	// this routine-based capture.
	using CaptureRoutine = std::function<void(nvrhi::ICommandList& commandList, const CaptureTarget& target)>;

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
		// --gpu (13 section 13.2.2). NOTE (M5): the SceneRenderer access
		// arrives with the renderer.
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

		// Compares `image` with Tests/Goldens/<goldenName>.png using the
		// current golden mode (13 sections 13.2.2 and 13.5.3). On a mismatch
		// it writes <build>/test-results/Goldens/<goldenName>.actual.png and
		// <goldenName>.diff.png and fails with the comparison statistics.
		// With --update-goldens <dir> it writes <dir>/<goldenName>.png and
		// passes. NOTE (M5): Tools/update_goldens.sh rewrites manifest.json;
		// this class only writes the images.
		void CheckGolden(const Image& image, std::string_view goldenName);

	private:
		// Declaration order matters: the device borrows the window and must
		// not outlive it (06-Renderer.md section 6.2.1), and members are
		// destroyed in reverse declaration order, device first.
		Basalt::Scope<Basalt::Window> m_Window;
		Basalt::Scope<Basalt::GraphicsDevice> m_Device;
	};
}
