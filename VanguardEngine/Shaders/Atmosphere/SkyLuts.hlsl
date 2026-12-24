// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Atmosphere/Sky.hlsli"

struct BindData
{
	float3 sunDirection;
	uint atmosphereBuffer;
	uint cameraBuffer;
	uint cameraIndex;
	uint transmittanceLut;
	uint multipleScatteringLut;
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

AtmosphereData LoadAtmosphere()
{
	StructuredBuffer<AtmosphereData> atmosphereBuffer = ResourceDescriptorHeap[bindData.atmosphereBuffer];
	return atmosphereBuffer[0];
}

Camera LoadCamera()
{
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	return cameraBuffer[bindData.cameraIndex];
}

SkyMediaLuts LoadMediaLuts()
{
	SkyMediaLuts luts;
	luts.transmittance = ResourceDescriptorHeap[bindData.transmittanceLut];
	luts.multipleScattering = ResourceDescriptorHeap[bindData.multipleScatteringLut];
	return luts;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void TransmittanceMain(uint3 dispatchId : SV_DispatchThreadID)
{
	static const uint steps = 64;

	const AtmosphereData atmosphere = LoadAtmosphere();
	RWTexture2D<float4> output = ResourceDescriptorHeap[bindData.outputTexture];

	SkyRay ray;
	ray.sunZenith = 0.f;
	ray.viewSun = 0.f;
	GetSkyTransmittanceData(atmosphere, (dispatchId.xy + 0.5f) / skyTransmittanceLutSize, ray.altitude, ray.viewZenith);

	const float end = DistanceToSkyTop(atmosphere, ray.altitude, ray.viewZenith);
	output[dispatchId.xy] = float4(IntegrateSkyTransmittance(atmosphere, ray, end, steps), 1.f);
}

// Light that has scattered at least twice, per unit of sun irradiance. Assumes that it's isotropic, and that the air
// around a point is lit the same as the point itself. Each group is one texel, and each thread is one direction.
static const uint sqrtDirections = 8;
groupshared float3 groupSecondOrder[sqrtDirections * sqrtDirections];
groupshared float3 groupTransfer[sqrtDirections * sqrtDirections];

[RootSignature(RS)]
[numthreads(sqrtDirections * sqrtDirections, 1, 1)]
void MultipleScatteringMain(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
	static const uint steps = 20;
	static const float isotropicPhase = 1.f / (4.f * pi);

	const AtmosphereData atmosphere = LoadAtmosphere();
	const SkyMediaLuts luts = LoadMediaLuts();
	RWTexture2D<float4> output = ResourceDescriptorHeap[bindData.outputTexture];

	const float sunZenith = groupId.x / (skyMultipleScatteringLutSize - 1.f) * 2.f - 1.f;
	const float altitude = groupId.y / (skyMultipleScatteringLutSize - 1.f) * GetSkyThickness(atmosphere);

	float3 secondOrder = 0.f;
	float3 transfer = 0.f;  // How much of a uniform light source surrounding the point is scattered towards it.

	const float azimuth = 2.f * pi * (threadIndex / sqrtDirections + 0.5f) / sqrtDirections;
	const float viewZenith = 1.f - 2.f * (threadIndex % sqrtDirections + 0.5f) / sqrtDirections;

	SkyRay ray;
	ray.altitude = altitude;
	ray.viewZenith = viewZenith;
	ray.sunZenith = sunZenith;
	ray.viewSun = viewZenith * sunZenith + sqrt(saturate(1.f - viewZenith * viewZenith) * saturate(1.f - sunZenith * sunZenith)) * cos(azimuth);

	const bool hitsGround = viewZenith < GetSkyHorizonZenith(altitude);
	const float end = hitsGround ? DistanceToSkyGround(altitude, viewZenith) : DistanceToSkyTop(atmosphere, altitude, viewZenith);
	const float closest = GetSkyClosestDistance(ray, end);

	float3 transmittance = 1.f;
	float stepStart = 0.f;
	for (uint j = 0; j < steps; ++j)
	{
		const float stepEnd = GetSkyStepDistance((j + 1.f) / steps, closest, end);
		const SkyRay stepRay = AdvanceSkyRay(ray, 0.5f * (stepStart + stepEnd));
		const SkyMedia media = SampleSkyMedia(atmosphere, stepRay.altitude);

		const float3 stepTransmittance = exp(-media.extinction * (stepEnd - stepStart));
		const float3 stepScattering = transmittance * (media.rayleighScattering + media.mieScattering) * (1.f - stepTransmittance) / media.extinction;
		secondOrder += stepScattering * GetSkySunTransmittance(atmosphere, luts, stepRay.altitude, stepRay.sunZenith) * isotropicPhase;
		transfer += stepScattering;
		transmittance *= stepTransmittance;
		stepStart = stepEnd;
	}

	if (hitsGround)
	{
		const float groundSunZenith = AdvanceSkyRay(ray, end).sunZenith;
		const float3 irradiance = GetSkySunTransmittance(atmosphere, luts, 0.f, groundSunZenith) * saturate(groundSunZenith);
		secondOrder += transmittance * irradiance * atmosphere.surfaceColor / pi;
	}

	groupSecondOrder[threadIndex] = secondOrder;
	groupTransfer[threadIndex] = transfer;
	GroupMemoryBarrierWithGroupSync();

	if (threadIndex != 0)
		return;

	for (uint i = 1; i < sqrtDirections * sqrtDirections; ++i)
	{
		secondOrder += groupSecondOrder[i];
		transfer += groupTransfer[i];
	}

	// Averaging over the directions is the same as integrating over the sphere with an isotropic phase function.
	secondOrder /= sqrtDirections * sqrtDirections;
	transfer /= sqrtDirections * sqrtDirections;

	// Every additional order is the previous one multiplied by the transfer, so this is the sum of a geometric series.
	output[groupId.xy] = float4(secondOrder / (1.f - min(transfer, 0.99f)), 1.f);
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void SkyViewMain(uint3 dispatchId : SV_DispatchThreadID)
{
	static const uint steps = 64;

	// Dispatches are in groups of 8, which the height isn't divisible by.
	if (dispatchId.y >= (uint)skyViewLutSize.y)
		return;

	const AtmosphereData atmosphere = LoadAtmosphere();
	RWTexture2D<float4> output = ResourceDescriptorHeap[bindData.outputTexture];

	const SkyRay cameraRay = CreateSkyRay(ComputeAtmosphereCameraPosition(LoadCamera()), float3(0.f, 0.f, 1.f), bindData.sunDirection);

	bool hitsGround;
	const SkyRay ray = GetSkyViewData((dispatchId.xy + 0.5f) / skyViewLutSize, cameraRay.altitude, cameraRay.sunZenith, hitsGround);

	float3 transmittance;
	output[dispatchId.xy] = float4(IntegrateSkyToEdge(atmosphere, LoadMediaLuts(), ray, hitsGround, steps, transmittance), 1.f);
}

// Each group is one texel, and each thread is one direction.
static const uint sqrtIrradianceDirections = 16;
groupshared float3 groupRadiance[sqrtIrradianceDirections * sqrtIrradianceDirections];

[RootSignature(RS)]
[numthreads(sqrtIrradianceDirections * sqrtIrradianceDirections, 1, 1)]
void IrradianceMain(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
	static const uint steps = 32;

	const AtmosphereData atmosphere = LoadAtmosphere();
	RWTexture2D<float4> output = ResourceDescriptorHeap[bindData.outputTexture];

	const float x = groupId.x / (skyIrradianceLutSize.x - 1.f) * 2.f - 1.f;
	const float sunZenith = x * abs(x);

	// Distributed by the cosine to the surface normal. The sky is symmetric around the sun, so half of it is enough.
	const float azimuth = pi * (threadIndex / sqrtIrradianceDirections + 0.5f) / sqrtIrradianceDirections;
	const float viewZenith = sqrt((threadIndex % sqrtIrradianceDirections + 0.5f) / sqrtIrradianceDirections);

	SkyRay ray;
	ray.altitude = groupId.y * cirrusCloudAltitude;
	ray.viewZenith = viewZenith;
	ray.sunZenith = sunZenith;
	ray.viewSun = viewZenith * sunZenith + sqrt(saturate(1.f - viewZenith * viewZenith) * saturate(1.f - sunZenith * sunZenith)) * cos(azimuth);

	float3 transmittance;
	groupRadiance[threadIndex] = IntegrateSky(atmosphere, LoadMediaLuts(), ray, DistanceToSkyTop(atmosphere, ray.altitude, viewZenith), steps, transmittance);
	GroupMemoryBarrierWithGroupSync();

	if (threadIndex != 0)
		return;

	float3 radiance = 0.f;
	for (uint i = 0; i < sqrtIrradianceDirections * sqrtIrradianceDirections; ++i)
	{
		radiance += groupRadiance[i];
	}

	output[groupId.xy] = float4(pi * radiance / (sqrtIrradianceDirections * sqrtIrradianceDirections), 1.f);
}
