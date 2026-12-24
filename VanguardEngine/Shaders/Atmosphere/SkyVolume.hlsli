// Copyright (c) 2019-2022 Andrew Depke

#ifndef __SKYVOLUME_HLSLI__
#define __SKYVOLUME_HLSLI__

#include "Constants.hlsli"
#include "Froxel.hlsli"
#include "Atmosphere/Sky.hlsli"
#include "Atmosphere/Visibility.hlsli"

// Froxel volume with the light scattered between the camera and each slice, including the shadows of clouds and geometry.
// Slices are distributed quadratically, starting at the camera. The outermost texels are exactly at the edges of the screen.
//
// Distances are in kilometers.

// Must match Atmosphere.cpp.
static const float3 skyVolumeSize = float3(240.f, 136.f, 64.f);

static const float skyVolumeRange = 128.f;

// Geometry deeper than this below the planet surface is occluded by the planet. Geometry is allowed to dip below the surface a
// bit, such as valleys below sea level, which should not be covered up.
static const float planetOcclusionDepth = 1.f;

float GetSkyVolumeSliceDistance(float slice)
{
	return FroxelQuadraticDistance(slice, skyVolumeSize.z, skyVolumeRange);
}

float3 GetSkyVolumeCoord(float2 uv, float distance)
{
	const float position = FroxelQuadraticSlice(distance, skyVolumeSize.z, skyVolumeRange);

	// Interpolate linearly by distance between two slices, instead of by the square root of it.
	const float slice = floor(position);
	const float fraction = (position * position - slice * slice) / (2.f * slice + 1.f);

	return GetFroxelCoord(uv, slice + fraction, skyVolumeSize);
}

// Each slice of the visibility covers the air between the previous slice and this one, so its center is half a slice closer.
float GetSkyVisibilitySliceDistance(float slice)
{
	return GetSkyVolumeSliceDistance(slice - 0.5f);
}

// Must be the exact inverse of the slice distance, otherwise the history drifts.
float3 GetSkyVisibilityCoord(float2 uv, float distance)
{
	return GetFroxelCoord(uv, FroxelQuadraticSlice(distance, skyVolumeSize.z, skyVolumeRange) + 0.5f, skyVolumeSize);
}

// Continues past the end of the volume, only with the shadows of clouds. Outputs the light that is lost to the shadows.
// This catches any shadow contribution beyond 128km away.
float3 IntegrateSkyPastVolume(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, float3 origin, float3 direction, float end,
	float globalWeatherCoverage, uint cloudShadowMap, uint cloudShadowCascadeBuffer, inout float3 transmittance, out float3 shadowed)
{
	static const uint steps = 8;

	float3 scattering = 0.f;
	shadowed = 0.f;

	end = min(end, DistanceToSkyTop(atmosphere, ray.altitude, ray.viewZenith));
	if (end <= skyVolumeRange)
		return 0.f;

	const float stepSize = (end - skyVolumeRange) / steps;
	for (uint i = 0; i < steps; ++i)
	{
		const float start = skyVolumeRange + i * stepSize;
		const float center = start + 0.5f * stepSize;
		const float visibility = CalculateSunVisibility(origin + direction * center, globalWeatherCoverage, cloudShadowMap, cloudShadowCascadeBuffer);

		const SkyStep skyStep = IntegrateSkyStep(atmosphere, luts, ray, start, start + stepSize);
		scattering += transmittance * (skyStep.sunScattering * visibility + skyStep.multipleScattering);
		shadowed += transmittance * skyStep.sunScattering * (1.f - visibility);
		transmittance *= skyStep.transmittance;
	}

	scattering *= atmosphere.solarIrradiance;
	shadowed *= atmosphere.solarIrradiance;
	return scattering;
}

#endif  // __SKYVOLUME_HLSLI__
