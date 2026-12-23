// Copyright (c) 2019-2022 Andrew Depke

#ifndef __VISIBILITY_HLSLI__
#define __VISIBILITY_HLSLI__

#include "Math.hlsli"
#include "Constants.hlsli"
#include "Clouds/ShadowMap.hlsli"

// Transmittance through the clouds towards the sun. Position must be in atmosphere space. Doesn't consider geometry, that's
// covered by ray traced shadows. The shadow map is 0 when it's disabled, or if the sun is below the horizon.
float CalculateSunVisibility(float3 position, float globalWeatherCoverage, uint cloudShadowMap, uint cloudShadowCascadeBuffer, out uint finestCascade)
{
	finestCascade = cloudShadowMaxCascades;
	if (cloudShadowMap == 0)
		return 1.f;

	Texture2DArray<float3> shadowMap = ResourceDescriptorHeap[cloudShadowMap];
	StructuredBuffer<CloudShadowCascade> cascades = ResourceDescriptorHeap[cloudShadowCascadeBuffer];

	// Fit to the average transmittance of the cloud layer, for positions outside of the shadow map. Coverage is a noise
	// threshold and not the fraction of the sky covered by clouds, so it can't be used directly.
	const float averageTransmittance = 1.f - smoothstep(0.35f, 0.85f, globalWeatherCoverage);

	return SampleCloudShadow(shadowMap, cascades, position, averageTransmittance, finestCascade);
}

float CalculateSunVisibility(float3 position, float globalWeatherCoverage, uint cloudShadowMap, uint cloudShadowCascadeBuffer)
{
	uint finestCascade;
	return CalculateSunVisibility(position, globalWeatherCoverage, cloudShadowMap, cloudShadowCascadeBuffer, finestCascade);
}

// Position must be in atmosphere space.
float CalculateSkyVisibility(float3 position, float globalWeatherCoverage)
{
	// #TODO: Indirect occlusion to the entire sky, use the cloud coverage to approximate this. Only if position is below clouds.
    return 1.f - globalWeatherCoverage;
}

#endif  // __VISIBILITY_HLSLI__