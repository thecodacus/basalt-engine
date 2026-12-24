// The editor's design tokens, docs/design/20-EditorUX.md sections 20.2 and 20.13.4.
//
// Two things are worth a test here, and they are different things. The first is the
// rule the section sets about text: a colour has to be *measured* against the surface it
// sits on, because a grey that reads fine to whoever wrote it can be unreadable to
// somebody else. The second is that the theme is actually built from those tokens -- a
// table nobody consults is a comment with good intentions.

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Window.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Common/GpuTestContext.h"
#include "Editor/ImGui/EditorTokens.h"
#include "Editor/ImGui/ImGuiLayer.h"

#include <doctest.h>
#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <utility>

using namespace Basalt;

namespace
{
	// One comparison per channel, because doctest asks for a binary comparison and a chain
	// of them can only report that something differed.
	void SameChannel(const char* what, float actual, float expected)
	{
		CHECK_MESSAGE(std::abs(actual - expected) < 0.002f, fmt::format("{}: got {:.3f}, expected {:.3f}", what, actual, expected));
	}

	// A style colour against a token, channel by channel.
	void SameColour(const ImGuiStyle& style, const char* what, ImGuiCol colour, ImVec4 expected)
	{
		const ImVec4 actual = style.Colors[colour];
		SameChannel(what, actual.x, expected.x);
		SameChannel(what, actual.y, expected.y);
		SameChannel(what, actual.z, expected.z);
		SameChannel(what, actual.w, expected.w);
	}
} // namespace

TEST_SUITE("Editor")
{
	// Section 20.2.1: "Text on `bg.surface` and `bg.raised` must reach a contrast ratio of
	// 4.5:1 (primary and secondary) and 3:1 (disabled). The values above satisfy this; a
	// new text colour must be checked."
	TEST_CASE("UI: text contrast")
	{
		namespace Ui = Basalt::Editor::Ui;

		const std::pair<const char*, std::uint32_t> surfaces[] = {
			{ "bg.surface", Ui::BgSurface },
			{ "bg.raised",  Ui::BgRaised  },
		};

		struct Reading
		{
			const char* name;
			std::uint32_t colour;
			float minimum;
		};

		// The readings ordinary text can have, and the ratio each must reach.
		const Reading readings[] = {
			{ "text.primary",   Ui::TextPrimary,   4.5f },
			{ "text.secondary", Ui::TextSecondary, 4.5f },
			{ "text.disabled",  Ui::TextDisabled,  3.0f },
		};

		for (const auto& [surfaceName, surface] : surfaces)
		{
			for (const Reading& reading : readings)
			{
				const float ratio = Ui::ContrastRatio(reading.colour, surface);
				CHECK_MESSAGE(ratio >= reading.minimum,
					fmt::format("{} on {} is {:.2f}:1 and needs {:.1f}:1", reading.name, surfaceName, ratio, reading.minimum));
			}

			// The status colours are not held to 4.5:1 -- the rule the section sets is about
			// text -- but they carry meaning, and a meaning at 2:1 is not carried. Three is
			// the bar the section sets for the weakest reading of text, and the lowest status
			// colour on the lighter surface is 3.93:1.
			const std::pair<const char*, std::uint32_t> statuses[] = {
				{ "status.info",    Ui::StatusInfo    },
				{ "status.success", Ui::StatusSuccess },
				{ "status.warning", Ui::StatusWarning },
				{ "status.error",   Ui::StatusError   },
				{ "prefab",         Ui::Prefab        },
				{ "accent",         Ui::Accent        },
			};
			for (const auto& [statusName, status] : statuses)
			{
				const float ratio = Ui::ContrastRatio(status, surface);
				CHECK_MESSAGE(ratio >= 3.0f, fmt::format("{} on {} is {:.2f}:1 and needs 3:1", statusName, surfaceName, ratio));
			}
		}

		// The conversion itself, checked against a value whose bytes are known rather than
		// against the function that produced it: #16191D is 22, 25, 29 over 255.
		const ImVec4 surface = Ui::Colour(Ui::BgSurface);
		CHECK_MESSAGE(std::abs(surface.x - 22.0f / 255.0f) < 0.001f, "the red channel is the token's byte");
		CHECK_MESSAGE(std::abs(surface.y - 25.0f / 255.0f) < 0.001f, "the green channel is the token's byte");
		CHECK_MESSAGE(std::abs(surface.z - 29.0f / 255.0f) < 0.001f, "the blue channel is the token's byte");
		CHECK_MESSAGE(std::abs(surface.w - 1.0f) < 0.001f, "and a token is opaque unless asked for a wash");
		CHECK_MESSAGE(std::abs(Ui::Colour(Ui::Accent, 0.5f).w - 0.5f) < 0.001f, "unless asked for a wash");
	}

	// A token table is only the theme if the theme reads it. This is the check that the
	// style Dear ImGui draws with is the table of section 20.2.1 and not a second opinion.
	TEST_CASE("Editor: the theme's colours are the tokens")
	{
		namespace Ui = Basalt::Editor::Ui;

		Testing::GpuTestContext gpu;
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2{ 64.0f, 64.0f };

		WindowSpecification specification;
		specification.Title = "Token test";
		specification.Width = 64;
		specification.Height = 64;
		Result<Scope<Window>> created = Window::Create(specification, true);
		REQUIRE_MESSAGE(created.IsOk(), "the headless window could not be created");
		Scope<Window> window = std::move(created).GetValue();

		VirtualFileSystem fileSystem;
		Editor::ImGuiLayer layer(gpu.GetGraphicsDevice(), *window, fileSystem);
		// SetFontSize restyles only on a change, so the test asks for a size it does not
		// already have and then back, which is how a preferences change reaches the theme.
		layer.SetFontSize(16);
		layer.SetFontSize(15);

		const ImGuiStyle& style = ImGui::GetStyle();

		SameColour(style, "the text colour is text.primary", ImGuiCol_Text, Ui::Colour(Ui::TextPrimary));
		SameColour(style, "the disabled one is text.disabled", ImGuiCol_TextDisabled, Ui::Colour(Ui::TextDisabled));
		SameColour(style, "a window is bg.surface", ImGuiCol_WindowBg, Ui::Colour(Ui::BgSurface));
		SameColour(style, "a control on it is bg.raised", ImGuiCol_FrameBg, Ui::Colour(Ui::BgRaised));
		SameColour(style, "under the cursor it is bg.lifted", ImGuiCol_FrameBgHovered, Ui::Colour(Ui::BgLifted));
		SameColour(style, "held down it is bg.pressed", ImGuiCol_FrameBgActive, Ui::Colour(Ui::BgPressed));
		SameColour(style, "the only edge is `line`", ImGuiCol_Border, Ui::Colour(Ui::Line));
		SameColour(style, "the accent marks state", ImGuiCol_CheckMark, Ui::Colour(Ui::Accent));
		SameColour(style, "the trough is bg.deepest", ImGuiCol_ScrollbarBg, Ui::Colour(Ui::BgDeepest));
		CHECK_MESSAGE(std::abs(style.WindowRounding - Ui::WindowRounding) < 0.001f, "section 20.2.4's window radius");
		CHECK_MESSAGE(std::abs(style.FrameRounding - Ui::ControlRounding) < 0.001f, "and its control radius");

		// Section 20.5.1 and 20.5.3 name a background for every state of a control and of
		// a row, and open with "No control invents its own". These are the six that a
		// button and a row are drawn with; the accent stays out of a pressed button and
		// out of a hovered row.
		SameColour(style, "a button at rest is bg.raised", ImGuiCol_Button, Ui::Colour(Ui::BgRaised));
		SameColour(style, "under the cursor it is bg.lifted", ImGuiCol_ButtonHovered, Ui::Colour(Ui::BgLifted));
		SameColour(style, "held down it is bg.pressed and not the accent", ImGuiCol_ButtonActive, Ui::Colour(Ui::BgPressed));
		SameColour(style, "a selected row is a wash of the accent", ImGuiCol_HeaderActive, Ui::AccentWash());
		SameColour(style, "a row under the cursor is bg.lifted", ImGuiCol_HeaderHovered, Ui::Colour(Ui::BgLifted));
		SameColour(style, "and a row at rest is bg.lifted too", ImGuiCol_Header, Ui::Colour(Ui::BgLifted));
		// A disabled control is `bg.raised` at 50 percent, which Dear ImGui draws by
		// multiplying the style's alpha rather than by naming a colour.
		CHECK_MESSAGE(
			std::abs(style.DisabledAlpha - 0.5f) < 0.001f, fmt::format("a greyed control is half there, not {:.2f}", style.DisabledAlpha));

		ImGui::DestroyContext();
	}
	// Section 20.2.2: "Truncated text ends with `…` and shows the full text in a tooltip on
	// hover. The font must contain the ellipsis glyph; 10-Editor.md section 10.3.9's `...`
	// workaround is removed." The workaround was removed on the strength of the font the
	// editor ships, so that is the font this checks -- Dear ImGui's own default font is not
	// the one on screen, and it is the one this would pass or fail against by accident.
	TEST_CASE("UI: the editor font has the ellipsis glyph")
	{
		const std::filesystem::path font = std::filesystem::path(BS_TEST_ENGINE_RESOURCES_DIR) / "Fonts" / "Inter-Regular.ttf";
		REQUIRE_MESSAGE(std::filesystem::exists(font), "the font the editor loads is in the repository");

		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2{ 64.0f, 64.0f };
		io.Fonts->AddFontFromFileTTF(font.string().c_str()); // check-allow: string()
		REQUIRE_MESSAGE(io.Fonts->Fonts.Size > 0, "the font loaded");

		CHECK_MESSAGE(io.Fonts->Fonts[0]->IsGlyphInFont(static_cast<ImWchar>(0x2026)),
			"Inter has U+2026, so a waiting reading is an ellipsis and not three dots");

		ImGui::DestroyContext();
	}

} // namespace TEST_SUITE
