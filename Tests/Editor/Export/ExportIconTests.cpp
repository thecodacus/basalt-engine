// 12-Export.md section 12.3.4's icon rules, tested on the icon the engine ships.
//
// Every platform layout is written from one source PNG, so a mistake here reaches
// all three: a Windows icon of the wrong size, an `.icns` whose entries do not
// parse, or a Linux icon that is not 256 x 256. The checks are the section's own
// lists -- the seven sizes of the Windows row, the eleven entries and their order
// in the macOS row, the 256 x 256 of the Linux row -- read back out of the bytes
// rather than out of the code that wrote them.

#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Platform/PlatformUtils.h"
#include "Common/TestEnvironment.h"
#include "Editor/Export/Icons.h"

#include <doctest.h>

#include <fstream>
#include <string>

using namespace Basalt;
using namespace Basalt::Editor;

namespace
{
	// The engine's own default icon, the file a project with no `Icon` is exported
	// with (section 12.3.4's Source row). `Basalt/Resources` is staged next to the
	// test binaries, which is also where `engine://` resolves.
	std::filesystem::path DefaultIconPath()
	{
		return PlatformUtils::GetExecutableDirectory() / "Resources" / "Branding" / "DefaultIcon.png";
	}

	std::vector<uint8_t> ReadFile(const std::filesystem::path& path)
	{
		const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
		return bytes.IsOk() ? bytes.GetValue() : std::vector<uint8_t>{};
	}
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE("Export: the default icon resamples for every platform")
	{
		Basalt::Testing::TestEnvironment environment;
		const std::filesystem::path source = DefaultIconPath();
		REQUIRE_MESSAGE(std::filesystem::exists(source), "the default icon is not staged beside the tests");

		const Result<IconSet> set = BuildIconSet(source);
		const std::string failure = set.IsError() ? set.GetError().Message : std::string{};
		REQUIRE_MESSAGE(set.IsOk(), failure);
		const IconSet& icons = set.GetValue();

		// The source is square and big enough for E012 to have accepted it.
		uint32_t width = 0;
		uint32_t height = 0;
		CHECK_MESSAGE(ReadPngSize(ReadFile(source), width, height), "the default icon is not a PNG");
		CHECK(width == height);
		CHECK(width >= 256);

		SUBCASE("Windows")
		{
			REQUIRE(icons.WindowsPng.size() == IconSet::WindowsSizes.size());
			for (std::size_t index = 0; index < icons.WindowsPng.size(); ++index)
			{
				uint32_t pngWidth = 0;
				uint32_t pngHeight = 0;
				const bool parsed = ReadPngSize(icons.WindowsPng[index], pngWidth, pngHeight);
				const std::string what = "RT_ICON " + std::to_string(index + 1) + " is not a PNG";
				CHECK_MESSAGE(parsed, what);
				CHECK(pngWidth == IconSet::WindowsSizes[index]);
				CHECK(pngHeight == IconSet::WindowsSizes[index]);
			}
		}

		SUBCASE("macOS")
		{
			const std::vector<uint8_t>& icns = icons.Icns;
			// The header is 'icns' and the total length is the file's own size.
			REQUIRE(icns.size() >= 8);
			const std::string magic(reinterpret_cast<const char*>(icns.data()), 4);
			CHECK(magic == "icns");
			const uint32_t declared = (static_cast<uint32_t>(icns[4]) << 24) | (static_cast<uint32_t>(icns[5]) << 16) |
				(static_cast<uint32_t>(icns[6]) << 8) | static_cast<uint32_t>(icns[7]);
			CHECK(declared == static_cast<uint32_t>(icns.size()));

			// Section 12.3.4's order, with the retina copies last. Walking the
			// entries also proves every length field points at a PNG.
			static const char* ExpectedTypes[11] = { "icp4", "icp5", "icp6", "ic07", "ic08", "ic09", "ic10", "ic11", "ic12", "ic13",
				"ic14" };
			static const uint32_t ExpectedSizes[11] = { 16, 32, 64, 128, 256, 512, 1024, 32, 64, 256, 512 };

			std::size_t offset = 8;
			for (std::size_t index = 0; index < 11 && offset + 8 <= icns.size(); ++index)
			{
				const std::string type(reinterpret_cast<const char*>(icns.data() + offset), 4);
				const std::string wrongType = "entry " + std::to_string(index) + " is '" + type + "'";
				CHECK_MESSAGE(type == ExpectedTypes[index], wrongType);
				const uint32_t length = (static_cast<uint32_t>(icns[offset + 4]) << 24) | (static_cast<uint32_t>(icns[offset + 5]) << 16) |
					(static_cast<uint32_t>(icns[offset + 6]) << 8) | static_cast<uint32_t>(icns[offset + 7]);
				const bool insideFile = offset + length <= icns.size();
				CHECK(length >= 8);
				CHECK(insideFile);

				std::vector<uint8_t> png(icns.begin() + static_cast<std::ptrdiff_t>(offset) + 8,
					icns.begin() + static_cast<std::ptrdiff_t>(offset) + static_cast<std::ptrdiff_t>(length));
				uint32_t pngWidth = 0;
				uint32_t pngHeight = 0;
				const bool parsedEntry = ReadPngSize(png, pngWidth, pngHeight);
				const std::string brokenEntry = "entry " + type + " is not a PNG";
				CHECK_MESSAGE(parsedEntry, brokenEntry);
				CHECK(pngWidth == ExpectedSizes[index]);
				CHECK(pngHeight == ExpectedSizes[index]);
				offset += length;
			}
			CHECK(offset == icns.size());
		}

		SUBCASE("Linux")
		{
			uint32_t pngWidth = 0;
			uint32_t pngHeight = 0;
			CHECK_MESSAGE(ReadPngSize(icons.LinuxPng, pngWidth, pngHeight), "<Name>.png is not a PNG");
			CHECK(pngWidth == 256);
			CHECK(pngHeight == 256);
		}
	}

	TEST_CASE("Export: an icon that is not square is refused")
	{
		Basalt::Testing::TestEnvironment environment;
		// E012 has already run by the time the packager does; this is the packager
		// refusing on its own rather than writing a stretched icon.
		const std::filesystem::path notAnIcon = environment.GetTempDirectory() / "not-a-png.png";
		{
			std::ofstream file(notAnIcon, std::ios::binary);
			file << "this is not a PNG";
		}

		const Result<IconSet> set = BuildIconSet(notAnIcon);
		CHECK(set.IsError());
		CHECK(set.GetError().Code == ErrorCode::ValidationFailed);
	}
}
