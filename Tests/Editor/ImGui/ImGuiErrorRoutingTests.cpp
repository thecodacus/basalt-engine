// Dear ImGui's recoverable-error routing, docs/design/20-EditorUX.md section 20.13.3.
//
// The routing is what makes every other UI test a UI test: ImGui recovers from a
// window that overruns its bounds, a missing End() or an ID stack that does not
// balance, and unless the message becomes an Error in the log the test environment's
// unexpected-error check never sees it and the panel simply draws wrong. So the
// routing itself is under test -- one deliberate ImGui mistake, and the log says so.

#include "Editor/ImGui/ImGuiErrorRouting.h"

#include "Basalt/Core/Log.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>
#include <imgui.h>

#include <string>
#include <vector>

using Basalt::LogLevel;
using Basalt::LogRecord;

namespace
{
	std::vector<std::string> ErrorsWithTag(const Basalt::Testing::TestEnvironment& environment, const std::string& tag)
	{
		std::vector<std::string> messages;
		for (const LogRecord& record : environment.GetLogRecords(LogLevel::Error))
			if (record.Tag == tag) messages.push_back(record.Message);
		return messages;
	}
} // namespace

TEST_SUITE_BEGIN("Editor");
TEST_CASE("Editor: an ImGui recoverable error is an Error in the log")
{
	Basalt::Testing::TestEnvironment environment;
	environment.ExpectLogError("ImGui", "IsItemHovered", 1);

	ImGui::CreateContext();
	ImGui::GetIO().IniFilename = nullptr;
	ImGui::GetIO().DisplaySize = ImVec2{ 400.0f, 300.0f };
	// The engine's backend uploads the atlas itself (ImGuiRendererNvrhi.cpp), so Dear
	// ImGui is told not to expect the legacy GetTexData path.
	ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	ImGui::GetIO().Fonts->AddFontDefault();
	Basalt::Editor::InstallImGuiErrorRouting();
	// A test reports every error of a frame instead of ending the run at the first, so
	// the debug build's assert is turned back off here.
	ImGui::GetIO().ConfigErrorRecoveryEnableAssert = false;
	ImGui::NewFrame();

	ImGui::Begin("Wrong");
	ImGui::Text("a widget the test hovers with flags that do not exist");
	// Flags outside ImGuiHoveredFlags_AllowedMaskForIsItemHovered: ImGui recovers,
	// reports it and answers as if the item were not hovered.
	ImGui::IsItemHovered(static_cast<ImGuiHoveredFlags>(1 << 30));
	ImGui::End();

	ImGui::EndFrame();
	ImGui::DestroyContext();

	const std::vector<std::string> errors = ErrorsWithTag(environment, "ImGui");
	REQUIRE_MESSAGE(errors.size() == 1, "one Error under the tag \"ImGui\", and nothing else");
	CHECK(errors.front().find("IsItemHovered") != std::string::npos);
}

TEST_CASE("Editor: a frame with nothing wrong in it logs no ImGui error")
{
	Basalt::Testing::TestEnvironment environment;

	ImGui::CreateContext();
	ImGui::GetIO().IniFilename = nullptr;
	ImGui::GetIO().DisplaySize = ImVec2{ 400.0f, 300.0f };
	ImGui::GetIO().ConfigErrorRecoveryEnableAssert = false;
	ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	ImGui::GetIO().Fonts->AddFontDefault();
	Basalt::Editor::InstallImGuiErrorRouting();
	ImGui::NewFrame();
	ImGui::Begin("Clean");
	ImGui::Text("a window that does what it says");
	ImGui::End();
	ImGui::EndFrame();
	ImGui::DestroyContext();

	// The other half of the routing: a test that fails on any ImGui error is only a UI
	// test if a clean frame is silent, and a routing that fires always would fail every
	// panel test for the wrong reason.
	CHECK(ErrorsWithTag(environment, "ImGui").empty());
}
TEST_SUITE_END;
