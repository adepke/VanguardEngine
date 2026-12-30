// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_LIGHTS_HLSLI__
#define __PATHTRACING_LIGHTS_HLSLI__

#include "Constants.hlsli"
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
	return LoadPointLight(bindData.pointLightCount + index);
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

#endif  // __PATHTRACING_LIGHTS_HLSLI__
