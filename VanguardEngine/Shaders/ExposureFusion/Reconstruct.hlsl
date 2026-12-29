// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "ExposureFusion/Common.hlsli"

struct BindData
{
	uint lightnessTexture;
	uint weightTexture;
	uint coarseLightnessTexture;  // Unused for the coarsest level.
	uint coarseFusedTexture;  // Unused for the coarsest level.
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Blends the exposures of a single level, and adds the result of the coarser levels.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	Texture2D<float4> lightnessTexture = ResourceDescriptorHeap[bindData.lightnessTexture];
	Texture2D<float4> weightTexture = ResourceDescriptorHeap[bindData.weightTexture];
	RWTexture2D<float> output = ResourceDescriptorHeap[bindData.outputTexture];

	const float3 lightness = lightnessTexture[dispatchId.xy].rgb;
	const float3 weights = weightTexture[dispatchId.xy].rgb;

#ifdef COARSEST_LEVEL
	output[dispatchId.xy] = dot(weights, lightness);
#else
	Texture2D<float4> coarseLightnessTexture = ResourceDescriptorHeap[bindData.coarseLightnessTexture];
	Texture2D<float> coarseFusedTexture = ResourceDescriptorHeap[bindData.coarseFusedTexture];

	float2 outputDimensions;
	output.GetDimensions(outputDimensions.x, outputDimensions.y);
	float2 coarseDimensions;
	coarseFusedTexture.GetDimensions(coarseDimensions.x, coarseDimensions.y);

	const FusionUpsampleFilter filter = CreateFusionUpsampleFilter((dispatchId.xy + 0.5f) / outputDimensions, coarseDimensions);

	// Only the detail that the coarser level doesn't have.
	const float3 detail = lightness - FusionUpsample<float4>(coarseLightnessTexture, filter).rgb;
	output[dispatchId.xy] = FusionUpsample<float>(coarseFusedTexture, filter) + dot(weights, detail);
#endif
}
