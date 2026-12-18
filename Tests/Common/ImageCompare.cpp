// ImageCompare, docs/design/13-Testing.md section 13.5.3.

#include "Common/ImageCompare.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Basalt::Testing
{
	ImageCompareSettings GetStrictImageCompareSettings()
	{
		// 13 section 13.5.3: --golden-mode strict, the default, for CI with lavapipe.
		return ImageCompareSettings{ 8, 0.005, 1.0, 8, 0.25 };
	}

	ImageCompareSettings GetLooseImageCompareSettings()
	{
		// 13 section 13.5.3: --golden-mode loose, for real GPUs. The local limit is
		// twice the strict one because a different device also moves the pixels along
		// every high-contrast edge, and a tile straddling one can be a third
		// different without anything being wrong.
		return ImageCompareSettings{ 16, 0.02, 3.0, 8, 0.5 };
	}

	ImageCompareResult CompareImages(const Image& expected, const Image& actual, const ImageCompareSettings& settings)
	{
		ImageCompareResult result;
		result.ExpectedWidth = expected.Width;
		result.ExpectedHeight = expected.Height;
		result.ActualWidth = actual.Width;
		result.ActualHeight = actual.Height;

		// Step 1: the sizes must match; the caller reports the failure with
		// the spec's "size mismatch" message.
		if (expected.Width != actual.Width || expected.Height != actual.Height) return result;
		result.SizesMatch = true;

		const size_t pixelCount = static_cast<size_t>(expected.Width) * expected.Height;

		// Section 13.5.3 step 4 counts the differences per tile. A tile covers the
		// pixels of the image it holds, and the tiles on the right and bottom edges
		// are partial, so each tile carries its own pixel count rather than
		// assuming TileSize * TileSize.
		const uint32_t tileSize = settings.TileSize == 0u ? 1u : settings.TileSize;
		const uint32_t tilesX = (expected.Width + tileSize - 1u) / tileSize;
		const uint32_t tilesY = (expected.Height + tileSize - 1u) / tileSize;
		std::vector<uint32_t> tileDiffering(static_cast<size_t>(tilesX) * tilesY, 0u);
		std::vector<uint32_t> tilePixels(static_cast<size_t>(tilesX) * tilesY, 0u);

		// Steps 2 and 3: per-pixel differences, the differing fraction and
		// the mean absolute error. Alpha is ignored. The sums are integers
		// until the division, so the statistics are exact.
		uint64_t absoluteDifferenceSum = 0;
		int differingPixelCount = 0;
		int maxChannelDifference = 0;
		std::vector<uint8_t> diffImage(pixelCount * 4);
		for (size_t pixel = 0; pixel < pixelCount; ++pixel)
		{
			const size_t offset = pixel * 4;
			const size_t tile = (pixel / expected.Width / tileSize) * tilesX + (pixel % expected.Width) / tileSize;
			++tilePixels[tile];
			const int deltaRed = std::abs(static_cast<int>(expected.Pixels[offset]) - static_cast<int>(actual.Pixels[offset]));
			const int deltaGreen = std::abs(static_cast<int>(expected.Pixels[offset + 1]) - static_cast<int>(actual.Pixels[offset + 1]));
			const int deltaBlue = std::abs(static_cast<int>(expected.Pixels[offset + 2]) - static_cast<int>(actual.Pixels[offset + 2]));
			const int difference = std::max({ deltaRed, deltaGreen, deltaBlue });

			if (difference > settings.PixelThreshold)
			{
				++differingPixelCount;
				++tileDiffering[tile];
			}
			maxChannelDifference = std::max(maxChannelDifference, difference);
			absoluteDifferenceSum += static_cast<uint64_t>(deltaRed) + static_cast<uint64_t>(deltaGreen) + static_cast<uint64_t>(deltaBlue);

			// The diff image of 13 section 13.5.3: differing pixels become
			// opaque red; every other pixel becomes the expected pixel's
			// luminance at quarter brightness, rounded to nearest.
			if (difference > settings.PixelThreshold)
			{
				const uint8_t red = static_cast<uint8_t>(std::min(255, difference * 8));
				diffImage[offset] = red;
				diffImage[offset + 1] = 0;
				diffImage[offset + 2] = 0;
				diffImage[offset + 3] = 255;
			}
			else
			{
				const double luminance =
					0.2126 * expected.Pixels[offset] + 0.7152 * expected.Pixels[offset + 1] + 0.0722 * expected.Pixels[offset + 2];
				const uint8_t quarter = static_cast<uint8_t>(std::lround(luminance * 0.25));
				diffImage[offset] = quarter;
				diffImage[offset + 1] = quarter;
				diffImage[offset + 2] = quarter;
				diffImage[offset + 3] = 255;
			}
		}

		result.DifferingPixelCount = differingPixelCount;
		result.MaxChannelDifference = maxChannelDifference;
		if (pixelCount > 0)
		{
			const double total = static_cast<double>(pixelCount);
			result.DifferingFraction = static_cast<double>(differingPixelCount) / total;
			result.MeanAbsError = static_cast<double>(absoluteDifferenceSum) / (3.0 * total);
		}

		// Step 4: the local limit. The densest tile is reported even when it is
		// inside the limit, because it is the first thing to look at when a
		// comparison comes out near the edge.
		for (size_t tile = 0; tile < tilePixels.size(); ++tile)
		{
			if (tilePixels[tile] == 0u)
			{
				continue;
			}
			const double density = static_cast<double>(tileDiffering[tile]) / static_cast<double>(tilePixels[tile]);
			if (density > result.WorstTileDifferingFraction)
			{
				result.WorstTileDifferingFraction = density;
				result.WorstTileX = static_cast<uint32_t>(tile % tilesX) * tileSize;
				result.WorstTileY = static_cast<uint32_t>(tile / tilesX) * tileSize;
			}
			result.SaturatedTileCount += (density > settings.MaxTileDifferingFraction) ? 1 : 0;
		}

		// Step 5: pass if and only if all three limits hold. An empty image has no
		// pixels to differ and no error, which trivially passes.
		result.Passed = result.DifferingFraction <= settings.MaxDifferingFraction && result.MeanAbsError < settings.MaxMeanAbsError &&
			result.SaturatedTileCount == 0;
		result.DiffImage = std::move(diffImage);
		return result;
	}

	size_t CountChangedPixels(const Image& first, const Image& second)
	{
		// Images of different sizes are not comparable, and every pixel of one
		// would differ from a pixel of the other only by index: report that they
		// are as different as an image can be.
		if (first.Width != second.Width || first.Height != second.Height) return static_cast<size_t>(-1);

		size_t count = 0;
		const size_t pixels = static_cast<size_t>(first.Width) * first.Height;
		for (size_t pixel = 0; pixel < pixels; ++pixel)
		{
			const uint8_t* a = &first.Pixels[pixel * 4];
			const uint8_t* b = &second.Pixels[pixel * 4];
			count += (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) ? 1u : 0u;
		}
		return count;
	}
}
