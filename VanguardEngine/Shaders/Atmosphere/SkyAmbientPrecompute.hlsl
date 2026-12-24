// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Constants.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Atmosphere/Sky.hlsli"
#include "Atmosphere/SkyAmbient.hlsli"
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
	uint irradianceLut;
	uint atmosphereIrradianceBuffer;
};

ConstantBuffer<BindData> bindData : register(b0);

// Increasing the direction count improves the projection quality.
static const uint directionCount = 256;
groupshared float3 groupRadiance[directionCount];

// Produces a near-uniform distribution suitable for Monte-Carlo integration of the sphere.
// #TODO: refactor into common utils.
float3 FibonacciSphere(int i, int N)
{
	const float goldenRatio = (1.0f + sqrt(5.0f)) * 0.5f;
	const float theta = 2.0f * pi * (float)i / goldenRatio;
	const float cosPhi = 1.0f - 2.0f * ((float)i + 0.5f) / (float)N;
	const float sinPhi = sqrt(max(1.0f - cosPhi * cosPhi, 0.0f));
	return float3(cos(theta) * sinPhi, sin(theta) * sinPhi, cosPhi);
}

// Each group is one probe, the first is at the camera and the second in the cloud layer. Each thread is one direction.
[RootSignature(RS)]
[numthreads(directionCount, 1, 1)]
void Main(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
	static const uint steps = 32;

	StructuredBuffer<AtmosphereData> atmosphereBuffer = ResourceDescriptorHeap[bindData.atmosphereBuffer];
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	Texture2D<float4> irradianceLut = ResourceDescriptorHeap[bindData.irradianceLut];

	SkyMediaLuts luts;
	luts.transmittance = ResourceDescriptorHeap[bindData.transmittanceLut];
	luts.multipleScattering = ResourceDescriptorHeap[bindData.multipleScatteringLut];

	const AtmosphereData atmosphere = atmosphereBuffer[0];
	const float3 cameraPosition = ComputeAtmosphereCameraPosition(cameraBuffer[bindData.cameraIndex]);
	const bool cloudProbe = groupId.x == 1;

	SkyRay ray = CreateSkyRay(cameraPosition, FibonacciSphere(threadIndex, directionCount), bindData.sunDirection);
	if (cloudProbe)
		ray.altitude = 0.5f * (cloudLayerBottom + cloudLayerTop);  // Directly above or below the camera, so the angles are the same.

	const bool hitsGround = ray.viewZenith < GetSkyHorizonZenith(ray.altitude);

	float3 transmittance;
	float3 radiance = IntegrateSkyToEdge(atmosphere, luts, ray, hitsGround, steps, transmittance);

	if (hitsGround)
	{
		const float sunVisibility = GetAverageCloudTransmittance(bindData.globalWeatherCoverage);
		const float skyVisibility = CalculateSkyVisibility(cameraPosition, bindData.globalWeatherCoverage);
		radiance += transmittance * GetPlanetRadiance(atmosphere, luts, irradianceLut, ray, sunVisibility, skyVisibility);
	}

	groupRadiance[threadIndex] = radiance;
	GroupMemoryBarrierWithGroupSync();

	if (threadIndex != 0)
		return;

	SH::L2_RGB sh = SH::L2_RGB::Zero();
	for (uint i = 0; i < directionCount; ++i)
	{
		sh = sh + SH::ProjectOntoL2(FibonacciSphere(i, directionCount), groupRadiance[i]);
	}

	// Monte-Carlo normalization.
	sh = sh * (4.f * pi / directionCount).xxx;

	// Capture direct sun irradiance separately, high frequency signal does not mix well with SH. The transmittance LUT doesn't cover
	// space, so start from where the light enters the atmosphere. If it doesn't, then nothing is absorbed.
	SkyRay sunRay = CreateSkyRay(cameraPosition, bindData.sunDirection, bindData.sunDirection);
	sunRay.altitude = ray.altitude;
	float entryDistance;
	float3 sunIrradiance = atmosphere.solarIrradiance;
	if (EnterSky(atmosphere, sunRay, entryDistance))
		sunIrradiance *= GetSkySunTransmittance(atmosphere, luts, sunRay.altitude, sunRay.sunZenith);

	RWStructuredBuffer<float3> atmosphereIrradiance = ResourceDescriptorHeap[bindData.atmosphereIrradianceBuffer];
	if (cloudProbe)
	{
		atmosphereIrradiance[kAtmosphereIrradianceSunCloudIndex] = sunIrradiance;
		StoreSkySHCloud(atmosphereIrradiance, sh);
	}

	else
	{
		atmosphereIrradiance[kAtmosphereIrradianceSunCameraIndex] = sunIrradiance;
		StoreSkySHCamera(atmosphereIrradiance, sh);
	}
}
