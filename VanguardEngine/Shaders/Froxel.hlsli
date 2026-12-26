// Copyright (c) 2019-2022 Andrew Depke

#ifndef __FROXEL_HLSLI__
#define __FROXEL_HLSLI__

#include "Camera.hlsli"
#include "Math.hlsli"

// Shared math for grids of froxels, which are voxels aligned to the camera frustum. Every user has its own grid.

// Slice distributions
// Slices can be fractional. The distance can be along the ray or along the forward axis, that's up to the grid.

// Every slice is deeper than the previous one by a constant ratio. Starts at the near distance. For the last slice to be at the
// range like below, the ratio is pow(range / nearDistance, 1 / (sliceCount - 1)).
float FroxelExponentialDistance(float slice, float nearDistance, float ratio)
{
	return nearDistance * pow(abs(ratio), slice);
}

// Not clamped, so it's negative in front of the near distance. The inverse log is 1 / log(ratio).
float FroxelExponentialSlice(float distance, float nearDistance, float inverseLogRatio)
{
	return log(distance / nearDistance) * inverseLogRatio;
}

// Starts at the camera, and the last slice is at the range.
float FroxelQuadraticDistance(float slice, float sliceCount, float range)
{
	const float fraction = slice / (sliceCount - 1.f);
	return range * fraction * fraction;
}

// Clamped to the range.
float FroxelQuadraticSlice(float distance, float sliceCount, float range)
{
	return sqrt(saturate(distance / range)) * (sliceCount - 1.f);
}

// Volume textures
// The centers of the outermost texels are exactly at the edges of the screen.

float2 GetFroxelUv(float2 froxel, float2 size)
{
	return froxel / (size - 1.f);
}

// Texture coordinates to sample a volume with, where whole slices are at the texel centers.
float3 GetFroxelCoord(float2 uv, float slice, float3 size)
{
	return float3(
		UnitRangeToTextureCoord(uv.x, size.x),
		UnitRangeToTextureCoord(uv.y, size.y),
		(slice + 0.5f) / size.z);
}

// Temporal accumulation

// Finds where a point was on the screen in the last frame, and how far it was from the camera. Only accounts for camera movement.
// Distances are along the ray, in meters. The size is the width and height of the grid. Returns false if the point was off screen
// or behind the camera.
bool ReprojectFroxel(Camera camera, float2 uv, float distance, float2 size, out float2 previousUv, out float previousDistance)
{
	// Relative to the previous camera, since world space is too imprecise far away from the origin.
	const float3 offset = ComputeRayDirection(camera, uv) * distance + (camera.position.xyz - camera.lastFramePosition.xyz);
	const float3 previousViewSpace = mul(float4(offset, 0.f), camera.lastFrameView).xyz;
	const float4 previousClipSpace = mul(float4(previousViewSpace, 1.f), camera.lastFrameProjection);

	previousUv = 0.f;
	previousDistance = length(offset);

	// Behind the camera.
	if (previousClipSpace.w <= 0.f)
		return false;

	previousUv = ClipSpaceToUv(previousClipSpace / previousClipSpace.w);

	// The outermost texels are at the edges of the screen, so allow for half a texel to not lose them to rounding errors.
	return all(abs(previousUv - 0.5f) <= 0.5f + 0.5f / size);
}

// Three random numbers in [0, 1), which vary by froxel and frame.
float3 GetFroxelNoise(Texture2D<float> blueNoiseTexture, uint3 froxel, uint frame)
{
	uint width, height;
	blueNoiseTexture.GetDimensions(width, height);

	// The texture has a single channel, so use a different part of it for each dimension. The slices need to be different as
	// well, otherwise their noise adds up along the view ray instead of averaging out.
	float3 noise;
	for (uint i = 0; i < 3; ++i)
	{
		const uint2 offset = froxel.z * uint2(37, 53) + i * uint2(71, 19);
		noise[i] = blueNoiseTexture.Load(uint3((froxel.xy + offset) % uint2(width, height), 0));
	}

	// Wrapped, since the fraction loses precision for large numbers.
	return frac(noise + (frame % 1024) * float3(0.8191725134f, 0.6710436067f, 0.5497004779f));  // R3 sequence.
}

// Turns uniform noise into an offset of up to one froxel to either side, with the same weights as linear filtering.
float2 GetFroxelTentOffset(float2 noise)
{
	return select(noise < 0.5f, sqrt(2.f * noise) - 1.f, 1.f - sqrt(2.f - 2.f * noise));
}

// Returns a random position on the screen to sample a froxel at. Users interpolate between froxels, so the pixels that read this one
// are up to a full froxel away. This covers all of them, with the same weights as the interpolation. Mirrored at the edges of the screen.
float2 GetFroxelSampleUv(uint2 froxel, float2 size, float2 noise)
{
	const float2 uv = abs(GetFroxelUv(froxel + GetFroxelTentOffset(noise), size));
	return 1.f - abs(1.f - uv);
}

// Distance along the ray to the geometry in the depth buffer, in meters. Extremely large if there isn't any.
float LoadGeometryDistance(Camera camera, Texture2D<float> geometryDepthTexture, float2 uv)
{
	uint width, height;
	geometryDepthTexture.GetDimensions(width, height);
	const float depth = geometryDepthTexture.Load(uint3(min(uv * float2(width, height), float2(width, height) - 1.f), 0));

	return HitGeometry(depth) ? ComputeRayDistance(camera, uv, depth) : 1e30f;
}

#endif  // __FROXEL_HLSLI__
