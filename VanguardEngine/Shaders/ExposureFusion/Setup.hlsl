// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Color.hlsli"
#include "ExposureFusion/Common.hlsli"
#include "AutoExposure/Common.hlsli"

struct BindData
{
	uint inputTexture;
	uint lightnessTexture;
	uint weightTexture;
	uint exposureBuffer;
	float highlights;
	float shadows;
};

ConstantBuffer<BindData> bindData : register(b0);

// Creates the most detailed level of the pyramids.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	Texture2D<float4> input = ResourceDescriptorHeap[bindData.inputTexture];
	RWTexture2D<float4> lightnessOutput = ResourceDescriptorHeap[bindData.lightnessTexture];
	RWTexture2D<float4> weightOutput = ResourceDescriptorHeap[bindData.weightTexture];

	uint2 outputDimensions;
	lightnessOutput.GetDimensions(outputDimensions.x, outputDimensions.y);
	if (any(dispatchId.xy >= outputDimensions))
		return;

	StructuredBuffer<ExposureData> exposureBuffer = ResourceDescriptorHeap[bindData.exposureBuffer];
	const float exposure = exposureBuffer[0].exposure;
	const float3 brackets = GetFusionBrackets(bindData.highlights, bindData.shadows);

	uint2 inputDimensions;
	input.GetDimensions(inputDimensions.x, inputDimensions.y);

	// Based on the relative position, since the sizes aren't always even.
	const int2 corner = int2(round((dispatchId.xy + 0.5f) / outputDimensions * inputDimensions)) - 1;

	// Averaging the lightness instead of the color stops very bright pixels from taking over.
	float3 lightness = 0.f;
	float3 weights = 0.f;
	for (int y = 0; y < 2; ++y)
	{
		for (int x = 0; x < 2; ++x)
		{
			const int2 position = clamp(corner + int2(x, y), 0, int2(inputDimensions) - 1);
			const float luminance = LinearToLuminance(input[position].rgb) * exposure;
			const float3 sampleLightness = ComputeFusionLightness(ComputeFusionStops(luminance) + brackets);
			lightness += sampleLightness * 0.25f;
			weights += ComputeFusionWeights(sampleLightness) * 0.25f;
		}
	}

	lightnessOutput[dispatchId.xy] = float4(lightness, 0.f);
	weightOutput[dispatchId.xy] = float4(weights, 0.f);
}
