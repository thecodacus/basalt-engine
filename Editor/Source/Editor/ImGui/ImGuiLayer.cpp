#include "ImGuiLayer.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/ShaderLibrary.h"
#include "EditorTokens.h"
#include "ImGuiErrorRouting.h"
#include "ImGuiRendererNvrhi.h"
#include "LucideIcons.h"

#include <ImGuizmo.h>
#include <backends/imgui_impl_glfw.h>
#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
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

		// The drop shadow of a panel: how far it reaches and how dark its darkest ring is
		// (10 section 10.1.5). Five rings of falling alpha read as a soft edge; one rect
		// of one alpha reads as a drawn box.
		constexpr int ShadowRings = 5;
		constexpr float ShadowRingSpread = 1.6f;
		constexpr float ShadowOffset = 2.0f;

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
		// No layout file until a project is open (section 10.1): the launcher saves
		// nothing, and EditorLayer::OpenProject points this at the project's own file.
		io.IniFilename = nullptr;

		// 20-EditorUX.md section 20.13.3: ImGui's recoverable errors are Errors in the
		// log from here on, which is what makes a test whose frames produced one fail.
		InstallImGuiErrorRouting();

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
		ApplyTheme(m_FontSize);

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
			// (14 section 14.3.2). The size is given rather than left to ImGui's default
			// because the icon font is merged into this one and Dear ImGui refuses a merge
			// whose reference size is explicit when the font it merges into was loaded with
			// an implicit one (imgui_draw.cpp AddFont).
			//
			// The Private Use Area is excluded because Inter is not empty there: it maps some
			// PUA codepoints to outlines of its own, and an icon whose codepoint Inter also
			// claims would then draw Inter's glyph. LucideIcons::IconRanges is the range the
			// icon font is merged over, so the two halves of that sentence cannot disagree.
			ImFontConfig fontConfig;
			fontConfig.GlyphExcludeRanges = IconRanges;
			io.Fonts->AddFontFromFileTTF(resolved.GetValue().string().c_str(), // check-allow: string()
				static_cast<float>(m_FontSize), &fontConfig);
		}
		// 20-EditorUX.md section 20.3: the chrome's icons are Lucide glyphs merged into
		// Inter, so an icon is a character and not a texture.
		// MergeIconFont warns when the font cannot be read; there is nothing the caller can
		// do about it here, and a chrome with no icons is not a reason to stop the editor.
		(void)LucideIcons::MergeIconFont(m_FileSystem, io, static_cast<float>(m_FontSize));
	}

	void ImGuiLayer::SetFontSize(int fontSize)
	{
		const int clamped = std::clamp(fontSize, 10, 24);
		if (clamped == m_FontSize) return;
		m_FontSize = clamped;
		if (ImGui::GetCurrentContext() != nullptr) ApplyTheme(clamped);
	}

	void ImGuiLayer::ApplyTheme(const int fontSize)
	{
		ImGuiStyle& style = ImGui::GetStyle();
		style.FontSizeBase = static_cast<float>(fontSize);

		// The palette of 10-Editor.md section 10.1.5. It starts from ImGui's own dark
		// theme so that a colour this table does not name is still a sensible one, and then
		// replaces the surfaces: the engine's panels sit side by side over a dark viewport,
		// and the flat grey ImGui ships reads as a debug overlay rather than as a product.
		ImGui::StyleColorsDark();

		// The palette of 20-EditorUX.md section 20.2.1, through the tokens of
		// EditorTokens.h: the deepest is what shows between the panels, the next is a
		// panel's own surface, the third a control on it, and the fourth a control under
		// the cursor. The line is the only edge anything gets.
		const ImVec4 accent = Ui::Colour(Ui::Accent);
		const ImVec4 accentDim = Ui::AccentWash();
		const ImVec4 deepest = Ui::Colour(Ui::BgDeepest);
		const ImVec4 surface = Ui::Colour(Ui::BgSurface);
		const ImVec4 raised = Ui::Colour(Ui::BgRaised);
		const ImVec4 lifted = Ui::Colour(Ui::BgLifted);
		const ImVec4 pressed = Ui::Colour(Ui::BgPressed);
		const ImVec4 line = Ui::Colour(Ui::Line);

		// The menu bar, the dock-space title bars and the dimmed tabs are one grey between
		// `bg.deepest` and `bg.surface`. Section 20.2.1 names no token for it, so it stays
		// here rather than becoming a colour of a panel: it belongs to the chrome, which is
		// where the tokens live.
		const ImVec4 chrome(0.070f, 0.078f, 0.094f, 1.0f);

		const std::pair<ImGuiCol, ImVec4> surfaces[] = {
			{ ImGuiCol_WindowBg, surface },
			{ ImGuiCol_ChildBg, surface },
			// A pop-up is a floating surface, not a control: section 20.5.1 fixes every control
			// at rest on `bg.raised`, so a pop-up painted in the same colour swallowed the
			// fields, combos and check boxes inside it -- they were only visible under the
			// cursor. It is `bg.surface`, like any other window, and the 1 px `line` border and
			// the shadow of 20.2.1 are what lift it off whatever is behind it.
			{ ImGuiCol_PopupBg, Ui::Colour(Ui::BgSurface, 0.98f) },
			{ ImGuiCol_MenuBarBg, chrome },
			{ ImGuiCol_TitleBg, chrome },
			{ ImGuiCol_TitleBgActive, surface },
			{ ImGuiCol_TitleBgCollapsed, Ui::Colour(Ui::BgDeepest, 0.75f) },
			{ ImGuiCol_Border, line },
			{ ImGuiCol_BorderShadow, ImVec4(0.0f, 0.0f, 0.0f, 0.0f) },
			{ ImGuiCol_Separator, line },
			{ ImGuiCol_SeparatorHovered, accentDim },
			{ ImGuiCol_SeparatorActive, accent },
			{ ImGuiCol_ResizeGrip, ImVec4(0.35f, 0.38f, 0.43f, 0.25f) },
			{ ImGuiCol_ResizeGripHovered, accentDim },
			{ ImGuiCol_ResizeGripActive, accent },
			{ ImGuiCol_FrameBg, raised },
			{ ImGuiCol_FrameBgHovered, lifted },
			{ ImGuiCol_FrameBgActive, pressed },
			// A checked box is a box with a tick in it, not a second kind of box: ImGui
			// gives checked checkboxes a background of their own, and leaving it at the
			// default makes every ticked control in the editor look selected.
			{ ImGuiCol_CheckboxSelectedBg, raised },
			{ ImGuiCol_Button, raised },
			{ ImGuiCol_ButtonHovered, lifted },
			// Section 20.5.1's three states are three backgrounds and nothing else: the
			// accent does not enter a button being pressed. It was a wash of the accent
			// here, which made the one moment a button is under the user's finger the
			// moment it stopped being the button they aimed at.
			{ ImGuiCol_ButtonActive, pressed },
			{ ImGuiCol_Header, lifted },
			// A row under the cursor is `bg.lifted`, the same as a control: this was a
			// grey of its own, and section 20.5 opens by saying no control invents one.
			{ ImGuiCol_HeaderHovered, lifted },
			// The selected row of a list: a wash of the accent rather than a solid block of
			// it, so the name stays readable and the accent still says "selected".
			{ ImGuiCol_HeaderActive, accentDim },
			{ ImGuiCol_CheckMark, accent },
			{ ImGuiCol_SliderGrab, Ui::Colour(Ui::Accent, 0.75f) },
			{ ImGuiCol_SliderGrabActive, accent },
			{ ImGuiCol_ScrollbarBg, deepest },
			{ ImGuiCol_ScrollbarGrab, ImVec4(0.255f, 0.282f, 0.325f, 1.0f) },
			{ ImGuiCol_ScrollbarGrabHovered, ImVec4(0.325f, 0.357f, 0.408f, 1.0f) },
			{ ImGuiCol_ScrollbarGrabActive, ImVec4(0.400f, 0.439f, 0.502f, 1.0f) },
			{ ImGuiCol_Tab, chrome },
			{ ImGuiCol_TabHovered, lifted },
			// The selected tab is marked by the overline below, not by filling it: a solid
			// accent tab is the loudest thing on the screen and the wrong thing to be.
			{ ImGuiCol_TabSelected, surface },
			{ ImGuiCol_TabSelectedOverline, accent },
			{ ImGuiCol_TabDimmed, chrome },
			{ ImGuiCol_TabDimmedSelected, surface },
			{ ImGuiCol_TabDimmedSelectedOverline, Ui::Colour(Ui::Accent, 0.45f) },
			{ ImGuiCol_NavCursor, accent },
			{ ImGuiCol_Text, Ui::Colour(Ui::TextPrimary) },
			{ ImGuiCol_TextDisabled, Ui::Colour(Ui::TextDisabled) },
			{ ImGuiCol_TextSelectedBg, accentDim },
		};
		for (const auto& [colour, value] : surfaces)
			style.Colors[colour] = value;

		// The shapes. Four-pixel corners read as a considered interface where two read as
		// a wireframe, and a window border of one pixel is what separates two panels of the
		// same grey without drawing a box around everything.
		style.WindowRounding = Ui::WindowRounding;
		style.ChildRounding = Ui::ControlRounding;
		style.FrameRounding = Ui::ControlRounding;
		style.PopupRounding = Ui::WindowRounding;
		style.ScrollbarSize = 12.0f;
		style.GrabRounding = 4.0f;
		style.GrabMinSize = 12.0f;
		// Section 20.5.1's disabled state is `bg.raised` at 50 percent, and Dear ImGui's
		// default of 60 is a grey that reads as "not quite available" rather than "not
		// available".
		style.DisabledAlpha = 0.5f;
		style.WindowBorderSize = 1.0f;
		style.ChildBorderSize = 0.0f;
		style.PopupBorderSize = 1.0f;
		style.FrameBorderSize = 0.0f;
		style.TabBorderSize = 0.0f;
		style.WindowPadding = ImVec2(10.0f, 10.0f);
		style.FramePadding = ImVec2(6.0f, 4.0f);
		style.ItemSpacing = ImVec2(8.0f, 5.0f);
		style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
		style.IndentSpacing = 18.0f;
		style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
	}

	bool ImGuiLayer::TryPickNativeFolder(std::string_view title, const std::filesystem::path& start, std::filesystem::path& out)
	{
		if (!m_NfdInitialized) return false;
		static_cast<void>(title); // nfd's folder dialog takes no title; the window titles itself

		const std::string startUtf8 = FileSystem::ToUtf8(start);
		nfdchar_t* picked = nullptr;
		if (NFD_PickFolder(&picked, startUtf8.empty() ? nullptr : startUtf8.c_str()) != NFD_OKAY)
		{
			// Not an error worth a warning: a person who cancels, and a desktop with no
			// dialog to cancel, look the same from here.
			return false;
		}
#if defined(NFD_NATIVE)
		out = std::filesystem::path{ picked };
#else
		out = FileSystem::FromUtf8(picked);
#endif
		NFD_FreePath(picked);
		return true;
	}

	void ImGuiLayer::Begin()
	{
		ImGui_ImplGlfw_NewFrame();
		ImGui::NewFrame();
		// Section 10.3.1: ImGuizmo resets its per-frame state here, once, right after
		// ImGui's new frame, and every widget of the frame shares that state.
		ImGuizmo::BeginFrame();
	}

	// Whether the layout file ImGui points at already holds a dock arrangement. The file
	// is a few kilobytes and is read once, on the first frame, to answer exactly this.
	bool HasSavedDockLayout()
	{
		const char* file = ImGui::GetIO().IniFilename;
		if (file == nullptr) return false;

		std::ifstream stream(file, std::ios::binary);
		if (!stream) return false;
		// Read a line at a time rather than with an istreambuf_iterator pair, which GCC
		// 13's -Wnull-dereference reports inside <streambuf>.
		std::string contents;
		std::string line;
		while (std::getline(stream, line))
		{
			contents.append(line);
			contents.push_back('\n');
		}

		// [Docking][Data] holds the node tree; an empty one is the same as none.
		const std::size_t marker = contents.find("[Docking][Data]");
		if (marker == std::string::npos) return false;
		return contents.find_first_not_of(" \r\n\t", marker + std::strlen("[Docking][Data]")) != std::string::npos;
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
			// The bottom node takes three windows, so the content browser, the console
			// and the agent activity are tabs of one node (section 10.3). A floating
			// Agent Activity is a window that covers the hierarchy, which is the panel
			// an agent's first request is usually about.
			{ "Content Browser", RegionBottom    },
            { "Console",         RegionBottom    },
            { "Agent Activity",  RegionBottom    },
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

	void ImGuiLayer::DrawPanelShadows()
	{
		// ImGui has no window shadow of its own, and a shadow has to be *under* the
		// window that casts it, so it cannot be drawn by the window. It goes into the
		// dockspace host's draw list instead: the host is submitted first, so what is
		// added to it here lands over the host's own background and under every panel,
		// and only the ring around a panel survives -- the panel itself covers the rest.
		ImGuiContext* context = ImGui::GetCurrentContext();
		ImGuiWindow* host = ImGui::GetCurrentWindowRead();
		if (context == nullptr || host == nullptr || host->DrawList == nullptr) return;

		for (ImGuiWindow* window : context->Windows)
		{
			// The host is the surface the shadows fall on; a hidden or skipped window
			// draws nothing and must not cast anything.
			if (window == host || window->Hidden || window->SkipItems) continue;

			for (int ring = ShadowRings; ring >= 1; --ring)
			{
				const float reach = static_cast<float>(ring) * ShadowRingSpread;
				// Down and to the right, so the shadow has a direction instead of being a
				// halo: a light from the top left is the convention every desktop uses.
				const ImVec2 minimum = window->Pos + ImVec2(-reach, -reach + ShadowOffset);
				const ImVec2 maximum = window->Pos + window->Size + ImVec2(reach, reach + ShadowOffset);
				const float alpha = 0.055f + 0.035f * static_cast<float>(ShadowRings - ring);
				host->DrawList->AddRectFilled(
					minimum, maximum, IM_COL32(0, 0, 0, static_cast<ImU32>(alpha * 255.0f)), ImGui::GetStyle().WindowRounding);
			}
		}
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
		// Before the panels are submitted, so the rings land under them.
		DrawPanelShadows();

		const unsigned int dockSpaceId = ImGui::GetID("EditorDockSpace");
		// Built once, on the first frame and before any panel is drawn: ImGui applies a
		// dock request recorded for a window that does not exist yet when that window is
		// created, so every panel starts in its region.
		//
		// Not when the project's layout file already describes a dock arrangement: the
		// builder would dock every panel into the defaults and the arrangement the user
		// left would be gone before they saw it (section 10.1's io.IniFilename).
		if (m_DockLayoutBuilt == false)
		{
			// Consulted once per session, so View's "Reset Layout" rebuilds the defaults
			// even in a project whose file holds an arrangement.
			const bool honourSavedLayout = !m_DockLayoutConsulted && HasSavedDockLayout();
			m_DockLayoutConsulted = true;
			m_DockLayoutBuilt = honourSavedLayout || BuildDockLayout(dockSpaceId);
		}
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
