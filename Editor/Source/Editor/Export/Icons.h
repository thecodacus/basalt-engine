// The exported game's icons, docs/design/12-Export.md section 12.3.4.
//
// A project's icon is one square PNG; the three platform layouts want seven
// different PNGs for Windows, one `.icns` for macOS and one 256 px PNG for
// Linux. Everything here is CPU-side and platform-independent: the exporter
// builds the whole set once and the packager writes whichever part a layout
// needs, so a layout cannot end up with an icon of a size no layout asked for.
//
// The source is the author's PNG *file*, not the imported texture (section
// 12.3.4's Source row): the imported texture has been resampled, mipped and
// possibly compressed by the importer, and an icon built from that is an icon
// of a size nobody chose.

#pragma once

#include "Basalt/Core/Base.h"
#include "Basalt/Core/Result.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace Basalt::Editor
{
	// Every icon the platform layouts write, built from one source PNG.
	struct IconSet
	{
		// Section 12.3.4's Windows row: PNG payloads for `RT_ICON` ids 1 to 7, in
		// ascending size.
		static constexpr std::array<uint32_t, 7> WindowsSizes = { 16, 24, 32, 48, 64, 128, 256 };
		// Same order as `WindowsSizes`. Empty when the source could not be decoded.
		std::vector<std::vector<uint8_t>> WindowsPng;

		// macOS `AppIcon.icns`: the whole file, entries in section 12.3.4's order.
		std::vector<uint8_t> Icns;

		// Linux `<Name>.png` at 256 x 256, for the desktop launchers a player
		// writes themselves.
		std::vector<uint8_t> LinuxPng;
	};

	// The width and height of a PNG's `IHDR`, or false when `bytes` is not a PNG.
	// This is the check E012 makes and the one every writer here trusts; it reads
	// 24 bytes and nothing else, which is why a validator can run it on a file it
	// has no intention of decoding.
	[[nodiscard]] bool ReadPngSize(const std::vector<uint8_t>& bytes, uint32_t& width, uint32_t& height);

	// Resamples `sourcePng` into every icon of section 12.3.4.
	//
	// The source must be a square PNG of at least 256 x 256, which is what E012
	// already checked; anything else fails rather than producing an icon that
	// looks wrong at 16 px. Resizing goes through stb_image_resize2's sRGB path,
	// so the colour is right and the alpha stays unpremultiplied (section
	// 12.3.4's Resampling row).
	[[nodiscard]] Result<IconSet> BuildIconSet(const std::filesystem::path& sourcePng);

	// The whole file, or an error naming it. A packager reads the same handful of
	// binaries and libraries every time, so the read lives here rather than in
	// every layout.
	[[nodiscard]] Result<std::vector<uint8_t>> ReadIconFile(const std::filesystem::path& path);
} // namespace Basalt::Editor
