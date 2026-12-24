// ImGuiLayer, docs/design/10-Editor.md sections 10.1 and 10.1.1 step 3: the
// overlay layer that owns the ImGui context, ImGui's GLFW platform backend, the
// in-house NVRHI renderer backend, the fonts and the theme.
//
// It exists only in windowed mode: 10 section 10.1 says there is no ImGui at all
// in --headless, and EditorApplication pushes this layer only then.
//
// Frame order (10 section 10.1.1 step 9). EditorLayer::OnUpdate calls Begin(),
// then its own OnImGuiRender(), which draws the panels, then End():
//
//   Begin()  ImGui_ImplGlfw_NewFrame(), then ImGui::NewFrame()
//   ...      the panels call ImGui::Begin/End
//   End()    the host dockspace, ImGui::Render(), one command list that draws
//            ImGui into the swapchain, then the device's EndFrame/Present
//
// End() owns the device's frame protocol because nothing else in the editor
// renders yet: the Viewport panel (16-ImplementationPlan.md M9.5) is the first
// thing that renders a scene, and it will hand the device over to the layer that
// renders it.
//
// Main thread only.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Layer.h"

#include <imgui.h>

#include <filesystem>
#include <functional>
#include <string_view>

namespace Basalt
{
	class GraphicsDevice;
	class ShaderLibrary;
	class VirtualFileSystem;
	class Window;
} // namespace Basalt

namespace Basalt::Editor
{
	class ImGuiRendererNvrhi;

	class ImGuiLayer final : public Layer
	{
	public:
		// `device` may not be null: a windowed editor always has a graphics
		// device (--null-gpu implies --headless, and headless has no ImGui).
		ImGuiLayer(GraphicsDevice& device, Window& window, VirtualFileSystem& fileSystem);
		~ImGuiLayer() override;

		// The renderer backend the panels draw their textures through. Never null
		// while the layer is attached.
		[[nodiscard]] ImGuiRendererNvrhi* GetRenderer() const { return m_Renderer.get(); }

		// The window the ImGui context is built for. Section 11.3.1's content scale is a
		// property of it, and the viewport panel measures the scale from it while it draws.
		[[nodiscard]] Window& GetWindow() const { return m_Window; }

		// Section 10.1.1 step 7: the views render their scenes into offscreen targets
		// inside the one GPU frame this layer owns, just after it opens and before the
		// UI draw list goes down. A panel cannot open a frame of its own: BeginFrame
		// acquires a swapchain image, and calling it twice per frame would acquire two.
		// Null clears the hook; --headless and --null-gpu never set it.
		void SetFrameRenderCallback(std::function<void()> callback) { m_FrameRender = std::move(callback); }

		// Starts the ImGui frame. Call before any ImGui call of the frame.
		void Begin();

		// Submits the dockspace the panels dock into and, on the first frame the
		// panels exist, the default layout of 10 section 10.3. Call after the menu bar
		// and before the panels: a window that is submitted while the layout exists is
		// docked into it, and a window submitted before it would cover the whole
		// viewport instead.
		void BeginDockFrame();

		// Finishes the frame: ImGui::Render(), the draw into the swapchain and the
		// device's EndFrame/Present.
		void End();

		// Puts the panels back where the default layout puts them. The View menu's
		// Reset Layout calls this; the layout itself is only rebuilt when asked, so a
		// layout the user arranged by hand survives every frame in between.
		void ResetDockLayout();

		// Re-applies the theme with a new base font size, which is the only part of
		// it EditorSettings.FontSize (10-Editor.md section 10.7.1) controls. The
		// editor calls it when the project's settings load and when the preferences
		// panel changes the field; the size is clamped to the same 10-24 range.
		void SetFontSize(int fontSize);

		// The base font size the theme is using, for the preferences panel's field.
		[[nodiscard]] int GetFontSize() const { return m_FontSize; }

		// Section 10.3.11's folder picker, the platform's own half of it: nfd's folder
		// dialog, opened over `start` and titled `title`. False when there is no native
		// dialog to open -- a Linux run with no toolkit or portal, a headless run -- and
		// the caller falls back to `FolderBrowser`. True means `out` holds the folder
		// that was chosen; it is not touched when the person cancels.
		//
		// Blocking: it returns when the dialog closes, so nothing else may be drawn
		// between the call and its return.
		bool TryPickNativeFolder(std::string_view title, const std::filesystem::path& start, std::filesystem::path& out);
		// StyleColorsDark plus the editor's accent, rounding and font sizes (10-Editor.md
		// section 10.1.5). Static so a test can check the palette without a window: it
		// only writes ImGui globals.
		static void ApplyTheme(int fontSize);

		void OnAttach() override;
		void OnDetach() override;

	private:
		// The two Inter faces of 10 section 10.1.5, added to the atlas through
		// their resolved paths on disk.
		void LoadFonts();

		// The drop shadow of every panel, drawn into the dockspace host's draw list at
		// the start of the dock frame (10-Editor.md section 10.1.5).
		void DrawPanelShadows();

		// Splits the viewport into 10 section 10.3's four regions.
		// Docks the four panels into 10 section 10.3's regions. False while a panel
		// has no window yet, which leaves the layout to be built on a later frame.
		[[nodiscard]] bool BuildDockLayout(unsigned int rootId);

		// EditorSettings.FontSize, clamped; the theme reads it every time it runs.
		int m_FontSize = 15;

		GraphicsDevice& m_Device;
		Window& m_Window;
		VirtualFileSystem& m_FileSystem;
		Scope<ShaderLibrary> m_Shaders;
		Scope<ImGuiRendererNvrhi> m_Renderer;
		// Section 10.1.1 step 7's view rendering.
		std::function<void()> m_FrameRender;
		bool m_BackendInstalled = false;
		bool m_NfdInitialized = false;
		// The default layout is built once, on the frame after the panels have been
		// submitted for the first time: ImGui docks a window it knows by name, and a
		// window that does not exist yet cannot be docked.
		int m_FramesDrawn = 0;
		bool m_DockLayoutBuilt = false;
		// Whether the session has already asked whether the project's layout file holds an
		// arrangement; only the first frame does, so "Reset Layout" still rebuilds the
		// defaults afterwards.
		bool m_DockLayoutConsulted = false;
	};
} // namespace Basalt::Editor
