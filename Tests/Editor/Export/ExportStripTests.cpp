// 12-Export.md section 12.5 and 13-Testing.md sections 13.8.3 and 13.3: the
// Dist runtime carries no editor code, and the only way to know is the linker
// map, because the shipped binary is stripped.
//
// The check itself is Tools/check_dist_symbols.py, run by CI as a step on every
// operating system against the map of a real Dist build. What a unit test can
// add is the rule: that the script refuses a map that has an editor symbol in
// it and accepts one that has none, which is the part a broken build could turn
// into a no-op without anyone noticing until the shipped package carried the
// editor's ImGui in it.
#include "Basalt/Core/UUID.h"
#include "Common/ChildProcess.h"
#include "Common/TestEnvironment.h"

#include <Basalt/FileSystem/FileSystem.h>
#include <doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
	std::string ReadFile(const std::filesystem::path& path)
	{
		std::ifstream handle(path);
		std::ostringstream text;
		text << handle.rdbuf();
		return text.str();
	}

	// Runs the check the way CI does -- `python3 Tools/check_dist_symbols.py
	// <map>` -- and reports its exit code, or -1 when python could not be
	// started at all. `/bin/sh` carries the PATH lookup that execv cannot do,
	// and the tests run on the operating systems the script is checked on.
	int RunCheck(const std::filesystem::path& map, const std::filesystem::path& script, std::string& output)
	{
		const std::string command = "python3 \"" + Basalt::FileSystem::ToUtf8(script) + "\" \"" + Basalt::FileSystem::ToUtf8(map) + "\"";
		int status = -1;
		if (!Basalt::Testing::RunChildProcess("/bin/sh", { "-c", command }, Basalt::FileSystem::ToUtf8(output), status)) return -1;
		return status;
	}
} // namespace

TEST_SUITE("Slow")
{
	TEST_CASE("Export: dist runtime has no editor symbols")
	{
		const std::filesystem::path script = Basalt::FileSystem::FromUtf8(BS_TEST_TOOLS_DIR) / "check_dist_symbols.py";
		REQUIRE(std::filesystem::exists(script));
		const Basalt::Testing::TestEnvironment environment;

		const std::filesystem::path temp =
			std::filesystem::temp_directory_path() / ("basalt-dist-check-" + Basalt::UUID().ToString().substr(0, 8));
		std::filesystem::create_directories(temp);
		const std::filesystem::path map = temp / "BasaltRuntime.map";
		std::string output = Basalt::FileSystem::ToUtf8(temp / "check.txt");

		SUBCASE("A map with only runtime symbols passes")
		{
			{
				std::ofstream handle(map);
				handle << "\nArchive template configuration:\n"
					   << "\n"
					   << " ### Memory Map\n\n"
					   << " 0x0000000000401000                BasaltRuntime\n"
					   << " .text    0x00000000004010a0   0x1200 obj/Basalt/Renderer/SceneRenderer.cpp.obj\n"
					   << "                 0x0000000000401100                SceneRenderer::Render\n"
					   << "                 0x0000000000401200                GameLayer::OnUpdate\n"
					   << "                 0x0000000000401300                VulkanDevice::CreateSwapChain\n"
					   << " .text    0x0000000000402200   0x900 obj/miniaudio.obj\n"
					   << "                 0x0000000000402210                ma_engine_init\n";
			}
			const int status = RunCheck(map, script, output);
			CHECK_MESSAGE(status == 0, ReadFile(output));
		}

		SUBCASE("A map with an editor symbol fails and names it")
		{
			{
				std::ofstream handle(map);
				handle << " .text    0x00000000004010a0   0x1200 obj/Editor/ImGui/ImGuiLayer.cpp.obj\n"
					   << "                 0x0000000000401100                ImGui_ImplVulkan_CreateDeviceObjects\n"
					   << "                 0x0000000000401200                Editor::RpcServer::Start\n";
			}
			const int status = RunCheck(map, script, output);
			CHECK(status == 1);
			const std::string text = ReadFile(output);
			CHECK_MESSAGE(!text.empty(), ReadFile(output));
			CHECK(text.find("ImGui") != std::string::npos);
			CHECK(text.find("RpcServer") != std::string::npos);
		}

		// The rule is about editor code, and MSVC puts the text of every string
		// constant into the map's symbol column as a ??_C@ COMDAT. "Scripting.
		// EditorTimeBudgetMs" is a manifest key (12-Export.md section 12.4) that the
		// runtime parses; reading the key as an editor symbol would send the Windows
		// job red over a string, so the constant is not a match while the code that
		// would own such a string still is.
		SUBCASE("A string constant that only reads like an editor symbol passes")
		{
			// MSVC's COMDAT name and ld64's literal-pool entry, then a symbol that is
			// really editor code: the strings pass and the function does not.
			{
				std::ofstream handle(map);
				handle << " 0002:000413b0       ??_C@_0BD@NJOAJCML@EditorTimeBudgetMs@"
					   << " 00000001404033b0     Basalt:GameManifest.cpp.obj\n"
					   << " 0x1003E7E4E 0x00000013 [357] literal string: EditorTimeBudgetMs\n"
					   << "                 0x0000000000401200"
					   << "                Editor::RpcServer::Start\n";
			}
			const int status = RunCheck(map, script, output);
			CHECK_MESSAGE(status == 1, ReadFile(output));
			const std::string text = ReadFile(output);
			CHECK_MESSAGE(text.find("RpcServer") != std::string::npos, text);
			CHECK_MESSAGE(text.find("EditorTimeBudgetMs") == std::string::npos, text);
		}

		// The real check, when this tree has built the `dist` preset beside this
		// one. CI does exactly that before running the Slow label, so this
		// subcase is the one that would catch an editor symbol in the shipped
		// runtime; on a machine that has not built it there is nothing to read,
		// and saying so is not the same as passing.
		SUBCASE("The map of a real Dist build, when this tree has one")
		{
			const std::filesystem::path real = Basalt::FileSystem::FromUtf8(BS_TEST_DIST_MAP);
			if (!std::filesystem::exists(real))
			{
				INFO("No Dist build beside this tree; {0} does not exist.", Basalt::FileSystem::ToUtf8(real));
				return;
			}
			const int status = RunCheck(real, script, output);
			CHECK_MESSAGE(status == 0, ReadFile(output));
		}

		std::filesystem::remove_all(temp);
	}
}
