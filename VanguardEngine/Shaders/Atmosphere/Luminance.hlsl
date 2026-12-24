// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "CubeMap.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Atmosphere/Sky.hlsli"
#include "Atmosphere/Visibility.hlsli"

struct BindData
{
	float3 sunDirection;
	float globalWeatherCoverage;
	uint atmosphereBuffer;
	uint cameraBuffer;
	uint cameraIndex;
	uint transmittanceLut;
	uint multipleScatteringLut;
	uint skyViewLut;
	uint irradianceLut;
	uint luminanceTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Renders the sky and the planet into a cube map around the camera, for reflections. Doesn't include the sun disk, since the
// sun has immense radiant energy that will not be represented properly in the prefilter map. Instead, the specular highlight
// of the sun is contributed by a directional light with matching radiance.
[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	StructuredBuffer<AtmosphereData> atmosphereBuffer = ResourceDescriptorHeap[bindData.atmosphereBuffer];
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	Texture2D<float4> skyViewLut = ResourceDescriptorHeap[bindData.skyViewLut];
	Texture2D<float4> irradianceLut = ResourceDescriptorHeap[bindData.irradianceLut];
	RWTexture2DArray<float4> luminanceMap = ResourceDescriptorHeap[bindData.luminanceTexture];

	SkyMediaLuts luts;
	luts.transmittance = ResourceDescriptorHeap[bindData.transmittanceLut];
	luts.multipleScattering = ResourceDescriptorHeap[bindData.multipleScatteringLut];

	float width, height, depth;
	luminanceMap.GetDimensions(width, height, depth);

	float2 uv = (dispatchId.xy + 0.5f) / width;
	uv = uv * 2.f - 1.f;
	const float3 direction = normalize(ComputeDirection(uv, dispatchId.z));

	const AtmosphereData atmosphere = atmosphereBuffer[0];
	const float3 position = ComputeAtmosphereCameraPosition(cameraBuffer[bindData.cameraIndex]);
	const SkyRay ray = CreateSkyRay(position, direction, bindData.sunDirection);
	const bool hitsGround = ray.viewZenith < GetSkyHorizonZenith(ray.altitude);

	float3 radiance = GetUnshadowedSkyScattering(atmosphere, luts, skyViewLut, ray, hitsGround);

	if (hitsGround)
	{
		// The cloud shadow map isn't rendered yet.
		const float sunVisibility = GetAverageCloudTransmittance(bindData.globalWeatherCoverage);
		const float skyVisibility = CalculateSkyVisibility(position, bindData.globalWeatherCoverage);
		radiance += GetSkyGroundTransmittance(atmosphere, ray) * GetPlanetRadiance(atmosphere, luts, irradianceLut, ray, sunVisibility, skyVisibility);
	}

	luminanceMap[dispatchId] = float4(radiance, 0.f);
}
