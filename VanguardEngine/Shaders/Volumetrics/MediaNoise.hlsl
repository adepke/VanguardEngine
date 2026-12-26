// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Noise.hlsli"
#include "Math.hlsli"
#include "Volumetrics/Media.hlsli"

struct BindData
{
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Tileable noise for the density of participating media. High values are gaps in the media.
[RootSignature(RS)]
[numthreads(4, 4, 4)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	RWTexture3D<float> outputTexture = ResourceDescriptorHeap[bindData.outputTexture];

	const float3 coord = (dispatchId + 0.5f) / mediaNoiseTextureSize;

	const float perlin = PerlinNoise3D(coord, 3, 3);
	const float worley = (1.f - WorleyNoise3D(coord, 4)) * 0.625f + (1.f - WorleyNoise3D(coord, 8)) * 0.25f + (1.f - WorleyNoise3D(coord, 16)) * 0.125f;

	// Perlin noise for the overall shape, with billowy edges from the Worley noise. All of the contrast has to be in here, since
	// the density must be linear in the noise.
	const float density = perlin - 0.35f * (1.f - worley);
	outputTexture[dispatchId] = 1.f - smoothstep(0.2f, 0.6f, density);
}
