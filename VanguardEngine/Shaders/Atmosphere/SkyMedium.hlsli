// Copyright (c) 2019-2022 Andrew Depke

#ifndef __SKYMEDIUM_HLSLI__
#define __SKYMEDIUM_HLSLI__

#include "Constants.hlsli"
#include "Atmosphere/Atmosphere.hlsli"

// The geometry of rays through the atmosphere, and what it's made of. Doesn't use any LUTs, so it's shared with the path tracer.
//
// Distances are in kilometers.

static const float skyPlanetRadius = -planetCenter.z;

// Geometry deeper than this below the planet surface is occluded by the planet. Geometry is allowed to dip below the surface a
// bit, such as valleys below sea level, which should not be covered up.
static const float planetOcclusionDepth = 1.f;

// All angles are the cosine.
struct SkyRay
{
	float altitude;
	float viewZenith;
	float sunZenith;
	float viewSun;
};

struct SkyMedia
{
	float3 rayleighScattering;
	float3 mieScattering;
	float3 extinction;
};

// Returns radius^2 - planetRadius^2, without the precision loss of squaring the radius.
float AltitudeToSquaredOffset(float altitude)
{
	return altitude * (2.f * skyPlanetRadius + altitude);
}

float SquaredOffsetToAltitude(float squaredOffset)
{
	return squaredOffset / (sqrt(max(skyPlanetRadius * skyPlanetRadius + squaredOffset, 0.f)) + skyPlanetRadius);
}

// View rays with a lower zenith hit the ground.
float GetSkyHorizonZenith(float altitude)
{
	return -sqrt(AltitudeToSquaredOffset(altitude)) / (skyPlanetRadius + altitude);
}

float GetSkyThickness(AtmosphereData atmosphere)
{
	return atmosphere.radiusTop - skyPlanetRadius;
}

// Position must be in atmosphere space.
SkyRay CreateSkyRay(float3 position, float3 direction, float3 sunDirection)
{
	const float3 up = normalize(position - planetCenter);
	const float squaredOffset = dot(position, position) + 2.f * skyPlanetRadius * position.z;

	SkyRay ray;
	ray.altitude = max(SquaredOffsetToAltitude(squaredOffset), 0.f);
	ray.viewZenith = dot(up, direction);
	ray.sunZenith = dot(up, sunDirection);
	ray.viewSun = dot(direction, sunDirection);
	return ray;
}

// The altitude is not clamped, so it's negative below the planet surface.
SkyRay AdvanceSkyRay(SkyRay ray, float distance)
{
	const float radius = skyPlanetRadius + ray.altitude;
	const float squaredOffset = AltitudeToSquaredOffset(ray.altitude) + 2.f * radius * ray.viewZenith * distance + distance * distance;

	SkyRay result;
	result.altitude = SquaredOffsetToAltitude(squaredOffset);
	const float newRadius = skyPlanetRadius + result.altitude;
	result.viewZenith = clamp((radius * ray.viewZenith + distance) / newRadius, -1.f, 1.f);
	result.sunZenith = clamp((radius * ray.sunZenith + distance * ray.viewSun) / newRadius, -1.f, 1.f);
	result.viewSun = ray.viewSun;
	return result;
}

// Distance to where the ray leaves the atmosphere, ignoring the planet.
float DistanceToSkyTop(AtmosphereData atmosphere, float altitude, float viewZenith)
{
	const float b = (skyPlanetRadius + altitude) * viewZenith;
	const float c = AltitudeToSquaredOffset(GetSkyThickness(atmosphere)) - AltitudeToSquaredOffset(altitude);
	const float root = sqrt(max(b * b + c, 0.f));

	return max(b > 0.f ? c / (b + root) : root - b, 0.f);  // Avoids cancellation.
}

// Rays that slightly miss the ground return the closest point to it.
float DistanceToSkyGround(float altitude, float viewZenith)
{
	const float b = (skyPlanetRadius + altitude) * viewZenith;
	const float c = AltitudeToSquaredOffset(altitude);
	const float root = sqrt(max(b * b - c, 0.f));

	return c / max(root - b, 1e-6f);  // Avoids cancellation.
}

// Moves the start of the ray to the atmosphere if it's in space. Returns false if it misses the atmosphere.
bool EnterSky(AtmosphereData atmosphere, inout SkyRay ray, out float entryDistance)
{
	entryDistance = 0.f;

	const float thickness = GetSkyThickness(atmosphere);
	if (ray.altitude <= thickness)
		return true;

	const float b = (skyPlanetRadius + ray.altitude) * ray.viewZenith;
	const float c = AltitudeToSquaredOffset(ray.altitude) - AltitudeToSquaredOffset(thickness);
	const float discriminant = b * b - c;
	if (b >= 0.f || discriminant <= 0.f)
		return false;

	entryDistance = c / (sqrt(discriminant) - b);
	ray = AdvanceSkyRay(ray, entryDistance);
	ray.altitude = thickness;
	return true;
}

SkyMedia SampleSkyMedia(AtmosphereData atmosphere, float altitude)
{
	altitude = max(altitude, 0.f);
	const float rayleighDensity = GetAtmosphereLayerDensity(atmosphere.rayleighDensity, altitude);
	const float mieDensity = GetAtmosphereLayerDensity(atmosphere.mieDensity, altitude);
	const float absorptionDensity = GetAtmosphereLayerDensity(atmosphere.absorptionDensity, altitude);

	SkyMedia media;
	media.rayleighScattering = atmosphere.rayleighScattering * rayleighDensity;
	media.mieScattering = atmosphere.mieScattering * mieDensity;
	media.extinction = media.rayleighScattering + atmosphere.mieExtinction * mieDensity + atmosphere.absorptionExtinction * absorptionDensity;
	media.extinction = max(media.extinction, 1e-12f);  // Integration divides by the extinction.
	return media;
}

#endif  // __SKYMEDIUM_HLSLI__
