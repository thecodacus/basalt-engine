// Auto exposure, docs/design/06-Renderer.md section 6.10.3. Two compute
// dispatches: HistogramCS builds a 256-bin histogram of the log2 luminance of
// SceneColor, and ExposureAdaptCS reduces it to the frame's exposure
// multiplier. The result lands in ExposureBuffer, which the forward pass does
// not read and the tonemap does (step 3 of section 6.10.4).
//
// A compute pass binds nothing of the view (section 6.3.6), so each entry
// point declares the two or three resources it reads itself.

#include "Common/Math.hlsli"

// cbuffer b0, space0, 48 bytes. Field offsets are ShaderInterop.h's
// ExposureConstants; the struct is declared here rather than in
// Common/ShaderInterop.hlsli because no other shader reads it.
cbuffer ExposureConstants : register(b0, space0)
{
	float MinLog2Luminance;     // 0
	float Log2LuminanceRange;   // 4
	float LowPercentile;        // 8
	float HighPercentile;       // 12
	float DeltaTime;            // 16
	float AdaptationSpeed;      // 20
	float ExposureCompensation; // 24
	uint Mode;                  // 28: 0 auto, 1 manual
	float ManualExposure;       // 32
	uint SampleCount;           // 36
	uint Reset;                 // 40
	float Padding;              // 44
};

// The histogram's input. t0 of a compute pass, not the view's t11: the two
// dispatches of this pass read different resources and the pass binds its own
// set.
Texture2D<float4> ExposureInput : register(t0, space0);

// The 256-bin histogram, cleared to zero at the start of every frame.
RWStructuredBuffer<uint> HistogramOutput : register(u0, space0);

// One group of 16 x 16 is exactly 256 threads, so each thread owns one bin of
// the group-shared histogram and the flush at the end of the group is one
// atomic per thread rather than a loop.
groupshared uint GroupHistogram[256];

[numthreads(16, 16, 1)]
void HistogramCS(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
	const uint bin = groupThreadId.x + groupThreadId.y * 16u;
	GroupHistogram[bin] = 0u;
	GroupMemoryBarrierWithGroupSync();

	// The grid is half the source's resolution and each thread samples the pixel
	// at (2x, 2y), so a dispatch covers the source with a step of two and the
	// odd columns and rows are never sampled.
	const uint2 pixel = uint2(dispatchThreadId.x * 2u, dispatchThreadId.y * 2u);
	uint2 sourceSize;
	ExposureInput.GetDimensions(sourceSize.x, sourceSize.y);
	if (pixel.x < sourceSize.x && pixel.y < sourceSize.y)
	{
		const float lum = Luminance(ExposureInput[pixel].rgb);
		// Bin 0 collects everything too dark to place: below the floor the section
		// names, taken literally as 2^-10 * 10^-3, and any sample whose log2 is at
		// or below MinLog2Luminance saturates the range and lands in bin 1.
		uint histogramBin = 0u;
		if (lum >= 9.765625e-07)
		{
			const float scaled = saturate((log2(max(lum, 1e-20)) - MinLog2Luminance) / Log2LuminanceRange);
			histogramBin = 1u + uint(scaled * 254.0);
		}
		InterlockedAdd(GroupHistogram[histogramBin], 1u);
	}

	GroupMemoryBarrierWithGroupSync();
	InterlockedAdd(HistogramOutput[bin], GroupHistogram[bin]);
}

RWStructuredBuffer<float> ExposureOutput : register(u0, space0);
RWStructuredBuffer<uint> HistogramInput : register(u1, space0);

// One group of 256 threads over the whole histogram. The reduction is
// sequential in thread 0 (section 6.10.3): the percentile cut walks the bins
// in order, so it cannot be done by independent threads without a prefix sum
// across 256 bins, and 256 additions per frame cost nothing.
[numthreads(256, 1, 1)]
void ExposureAdaptCS(uint3 groupThreadId : SV_GroupThreadID)
{
	if (groupThreadId.x != 0u)
	{
		return;
	}

	float total = 0.0;
	for (uint i = 0u; i < 256u; ++i)
	{
		total += float(HistogramInput[i]);
	}

	float lowCut = total * LowPercentile;
	float highCut = total * HighPercentile;
	float sumLog = 0.0;
	float weight = 0.0;
	for (uint i = 0u; i < 256u; ++i)
	{
		// The darkest and the brightest few percent of the frame are cut away
		// before the average, so a small sun or a black letterbox cannot move the
		// exposure. The cut is taken out of the bins in order rather than by
		// thresholding the luminance.
		float count = float(HistogramInput[i]);
		const float sub = min(count, lowCut);
		count -= sub;
		lowCut -= sub;
		highCut -= sub;
		count = min(count, highCut);
		highCut -= count;

		const float center = i == 0u ? MinLog2Luminance
			: MinLog2Luminance + ((float(i - 1u) + 0.5) / 254.0) * Log2LuminanceRange;
		sumLog += center * count;
		weight += count;
	}

	const float averageLog = weight > 0.0 ? sumLog / weight : 0.0;
	const float previous = ExposureOutput[1];
	float log2Exposure;
	if (Mode == 1u)
	{
		// Manual mode: the EV compensation of the scene relative to the manual
		// exposure, exactly (section 6.10.3 step 4).
		log2Exposure = ExposureCompensation - ManualExposure;
	}
	else if (weight <= 0.0)
	{
		// An empty histogram -- a frame with no samples at all -- keeps the
		// previous exposure rather than dividing by zero.
		log2Exposure = previous;
	}
	else
	{
		// A key value of 0.18 is what the average log luminance is pushed to.
		const float target = clamp(log2(0.18) - averageLog + ExposureCompensation, -16.0, 16.0);
		if (Reset != 0u)
		{
			log2Exposure = target;
		}
		else
		{
			// The exponential approach of section 6.10.3, which converges to the
			// target whatever the frame rate: at speed s over T seconds it has
			// covered 1 - exp(-s * T) of the distance.
			log2Exposure = previous + (target - previous) * (1.0 - exp(-DeltaTime * AdaptationSpeed));
		}
	}

	ExposureOutput[0] = exp2(log2Exposure);
	ExposureOutput[1] = log2Exposure;
	ExposureOutput[2] = averageLog;
	// [3] is reserved by section 6.10.3, and written rather than left: a reserved
	// field that holds the previous frame's contents is a bug waiting to be read.
	ExposureOutput[3] = 0.0;
}
