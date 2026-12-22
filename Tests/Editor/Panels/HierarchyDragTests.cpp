// Dragging a hierarchy row reparents it (10-Editor.md section 10.3.3). The drag
// source is begun on the row's tree node, and Dear ImGui hit-tests a drag source
// against the item submitted immediately before it, so a row that submits an item
// with no id of its own after the node -- the entity glyph, the name -- makes the
// drag source assert and takes the editor down. These frames drive the panel with
// a button held over a row, which is the gesture that used to crash it.

#include "Basalt/Core/Log.h"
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

	// One click: the pointer rests on a point for a frame, the button goes down on the
	// next and is released on the one after, which is how Dear ImGui sees a click.
	// Returns whether the entity ended up selected.
	bool ClickPoint(EditorContext& context, const float mouseX, const float mouseY, const Basalt::UUID& wanted)
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.0f, 600.0f);
		io.ConfigErrorRecoveryEnableAssert = false;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		io.Fonts->AddFontDefault();
		io.MousePos = ImVec2(mouseX, mouseY);

		HierarchyPanel hierarchy;
		context.GetSelection().Clear();
		for (int frame = 0; frame < 3; ++frame)
		{
			io.MouseDown[0] = frame > 0;
			ImGui::NewFrame();
			// The dock gives the panel its size; on its own it sizes to its content and
			// comes up 32 pixels wide, with no row under the pointer at all.
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
			ImGui::SetNextWindowSize(ImVec2(260.0f, 420.0f), ImGuiCond_Always);
			hierarchy.OnImGuiRender(context);
			ImGui::EndFrame();
		}
		const bool selected = context.GetSelection().Contains(wanted);
		ImGui::DestroyContext();
		return selected;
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

	// A row belongs to the mouse along its whole height and over its name in particular,
	// which is what a person aims at. A row whose tree node asked to overlap the items on
	// it lost the mouse for good: Dear ImGui only lets an overlapping item take the hover
	// once it already had it the frame before, and nothing else ever hands it the first
	// one, so the row answered to no click at all.
	TEST_CASE("Editor: a click anywhere on a hierarchy row selects it")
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
		Ref<Scene> scene = CreateRef<Scene>("ClickScene");
		const Basalt::Entity cube = scene->CreateEntity("Cube");
		Context.SetEditScene(scene);

		// Every column between the glyph and the active box is the row's name, and all of
		// them have to answer to a click.
		for (const float x : { 60.0f, 100.0f, 140.0f, 180.0f, 200.0f })
		{
			std::vector<float> hits;
			for (float y = 40.0f; y < 90.0f; y += 2.0f)
			{
				if (ClickPoint(Context, x, y, cube.GetUUID())) hits.push_back(y);
			}
			CAPTURE(x);
			CHECK_MESSAGE(!hits.empty(), "a click on the row's name selects the row");
			if (hits.empty()) continue;
			// A row is a frame height tall; a click that only lands in its middle pixels is
			// a row that has stopped being one target.
			CHECK_MESSAGE(hits.back() - hits.front() >= 15.0f, "the whole height of the row answers to a click");
		}

		// The active box is a control of its own and not part of the row: pressing it turns
		// the entity off and leaves the selection alone.
		CHECK_MESSAGE(!ClickPoint(Context, 234.0f, 63.0f, cube.GetUUID()), "the active box belongs to the box and not to the row");
	}
}
