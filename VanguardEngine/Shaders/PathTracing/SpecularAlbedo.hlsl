// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "PathTracing/Sampler.hlsli"
#include "PathTracing/BSDF.hlsli"

struct BindData
{
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Integrates how much light the specular reflects in total, by the angle to the normal and the perceptual roughness.
// The result is a scale and bias for the reflectance at normal incidence.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	static const uint samples = 8192;

	RWTexture2D<float2> output = ResourceDescriptorHeap[bindData.outputTexture];

	uint width, height;
	output.GetDimensions(width, height);

	const float NdotV = max(dispatchId.x / (width - 1.f), 1e-3f);
	const float perceptualRoughness = max(dispatchId.y / (height - 1.f), minimumPerceptualRoughness);
	const float alpha = perceptualRoughness * perceptualRoughness;
	const float3 view = float3(sqrt(1.f - NdotV * NdotV), 0.f, NdotV);

	float2 albedo = 0.f;
	for (uint i = 0; i < samples; ++i)
	{
		const uint2 sobol = Sobol2D(i);
		const float3 light = SampleGgx(view, alpha, float2(UintToUnitFloat(sobol.x), UintToUnitFloat(sobol.y)));
		if (light.z <= 0.f)
			continue;

		const float3 halfway = normalize(view + light);
		const float fresnel = SchlickWeight(dot(view, halfway));
		const float weight = GgxDistribution(halfway, alpha) * GgxVisibility(view.z, light.z, alpha) * light.z / SampleGgxPdf(view, halfway, alpha);
		albedo += weight * float2(1.f - fresnel, fresnel);
	}

	output[dispatchId.xy] = albedo / samples;
}
