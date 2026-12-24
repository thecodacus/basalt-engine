// The toasts of docs/design/20-EditorUX.md section 20.7.1.
//
// A toast is the editor telling the user something without taking the editor away from
// them, and the three ways that goes wrong are the three things checked here: a corner
// that fills up with news nobody can act on, the same message stacked four times because
// it happened four times, and a message with a button on it that closes while the user is
// reading the button.

#include "Editor/ImGui/ToastStack.h"

#include "Common/ImGuiTestContext.h"
#include "Common/TestEnvironment.h"
#include "Editor/ImGui/EditorTokens.h"

#include <doctest.h>
#include <imgui.h>

#include <limits>
#include <string>
#include <vector>

using Basalt::Editor::Toast;
using Basalt::Editor::ToastColour;
using Basalt::Editor::ToastIcon;
using Basalt::Editor::ToastKind;
using Basalt::Editor::ToastLifetime;
using Basalt::Editor::ToastStack;

namespace
{
	using namespace Basalt::Editor;

	Toast MakeToast(const std::string& id, ToastKind kind, const std::string& title)
	{
		Toast toast;
		toast.Id = id;
		toast.Kind = kind;
		toast.Title = title;
		return toast;
	}
} // namespace

// The suite is what gives the case its CTest label: a case declared at the top
// level belongs to no suite, and `ctest -L Editor` therefore never ran it
// (Docs/design/13-Testing.md section 13.3).
TEST_SUITE("Editor")
{
	TEST_CASE("UI: toasts stack and expire")
	{
		Basalt::Testing::TestEnvironment environment;
		Basalt::Testing::BeginImGuiTestContext(1264.0F, 784.0F);
		ImGuiIO& io = ImGui::GetIO();
		io.DeltaTime = 0.1F;

		// The pointer starts off-screen, so nothing is hovered until a subcase says otherwise.
		ImVec2 pointer{ -1.0F, -1.0F };

		auto drawFrame = [&](ToastStack& stack, float inset)
		{
			io.AddMousePosEvent(pointer.x, pointer.y);
			ImGui::NewFrame();
			ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
			ImGui::SetNextWindowSize(ImVec2(1264.0F, 784.0F));
			ImGui::Begin("ToastTest");
			ImGui::End();
			// The stack draws its own windows, so it goes in the frame with everything else
			// rather than after the frame has been rendered.
			stack.Draw(inset);
			ImGui::Render();
		};

		// A press and a release a frame apart, which is how a real click arrives: Dear ImGui
		// activates a button on the press and fires it on the release inside it.
		auto clickAt = [&](ToastStack& stack, const ImVec2& point)
		{
			// The pointer arrives a frame before the press. Dear ImGui works out which window
			// the pointer is over at the start of a frame, so a press in the same frame the
			// pointer jumped would land on nothing -- and a real pointer is already there.
			pointer = point;
			drawFrame(stack, 0.0F);
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
			drawFrame(stack, 0.0F);
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			drawFrame(stack, 0.0F);
		};

		SUBCASE("the corner holds four and the oldest goes")
		{
			ToastStack stack;
			for (int index = 0; index < 6; ++index)
			{
				stack.Show(MakeToast("t" + std::to_string(index), ToastKind::Info, "Number " + std::to_string(index)));
			}

			CHECK_MESSAGE(stack.Count() == 4, "at most four are up at once");
			const std::vector<ToastStack::Entry> entries = stack.Entries();
			REQUIRE_MESSAGE(entries.size() == 4, "and what is up is what is counted");
			CHECK_MESSAGE(entries.front().Title == "Number 2", "the two oldest went first, so the news that stays is the newest");
			CHECK_MESSAGE(entries.back().Title == "Number 5", "and the last one is the one nearest the corner");
		}

		SUBCASE("the same news is not stacked twice")
		{
			ToastStack stack;
			stack.Show(MakeToast("saved", ToastKind::Success, "Saved Level01.scene"));
			stack.Update(3.0F);
			stack.Show(MakeToast("saved", ToastKind::Success, "Saved Level01.scene"));

			CHECK_MESSAGE(stack.Count() == 1, "a repeat refreshes the toast that is up rather than adding one");
			const std::vector<ToastStack::Entry> entries = stack.Entries();
			REQUIRE_MESSAGE(entries.size() == 1, "one toast");
			REQUIRE_MESSAGE(entries.size() == 1, "one toast, not two");
			CHECK_MESSAGE(entries.front().Count == 2, "and it says how many times it happened");
			CHECK_MESSAGE(entries.front().Age < 0.01F, "with its clock started again, so it is not about to vanish");
		}

		SUBCASE("an error stays and the others do not")
		{
			CHECK_MESSAGE(ToastLifetime(ToastKind::Info) == 4.0F, "info and success are four seconds");
			CHECK_MESSAGE(ToastLifetime(ToastKind::Success) == 4.0F, "as the section says");
			CHECK_MESSAGE(ToastLifetime(ToastKind::Warning) == 8.0F, "a warning takes twice as long");
			CHECK_MESSAGE(ToastLifetime(ToastKind::Error) == 0.0F, "and an error has no expiry at all");

			CHECK_MESSAGE(ToastIcon(ToastKind::Error) == Basalt::Editor::UiIcon::Error, "each kind has its own glyph");
			CHECK_MESSAGE(ToastColour(ToastKind::Warning) == Basalt::Editor::Ui::StatusWarning, "and its own colour");

			ToastStack stack;
			stack.Show(MakeToast("saved", ToastKind::Success, "Saved Level01.scene"));
			stack.Show(MakeToast("imported", ToastKind::Error, "Couldn't import Rock.glb"));
			stack.Update(4.5F);
			CHECK_MESSAGE(stack.Count() == 1, "the four-second toast is gone");
			REQUIRE_MESSAGE(stack.Count() == 1, "one is left");
			CHECK_MESSAGE(stack.Entries().front().Id == "imported", "and the error is still there, because nobody read it yet");
			stack.Update(60.0F);
			CHECK_MESSAGE(stack.Count() == 1, "an hour later it is still there");
		}

		SUBCASE("the stack sits in the corner above the status bar")
		{
			constexpr float inset = 24.0F;
			ToastStack stack;
			stack.Show(MakeToast("a", ToastKind::Info, "First"));
			stack.Show(MakeToast("b", ToastKind::Warning, "Second"));
			stack.Show(MakeToast("c", ToastKind::Error, "Third"));
			drawFrame(stack, inset);

			const std::vector<ToastStack::Entry> entries = stack.Entries();
			REQUIRE_MESSAGE(entries.size() == 3, "three toasts");

			// The oldest is measured first and ends up highest, so walking the list walks up
			// the screen and each toast must start below the one it sits on.
			float bottomOfTheOneAbove = -std::numeric_limits<float>::infinity();
			for (const ToastStack::Entry& entry : entries)
			{
				CHECK_MESSAGE(entry.Size.x == ToastStack::Width, "every toast is the section's width");
				CHECK_MESSAGE(entry.Position.y >= bottomOfTheOneAbove, "they stack upwards and none of them overlaps the one above");
				bottomOfTheOneAbove = entry.Position.y + entry.Size.y;
				CHECK_MESSAGE(entry.Position.y + entry.Size.y <= 784.0F - inset, "and none of them covers the status bar");
				CHECK_MESSAGE(entry.Position.x + entry.Size.x <= 1264.0F, "the stack is in the right-hand corner");
			}
			CHECK_MESSAGE(entries.front().Position.x == entries.back().Position.x, "and they line up on one edge");
			CHECK_MESSAGE(entries.front().Position.y < entries.back().Position.y, "the newest is nearest the corner");

			// The inset is the status bar's height, and the only way to know the stack honours
			// it is to move it and watch the stack move by the same amount.
			drawFrame(stack, inset + 30.0F);
			const std::vector<ToastStack::Entry> raised = stack.Entries();
			REQUIRE_MESSAGE(raised.size() == 3, "still three");
			for (size_t index = 0; index < raised.size(); ++index)
			{
				CHECK_MESSAGE(entries[index].Position.y - raised[index].Position.y == 30.0F,
					"a taller status bar moves every toast up by exactly its height");
			}
		}

		SUBCASE("a toast under the pointer keeps its time")
		{
			ToastStack stack;
			stack.Show(MakeToast("saved", ToastKind::Success, "Saved Level01.scene"));
			drawFrame(stack, 0.0F);

			const std::vector<ToastStack::Entry> away = stack.Entries();
			REQUIRE_MESSAGE(away.size() == 1, "one toast");
			CHECK_MESSAGE(!away.front().Hovered, "which nothing is on");
			stack.Update(2.0F);
			REQUIRE_MESSAGE(!stack.Entries().empty(), "which is still up");
			CHECK_MESSAGE(stack.Entries().front().Age > 1.9F, "so it ages");

			// Somewhere inside the toast: the corner would be on the window's own edge rather
			// than on it, and a toast is read from wherever the pointer happens to be.
			const ToastStack::Entry placed = stack.Entries().front();
			pointer = placed.Position + placed.Size * 0.5F;
			drawFrame(stack, 0.0F);
			// Read the count before the front: a toast that expired on the way here would
			// otherwise turn a failing check into a segfault.
			REQUIRE_MESSAGE(stack.Count() == 1, "the toast is still up under the pointer");
			CHECK_MESSAGE(stack.Entries().front().Hovered, "the toast knows the pointer is on it");
			const float held = stack.Entries().front().Age;
			stack.Update(2.0F);
			REQUIRE_MESSAGE(stack.Count() == 1, "and it is still up two seconds later");
			CHECK_MESSAGE(stack.Entries().front().Age == held, "it held its time while it was being read");
		}

		SUBCASE("the close button closes")
		{
			ToastStack stack;
			stack.Show(MakeToast("saved", ToastKind::Success, "Saved Level01.scene"));
			drawFrame(stack, 0.0F);

			const ToastStack::Entry placed = stack.Entries().front();
			REQUIRE_MESSAGE(!placed.CloseRect.Empty(), "the toast has a cross to close it with");
			CHECK_MESSAGE(placed.CloseRect.Max.x <= placed.Position.x + placed.Size.x, "and it is inside the toast");
			clickAt(stack, (placed.CloseRect.Min + placed.CloseRect.Max) * 0.5F);

			CHECK_MESSAGE(stack.Count() == 0, "the cross in the corner closes the toast");
		}

		SUBCASE("the action button runs and closes")
		{
			int runs = 0;
			Toast toast = MakeToast("deleted", ToastKind::Info, "Deleted Cube");
			toast.Action = "Undo";
			toast.OnAction = [&runs]() { runs = 1; };

			ToastStack stack;
			stack.Show(toast);
			drawFrame(stack, 0.0F);

			const ToastStack::Entry placed = stack.Entries().front();
			REQUIRE_MESSAGE(!placed.ActionRect.Empty(), "the toast offered the action it was promised");
			CHECK_MESSAGE(placed.CloseRect.Max.x <= placed.ActionRect.Min.x, "and the cross is in the corner, to the right of it");
			clickAt(stack, (placed.ActionRect.Min + placed.ActionRect.Max) * 0.5F);

			CHECK_MESSAGE(runs == 1, "the button did what it said");
			CHECK_MESSAGE(stack.Count() == 0, "and the toast went with it");
		}

		ImGui::DestroyContext();
	}
}
