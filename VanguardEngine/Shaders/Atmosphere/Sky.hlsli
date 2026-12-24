// Copyright (c) 2019-2022 Andrew Depke

#ifndef __SKY_HLSLI__
#define __SKY_HLSLI__

#include "Constants.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Volumetrics/PhaseFunctions.hlsli"

// Sky rendering, based on "A Scalable and Production Ready Sky and Atmosphere Rendering Technique" (Hillaire 2020)
// [https://sebh.github.io/publications/egsr2020.pdf]. Differences from the paper:
//   1. The aerial perspective is a high resolution volume with shadows, see SkyVolume.hlsli.
//   2. The two halves of the sky view LUT are inset separately, so filtering doesn't blend them across the horizon.
//   3. Everything works with altitude instead of the radius, since squaring the radius is too imprecise near the ground.
//
// Distances are in kilometers.

// These must match Atmosphere.cpp.
static const float2 skyTransmittanceLutSize = float2(256.f, 64.f);
static const float skyMultipleScatteringLutSize = 32.f;
static const float2 skyViewLutSize = float2(192.f, 108.f);
static const float2 skyIrradianceLutSize = float2(64.f, 2.f);

static const float skyPlanetRadius = -planetCenter.z;

// Fraction of sunlight that reaches the planet surface under fully opaque clouds. The visibility of the sun only has direct
// transmittance, but clouds also scatter a lot of light downwards. Increase to soften the shadows.
static const float cloudShadowMinTransmittance = 0.25f;

// Steps for rays from outside of the atmosphere, which can't use the sky view LUT or the volume.
static const uint skyRayMarchSteps = 64;

// The transmittance and multiple scattering LUTs, which are all that's needed to march the atmosphere.
struct SkyMediaLuts
{
	Texture2D<float4> transmittance;
	Texture2D<float4> multipleScattering;
};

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

// Distributes steps along [0, end], with the smallest steps around the point closest to the ground, where the air is densest.
// This is a quadratic distribution for rays going up.
float GetSkyStepDistance(float fraction, float closest, float end)
{
	const float s = lerp(-sqrt(closest), sqrt(max(end - closest, 0.f)), fraction);
	return closest + s * abs(s);
}

float GetSkyClosestDistance(SkyRay ray, float end)
{
	return clamp(-(skyPlanetRadius + ray.altitude) * ray.viewZenith, 0.f, end);
}

// Transmittance LUT

float2 GetSkyTransmittanceCoord(AtmosphereData atmosphere, float altitude, float zenith)
{
	altitude = clamp(altitude, 0.f, GetSkyThickness(atmosphere));
	const float horizonDistanceTop = sqrt(AltitudeToSquaredOffset(GetSkyThickness(atmosphere)));
	const float horizonDistance = sqrt(AltitudeToSquaredOffset(altitude));
	const float minDistance = GetSkyThickness(atmosphere) - altitude;
	const float maxDistance = horizonDistance + horizonDistanceTop;
	const float x = saturate((DistanceToSkyTop(atmosphere, altitude, zenith) - minDistance) / (maxDistance - minDistance));

	return float2(
		UnitRangeToTextureCoord(x, skyTransmittanceLutSize.x),
		UnitRangeToTextureCoord(horizonDistance / horizonDistanceTop, skyTransmittanceLutSize.y));
}

void GetSkyTransmittanceData(AtmosphereData atmosphere, float2 uv, out float altitude, out float zenith)
{
	const float horizonDistanceTop = sqrt(AltitudeToSquaredOffset(GetSkyThickness(atmosphere)));
	const float horizonDistance = horizonDistanceTop * saturate(TextureCoordToUnitRange(uv.y, skyTransmittanceLutSize.y));
	altitude = SquaredOffsetToAltitude(horizonDistance * horizonDistance);
	const float minDistance = GetSkyThickness(atmosphere) - altitude;
	const float maxDistance = horizonDistance + horizonDistanceTop;
	const float distance = lerp(minDistance, maxDistance, saturate(TextureCoordToUnitRange(uv.x, skyTransmittanceLutSize.x)));
	const float numerator = horizonDistanceTop * horizonDistanceTop - horizonDistance * horizonDistance - distance * distance;
	zenith = distance < 1e-4f ? 1.f : clamp(numerator / (2.f * (skyPlanetRadius + altitude) * distance), -1.f, 1.f);
}

// Transmittance to space, ignoring the planet.
float3 GetSkyTransmittance(AtmosphereData atmosphere, SkyMediaLuts luts, float altitude, float zenith)
{
	return luts.transmittance.SampleLevel(bilinearClamp, GetSkyTransmittanceCoord(atmosphere, altitude, zenith), 0).xyz;
}

// Transmittance to the sun, including the shadow of the planet.
float3 GetSkySunTransmittance(AtmosphereData atmosphere, SkyMediaLuts luts, float altitude, float sunZenith)
{
	altitude = max(altitude, 0.f);
	const float radius = skyPlanetRadius + altitude;
	const float horizonZenith = GetSkyHorizonZenith(altitude);
	const float sunExtent = sunAngularRadius * skyPlanetRadius / radius;

	return GetSkyTransmittance(atmosphere, luts, altitude, sunZenith) * smoothstep(-sunExtent, sunExtent, sunZenith - horizonZenith);
}

// Multiple scattering LUT

float2 GetSkyMultipleScatteringCoord(AtmosphereData atmosphere, float altitude, float sunZenith)
{
	return float2(
		UnitRangeToTextureCoord(saturate(sunZenith * 0.5f + 0.5f), skyMultipleScatteringLutSize),
		UnitRangeToTextureCoord(saturate(altitude / GetSkyThickness(atmosphere)), skyMultipleScatteringLutSize));
}

// Irradiance LUT
// Light from the whole sky on a surface facing up. Only has the altitudes of the planet surface and the cirrus clouds.

float2 GetSkyIrradianceCoord(float altitude, float sunZenith)
{
	const float x = 0.5f + 0.5f * sign(sunZenith) * sqrt(abs(sunZenith));  // More resolution around sunset.

	return float2(
		UnitRangeToTextureCoord(x, skyIrradianceLutSize.x),
		UnitRangeToTextureCoord(saturate(altitude / cirrusCloudAltitude), skyIrradianceLutSize.y));
}

float3 GetSkyIrradiance(Texture2D<float4> irradianceLut, float altitude, float sunZenith)
{
	return irradianceLut.SampleLevel(bilinearClamp, GetSkyIrradianceCoord(altitude, sunZenith), 0).xyz;
}

// Ray marching

// Transmittance from the start of the ray to a distance along it.
float3 IntegrateSkyTransmittance(AtmosphereData atmosphere, SkyRay ray, float end, uint steps)
{
	const float closest = GetSkyClosestDistance(ray, end);

	float3 opticalDepth = 0.f;
	float stepStart = 0.f;
	for (uint i = 0; i < steps; ++i)
	{
		const float stepEnd = GetSkyStepDistance((i + 1.f) / steps, closest, end);
		const float altitude = AdvanceSkyRay(ray, 0.5f * (stepStart + stepEnd)).altitude;
		opticalDepth += SampleSkyMedia(atmosphere, altitude).extinction * (stepEnd - stepStart);
		stepStart = stepEnd;
	}

	return exp(-opticalDepth);
}

// Transmittance to the ground, for rays that hit it. Works from anywhere, including space.
float3 GetSkyGroundTransmittance(AtmosphereData atmosphere, SkyRay ray)
{
	float entryDistance;
	EnterSky(atmosphere, ray, entryDistance);
	return IntegrateSkyTransmittance(atmosphere, ray, DistanceToSkyGround(ray.altitude, ray.viewZenith), 16);
}

// Light scattered within a step along the ray, not attenuated by what's in front of it. Per unit of sun irradiance.
struct SkyStep
{
	float3 sunScattering;  // Only the light directly from the sun, which can be shadowed.
	float3 multipleScattering;
	float3 transmittance;
};

SkyStep IntegrateSkyStep(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, float start, float end)
{
	const SkyRay stepRay = AdvanceSkyRay(ray, 0.5f * (start + end));
	const SkyMedia media = SampleSkyMedia(atmosphere, stepRay.altitude);

	const float3 sunTransmittance = GetSkySunTransmittance(atmosphere, luts, stepRay.altitude, stepRay.sunZenith);
	const float3 multipleScattering = luts.multipleScattering.SampleLevel(bilinearClamp, GetSkyMultipleScatteringCoord(atmosphere, stepRay.altitude, stepRay.sunZenith), 0).xyz;

	SkyStep result;
	result.transmittance = exp(-media.extinction * (end - start));

	// Analytic integration over the step, see: https://www.ea.com/frostbite/news/physically-based-unified-volumetric-rendering-in-frostbite
	const float3 weight = (1.f - result.transmittance) / media.extinction;
	result.sunScattering = weight * sunTransmittance * (media.rayleighScattering * RayleighPhase(ray.viewSun) + media.mieScattering * MiePhase(ray.viewSun, mieAnisotropy));
	result.multipleScattering = weight * multipleScattering * (media.rayleighScattering + media.mieScattering);
	return result;
}

// Integrates the light scattered towards the start of the ray, without any shadows besides the planet.
float3 IntegrateSky(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, float end, uint steps, out float3 transmittance)
{
	const float closest = GetSkyClosestDistance(ray, end);

	float3 scattering = 0.f;
	transmittance = 1.f;
	float stepStart = 0.f;

	for (uint i = 0; i < steps; ++i)
	{
		const float stepEnd = GetSkyStepDistance((i + 1.f) / steps, closest, end);
		const SkyStep skyStep = IntegrateSkyStep(atmosphere, luts, ray, stepStart, stepEnd);
		scattering += transmittance * (skyStep.sunScattering + skyStep.multipleScattering);
		transmittance *= skyStep.transmittance;
		stepStart = stepEnd;
	}

	return scattering * atmosphere.solarIrradiance;
}

// Marches all the way to the ground or to space. Works from anywhere, including space.
float3 IntegrateSkyToEdge(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, bool hitsGround, uint steps, out float3 transmittance)
{
	transmittance = 1.f;

	float entryDistance;
	if (!EnterSky(atmosphere, ray, entryDistance))
		return 0.f;

	const float end = hitsGround ? DistanceToSkyGround(ray.altitude, ray.viewZenith) : DistanceToSkyTop(atmosphere, ray.altitude, ray.viewZenith);
	return IntegrateSky(atmosphere, luts, ray, end, steps, transmittance);
}

// Marches to a distance along the ray, ignoring the ground. Works from anywhere, including space.
float3 IntegrateSkyToDistance(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, float distance, uint steps, out float3 transmittance)
{
	transmittance = 1.f;

	float entryDistance;
	if (!EnterSky(atmosphere, ray, entryDistance) || distance <= entryDistance)
		return 0.f;

	const float end = min(distance - entryDistance, DistanceToSkyTop(atmosphere, ray.altitude, ray.viewZenith));
	return IntegrateSky(atmosphere, luts, ray, end, steps, transmittance);
}

// Sky view LUT
// The top half is the sky and the bottom half is the ground, both with more resolution towards the horizon. Horizontally it's
// the angle to the sun around the up axis, which is symmetric.

float GetSkyHorizonAngle(float altitude)
{
	return 0.5f * pi + atan(sqrt(AltitudeToSquaredOffset(altitude)) / skyPlanetRadius);
}

float2 GetSkyViewCoord(SkyRay ray, bool hitsGround)
{
	const float horizonAngle = GetSkyHorizonAngle(ray.altitude);
	const float viewAngle = acos(clamp(ray.viewZenith, -1.f, 1.f));

	// The rounding error at the horizon can put the angle in the other half, so these need to saturate. The same goes for
	// downwards rays from below the planet surface, which don't hit the ground.
	const float halfHeight = 0.5f * skyViewLutSize.y;
	float v;
	if (hitsGround)
		v = 0.5f + 0.5f * UnitRangeToTextureCoord(sqrt(saturate((viewAngle - horizonAngle) / (pi - horizonAngle))), halfHeight);
	else
		v = 0.5f * UnitRangeToTextureCoord(1.f - sqrt(saturate(1.f - viewAngle / horizonAngle)), halfHeight);

	// Undefined if the view or the sun is straight up or down, but then the LUT doesn't vary horizontally.
	const float sines = sqrt(saturate(1.f - ray.viewZenith * ray.viewZenith) * saturate(1.f - ray.sunZenith * ray.sunZenith));
	const float azimuth = clamp((ray.viewSun - ray.viewZenith * ray.sunZenith) / max(sines, 1e-6f), -1.f, 1.f);
	const float u = UnitRangeToTextureCoord(sqrt(0.5f - 0.5f * azimuth), skyViewLutSize.x);

	return float2(u, v);
}

SkyRay GetSkyViewData(float2 uv, float altitude, float sunZenith, out bool hitsGround)
{
	const float horizonAngle = GetSkyHorizonAngle(altitude);
	const float halfHeight = 0.5f * skyViewLutSize.y;
	hitsGround = uv.y > 0.5f;

	float viewAngle;
	if (hitsGround)
	{
		const float v = saturate(TextureCoordToUnitRange(uv.y * 2.f - 1.f, halfHeight));
		viewAngle = horizonAngle + v * v * (pi - horizonAngle);
	}

	else
	{
		const float v = 1.f - saturate(TextureCoordToUnitRange(uv.y * 2.f, halfHeight));
		viewAngle = horizonAngle * (1.f - v * v);
	}

	const float u = saturate(TextureCoordToUnitRange(uv.x, skyViewLutSize.x));
	const float azimuth = 1.f - 2.f * u * u;

	SkyRay ray;
	ray.altitude = altitude;
	ray.viewZenith = cos(viewAngle);
	ray.sunZenith = sunZenith;
	ray.viewSun = clamp(ray.viewZenith * sunZenith + sin(viewAngle) * sqrt(saturate(1.f - sunZenith * sunZenith)) * azimuth, -1.f, 1.f);
	return ray;
}

// Light scattered between the camera and the ground, or space. Only has the shadow of the planet.
float3 GetUnshadowedSkyScattering(AtmosphereData atmosphere, SkyMediaLuts luts, Texture2D<float4> skyViewLut, SkyRay ray, bool hitsGround)
{
	// The LUT is only accurate from inside of the atmosphere.
	if (ray.altitude > GetSkyThickness(atmosphere))
	{
		float3 transmittance;
		return IntegrateSkyToEdge(atmosphere, luts, ray, hitsGround, skyRayMarchSteps, transmittance);
	}

	return skyViewLut.SampleLevel(bilinearClamp, GetSkyViewCoord(ray, hitsGround), 0).xyz;
}

// Planet surface

// Sun and sky light reflected by the planet, where the ray hits it. Visibility is the fraction of light that isn't blocked by clouds.
float3 GetPlanetRadiance(AtmosphereData atmosphere, SkyMediaLuts luts, Texture2D<float4> irradianceLut, SkyRay ray, float sunVisibility, float skyVisibility)
{
	const float sunZenith = AdvanceSkyRay(ray, DistanceToSkyGround(ray.altitude, ray.viewZenith)).sunZenith;
	const float3 sunIrradiance = atmosphere.solarIrradiance * GetSkySunTransmittance(atmosphere, luts, 0.f, sunZenith) * saturate(sunZenith);
	const float3 skyIrradiance = GetSkyIrradiance(irradianceLut, 0.f, sunZenith);

	return atmosphere.surfaceColor / pi * (sunIrradiance * lerp(cloudShadowMinTransmittance, 1.f, sunVisibility) + skyIrradiance * skyVisibility);
}

#endif  // __SKY_HLSLI__
