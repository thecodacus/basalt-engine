// ImageCompare, docs/design/13-Testing.md section 13.5.3.
//
// The golden-image comparison algorithm: per-pixel channel differences
// against a pixel threshold, the differing fraction and the mean absolute
// error, all against the limits of the current golden mode (strict or
// loose). The diff image of section 13.5.3 marks the differing pixels red
// over a quarter-brightness luminance of the expected image.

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

	// The three comparison settings of 13 section 13.5.3: the pixel
	// threshold (0-255), the maximum differing fraction and the maximum
	// mean absolute error in 0-255 units.
	struct ImageCompareSettings
	{
		int PixelThreshold = 8;
		double MaxDifferingFraction = 0.005;
		double MaxMeanAbsError = 1.0;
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

		// The diff image of 13 section 13.5.3: RGBA8, rows top to bottom.
		// Filled whenever the sizes match. A differing pixel becomes opaque
		// red (min(255, d * 8), 0, 0, 255); every other pixel becomes the
		// expected pixel's luminance at quarter brightness - L / 4 rounded
		// to nearest, with L = 0.2126R + 0.7152G + 0.0722B - in R, G and B,
		// fully opaque.
		std::vector<uint8_t> DiffImage;
	};

	// Compares `expected` with `actual` exactly as 13 section 13.5.3 steps
	// 1 to 4 specify. Alpha is ignored throughout.
	ImageCompareResult CompareImages(const Image& expected, const Image& actual, const ImageCompareSettings& settings);
}
