// The editor's own ImGui theme, docs/design/10-Editor.md section 10.7.1: the only
// part of the style EditorSettings.FontSize controls is the base font size, and the
// preferences panel is what pushes a changed value into it.

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Common/GpuTestContext.h"
#include "Editor/ImGui/ImGuiLayer.h"

#include <doctest.h>
#include <imgui.h>

#include <cmath>

using namespace Basalt;

namespace
{
	WindowSpecification Specification()
	{
		WindowSpecification specification;
		specification.Title = "Theme test";
		specification.Width = 64;
		specification.Height = 64;
		return specification;
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Editor: the theme's base font size follows the editor settings")
	{
		Testing::GpuTestContext gpu;

		// SetFontSize only restyles an existing context, so the test creates one and
		// destroys it before the device goes away.
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(64.0F, 64.0F);

		Result<Scope<Window>> created = Window::Create(Specification(), true);
		REQUIRE_MESSAGE(created.IsOk(), "the headless window could not be created");
		Scope<Window> window = std::move(created).GetValue();

		VirtualFileSystem fileSystem;
		Editor::ImGuiLayer layer(gpu.GetGraphicsDevice(), *window, fileSystem);

		// The default is section 10.7.1's, and the theme starts from it.
		CHECK(layer.GetFontSize() == 15);
		ImGui::StyleColorsDark();

		layer.SetFontSize(19);
		CHECK(layer.GetFontSize() == 19);
		CHECK_MESSAGE(ImGui::GetStyle().FontSizeBase == doctest::Approx(19.0F), "the theme uses the new size");

		// Section 10.7.1's range is 10-24, and a hand-written file can hold anything.
		layer.SetFontSize(1000);
		CHECK(layer.GetFontSize() == 24);
		CHECK(ImGui::GetStyle().FontSizeBase == doctest::Approx(24.0F));

		layer.SetFontSize(-3);
		CHECK(layer.GetFontSize() == 10);
		CHECK(ImGui::GetStyle().FontSizeBase == doctest::Approx(10.0F));

		// The same size again changes nothing, so a panel that applies its field on every
		// frame does not restyle the UI over and over.
		layer.SetFontSize(10);
		CHECK(layer.GetFontSize() == 10);

		ImGui::DestroyContext();
	}

	TEST_CASE("Editor: the theme is the palette and the metrics of section 10.1.5")
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;

		// Section 10.1.5's four greys and its accent. The exact values matter because the
		// theme is what makes the editor look like the editor, and because a colour that
		// drifts here drifts in every panel.
		ImGui::StyleColorsDark();
		Editor::ImGuiLayer::ApplyTheme(15);

		// The palette is specified in bytes (10-Editor.md section 10.1.5), so the assertions
		// are in bytes too: ImGui holds floats and a comparison at the eighth decimal place
		// would only be testing the rounding of the table.
		const auto Byte = [](float channel) { return static_cast<int>(std::lround(channel * 255.0F)); };

		const ImGuiStyle& style = ImGui::GetStyle();
		// A panel is the surface grey; the deepest grey is what shows in the gap between two
		// of them, which is what makes the layout readable without drawing a border.
		const ImVec4 windowBg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
		CHECK(Byte(windowBg.x) == 0x16);
		CHECK(Byte(windowBg.y) == 0x19);
		CHECK(Byte(windowBg.z) == 0x1d);

		const ImVec4 frameBg = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
		CHECK(Byte(frameBg.x) == 0x21);
		CHECK(Byte(frameBg.y) == 0x25);
		CHECK(Byte(frameBg.z) == 0x2b);

		// Section 10.1.5: the accent is spent on state and never on a surface, so a control
		// that is not being touched is grey and the one colour that says "on" is the accent.
		const ImVec4 checkMark = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
		CHECK(Byte(checkMark.x) == 0xe8);
		CHECK(Byte(checkMark.y) == 0xa3);
		CHECK(Byte(checkMark.z) == 0x3d);

		// The rounding and the metrics of the table in section 10.1.5.
		CHECK(style.WindowRounding == doctest::Approx(6.0F));
		CHECK(style.PopupRounding == doctest::Approx(6.0F));
		CHECK(style.ChildRounding == doctest::Approx(4.0F));
		CHECK(style.FrameRounding == doctest::Approx(4.0F));
		CHECK(style.ScrollbarSize == doctest::Approx(12.0F));
		CHECK(style.IndentSpacing == doctest::Approx(18.0F));
		CHECK(style.WindowBorderSize == doctest::Approx(1.0F));
		CHECK(style.ChildBorderSize == 0.0F);
		CHECK(style.FontSizeBase == doctest::Approx(15.0F));

		// A checked control must not look selected: ImGui 1.93 gives a checked checkbox a
		// background of its own, and on a hierarchy where almost every row is active that
		// would turn the panel into one selection.
		const ImVec4 checked = ImGui::GetStyleColorVec4(ImGuiCol_CheckboxSelectedBg);
		CHECK(checked.x == frameBg.x);
		CHECK(checked.y == frameBg.y);
		CHECK(checked.z == frameBg.z);

		ImGui::DestroyContext();
	}
}
