// Copyright (c) 2019-2022 Andrew Depke

#ifndef __CLOUDS_SHADOWMAP_HLSLI__
#define __CLOUDS_SHADOWMAP_HLSLI__

#include "Constants.hlsli"
#include "Geometry.hlsli"
#include "Volumetrics/ShadowCascades.hlsli"

// Cascaded Beer shadow maps for clouds. Each texel is a ray traveling from the sun down through the cloud layer:
//   R: front depth, distance from the top of the cloud layer to the first cloud, kilometers.
//   G: mean extinction between the first and last cloud along the ray, per kilometer.
//   B: total optical depth.
// Depth is relative to the top of the layer instead of a light space plane, since R11G11B10 doesn't have the
// precision for plane-relative depth in the larger cascades.
// The cascades are in kilometers.

static const uint cloudShadowMaxCascades = 4;  // Keep in sync with Clouds.h.

float EvaluateBeerShadow(float3 shadow, float receiverDepth)
{
	return exp(-min(shadow.z, shadow.y * max(receiverDepth - shadow.x, 0.f)));
}

// Blends transmittance of the 4 nearest texels. Using hardware filtering would blend optical depth instead, which
// dilates the shadows due to the exponential.
float SampleCloudShadowCascade(Texture2DArray<float3> shadowMap, uint cascadeIndex, float2 uv, float receiverDepth)
{
	uint width, height, slices;
	shadowMap.GetDimensions(width, height, slices);

	const float2 texel = uv * float2(width, height) - 0.5f;
	const int2 base = (int2)floor(texel);
	const float2 blend = texel - base;
	const int2 maxTexel = int2(width, height) - 1;

	float4 transmittance;
	[unroll]
	for (int i = 0; i < 4; ++i)
	{
		const int2 coord = clamp(base + int2(i & 1, i >> 1), 0, maxTexel);
		transmittance[i] = EvaluateBeerShadow(shadowMap.Load(int4(coord, cascadeIndex, 0)), receiverDepth);
	}

	const float2 rows = lerp(transmittance.xz, transmittance.yw, blend.x);
	return lerp(rows.x, rows.y, blend.y);
}

// Returns the transmittance from the position towards the sun, only considering clouds. Position is in atmosphere space.
// The sun direction is intentionally not an input, since cascades must be sampled with the direction they were rendered with.
// Outputs the finest cascade used, which is cloudShadowMaxCascades if the position is outside of the map.
float SampleCloudShadow(Texture2DArray<float3> shadowMap, StructuredBuffer<ShadowCascade> cascades, float3 position,
	float outsideTransmittance, out uint finestCascade)
{
	float transmittance = 0.f;
	float remainingWeight = 1.f;
	finestCascade = cloudShadowMaxCascades;

	for (uint i = 0; i < cloudShadowMaxCascades && remainingWeight > 0.f; ++i)
	{
		const ShadowCascade cascade = cascades[i];
		if (cascade.size <= 0.f)
			break;

		const float2 cascadePosition = GetShadowCascadePosition(cascade, position);
		const float weight = GetShadowCascadeWeight(cascadePosition);
		if (weight <= 0.f)
			continue;

		// Distance to the top of the cloud layer. 0 if the position is above it, which is never shadowed.
		float2 topIntersect;
		RaySphereIntersectionPrecise(position, cascade.sunDirection, planetCenter, -planetCenter.z + cloudLayerTop, topIntersect);

		transmittance += remainingWeight * weight * SampleCloudShadowCascade(shadowMap, i, cascadePosition * 0.5f + 0.5f, topIntersect.y);
		remainingWeight *= 1.f - weight;
		finestCascade = min(finestCascade, i);
	}

	return transmittance + remainingWeight * outsideTransmittance;
}

#endif  // __CLOUDS_SHADOWMAP_HLSLI__
