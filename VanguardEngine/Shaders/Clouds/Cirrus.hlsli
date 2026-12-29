// Copyright (c) 2019-2022 Andrew Depke

#ifndef __CLOUDS_CIRRUS_HLSLI__
#define __CLOUDS_CIRRUS_HLSLI__

#include "Constants.hlsli"

// How much of the light is blocked at most, with any weather.
static const float cirrusMaximumOpacity = 0.15f;

// Opacity of the cirrus clouds. The position is relative to the camera or world origin in kilometers, on the cirrus layer.
float SampleCirrusOpacity(Texture2D<float4> cirrusTexture, float3 position, float2 wind, float time, float coverage)
{
	// Convert the hit position to global space instead of in atmosphere-local space, otherwise the spherical
	// coordinates will not be correct.
	const float3 globalPosition = position + planetCenter;

	// Convert the cartesian direction to normalized spherical coordinates.
	// Note that the X axis is used as the polar axis, instead of Z to focus spherical distortion towards the horizon,
	// instead of straight up.
	const float radius = length(globalPosition);
	const float theta = atan(globalPosition.y / globalPosition.z);
	const float phi = acos(globalPosition.x / radius);

	const float uvScale = 120.f;
	float2 uv = float2(-phi * uvScale, -theta * uvScale);

	// Apply wind by scrolling the UV coordinates. Wind tends to move faster as you get higher in the atmosphere,
	// so scale faster than the rest of the clouds.
	uv += wind * time * 0.038;

	const float opacityScale = smoothstep(0.f, 0.4f, coverage) * cirrusMaximumOpacity;

	return cirrusTexture.SampleLevel(bilinearWrap, uv, 0).a * opacityScale;
}

#endif  // __CLOUDS_CIRRUS_HLSLI__
