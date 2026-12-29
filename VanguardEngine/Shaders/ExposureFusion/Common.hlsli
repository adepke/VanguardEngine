// Copyright (c) 2019-2022 Andrew Depke

#ifndef __EXPOSUREFUSION_COMMON_HLSLI__
#define __EXPOSUREFUSION_COMMON_HLSLI__

#include "RootSignature.hlsli"

// Local exposure with exposure fusion, see ExposureFusionPlan.md.
// Based on Mertens et al. 2007, and https://bartwronski.com/2022/02/28/exposure-fusion-local-tonemapping-for-real-time-rendering/

static const float fusionMiddleGray = 0.18f;
static const float fusionContrast = 0.75f;  // Slope of the lightness curve.
static const float fusionSigma = 0.2f;  // Lower values prefer middle gray more.

// How far the exposures are from the middle one, in stops.
float3 GetFusionBrackets(float highlights, float shadows)
{
	return float3(-highlights, 0.f, shadows);
}

// Stops above middle gray. Invalid values turn into black.
float ComputeFusionStops(float exposedLuminance)
{
	return log2(max(exposedLuminance, 1e-10f) / fusionMiddleGray);
}

// Stand-in for the tone mapper that's cheap to invert. A sigmoid in stops, with middle gray at 0.5.
float3 ComputeFusionLightness(float3 stops)
{
	return 1.f / (1.f + exp2(-fusionContrast * stops));
}

float InvertFusionLightness(float lightness)
{
	// Fusion can leave the range of the curve next to very bright or dark areas, which has no inverse.
	lightness = clamp(lightness, 1e-6f, 1.f - 1e-6f);
	return log2(lightness / (1.f - lightness)) / fusionContrast;
}

// Prefers exposures that are close to middle gray.
float3 ComputeFusionWeights(float3 lightness)
{
	const float3 difference = lightness - 0.5f;
	const float3 weights = exp(-difference * difference / (2.f * fusionSigma * fusionSigma));
	return weights / (weights.x + weights.y + weights.z);
}

// Cubic B-spline with 4 bilinear samples. Bilinear filtering alone has visible diamond shapes.
struct FusionUpsampleFilter
{
	float4 uv;  // Lower in xy, upper in zw.
	float2 upperWeight;
};

FusionUpsampleFilter CreateFusionUpsampleFilter(float2 uv, float2 dimensions)
{
	const float2 position = uv * dimensions - 0.5f;
	const float2 base = floor(position);
	const float2 f = position - base;
	const float2 g = 1.f - f;

	const float2 w0 = g * g * g / 6.f;
	const float2 w1 = (4.f - 6.f * f * f + 3.f * f * f * f) / 6.f;
	const float2 w2 = (4.f - 6.f * g * g + 3.f * g * g * g) / 6.f;
	const float2 w3 = f * f * f / 6.f;

	FusionUpsampleFilter filter;
	filter.uv.xy = (base - 0.5f + w1 / (w0 + w1)) / dimensions;
	filter.uv.zw = (base + 1.5f + w3 / (w2 + w3)) / dimensions;
	filter.upperWeight = w2 + w3;

	return filter;
}

template <typename T>
T FusionUpsample(Texture2D<T> source, FusionUpsampleFilter filter)
{
	const T a = source.SampleLevel(linearMipPointClamp, filter.uv.xy, 0);
	const T b = source.SampleLevel(linearMipPointClamp, filter.uv.zy, 0);
	const T c = source.SampleLevel(linearMipPointClamp, filter.uv.xw, 0);
	const T d = source.SampleLevel(linearMipPointClamp, filter.uv.zw, 0);

	return lerp(lerp(a, b, filter.upperWeight.x), lerp(c, d, filter.upperWeight.x), filter.upperWeight.y);
}

#endif  // __EXPOSUREFUSION_COMMON_HLSLI__
