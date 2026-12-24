// The empty states of panels, docs/design/20-EditorUX.md section 20.6.5.
//
// A panel with nothing to show is never blank: it says what is empty and how to fill it.
// What makes that worth a test is the geometry, because the message is the part that does
// not fit. "Select an entity or an asset to see its properties." is wider than the
// inspector column the editor gives it by default, so a block that lays it out on one row
// runs off the panel's right edge and the user reads a sentence with its end cut off --
// which is what the first version of this helper did.
//
// One test case rather than several sections: each pass of a sectioned test case would
// create a second Dear ImGui context over the first.

#include "Editor/ImGui/EmptyState.h"

#include "Common/ImGuiTestContext.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <imgui.h>

#include <algorithm>

using Basalt::Editor::DrawEmptyState;
using Basalt::Editor::EditorIcons;
using Basalt::Editor::EmptyState;
using Basalt::Editor::MeasureEmptyState;

namespace Ui = Basalt::Editor::Ui;

// The suite is what gives the case its CTest label: a case declared at the top
// level belongs to no suite, and `ctest -L Editor` therefore never ran it
// (Docs/design/13-Testing.md section 13.3).
TEST_SUITE("Editor")
{
	TEST_CASE("UI: empty states")
	{
		Basalt::Testing::TestEnvironment environment;
		Basalt::Testing::BeginImGuiTestContext(1264.0F, 784.0F);

		// No atlas: an empty state whose picture did not load still has to say its words.
		EditorIcons icons;

		const EmptyState inspector{
			.Title = "Nothing selected",
			.Line = "Select an entity or an asset to see its properties.",
			.Button = "",
		};

		ImGui::NewFrame();
		ImGui::Begin("EmptyStateTest");

		{
			const auto wide = MeasureEmptyState(inspector, ImVec2{ 900.0F, 600.0F });
			CHECK_MESSAGE(wide.TitleLines == 1, "the title is one line in a panel this wide");
			CHECK_MESSAGE(wide.LineLines == 1, "the message is one line in a panel this wide");
			CHECK_MESSAGE(wide.Size.x < 900.0F - Ui::Space6 * 2.0F, "the block leaves the panel its space.6 margins");
		}

		{
			// The inspector column at the editor's default layout: narrower than the sentence.
			const auto narrow = MeasureEmptyState(inspector, ImVec2{ 240.0F, 600.0F });
			CHECK_MESSAGE(narrow.LineLines > 1, "the message wraps in a narrow panel");
			CHECK_MESSAGE(narrow.Size.x <= 240.0F - Ui::Space6 * 2.0F, "no line is wider than the panel can show");
			CHECK_MESSAGE(narrow.Size.y < 600.0F, "the wrapped block still fits the panel's height");
		}

		{
			const auto plain = MeasureEmptyState(
				EmptyState{ .Title = "This scene is empty", .Line = "Create an entity.", .Button = "" }, ImVec2{ 240.0F, 600.0F });
			const auto withButton =
				MeasureEmptyState(EmptyState{ .Title = "This scene is empty", .Line = "Create an entity.", .Button = "Create entity" },
					ImVec2{ 240.0F, 600.0F });
			CHECK_MESSAGE(withButton.Size.y == doctest::Approx(plain.Size.y + Ui::Space3 + Ui::Space1 + ImGui::GetFrameHeight()),
				"the button adds its own row and the gap above it");
			CHECK_MESSAGE(withButton.Size.x >= ImGui::CalcTextSize("Create entity").x, "the block is at least as wide as its button");
		}

		ImGui::End();
		ImGui::EndFrame();

		// The button of a filled panel is the one thing here that does something, so it is
		// checked where the centring rule puts it rather than wherever it happens to land.
		const EmptyState filled{
			.Title = "This scene is empty", .Line = "Create an entity, or drag a model here.", .Button = "Create entity"
		};
		const ImVec2 areaTopLeft{ 200.0F, 120.0F };
		const ImVec2 areaSize{ 300.0F, 400.0F };
		const auto layout = MeasureEmptyState(filled, areaSize);
		CHECK_MESSAGE(layout.Size.x < areaSize.x, "the block is narrower than the area, so it is centred in it");
		const float buttonCentreX = areaTopLeft.x + areaSize.x * 0.5F;
		const float buttonCentreY =
			areaTopLeft.y + std::max(Ui::Space6, (areaSize.y - layout.Size.y) * 0.5F) + layout.Size.y - ImGui::GetFrameHeight() * 0.5F;

		ImGui::SetNextWindowPos(ImVec2{ 0.0F, 0.0F });
		ImGui::SetNextWindowSize(ImVec2{ 1264.0F, 784.0F });
		ImGui::NewFrame();
		// The area is named in screen coordinates, so the window has to cover them.
		ImGui::SetNextWindowPos(ImVec2{ 0.0F, 0.0F });
		ImGui::SetNextWindowSize(ImVec2{ 1264.0F, 784.0F });
		ImGui::Begin("EmptyStateClick");
		CHECK_MESSAGE(!DrawEmptyState(filled, icons, areaTopLeft, areaSize), "nothing was clicked before the mouse moved");
		ImGui::End();
		ImGui::EndFrame();

		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(buttonCentreX, buttonCentreY);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		ImGui::NewFrame();
		ImGui::Begin("EmptyStateClick");
		const bool drawn = DrawEmptyState(filled, icons, areaTopLeft, areaSize);
		// A mouse event queued before NewFrame and aimed where the centring rule puts the
		// button. The window has to cover that point, which is what the SetNext calls above
		// are for: they are read inside the frame, so setting them before NewFrame does
		// nothing and the click lands on a window that is not there.
		CHECK_MESSAGE(drawn, "the panel hears the click on its button");
		ImGui::End();
		ImGui::EndFrame();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);

		ImGui::DestroyContext();
	}
}
