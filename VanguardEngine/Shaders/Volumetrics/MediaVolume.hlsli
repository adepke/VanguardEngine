// Copyright (c) 2019-2022 Andrew Depke

#ifndef __MEDIAVOLUME_HLSLI__
#define __MEDIAVOLUME_HLSLI__

#include "Froxel.hlsli"
#include "Volumetrics/Media.hlsli"

// Froxel volume with the light from the media between the camera and the end of each slice, and the transmittance.
// Every slice is deeper than the previous one by a constant ratio. The first slice starts at the camera.
// The outermost texels are exactly at the edges of the screen.

// Must match ParticipatingMedia.cpp.
static const float3 mediaVolumeSize = float3(240.f, 136.f, 128.f);

static const float mediaFirstSliceDepth = 0.5f;
static const float mediaSliceRatio = pow(mediaRange / mediaFirstSliceDepth, 1.f / (mediaVolumeSize.z - 1.f));
static const float mediaInverseLogSliceRatio = (mediaVolumeSize.z - 1.f) / log(mediaRange / mediaFirstSliceDepth);

float GetMediaSliceEnd(float slice)
{
	return FroxelExponentialDistance(slice, mediaFirstSliceDepth, mediaSliceRatio);
}

float GetMediaSliceStart(uint slice)
{
	return slice == 0 ? 0.f : GetMediaSliceEnd(slice - 1.f);
}

// Accumulated visibility of the lights. The point lights use a coarser volume, where each slice covers two of the regular ones.
static const float3 mediaLocalVolumeSize = float3(120.f, 68.f, 64.f);

float GetMediaLocalSliceStart(uint slice)
{
	return GetMediaSliceStart(slice * 2);
}

float GetMediaLocalSliceEnd(uint slice)
{
	return GetMediaSliceEnd(slice * 2 + 1.f);
}

// Returns the fractional slice, where the center of each slice is a whole number. All of the slices except for the first are spaced
// exponentially. Must be the exact inverse of the slice centers, otherwise the history drifts.
float GetMediaCenterSlice(float distance, float firstCenter, float secondCenter, float inverseLogRatio)
{
	return distance < secondCenter
		? max((distance - firstCenter) / (secondCenter - firstCenter), 0.f)
		: 1.f + FroxelExponentialSlice(distance, secondCenter, inverseLogRatio);
}

float GetMediaVisibilitySlice(float distance)
{
	return GetMediaCenterSlice(distance, 0.5f * GetMediaSliceEnd(0.f), 0.5f * (GetMediaSliceEnd(0.f) + GetMediaSliceEnd(1.f)), mediaInverseLogSliceRatio);
}

float GetMediaLocalVisibilitySlice(float distance)
{
	return GetMediaCenterSlice(distance, 0.5f * GetMediaSliceEnd(1.f), 0.5f * (GetMediaSliceEnd(1.f) + GetMediaSliceEnd(3.f)), 0.5f * mediaInverseLogSliceRatio);
}

// Returns the light from the media in front of a distance along the ray, and the transmittance.
float4 SampleMediaVolume(Texture3D<float4> volume, float2 uv, float distance)
{
	distance = min(distance, mediaRange);

	// The slices before and after the distance. There's nothing in front of the first slice.
	const float previous = min(floor(FroxelExponentialSlice(max(distance, 1e-4f), mediaFirstSliceDepth, mediaInverseLogSliceRatio)), mediaVolumeSize.z - 2.f);
	const float4 back = volume.SampleLevel(bilinearClamp, GetFroxelCoord(uv, max(previous + 1.f, 0.f), mediaVolumeSize), 0);
	float4 front = float4(0.f, 0.f, 0.f, 1.f);
	float start = 0.f;
	if (previous >= 0.f)
	{
		front = volume.SampleLevel(bilinearClamp, GetFroxelCoord(uv, previous, mediaVolumeSize), 0);
		start = GetMediaSliceEnd(previous);
	}

	const float end = GetMediaSliceEnd(max(previous + 1.f, 0.f));
	const float fraction = saturate((distance - start) / (end - start));

	// Interpolate as if the media in between is uniform. Interpolating linearly causes bands where dense media meets a surface.
	// Dense media can have no transmittance left. It can't be exactly 0, since pow(0, 0) is NaN if the distance is right at the start
	// of the slice.
	const float sliceTransmittance = clamp(back.w / max(front.w, 1e-6f), 1e-20f, 1.f);
	const float transmittance = pow(sliceTransmittance, fraction);
	const float weight = 1.f - sliceTransmittance < 0.001f ? fraction : (1.f - transmittance) / (1.f - sliceTransmittance);

	return float4(lerp(front.xyz, back.xyz, weight), front.w * transmittance);
}

#endif  // __MEDIAVOLUME_HLSLI__
