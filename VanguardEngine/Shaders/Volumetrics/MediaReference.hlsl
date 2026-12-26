// Copyright (c) 2019-2022 Andrew Depke

#define MEDIA_REFERENCE

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Geometry.hlsli"
#include "Light.hlsli"
#include "Atmosphere/SkyAmbient.hlsli"
#include "Atmosphere/SkyVolume.hlsli"
#include "Atmosphere/Visibility.hlsli"
#include "RayTracing/Visibility.hlsli"
#include "Volumetrics/Media.hlsli"
#include "Volumetrics/PhaseFunctions.hlsli"

// Marches through the media for every pixel, without any of the approximations of the froxel volume. Far too slow for regular use,
// this is only for checking the quality of the froxel volume.

struct BindData
{
	float3 sunDirection;
	uint volumeCount;
	float3 sunColor;
	float globalWeatherCoverage;
	uint cameraBuffer;
	uint cameraIndex;
	uint volumeBuffer;
	uint noiseTexture;
	uint atmosphereIrradianceBuffer;
	uint cloudShadowMap;
	uint cloudShadowCascadeBuffer;
	uint accelerationStructure;  // 0 if geometry doesn't cast shadows.
	uint geometryDepthTexture;
	uint lightBuffer;
	uint sunShadows;
	uint localShadows;
	uint outputTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

static const uint stepCount = 384;

// Returns the distance to whatever the pixel hits, matching Compose.hlsl.
float GetHitDistance(Camera camera, float2 uv, float3 direction, float depth)
{
	const float3 origin = ComputeAtmosphereCameraPosition(camera);
	const float geometryDistance = HitGeometry(depth) ? ComputeRayDistance(camera, uv, depth) : 1e30f;

	float2 planetIntersect;
	if (!RaySphereIntersectionPrecise(origin, direction, planetCenter, -planetCenter.z, planetIntersect) || planetIntersect.x <= 0.f)
		return geometryDistance;

	const float planetDistance = planetIntersect.x * 1000.f;
	if (geometryDistance >= 1e30f || planetDistance > geometryDistance)
		return min(geometryDistance, planetDistance);

	const float altitude = length(origin + direction * (geometryDistance * 0.001f) - planetCenter) + planetCenter.z;
	return altitude > -planetOcclusionDepth ? geometryDistance : planetDistance;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	RWTexture2D<float4> outputTexture = ResourceDescriptorHeap[bindData.outputTexture];
	uint width, height;
	outputTexture.GetDimensions(width, height);
	if (dispatchId.x >= width || dispatchId.y >= height)
		return;

	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	const Camera camera = cameraBuffer[bindData.cameraIndex];
	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];
	Texture3D<float> noiseTexture = ResourceDescriptorHeap[bindData.noiseTexture];
	StructuredBuffer<float3> atmosphereIrradiance = ResourceDescriptorHeap[bindData.atmosphereIrradianceBuffer];
	StructuredBuffer<Light> lights = ResourceDescriptorHeap[bindData.lightBuffer];
	Texture2D<float> geometryDepthTexture = ResourceDescriptorHeap[bindData.geometryDepthTexture];

	const float2 uv = (dispatchId.xy + 0.5f) / float2(width, height);
	const float3 origin = camera.position.xyz;
	const float3 direction = ComputeRayDirection(camera, uv);
	const float hitDistance = min(GetHitDistance(camera, uv, direction, geometryDepthTexture[dispatchId.xy]), mediaRange);

	// Only march through the part of the ray that has media.
	float marchStart = 1e30f;
	float marchEnd = 0.f;
	uint4 mask = 0;
	uint4 allVolumes = 0;
	for (uint i = 0; i < bindData.volumeCount; ++i)
	{
		allVolumes[i / 32] |= 1u << (i % 32);

		const float2 intersection = IntersectMedia(volumes[i], origin, direction, 0.f);
		const float start = max(intersection.x, 0.f);
		const float end = min(intersection.y, hitDistance);
		if (end > start)
		{
			marchStart = min(marchStart, start);
			marchEnd = max(marchEnd, end);
			mask[i / 32] |= 1u << (i % 32);
		}
	}

	if (!any(mask))
	{
		outputTexture[dispatchId.xy] = float4(0.f, 0.f, 0.f, 1.f);
		return;
	}

	uint lightCount, lightStride;
	lights.GetDimensions(lightCount, lightStride);

	const float3 sunIrradiance = LoadSunIrradianceCamera(atmosphereIrradiance) * bindData.sunColor;
	const float3 skyRadiance = any(bindData.sunColor > 0.f)
		? max(SkySHAverageRadiance(LoadSkySHCamera(atmosphereIrradiance)), 0.f) * CalculateSkyVisibility(origin / 1000.f, bindData.globalWeatherCoverage)
		: 0.f;

	float3 light = 0.f;
	float transmittance = 1.f;
	float previous = marchStart;
	for (uint step = 1; step <= stepCount && transmittance > 0.001f; ++step)
	{
		// Shorter steps close to the camera.
		const float next = (marchStart + 1.f) * pow((marchEnd + 1.f) / (marchStart + 1.f), step / (float)stepCount) - 1.f;
		const float stepLength = next - previous;
		const float distance = 0.5f * (previous + next);
		previous = next;

		const float3 position = origin + direction * distance;
		float extinction = 0.f;
		float3 scattering = 0.f;
		float3 emissive = 0.f;
		float anisotropy = 0.f;

		uint4 remaining = mask;
		uint index;
		while (NextMediaVolume(remaining, index))
		{
			const MediaVolume volume = volumes[index];
			const float3 footprint = GetMediaFootprint(volume, 0.f, 0.f, direction * stepLength);
			const float density = SampleMediaDensity(volume, noiseTexture, PositionToMediaSpace(volume, position), footprint) * GetMediaFade(distance);
			extinction += volume.extinction * density;
			scattering += volume.scattering * density;
			emissive += volume.emissive * density;
			anisotropy += volume.anisotropy * dot(volume.scattering, density);
		}

		if (extinction <= 0.f && !any(emissive > 0.f))
			continue;
		anisotropy /= max(dot(scattering, 1.f), 1e-12f);

		float3 incoming = skyRadiance;

		if (any(sunIrradiance > 0.f))
		{
			float visibility = CalculateSunVisibility(position / 1000.f, bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer);
			if (bindData.accelerationStructure != 0)
			{
				RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
				visibility *= TraceVisibility(accelerationStructure, position, bindData.sunDirection, 0.01f, 100000.f) ? 1.f : 0.f;
			}
			if (bindData.sunShadows != 0 && visibility > 0.f)
				visibility *= GetMediaTransmittance(volumes, noiseTexture, allVolumes, position, position + bindData.sunDirection * 2000.f, origin);

			incoming += sunIrradiance * (visibility * HenyeyGreensteinPhase(dot(direction, bindData.sunDirection), anisotropy));
		}

		for (uint j = 0; j < lightCount; ++j)
		{
			const Light pointLight = lights[j];
			const float3 offset = pointLight.position - position;
			const float lightDistance = length(offset);
			if (pointLight.type != LightType::Point || lightDistance >= pointLight.radius)
				continue;

			float visibility = 1.f;
			if (bindData.localShadows != 0)
			{
				if (bindData.accelerationStructure != 0)
				{
					RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
					visibility = TraceVisibility(accelerationStructure, position, offset / max(lightDistance, 1e-4f), 0.f, lightDistance) ? 1.f : 0.f;
				}
				if (visibility > 0.f)
					visibility *= GetMediaTransmittance(volumes, noiseTexture, pointLight.mediaMask, position, pointLight.position, origin);
			}

			incoming += pointLight.color * (ComputeLightAttenuation(pointLight, lightDistance) * visibility
				* HenyeyGreensteinPhase(dot(direction, offset / max(lightDistance, 1e-4f)), anisotropy));
		}

		const float opticalDepth = extinction * stepLength;
		light += (scattering * incoming + emissive) * (transmittance * stepLength * GetAverageTransmittance(opticalDepth));
		transmittance *= exp(-opticalDepth);
	}

	outputTexture[dispatchId.xy] = float4(min(light, 65504.f), transmittance);
}
