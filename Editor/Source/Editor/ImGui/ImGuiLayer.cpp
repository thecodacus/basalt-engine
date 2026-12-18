#include "ImGuiLayer.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "ImGuiRendererNvrhi.h"

#include <ImGuizmo.h>
#include <backends/imgui_impl_glfw.h>
#include <imgui.h>

#include <algorithm>
// The dock builder of 10 section 10.3's default layout lives in ImGui's internal
// header: ImGui exposes no public way to ask for a dock node id.
#include <imgui_internal.h>
#include <nfd.h>
#if defined(BS_PLATFORM_LINUX)
#include <nfd_glfw3.h>
#endif

#include <GLFW/glfw3.h>

#include <string_view>

namespace Basalt::Editor
{
	namespace
	{
		// The two Inter faces the editor UI draws with (10 section 10.1.5). The
		// engine scheme is mounted at the executable directory, so the fonts sit
		// under Resources/ next to the shaders (02 section 2.3.4).
		constexpr std::string_view RegularFont = "engine://Resources/Fonts/Inter-Regular.ttf";
		constexpr std::string_view BoldFont = "engine://Resources/Fonts/Inter-Bold.ttf";

		// The accent of the theme, #E8A33D (10 section 10.1.5).
		constexpr float AccentR = 0.9098f;
		constexpr float AccentG = 0.6392f;
		constexpr float AccentB = 0.2392f;
	} // namespace

	ImGuiLayer::ImGuiLayer(GraphicsDevice& device, Window& window, VirtualFileSystem& fileSystem)
		: Layer("ImGui"),
		  m_Device(device),
		  m_Window(window),
		  m_FileSystem(fileSystem)
	{
	}

	ImGuiLayer::~ImGuiLayer() = default;

	void ImGuiLayer::OnAttach()
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
#if defined(BS_PLATFORM_MACOS)
		io.ConfigMacOSXBehaviors = true;
#endif
		// No ini file until a project is open: 10 section 10.1.5 stores the
		// layout in the project's settings instead.
		// NOTE (M9.8): point IniFilename at <Project>/.basalt/imgui.ini when the
		// project opens, and load the dock layout with it.
		io.IniFilename = nullptr;

		// The engine window installed its own GLFW callbacks, and ImGui chains to
		// them (10 section 10.1.5).
		ImGui_ImplGlfw_InitForVulkan(static_cast<GLFWwindow*>(m_Window.GetNativeWindow()), true);
		m_BackendInstalled = true;

		m_Shaders = CreateScope<ShaderLibrary>(m_Device.GetDevice(), &m_FileSystem);
		m_Renderer = CreateScope<ImGuiRendererNvrhi>(m_Device.GetDevice(), *m_Shaders);
		const Result<void> initialized = m_Renderer->Initialize(m_Device.GetBackbufferFramebuffer());
		if (!initialized.IsOk())
		{
			BS_CORE_ERROR_TAG("Editor", "the ImGui renderer failed to initialize: {}", initialized.GetError().Message);
		}

		LoadFonts();
		ApplyTheme();

		// Native file dialogs (10 section 10.1.5). The panels that open them are
		// M9.3; the initialisation is here so a dialog never has to pay for a lazy
		// start on the first Open.
		if (NFD_Init() == NFD_OKAY)
		{
			m_NfdInitialized = true;
#if defined(BS_PLATFORM_LINUX)
			// Wayland needs the display from GLFW; on X11 and Windows this returns
			// true without doing anything.
			static_cast<void>(NFD_SetDisplayPropertiesFromGLFW());
#endif
		}
		else
		{
			// Not fatal: the editor keeps working, and the panels report the error
			// when they try to open a dialog.
			BS_CORE_WARN_TAG("Editor", "native file dialogs are unavailable: {}", NFD_GetError());
		}

		BS_CORE_INFO_TAG("Editor", "the ImGui layer is up");
	}

	void ImGuiLayer::OnDetach()
	{
		if (m_NfdInitialized)
		{
			NFD_Quit();
			m_NfdInitialized = false;
		}

		m_Renderer.reset();
		m_Shaders.reset();

		if (m_BackendInstalled)
		{
			ImGui_ImplGlfw_Shutdown();
			m_BackendInstalled = false;
		}
		ImGui::DestroyContext();
	}

	void ImGuiLayer::LoadFonts()
	{
		ImGuiIO& io = ImGui::GetIO();
		for (const std::string_view virtualPath : { RegularFont, BoldFont })
		{
			const Result<std::filesystem::path> resolved = m_FileSystem.ResolveToDisk(virtualPath);
			if (!resolved.IsOk())
			{
				BS_CORE_WARN_TAG("Editor", "{} could not be resolved; ImGui falls back to its built-in font", virtualPath);
				continue;
			}
			// ImGui's font API takes a const char*, so the path becomes one here
			// (14 section 14.3.2).
			io.Fonts->AddFontFromFileTTF(resolved.GetValue().string().c_str()); // check-allow: string()
		}
	}

	void ImGuiLayer::SetFontSize(int fontSize)
	{
		const int clamped = std::clamp(fontSize, 10, 24);
		if (clamped == m_FontSize) return;
		m_FontSize = clamped;
		if (ImGui::GetCurrentContext() != nullptr) ApplyTheme();
	}

	void ImGuiLayer::ApplyTheme()
	{
		ImGui::StyleColorsDark();
		ImGuiStyle& style = ImGui::GetStyle();
		const ImVec4 accent(AccentR, AccentG, AccentB, 1.0f);
		style.FontSizeBase = static_cast<float>(m_FontSize);
		style.Colors[ImGuiCol_TabSelected] = accent;
		style.Colors[ImGuiCol_CheckMark] = accent;
		style.Colors[ImGuiCol_SliderGrab] = accent;
		style.Colors[ImGuiCol_Header] = accent;
		style.WindowRounding = 2.0f;
		style.FrameRounding = 2.0f;
	}

	void ImGuiLayer::Begin()
	{
		ImGui_ImplGlfw_NewFrame();
		ImGui::NewFrame();
		// Section 10.3.1: ImGuizmo resets its per-frame state here, once, right after
		// ImGui's new frame, and every widget of the frame shares that state.
		ImGuizmo::BeginFrame();
	}

	bool ImGuiLayer::BuildDockLayout(const unsigned int rootId)
	{
		// The four regions of 10 section 10.3, keyed by the window title each panel
		// draws under (EditorPanel::GetName). ImGui remembers a dock request for a
		// window that does not exist yet in its window settings, so this runs before
		// the first panel is drawn and every panel is created already docked -- which
		// also keeps the viewport's render target from ever being resized, and a
		// resized frame-resource set is a frame the renderer does not draw (see the
		// NOTE in ViewportPanel::DrawImage).
		enum
		{
			RegionLeft = 0,
			RegionInspector,
			RegionBottom,
			RegionCentre,
			RegionCount
		};

		static const std::pair<const char*, int> Titles[] = {
			{ "Scene Hierarchy", RegionLeft      },
            { "Inspector",       RegionInspector },
			// The stats panel starts closed (section 10.3); when the View menu opens
			// it lands in the right column beside the inspector.
			{ "Render Stats",    RegionInspector },
			// The bottom node takes two windows, so the content browser and the console
			// are tabs of one node (section 10.3).
			{ "Content Browser", RegionBottom    },
            { "Console",         RegionBottom    },
            { "Viewport",        RegionCentre    }
		};

		ImGui::DockBuilderRemoveNode(rootId);
		ImGui::DockBuilderAddNode(rootId, ImGuiDockNodeFlags_DockSpace);
		ImGui::DockBuilderSetNodeSize(rootId, ImGui::GetMainViewport()->Size);

		// Section 10.3: the hierarchy down the left, the inspector down the right, the
		// tabs along the bottom and the viewport in the middle.
		unsigned int left = 0;
		unsigned int right = 0;
		unsigned int centre = 0;
		unsigned int bottom = 0;
		unsigned int inspector = 0;
		ImGui::DockBuilderSplitNode(rootId, ImGuiDir_Left, 0.20F, &left, &right);
		ImGui::DockBuilderSplitNode(right, ImGuiDir_Right, 0.25F, &inspector, &centre);
		ImGui::DockBuilderSplitNode(centre, ImGuiDir_Down, 0.28F, &bottom, &centre);

		unsigned int nodes[RegionCount] = { left, inspector, bottom, centre };
		for (const std::pair<const char*, int>& title : Titles)
		{
			ImGui::DockBuilderDockWindow(title.first, nodes[title.second]);
		}
		ImGui::DockBuilderFinish(rootId);
		return true;
	}

	void ImGuiLayer::BeginDockFrame()
	{
		ImGuiViewport* viewport = ImGui::GetMainViewport();

		// The dockspace host: a borderless window filling the viewport's work area,
		// which is what makes the panels dock into the layer instead of floating over
		// the whole window (10 section 10.3).
		ImGui::SetNextWindowPos(viewport->WorkPos);
		ImGui::SetNextWindowSize(viewport->WorkSize);
		ImGui::SetNextWindowViewport(viewport->ID);

		ImGuiWindowFlags hostFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize;
		hostFlags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus;
		hostFlags |= ImGuiWindowFlags_NoNavFocus;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0F);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0F);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));
		ImGui::Begin("EditorDockSpace", nullptr, hostFlags);
		ImGui::PopStyleVar(3);

		const unsigned int dockSpaceId = ImGui::GetID("EditorDockSpace");
		// Built once, on the first frame and before any panel is drawn: ImGui applies a
		// dock request recorded for a window that does not exist yet when that window is
		// created, so every panel starts in its region.
		if (m_DockLayoutBuilt == false) m_DockLayoutBuilt = BuildDockLayout(dockSpaceId);
		ImGui::DockSpace(dockSpaceId, ImVec2(0.0F, 0.0F), ImGuiDockNodeFlags_None);
		ImGui::End();
	}

	void ImGuiLayer::ResetDockLayout()
	{
		m_DockLayoutBuilt = false;
	}

	void ImGuiLayer::End()
	{
		++m_FramesDrawn;

		if (!m_Device.BeginFrame())
		{
			// A minimised window: no swapchain image, so nothing is drawn or
			// presented (06 section 6.2.7).
			return;
		}

		// Section 10.1.1 step 7: the views render inside this frame, before the UI
		// draw list goes down, so a panel shows the image this frame produced rather
		// than the one a frame ago. ImGui::Render is CPU-only and does not care that
		// the frame is open.
		if (m_FrameRender) m_FrameRender();

		ImGui::Render();
		ImDrawData* drawData = ImGui::GetDrawData();
		if (drawData == nullptr || !drawData->Valid)
		{
			m_Renderer->EndFrame();
			m_Device.EndFrame();
			return;
		}

		nvrhi::IFramebuffer* target = m_Device.GetBackbufferFramebuffer();
		const uint32_t width = m_Window.GetFramebufferWidth();
		const uint32_t height = m_Window.GetFramebufferHeight();
		if (target != nullptr && width != 0 && height != 0 && m_Renderer != nullptr && m_Renderer->IsInitialized())
		{
			nvrhi::CommandListHandle commandList = m_Device.GetDevice()->createCommandList();
			if (commandList)
			{
				// A command list that writes the swapchain has to say what state it
				// expects the image in: after a present NVRHI does not know it (the
				// scene renderer's present pass does the same, 06 section 6.6.9).
				if (nvrhi::ITexture* backbuffer = m_Device.GetBackbuffer(); backbuffer != nullptr)
				{
					commandList->beginTrackingTextureState(backbuffer, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
				}
				commandList->open();
				m_Renderer->Render(commandList, target, drawData, width, height);
				commandList->close();
				m_Device.GetDevice()->executeCommandList(commandList);
			}
		}

		m_Renderer->EndFrame();
		m_Device.EndFrame();
		m_Device.Present();
	}
} // namespace Basalt::Editor
