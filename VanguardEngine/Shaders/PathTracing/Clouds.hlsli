// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_CLOUDS_HLSLI__
#define __PATHTRACING_CLOUDS_HLSLI__

#define CLOUDS_SKIP_EMPTY_NOISE

#include "Clouds/Density.hlsli"
#include "Clouds/Cirrus.hlsli"
#include "Volumetrics/PhaseFunctions.hlsli"
#include "PathTracing/Air.hlsli"
#include "PathTracing/CloudGrid.hlsli"

// Volumetric and cirrus clouds. Uses the same density as raster, always with full detail, but none of its lighting.
//
// About half of the light that's scattered by droplets barely changes direction, by around a degree. Paths that end up in the
// direction of the sun by chance would then be extremely bright, which takes forever to converge. Once a path has been scattered by a
// wide angle, blurring it by another degree makes no visible difference. From then on this narrow peak is treated as if the
// light isn't scattered at all, which makes the clouds thinner. A few percent of it is turned into wide scattering instead, so that light
// changes direction by just as much on average. Everything before that is exact, such as the glow around the sun when
// looking at it through clouds. CLOUD_EXACT_PHASE turns this off.
//
// Distances are in kilometers, and coefficients are per kilometer.

// Cirrus clouds are flat in raster. Here they're a thin layer of ice crystals, that blocks as much light when looking straight up.
static const float cirrusThickness = 0.1f;
static const float cirrusBottom = cirrusCloudAltitude - 0.5f * cirrusThickness;
static const float cirrusTop = cirrusCloudAltitude + 0.5f * cirrusThickness;
static const float cirrusAnisotropy = 0.77f;  // Typical for visible light.
static const float cirrusMajorant = -log(1.f - cirrusMaximumOpacity) / cirrusThickness * 1.001f;

static const JendersieDEonLobes cloudLobes = GetJendersieDEonLobes(cloudDropletDiameter);

// Average cosine of the angle that the wide lobe scatters light by. This is from the moments of Henyey-Greenstein.
static const float cloudDraineCosine = (cloudLobes.anisotropyDraine + cloudLobes.alpha * (0.4f * pow(cloudLobes.anisotropyDraine, 3.f) + 0.6f * cloudLobes.anisotropyDraine))
	/ (1.f + cloudLobes.alpha * (1.f + 2.f * cloudLobes.anisotropyDraine * cloudLobes.anisotropyDraine) / 3.f);
static const float cloudSkippedScattering = (1.f - cloudLobes.weightDraine) * (1.f - (1.f - cloudLobes.anisotropyHG) / (1.f - cloudDraineCosine));

// Range of densities in a part of the cloud layer.
struct CloudCell
{
	float end;  // Distance along the ray.
	float majorant;
};

// Parts of the ray where the altitude is in between, up to two of them. Empty if the start isn't before the end.
float4 IntersectAltitudes(AirRay ray, float bottom, float top, float end)
{
	const float topOffset = ray.squaredOffset - AltitudeToSquaredOffset(top);
	const float topDiscriminant = ray.projection * ray.projection - topOffset;
	if (topDiscriminant <= 0.f)
		return 0.f;

	// Avoids cancellation.
	const float side = ray.projection >= 0.f ? 1.f : -1.f;
	const float topRoot = -(ray.projection + side * sqrt(topDiscriminant));
	const float2 outer = side > 0.f ? float2(topRoot, topOffset / topRoot) : float2(topOffset / topRoot, topRoot);
	float4 ranges = float4(outer, 0.f, 0.f);

	const float bottomOffset = ray.squaredOffset - AltitudeToSquaredOffset(bottom);
	const float bottomDiscriminant = ray.projection * ray.projection - bottomOffset;
	if (bottomDiscriminant > 0.f)
	{
		const float bottomRoot = -(ray.projection + side * sqrt(bottomDiscriminant));
		const float2 inner = side > 0.f ? float2(bottomRoot, bottomOffset / bottomRoot) : float2(bottomOffset / bottomRoot, bottomRoot);
		ranges = float4(outer.x, inner.x, inner.y, outer.y);
	}

	return clamp(ranges, 0.f, end);
}

float GetCloudScale()
{
	return cloudScatteringCoeff.x * 1000.f * bindData.cloudDensityMultiplier;
}

// Scattering by the narrow peak that's left out, relative to all scattering.
float GetSkippedCloudScattering(bool exactPhase)
{
	return exactPhase ? 0.f : cloudSkippedScattering;
}

// Finds an upper bound of the extinction, and how far along the ray it applies. The distance has to be inside of the cloud layer.
CloudCell GetCloudCell(AirRay ray, float3 origin, float3 direction, float distance, bool exactPhase)
{
	Texture3D<float2> grid = ResourceDescriptorHeap[bindData.cloudBoundsTexture];

	const float2 scale = cloudWeatherFrequency * cloudGridSize.xy;
	const float2 position = (origin.xy * 0.001f + direction.xy * distance) * scale + 0.5f * cloudGridSize.xy;
	const float2 cell = floor(position);

	// Stop at the sides of the cell, or once the altitude changed by the height of a cell.
	const float2 velocity = direction.xy * scale;
	const float2 sides = select(abs(velocity) > 1e-9f, (cell + select(velocity > 0.f, 1.f, 0.f) - position) / velocity, 1e9f);
	static const float cellHeight = (cloudLayerTop - cloudLayerBottom) / cloudGridSize.z;
	const float slope = abs(ray.projection + distance) / skyPlanetRadius;
	const float width = min(min(sides.x, sides.y), cellHeight / max(slope, 1e-4f));

	CloudCell result;
	// Always make progress, even with rounding. The bounds have a margin for this.
	result.end = distance + max(width, 1e-4f + distance * 1e-6f);

	const float startAltitude = GetAirAltitude(ray, distance);
	const float endAltitude = GetAirAltitude(ray, result.end);
	const float margin = 0.003f;
	const int first = int((min(startAltitude, endAltitude) - margin - cloudLayerBottom) / cellHeight);
	const int last = int((max(startAltitude, endAltitude) + margin - cloudLayerBottom) / cellHeight);

	const uint2 wrapped = uint2(int2(cell) & int2(cloudGridSize.xy - 1));
	float2 bounds = 0.f;
	for (int i = max(first, 0); i <= min(last, int(cloudGridSize.z) - 1); ++i)
		bounds = max(bounds, grid[uint3(wrapped, i)]);

#ifdef FURNACE
	bounds.y = 1.f;
#endif

	result.majorant = bounds.x * (bounds.y - GetSkippedCloudScattering(exactPhase)) * GetCloudScale();
	return result;
}

// Returns the scattering and extinction with all of the phase function. Precipitation makes clouds absorb light.
float2 SampleCloudCoefficients(float3 position)
{
	Texture2D<float3> weatherTexture = ResourceDescriptorHeap[bindData.cloudWeatherTexture];
	Texture3D<float> baseNoise = ResourceDescriptorHeap[bindData.cloudBaseNoiseTexture];
	Texture3D<float> detailNoise = ResourceDescriptorHeap[bindData.cloudDetailNoiseTexture];
	Texture3D<float4> curlNoise = ResourceDescriptorHeap[bindData.cloudCurlNoiseTexture];

	const float density = SampleCloudDensity(weatherTexture, baseNoise, detailNoise, curlNoise, position, bindData.cloudWind, bindData.cloudTime, true, 0);
	if (density <= 0.f)
		return 0.f;

	const float scattering = density * GetCloudScale();
#ifdef FURNACE
	return scattering;
#else
	return float2(scattering, scattering * SampleWeather(weatherTexture, position).z);
#endif
}

// Clouds in raster are infinitely thin, so the opacity is converted to a density that blocks as much light vertically.
float SampleCirrusScattering(float3 position)
{
	Texture2D<float4> cirrusTexture = ResourceDescriptorHeap[bindData.cloudCirrusTexture];
	return -log(1.f - SampleCirrusOpacity(cirrusTexture, position, bindData.cloudWind, bindData.cloudTime, bindData.cloudCoverage)) / cirrusThickness;
}

// Rejection from Henyey-Greenstein, which only differs by a factor of (1 + alpha * cosine^2).
float SampleDraineCosine(float anisotropy, float alpha, inout PathSampler sampler)
{
	for (uint i = 0; i < 256; ++i)
	{
		const float cosine = SampleHenyeyGreensteinCosine(anisotropy, RandomFloat(sampler));
		if (RandomFloat(sampler) * (1.f + alpha) < 1.f + alpha * cosine * cosine)
			return cosine;
	}

	pathInvalid = true;
	return 1.f;
}

#endif  // __PATHTRACING_CLOUDS_HLSLI__
