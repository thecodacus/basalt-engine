// The Viewport panel, docs/design/10-Editor.md section 10.3.1.

#include "ViewportPanel.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../Commands/ComponentCommands.h"
#include "../Commands/CompositeCommand.h"
#include "../EditorCamera.h"
#include "../EditorContext.h"
#include "../EditorLayer.h"
#include "../GizmoTransform.h"
#include "../Gizmos/EditorDebugDraw.h"
#include "../Gizmos/EntityIdPass.h"
#include "../Gizmos/IconPass.h"
#include "../Gizmos/SelectionOutline.h"
#include "../Gizmos/ViewAxisGizmo.h"
#include "../Gizmos/ViewportGridPass.h"
#include "../ImGui/EditorTokens.h"
#include "../ImGui/EditorTooltips.h"
#include "../ImGui/ImGuiLayer.h"
#include "../ImGui/ImGuiRendererNvrhi.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/Window.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Serialization/JsonUtils.h"
#include "StatsOverlay.h"
#include "ViewBadges.h"

#include <ImGuizmo.h>
#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.3.13's defaults, which the camera starts at and the toolbar's
		// camera speed slider edits.
		constexpr float MinFlySpeed = 0.1f;
		constexpr float MaxFlySpeed = 200.0f;

		// The glyph size of the toolbar's buttons: section 20.2's `size.iconLarge`, which is
		// what a toolbar carries. A row uses `size.icon`, which is what the panels draw.
		constexpr float ToolbarIconSize = 20.0f;

		// The gap between two groups of the toolbar (section 20.2's `space.3`) and the two
		// combo widths, which the View group has to know before it draws so it can pin the
		// whole group against the right edge.
		constexpr float kGroupGap = 12.0f;
		constexpr float kDebugViewWidth = 110.0f;
		constexpr float kFlySpeedWidth = 150.0f;
		constexpr float kExposureWidth = 112.0f;

		// Section 20.8.1's `size.toolbar`. Asked of the style rather than written down, so a
		// theme that changes the base moves the strip, the overlays under it and the image
		// behind it together.
		[[nodiscard]] inline float ToolbarOverlayHeight()
		{
			return Ui::ToolbarSize(ImGui::GetStyle().FontSizeBase);
		}

		// Held, not pressed: these are modifiers the camera and the gizmo read for as
		// long as the key is down.
		//
		// They come from ImGui's IO and not from Input::IsKeyDown, which answers about
		// the *game*: every query in Input.cpp is gated on the game holding the keyboard,
		// and the editor's own view never does, so Alt + left drag over the viewport asked
		// a question whose answer was always no and orbiting never happened. The GLFW
		// backend polls the modifier keys for ImGui on every key and mouse event
		// (imgui_impl_glfw.cpp's UpdateKeyModifiers, because X11 does not put the held
		// modifiers in the event flags), which is the state the rest of this panel's
		// shortcuts already read.
		bool IsAltDown()
		{
			return ImGui::GetIO().KeyAlt;
		}
		bool IsShiftDown()
		{
			return ImGui::GetIO().KeyShift;
		}
		bool IsCtrlDown()
		{
			return ImGui::GetIO().KeyCtrl;
		}

		// The ImGui key of a Basalt key code, for the shortcuts of section 10.3.12.
		ImGuiKey ToImGuiKey(KeyCode code)
		{
			switch (code)
			{
				case KeyCode::Q:
					return ImGuiKey_Q;
				case KeyCode::W:
					return ImGuiKey_W;
				case KeyCode::E:
					return ImGuiKey_E;
				case KeyCode::R:
					return ImGuiKey_R;
				case KeyCode::T:
					return ImGuiKey_T;
				case KeyCode::G:
					return ImGuiKey_G;
				case KeyCode::F:
					return ImGuiKey_F;
				default:
					return ImGuiKey_None;
			}
		}
	} // namespace

	ViewportPanel::~ViewportPanel()
	{
		// The Renderer facade's debug renderer points into m_Renderer, which is about to
		// be destroyed with the panel, so clear it first.
		Basalt::Renderer::SetDebugRenderer(nullptr);
		Basalt::Renderer::SetOverlayRenderer(nullptr);
	}

	bool ViewportPanel::EnsureRenderer(EditorContext& context)
	{
		if (m_Renderer != nullptr) return true;

		GraphicsDevice* device = context.GetDevice();
		EditorAssetManager* assets = context.GetAssetManager();
		// Section 6.1.7: a SceneRenderer draws through the global shader library and
		// pipeline cache, so there is nothing to build without them. That is the null
		// GPU and a headless editor.
		if (device == nullptr || assets == nullptr || !Renderer::IsInitialized()) return false;

		SceneRendererSpecification specification;
		specification.OutputWidth = 1280;
		specification.OutputHeight = 720;
		specification.DebugName = "EditorViewport";
		// Section 6.14.1: an editor view never presents, so it cannot disturb the
		// swapchain the ImGui layer draws to.
		specification.PresentToBackbuffer = false;
		// Section 6.12.1: the editor picks by reading an entity ID buffer, so this view
		// renders one. The runtime never does, and neither does a game.
		specification.EnableEntityIdPass = true;
		m_Renderer = std::make_shared<SceneRenderer>(*device, *assets, specification);
		// Section 6.6.10: the pass itself is the editor's, registered at the point of
		// the frame right after the prepass wrote the depth it tests against.
		static_cast<void>(m_Renderer->AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<EntityIdPass>()));
		// Section 6.12.2's readback is a hook of its own, registered after the pass it
		// copies out of: hooks at one point run in insertion order. The renderer owns it,
		// so the panel keeps a pointer for the clicks.
		m_Picker =
			static_cast<EntityPicker*>(m_Renderer->AddPassHook(Basalt::PassHookPoint::AfterPrepass, std::make_unique<EntityPicker>()));
		// Section 6.12.4's icons are pickable the same way the scene is: they are drawn
		// into the entity ID buffer, after it and the scene, so the pass they are drawn
		// over has already cleared it.
		VirtualFileSystem* fileSystem = context.GetFileSystem();
		if (fileSystem != nullptr)
		{
			m_IconsId = static_cast<IconPass*>(m_Renderer->AddPassHook(
				Basalt::PassHookPoint::AfterPrepass, std::make_unique<IconPass>(IconPass::Target::EntityId, *fileSystem)));
		}
		// Section 6.12.4's grid runs after the frame's post chain too, over the image
		// the user sees. Section 6.6.1 names the three editor hooks at this point in
		// this order -- grid, icons, outline -- and hooks at one point run in insertion
		// order, so the grid is registered before the outline.
		m_Grid = static_cast<ViewportGridPass*>(
			m_Renderer->AddPassHook(Basalt::PassHookPoint::AfterTonemap, std::make_unique<ViewportGridPass>()));
		if (fileSystem != nullptr)
		{
			m_IconsVisible = static_cast<IconPass*>(m_Renderer->AddPassHook(
				Basalt::PassHookPoint::AfterTonemap, std::make_unique<IconPass>(IconPass::Target::Frame, *fileSystem)));
		}
		m_Outline = static_cast<SelectionOutlinePass*>(
			m_Renderer->AddPassHook(Basalt::PassHookPoint::AfterTonemap, std::make_unique<SelectionOutlinePass>()));
		// The Lua `Debug` module (09-Scripting.md section 9.6.17) draws through the
		// frame's debug renderer, which the Renderer facade exposes so the module can
		// reach it without the engine depending on the view. Register it for as long as
		// this viewport lives; the next viewport to initialise replaces it.
		Basalt::Renderer::SetDebugRenderer(&m_Renderer->GetDebug());
		// The Lua `UI` module (09-Scripting.md section 9.6.16) draws through the frame's
		// overlay renderer, for the same reason.
		Basalt::Renderer::SetOverlayRenderer(&m_Renderer->GetOverlay());
		return true;
	}

	nvrhi::ITexture* ViewportPanel::GetImage() const
	{
		return m_Renderer != nullptr ? m_Renderer->GetOutput() : nullptr;
	}

	void ViewportPanel::SetImageSize(uint32_t width, uint32_t height)
	{
		m_MeasuredWidth = std::max(1u, width);
		m_MeasuredHeight = std::max(1u, height);
	}

	bool ViewportPanel::EditorVisualsVisible(const EditorContext& context, const bool overlays)
	{
		if (!overlays) return false;
		return !context.IsPlaying() || context.GetSettings().ShowEditorOverlaysInPlay;
	}

	void ViewportPanel::ApplyProjectRendering(EditorContext& context)
	{
		const Project* project = context.GetActiveProject();
		if (project == nullptr || m_Renderer == nullptr) return;

		// 10-Editor.md section 10.2.2's `Settings.Rendering`, read through the one reader
		// so the panel and an exported game agree on what a project asked for.
		const RenderingProjectSettings settings = ReadRenderingSettings(project->GetFile());

		if (m_Renderer->GetQuality() != settings.Quality) m_Renderer->SetQuality(settings.Quality);

		// VSync is the window's state, and section 6.2.6's device notices it has moved and
		// recreates the swapchain at the next BeginFrame. A test's context may carry no
		// window at all, which is not an error: there is nothing to present to.
		if (Window* window = context.GetWindow(); window != nullptr && window->IsVSync() != settings.VSync)
		{
			window->SetVSync(settings.VSync);
		}
	}

	bool ViewportPanel::BuildView(EditorContext& context, uint32_t width, uint32_t height, Basalt::DebugViewMode debugView,
		const bool overlays, const CaptureCamera camera, const Basalt::Entity cameraEntity, Basalt::RenderScene& out)
	{
		// Section 10.1.2's GetActiveScene: the runtime scene while playing, the edit
		// scene otherwise, so a play session shows what the game sees.
		Scene* scene = context.GetActiveScene();
		EditorAssetManager* assets = context.GetAssetManager();
		if (scene == nullptr || assets == nullptr) return false;

		m_Renderer->SetOutputSize(width, height);
		ApplyProjectRendering(context);
		// The camera projects with the target's aspect, so a panel that is dragged wider
		// does not stretch the view.
		context.GetCamera().SetViewportSize(width, height);

		scene->BuildRenderScene(out, assets, width, height);
		out.DebugView = debugView;
		out.Camera.AspectRatio = height == 0 ? 1.0f : static_cast<float>(width) / static_cast<float>(height);

		// Section 10.3.1: in Edit, and in play mode with Simulate on, the viewport
		// renders with the editor camera. Without Simulate it renders with the scene's
		// primary camera, which BuildRenderScene has already put into out.
		const bool editorCamera = camera == CaptureCamera::Editor ||
			(camera == CaptureCamera::Panel && (!context.IsPlaying() || context.GetPlayOptions().Simulate));
		if (camera == CaptureCamera::Entity)
		{
			// Section 11.4.12's named camera. An entity with no camera keeps the scene's,
			// which is what SetRenderCamera refuses to change.
			scene->SetRenderCamera(out, cameraEntity);
		}
		else if (editorCamera)
		{
			EditorCamera& view = context.GetCamera();
			out.Camera.View = view.GetViewMatrix();
			out.Camera.Projection = view.GetProjectionMatrix();
			out.Camera.Position = view.GetPosition();
			out.Camera.Forward = view.GetForward();
			out.Camera.IsOrthographic = false;
			out.Camera.VerticalFov = view.GetSettings().FieldOfView * 0.017453292519943295f;
			out.Camera.NearClip = view.GetSettings().NearClip;
			out.Camera.FarClip = view.GetSettings().FarClip;
		}

		// Section 20.8.3: what the edit view does with the frame's exposure. It has to
		// be here, after the scene and the camera are settled and before the frame is
		// recorded, because the number a Locked view holds is a property of this view.
		ApplyExposureView(context, out);

		// Section 10.3's View menu and section 10.7.1's toggles: the passes are the
		// renderer's, so the panel is what applies the setting every frame. A capture
		// without overlays asks for the scene alone, and the next frame puts the
		// settings back. Section 10.3.1's play-mode gate sits in front of both.
		const bool showOverlays = EditorVisualsVisible(context, overlays) && context.GetSettings().ShowGrid;
		const bool showIcons = EditorVisualsVisible(context, overlays) && context.GetSettings().ShowIcons;
		if (m_Grid != nullptr) m_Grid->SetVisible(showOverlays);
		if (m_IconsId != nullptr) m_IconsId->SetVisible(showIcons);
		if (m_IconsVisible != nullptr) m_IconsVisible->SetVisible(showIcons);

		// Section 6.12.4: the icons are collected before the frame that draws them, both
		// because their size follows the camera just set above and because the pick ids
		// they append are the ones this frame's readback resolves against.
		if (m_IconsId != nullptr)
		{
			m_IconsId->Update(*scene, out);
		}
		if (m_IconsVisible != nullptr)
		{
			m_IconsVisible->Update(*scene, out);
		}

		// Section 6.12.3: the outline's mask is built from the selection and the scene's
		// hierarchy before the frame that will draw it.
		if (m_Outline != nullptr)
		{
			m_Outline->SetVisible(EditorVisualsVisible(context, overlays));
			m_Outline->Update(*scene, out, context.GetSelection());
		}

		// Section 6.12.4: the editor's debug visualisation -- collider wireframes, light
		// ranges, directional arrows, selected camera frustums and audio ranges -- drawn
		// through the frame's debug renderer. The panel owns the debug renderer (it is the
		// SceneRenderer's), and Collect rebuilds the gizmos every frame.
		if (EditorVisualsVisible(context, overlays))
		{
			EditorDebugDrawOptions debugOptions;
			debugOptions.ShowAllColliders = context.GetSettings().ShowColliders;
			debugOptions.AspectRatio = out.Camera.AspectRatio;
			// A MeshCollider's wireframe is its mesh's edges, so Collect reads the mesh
			// through the project's asset manager.
			debugOptions.Assets = context.GetAssetManager();
			EditorDebugDraw::Collect(*scene, m_Renderer->GetDebug(), context.GetSelection(), debugOptions);
		}
		return true;
	}

	bool ViewportPanel::ReadOutput(EditorContext& context, std::vector<uint8_t>& pixels)
	{
		Basalt::GraphicsDevice* device = context.GetDevice();
		nvrhi::ITexture* output = m_Renderer->GetOutput();
		if (device == nullptr || output == nullptr) return false;

		const uint32_t width = m_Renderer->GetOutputWidth();
		const uint32_t height = m_Renderer->GetOutputHeight();
		if (width == 0 || height == 0) return false;

		nvrhi::TextureDesc description;
		description.setDebugName("ViewportCaptureReadback");
		description.setWidth(width);
		description.setHeight(height);
		description.setFormat(nvrhi::Format::RGBA8_UNORM);
		// A ref-counted handle, so the copy is released when this returns.
		const nvrhi::StagingTextureHandle staging = device->GetDevice()->createStagingTexture(description, nvrhi::CpuAccessMode::Read);
		if (staging == nullptr) return false;

		// The copy of this frame's output, on a command list of its own: the render above
		// executed its own list, so both submissions ride the same queue in order and the
		// copy sees the frame. This list has never seen the output, so it says what state
		// the output pass leaves it in (06-Renderer.md section 6.6.9).
		const nvrhi::CommandListHandle commandList = device->GetDevice()->createCommandList();
		if (commandList == nullptr) return false;
		commandList->open();
		commandList->beginTrackingTextureState(output, nvrhi::TextureSubresourceSet(), nvrhi::ResourceStates::Common);
		commandList->copyTexture(staging, nvrhi::TextureSlice(), output, nvrhi::TextureSlice());
		commandList->close();
		device->GetDevice()->executeCommandList(commandList);
		device->GetDevice()->waitForIdle();

		size_t rowPitch = 0;
		void* mapped = device->GetDevice()->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		if (mapped == nullptr)
		{
			return false;
		}

		pixels.resize(static_cast<size_t>(width) * height * 4);
		const uint8_t* source = static_cast<const uint8_t*>(mapped);
		for (uint32_t row = 0; row < height; ++row)
		{
			std::memcpy(&pixels[static_cast<size_t>(row) * width * 4], source + row * rowPitch, static_cast<size_t>(width) * 4);
		}
		// The output pass stores luminance in alpha (06-Renderer.md section 6.6.9), which
		// is the exposure the post chain used. A PNG of the viewport is an opaque picture.
		for (size_t offset = 3; offset < pixels.size(); offset += 4)
		{
			pixels[offset] = 255;
		}
		device->GetDevice()->unmapStagingTexture(staging);
		return true;
	}

	void ViewportPanel::RenderGameView(EditorContext& context, uint32_t width, uint32_t height)
	{
		if (!EnsureRenderer(context)) return;
		if (width == 0 || height == 0) return;

		// The panel's own frame put back before returning, as a capture does: the size
		// this call used is the benchmark's, not something the operator asked to see.
		const uint32_t panelWidth = std::max(1u, m_MeasuredWidth);
		const uint32_t panelHeight = std::max(1u, m_MeasuredHeight);

		Basalt::RenderScene renderScene;
		// The editor's overlays are not part of what a benchmark measures -- they are
		// the editor drawing itself, and the run is measuring the game.
		if (!BuildView(context, width, height, m_DebugView, false, CaptureCamera::Panel, {}, renderScene)) return;

		m_Renderer->PreserveOverlayForNextRender();
		m_Renderer->Render(renderScene);

		if (m_Renderer != nullptr) m_Renderer->SetOutputSize(panelWidth, panelHeight);
		context.GetCamera().SetViewportSize(panelWidth, panelHeight);
	}

	std::optional<std::vector<uint8_t>> ViewportPanel::Capture(EditorContext& context, const ViewportCaptureSpecification& capture)
	{
		if (!EnsureRenderer(context)) return std::nullopt;

		// What the panel shows next frame, put back before returning: an operator who
		// asked for a 4096-pixel picture did not ask to see one for a frame.
		const uint32_t panelWidth = std::max(1u, m_MeasuredWidth);
		const uint32_t panelHeight = std::max(1u, m_MeasuredHeight);
		const Basalt::DebugViewMode viewBefore = m_DebugView;

		Basalt::RenderScene renderScene;
		if (!BuildView(context, capture.Width, capture.Height, capture.DebugView, capture.Overlays, capture.Camera, capture.CameraEntity,
				renderScene))
		{
			return std::nullopt;
		}

		// The game's own UI: scripts submit it to the overlay renderer during the frame
		// that just ran, and this capture renders between frames, so the list has to
		// survive into this render rather than be begun empty over it (section 6.13.3).
		// The `Overlays` flag is the editor's grid and icons, not the game's HUD.
		m_Renderer->PreserveOverlayForNextRender();
		m_Renderer->Render(renderScene);
		std::vector<uint8_t> pixels;
		const bool read = ReadOutput(context, pixels);

		// Back to the panel's own frame, whether the capture worked or not.
		m_DebugView = viewBefore;
		if (m_Renderer != nullptr) m_Renderer->SetOutputSize(panelWidth, panelHeight);
		context.GetCamera().SetViewportSize(panelWidth, panelHeight);

		if (!read)
		{
			BS_CORE_WARN_TAG("Editor", "the viewport capture of {}x{} could not be read back", capture.Width, capture.Height);
			return std::nullopt;
		}
		return pixels;
	}

	std::optional<Basalt::UUID> ViewportPanel::Pick(EditorContext& context, const ViewportPickSpecification& pick)
	{
		if (!EnsureRenderer(context) || m_Picker == nullptr) return std::nullopt;

		// The same deferral a capture makes: the panel renders at its own size again
		// before returning, whether the pick answered or not.
		const uint32_t panelWidth = std::max(1u, m_MeasuredWidth);
		const uint32_t panelHeight = std::max(1u, m_MeasuredHeight);

		// No overlays: the entity ID buffer is what the answer comes out of, and the grid
		// and the icons are drawn over the frame afterwards.
		Basalt::RenderScene renderScene;
		if (!BuildView(context, pick.Width, pick.Height, Basalt::DebugViewMode::Lit, /*overlays=*/false, pick.Camera, pick.CameraEntity,
				renderScene))
		{
			return std::nullopt;
		}

		// PickImmediate renders the frame itself, which is where the copy of the texel is
		// recorded (section 6.12.2), so there is no second render here.
		const Basalt::UUID entity = m_Picker->PickImmediate(*m_Renderer, renderScene, pick.X, pick.Y);

		if (m_Renderer != nullptr) m_Renderer->SetOutputSize(panelWidth, panelHeight);
		context.GetCamera().SetViewportSize(panelWidth, panelHeight);
		return entity;
	}

	void ViewportPanel::BeginOverlayFrame(EditorContext& context, const float contentScale)
	{
		// Section 6.13.4: the overlay speaks logical pixels and the display's scale is
		// what turns them into framebuffer pixels, exactly as the runtime's GameLayer
		// sets it before the session runs.
		if (!EnsureRenderer(context)) return;
		m_Renderer->GetOverlay().SetContentScale(contentScale > 0.0f ? contentScale : 1.0f);
		m_Renderer->BeginOverlayFrame();
	}

	void ViewportPanel::RenderView(EditorContext& context)
	{
		if (!EnsureRenderer(context)) return;

		// The size the panel measured, which is last frame's: section 10.3.1 defers a
		// resize to the next frame, and a target being recreated is not one to read.
		const uint32_t width = std::max(1u, m_MeasuredWidth);
		const uint32_t height = std::max(1u, m_MeasuredHeight);

		Basalt::RenderScene renderScene;
		if (!BuildView(context, width, height, m_DebugView, /*overlays=*/true, CaptureCamera::Panel, /*cameraEntity=*/{}, renderScene))
		{
			return;
		}

		m_Renderer->Render(renderScene);

		// Section 6.12.2: the pick a click asked for is polled once per frame, here where
		// the frame it belongs to has just been rendered.
		PollPick(context);
	}

	void ViewportPanel::OnImGuiRender(EditorContext& context)
	{
		// A size of its own: the viewport is the panel a user looks at, and left to
		// itself ImGui would fit it to its content, which is one toolbar row until the
		// scene image arrives.
		ImGui::SetNextWindowSize(ImVec2(640.0f, 420.0f), ImGuiCond_FirstUseEver);
		if (!ImGui::Begin(kViewportWindowName.data()))
		{
			// Collapsed: the camera still needs the panel's size for its aspect, and
			// the render still runs so the image is ready when it is opened again.
			m_PointerOver = false;
			ImGui::End();
			return;
		}

		// The image fills the window: section 20.8.1's toolbar is an overlay on its top edge
		// rather than a row above it, so the window has no padding of its own.
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

		// The game view's focus for this frame, decided inside the window because that
		// is the only place ImGui::IsWindowHovered has a window to compare against.
		m_PointerOver = ImGui::IsWindowHovered(ImGuiHoveredFlags_None);

		// The image first and the toolbar over it: the strip is drawn into the same list as
		// the image, so the order the two are submitted is the order they are drawn.
		DrawImage(context);
		DrawToolbar(context);

		// The pointer over the strip belongs to the strip. Without this the camera would
		// fly while a slider in the strip is being dragged, because the strip is the top of
		// the window the camera is listening to.
		if (m_PointerOver && m_ImageWidth > 0.0f && m_ImageHeight > 0.0f)
		{
			const ImVec2 topLeft{ m_ImageX, m_ImageY };
			m_PointerOver = !ImGui::IsMouseHoveringRect(topLeft, ImVec2{ m_ImageX + m_ImageWidth, m_ImageY + ToolbarOverlayHeight() });
		}

		UpdateCamera(context);
		// Section 10.3.1's play-mode gate: the stats overlay and the transform gizmo are
		// the editor's, not the game's, so a running session hides both.
		if (EditorVisualsVisible(context, /*overlays=*/true))
		{
			DrawStatsOverlay();
			DrawGizmo(context);
		}
		else
		{
			// A drag that was under way when the session started is over: the entity it
			// was moving belongs to the edit scene, and the running game has its own copy.
			m_DragActive = false;
			m_DragTargets.clear();
			m_DragStartWorlds.clear();
		}

		ImGui::PopStyleVar();
		ImGui::End();
	}

	// One icon button of the viewport toolbar, with the word as the fallback for a run with
	// no icon mapping. Both paths live in EditorIcons::Button now, so the main toolbar's
	// buttons fall back the same way.
	bool ViewportPanel::ToolButton(
		EditorContext& context, const char* id, UiIcon icon, const char* word, const EditorTooltip& tooltip, EditorIcons::ButtonState state)
	{
		return context.GetIcons().Button(id, icon, tooltip, ToolbarIconSize, state, word);
	}

	void ViewportPanel::GroupGap()
	{
		// Section 20.2's `space.3` between the groups of a toolbar. The theme's `space.2`
		// separates the items of one group, so a group with only the item spacing between
		// its last button and the next group's first reads as one more button rather than
		// as the end of a group.
		ImGui::SameLine();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + kGroupGap - ImGui::GetStyle().ItemInnerSpacing.x);
	}

	void ViewportPanel::DrawToolbar(EditorContext& context)
	{
		// Section 20.8.1: `size.toolbar` high, overlaid on the top edge of the image rather
		// than above it, on `bg.surface` at 85% so the scene shows through its own controls.
		//
		// The strip is the viewport window's own draw list rather than a child window. A
		// child would be clipped to the panel like everything else, but it also goes through
		// the window manager's active-and-visible test, and a strip pinned to the top edge of
		// a docked panel is exactly the case that test drops. Appending to the list the image
		// was drawn into is what puts it in front of the image: the commands run in order.
		//
		// The transport is not here. Section 20.4.1 moved Play, Pause and Step to the main
		// toolbar, where they stay visible when this panel is undocked or closed.
		//
		// The strip is anchored to where the image is, because that is what it is an overlay
		// on: not the window's position and not the cursor's start, either of which a docked
		// panel has a tab bar above, and a strip pinned to either lands on the tab.
		if (m_ImageWidth <= 0.0f) return;

		const ImVec2 topLeft{ m_ImageX, m_ImageY };
		const float height = ToolbarOverlayHeight();
		const ImVec2 bottomRight{ m_ImageX + m_ImageWidth, m_ImageY + height };

		ImDrawList& list = *ImGui::GetWindowDrawList();
		list.AddRectFilled(topLeft, bottomRight, ImGui::GetColorU32(Ui::Colour(Ui::BgSurface, 0.85f)));
		// The rule section 20.9's panel toolbars carry, on `line`.
		list.AddLine(ImVec2{ topLeft.x, bottomRight.y - 1.0f }, ImVec2{ bottomRight.x, bottomRight.y - 1.0f },
			ImGui::GetColorU32(Ui::Colour(Ui::Line)));

		ImGui::SetCursorScreenPos(
			ImVec2{ topLeft.x + Ui::Space2, topLeft.y + std::max(0.0f, (height - EditorIcons::ButtonSize(ToolbarIconSize).y) * 0.5f) });
		DrawToolGroup(context);
		DrawSpaceGroup(context);
		DrawViewGroup(context);
	}

	void ViewportPanel::DrawToolGroup(EditorContext& context)
	{
		// Section 10.3.1's gizmo modes and section 20.8.1's Tool group: one glyph button
		// each, the selected one filled. They were four radio buttons, which is four words
		// and four circles for a choice the glyph already states. This is the group the
		// section says never collapses, because a viewport with no gizmo mode cannot be
		// edited at all.
		struct GizmoButton
		{
			const char* Id;
			const char* Word;
			EditorTooltip Tooltip;
			UiIcon Icon;
			GizmoMode Mode;
		};
		static const GizmoButton GizmoButtons[] = {
			// 20-EditorUX.md section 20.3's table calls the no-gizmo button Select: with no
			// gizmo the viewport is selecting. `x` is the close icon and belongs to nothing here.
			{ "##gizmo-none",      "None",      { "No gizmo", "Q", {} },  UiIcon::Select,    GizmoMode::None      },
			{ "##gizmo-translate", "Translate", { "Translate", "W", {} }, UiIcon::Translate, GizmoMode::Translate },
			{ "##gizmo-rotate",    "Rotate",    { "Rotate", "E", {} },    UiIcon::Rotate,    GizmoMode::Rotate    },
			{ "##gizmo-scale",     "Scale",     { "Scale", "R", {} },     UiIcon::Scale,     GizmoMode::Scale     },
		};
		for (const GizmoButton& button : GizmoButtons)
		{
			if (ToolButton(context, button.Id, button.Icon, button.Word, button.Tooltip,
					context.GetGizmo().Mode == button.Mode ? EditorIcons::ButtonState::On : EditorIcons::ButtonState::Normal))
			{
				context.GetGizmo().Mode = button.Mode;
			}
			ImGui::SameLine();
		}
	}

	void ViewportPanel::DrawSpaceGroup(EditorContext& context)
	{
		// Section 20.8.1's Space and snap group. Local and World were a pair of radio
		// buttons spelling both words out; the section wants one toggle whose icon says which
		// space is current, which leaves the strip room for the groups behind it.
		GroupGap();
		const bool local = context.GetGizmo().LocalSpace;
		if (ToolButton(context, "##space", local ? UiIcon::Axis : UiIcon::Globe, local ? "Local" : "World",
				EditorTooltip{ local ? "Local space" : "World space", "T",
					local ? "Moves and turns are along the entity's own axes" : "Moves and turns are along the world's axes" }))
		{
			context.GetGizmo().LocalSpace = !local;
		}

		// Snap keeps its toggle, and the three values move into the popover the chevron
		// beside it opens. They took a line of their own before, which on a docked viewport
		// pushed the camera speed and the debug view down into the image.
		ImGui::SameLine();
		const bool snapping = context.GetGizmo().SnapEnabled;
		if (ToolButton(context, "##snap", UiIcon::Magnet, "Snap",
				EditorTooltip{ "Snapping", {}, snapping ? "On: the gizmo steps by the snap values" : "Off: the gizmo moves freely" },
				snapping ? EditorIcons::ButtonState::On : EditorIcons::ButtonState::Normal))
		{
			context.GetGizmo().SnapEnabled = !snapping;
		}
		GroupGap();
		if (ToolButton(context, "##snapValues", UiIcon::ChevronDown, "Snap values",
				EditorTooltip{ "Snap values", {}, { "The steps the gizmo takes while snapping is on" } }))
		{
			ImGui::OpenPopup("##snapValuesPopup");
		}
		ImGui::SameLine();
		if (ImGui::BeginPopup("##snapValuesPopup"))
		{
			// Section 10.3.1's three fields, with the table's ranges. Holding Ctrl inverts
			// the toggle while dragging (section 10.3.12), which the gizmo applies when it
			// arrives.
			//
			// The name is a Text of its own on the same line rather than the DragFloat's label:
			// in a pop-up that sizes itself to its content, a labelled field left the frame at
			// the pop-up's left edge and the name somewhere further along the row.
			ImGui::PushItemWidth(120.0f);
			ImGui::Text("Translate");
			ImGui::SameLine();
			ImGui::DragFloat("##snapTranslate", &context.GetGizmo().TranslateSnap, 0.01f, 0.001f, 100.0f, "%.3f m");
			ImGui::Text("Rotate");
			ImGui::SameLine();
			ImGui::DragFloat("##snapRotate", &context.GetGizmo().RotateSnap, 0.1f, 0.1f, 180.0f, "%.1f deg");
			ImGui::Text("Scale");
			ImGui::SameLine();
			ImGui::DragFloat("##snapScale", &context.GetGizmo().ScaleSnap, 0.001f, 0.001f, 10.0f, "%.3f");
			ImGui::PopItemWidth();
			ImGui::EndPopup();
		}
	}

	void ViewportPanel::DrawFlySpeedSlider(EditorContext& context)
	{
		// Section 20.8.1's camera speed: the slider and the value it is set to. Logarithmic
		// over 0.1-200 m/s, which is Dear ImGui's own flag rather than a mapping the panel
		// keeps.
		EditorCamera& camera = context.GetCamera();
		float speed = camera.GetSettings().FlySpeed;
		ImGui::Text("%.1f m/s", speed);
		// A width of its own rather than the pop-up's: the pop-up sizes itself to its
		// content, so a slider asked for "the rest of the row" gets the width of the value
		// above it, which is no room at all to drag a logarithmic 0.1-200 m/s.
		ImGui::SetNextItemWidth(kFlySpeedWidth);
		if (ImGui::SliderFloat("##flySpeed", &speed, MinFlySpeed, MaxFlySpeed, "%.1f m/s",
				ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_NoRoundToFormat))
		{
			EditorCameraSettings settings = camera.GetSettings();
			settings.FlySpeed = speed;
			camera.SetSettings(settings);
		}
	}

	void ViewportPanel::DrawViewGroup(EditorContext& context)
	{
		// Section 20.8.1's View group, right-aligned. Section 20.8.1 also wants the groups to
		// collapse from the right into the overflow menu when the panel is too narrow; here
		// they collapse together, because measuring each one's width as it is drawn would put
		// the layout decision after the pixels. The Tool and Space groups stay.
		const float button = EditorIcons::ButtonSize(ToolbarIconSize).x;

		const bool inPlay = context.GetPlayState() != PlayState::Edit;
		// What the group would take on the row, and what it takes once it has collapsed.
		const float full = button * 4.0f + kDebugViewWidth + kExposureWidth + ImGui::GetStyle().ItemInnerSpacing.x * 6.0f +
			(inPlay ? button + ImGui::GetStyle().ItemInnerSpacing.x : 0.0f);
		const float minimal = button * 2.0f + ImGui::GetStyle().ItemInnerSpacing.x;
		// The right edge of the strip's content area. `GetContentRegionMax` is not part of
		// Dear ImGui's public API, so the edge comes from the window's own size less the
		// padding the strip was given.
		const float rightEdge = m_ImageX + m_ImageWidth - Ui::Space2;
		const float room = rightEdge - ImGui::GetCursorScreenPos().x - kGroupGap - ImGui::GetStyle().ItemInnerSpacing.x;
		const bool collapsed = room < full;
		const float needed = collapsed ? minimal : full;

		const float x = rightEdge - needed;
		ImGui::SameLine();
		ImGui::SetCursorScreenPos(ImVec2{ x, ImGui::GetCursorScreenPos().y });

		// Section 20.8.1's Camera speed.
		if (ToolButton(context, "##cameraSpeed", UiIcon::Gauge, "Camera speed",
				EditorTooltip{ "Camera speed", {}, { "How fast the fly camera moves, in metres per second" } }))
		{
			ImGui::OpenPopup("##cameraSpeedPopup");
		}
		ImGui::SameLine();
		if (ImGui::BeginPopup("##cameraSpeedPopup"))
		{
			DrawFlySpeedSlider(context);
			ImGui::EndPopup();
		}

		if (!collapsed)
		{
			// Section 10.3.1's Debug View combo: the renderer's own view names, with the
			// table's "AO" label for AmbientOcclusion.
			ImGui::SetNextItemWidth(kDebugViewWidth);
			if (ImGui::BeginCombo("##debugView", DebugViewLabel(m_DebugView)))
			{
				for (uint32_t mode = 0; mode <= static_cast<uint32_t>(DebugViewMode::Wireframe); ++mode)
				{
					const bool selected = static_cast<uint32_t>(m_DebugView) == mode;
					if (ImGui::Selectable(DebugViewLabel(static_cast<DebugViewMode>(mode)), selected))
					{
						m_DebugView = static_cast<DebugViewMode>(mode);
					}
					if (selected) ImGui::SetItemDefaultFocus();
				}
				ImGui::EndCombo();
			}
			ImGui::SameLine();

			DrawExposureControl(context);
			ImGui::SameLine();

			// The grid toggle. The View menu has the same checkbox; both write the one
			// setting, and `G` is the shortcut of section 10.3.12.
			const bool grid = context.GetSettings().ShowGrid;
			if (ToolButton(context, "##grid", UiIcon::Grid, "Grid",
					EditorTooltip{
						"Grid", "G", grid ? "On: the editor's ground grid is drawn" : "Off: the viewport shows the scene alone" },
					grid ? EditorIcons::ButtonState::On : EditorIcons::ButtonState::Normal))
			{
				context.GetSettings().ShowGrid = !grid;
			}
			ImGui::SameLine();
		}

		if (ToolButton(context, "##stats", UiIcon::Chart, "Stats", EditorTooltip{ "Renderer stats overlay", {}, {} },
				m_ShowStats ? EditorIcons::ButtonState::On : EditorIcons::ButtonState::Normal))
		{
			m_ShowStats = !m_ShowStats;
		}

		// Section 10.3.1's play-mode gate. The button is drawn only while a session runs,
		// which is the only state where pressing it changes anything.
		if (inPlay && !collapsed)
		{
			ImGui::SameLine();
			const bool shown = context.GetSettings().ShowEditorOverlaysInPlay;
			if (ToolButton(context, "##editorOverlays", UiIcon::Grid, "Editor overlays",
					EditorTooltip{ "Editor overlays in play", {},
						shown ? "On: grid, icons, outlines, collider wireframes and gizmo" : "Off: the viewport shows the game alone" },
					shown ? EditorIcons::ButtonState::On : EditorIcons::ButtonState::Normal))
			{
				context.GetSettings().ShowEditorOverlaysInPlay = !shown;
			}
			ImGui::SameLine();
		}

		// Section 20.8.1's overflow: what did not fit, and the three the section names.
		ImGui::SameLine();
		if (ToolButton(context, "##viewportOverflow", UiIcon::Ellipsis, "More", EditorTooltip{ "More viewport options", {}, {} }))
		{
			ImGui::OpenPopup("##viewportOverflowPopup");
		}
		ImGui::SameLine();
		if (ImGui::BeginPopup("##viewportOverflowPopup"))
		{
			if (collapsed)
			{
				if (ImGui::BeginMenu("Camera speed"))
				{
					DrawFlySpeedSlider(context);
					ImGui::EndMenu();
				}
				ImGui::BeginMenu("Debug view");
				for (uint32_t mode = 0; mode <= static_cast<uint32_t>(DebugViewMode::Wireframe); ++mode)
				{
					const auto candidate = static_cast<DebugViewMode>(mode);
					if (ImGui::MenuItem(DebugViewLabel(candidate), nullptr, static_cast<uint32_t>(m_DebugView) == mode))
					{
						m_DebugView = candidate;
					}
				}
				ImGui::EndMenu();
				ImGui::BeginMenu("Exposure");
				for (const ViewExposureMode candidate : { ViewExposureMode::Auto, ViewExposureMode::Locked })
				{
					const std::string name{ Reflection::EnumName(candidate) };
					if (ImGui::MenuItem(name.c_str(), nullptr, context.GetSettings().Viewport.Exposure == candidate))
					{
						context.GetSettings().Viewport.Exposure = candidate;
					}
				}
				ImGui::EndMenu();
				ImGui::Separator();
				bool grid = context.GetSettings().ShowGrid;
				if (ImGui::Checkbox("Grid", &grid)) context.GetSettings().ShowGrid = grid;
				ImGui::Separator();
			}
			// The same three the View menu of section 10.1.1 carries.
			bool showIcons = context.GetSettings().ShowIcons;
			if (ImGui::Checkbox("Show icons", &showIcons)) context.GetSettings().ShowIcons = showIcons;
			bool showColliders = context.GetSettings().ShowColliders;
			if (ImGui::Checkbox("Show colliders", &showColliders)) context.GetSettings().ShowColliders = showColliders;
			if (ImGui::MenuItem("Reset camera")) context.GetCamera().ResetView();
			ImGui::EndPopup();
		}
	}

	void ViewportPanel::DrawExposureControl(EditorContext& context)
	{
		// Section 20.8.3's Exposure control. It is words rather than a glyph because the
		// two modes are a choice the user has to be able to read at a glance -- the icon
		// table of 20.3 has no sun, and a glyph that meant "exposure" would have to be
		// hovered to be understood.
		const ViewExposureMode mode = context.GetSettings().Viewport.Exposure;
		// Section 20.8.3's right-aligned group. It does not pin itself: the View group of
		// section 20.8.1 measures every item and places the whole group against the right
		// edge, so a second item doing the same would fight the first.
		constexpr float width = kExposureWidth;
		ImGui::SetNextItemWidth(width);
		// The arrow is the Debug view combo's own style: a combo without one reads as a
		// label, and this is a choice the row's other combos also show as a choice.
		const bool opened = ImGui::BeginCombo("##exposure", mode == ViewExposureMode::Locked ? "Locked" : "Auto");
		if (!opened)
		{
			// The tooltip carries the reason the mode exists, which is the only place a
			// two-word control can say it.
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Edit-view exposure: %s\n%s", mode == ViewExposureMode::Locked ? "Locked" : "Auto",
					mode == ViewExposureMode::Locked ? "Held at the metered value; the camera no "
													   "longer re-meters the view"
													 : "The scene's own PostProcess, adapting as the game does");
			}
			return;
		}

		for (const ViewExposureMode candidate : { ViewExposureMode::Auto, ViewExposureMode::Locked })
		{
			const bool selected = mode == candidate;
			const std::string name{ Reflection::EnumName(candidate) };
			const bool picked = ImGui::Selectable(name.c_str(), selected);
			if (selected) ImGui::SetItemDefaultFocus();
			if (picked && candidate != mode) context.GetSettings().Viewport.Exposure = candidate;
		}

		// Section 20.8.3's EV offset, which only a locked view can use -- the slider says
		// so rather than being drawn as though it did something in Auto.
		ImGui::Separator();
		// Both are greyed while Auto, and a greyed control that cannot be hovered cannot
		// explain itself, so the hover asks for the disabled item too (20.6.2).
		const bool locked = mode == ViewExposureMode::Locked;
		ImGui::BeginDisabled(!locked);
		ImGui::Text("EV offset");
		float offset = context.GetSettings().Viewport.ExposureEvOffset;
		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::SliderFloat("##exposureEv", &offset, -5.0f, 5.0f, "%+.1f EV"))
		{
			context.GetSettings().Viewport.ExposureEvOffset = offset;
		}
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			EditorTooltips::Open(EditorTooltip{ "EV offset", {}, locked ? std::string_view{} : "Only while the exposure is Locked." });
		}
		if (ImGui::Button("Re-meter")) RequestExposureRemeter();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			EditorTooltips::Open(
				EditorTooltip{ "Meter the scene again", {}, locked ? std::string_view{} : "Only while the exposure is Locked." });
		}
		ImGui::EndDisabled();
		ImGui::EndCombo();
	}

	ViewportInputGate RouteViewportInput(const bool viewportHovered, const bool focused, const bool wantTextInput)
	{
		// Section 10.1.1 step 4's third condition: the viewport has no text field of its
		// own, so a text input that is active anywhere else belongs to another panel, and
		// typing there must not fly the camera.
		const bool anotherFieldIsTyping = wantTextInput && !focused;
		const bool overViewport = viewportHovered && !anotherFieldIsTyping;

		ViewportInputGate gate;
		gate.Camera = (viewportHovered || focused) && !anotherFieldIsTyping;
		gate.Pointer = overViewport;
		gate.Wheel = overViewport;
		return gate;
	}

	void ViewportPanel::UpdateCamera(EditorContext& context)
	{
		EditorCamera& camera = context.GetCamera();

		// m_PointerOver is this panel's own hover state, measured just above. Asking ImGui
		// for `AnyWindow` here instead let every panel hand its mouse gestures to the
		// viewport: scrolling the console dollied the camera, and dragging a hierarchy row
		// orbited the view.
		const ViewportInputGate gate = RouteViewportInput(m_PointerOver, ImGui::IsWindowFocused(), ImGui::GetIO().WantTextInput);
		const bool active = gate.Camera;

		// Section 10.3.1's orientation gizmo takes the mouse before the camera does:
		// dragging its disc orbits the view and clicking one of its ends snaps to that
		// axis, and neither is something the camera's own input would do. The rectangle it
		// hit-tests against is last frame's, which is where the image was drawn.
		// Section 10.3.1's play-mode gate covers the tripod as well: it is the editor's,
		// and a gizmo that is not drawn must not take the frame's mouse either.
		const bool gizmoTookInput = active && EditorVisualsVisible(context, /*overlays=*/true) && UpdateOrientationGizmo(context);

		ViewportInput input;
		if (active && !gizmoTookInput)
		{
			input.RightMouse = gate.Pointer && ImGui::IsMouseDown(ImGuiMouseButton_Right);
			input.LeftMouse = gate.Pointer && ImGui::IsMouseDown(ImGuiMouseButton_Left);
			input.MiddleMouse = gate.Pointer && ImGui::IsMouseDown(ImGuiMouseButton_Middle);
			input.Alt = IsAltDown();
			input.Shift = IsShiftDown();

			input.MouseDelta = gate.Pointer ? glm::vec2(ImGui::GetIO().MouseDelta.x, ImGui::GetIO().MouseDelta.y) : glm::vec2(0.0f, 0.0f);

			// Section 10.3.13 counts notches; ImGui's wheel is one per notch on a wheel
			// and a fraction on a trackpad, which the camera scales the same way. Only
			// while the pointer is over the image: ImGui delivers the wheel to the focused
			// window from anywhere, and a viewport that zooms while the user scrolls the
			// console is a viewport that has stolen the gesture.
			input.WheelNotches = gate.Wheel ? ImGui::GetIO().MouseWheel : 0.0f;

			input.Forward = ImGui::IsKeyDown(ImGuiKey_W);
			input.Backward = ImGui::IsKeyDown(ImGuiKey_S);
			input.StrafeLeft = ImGui::IsKeyDown(ImGuiKey_A);
			input.StrafeRight = ImGui::IsKeyDown(ImGuiKey_D);
			input.MoveUp = ImGui::IsKeyDown(ImGuiKey_E);
			input.MoveDown = ImGui::IsKeyDown(ImGuiKey_Q);

			// Section 10.3.12: Q/W/E/R pick the gizmo mode and T toggles the space, and
			// none of them applies while flying.
			if (!input.RightMouse)
			{
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::Q))) context.GetGizmo().Mode = GizmoMode::None;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::W))) context.GetGizmo().Mode = GizmoMode::Translate;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::E))) context.GetGizmo().Mode = GizmoMode::Rotate;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::R))) context.GetGizmo().Mode = GizmoMode::Scale;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::T))) context.GetGizmo().LocalSpace = !context.GetGizmo().LocalSpace;
			}

			// Section 10.3.12: G toggles the grid, and it works whether or not the camera
			// is flying. Nothing applies while a text field is taking the keys.
			if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ToImGuiKey(KeyCode::G)))
			{
				context.GetSettings().ShowGrid = !context.GetSettings().ShowGrid;
			}
		}

		camera.OnUpdate(Basalt::Timestep(ImGui::GetIO().DeltaTime), input);
	}

	// Section 20.8.2's view badge: what the image is showing that the game is not, over the
	// image's top-left corner and under the toolbar strip of section 20.8.1.
	//
	// The plate is drawn with the window's draw list, like the stats overlay and the strip:
	// it sits on pixels the panel does not lay out, and it has to be in front of the image,
	// which is what appending to the list the image went into means. The click is an
	// invisible button of exactly the same rectangle, so the hover and hold states of
	// section 20.5, the keyboard and the tooltip are Dear ImGui's rather than a second
	// implementation of them beside the draw list.
	void ViewportPanel::DrawViewBadges(EditorContext& context)
	{
		m_ViewBadgeTookInput = false;
		m_ViewBadgeBottom = m_ImageY + ToolbarOverlayHeight() + OverlayMargin;
		if (m_ImageWidth <= 0.0f || m_ImageHeight <= 0.0f) return;

		ViewBadgeInputs inputs;
		// Section 20.8.2's "the view differs from the game's" is the test the rest of the
		// panel's editor visualisation already uses, for the same reason: over a running game
		// the debug view and the exposure are the game's, and a badge naming a view nobody is
		// looking at would be a lie.
		inputs.EditorVisuals = EditorVisualsVisible(context, /*overlays=*/true);
		inputs.DebugView = m_DebugView;
		inputs.Exposure = context.GetSettings().Viewport.Exposure;
		inputs.Simulating = context.IsPlaying() && context.GetPlayOptions().Simulate;
		const std::vector<ViewBadge> badges = BuildViewBadges(inputs);

		ImDrawList& list = *ImGui::GetWindowDrawList();
		// The cursor goes back where it was. The strip of section 20.8.1 is anchored to the
		// image rather than to the cursor, but the groups beside it are not, and a badge must
		// not be what decides where the toolbar starts.
		const ImVec2 cursor = ImGui::GetCursorScreenPos();
		constexpr float padY = OverlayPadding * 0.5f;
		float y = m_ViewBadgeBottom;

		for (size_t index = 0; index < badges.size(); ++index)
		{
			const ViewBadge& badge = badges[index];
			const ImVec2 textSize = ImGui::CalcTextSize(badge.Text.c_str());
			const ImVec2 min{ m_ImageX + OverlayMargin, y };
			const ImVec2 max{ min.x + textSize.x + OverlayPadding * 2.0f, min.y + textSize.y + padY * 2.0f };

			ImGui::PushID(static_cast<int>(index));
			ImGui::SetCursorScreenPos(min);
			ImGui::InvisibleButton("##viewBadge", max - min);
			const bool hovered = badge.ResetsSetting && ImGui::IsItemHovered();
			const bool clicked = badge.ResetsSetting && ImGui::IsItemClicked(ImGuiMouseButton_Left);
			const bool held = ImGui::IsItemActive();
			ImGui::PopID();

			const ViewBadgeState state = held ? ViewBadgeState::Held : (hovered ? ViewBadgeState::Hovered : ViewBadgeState::Idle);
			list.AddRectFilled(min, max, ImGui::GetColorU32(ViewBadgePlateColour(state)), (max.y - min.y) * 0.5f);
			list.AddText(min + ImVec2{ OverlayPadding, padY }, ImGui::GetColorU32(ViewBadgeTextColour()), badge.Text.c_str());
			if (hovered) ImGui::SetTooltip("Click to put this back");

			if (clicked)
			{
				m_ViewBadgeTookInput = true;
				switch (badge.Kind)
				{
					case ViewBadgeKind::DebugView:
						// The same write the Debug View combo and the overflow menu make.
						m_DebugView = Basalt::DebugViewMode::Lit;
						break;
					case ViewBadgeKind::Exposure:
						// Section 20.8.3's Auto, which is the scene's own exposure untouched.
						context.GetSettings().Viewport.Exposure = ViewExposureMode::Auto;
						break;
					case ViewBadgeKind::Simulating:
						// Not a setting, so there is nothing to put back: stopping the game
						// from a badge over the image would be a surprise.
						break;
				}
			}
			y = max.y + Ui::Space1;
		}

		// Where the stats overlay of section 20.8.2 goes, which is under the last badge or,
		// with no badges, under the toolbar.
		m_ViewBadgeBottom = y;
		ImGui::SetCursorScreenPos(cursor);
	}

	// Section 10.3.1's Stats overlay. Drawn with the window's draw list over the image's
	// top-left corner rather than with widgets: it sits on pixels, must not take the
	// pointer away from the camera, and must not push the panel's layout around.
	void ViewportPanel::DrawStatsOverlay()
	{
		if (!m_ShowStats || m_ImageWidth <= 0.0f || m_ImageHeight <= 0.0f) return;

		// The frame's CPU time, measured between two calls of this panel exactly as
		// section 10.3.8's panel measures its own.
		const auto now = std::chrono::steady_clock::now();
		if (m_HaveOverlayFrame)
		{
			m_OverlayCpuMs = std::chrono::duration<float, std::milli>(now - m_LastOverlayFrame).count();
		}
		m_LastOverlayFrame = now;
		m_HaveOverlayFrame = true;

		const SceneRenderer* renderer = GetSceneRenderer();
		if (renderer == nullptr) return;

		const std::string text = StatsOverlay::BuildText(renderer->GetStats(), m_OverlayCpuMs);
		ImDrawList& list = *ImGui::GetWindowDrawList();
		// Section 20.8.2 stacks the overlays down the top-left corner: the badges say what the
		// view is doing and the stats say how the frame went, so the stats go under the last
		// badge, which is where DrawViewBadges left the corner. The plate's left edge is the
		// same one the badges' are, so the two read as one column and not as two near misses;
		// the text is inset inside it by the same padding.
		const ImVec2 plate{ m_ImageX + OverlayMargin, m_ViewBadgeBottom + Ui::Space1 };
		const ImVec2 origin = plate + ImVec2{ OverlayPadding, OverlayPadding };
		const ImVec2 textSize = ImGui::CalcTextSize(text.c_str());
		list.AddRectFilled(plate, origin + textSize + ImVec2{ OverlayPadding, OverlayPadding },
			ImGui::GetColorU32(Ui::Colour(Ui::BgRaised, 0.85f)), Ui::ControlRounding);
		list.AddText(origin, ImGui::GetColorU32(Ui::Colour(Ui::TextPrimary)), text.c_str());
	}

	void ViewportPanel::ApplyExposureView(EditorContext& context, Basalt::RenderScene& out)
	{
		// Section 20.8.3. Auto is the scene's own `PostProcess`, untouched: that is the
		// "what you see is what you get" default of 20.1 principle 6. Locked asks the
		// renderer for Manual mode with numbers that reproduce the multiplier the scene
		// metered to, and holds them while the camera moves -- which is the whole point,
		// because an auto exposure that re-meters as the user turns the camera is an
		// exposure they cannot judge a light by.
		//
		// The lock is a view and not an edit: `out` is this frame's extracted copy, so
		// nothing is written to the scene's PostProcess component and nothing to undo.
		Scene* scene = context.GetActiveScene();
		if (scene != nullptr && scene != m_ExposureScene)
		{
			// A scene that just opened meters itself: its first frame snaps the auto
			// exposure (6.10.3's Reset), and holding the previous scene's number would
			// show the new one under somebody else's exposure.
			m_ExposureScene = scene;
			RequestExposureRemeter();
		}

		const ViewExposureMode mode = context.GetSettings().Viewport.Exposure;
		if (context.IsPlaying() || mode != ViewExposureMode::Locked)
		{
			// Auto keeps no held number: a lock asked for later meters again rather than
			// resuming one taken before a different scene or a different light rig.
			m_HaveLockedExposure = false;
			m_WasLocked = false;
			return;
		}

		if (!m_WasLocked)
		{
			m_WasLocked = true;
			// Section 20.8.3: choosing the mode meters the scene on screen.
			RequestExposureRemeter();
		}

		if (m_ExposureRemeterFrames > 0)
		{
			--m_ExposureRemeterFrames;
			if (m_ExposureRemeterFrames == 0 && m_Renderer != nullptr)
			{
				// The metering is the auto exposure's own result, read back two frames
				// later (6.15) -- the same number the frame is being displayed under.
				const float metered = m_Renderer->GetStats().Exposure;
				if (std::isfinite(metered) && metered > 0.0f)
				{
					m_LockedExposureLog2 = std::log2(metered);
					m_HaveLockedExposure = true;
				}
			}
		}
		if (!m_HaveLockedExposure) return;

		// Section 6.10.3 step 4's Manual mode computes `ExposureCompensation -
		// ManualExposure`. Zeroing the scene's compensation and putting the whole answer
		// into ManualExposure keeps the held number independent of it: a scene whose
		// compensation someone edits while the view is locked stays locked.
		out.PostProcess.Exposure = Basalt::ExposureMode::Manual;
		out.PostProcess.ExposureCompensation = 0.0f;
		out.PostProcess.ManualExposure = -(m_LockedExposureLog2 + context.GetSettings().Viewport.ExposureEvOffset);
	}

	void ViewportPanel::DrawImage(EditorContext& context)
	{
		nvrhi::ITexture* image = GetImage();
		ImGuiLayer* layer = context.GetImGuiLayer();
		ImGuiRendererNvrhi* backend = layer != nullptr ? layer->GetRenderer() : nullptr;

		const ImVec2 available = ImGui::GetContentRegionAvail();
		SetImageSize(static_cast<uint32_t>(std::max(1.0f, available.x)), static_cast<uint32_t>(std::max(1.0f, available.y)));

		// Section 11.3.1's content scale: physical pixels per logical one, which is what
		// a logical pixel costs on this display. It is measured while a frame is drawn
		// because only then is there a window to ask, and it is 1 in a headless editor
		// until then.
		if (layer != nullptr)
		{
			const glm::vec2 scale = layer->GetWindow().GetContentScale();
			if (scale.y > 0.0f)
			{
				context.SetContentScale(scale.y);
			}
		}

		if (image == nullptr || backend == nullptr)
		{
			ImGui::TextDisabled("No scene image");
			return;
		}

		// The scene renderer's last pass draws into its Output, and the editor never
		// presents it (06-Renderer.md section 6.14.1), so the texture ends the frame as
		// a render target -- which the ImGui backend has to be told before it samples
		// it as one.
		backend->DeclareTextureState(image, nvrhi::ResourceStates::RenderTarget);

		const ImTextureID id = backend->GetTextureID(image);
		if (static_cast<uintptr_t>(id) == 0)
		{
			ImGui::TextDisabled("The scene image is not uploaded");
			return;
		}

		ImGui::Image(id, available, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
		// Whether the cursor is over the image, read now: the badges of section 20.8.2 are
		// drawn over it below and are items in their own right, so the pick further down has
		// to ask about the image rather than about whichever item was submitted last.
		m_ImageItemHovered = ImGui::IsItemHovered();
		// The rectangle ImGuizmo hit-tests against (section 10.3.1's SetRect), measured
		// after the draw so the widget and the pixels agree on where the image is.
		const ImVec2 itemMin = ImGui::GetItemRectMin();
		const ImVec2 itemMax = ImGui::GetItemRectMax();
		m_ImageX = itemMin.x;
		m_ImageY = itemMin.y;
		m_ImageWidth = itemMax.x - itemMin.x;
		m_ImageHeight = itemMax.y - itemMin.y;

		// Section 10.3.1: the border is 2 px orange while playing, which is how a user
		// who left the game running notices. Drawn over the image, inside the panel.
		if (context.IsPlaying())
		{
			ImGui::GetWindowDrawList()->AddRect(itemMin, itemMax, ImGui::GetColorU32(ImVec4{ 1.0f, 0.55f, 0.0f, 1.0f }), 0.0f, 2.0f);
		}

		DrawViewBadges(context);

		// Section 10.3.1: a session without Simulate renders with the scene's primary
		// camera, and a scene that has none renders black -- which the renderer cannot
		// label, because the overlay pass of section 6.6.1 is the debug renderer's.
		if (context.IsPlaying() && !context.GetPlayOptions().Simulate)
		{
			Scene* scene = context.GetRuntimeScene().get();
			if (scene != nullptr && !scene->FindPrimaryCamera().IsValid())
			{
				ImDrawList& list = *ImGui::GetWindowDrawList();
				const ImVec2 centre{ itemMin.x + m_ImageWidth * 0.5f, itemMin.y + m_ImageHeight * 0.5f };
				const ImVec2 text = ImGui::CalcTextSize("No primary camera");
				list.AddText(ImVec2{ centre.x - text.x * 0.5f, centre.y - text.y * 0.5f },
					ImGui::GetColorU32(ImVec4{ 0.86f, 0.86f, 0.86f, 1.0f }), "No primary camera");
			}
		}

		// Section 6.12.2 and 10.3.12: a left click over the image picks the entity under
		// the cursor. The answer arrives two frames later, so all this frame does is ask
		// and remember how the click should combine with the selection.
		//
		// A click that lands on the gizmo belongs to the gizmo: ImGuizmo has already
		// taken it, and selecting again would fight the drag.
		if (m_ImageItemHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing() &&
			!m_GizmoTookInput && !m_ViewBadgeTookInput)
		{
			const ImVec2 mouse = ImGui::GetMousePos();
			const bool ctrl = IsCtrlDown();
			const bool shift = IsShiftDown();
			RequestPick(mouse.x - m_ImageX, mouse.y - m_ImageY, ctrl, shift);
		}

		if (EditorVisualsVisible(context, /*overlays=*/true)) DrawOrientationGizmo(context.GetCamera());
	}

	void ViewportPanel::DrawOrientationGizmo(const EditorCamera& camera)
	{
		if (m_ImageWidth <= 0.0f || m_ImageHeight <= 0.0f) return;

		const ViewAxisScreen axes = ProjectViewAxes(camera.GetYaw(), camera.GetPitch());
		const ImVec2 centre{ m_GizmoCentreX, m_GizmoCentreY };
		const glm::vec2 localCentre{ m_GizmoCentreX, m_GizmoCentreY };
		const ViewAxis every[3] = { ViewAxis::X, ViewAxis::Y, ViewAxis::Z };
		// The three colours a user has met in every other 3D tool: red across, green up,
		// blue along the depth.
		const ImU32 colors[3] = { IM_COL32(224, 82, 82, 255), IM_COL32(122, 205, 110, 255), IM_COL32(108, 152, 235, 255) };

		// Which end the cursor is on, so the one it would click is the one that lights up.
		ViewAxis hovered = ViewAxis::X;
		const ViewGizmoHit under = HitTestViewAxisGizmo(glm::vec2{ ImGui::GetMousePos().x, ImGui::GetMousePos().y }, localCentre,
			OrientationGizmoRadius, OrientationLabelRadius, axes, hovered);

		ImDrawList& list = *ImGui::GetWindowDrawList();
		// A dark disc behind the tripod, because the axes have to read against a bright
		// sky as well as against a dark scene.
		list.AddCircleFilled(centre, OrientationGizmoRadius + OrientationLabelRadius, IM_COL32(18, 18, 22, 165));

		for (const ViewAxis axis : every)
		{
			const int index = static_cast<int>(axis);
			const glm::vec2 end = ViewAxisEnd(localCentre, OrientationGizmoRadius, axes, axis);
			const ImVec2 endPoint{ end.x, end.y };
			const bool lit = under == ViewGizmoHit::Axis && hovered == axis;
			list.AddLine(centre, endPoint, lit ? IM_COL32(255, 255, 255, 255) : colors[index], lit ? 3.0f : 2.0f);
			list.AddCircleFilled(endPoint, OrientationLabelRadius, colors[index]);
			if (lit) list.AddCircle(endPoint, OrientationLabelRadius + 1.0f, IM_COL32(255, 255, 255, 255), 20, 2.0f);

			// The letter, centred in its disc. The default font's X, Y and Z are narrow
			// enough for the circle, which is why the label is a letter and not an icon.
			const char letter[2] = { static_cast<char>('X' + index), '\0' };
			const ImVec2 textSize = ImGui::CalcTextSize(letter);
			list.AddText(ImVec2{ end.x - textSize.x * 0.5f, end.y - textSize.y * 0.5f }, IM_COL32(20, 20, 24, 255), letter);
		}
		// The hub, so the tripod reads as one widget rather than three stray lines.
		list.AddCircleFilled(centre, 4.0f, IM_COL32(225, 225, 230, 255));
	}

	bool ViewportPanel::UpdateOrientationGizmo(EditorContext& context)
	{
		if (m_ImageWidth <= 0.0f || m_ImageHeight <= 0.0f)
		{
			m_OrbitDragging = false;
			m_GizmoTookInput = false;
			return false;
		}

		EditorCamera& camera = context.GetCamera();
		const ImVec2 mouse = ImGui::GetMousePos();
		// Below the toolbar for the same reason as the stats: the tripod lives in the
		// image's top-right corner, which is where the View group of section 20.8.1 is.
		const float margin = OrientationGizmoMargin + ToolbarOverlayHeight();
		const glm::vec2 imageLocal = ViewAxisGizmoCentre(glm::vec2{ m_ImageWidth, m_ImageHeight }, OrientationGizmoRadius, margin);
		m_GizmoCentreX = imageLocal.x + m_ImageX;
		m_GizmoCentreY = imageLocal.y + m_ImageY;

		// The cursor is in screen coordinates and so is the centre the widget was drawn
		// at, which is why the test goes through HitTestViewAxisGizmoAtScreen: measuring
		// it against the image-local centre hit-tested a gizmo one image origin up and to
		// the left of the one on screen, so dragging its disc or clicking an end did
		// nothing at all wherever the viewport sat inside the window.
		const ViewAxisScreen axes = ProjectViewAxes(camera.GetYaw(), camera.GetPitch());
		ViewAxis axis = ViewAxis::X;
		const ViewGizmoHit hit = HitTestViewAxisGizmoAtScreen(glm::vec2{ mouse.x, mouse.y }, glm::vec2{ m_ImageX, m_ImageY },
			glm::vec2{ m_ImageWidth, m_ImageHeight }, axes, OrientationGizmoRadius, OrientationLabelRadius, margin, axis);
		m_GizmoTookInput = hit != ViewGizmoHit::None;
		if (!m_GizmoTookInput)
		{
			m_OrbitDragging = false;
			return false;
		}

		const bool pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
		if (pressed && hit == ViewGizmoHit::Axis)
		{
			// A click on an end animates to that axis, turning about the point the user
			// was looking at rather than about the world.
			float yaw = 0.0f;
			float pitch = 0.0f;
			ViewForAxis(axis, camera.GetYaw(), yaw, pitch);
			camera.MoveTo(camera.GetFocalPoint(), pitch, yaw, camera.GetFocalDistance());
			m_OrbitDragging = false;
			return true;
		}

		if (pressed && hit == ViewGizmoHit::Orbit)
		{
			m_OrbitDragging = true;
			m_LastMouseX = mouse.x;
			m_LastMouseY = mouse.y;
			return true;
		}

		if (m_OrbitDragging)
		{
			if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			{
				m_OrbitDragging = false;
				return true;
			}
			// Immediate, like every other drag: the view follows the cursor one to one and
			// only the discrete moves animate.
			camera.OrbitBy(mouse.x - m_LastMouseX, mouse.y - m_LastMouseY);
			m_LastMouseX = mouse.x;
			m_LastMouseY = mouse.y;
		}
		return true;
	}

	void ViewportPanel::RequestPick(float imageX, float imageY, bool ctrl, bool shift)
	{
		if (m_Renderer == nullptr || m_Picker == nullptr || imageX < 0.0f || imageY < 0.0f)
		{
			return;
		}
		// Section 10.3.12: Ctrl adds, Shift toggles, and a click on its own replaces.
		m_PickMode = ctrl ? SelectionMode::Add : (shift ? SelectionMode::Toggle : SelectionMode::Replace);
		static_cast<void>(m_Picker->RequestPick(*m_Renderer, static_cast<uint32_t>(imageX), static_cast<uint32_t>(imageY)));
	}

	void ViewportPanel::PollPick(EditorContext& context)
	{
		if (m_Picker == nullptr)
		{
			return;
		}
		std::optional<UUID> answer = m_Picker->PollResult();
		if (!answer.has_value())
		{
			return;
		}
		if (answer->IsValid())
		{
			context.GetSelection().Select(*answer, m_PickMode);
			return;
		}
		// Section 6.12.2: the pixel was empty space, which clears the selection.
		context.GetSelection().Clear();
	}

	void ViewportPanel::DrawGizmo(EditorContext& context)
	{
		Basalt::Scene* scene = context.GetEditScene();
		const std::vector<UUID>& selection = context.GetSelection().GetAll();
		if (scene == nullptr || selection.empty() || context.GetGizmo().Mode == GizmoMode::None)
		{
			// Nothing to drag, so a drag that was under way is over and the next one
			// measures itself from the poses the scene holds now.
			m_DragActive = false;
			m_DragTargets.clear();
			m_DragStartWorlds.clear();
			return;
		}

		// ImGuizmo hit-tests the mouse against the rectangle it was given, so without
		// the image's rectangle there is nothing to hit and no gizmo to draw.
		if (m_ImageWidth <= 0.0f || m_ImageHeight <= 0.0f)
		{
			m_DragActive = false;
			m_DragTargets.clear();
			m_DragStartWorlds.clear();
			return;
		}

		Entity active = scene->FindEntityByUUID(selection.back());
		if (!active.IsValid() || !active.HasComponent<TransformComponent>())
		{
			return;
		}

		const EditorCamera& camera = context.GetCamera();
		const glm::mat4 view = camera.GetViewMatrix();
		// Section 10.3.1: the gizmo gets a conventional perspective, never the
		// renderer's reversed-Z matrix.
		const glm::mat4 projection = camera.GetGizmoProjection();

		const glm::mat4 world = scene->GetWorldTransform(active);

		float snap[3] = { 0.0f, 0.0f, 0.0f };
		const float* snapValues = nullptr;
		// Section 10.3.1: holding Ctrl inverts the Snap toggle while dragging.
		const bool snapping = context.GetGizmo().SnapEnabled != IsCtrlDown();
		if (snapping)
		{
			switch (context.GetGizmo().Mode)
			{
				case GizmoMode::Translate:
					snap[0] = context.GetGizmo().TranslateSnap;
					snap[1] = context.GetGizmo().TranslateSnap;
					snap[2] = context.GetGizmo().TranslateSnap;
					break;
				case GizmoMode::Rotate:
					snap[0] = context.GetGizmo().RotateSnap;
					break;
				case GizmoMode::Scale:
					snap[0] = context.GetGizmo().ScaleSnap;
					break;
				case GizmoMode::None:
					break;
			}
			snapValues = snap;
		}

		ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
		ImGuizmo::SetRect(m_ImageX, m_ImageY, m_ImageWidth, m_ImageHeight);

		ImGuizmo::OPERATION operation = ImGuizmo::OPERATION::TRANSLATE;
		switch (context.GetGizmo().Mode)
		{
			case GizmoMode::Translate:
				operation = ImGuizmo::OPERATION::TRANSLATE;
				break;
			case GizmoMode::Rotate:
				operation = ImGuizmo::OPERATION::ROTATE;
				break;
			case GizmoMode::Scale:
				operation = ImGuizmo::OPERATION::SCALE;
				break;
			case GizmoMode::None:
				return;
		}

		// ImGuizmo edits a column-major float[16] world matrix in place.
		float matrix[16] = {};
		const float* source = glm::value_ptr(world);
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				matrix[column * 4 + row] = source[column * 4 + row];
			}
		}

		ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(projection), operation,
			context.GetGizmo().LocalSpace ? ImGuizmo::MODE::LOCAL : ImGuizmo::MODE::WORLD, matrix, nullptr, snapValues);

		const bool dragging = ImGuizmo::IsUsing();
		if (!dragging)
		{
			// The drag is over: the next one starts its own entry, and the poses the
			// last one left are only the current scene.
			m_DragActive = false;
			m_DragTargets.clear();
			m_DragStartWorlds.clear();
			return;
		}

		if (!m_DragActive)
		{
			// Section 10.3.1: the whole selection moves by the same world delta around
			// the active entity's pivot. The poses every target holds right now are the
			// ones the drag is measured from, and they are read once, on the first frame
			// of the drag: after it, the scene holds where the entities already went.
			m_DragActive = true;
			m_DragStartActive = world;
			m_DragTargets = DragTargets(*scene, selection, active);
			// Every target's pose when the drag began, in the same order. Each frame
			// measures its delta from these and never from the scene: the scene already
			// holds where the previous frame put the entity, and a delta measured from
			// that would move the entity again on top of itself.
			m_DragStartWorlds.clear();
			m_DragStartWorlds.reserve(m_DragTargets.size());
			for (const Entity target : m_DragTargets)
			{
				m_DragStartWorlds.push_back(scene->GetWorldTransform(target));
			}
		}

		glm::mat4 edited{ 1.0f };
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				edited[column][row] = matrix[column * 4 + row];
			}
		}

		// Section 10.3.1: one entry over the whole selection. The targets are computed
		// on the drag's first frame and kept in the same order, so every frame folds
		// into the entry the first one made (10.4.2) and one Ctrl+Z takes the drag back.
		auto composite =
			CreateScope<CompositeCommand>(m_DragTargets.size() == 1 ? std::string("Drag entity") : std::string("Drag selection"));
		for (size_t index = 0; index < m_DragTargets.size(); ++index)
		{
			Entity target = m_DragTargets[index];
			const TransformData data = target.GetUUID() == active.GetUUID()
				? WorldToTransform(*scene, target, edited)
				: DeltaToWorldTransform(*scene, target, m_DragStartWorlds[index], DragDelta(m_DragStartActive, edited));

			Basalt::Json::Document patch = Basalt::Json::Document::object();
			patch["Translation"] = Basalt::Json::FromVec3(data.Translation);
			patch["Rotation"] = Basalt::Json::FromQuat(data.Rotation);
			patch["Scale"] = Basalt::Json::FromVec3(data.Scale);

			composite->Add(CreateScope<SetComponentFieldsCommand>(target.GetUUID(), "Transform", patch, /*continuous=*/true));
		}

		const Result<uint64_t> pushed = PushCommand(context, std::move(composite), CommandSource::UI);
		if (!pushed.IsOk())
		{
			BS_CORE_WARN_TAG("Editor", "Gizmo drag on {} failed: {}", active.GetUUID().ToString(), pushed.GetError().Message);
		}
	}
} // namespace Basalt::Editor
