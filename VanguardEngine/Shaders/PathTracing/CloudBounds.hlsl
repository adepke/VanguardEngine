// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "PathTracing/CloudGrid.hlsli"

struct BindData
{
	uint weatherTexture;
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Largest value of a function that goes from 0 at a, to 1 between b and c, and back to 0 at d.
float GetTrapezoidMaximum(float a, float b, float c, float d, float2 range)
{
	const float2 values = saturate((range - a) / (b - a)) * saturate((d - range) / (d - c));
	return range.x <= c && range.y >= b ? 1.f : max(values.x, values.y);
}

// Bakes the highest density that each cell of the cloud layer could have. It has to be proven instead of measured, since clouds that
// are denser than the bound would be rendered wrong. All noise is assumed to be 1. See SampleCloudDensity.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	Texture2D<float3> weatherTexture = ResourceDescriptorHeap[bindData.weatherTexture];
	RWTexture3D<float2> output = ResourceDescriptorHeap[bindData.outputTexture];

	uint size, height;
	weatherTexture.GetDimensions(size, height);
	const int texels = size / cloudGridSize.x;

	float3 lowest = 1e30f;
	float3 highest = 0.f;
	// The border is for bilinear filtering, and for rays that slightly overshoot the cell because of rounding.
	for (int y = -1; y <= texels; ++y)
	{
		for (int x = -1; x <= texels; ++x)
		{
			const int2 texel = (int2(dispatchId.xy) * texels + int2(x, y) + int(size)) % int(size);
			const float3 weather = weatherTexture[texel];
			lowest = min(lowest, weather);
			highest = max(highest, weather);
		}
	}

	const float2 range = float2(dispatchId.z, dispatchId.z + 1) / cloudGridSize.z;

	// Higher coverage is always denser. The blend extrapolates slightly past the coverage of tall clouds.
	const float shortCoverage = pow(highest.x, range.x * 3.8f + 0.1f);
	const float tallCoverage = pow(highest.x, 1.f - 0.8f * max(abs(range.x - 0.6f), abs(range.y - 0.6f)));
	const float2 blend = float2(lowest.y, highest.y) + 0.1f;
	const float2 blendedCoverage = max(1.f - blend, 0.f) * shortCoverage + blend * tallCoverage;
	const float coverage = max(blendedCoverage.x, blendedCoverage.y);

	// The gradient is linear in between these types, so the maximum is at one of them.
	const float stratocumulus = GetTrapezoidMaximum(0.1f, 0.2f, 0.28f, 0.39f, range);
	const float cumulus = GetTrapezoidMaximum(0.08f, 0.19f, 0.38f, 0.78f, range);
	const float cumulonimbus = GetTrapezoidMaximum(0.f, 0.12f, 0.8f, 0.95f, range);
	const float3 types = float3(lowest.y, highest.y, clamp(0.5f, lowest.y, highest.y));
	const float3 gradients = lerp(lerp(stratocumulus, cumulus, saturate(types * 2.f)), cumulonimbus, saturate(types * 2.f - 1.f));
	const float gradient = max(gradients.x, max(gradients.y, gradients.z));

	// Eroding the shape with detail only reduces it, except above 1.
	float density = highest.x > 0.f ? max(gradient + coverage - 1.f, 0.f) : 0.f;
	if (density > 1.f)
		density = (density - 0.2f) / 0.8f;

	// Margin for rounding.
	output[dispatchId] = float2(density > 0.f ? density * 1.002f + 0.001f : 0.f, highest.z * 1.002f);
}
