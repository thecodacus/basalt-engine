#include "Common/ImGuiTestContext.h"
#include "Common/TestEnvironment.h"
#include "Editor/ImGui/EditorIcons.h"
#include "Editor/ImGui/EditorTokens.h"
#include "Editor/ImGui/EditorTooltips.h"

#include <doctest.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <cstring>
#include <vector>

namespace
{
	using namespace Basalt::Editor;

	// Dear ImGui names its tooltip windows "##Tooltip_00" and bumps the number for each one it
	// overrides, so the search is a prefix rather than a name. A window the previous frame created
	// and has not drawn yet is still on the list, so a visible one wins.
	struct ImGuiWindow* FindTooltipWindow()
	{
		ImGuiContext* context = ImGui::GetCurrentContext();
		ImGuiWindow* hidden = nullptr;
		for (ImGuiWindow* window : context->Windows)
		{
			if (window == nullptr) continue;
			if (std::strncmp(window->Name, "##Tooltip", 9) != 0) continue;
			if (!window->Hidden) return window;
			hidden = window;
		}
		return hidden;
	}

	ImU32 PrimaryText()
	{
		return ImGui::GetColorU32(ImGuiCol_Text);
	}

	ImU32 SecondaryText()
	{
		return Basalt::Editor::Ui::ColourU32(Basalt::Editor::Ui::TextSecondary);
	}

	bool HasColour(const std::vector<ImU32>& colours, ImU32 wanted)
	{
		for (ImU32 colour : colours)
		{
			if (colour == wanted) return true;
		}
		return false;
	}

	std::vector<ImU32> TooltipColours(ImGuiWindow* window)
	{
		std::vector<ImU32> colours;
		ImDrawList* list = window->DrawList;
		// The test backend does not declare ImGuiBackendFlags_RendererHasVtxOffset, so every command
		// starts at zero and the vertices follow the commands in order.
		auto vertex = list->VtxBuffer.begin();
		for (const ImDrawCmd& draw : list->CmdBuffer)
		{
			const int vertices = static_cast<int>(draw.ElemCount) / 3 * 2;
			for (int index = 0; index < vertices && vertex != list->VtxBuffer.end(); ++index)
			{
				colours.push_back(vertex->col);
				++vertex;
			}
		}
		return colours;
	}
} // namespace

// The suite is what gives the case its CTest label: a case declared at the top
// level belongs to no suite, and `ctest -L Editor` therefore never ran it
// (Docs/design/13-Testing.md section 13.3).
TEST_SUITE("Editor")
{
	TEST_CASE("UI: tooltips name shortcuts")
	{
		// A tooltip that has to be earned by resting is only worth its delay if the pointer really is on
		// the control, so every assertion here drives the pointer through the IO queue rather than
		// asking the code under test what it thinks the pointer is doing.
		//
		// The interesting case is a disabled control. §20.6.2's reason is aimed at exactly those: the one
		// control in the editor a user cannot learn anything from is the greyed one, because nothing
		// happens when it is pressed and the tooltip is the only thing left to say.

		static constexpr float kFrame = 0.1F;

		const EditorTooltip step{ "Step one frame", "F6", "Step is only available while paused." };

		Basalt::Testing::TestEnvironment environment;
		Basalt::Testing::BeginImGuiTestContext(1264.0F, 784.0F);
		ImGuiIO& io = ImGui::GetIO();
		io.DeltaTime = kFrame;

		EditorIcons icons;
		ImVec2 pointer{ -1.0F, -1.0F };
		ImVec2 centre{ 0.0F, 0.0F };

		// One frame drawing one icon button the way a panel draws it, with the pointer left resting on
		// it afterwards. The button's rectangle is read from the frame it was drawn in, so the test does
		// not have to know where the toolbar puts it.
		auto drawFrame = [&](const EditorTooltip& tooltip, bool enabled, const char* id)
		{
			io.AddMousePosEvent(pointer.x, pointer.y);
			ImGui::NewFrame();
			// The window's geometry is set before its Begin(): what is set after a Begin() is the
			// pending window data the *next* window of the frame picks up, which here would have been
			// the tooltip, and the tooltip would have been the size of the whole editor.
			ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
			ImGui::SetNextWindowSize(ImVec2(1264.0F, 784.0F));
			ImGui::Begin("TooltipTest");
			ImGui::BeginDisabled(!enabled);
			icons.Button(id, UiIcon::Play, tooltip, 26.0F);
			const ImVec2 lower = ImGui::GetItemRectMin();
			const ImVec2 upper = ImGui::GetItemRectMax();
			ImGui::EndDisabled();
			ImGui::End();
			ImGui::EndFrame();
			ImGui::Render();
			centre = ImVec2((lower.x + upper.x) * 0.5F, (lower.y + upper.y) * 0.5F);
			pointer = centre;
		};

		auto drawStep = [&](bool enabled) { drawFrame(step, enabled, "##step"); };

		SUBCASE("a disabled control explains itself once the pointer rests")
		{
			io.AddMousePosEvent(pointer.x, pointer.y);
			drawStep(false);
			CHECK_MESSAGE(FindTooltipWindow() == nullptr, "nothing is explained before the pointer arrives");

			drawStep(false);
			drawStep(false);
			drawStep(false);
			CHECK_MESSAGE(FindTooltipWindow() == nullptr, "a tooltip the pointer has not rested on cannot be aimed at");

			// Half a second on the control, and one more frame: a tooltip's box is sized from the
			// previous frame's contents, so its first frame is still the empty placeholder.
			drawStep(false);
			drawStep(false);
			drawStep(false);

			ImGuiWindow* tooltip = FindTooltipWindow();
			REQUIRE_MESSAGE(tooltip != nullptr, "a disabled control that cannot be hovered cannot explain itself");

			const float reason = ImGui::CalcTextSize(step.Why.data(), step.Why.data() + step.Why.size()).x;
			CHECK_MESSAGE(tooltip->Size.x >= reason, "the reason has to fit on one line");
			CHECK_MESSAGE(
				tooltip->Size.y >= ImGui::CalcTextSize("x").y * 2.0F, "the reason is on a line of its own, not run into the name");

			const std::vector<ImU32> colours = TooltipColours(tooltip);
			CHECK_MESSAGE(HasColour(colours, PrimaryText()), "the name is in the body colour");
			CHECK_MESSAGE(HasColour(colours, SecondaryText()), "the shortcut and the reason are in text.secondary");
		}

		SUBCASE("a tooltip that follows the pointer is not made to wait")
		{
			const EditorTooltip neighbour{ "Play", "Ctrl+P", "" };

			for (int frame = 0; frame < 8; ++frame)
			{
				drawStep(false);
			}
			REQUIRE_MESSAGE(FindTooltipWindow() != nullptr, "the control the pointer rested on has earned its tooltip");

			// The pointer moves to a neighbour. It has not stopped, so it is still reading, and making it
			// wait half a second for the next name would make the toolbar feel broken.
			drawFrame(neighbour, false, "##neighbour");
			REQUIRE_MESSAGE(FindTooltipWindow() != nullptr, "the next control's tooltip is up on the first frame");
		}

		SUBCASE("a control no widget wraps goes through WhenDisabled")
		{
			// The Inspector's override buttons and the menu bar's missing-panel entry are not icon
			// buttons, so they reach the same tooltip through the helper.
			for (int frame = 0; frame < 8; ++frame)
			{
				io.AddMousePosEvent(pointer.x, pointer.y);
				ImGui::NewFrame();
				ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
				ImGui::SetNextWindowSize(ImVec2(1264.0F, 784.0F));
				ImGui::Begin("TooltipTest");
				ImGui::BeginDisabled();
				// The helper takes the hover state rather than reading it, because a menu item and an
				// inspector row are not both items ImGui reports the same way.
				EditorTooltips::WhenDisabled(true, true, step.Name, step.Why);
				EditorTooltips::WhenDisabled(true, false, step.Name, step.Why);
				ImGui::EndDisabled();
				ImGui::End();
				ImGui::EndFrame();
				ImGui::Render();
			}

			ImGuiWindow* tooltip = FindTooltipWindow();
			REQUIRE_MESSAGE(tooltip != nullptr, "the reason reaches the same tooltip");
			CHECK_MESSAGE(HasColour(TooltipColours(tooltip), SecondaryText()), "in the same two colours");
		}

		ImGui::DestroyContext();
	}
}
