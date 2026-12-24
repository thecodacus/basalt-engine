// The Viewport panel, docs/design/10-Editor.md section 10.3.1: the scene image, the
// camera it is rendered with and the toolbar above it.
//
// The panel renders the edit scene through its own SceneRenderer with
// `PresentToBackbuffer = false`, so an editor view never disturbs the runtime's or
// another viewport's target (06-Renderer.md section 6.14.1), and shows the result
// with ImGui::Image through the ImGui backend's texture cache (section 10.1.5).
//
// The render itself does not happen here. ImGuiLayer owns the one GPU frame of an
// editor frame -- BeginFrame acquires a swapchain image and cannot be called twice
// per frame -- so EditorLayer registers RenderView as the layer's frame callback
// and it runs after that frame opens. It is called RenderView, not RenderScene,
// because the engine already has a RenderScene.
//

#pragma once

#include "../EditorCamera.h"
#include "../Gizmos/EntityPicker.h"
#include "../ImGui/EditorIcons.h"
#include "../Selection.h"
#include "Basalt/Core/Base.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/Entity.h"
#include "EditorPanel.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;
	class SceneRenderer;
} // namespace Basalt

namespace Basalt::Editor
{
	class IconPass;
	class SelectionOutlinePass;
	class ViewportGridPass;
} // namespace Basalt::Editor

namespace Basalt::Editor
{
	// Section 10.1.1 step 4's gate, as the ImGui state it is built from. It comes out in
	// two halves because the wheel is not like the rest of it: ImGui hands the wheel to
	// the focused window wherever the pointer happens to be, so a viewport that has been
	// clicked once would go on zooming while the user scrolls the console. A button or a
	// key needs the pointer or the focus; a dolly needs the pointer, because it is a
	// gesture about a point under the cursor.
	struct ViewportInputGate
	{
		// Keys: the pointer over the Viewport, or the Viewport holding the focus.
		bool Camera = false;
		// The mouse buttons, the pointer's movement and the wheel: only the pointer over
		// the Viewport. ImGui delivers a button, a wheel notch and even a drag wherever
		// the pointer happens to be, so a Viewport that merely holds the focus would
		// otherwise orbit while the user drags a panel or scrolls the console.
		bool Pointer = false;
		bool Wheel = false;
	};

	[[nodiscard]] ViewportInputGate RouteViewportInput(bool viewportHovered, bool focused, bool wantTextInput);

	// Section 11.4.12's `Camera` for a capture.
	enum class CaptureCamera
	{
		// The panel's own choice: the editor camera in Edit and with Simulate on, the
		// scene's primary camera otherwise.
		Panel,
		// The editor camera, whatever state the editor is in.
		Editor,
		// A named entity's camera, with its own post-process chain.
		Entity,
	};

	// Section 11.4.12's `viewport.screenshot`: one frame of the viewport at a size that
	// is asked for rather than measured.
	struct ViewportCaptureSpecification
	{
		// Physical pixels of the PNG (section 11.3.1), which is what makes this a
		// capture rather than a copy of whatever size the panel happens to be.
		uint32_t Width = 1280;
		uint32_t Height = 720;
		// Section 11.4.12's `Overlays`: the grid, the icons and the selection outline.
		// False leaves a picture of the scene alone.
		bool Overlays = false;
		// Section 6.17's view, for this frame only.
		Basalt::DebugViewMode DebugView = Basalt::DebugViewMode::Lit;
		CaptureCamera Camera = CaptureCamera::Panel;
		// `CaptureCamera::Entity`: the entity to look through.
		Basalt::Entity CameraEntity;
	};

	// Section 11.4.12's `viewport.pick`: one frame of the viewport, rendered at a size
	// the caller names, and the entity under one pixel of it. The pixel is in the same
	// pixels as the size, so a caller that thinks in logical pixels converts once and
	// passes the converted pair.
	struct ViewportPickSpecification
	{
		// The size of the view the pixel belongs to, in physical pixels (section 11.3.1).
		uint32_t Width = 1280;
		uint32_t Height = 720;
		// The pixel to answer for, origin top-left, in the pixels above.
		uint32_t X = 0;
		uint32_t Y = 0;
		CaptureCamera Camera = CaptureCamera::Panel;
		Basalt::Entity CameraEntity;
	};

	// The ImGui window title of the viewport, and what the input system looks for in
	// ImGuiIO::HoveredWindow to decide the game has focus (10-Editor.md section
	// 10.3.2). One constant, because the focus rule and the window have to agree.
	inline constexpr std::string_view kViewportWindowName = "Viewport";

	class ViewportPanel final : public EditorPanel
	{
	public:
		// Clears the Renderer facade's debug renderer on the way out, so a `Debug.Draw*`
		// after the panel is gone cannot reach the freed SceneRenderer it pointed into.
		~ViewportPanel() override;

		[[nodiscard]] const char* GetName() const override { return "Viewport"; }

		void OnImGuiRender(EditorContext& context) override;

		// Section 10.1.1 step 7: renders the active scene into the offscreen target.
		// Called by the ImGui layer with the GPU frame of this frame open, and a no-op
		// without a device, a project or a scene.
		void RenderView(EditorContext& context);

		// Section 6.13.3's BeginFrame, which the layer calls at the top of its update:
		// a game's UI draws from the scripts the frame is about to run, so the overlay's
		// list has to be cleared before them and not when the frame is recorded. It also
		// creates the panel's renderer, which in a headless editor nothing else would --
		// there is no ImGui layer to ask for a frame, and without a renderer there is no
		// overlay for the scripts to draw into.
		void BeginOverlayFrame(EditorContext& context, float contentScale);

		// The scene image, or null before the first successful render.
		[[nodiscard]] nvrhi::ITexture* GetImage() const;

		// Section 11.4.12's `viewport.screenshot`: the view this panel shows, rendered
		// into a target of exactly `capture`'s size, as RGBA8 top-left first. The panel
		// renders at its own size again before returning, so no frame is ever presented
		// at the capture's size and nothing the operator sees changes.
		//
		// Empty when there is no device, no project or no scene -- which is also what a
		// null-GPU editor has -- rather than an image of nothing.
		[[nodiscard]] std::optional<std::vector<uint8_t>> Capture(EditorContext& context, const ViewportCaptureSpecification& capture);

		// Draws the game view once at `width`x`height` and leaves the result in the
		// renderer's stats, without reading the image back. 13-Testing.md section 13.9's
		// benchmark needs it: a headless editor has no ImGui to draw the panel with, so
		// nothing renders at all unless the run draws it, and a performance number taken
		// from an editor that never rendered would measure an editor doing nothing.
		// The panel keeps its own size, so a windowed benchmark is unaffected.
		void RenderGameView(EditorContext& context, uint32_t width, uint32_t height);

		// Section 11.4.12's `viewport.pick`: the entity under one pixel of a view of the
		// given size, rendered offscreen for the answer (section 6.12.2's synchronous
		// path). The null UUID is empty space, exactly as it is for a click, and an empty
		// optional means the panel could not render at all.
		[[nodiscard]] std::optional<Basalt::UUID> Pick(EditorContext& context, const ViewportPickSpecification& pick);

		// The renderer the panel owns, or null before the first render. An RPC that
		// asks for an image of the viewport (10-Editor.md section 10.9) and the tests
		// that read the target back need it.
		[[nodiscard]] Basalt::SceneRenderer* GetSceneRenderer() const { return m_Renderer.get(); }

		// Section 11.4.12's `viewport.setDebugView`: the debug view of section 6.17 the
		// toolbar's combo picks, which the panel applies to every render scene it builds.
		void SetDebugView(Basalt::DebugViewMode mode) { m_DebugView = mode; }
		[[nodiscard]] Basalt::DebugViewMode GetDebugView() const { return m_DebugView; }

		// Section 20-EditorUX.md 20.8.3's Re-meter: takes the exposure the scene meters
		// to right now and holds it. The lock itself is asked for through the settings of
		// section 10.7.1 (`Viewport.Exposure`); this is for a user who wants the held
		// number to be a different one, and for a scene that has just opened.
		void RequestExposureRemeter() { m_ExposureRemeterFrames = ExposureRemeterFrames; }

		// The size of the image area in pixels. OnImGuiRender sets it from the content
		// region; anything that renders the viewport without drawing a panel sets it
		// itself, and the render defers a resize to the next frame (section 10.3.1).
		void SetImageSize(uint32_t width, uint32_t height);

		// The rectangle the scene image occupies, in ImGui's logical window
		// coordinates and measured after the last frame that drew it: x, y, width,
		// height. This is what the game's mouse coordinates are relative to while it
		// plays (10-Editor.md section 10.3.2); a width or height of zero means the
		// panel has not drawn an image yet.
		[[nodiscard]] glm::vec4 GetImageRect() const { return { m_ImageX, m_ImageY, m_ImageWidth, m_ImageHeight }; }

		// Section 20.8.2's view badges, where the last frame left them: the y under the
		// lowest pill, which is where the stats overlay starts, and whether a click on one
		// was taken. The pick of section 6.12.2 has to stay away from a badge the user just
		// clicked, the same way it stays away from the orientation gizmo.
		[[nodiscard]] float GetViewBadgeBottom() const { return m_ViewBadgeBottom; }
		[[nodiscard]] bool ViewBadgeTookInput() const { return m_ViewBadgeTookInput; }

		// Whether the pointer was over this panel during the last frame it drew. This
		// is the game view's focus (10-Editor.md section 10.3.2): a game only takes
		// input while its own view is what the user is pointing at. Measured here and
		// not where it is read because ImGui::IsWindowHovered compares against the
		// window being drawn, which exists only inside OnImGuiRender.
		[[nodiscard]] bool IsHovered() const { return m_PointerOver; }

		// The gizmo mode of section 10.3.1's toolbar. Public because the ImGuizmo call
		// and the keyboard shortcuts of section 10.3.12 read it.
		// Section 10.1.2 keeps the gizmo state in the context, where the settings file
		// of section 10.7.1 can persist it and the View menu can reach it; the toolbar
		// and the shortcuts here are its two writers.

	private:
		// Section 20.8.1's toolbar: `size.toolbar` high, overlaid on the top edge of the
		// image, holding the three groups the section lists.
		void DrawToolbar(EditorContext& context);
		// Select, Translate, Rotate and Scale -- the group that never collapses.
		void DrawToolGroup(EditorContext& context);
		// Local/World and Snap, with the snap values in a popover of their own.
		void DrawSpaceGroup(EditorContext& context);
		// Camera speed, Debug view, Exposure, Grid, Stats and the overflow menu, pinned to
		// the right edge of the strip.
		void DrawViewGroup(EditorContext& context);
		// The camera speed slider and the value it is set to, in the popover the gauge opens
		// and in the overflow menu when the strip is too narrow.
		void DrawFlySpeedSlider(EditorContext& context);
		// The gap between two groups of the strip: `space.3` rather than the `space.2`
		// between the items of one group.
		void GroupGap();
		// One button of the toolbar row: a glyph with a tooltip, and the word when there is
		// no icon mapping to draw a glyph from. Both paths return the same click.
		bool ToolButton(EditorContext& context, const char* id, UiIcon icon, const char* word, const EditorTooltip& tooltip,
			EditorIcons::ButtonState state = EditorIcons::ButtonState::Normal);
		// Section 20.8.3's Exposure control: the two modes, the EV offset and Re-meter.
		void DrawExposureControl(EditorContext& context);
		void DrawImage(EditorContext& context);
		// Section 20.8.2's view badge: the pills over the image's top-left corner, under
		// the toolbar, that say what this view is doing that the game's is not. A click on
		// one puts that setting back. Draws nothing when the view is the game's view.
		void DrawViewBadges(EditorContext& context);
		// Section 10.3.1's Stats overlay: the frame's times, draw calls and triangles over
		// the image's top-left corner. Does nothing unless the toolbar's Stats button is on.
		void DrawStatsOverlay();
		// Section 10.3.1's gizmo: ImGuizmo over the image's rectangle, editing the
		// active entity's world matrix, and the undoable write back to its Transform.
		void DrawGizmo(EditorContext& context);
		// Section 10.3.13: turns the ImGui state over the image into one frame of
		// viewport input and hands it to the camera.
		void UpdateCamera(EditorContext& context);
		// Section 10.3.1's orientation gizmo: the axis tripod in the image's top-right
		// corner, drawn over the image.
		void DrawOrientationGizmo(const EditorCamera& camera);
		// Section 10.3.1's orientation gizmo, input half: orbits or snaps the view when
		// the cursor is over the gizmo's disc. Returns true when it took the frame's
		// mouse, which is when the camera's own input is left empty and the picker stays
		// away from the click.
		bool UpdateOrientationGizmo(EditorContext& context);

		// Section 10.3.1's play-mode gate. The editor's own visualisation -- the grid,
		// the entity icons, the selection outline, section 6.12.4's collider wireframes
		// and light ranges, the transform gizmo and the stats overlay -- is not something
		// the exported game draws, so a running session hides it unless the setting says
		// otherwise. `overlays` is the capture's own vote: a shot that asked for the
		// scene alone gets the scene alone whatever the state is. What the game itself
		// draws is not gated, a script's debug lines among them.
		[[nodiscard]] static bool EditorVisualsVisible(const EditorContext& context, bool overlays);

		// Creates the scene renderer once there is a device and a project to build it
		// with. Returns false when either is missing.
		bool EnsureRenderer(EditorContext& context);

		// Section 10.2.2's `Settings.Rendering`, applied every frame like the View-menu
		// toggles above: `Quality` to the renderer this panel owns and `VSync` to the
		// window the context carries, so a change in the Project Settings panel, an undo of
		// one, or `project.setSettings` over RPC all reach the running editor without the
		// command having to know who owns what. `RenderScale` and `MaxShadowedPointLights`
		// have no renderer behind them yet and are not applied.
		void ApplyProjectRendering(EditorContext& context);

		// The frame the panel renders: the active scene extracted at `width`x`height`,
		// the camera it is looking through (an override when `camera` is valid), the
		// debug view and the overlay visibility of section 10.7.1 unless `overlays` says
		// otherwise. This is RenderView's first half, and a capture is its second.
		bool BuildView(EditorContext& context, uint32_t width, uint32_t height, Basalt::DebugViewMode debugView, bool overlays,
			CaptureCamera camera, Basalt::Entity cameraEntity, Basalt::RenderScene& out);

		// The panel's output copied to the CPU, section 6.12.2's readback: the copy rides
		// a command list of its own, because the render executed its own list already.
		bool ReadOutput(EditorContext& context, std::vector<uint8_t>& pixels);

		// Section 6.12.2: asks for the entity under a point of the image, in image
		// pixels, and remembers how the click should combine with the selection -- the
		// modifiers of the click, not of the two frames that carry the answer.
		void RequestPick(float imageX, float imageY, bool ctrl, bool shift);

		// Section 6.12.2's second half: resolves the pick that is ready, if any, and
		// writes the answer to the selection. Called from RenderView, once per frame,
		// right after the render the answer belongs to.
		void PollPick(EditorContext& context);

		// How the next answer combines with the selection: Replace, Add with Ctrl,
		// Toggle with Shift (section 10.3.12).
		SelectionMode m_PickMode = SelectionMode::Replace;

		// Section 6.12.2's picker. The renderer owns it -- it is a pass hook, and the copy
		// of the texel has to be recorded into the frame's own command list -- so the panel
		// holds a pointer to it, taken when the hook is registered. Null before the first
		// render.
		EntityPicker* m_Picker = nullptr;

		// Section 6.12.3's outline. Owned by the renderer like the picker's, and fed the
		// selection's mask every frame from RenderView, which is where the frame's pick
		// table is in hand.
		SelectionOutlinePass* m_Outline = nullptr;
		// Section 6.12.4's icons, drawn twice: once into the entity ID buffer, which is
		// what makes a light pickable, and once over the frame, where it is seen.
		IconPass* m_IconsId = nullptr;
		IconPass* m_IconsVisible = nullptr;
		// Section 6.12.4's grid. Held so View > Show Grid and G can turn it off: the
		// renderer owns the pass, the setting of section 10.7.1 says when it draws.
		ViewportGridPass* m_Grid = nullptr;

		// Section 20.8.3's locked exposure, and the state that decides what a frame's
		// exposure is:
		//
		//   - `m_HaveLockedExposure` says the held number below is one this panel metered
		//     rather than one that happens to be zero. Until it is true a Locked view
		//     draws the scene's own auto exposure, because the alternative is a frame
		//     metered at nothing.
		//   - `m_LockedExposureLog2` is log2 of that held multiplier (06-Renderer.md
		//     6.10.3's `ExposureBuffer[1]`), which is what the renderer's Manual mode is
		//     asked to reproduce.
		//   - `m_ExposureRemeterFrames` counts the frames left before the next metering.
		//     The read-back is two frames behind (6.15), so a number taken the frame a
		//     request arrives is the *previous* view's.
		//   - `m_ExposureScene` is the scene the last metering belongs to, so opening a
		//     scene meters the new one instead of holding the old one's number.
		// Section 6.15's read-back lags two frames; three is the first frame whose
		// read-back is the current view's own.
		static constexpr uint32_t ExposureRemeterFrames = 3;

		bool m_HaveLockedExposure = false;
		// The mode of the frame before this one, so that choosing Locked meters the
		// scene the user is looking at however the choice arrived -- a menu, an RPC, a
		// settings file -- and not only through the menu.
		bool m_WasLocked = false;
		float m_LockedExposureLog2 = 0.0f;
		uint32_t m_ExposureRemeterFrames = 0;
		Basalt::Scene* m_ExposureScene = nullptr;

		// Section 20.8.3, applied to `out` before the frame is rendered. Only the edit
		// view is locked: while a session runs the viewport shows the game (20.1 principle
		// 6), and the game's own auto exposure is part of what it shows.
		void ApplyExposureView(EditorContext& context, Basalt::RenderScene& out);

		// A shared_ptr, not a unique_ptr: the panel is created in EditorLayer.cpp,
		// which does not know the renderer's type, and shared_ptr destroys an
		// incomplete type through the control block.
		std::shared_ptr<Basalt::SceneRenderer> m_Renderer;
		// The size the panel measured last frame, which is what the render uses: the
		// section 10.3.1 resize is deferred to the next frame so a target that is being
		// recreated is never the one a draw command reads.
		uint32_t m_MeasuredWidth = 0;
		uint32_t m_MeasuredHeight = 0;

		// The screen rectangle of the scene image, which is what ImGuizmo hit-tests
		// against (section 10.3.1's SetRect). A zero size while there is no image.
		// Plain floats, not an ImVec2: no panel header includes imgui.h.
		bool m_PointerOver = false;
		// Whether the cursor was over the image itself during the last frame. Read the frame
		// the image is drawn in, because the overlays drawn over it are items too.
		bool m_ImageItemHovered = false;
		float m_ImageX = 0.0f;
		float m_ImageY = 0.0f;
		float m_ImageWidth = 0.0f;
		float m_ImageHeight = 0.0f;

		// Section 10.3.1's Debug View combo and Stats overlay toggle.
		Basalt::DebugViewMode m_DebugView = Basalt::DebugViewMode::Lit;
		bool m_ShowStats = false;
		// Section 10.3.1's multi-selection drag: the entities it moves, and the pose the
		// active entity held when it began. Both are read once, on the drag's first frame.
		std::vector<Basalt::Entity> m_DragTargets;
		std::vector<glm::mat4> m_DragStartWorlds;
		glm::mat4 m_DragStartActive{ 1.0f };
		bool m_DragActive = false;

		// The overlay's CPU time: the wall time between two frames of this panel, measured
		// the way section 10.3.8's panel measures its own.
		std::chrono::steady_clock::time_point m_LastOverlayFrame{};
		bool m_HaveOverlayFrame = false;
		float m_OverlayCpuMs = 0.0f;

		// Section 20.8.2's view badges, measured last frame.
		float m_ViewBadgeBottom = 0.0f;
		bool m_ViewBadgeTookInput = false;

		// Section 10.3.1's orientation gizmo: the disc's radius and the radius of the
		// round label at each axis end, and the margin from the image's corner. The hit
		// test and the drawing agree on these because they are the same three numbers.
		// Where the stats overlay sits over the image, and how much dark plate is behind
		// its text so it reads against a bright sky as well as a dark scene.
		static constexpr float OverlayMargin = 10.0f;
		static constexpr float OverlayPadding = 6.0f;

		static constexpr float OrientationGizmoRadius = 44.0f;
		static constexpr float OrientationLabelRadius = 12.0f;
		static constexpr float OrientationGizmoMargin = 20.0f;

		// Where the gizmo's disc was last frame, and whether the drag that orbits the
		// view is running. Plain floats and a bool for the same reason as the image
		// rectangle above: no panel header includes imgui.h.
		float m_GizmoCentreX = 0.0f;
		float m_GizmoCentreY = 0.0f;
		bool m_OrbitDragging = false;
		bool m_GizmoTookInput = false;
		float m_LastMouseX = 0.0f;
		float m_LastMouseY = 0.0f;
	};
} // namespace Basalt::Editor
