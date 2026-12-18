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
