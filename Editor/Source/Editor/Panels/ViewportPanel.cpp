// The Viewport panel, docs/design/10-Editor.md section 10.3.1.

#include "ViewportPanel.h"

#include "../AssetPipeline/EditorAssetManager.h"
#include "../EditorCamera.h"
#include "../EditorContext.h"
#include "../ImGui/ImGuiLayer.h"
#include "../ImGui/ImGuiRendererNvrhi.h"
#include "Basalt/Core/Input.h"
#include "Basalt/Core/KeyCodes.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Scene.h"

#include <imgui.h>

#include <algorithm>

namespace Basalt::Editor
{
	namespace
	{
		// Section 10.3.13's defaults, which the camera starts at and the toolbar's
		// camera speed slider edits.
		constexpr float MinFlySpeed = 0.1f;
		constexpr float MaxFlySpeed = 200.0f;

		// Section 10.3.1 shows AmbientOcclusion as "AO" and the other names as they are.
		const char* DebugViewLabel(DebugViewMode mode)
		{
			switch (mode)
			{
				case DebugViewMode::Lit:
					return "Lit";
				case DebugViewMode::Normals:
					return "Normals";
				case DebugViewMode::AmbientOcclusion:
					return "AO";
				case DebugViewMode::ShadowCascades:
					return "ShadowCascades";
				case DebugViewMode::Overdraw:
					return "Overdraw";
				case DebugViewMode::Wireframe:
					return "Wireframe";
			}
			return "Lit";
		}

		bool IsShiftDown()
		{
			return Input::IsKeyPressed(KeyCode::LeftShift) || Input::IsKeyPressed(KeyCode::RightShift);
		}
		bool IsAltDown()
		{
			return Input::IsKeyPressed(KeyCode::LeftAlt) || Input::IsKeyPressed(KeyCode::RightAlt);
		}
		bool IsCtrlDown()
		{
			return Input::IsKeyPressed(KeyCode::LeftControl) || Input::IsKeyPressed(KeyCode::RightControl);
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
		m_Renderer = std::make_shared<SceneRenderer>(*device, *assets, specification);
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

	void ViewportPanel::RenderView(EditorContext& context)
	{
		if (!EnsureRenderer(context)) return;

		Scene* scene = context.GetEditScene();
		EditorAssetManager* assets = context.GetAssetManager();
		if (scene == nullptr || assets == nullptr) return;

		// The size the panel measured, which is last frame's: section 10.3.1 defers a
		// resize to the next frame, and a target being recreated is not one to read.
		const uint32_t width = std::max(1u, m_MeasuredWidth);
		const uint32_t height = std::max(1u, m_MeasuredHeight);
		m_Renderer->SetOutputSize(width, height);
		// The camera projects with the panel's aspect, so a panel that is dragged wider
		// does not stretch the view.
		context.GetCamera().SetViewportSize(width, height);

		Basalt::RenderScene renderScene;
		scene->BuildRenderScene(renderScene, assets, width, height);

		// Section 10.3.1: in Edit the viewport renders with the editor camera, not with
		// the scene's own camera entity.
		EditorCamera& camera = context.GetCamera();
		renderScene.Camera.View = camera.GetViewMatrix();
		renderScene.Camera.Projection = camera.GetProjectionMatrix();
		renderScene.Camera.Position = camera.GetPosition();
		renderScene.Camera.Forward = camera.GetForward();
		renderScene.Camera.IsOrthographic = false;
		renderScene.Camera.VerticalFov = camera.GetSettings().FieldOfView * 0.017453292519943295f;
		renderScene.Camera.NearClip = camera.GetSettings().NearClip;
		renderScene.Camera.FarClip = camera.GetSettings().FarClip;
		renderScene.DebugView = m_DebugView;
		renderScene.Camera.AspectRatio = height == 0 ? 1.0f : static_cast<float>(width) / static_cast<float>(height);

		m_Renderer->Render(renderScene);
	}

	void ViewportPanel::OnImGuiRender(EditorContext& context)
	{
		// A size of its own: the viewport is the panel a user looks at, and left to
		// itself ImGui would fit it to its content, which is one toolbar row until the
		// scene image arrives.
		ImGui::SetNextWindowSize(ImVec2(640.0f, 420.0f), ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("Viewport"))
		{
			// Collapsed: the camera still needs the panel's size for its aspect, and
			// the render still runs so the image is ready when it is opened again.
			ImGui::End();
			return;
		}

		DrawToolbar(context);
		UpdateCamera(context);
		DrawImage(context);

		ImGui::End();
	}

	void ViewportPanel::DrawToolbar(EditorContext& context)
	{
		(void)context;

		// Section 10.3.5's NOTE (M9.7): Play, Pause and Step need the play session, and
		// the Debug View combo of section 10.3.1 sits next to them.
		if (ImGui::RadioButton("None", m_Gizmo.Mode == GizmoMode::None)) m_Gizmo.Mode = GizmoMode::None;
		if (ImGui::IsItemHovered())
		{
			if (ImGui::BeginTooltip())
			{
				ImGui::TextUnformatted("No gizmo (Q)");
				ImGui::EndTooltip();
			}
		}
		ImGui::SameLine();
		if (ImGui::RadioButton("Translate", m_Gizmo.Mode == GizmoMode::Translate)) m_Gizmo.Mode = GizmoMode::Translate;
		ImGui::SameLine();
		if (ImGui::RadioButton("Rotate", m_Gizmo.Mode == GizmoMode::Rotate)) m_Gizmo.Mode = GizmoMode::Rotate;
		ImGui::SameLine();
		if (ImGui::RadioButton("Scale", m_Gizmo.Mode == GizmoMode::Scale)) m_Gizmo.Mode = GizmoMode::Scale;
		ImGui::SameLine();

		if (ImGui::RadioButton("Local", m_Gizmo.LocalSpace)) m_Gizmo.LocalSpace = true;
		ImGui::SameLine();
		if (ImGui::RadioButton("World", !m_Gizmo.LocalSpace)) m_Gizmo.LocalSpace = false;
		ImGui::SameLine();

		ImGui::Checkbox("Snap", &m_Gizmo.SnapEnabled);
		if (m_Gizmo.SnapEnabled)
		{
			// Section 10.3.1's three fields, with the table's ranges. They take a line of
			// their own rather than crowding the row: a narrow panel would push the rest
			// out of sight. Holding Ctrl inverts the toggle while dragging (section
			// 10.3.12), which the gizmo applies when it arrives.
			ImGui::SetNextItemWidth(90.0f);
			ImGui::DragFloat("Translate##snap", &m_Gizmo.TranslateSnap, 0.01f, 0.001f, 100.0f, "%.3f m");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(90.0f);
			ImGui::DragFloat("Rotate##snap", &m_Gizmo.RotateSnap, 0.1f, 0.1f, 180.0f, "%.1f deg");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(90.0f);
			ImGui::DragFloat("Scale##snap", &m_Gizmo.ScaleSnap, 0.001f, 0.001f, 10.0f, "%.3f");
		}

		// Section 10.3.1's camera speed slider: logarithmic over 0.1-200 m/s, which is
		// Dear ImGui's own logarithmic flag rather than a mapping the panel keeps. It
		// starts a line of its own: M9.7 puts the transport controls on the first row,
		// and a toolbar that runs off the right edge hides them.
		EditorCamera& camera = context.GetCamera();
		float speed = camera.GetSettings().FlySpeed;
		ImGui::SetNextItemWidth(150.0f);
		if (ImGui::SliderFloat("##flySpeed", &speed, MinFlySpeed, MaxFlySpeed, "%.1f m/s",
				ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_NoRoundToFormat))
		{
			EditorCameraSettings settings = camera.GetSettings();
			settings.FlySpeed = speed;
			camera.SetSettings(settings);
		}

		ImGui::SameLine();
		// Section 10.3.1's Debug View combo: the renderer's own view names, with the
		// table's "AO" label for AmbientOcclusion.
		ImGui::SetNextItemWidth(150.0f);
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
		ImGui::Checkbox("Stats", &m_ShowStats);
		// NOTE (M9.5 gizmo): the overlay itself -- triangles, batches and the frame
		// time of section 10.3.1 -- arrives with the stats of RendererStats.
	}

	void ViewportPanel::UpdateCamera(EditorContext& context)
	{
		EditorCamera& camera = context.GetCamera();

		// Section 10.1.1 step 4: the camera only takes input while this panel is the one
		// under the cursor or the one with the focus, so typing in another panel never
		// flies the camera.
		const bool hoveredOrFocused = ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) || ImGui::IsWindowFocused();
		// Section 10.1.1 step 4's third condition: the viewport has no text field of
		// its own, so a text input that is active anywhere else belongs to another
		// panel, and typing there must not fly the camera.
		const bool anotherFieldIsTyping = ImGui::GetIO().WantTextInput && !ImGui::IsWindowFocused();
		const bool active = hoveredOrFocused && !anotherFieldIsTyping;

		ViewportInput input;
		if (active)
		{
			input.RightMouse = ImGui::IsMouseDown(ImGuiMouseButton_Right);
			input.LeftMouse = ImGui::IsMouseDown(ImGuiMouseButton_Left);
			input.MiddleMouse = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
			input.Alt = IsAltDown();
			input.Shift = IsShiftDown();

			input.MouseDelta = glm::vec2(ImGui::GetIO().MouseDelta.x, ImGui::GetIO().MouseDelta.y);

			// Section 10.3.13 counts notches; ImGui's wheel is one per notch on a wheel
			// and a fraction on a trackpad, which the camera scales the same way.
			input.WheelNotches = ImGui::GetIO().MouseWheel;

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
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::Q))) m_Gizmo.Mode = GizmoMode::None;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::W))) m_Gizmo.Mode = GizmoMode::Translate;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::E))) m_Gizmo.Mode = GizmoMode::Rotate;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::R))) m_Gizmo.Mode = GizmoMode::Scale;
				if (ImGui::IsKeyPressed(ToImGuiKey(KeyCode::T))) m_Gizmo.LocalSpace = !m_Gizmo.LocalSpace;
			}
		}

		camera.OnUpdate(Basalt::Timestep(ImGui::GetIO().DeltaTime), input);
		// NOTE (M9.5 gizmo): Ctrl inverts the snap toggle while a gizmo drag runs.
		(void)IsCtrlDown();
	}

	void ViewportPanel::DrawImage(EditorContext& context)
	{
		nvrhi::ITexture* image = GetImage();
		ImGuiLayer* layer = context.GetImGuiLayer();
		ImGuiRendererNvrhi* backend = layer != nullptr ? layer->GetRenderer() : nullptr;

		const ImVec2 available = ImGui::GetContentRegionAvail();
		SetImageSize(static_cast<uint32_t>(std::max(1.0f, available.x)), static_cast<uint32_t>(std::max(1.0f, available.y)));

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
	}
} // namespace Basalt::Editor
