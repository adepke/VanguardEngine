// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Color.hlsli"
#include "AutoExposure/Common.hlsli"

struct BindData
{
	uint inputTexture;
	uint histogramBuffer;
};

ConstantBuffer<BindData> bindData : register(b0);

groupshared uint groupHistogram[exposureHistogramBins];

// One thread per bin, so that each thread clears and writes one of them.
[RootSignature(RS)]
[numthreads(16, 16, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
	Texture2D<float4> input = ResourceDescriptorHeap[bindData.inputTexture];
	RWStructuredBuffer<uint> histogram = ResourceDescriptorHeap[bindData.histogramBuffer];

	groupHistogram[groupIndex] = 0;
	GroupMemoryBarrierWithGroupSync();

	uint2 dimensions;
	input.GetDimensions(dimensions.x, dimensions.y);

	const uint2 position = dispatchId.xy * 2;
	if (all(position < dimensions))
	{
		// Invalid values turn into black.
		const float luminance = log2(clamp(LinearToLuminance(input[position].rgb), 1e-10f, 65535.f));

		// Black pixels don't have any information. Fading them out avoids jumps when the last light disappears.
		const float weight = smoothstep(-18.f, -14.f, luminance) * exposureSampleWeight;

		// Splitting between the closest bins keeps the average exact.
		const float bin = (luminance - exposureHistogramMin) / (exposureHistogramMax - exposureHistogramMin) * exposureHistogramBins - 0.5f;
		const float lowerBin = floor(bin);
		const uint upperWeight = uint(round(weight * (bin - lowerBin)));
		const uint lowerWeight = uint(round(weight)) - upperWeight;

		if (weight > 0.f)
		{
			InterlockedAdd(groupHistogram[uint(clamp(lowerBin, 0.f, exposureHistogramBins - 1.f))], lowerWeight);
			InterlockedAdd(groupHistogram[uint(clamp(lowerBin + 1.f, 0.f, exposureHistogramBins - 1.f))], upperWeight);
		}
	}

	GroupMemoryBarrierWithGroupSync();

	if (groupHistogram[groupIndex] > 0)
		InterlockedAdd(histogram[groupIndex], groupHistogram[groupIndex]);
}
