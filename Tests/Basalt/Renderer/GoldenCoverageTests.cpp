// Golden coverage, 13-Testing.md sections 13.3.2 and 13.6.4.
//
// The goldens a machine generates and the enums that decide how many of them there
// are drift apart quietly: a view or a preset added to an enum has no image until
// somebody runs `--update-goldens`, and a view removed leaves its image behind
// forever, compared by nobody. This case is the cheap half of the check that stops
// both: it needs no device, so it runs in the Unit label and on every commit.
//
// What it does not check is the pixels. `Renderer: golden debug views` and
// `Renderer: golden quality presets` are the tests that compare images; this one
// only asks whether they exist and whether the manifest knows about them.

#include "Basalt/Core/Log.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <doctest.h>

#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The committed golden images (Tests/CMakeLists.txt); tests never depend on the
// working directory (13 section 2.2.8).
#ifndef BS_TEST_GOLDEN_DIR
#error "BS_TEST_GOLDEN_DIR is not defined; Tests/CMakeLists.txt sets it"
#endif

TEST_SUITE("Unit")
{
	TEST_CASE("Renderer: golden coverage")
	{
		const std::filesystem::path directory{ BS_TEST_GOLDEN_DIR };

		// The manifest first: without it there is nothing to compare, and a missing
		// manifest is a finding rather than an empty result.
		const std::filesystem::path manifestPath = directory / "manifest.json";
		REQUIRE(std::filesystem::exists(manifestPath));
		const auto document = Basalt::Json::ParseFile(manifestPath);
		REQUIRE(document.IsOk());
		const Basalt::Json::Document& manifest = document.GetValue();
		REQUIRE(manifest.contains("Goldens"));
		REQUIRE(manifest["Goldens"].is_array());

		std::set<std::string> listed;
		for (const auto& entry : manifest["Goldens"])
		{
			CAPTURE(entry);
			REQUIRE(entry.contains("Name"));
			const std::string name = entry["Name"].get<std::string>();
			listed.insert(name);

			// Every listed golden is a file. A manifest entry without one is a test that
			// can never pass, and the two ways it happens -- a rename that missed the
			// manifest and a golden deleted by hand -- both leave a red GPU suite.
			INFO("golden image for '", name, "'");
			CHECK(std::filesystem::exists(directory / (name + ".png")));

			// Sizes and the frame are what the capture used; they are here so a reader
			// can regenerate one golden by hand.
			INFO("size of '", name, "'");
			CHECK(entry.contains("Width"));
			CHECK(entry.contains("Height"));
		}

		// Every value of the two enums that have a golden per value. The names come from
		// the reflection tables, so a value added to an enum without a golden fails here
		// rather than silently missing from the image tests.
		for (std::string_view view : Basalt::Reflection::EnumTraits<Basalt::DebugViewMode>::Names)
		{
			const std::string name = "Renderer_DebugView_" + std::string(view);
			INFO("debug view golden '", name, "'");
			CHECK(listed.contains(name));
		}

		for (std::string_view quality : Basalt::Reflection::EnumTraits<Basalt::FrameQuality>::Names)
		{
			const std::string name = "Renderer_Quality_" + std::string(quality);
			INFO("quality preset golden '", name, "'");
			CHECK(listed.contains(name));
		}

		// And the other way round: a listed golden of either family whose value the enum
		// no longer has. Such a file is compared by nobody, and the next person to add a
		// view will assume it is live.
		const std::string_view families[] = { "Renderer_DebugView_", "Renderer_Quality_" };
		for (std::string_view family : families)
		{
			for (const std::string& name : listed)
			{
				if (name.size() <= family.size() || name.compare(0, family.size(), family) != 0)
				{
					continue;
				}
				const std::string suffix = name.substr(family.size());
				bool known = false;
				for (std::string_view view : Basalt::Reflection::EnumTraits<Basalt::DebugViewMode>::Names)
				{
					known = known || view == suffix;
				}
				for (std::string_view quality : Basalt::Reflection::EnumTraits<Basalt::FrameQuality>::Names)
				{
					known = known || quality == suffix;
				}
				INFO("stale golden '", name, "'");
				CHECK(known);
			}
		}
	}
}
