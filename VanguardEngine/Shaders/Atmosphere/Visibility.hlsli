// Copyright (c) 2019-2022 Andrew Depke

#ifndef __VISIBILITY_HLSLI__
#define __VISIBILITY_HLSLI__

#include "Math.hlsli"
#include "Constants.hlsli"
#include "Clouds/ShadowMap.hlsli"

// Fit to the average transmittance of the cloud layer, for when there's no shadow map to sample. Coverage is a noise
// threshold and not the fraction of the sky covered by clouds, so it can't be used directly.
float GetAverageCloudTransmittance(float globalWeatherCoverage)
{
	return 1.f - smoothstep(0.35f, 0.85f, globalWeatherCoverage);
}

// Transmittance through the clouds towards the sun. Position must be in atmosphere space. Doesn't consider geometry, that's
// covered by ray traced shadows. The shadow map is 0 when it's disabled, or if the sun is below the horizon.
float CalculateSunVisibility(float3 position, float globalWeatherCoverage, uint cloudShadowMap, uint cloudShadowCascadeBuffer, out uint finestCascade)
{
	finestCascade = cloudShadowMaxCascades;
	if (cloudShadowMap == 0)
		return 1.f;

	// Nothing to cast shadows above the clouds. The average transmittance below doesn't consider the altitude.
	if (length(position - planetCenter) >= -planetCenter.z + cloudLayerTop)
		return 1.f;

	Texture2DArray<float3> shadowMap = ResourceDescriptorHeap[cloudShadowMap];
	StructuredBuffer<CloudShadowCascade> cascades = ResourceDescriptorHeap[cloudShadowCascadeBuffer];

	// Positions outside of the shadow map use the average.
	return SampleCloudShadow(shadowMap, cascades, position, GetAverageCloudTransmittance(globalWeatherCoverage), finestCascade);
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