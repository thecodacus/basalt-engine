// "Testing: image compare thresholds", docs/design/13-Testing.md section
// 13.3.2, running the comparison algorithm of section 13.5.3 in strict mode.
//
// The reference image spans the full 0..255 range like a real render: the
// every-channel +1 and +2 perturbations saturate at 255, and that saturation
// is what puts +1 strictly below the strict-mode mean-error limit of 1.0 and
// +2 above it - the pass condition of section 13.5.3 step 5 is "fraction <=
// limit AND mean error < limit AND no tile over the local limit".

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

	TEST_CASE("Testing: image compare rejects a clustered difference")
	{
		// 13 section 13.5.3 step 4. The differing-pixel budget is a budget spread
		// over the image, not an average: the same number of differing pixels has
		// to pass when they are scattered and fail when they sit in one place. A
		// hole in one mesh, a shadow that stopped being cast or a material slot
		// that resolved to the wrong asset differs from its golden in a small
		// localised patch, and a whole-image fraction lets all three through.
		const Basalt::Testing::ImageCompareSettings strict = Basalt::Testing::GetStrictImageCompareSettings();
		CHECK(strict.TileSize == 8);
		CHECK(strict.MaxTileDifferingFraction == 0.25);
		const Basalt::Testing::ImageCompareSettings loose = Basalt::Testing::GetLooseImageCompareSettings();
		CHECK(loose.TileSize == 8);
		CHECK(loose.MaxTileDifferingFraction == 0.5);

		const Basalt::Testing::Image reference = MakeReferenceImage();
		// The constant blue of 128 never saturates, so a blue of 137 differs by 9:
		// over the strict pixel threshold of 8, under the loose one of 16.
		auto blueAt = [&reference](uint32_t x, uint32_t y) -> size_t { return (static_cast<size_t>(y) * reference.Width + x) * 4 + 2; };

		// 1. One tile entirely different: 64 pixels of 230400, a whole-image
		// fraction of 0.028% against a 0.5% limit, and a mean error far below its
		// own. It fails on the local limit alone, at the tile that was perturbed.
		// The block is aligned to the tile grid; a block that straddles two tiles
		// is a different measurement and would not isolate the case.
		Basalt::Testing::Image block = reference;
		for (uint32_t y = 96; y < 104; ++y)
		{
			for (uint32_t x = 200; x < 208; ++x)
			{
				block.Pixels[blueAt(x, y)] = 137;
			}
		}
		const Basalt::Testing::ImageCompareResult blockResult = Basalt::Testing::CompareImages(reference, block, strict);
		CHECK_FALSE(blockResult.Passed);
		CHECK(blockResult.DifferingPixelCount == 64);
		CHECK(blockResult.DifferingFraction <= strict.MaxDifferingFraction);
		CHECK(blockResult.MeanAbsError < strict.MaxMeanAbsError);
		CHECK(blockResult.SaturatedTileCount == 1);
		CHECK(blockResult.WorstTileDifferingFraction == doctest::Approx(1.0));
		CHECK(blockResult.WorstTileX == 200);
		CHECK(blockResult.WorstTileY == 96);

		// 2. Eight tiles each holding one differing pixel: eight times fewer
		// differing pixels than case 1 and a sixth of the density, and it passes.
		// This is the distribution the whole-image fraction always meant.
		Basalt::Testing::Image scattered = reference;
		for (uint32_t tile = 0; tile < 8u; ++tile)
		{
			scattered.Pixels[blueAt(100u + tile * 8u + 3u, 103u)] = 137;
		}
		const Basalt::Testing::ImageCompareResult scatteredResult = Basalt::Testing::CompareImages(reference, scattered, strict);
		CHECK(scatteredResult.Passed);
		CHECK(scatteredResult.DifferingPixelCount == 8);
		CHECK(scatteredResult.SaturatedTileCount == 0);
		CHECK(scatteredResult.WorstTileDifferingFraction == doctest::Approx(1.0 / 64.0));

		// 3. Exactly a quarter of one tile passes and 18 of its 64 pixels fail:
		// the limit is on the density, not on whether anything differs.
		Basalt::Testing::Image quarter = reference;
		for (uint32_t y = 40; y < 42; ++y)
		{
			for (uint32_t x = 40; x < 48; ++x)
			{
				quarter.Pixels[blueAt(x, y)] = 137;
			}
		}
		CHECK(Basalt::Testing::CompareImages(reference, quarter, strict).Passed);

		Basalt::Testing::Image over = reference;
		for (uint32_t y = 40; y < 43; ++y)
		{
			for (uint32_t x = 40; x < 46; ++x)
			{
				over.Pixels[blueAt(x, y)] = 137;
			}
		}
		const Basalt::Testing::ImageCompareResult overResult = Basalt::Testing::CompareImages(reference, over, strict);
		CHECK_FALSE(overResult.Passed);
		CHECK(overResult.DifferingPixelCount == 18);
		CHECK(overResult.WorstTileDifferingFraction == doctest::Approx(18.0 / 64.0));

		// 4. A whole tile is over the loose local limit too, so the mode does not
		// hide a defect that is this local. A blue of 200 differs by 72, which is
		// over the loose pixel threshold of 16 as well as the strict one of 8.
		Basalt::Testing::Image blockLoud = reference;
		for (uint32_t y = 96; y < 104; ++y)
		{
			for (uint32_t x = 200; x < 208; ++x)
			{
				blockLoud.Pixels[blueAt(x, y)] = 200;
			}
		}
		const Basalt::Testing::ImageCompareResult loudResult = Basalt::Testing::CompareImages(reference, blockLoud, loose);
		CHECK_FALSE(loudResult.Passed);
		CHECK(loudResult.DifferingPixelCount == 64);
		CHECK(loudResult.SaturatedTileCount == 1);

		// 5. The tiles on the right and bottom edges are partial, and each is
		// measured over the pixels it actually holds. A 12x12 image has a grid of
		// 2x2 tiles, the second column of which holds four columns of pixels and
		// the second row four rows. A fully different second column is 32 of 32
		// pixels in the top-right tile and 16 of 16 in the bottom-right one, so
		// both saturate. Assuming every tile were 8x8 would report the bottom
		// right at 16/64, inside the limit, and lose half of the difference.
		Basalt::Testing::Image narrow;
		narrow.Width = 12;
		narrow.Height = 12;
		narrow.Pixels.assign(12u * 12u * 4u, 64);
		Basalt::Testing::Image narrowActual = narrow;
		for (uint32_t y = 0; y < 12u; ++y)
		{
			for (uint32_t x = 8; x < 12u; ++x)
			{
				narrowActual.Pixels[(static_cast<size_t>(y) * 12u + x) * 4 + 2] = 137;
			}
		}
		const Basalt::Testing::ImageCompareResult narrowResult = Basalt::Testing::CompareImages(narrow, narrowActual, strict);
		CHECK(narrowResult.DifferingPixelCount == 48);
		CHECK(narrowResult.SaturatedTileCount == 2);
		CHECK(narrowResult.WorstTileX == 8);
		CHECK(narrowResult.WorstTileY == 0);

		// 6. A tile size of zero is one pixel per tile rather than a division by
		// zero, which with the limit raised makes every cluster pass.
		Basalt::Testing::ImageCompareSettings perPixel = strict;
		perPixel.TileSize = 0;
		perPixel.MaxTileDifferingFraction = 1.0;
		CHECK(Basalt::Testing::CompareImages(reference, block, perPixel).Passed);
	}
}
