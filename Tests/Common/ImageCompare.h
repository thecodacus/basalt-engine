// ImageCompare, docs/design/13-Testing.md section 13.5.3.
//
// The golden-image comparison algorithm: per-pixel channel differences
// against a pixel threshold, the differing fraction and the mean absolute
// error, all against the limits of the current golden mode (strict or
// loose), plus the local limit of section 13.5.3 step 4, which holds the
// differing-pixel budget to one region of the image at a time. The diff
// image of section 13.5.3 marks the differing pixels red over a
// quarter-brightness luminance of the expected image.

#pragma once

#include <cstdint>
#include <vector>

namespace Basalt::Testing
{
	// One RGBA8 image, rows top to bottom (13 section 13.5.1).
	struct Image
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		std::vector<uint8_t> Pixels; // Width * Height * 4 bytes, row-major
	};

	// The comparison settings of 13 section 13.5.3: the pixel threshold
	// (0-255), the maximum differing fraction, the maximum mean absolute error
	// in 0-255 units, and the two local limits of step 4 -- the edge length of
	// the tiles the image is divided into, and the largest fraction of one tile
	// that may differ. The local limits are what makes the differing-pixel
	// budget a budget spread over the image rather than an average: a frame
	// whose differences all sit in one 8x8 block has a rendering defect, not
	// noise, whatever the whole-image fraction says.
	struct ImageCompareSettings
	{
		int PixelThreshold = 8;
		double MaxDifferingFraction = 0.005;
		double MaxMeanAbsError = 1.0;
		uint32_t TileSize = 8;
		double MaxTileDifferingFraction = 0.25;
	};

	// The settings of the two golden modes (13 section 13.5.3): strict for
	// CI with lavapipe, loose for real GPUs.
	ImageCompareSettings GetStrictImageCompareSettings();
	ImageCompareSettings GetLooseImageCompareSettings();

	struct ImageCompareResult
	{
		bool Passed = false;

		// False when the sizes differ; the caller reports that as
		// "size mismatch <W>x<H> vs <W>x<H>" (13 section 13.5.3 step 1).
		bool SizesMatch = false;

		uint32_t ExpectedWidth = 0;
		uint32_t ExpectedHeight = 0;
		uint32_t ActualWidth = 0;
		uint32_t ActualHeight = 0;

		// The comparison statistics of 13 section 13.5.3, valid when the
		// sizes match: the number and fraction of differing pixels, the mean
		// absolute error and the largest channel difference.
		int DifferingPixelCount = 0;
		double DifferingFraction = 0.0;
		double MeanAbsError = 0.0;
		int MaxChannelDifference = 0;

		// Section 13.5.3 step 4: how many tiles are over the local limit, and
		// the densest one with its top-left corner, which is what a failure
		// message points at. A tile is measured over the pixels it actually
		// holds, so the partial tiles on the right and bottom edges are not
		// penalised for being small.
		int SaturatedTileCount = 0;
		double WorstTileDifferingFraction = 0.0;
		uint32_t WorstTileX = 0;
		uint32_t WorstTileY = 0;

		// The diff image of 13 section 13.5.3: RGBA8, rows top to bottom.
		// Filled whenever the sizes match. A differing pixel becomes opaque
		// red (min(255, d * 8), 0, 0, 255); every other pixel becomes the
		// expected pixel's luminance at quarter brightness - L / 4 rounded
		// to nearest, with L = 0.2126R + 0.7152G + 0.0722B - in R, G and B,
		// fully opaque.
		std::vector<uint8_t> DiffImage;
	};

	// Compares `expected` with `actual` exactly as 13 section 13.5.3 steps
	// 1 to 5 specify. Alpha is ignored throughout.
	ImageCompareResult CompareImages(const Image& expected, const Image& actual, const ImageCompareSettings& settings);

	// How many pixels differ in RGB, with no threshold: 0 means the two images
	// are the same picture. The frame-comparison tests of 13 section 13.2.3 use
	// it to decide whether two captures of one state agree, which is how they
	// wait for a frame to settle (6 section 6.12.2 step 3's readback lags the
	// frame that wrote it). Two images of different sizes differ everywhere.
	size_t CountChangedPixels(const Image& first, const Image& second);
}
