// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"

struct BindData
{
	uint accumulationTexture;
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Averages the accumulated samples.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	Texture2D<float4> accumulation = ResourceDescriptorHeap[bindData.accumulationTexture];
	RWTexture2D<float4> output = ResourceDescriptorHeap[bindData.outputTexture];

	uint width, height;
	output.GetDimensions(width, height);
	if (dispatchId.x >= width || dispatchId.y >= height)
		return;

	const float4 accumulated = accumulation[dispatchId.xy];
	float3 color = accumulated.w > 0.f ? accumulated.xyz / accumulated.w : 0.f;

	// Invalid samples can't be included, which makes the average wrong. Don't hide that.
	if (accumulated.w < 0.f)
		color = float3(1.f, 0.f, 1.f);

	// The range of 16-bit floats. Infinity would spread through the bloom.
	output[dispatchId.xy] = float4(min(color, 65504.f), 1.f);
}
