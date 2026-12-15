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
		return ImageCompareSettings{ 8, 0.005, 1.0 };
	}

	ImageCompareSettings GetLooseImageCompareSettings()
	{
		// 13 section 13.5.3: --golden-mode loose, for real GPUs.
		return ImageCompareSettings{ 16, 0.02, 3.0 };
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
			const int deltaRed = std::abs(static_cast<int>(expected.Pixels[offset]) - static_cast<int>(actual.Pixels[offset]));
			const int deltaGreen = std::abs(static_cast<int>(expected.Pixels[offset + 1]) - static_cast<int>(actual.Pixels[offset + 1]));
			const int deltaBlue = std::abs(static_cast<int>(expected.Pixels[offset + 2]) - static_cast<int>(actual.Pixels[offset + 2]));
			const int difference = std::max({ deltaRed, deltaGreen, deltaBlue });

			if (difference > settings.PixelThreshold) ++differingPixelCount;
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

		// Step 4: pass if and only if both limits hold. An empty image has no
		// pixels to differ and no error, which trivially passes.
		result.Passed = result.DifferingFraction <= settings.MaxDifferingFraction && result.MeanAbsError < settings.MaxMeanAbsError;
		result.DiffImage = std::move(diffImage);
		return result;
	}
}
