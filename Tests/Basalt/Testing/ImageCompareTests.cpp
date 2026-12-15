// "Testing: image compare thresholds", docs/design/13-Testing.md section
// 13.3.2, running the comparison algorithm of section 13.5.3 in strict mode.
//
// The reference image spans the full 0..255 range like a real render: the
// every-channel +1 and +2 perturbations saturate at 255, and that saturation
// is what puts +1 strictly below the strict-mode mean-error limit of 1.0 and
// +2 above it - the pass condition of section 13.5.3 step 4 is "fraction <=
// limit AND mean error < limit".

#include "Common/ImageCompare.h"

#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
	constexpr uint32_t Width = 640;
	constexpr uint32_t Height = 360;

	// The 640x360 reference image: a horizontal R ramp, a vertical G ramp
	// and a constant B of 128.
	Basalt::Testing::Image MakeReferenceImage()
	{
		Basalt::Testing::Image image;
		image.Width = Width;
		image.Height = Height;
		image.Pixels.resize(static_cast<size_t>(Width) * Height * 4);
		for (uint32_t y = 0; y < Height; ++y)
		{
			for (uint32_t x = 0; x < Width; ++x)
			{
				uint8_t* pixel = &image.Pixels[(static_cast<size_t>(y) * Width + x) * 4];
				pixel[0] = static_cast<uint8_t>((255u * x) / (Width - 1));
				pixel[1] = static_cast<uint8_t>((255u * y) / (Height - 1));
				pixel[2] = 128;
				pixel[3] = 255;
			}
		}
		return image;
	}

	// Adds `delta` to the blue channel of every `stride`-th pixel and records
	// which pixels those are. The constant B of 128 never saturates, so every
	// touched pixel differs by exactly `delta` in one channel.
	int PerturbEveryNthBlue(Basalt::Testing::Image& image, int stride, int delta, std::vector<bool>& perturbed)
	{
		int touched = 0;
		const size_t pixelCount = static_cast<size_t>(image.Width) * image.Height;
		perturbed.assign(pixelCount, false);
		for (size_t index = 0; index < pixelCount; index += static_cast<size_t>(stride))
		{
			image.Pixels[index * 4 + 2] = static_cast<uint8_t>(128 + delta);
			perturbed[index] = true;
			++touched;
		}
		return touched;
	}

	// Adds `delta` to every RGB channel, saturating at 255. Alpha is ignored
	// by the comparison (13 section 13.5.3 step 2) and stays untouched.
	void ShiftRgb(Basalt::Testing::Image& image, int delta)
	{
		for (size_t offset = 0; offset < image.Pixels.size(); offset += 4)
		{
			for (int channel = 0; channel < 3; ++channel)
			{
				const int value = static_cast<int>(image.Pixels[offset + channel]) + delta;
				image.Pixels[offset + channel] = static_cast<uint8_t>(std::min(255, value));
			}
		}
	}
}

TEST_SUITE("Unit")
{
	TEST_CASE("Testing: image compare thresholds")
	{
		// The mode table of 13 section 13.5.3.
		const Basalt::Testing::ImageCompareSettings strict = Basalt::Testing::GetStrictImageCompareSettings();
		CHECK(strict.PixelThreshold == 8);
		CHECK(strict.MaxDifferingFraction == 0.005);
		CHECK(strict.MaxMeanAbsError == 1.0);
		const Basalt::Testing::ImageCompareSettings loose = Basalt::Testing::GetLooseImageCompareSettings();
		CHECK(loose.PixelThreshold == 16);
		CHECK(loose.MaxDifferingFraction == 0.02);
		CHECK(loose.MaxMeanAbsError == 3.0);

		const Basalt::Testing::Image reference = MakeReferenceImage();

		// 1. The image compared with itself passes with zero statistics.
		const Basalt::Testing::ImageCompareResult self = Basalt::Testing::CompareImages(reference, reference, strict);
		CHECK(self.SizesMatch);
		CHECK(self.Passed);
		CHECK(self.DifferingPixelCount == 0);
		CHECK(self.DifferingFraction == 0.0);
		CHECK(self.MeanAbsError == 0.0);
		CHECK(self.MaxChannelDifference == 0);

		// 2. A copy with 0.4% of the pixels off by 9 passes: 918 of 230400
		// pixels differ (0.398% <= 0.5%) and the mean error stays far below
		// its limit.
		Basalt::Testing::Image offBy9 = reference;
		std::vector<bool> perturbed04; // The diff-image check below uses the 0.6% set.
		const int touched04 = PerturbEveryNthBlue(offBy9, 251, 9, perturbed04);
		CHECK(touched04 == 918);
		const Basalt::Testing::ImageCompareResult result04 = Basalt::Testing::CompareImages(reference, offBy9, strict);
		CHECK(result04.Passed);
		CHECK(result04.DifferingPixelCount == 918);
		CHECK(result04.DifferingFraction <= strict.MaxDifferingFraction);
		CHECK(result04.MaxChannelDifference == 9);

		// 3. A copy with 0.6% off by 9 fails on the differing fraction: 1380
		// of 230400 pixels differ (0.599% > 0.5%), while the mean error is
		// still far below its limit.
		Basalt::Testing::Image offBy9More = reference;
		std::vector<bool> perturbed;
		const int touched06 = PerturbEveryNthBlue(offBy9More, 167, 9, perturbed);
		CHECK(touched06 == 1380);
		const Basalt::Testing::ImageCompareResult result06 = Basalt::Testing::CompareImages(reference, offBy9More, strict);
		CHECK_FALSE(result06.Passed);
		CHECK(result06.DifferingPixelCount == 1380);
		CHECK(result06.DifferingFraction > strict.MaxDifferingFraction);
		CHECK(result06.MeanAbsError < strict.MaxMeanAbsError);

		// 4. Every channel +1 passes: no pixel differs (1 <= 8) and the mean
		// error stays strictly below 1.0 because the 255 values saturate.
		Basalt::Testing::Image plus1 = reference;
		ShiftRgb(plus1, 1);
		const Basalt::Testing::ImageCompareResult resultPlus1 = Basalt::Testing::CompareImages(reference, plus1, strict);
		CHECK(resultPlus1.Passed);
		CHECK(resultPlus1.DifferingPixelCount == 0);
		CHECK(resultPlus1.MaxChannelDifference == 1);
		CHECK(resultPlus1.MeanAbsError < 1.0);

		// 5. Every channel +2 fails on the mean error: still no pixel differs,
		// but the mean error is at least 1.0.
		Basalt::Testing::Image plus2 = reference;
		ShiftRgb(plus2, 2);
		const Basalt::Testing::ImageCompareResult resultPlus2 = Basalt::Testing::CompareImages(reference, plus2, strict);
		CHECK_FALSE(resultPlus2.Passed);
		CHECK(resultPlus2.DifferingPixelCount == 0);
		CHECK(resultPlus2.DifferingFraction <= strict.MaxDifferingFraction);
		CHECK(resultPlus2.MeanAbsError >= 1.0);

		// 6. An image of another size fails before any comparison.
		Basalt::Testing::Image smaller;
		smaller.Width = Width - 320;
		smaller.Height = Height - 180;
		smaller.Pixels.assign(static_cast<size_t>(smaller.Width) * smaller.Height * 4, 0);
		const Basalt::Testing::ImageCompareResult sizeMismatch = Basalt::Testing::CompareImages(reference, smaller, strict);
		CHECK_FALSE(sizeMismatch.SizesMatch);
		CHECK_FALSE(sizeMismatch.Passed);
		CHECK(sizeMismatch.ExpectedWidth == Width);
		CHECK(sizeMismatch.ActualWidth == smaller.Width);
		CHECK(sizeMismatch.DiffImage.empty()); // No diff image without matching sizes.

		// 7. The diff image of the 0.6% failure marks exactly the differing
		// pixels red - (min(255, 9 * 8), 0, 0, 255) - and every other pixel
		// the expected pixel's luminance at quarter brightness.
		CHECK(result06.DiffImage.size() == reference.Pixels.size());
		size_t redCount = 0;
		for (size_t index = 0; index < perturbed.size(); ++index)
		{
			const size_t offset = index * 4;
			const uint8_t* diff = &result06.DiffImage[offset];
			if (perturbed[index])
			{
				const bool isRed = diff[0] == 72 && diff[1] == 0 && diff[2] == 0 && diff[3] == 255;
				CHECK_MESSAGE(isRed, "differing pixel " << index << " must be opaque red");
				++redCount;
			}
			else
			{
				const double luminance =
					0.2126 * reference.Pixels[offset] + 0.7152 * reference.Pixels[offset + 1] + 0.0722 * reference.Pixels[offset + 2];
				const uint8_t quarter = static_cast<uint8_t>(std::lround(luminance * 0.25));
				const bool isQuarterLuminance = diff[0] == quarter && diff[1] == quarter && diff[2] == quarter && diff[3] == 255;
				CHECK_MESSAGE(isQuarterLuminance, "pixel " << index << " must show the quarter-brightness expected luminance");
			}
		}
		CHECK(redCount == 1380);
	}
}
