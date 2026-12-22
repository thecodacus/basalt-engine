// Dragging a hierarchy row reparents it (10-Editor.md section 10.3.3). The drag
// source is begun on the row's tree node, and Dear ImGui hit-tests a drag source
// against the item submitted immediately before it, so a row that submits an item
// with no id of its own after the node -- the entity glyph, the name -- makes the
// drag source assert and takes the editor down. These frames drive the panel with
// a button held over a row, which is the gesture that used to crash it.

#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/EditorContext.h"
#include "Editor/Panels/HierarchyPanel.h"

#include <doctest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <memory>
#include <string>
#include <vector>

using Basalt::CreateRef;
using Basalt::Ref;
using Basalt::Scene;
using Basalt::Editor::EditorContext;
using Basalt::Editor::HierarchyPanel;

namespace
{
	void CollectImGuiError(ImGuiContext*, void* userData, const char* message)
	{
		auto* errors = static_cast<std::vector<std::string>*>(userData);
		errors->emplace_back(message);
	}

	// One Dear ImGui frame with the hierarchy panel drawing, the left button held at
	// (mouseX, mouseY) and the pointer moving, which is what a drag looks like to
	// ImGui. Returns the errors Dear ImGui reported.
	std::vector<std::string> DrawDragFrame(EditorContext& context, const float mouseX, const float mouseY)
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.0f, 600.0f);
		io.ConfigErrorRecoveryEnableAssert = false;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		io.Fonts->AddFontDefault();

		std::vector<std::string> errors;
		ImGuiContext* ui = ImGui::GetCurrentContext();
		ui->ErrorCallback = &CollectImGuiError;
		ui->ErrorCallbackUserData = &errors;

		io.MousePos = ImVec2(mouseX, mouseY);

		HierarchyPanel hierarchy;

		// First the pointer rests on the row: Dear ImGui works out what is hovered in
		// NewFrame from the previous frame's rectangles, so a press in the very frame
		// the pointer arrives would find nothing to press.
		ImGui::NewFrame();
		hierarchy.OnImGuiRender(context);
		ImGui::EndFrame();

		// Then the button goes down and the pointer moves, which is a drag.
		io.MouseDown[0] = true;
		io.MouseDelta = ImVec2(0.0f, 8.0f);
		ImGui::NewFrame();
		hierarchy.OnImGuiRender(context);
		ImGui::EndFrame();

		ImGui::DestroyContext();
		return errors;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: dragging a hierarchy row does not trip a drag source without an id")
	{
		static const bool once = []
		{
			Basalt::ComponentRegistry::Initialize();
			return true;
		}();
		(void)once;

		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(2);
		EditorContext Context{ *Pool, nullptr };
		Ref<Scene> scene = CreateRef<Scene>("DragScene");
		const Basalt::Entity parent = scene->CreateEntity("Parent");
		const Basalt::Entity child = scene->CreateEntity("Child");
		CHECK(scene->SetParent(parent, child).IsOk());
		Context.SetEditScene(scene);

		// Every row of the panel, top to bottom: the toolbar takes the first rows, and
		// the sweep is wide enough that a change of row height cannot miss one.
		for (float y = 20.0f; y < 320.0f; y += 4.0f)
		{
			for (const float x : { 24.0f, 60.0f, 140.0f })
			{
				const std::vector<std::string> errors = DrawDragFrame(Context, x, y);
				CAPTURE(x);
				CAPTURE(y);
				CHECK_MESSAGE(errors.empty(), "Dear ImGui reported an error while a row was dragged");
			}
		}
	}
}
