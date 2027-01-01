// Copyright (c) 2019-2022 Andrew Depke

#ifndef __MEDIA_HLSLI__
#define __MEDIA_HLSLI__

#include "RootSignature.hlsli"
#include "Light.hlsli"
#include "Volumetrics/ShadowCascades.hlsli"

// Local participating media, such as fog and smoke. Each volume is an oriented box filled with media.
// Nothing here knows about froxels, so that anything can use it. Distances are in meters.

// Media fades out before it reaches this distance from the camera. Must match ParticipatingMedia.cpp.
static const float mediaRange = 500.f;
static const float mediaFadeDistance = 50.f;

static const float mediaNoiseTextureSize = 128.f;

// The value of the highest density in a density texture. Must match SparseVolume.h.
static const float mediaDensityScale = 32768.f;

// Must match ParticipatingMedia.cpp.
struct MediaVolume
{
	float3 center;  // World space.
	float extinction;
	// The axes of the box in world space, normalized.
	float3 axisX;
	float anisotropy;
	float3 axisY;
	float noiseStrength;
	float3 axisZ;
	float noiseScale;  // Repetitions per meter.
	float3 halfSize;
	float padding0;
	float3 scattering;
	float padding1;
	float3 emissive;
	float padding2;
	float3 noiseOffset;  // In repetitions.
	float padding3;
	float3 voxelsPerMeter;  // Along the axes of the box.
	uint densityTexture;  // 0 if the density is uniform.
};

// The space of the box. Not scaled, so the units are still meters.
float3 DirectionToMediaSpace(MediaVolume volume, float3 direction)
{
	return float3(dot(direction, volume.axisX), dot(direction, volume.axisY), dot(direction, volume.axisZ));
}

float3 PositionToMediaSpace(MediaVolume volume, float3 position)
{
	return DirectionToMediaSpace(volume, position - volume.center);
}

// Size of a region along the axes of the box. The region is spanned by three vectors in world space.
float3 GetMediaFootprint(MediaVolume volume, float3 a, float3 b, float3 c)
{
	return abs(DirectionToMediaSpace(volume, a)) + abs(DirectionToMediaSpace(volume, b)) + abs(DirectionToMediaSpace(volume, c));
}

float GetMediaFade(float cameraDistance)
{
	return saturate((mediaRange - cameraDistance) / mediaFadeDistance);
}

// Returns the average density in a small region of the density texture, from 0 to 1. Always 1 without a texture. The region has to be
// inside of the box, and is blurred to the same size along all axes.
float SampleMediaDensityTexture(MediaVolume volume, float3 localPosition, float3 footprint)
{
	if (volume.densityTexture == 0)
		return 1.f;

	Texture3D<float> densityTexture = ResourceDescriptorHeap[NonUniformResourceIndex(volume.densityTexture)];
	const float3 footprintVoxels = footprint * volume.voxelsPerMeter;
	const float footprintSize = max(footprintVoxels.x, max(footprintVoxels.y, footprintVoxels.z));

	// Blending between texels reaches further than the size of a texel. This has the same variance as an average of the region.
	const float mip = log2(max(footprintSize / sqrt(3.f), 1.f));
	const float3 uv = localPosition / (2.f * volume.halfSize) + 0.5f;

	return densityTexture.SampleLevel(bilinearClamp, uv, mip) / mediaDensityScale;
}

// Returns the average density multiplier, from 0 to 1, of the media in a small region around a point. Averaging avoids aliasing,
// which would flicker when the camera or the media moves.
float SampleMediaDensity(MediaVolume volume, Texture3D<float> noiseTexture, float3 localPosition, float3 footprint)
{
	footprint = max(footprint, 0.0001f);

	const float3 low = max(localPosition - 0.5f * footprint, -volume.halfSize);
	const float3 high = min(localPosition + 0.5f * footprint, volume.halfSize);
	const float3 coverage = saturate((high - low) / footprint);
	float density = coverage.x * coverage.y * coverage.z;

	// Only the part of the region that's inside of the box.
	if (density > 0.f)
		density *= SampleMediaDensityTexture(volume, 0.5f * (low + high), high - low);

	if (density <= 0.f || volume.noiseStrength <= 0.f)
		return density;

	// The density is linear in the noise, so that the mips of the noise are the average density.
	const float footprintTexels = max(footprint.x, max(footprint.y, footprint.z)) * volume.noiseScale * mediaNoiseTextureSize;
	const float3 coord = localPosition * volume.noiseScale + volume.noiseOffset;
	const float noise = noiseTexture.SampleLevel(bilinearWrap, coord, log2(max(footprintTexels, 1.f)));

	return density * (1.f - volume.noiseStrength * noise);
}

// Returns the distances where a ray enters and exits the box, or an exit before the entry if it misses the box. Both are negative
// if the box is behind the origin. The box can be enlarged by a padding.
float2 IntersectMedia(MediaVolume volume, float3 origin, float3 direction, float3 padding)
{
	const float3 localOrigin = PositionToMediaSpace(volume, origin);
	float3 localDirection = DirectionToMediaSpace(volume, direction);
	localDirection = select(abs(localDirection) < 1e-7f, 1e-7f, localDirection);  // Avoids dividing 0 by 0.

	const float3 halfSize = volume.halfSize + padding;
	const float3 a = (-halfSize - localOrigin) / localDirection;
	const float3 b = (halfSize - localOrigin) / localDirection;
	const float3 entry = min(a, b);
	const float3 exit = max(a, b);

	return float2(max(entry.x, max(entry.y, entry.z)), min(exit.x, min(exit.y, exit.z)));
}

// Average transmittance over a distance with this much optical depth, assuming that it's uniform. Also works with a negative
// optical depth, which is when the transmittance increases along the way.
float GetAverageTransmittance(float opticalDepth)
{
	// The series avoids dividing by 0.
	if (abs(opticalDepth) < 0.01f)
		return 1.f - opticalDepth * (0.5f - opticalDepth / 6.f);

	return (1.f - exp(-opticalDepth)) / opticalDepth;
}

// Iterates over the volumes in a mask. Returns false if there are none left.
bool NextMediaVolume(inout uint4 mask, out uint index)
{
	for (uint i = 0; i < 4; ++i)
	{
		if (mask[i] != 0)
		{
			const uint bit = firstbitlow(mask[i]);
			mask[i] &= mask[i] - 1;
			index = i * 32 + bit;
			return true;
		}
	}

	index = 0;
	return false;
}

// Returns the transmittance through all of the media between a position and the source radius of a point light.
float GetMediaTransmittance(StructuredBuffer<MediaVolume> volumes, Texture3D<float> noiseTexture, Light light, float3 position, float3 cameraPosition)
{
	static const uint noiseSampleCount = 4;
	static const uint densitySampleCount = 8;  // Has a lot more detail than the noise.

	const float centerDistance = length(light.position - position);
	const float3 direction = (light.position - position) / max(centerDistance, 1e-4f);
	const float lightDistance = max(centerDistance - light.sourceRadius, 0.f);

	float opticalDepth = 0.f;
	uint4 mask = light.mediaMask;
	uint index;
	while (NextMediaVolume(mask, index))
	{
		// Most of the volumes aren't in the way. Compare against a sphere around the box first, since that's a lot cheaper.
		const float3 offset = volumes[index].center - position;
		const float3 halfSize = volumes[index].halfSize;
		const float3 closest = offset - direction * clamp(dot(offset, direction), 0.f, lightDistance);
		if (dot(closest, closest) > dot(halfSize, halfSize))
			continue;

		const MediaVolume volume = volumes[index];
		const float2 intersection = IntersectMedia(volume, position, direction, 0.f);
		const float start = max(intersection.x, 0.f);
		const float end = min(intersection.y, lightDistance);
		if (end <= start)
			continue;

		// Without noise or a texture the density is uniform, so this is exact.
		float density = 1.f;
		if (volume.noiseStrength > 0.f || volume.densityTexture != 0)
		{
			const uint sampleCount = volume.densityTexture != 0 ? densitySampleCount : noiseSampleCount;
			const float sampleLength = (end - start) / sampleCount;
			const float mip = log2(max(sampleLength * volume.noiseScale * mediaNoiseTextureSize, 1.f));
			const float3 localPosition = PositionToMediaSpace(volume, position);
			const float3 localDirection = DirectionToMediaSpace(volume, direction);
			const float3 footprint = abs(localDirection) * sampleLength;

			density = 0.f;
			for (uint i = 0; i < sampleCount; ++i)
			{
				const float3 samplePosition = localPosition + localDirection * (start + (i + 0.5f) * sampleLength);
				float densitySample = SampleMediaDensityTexture(volume, samplePosition, footprint);
				if (volume.noiseStrength > 0.f)
					densitySample *= 1.f - volume.noiseStrength * noiseTexture.SampleLevel(bilinearWrap, samplePosition * volume.noiseScale + volume.noiseOffset, mip);

				density += densitySample;
			}

			density /= sampleCount;
		}

		const float fade = GetMediaFade(length(position + direction * (0.5f * (start + end)) - cameraPosition));
		opticalDepth += volume.extinction * density * fade * (end - start);

		// Nothing else can make a visible difference.
		if (opticalDepth > 12.f)
			return 0.f;
	}

	return exp(-opticalDepth);
}

// Shadow map
// Each texel is a ray traveling away from the sun. It stores the range along the ray that contains all of the media, and a curve of the
// optical depth from the sun to a number of points within the range. The points are only inside of volumes, so the space in between
// doesn't waste any of them. Depth is measured from the plane through the origin of the world that faces the sun.

// Must match ParticipatingMedia.cpp.
static const uint mediaShadowCascades = 3;
static const uint mediaShadowPoints = 32;

// Fully opaque past this point.
static const float mediaShadowMaxOpticalDepth = 16.f;

struct MediaShadowMap
{
	Texture2DArray<float2> ranges;
	Texture3D<float2> curves;  // Position in the range and optical depth, both from 0 to 1. The cascades are stacked along Z.
	StructuredBuffer<ShadowCascade> cascades;  // In meters.
};

float SampleMediaShadowTexel(MediaShadowMap shadowMap, int2 texel, uint cascadeIndex, float depth)
{
	const float2 range = shadowMap.ranges.Load(int4(texel, cascadeIndex, 0));
	if (depth <= range.x)
		return 1.f;

	const uint curveBase = cascadeIndex * mediaShadowPoints;
	if (depth >= range.y)
		return exp(-mediaShadowMaxOpticalDepth * shadowMap.curves.Load(int4(texel, curveBase + mediaShadowPoints - 1, 0)).y);

	// Binary search for the points on either side.
	const float position = (depth - range.x) / (range.y - range.x);
	uint low = 0;
	uint high = mediaShadowPoints - 1;
	float2 lowPoint = 0.f;
	float2 highPoint = shadowMap.curves.Load(int4(texel, curveBase + high, 0));
	while (high - low > 1)
	{
		const uint middle = (low + high) / 2;
		const float2 middlePoint = shadowMap.curves.Load(int4(texel, curveBase + middle, 0));
		if (middlePoint.x <= position)
		{
			low = middle;
			lowPoint = middlePoint;
		}
		else
		{
			high = middle;
			highPoint = middlePoint;
		}
	}

	const float fraction = saturate((position - lowPoint.x) / max(highPoint.x - lowPoint.x, 1e-6f));
	return exp(-mediaShadowMaxOpticalDepth * lerp(lowPoint.y, highPoint.y, fraction));
}

// Returns the transmittance from a position towards the sun, only considering media.
float SampleMediaShadow(MediaShadowMap shadowMap, float3 position)
{
	uint width, height, slices;
	shadowMap.ranges.GetDimensions(width, height, slices);

	float transmittance = 0.f;
	float remainingWeight = 1.f;
	for (uint i = 0; i < mediaShadowCascades && remainingWeight > 0.f; ++i)
	{
		const ShadowCascade cascade = shadowMap.cascades[i];
		const float2 cascadePosition = GetShadowCascadePosition(cascade, position);
		const float weight = GetShadowCascadeWeight(cascadePosition);
		if (weight <= 0.f)
			continue;

		// Blend the transmittance of the 4 nearest texels, like the cloud shadow map.
		const float2 texel = (cascadePosition * 0.5f + 0.5f) * float2(width, height) - 0.5f;
		const int2 base = (int2)floor(texel);
		const float2 blend = texel - base;
		const float depth = -dot(position, cascade.sunDirection);

		float4 samples;
		for (uint j = 0; j < 4; ++j)
			samples[j] = SampleMediaShadowTexel(shadowMap, clamp(base + int2(j & 1, j >> 1), 0, int2(width, height) - 1), i, depth);

		const float2 rows = lerp(samples.xz, samples.yw, blend.x);
		transmittance += remainingWeight * weight * lerp(rows.x, rows.y, blend.y);
		remainingWeight *= 1.f - weight;
	}

	// There's no media outside of the shadow map.
	return transmittance + remainingWeight;
}

#endif  // __MEDIA_HLSLI__
