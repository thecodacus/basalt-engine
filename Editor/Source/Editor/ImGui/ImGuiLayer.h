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

		// Starts the ImGui frame. Call before any ImGui call of the frame.
		void Begin();

		// Finishes the frame: the dockspace, ImGui::Render(), the draw into the
		// swapchain and the device's EndFrame/Present.
		void End();

		void OnAttach() override;
		void OnDetach() override;

	private:
		// The two Inter faces of 10 section 10.1.5, added to the atlas through
		// their resolved paths on disk.
		void LoadFonts();

		// StyleColorsDark plus the editor's accent, rounding and font sizes.
		void ApplyTheme();

		GraphicsDevice& m_Device;
		Window& m_Window;
		VirtualFileSystem& m_FileSystem;
		Scope<ShaderLibrary> m_Shaders;
		Scope<ImGuiRendererNvrhi> m_Renderer;
		bool m_BackendInstalled = false;
		bool m_NfdInitialized = false;
	};
} // namespace Basalt::Editor
