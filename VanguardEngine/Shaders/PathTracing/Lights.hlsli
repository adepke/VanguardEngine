// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_LIGHTS_HLSLI__
#define __PATHTRACING_LIGHTS_HLSLI__

#include "Constants.hlsli"
#include "Color.hlsli"
#include "Math.hlsli"
#include "PathTracing/Resources.hlsli"

// The buffer has all point lights first, followed by all directional lights.
struct PathTracerLight
{
	float3 position;  // World space for point lights, or the direction towards directional lights.
	float sourceRadius;  // See light.hlsli. In meters.
	// Point lights: irradiance at a distance of 1 meter. They don't have a range limit, unlike in raster.
	// Directional lights: irradiance outside of the atmosphere. They're disks with the size of the sun.
	float3 irradiance;
	float padding;
};

PathTracerLight LoadPointLight(uint index)
{
	StructuredBuffer<PathTracerLight> lights = ResourceDescriptorHeap[bindData.lightBuffer];
	return lights[index];
}

PathTracerLight LoadDirectionalLight(uint index)
{
	return LoadPointLight(pointLightCount + index);
}

// 1 - cos(sunAngularRadius), computing it directly is imprecise.
static const float sunSinHalfRadius = sin(0.5f * sunAngularRadius);
static const float sunCapHeight = 2.f * sunSinHalfRadius * sunSinHalfRadius;

float3 SampleSunDirection(float3 sunDirection, float2 random)
{
	const float height = random.x * sunCapHeight;
	const float sinTheta = sqrt(height * (2.f - height));
	const float phi = 2.f * pi * random.y;
	const float3 local = float3(sinTheta * cos(phi), sinTheta * sin(phi), 1.f - height);
	return normalize(mul(local, ComputeOrthonormalBasis(sunDirection)));
}

// Probability density of sampling any direction on the disk, including the choice of the directional light.
float GetSunPdf()
{
	return 1.f / (2.f * pi * sunCapHeight * bindData.directionalLightCount);
}

float3 GetSunRadiance(float3 irradiance)
{
	const float sine = sin(sunAngularRadius);
	return irradiance / (pi * sine * sine);
}

bool HitsSun(float3 direction, float3 sunDirection)
{
	// The cosine isn't precise enough for such a small angle.
	const float3 offset = direction - sunDirection;
	return dot(offset, offset) < 4.f * sunSinHalfRadius * sunSinHalfRadius;
}

// Probability that light should be sampled at all. Finding out how much light arrives is expensive, so lights that are too far away
// to matter are mostly skipped. Whatever is found has to be divided by the probability, which makes this correct on average.
// The expected luminance never depends on the current sample, otherwise that wouldn't be true.
//
// The contribution is an estimate of what the light adds to the pixel, preferably too high. If it's too low, this only adds noise.
float GetLightSamplingProbability(float3 contribution)
{
	// Anything brighter than this, relative to the pixel, is always sampled. Also limits how much a light that's rarely sampled adds at
	// once, which has to stay below the noise of a single sample.
	static const float threshold = 0.2f;
	// The image could've been completely different before the first sample.
	const float minimum = bindData.sampleIndex > 0 ? 1.f / 1024.f : 1.f / 16.f;

	const float luminance = LinearToLuminance(contribution);
	const float limit = threshold * expectedLuminance;
	return luminance < limit ? max(luminance / limit, minimum) : 1.f;
}

#endif  // __PATHTRACING_LIGHTS_HLSLI__
