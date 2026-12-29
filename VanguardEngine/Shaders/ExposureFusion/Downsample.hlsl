// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"

struct BindData
{
	uint lightnessInput;
	uint weightInput;
	uint lightnessOutput;
	uint weightOutput;
};

ConstantBuffer<BindData> bindData : register(b0);

float4 Downsample(Texture2D<float4> source, float2 uv, float2 offset)
{
	// Weights of 1 3 3 1 in each axis.
	float4 result = source.SampleLevel(linearMipPointClamp, uv + float2(-offset.x, -offset.y), 0);
	result += source.SampleLevel(linearMipPointClamp, uv + float2(offset.x, -offset.y), 0);
	result += source.SampleLevel(linearMipPointClamp, uv + float2(-offset.x, offset.y), 0);
	result += source.SampleLevel(linearMipPointClamp, uv + float2(offset.x, offset.y), 0);

	return result * 0.25f;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	Texture2D<float4> lightnessInput = ResourceDescriptorHeap[bindData.lightnessInput];
	Texture2D<float4> weightInput = ResourceDescriptorHeap[bindData.weightInput];
	RWTexture2D<float4> lightnessOutput = ResourceDescriptorHeap[bindData.lightnessOutput];
	RWTexture2D<float4> weightOutput = ResourceDescriptorHeap[bindData.weightOutput];

	float2 inputDimensions;
	lightnessInput.GetDimensions(inputDimensions.x, inputDimensions.y);
	float2 outputDimensions;
	lightnessOutput.GetDimensions(outputDimensions.x, outputDimensions.y);

	const float2 uv = (dispatchId.xy + 0.5f) / outputDimensions;
	const float2 offset = 0.75f / inputDimensions;

	lightnessOutput[dispatchId.xy] = Downsample(lightnessInput, uv, offset);
	weightOutput[dispatchId.xy] = Downsample(weightInput, uv, offset);
}
