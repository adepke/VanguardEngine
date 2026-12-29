// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_AIR_HLSLI__
#define __PATHTRACING_AIR_HLSLI__

#include "Math.hlsli"
#include "Atmosphere/SkyMedium.hlsli"
#include "Volumetrics/PhaseFunctions.hlsli"
#include "PathTracing/Resources.hlsli"
#include "PathTracing/Sampler.hlsli"

// The atmosphere, see Volume.hlsli for how light travels through it. Doesn't use any of the sky LUTs, since they are what the path tracer is compared to.
//
// The amount of air is different for each color channel, which a single path has to account for. One channel is picked at random
// to make all decisions. Along with the throughput, the path tracks how likely it would've been with each other channel, relative
// to the picked one (the ratio). Dividing by the average ratio combines all channels with MIS. See: A null-scattering path integral
// formulation of light transport (Miller et al. 2019), and the volumetric integrator of pbrt-v4.
//
// Distances are in kilometers.

struct AirRay
{
	float squaredOffset;  // Of the origin, see AltitudeToSquaredOffset. Negative below the planet surface, which geometry can be.
	float projection;  // Distance from the point closest to the planet center to the origin. Negative when heading down.
	float3 direction;
};

// Color state of a path.
struct PathColor
{
	float3 throughput;
	float3 ratio;
	uint channel;
};

// Weight of light carried by the path, combining all channels with MIS.
float3 GetPathWeight(PathColor color)
{
#ifdef FORCED_CHANNEL
	return color.throughput / color.ratio[color.channel];
#else
	return color.throughput * 3.f / (color.ratio.x + color.ratio.y + color.ratio.z);
#endif
}

// Altitudes where rays are split into segments. Includes where the ozone density has kinks. The altitude and all densities are
// smooth and monotonic within a segment.
static const uint airShellCount = 8;
static float airShells[airShellCount];

AtmosphereData LoadAtmosphere()
{
	StructuredBuffer<AtmosphereData> atmosphereBuffer = ResourceDescriptorHeap[bindData.atmosphereBuffer];
	AtmosphereData atmosphere = atmosphereBuffer[0];

#ifdef FURNACE
	atmosphere.absorptionExtinction = 0.f;
	atmosphere.mieExtinction = atmosphere.mieScattering;
	atmosphere.surfaceColor = 1.f;
#endif

	const DensityLayer ozone = atmosphere.absorptionDensity;
	const float ozoneStart = ozone.heightScale != 0.f ? clamp(-ozone.offset / ozone.heightScale, 6.f, 16.f) : 10.f;
	airShells[0] = 1.f;
	airShells[1] = 3.f;
	airShells[2] = 6.f;
	airShells[3] = ozoneStart;
	airShells[4] = 16.f;
	airShells[5] = clamp(ozone.width, 16.f, 30.f);
	airShells[6] = clamp(2.f * ozone.width - ozoneStart, 30.f, 60.f);
	airShells[7] = 60.f;

	return atmosphere;
}

// Position is in meters.
AirRay CreateAirRay(float3 position, float3 direction)
{
	const float3 origin = position * 0.001f;

	AirRay ray;
	ray.squaredOffset = dot(origin, origin) + 2.f * skyPlanetRadius * origin.z;
	ray.projection = dot(origin, direction) + skyPlanetRadius * direction.z;
	ray.direction = direction;
	return ray;
}

float GetAirAltitude(AirRay ray, float distance)
{
	return SquaredOffsetToAltitude(max(ray.squaredOffset + distance * (2.f * ray.projection + distance), 0.f));
}

// This is the only place that decides if a ray hits the planet, so that sampling lights and hitting them by chance always agree.
bool IntersectPlanet(AirRay ray, out float distance)
{
	distance = 0.f;
	const float squaredOffset = max(ray.squaredOffset, 0.f);  // Origins below the surface count as being on it.
	const float discriminant = ray.projection * ray.projection - squaredOffset;
	if (ray.projection >= 0.f || discriminant < 0.f)
		return false;

	distance = squaredOffset / (sqrt(discriminant) - ray.projection);  // Avoids cancellation.
	return true;
}

// Range of the ray inside of the atmosphere, ignoring the planet.
bool IntersectAir(AtmosphereData atmosphere, AirRay ray, out float start, out float end)
{
	start = 0.f;
	end = 0.f;

	const float c = ray.squaredOffset - AltitudeToSquaredOffset(GetSkyThickness(atmosphere));
	const float discriminant = ray.projection * ray.projection - c;
	if (discriminant <= 0.f || (c >= 0.f && ray.projection >= 0.f))
		return false;

	const float root = sqrt(discriminant);
	if (c > 0.f)
	{
		start = c / (root - ray.projection);
		end = root - ray.projection;
	}

	else
	{
		end = ray.projection > 0.f ? -c / (root + ray.projection) : root - ray.projection;
	}

	return true;
}

// Number of segments along any ray: down through the shells, and back up.
static const uint airSegmentCount = 2 * airShellCount + 2;

// Rays going up don't need the segments that go down.
uint GetFirstAirSegment(AirRay ray)
{
	return ray.projection >= 0.f ? airShellCount + 1 : 0;
}

float GetAirSegmentEnd(AirRay ray, uint segment, float segmentStart, float end)
{
	if (segment == airSegmentCount - 1)
		return end;

	const float closest = -ray.projection;
	float distance = closest;

	if (segment != airShellCount)
	{
		const bool descending = segment < airShellCount;
		const uint shell = descending ? airShellCount - 1 - segment : segment - airShellCount - 1;
		const float c = ray.squaredOffset - AltitudeToSquaredOffset(airShells[shell]);
		const float discriminant = ray.projection * ray.projection - c;

		if (discriminant > 0.f)
		{
			const float root = sqrt(discriminant);
			if (ray.projection > 0.f)
				distance = descending ? -ray.projection - root : -c / (ray.projection + root);
			else
				distance = descending ? c / (root - ray.projection) : root - ray.projection;
		}
	}

	return clamp(distance, segmentStart, end);
}

// Upper bound of the extinction in all channels, between two altitudes. This only works within a segment.
float GetAirMajorant(AtmosphereData atmosphere, float altitudeA, float altitudeB)
{
	const float lowest = min(altitudeA, altitudeB);
	const float highest = max(altitudeA, altitudeB);
	const float3 absorption = atmosphere.absorptionExtinction;

	const float majorant =
		max(atmosphere.rayleighScattering.x, max(atmosphere.rayleighScattering.y, atmosphere.rayleighScattering.z)) * GetAtmosphereLayerDensity(atmosphere.rayleighDensity, lowest) +
		max(atmosphere.mieExtinction.x, max(atmosphere.mieExtinction.y, atmosphere.mieExtinction.z)) * GetAtmosphereLayerDensity(atmosphere.mieDensity, lowest) +
		max(absorption.x, max(absorption.y, absorption.z)) * GetAtmosphereLayerDensity(atmosphere.absorptionDensity, clamp(atmosphere.absorptionDensity.width, lowest, highest));

	return majorant * 1.001f + 1e-9f;  // Margin for rounding.
}

float3 GetAirTransmittance(AtmosphereData atmosphere, AirRay ray, float start, float end)
{
	// 4 point Gauss-Legendre quadrature for each segment. This is accurate because everything is smooth within one.
	static const float2 nodes = float2(0.3399810435848563f, 0.8611363115940526f);
	static const float2 weights = float2(0.6521451548625461f, 0.3478548451374538f);

	float3 opticalDepth = 0.f;
	float segmentStart = start;
	for (uint segment = GetFirstAirSegment(ray); segment < airSegmentCount && segmentStart < end; ++segment)
	{
		const float segmentEnd = GetAirSegmentEnd(ray, segment, segmentStart, end);
		const float halfLength = 0.5f * (segmentEnd - segmentStart);
		if (halfLength <= 0.f)
			continue;

		const float center = segmentStart + halfLength;
		opticalDepth += halfLength * (
			weights.x * (SampleSkyMedia(atmosphere, GetAirAltitude(ray, center - halfLength * nodes.x)).extinction + SampleSkyMedia(atmosphere, GetAirAltitude(ray, center + halfLength * nodes.x)).extinction) +
			weights.y * (SampleSkyMedia(atmosphere, GetAirAltitude(ray, center - halfLength * nodes.y)).extinction + SampleSkyMedia(atmosphere, GetAirAltitude(ray, center + halfLength * nodes.y)).extinction));
		segmentStart = segmentEnd;
	}

	return exp(-opticalDepth);
}

// Scattering coefficient multiplied by the phase function.
float3 EvaluateAirPhase(SkyMedia media, float cosine)
{
	return media.rayleighScattering * RayleighPhase(cosine) + media.mieScattering * MiePhase(cosine, mieAnisotropy);
}

float SampleRayleighCosine(float random)
{
	const float q = 4.f * random - 2.f;
	const float a = pow(q + sqrt(q * q + 1.f), 1.f / 3.f);
	return a - 1.f / a;
}

float SampleHenyeyGreensteinCosine(float anisotropy, float random)
{
	if (abs(anisotropy) < 1e-3f)
		return 2.f * random - 1.f;

	const float s = (1.f - anisotropy * anisotropy) / (1.f - anisotropy + 2.f * anisotropy * random);
	return clamp((1.f + anisotropy * anisotropy - s * s) / (2.f * anisotropy), -1.f, 1.f);
}

// Rejection from Henyey-Greenstein, which only differs by a factor of (1 + cosine^2).
float SampleMieCosine(float anisotropy, inout PathSampler sampler)
{
	for (uint i = 0; i < 64; ++i)
	{
		const float cosine = SampleHenyeyGreensteinCosine(anisotropy, RandomFloat(sampler));
		if (RandomFloat(sampler) * 2.f < 1.f + cosine * cosine)
			return cosine;
	}

	pathInvalid = true;
	return 1.f;
}

#endif  // __PATHTRACING_AIR_HLSLI__
