// "ImGuiRenderer: ..." tests, docs/design/10-Editor.md section 10.1.5: the
// ImGui backend draws ImGui's draw data with NVRHI, grows its buffers, keeps
// the texture cache alive for three frames and uploads the font atlas.
//
// The golden frame is the whole contract at once: the Y flip of the push
// constants, the scissor, the alpha blend, the 20-byte vertex layout and the
// atlas upload all have to be right for the image to match. A backend that
// flipped Y the wrong way or bound the wrong attribute still renders, but not
// the same pixels.

#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "Common/GpuTestContext.h"
#include "Editor/ImGui/EditorIcons.h"
#include "Editor/ImGui/ImGuiRendererNvrhi.h"

#include <doctest.h>
#include <imgui.h>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
	using namespace Basalt;

	using Basalt::Editor::ImGuiRendererNvrhi;
	using Basalt::Testing::GpuTestContext;
	using Basalt::Testing::Image;

	// NoTexture is a macro that casts C-style, which -Wold-style-cast
	// rejects in our own code (14-CodeStyle.md).
	constexpr ImTextureID NoTexture = 0;

	constexpr uint32_t FrameWidth = 640;
	constexpr uint32_t FrameHeight = 360;

	// The engine scheme is mounted at the executable directory (03 section
	// 3.8.3, X79), which is where the runtime file layout puts Resources.
	std::filesystem::path ExecutableDirectory()
	{
		return std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
	}

	std::string FontPath(VirtualFileSystem& fileSystem, const char* fileName)
	{
		const Result<std::filesystem::path> resolved = fileSystem.ResolveToDisk(std::string("engine://Resources/Fonts/") + fileName);
		if (!resolved.IsOk())
		{
			FAIL_CHECK("the editor font could not be resolved: " << resolved.GetError().Message);
			return {};
		}
		return resolved.GetValue().string(); // check-allow: string()
	}

	// One ImGui context and one backend per test. The context is created before
	// the device is used and destroyed first: the backend holds ImTextureIDs
	// that only mean something while the context lives.
	class ImGuiTestContext : public GpuTestContext
	{
	public:
		ImGuiTestContext()
		{
			ImGui::CreateContext();
			ImGuiIO& io = ImGui::GetIO();
			io.IniFilename = nullptr;
			io.DisplaySize = ImVec2(static_cast<float>(FrameWidth), static_cast<float>(FrameHeight));
			io.Fonts->Clear();

			const Result<void> mounted = m_FileSystem.MountDirectory("engine", ExecutableDirectory(), false);
			REQUIRE_MESSAGE(mounted.IsOk(), "the engine scheme could not be mounted at the executable directory");
			const std::string regular = FontPath(m_FileSystem, "Inter-Regular.ttf");
			if (!regular.empty())
			{
				io.Fonts->AddFontFromFileTTF(regular.c_str());
			}

			m_Shaders = CreateScope<ShaderLibrary>(GetDevice(), &m_FileSystem);
			REQUIRE_MESSAGE(m_Shaders != nullptr, "the editor shader library could not be created");
			m_Renderer = CreateScope<ImGuiRendererNvrhi>(GetDevice(), *m_Shaders);
			REQUIRE_MESSAGE(m_Renderer != nullptr, "the ImGui renderer could not be created");
			const Result<void> initialized = m_Renderer->Initialize(nullptr);
			REQUIRE_MESSAGE(initialized.IsOk(), "the ImGui renderer failed to initialize: " << initialized.GetError().Message);
		}

		~ImGuiTestContext()
		{
			m_Renderer.reset();
			m_Shaders.reset();
			ImGui::DestroyContext();
		}

		ImGuiRendererNvrhi* Renderer() const { return m_Renderer.get(); }
		VirtualFileSystem& FileSystem() { return m_FileSystem; }
		// One ImGui frame into a freshly created capture target. RenderAndCapture does
		// not clear its target (13 section 13.2.2 leaves that to the routine), and a
		// recycled allocation is not black, so every frame drawn here clears first.
		Image RenderOneImGuiFrame(int frames = 1)
		{
			return RenderAndCapture(
				[this](nvrhi::ICommandList& commandList, const Basalt::Testing::CaptureTarget& target)
				{
					commandList.clearTextureFloat(target.Color, nvrhi::TextureSubresourceSet(), nvrhi::Color(0.0f, 0.0f, 0.0f, 1.0f));
					ImGui::GetIO().DisplaySize = ImVec2(static_cast<float>(target.Width), static_cast<float>(target.Height));
					Renderer()->Render(&commandList, target.Framebuffer, ImGui::GetDrawData(), target.Width, target.Height);
				},
				FrameWidth, FrameHeight, frames);
		}

	private:
		VirtualFileSystem m_FileSystem;
		Scope<ShaderLibrary> m_Shaders;
		Scope<ImGuiRendererNvrhi> m_Renderer;
	};

	uint8_t PixelAt(const Image& image, uint32_t x, uint32_t y)
	{
		if (x >= image.Width || y >= image.Height)
		{
			return 0;
		}
		return image.Pixels[(static_cast<size_t>(y) * image.Width + x) * 4];
	}

	// A small engine texture with four coloured quadrants, for the ImGui::Image
	// of the golden frame and for the cache ageing test.
	nvrhi::TextureHandle CreateQuadrantTexture(nvrhi::IDevice* device)
	{
		nvrhi::TextureDesc description;
		description.debugName = "ImGuiTestQuadrants";
		description.width = 32;
		description.height = 32;
		description.format = nvrhi::Format::RGBA8_UNORM;
		description.isShaderResource = true;
		description.initialState = nvrhi::ResourceStates::ShaderResource;
		description.keepInitialState = true;
		nvrhi::TextureHandle texture = device->createTexture(description);
		if (texture == nullptr)
		{
			return nullptr;
		}

		const uint8_t quadrants[4][4] = {
			{ 220, 40,  40,  255 }, // top left
			{ 40,  220, 40,  255 }, // top right
			{ 40,  40,  220, 255 }, // bottom left
			{ 220, 220, 40,  255 }, // bottom right
		};
		uint8_t pixels[32][32][4];
		for (int y = 0; y < 32; ++y)
		{
			for (int x = 0; x < 32; ++x)
			{
				const int quadrant = (y < 16 ? 0 : 2) + (x < 16 ? 0 : 1);
				for (int channel = 0; channel < 4; ++channel)
				{
					pixels[y][x][static_cast<size_t>(channel)] = quadrants[quadrant][static_cast<size_t>(channel)];
				}
			}
		}

		nvrhi::CommandListHandle commandList = device->createCommandList(nvrhi::CommandListParameters());
		if (commandList == nullptr)
		{
			return nullptr;
		}
		commandList->open();
		commandList->writeTexture(texture, 0, 0, pixels, sizeof(pixels[0]));
		commandList->close();
		device->executeCommandList(commandList);
		device->waitForIdle();
		return texture;
	}

	// The frame of the golden test: one window with text, a coloured button and
	// an image, at a fixed position and size.
	void BuildGoldenFrame(ImTextureID imageId)
	{
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(24.0f, 20.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(320.0f, 200.0f), ImGuiCond_FirstUseEver);
		ImGui::Begin("Golden", nullptr,
			ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
				ImGuiWindowFlags_NoSavedSettings);
		ImGui::Text("Basalt editor");
		ImGui::Spacing();
		ImGui::ColorButton("accent", ImVec4(0.910f, 0.639f, 0.239f, 1.0f), ImGuiColorEditFlags_NoBorder, ImVec2(64.0f, 24.0f));
		ImGui::Spacing();
		if (imageId != NoTexture)
		{
			// A draw command with no texture reference names ImTextureID 0, which
			// ImGui documents as "not uploaded" and asserts on.
			ImGui::Image(imageId, ImVec2(48.0f, 48.0f));
		}
		ImGui::End();
		ImGui::Render();
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(ImGuiTestContext, "ImGuiRenderer: golden frame")
	{
		nvrhi::IDevice* device = GetDevice();
		nvrhi::TextureHandle texture = CreateQuadrantTexture(device);
		REQUIRE_MESSAGE(texture != nullptr, "the quadrant texture could not be created");

		const ImTextureID imageId = Renderer()->GetTextureID(texture.Get());
		REQUIRE_MESSAGE(imageId != NoTexture, "the backend returned no texture ID for an engine texture");

		BuildGoldenFrame(imageId);

		const Image image = RenderOneImGuiFrame();

		// The window title bar is the top of the window: whatever the flip, the
		// window's own pixels are inside its rectangle and the rest is untouched.
		const bool drewSomewhere = PixelAt(image, 100, 30) != 0 || PixelAt(image, 100, 210) != 0;
		REQUIRE_MESSAGE(drewSomewhere, "the golden frame drew nothing where the window is");
		CheckGolden(image, "Editor_ImGui_GoldenFrame");
	}

	TEST_CASE_FIXTURE(ImGuiTestContext, "ImGuiRenderer: buffer growth")
	{
		// 20000 filled rectangles are 80000 vertices and 120000 indices, so both
		// buffers have to grow past their 65536 / 131072 starting capacities. If
		// they did not, writeBuffer would exceed the buffer and the validation
		// layers would fail the frame (13 section 13.2.2).
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(static_cast<float>(FrameWidth), static_cast<float>(FrameHeight)), ImGuiCond_FirstUseEver);
		ImGui::Begin("Growth", nullptr,
			ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
				ImGuiWindowFlags_NoSavedSettings);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImU32 colour = ImGui::ColorConvertFloat4ToU32(ImVec4(200.0f / 255.0f, 60.0f / 255.0f, 60.0f / 255.0f, 1.0f));
		for (int row = 0; row < 100; ++row)
		{
			for (int column = 0; column < 200; ++column)
			{
				const float x = static_cast<float>(column) * 3.2f;
				const float y = static_cast<float>(row) * 3.6f;
				drawList->AddRectFilled(ImVec2(x, y), ImVec2(x + 3.2f, y + 3.6f), colour);
			}
		}
		ImGui::End();
		ImGui::Render();

		ImDrawData* drawData = ImGui::GetDrawData();
		REQUIRE_MESSAGE(drawData != nullptr, "ImGui produced no draw data");
		REQUIRE_MESSAGE(drawData->TotalVtxCount > 65536, "the test frame did not exceed the vertex capacity");

		const Image image = RenderOneImGuiFrame();

		// The middle of the frame is one of the rectangles, so the draw reached the
		// grown buffer rather than stopping at the first command.
		const uint8_t centre = PixelAt(image, FrameWidth / 2, FrameHeight / 2);
		REQUIRE_MESSAGE(centre > 0, "the grown buffers drew nothing in the middle of the frame");
	}

	TEST_CASE_FIXTURE(ImGuiTestContext, "ImGuiRenderer: texture cache ageing")
	{
		nvrhi::IDevice* device = GetDevice();
		nvrhi::TextureHandle texture = CreateQuadrantTexture(device);
		REQUIRE_MESSAGE(texture != nullptr, "the quadrant texture could not be created");

		const ImTextureID id = Renderer()->GetTextureID(texture.Get());
		REQUIRE_MESSAGE(id != NoTexture, "the backend returned no texture ID");
		REQUIRE_MESSAGE(Renderer()->HasCachedTexture(id) == true, "an engine texture is not cached when it is shown");

		// Section 10.1.5: the entry survives three frames without a use and is
		// released after the fourth (two frames are in flight).
		for (int frame = 1; frame <= 3; ++frame)
		{
			Renderer()->EndFrame();
			REQUIRE_MESSAGE(Renderer()->HasCachedTexture(id), "the cached engine texture was released after " << frame << " frames");
		}
		Renderer()->EndFrame();
		CHECK_MESSAGE(Renderer()->HasCachedTexture(id) == false, "the cached engine texture outlived three unused frames");

		// Showing it again caches it once more, which is what makes the ageing a
		// sliding window rather than a one-shot release.
		const ImTextureID again = Renderer()->GetTextureID(texture.Get());
		REQUIRE_MESSAGE(Renderer()->HasCachedTexture(again) == true, "an engine texture shown again is not cached");
	}

	TEST_CASE_FIXTURE(ImGuiTestContext, "ImGuiRenderer: atlas updates")
	{
		// Every frame goes through a real framebuffer: the backend builds its pipeline
		// from one, and the capture is what proves the frame reached the GPU.
		const auto renderOneFrame = [this]() { return RenderOneImGuiFrame(); };

		BuildGoldenFrame(NoTexture);
		ImTextureData* atlas = ImGui::GetIO().Fonts->TexData;
		REQUIRE_MESSAGE(atlas != nullptr, "ImGui built no font atlas");
		// The first frame's glyphs are baked before the frame is rendered, so the
		// atlas reaches the backend already asking for its upload.
		const bool askedForAnUpload = atlas->Status == ImTextureStatus_WantUpdates || atlas->Status == ImTextureStatus_WantCreate;
		REQUIRE_MESSAGE(askedForAnUpload, "the font atlas asked the backend for nothing on its first frame");

		const Image first = renderOneFrame();
		REQUIRE_MESSAGE(atlas->Status == ImTextureStatus_OK, "the font atlas is not uploaded after the first frame");
		REQUIRE_MESSAGE(Renderer()->HasCachedTexture(atlas->TexID) == true, "the font atlas is not in the texture cache");
		const bool drewSomewhere = PixelAt(first, 100, 30) != 0 || PixelAt(first, 100, 210) != 0;
		REQUIRE_MESSAGE(drewSomewhere, "the first frame drew nothing");

		// Section 10.1.5: new glyphs requested at runtime make the atlas queue an
		// upload again, and the backend uploads the whole texture in that frame.
		const std::string bold = FontPath(FileSystem(), "Inter-Bold.ttf");
		REQUIRE_FALSE_MESSAGE(bold.empty(), "the bold editor font could not be resolved");
		ImGui::GetIO().Fonts->AddFontFromFileTTF(bold.c_str());
		ImGui::NewFrame();
		ImGui::Begin("More glyphs", nullptr, ImGuiWindowFlags_NoResize);
		ImGui::Text("Hello");
		ImGui::End();
		ImGui::Render();

		ImTextureData* requested = ImGui::GetIO().Fonts->TexData;
		REQUIRE_MESSAGE(requested != nullptr, "the font atlas disappeared when the font was added");
		INFO("atlas status after the new glyphs: " << static_cast<int>(requested->Status));
		REQUIRE_MESSAGE(requested->Status == ImTextureStatus_WantUpdates, "the atlas did not request an update for the new glyphs");

		const Image second = renderOneFrame();
		REQUIRE_MESSAGE(requested->Status == ImTextureStatus_OK, "the atlas update was not handled");
		REQUIRE_MESSAGE(Renderer()->HasCachedTexture(requested->TexID) == true, "the updated atlas left the texture cache");
		// A second font means another atlas page, so the frame is not the first one.
		CHECK(first.Pixels != second.Pixels);
	}

	TEST_CASE_FIXTURE(ImGuiTestContext, "EditorIcons: the atlas holds every glyph of the enum")
	{
		using Basalt::Editor::EditorIcons;
		using Basalt::Editor::UiIcon;

		EditorIcons icons;
		CHECK_FALSE(icons.IsReady());
		CHECK(icons.GetLoadedCount() == 0);

		// A chrome with no icons still draws its buttons, so a load that cannot even be
		// started is not fatal and drawing on an empty atlas is a no-op rather than a crash.
		CHECK_FALSE(icons.Load(nullptr, FileSystem(), Renderer()));
		CHECK_FALSE(icons.IsReady());
		icons.DrawAt(ImVec2(0.0F, 0.0F), UiIcon::Play, 16.0F);

		// 10-Editor.md section 10.1.5: the atlas holds one cell per glyph and every glyph of
		// the enum has a file. A glyph the loader could not read is warned about and skipped,
		// which shows up here as a short count.
		REQUIRE_MESSAGE(icons.Load(GetDevice(), FileSystem(), Renderer()), "the icon atlas could not be built");
		CHECK(icons.IsReady());
		// The number of glyphs is not written down here: it is the length of an enum that
		// grows, and a literal that has to be edited every time a glyph is added is a
		// number that goes stale in the meantime. What matters is that every glyph of the
		// enum has a file the loader could read, which is what the next line says -- and
		// EditorIcons.cpp's static_assert says the two lists cannot drift apart at all.
		CHECK_MESSAGE(icons.GetLoadedCount() == static_cast<uint32_t>(UiIcon::Count),
			"only " << icons.GetLoadedCount() << " of " << static_cast<unsigned>(UiIcon::Count) << " glyphs loaded");

		icons.Shutdown();
		CHECK_FALSE(icons.IsReady());
		CHECK(icons.GetLoadedCount() == 0);
	}

	TEST_CASE_FIXTURE(ImGuiTestContext, "EditorIcons: a glyph is a shape and not a block")
	{
		using Basalt::Editor::EditorIcons;
		using Basalt::Editor::UiIcon;

		EditorIcons icons;
		REQUIRE_MESSAGE(icons.Load(GetDevice(), FileSystem(), Renderer()), "the icon atlas could not be built");

		constexpr float GlyphSize = 32.0F;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
		// A window big enough to hold the glyph: a window is as large as its items, and a
		// glyph drawn straight into the draw list is not an item, so without a size the clip
		// rect would be nothing and the glyph would be clipped away.
		ImGui::SetNextWindowSize(ImVec2(200.0F, 200.0F));
		ImGui::Begin("Glyph", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
		// A Close glyph is an X: its four corners are empty and its middle is not. Those two
		// facts are the whole test -- a glyph whose UVs collapsed to one texel draws a solid
		// square, and a glyph whose cell was computed in the wrong unit draws nothing.
		icons.DrawAt(ImVec2(64.0F, 64.0F), UiIcon::Close, GlyphSize, ImVec4(1.0F, 1.0F, 1.0F, 1.0F));
		ImGui::End();
		ImGui::Render();

		const Image image = RenderOneImGuiFrame();
		// The red channel of every pixel: the frame is cleared to opaque black, so only the
		// glyph can be bright.
		size_t lit = 0;
		for (uint32_t y = 0; y < image.Height; ++y)
		{
			for (uint32_t x = 0; x < image.Width; ++x)
			{
				if (PixelAt(image, x, y) > 128) ++lit;
			}
		}

		CHECK_MESSAGE(lit > 0, "the glyph drew nothing at all");
		// The X covers well under half of its cell; a block covers all of it.
		CHECK_MESSAGE(lit < static_cast<size_t>(GlyphSize) * GlyphSize / 2, "the glyph drew a solid block of " << lit << " pixels");

		icons.Shutdown();
	}
}
