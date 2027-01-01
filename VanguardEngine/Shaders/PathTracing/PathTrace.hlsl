// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Color.hlsli"
#include "PathTracing/Resources.hlsli"
#include "PathTracing/Sampler.hlsli"
#include "PathTracing/BSDF.hlsli"
#include "PathTracing/Surface.hlsli"
#include "PathTracing/Lights.hlsli"
#include "PathTracing/Volume.hlsli"

// Reference path tracer, the ground truth for everything that's approximated by raster. See PathTracerPlan.md.
//
// Not included yet: transparency.
//
// Everything in the scene is always rendered. The macros are only for validating the path tracer itself, besides JITTER:
// - CLOUD_EXACT_PHASE: see Clouds.hlsli.
// - JITTER: antialiasing.
// - FURNACE: replaces all lights with a uniform white environment. With materials that don't absorb light, the result must be white.
// - LAMBERT_ONLY, NO_ENERGY_COMPENSATION: see BSDF.hlsli.
// - WHITE_NOISE: see Sampler.hlsli.
// - SUN_LIGHT_SAMPLING_ONLY, SUN_BSDF_SAMPLING_ONLY: disables MIS for the sun on surfaces.
// - FORCED_CHANNEL: only traces a single color channel.

// Paths are randomly ended after this many bounces, if they don't carry much light.
static const uint rouletteStart = 3;

// Whether paths keep the narrow scattering of clouds after they were scattered by a wide angle.
#ifdef CLOUD_EXACT_PHASE
static const bool usesExactPhase = true;
#else
static const bool usesExactPhase = false;
#endif

float MaxComponent(float3 value)
{
	return max(value.x, max(value.y, value.z));
}

bool IsFinite(float3 value)
{
	// The compiler is allowed to assume that there are no infinities or NaNs, so look at the bits.
	return all((asuint(value) & 0x7f800000) != 0x7f800000);
}

float PowerHeuristic(float pdf, float otherPdf)
{
	const float squared = pdf * pdf;
	return squared / (squared + otherPdf * otherPdf);
}

// Light from a directional light that arrives in a direction towards it. Only includes what isn't scattered on the way.
VolumeLight GetSunVisibility(AtmosphereData atmosphere, float3 origin, float3 direction, bool exactPhase, inout PathSampler sampler)
{
	const VolumeRay ray = CreateVolumeRay(atmosphere, origin, direction, maximumRayDistance);

	float distance;
	if (IntersectPlanet(ray.air, distance))
		return (VolumeLight)0;

	if (!TraceShadow(origin, direction, 1e9f))
		return (VolumeLight)0;

	return GetVolumeTransmittance(atmosphere, ray, ray.end, exactPhase, sampler);
}

// Everything that's needed to light a point on a surface.
struct ShadingPoint
{
	float3 position;
	float3 geometricNormal;
	float offset;
	float3x3 basis;  // Tangent to world space.
	float3 view;  // Tangent space.
	Bsdf bsdf;
};

float3 EvaluateShadingPoint(ShadingPoint shading, float3 direction, out float pdf)
{
	const float3 result = EvaluateBsdf(shading.bsdf, shading.view, mul(shading.basis, direction), pdf);

	// Directions that go into the actual surface are above it for the normal map. Sampling rejects these as well.
	if (dot(direction, shading.geometricNormal) <= 0.f)
		return 0.f;

	return result;
}

float3 SampleSunLight(AtmosphereData atmosphere, ShadingPoint shading, inout PathSampler sampler)
{
	const float lightRandom = RandomFloat(sampler);
	const float2 random = SampleDecision(sampler);

#ifndef SUN_BSDF_SAMPLING_ONLY
	if (bindData.directionalLightCount == 0)
		return 0.f;

	const PathTracerLight light = LoadDirectionalLight(uint(lightRandom * bindData.directionalLightCount));
	const float3 direction = SampleSunDirection(light.position, random);

	float bsdfPdf;
	const float3 bsdf = EvaluateShadingPoint(shading, direction, bsdfPdf);
	if (all(bsdf <= 0.f))
		return 0.f;

	const float lightPdf = GetSunPdf();
#ifdef SUN_LIGHT_SAMPLING_ONLY
	const float weight = 1.f;
#else
	const float weight = PowerHeuristic(lightPdf, bsdfPdf);
#endif

	const float3 origin = OffsetRayOrigin(shading.position, shading.geometricNormal, shading.offset);
	return bsdf * GetSunRadiance(light.irradiance) * GetSunVisibility(atmosphere, origin, direction, usesExactPhase, sampler).wide * weight / lightPdf;
#else
	return 0.f;
#endif
}

// Includes the weight of the path.
float3 SamplePointLights(AtmosphereData atmosphere, ShadingPoint shading, float3 pathWeight, inout PathSampler sampler)
{
	if (pointLightCount == 0)
		return 0.f;

	// Resampled importance sampling. Considers a limited number of lights, and picks one of them by how much light it would
	// contribute without shadows. With few lights that's all of them. Otherwise the lights are split into equally large groups, and one
	// from each is considered.
	const uint candidates = min(pointLightCount, 64);

	float totalWeight = 0.f;
	float3 picked = 0.f;  // Without shadows.
	float pickedLuminance = 0.f;
	float3 pickedPosition = 0.f;
	float pickedSourceRadius = 0.f;

	for (uint i = 0; i < candidates; ++i)
	{
		const uint first = i * pointLightCount / candidates;
		const uint groupSize = (i + 1) * pointLightCount / candidates - first;
		const uint index = first + (groupSize > 1 ? uint(RandomFloat(sampler) * groupSize) : 0);

		const PathTracerLight light = LoadPointLight(index);
		const float3 offset = light.position - shading.position;
		const float squaredDistance = dot(offset, offset);
		if (squaredDistance <= 0.f)
			continue;

		float pdf;
		const float3 contribution = EvaluateShadingPoint(shading, offset / sqrt(squaredDistance), pdf) * light.irradiance / squaredDistance;
		const float luminance = LinearToLuminance(contribution);
		if (luminance <= 0.f)
			continue;

		const float weight = luminance * groupSize;
		totalWeight += weight;
		if (RandomFloat(sampler) * totalWeight < weight)
		{
			picked = contribution;
			pickedLuminance = luminance;
			pickedPosition = light.position;
			pickedSourceRadius = light.sourceRadius;
		}
	}

	if (pickedLuminance <= 0.f)
		return 0.f;

	picked *= pathWeight * totalWeight / pickedLuminance;
	const float probability = GetLightSamplingProbability(picked);
	if (RandomFloat(sampler) >= probability)
		return 0.f;

	const float3 origin = OffsetRayOrigin(shading.position, shading.geometricNormal, shading.offset);
	const float3 offset = pickedPosition - origin;
	const float distance = length(offset);
	const float3 direction = offset / distance;
	// Only shortens the shadow ray. The light is still a point, so no other sampling could find it and this doesn't need MIS.
	const float visibleDistance = max(distance - pickedSourceRadius, 0.f);
	if (!TraceShadow(origin, direction, visibleDistance))
		return 0.f;

	// Ignores the planet, since lights reach nowhere near far enough for its curvature to matter.
	const VolumeRay ray = CreateVolumeRay(atmosphere, origin, direction, visibleDistance * 0.001f);
	return picked * GetVolumeTransmittance(atmosphere, ray, ray.end, usesExactPhase, sampler).wide / probability;
}

float3 TracePath(float3 origin, float3 direction, float minimumDistance, inout PathSampler sampler)
{
	const AtmosphereData atmosphere = LoadAtmosphere();
	Texture2D<float2> specularAlbedoLut = ResourceDescriptorHeap[bindData.specularAlbedoTexture];

	PathColor color;
	color.throughput = 1.f;
	color.ratio = 1.f;
#ifdef FORCED_CHANNEL
	color.channel = FORCED_CHANNEL;
	color.throughput = 0.f;
	color.throughput[color.channel] = 1.f;
#else
	color.channel = min(uint(RandomFloat(sampler) * 3.f), 2);
#endif

	float3 radiance = 0.f;
	bool sunVisible = true;  // Whether light from the sun counts if the ray hits it.
	bool exactPhase = true;  // Whether narrow scattering in clouds matters, see Clouds.hlsli.
	float bsdfPdf = -1.f;  // Of the current direction, negative if it's not from a surface.

	for (uint bounce = 0; ; ++bounce)
	{
		StartVertex(sampler, bounce);

		// Find what's at the end of the ray.

		TriangleHit hit;
		Surface surface = (Surface)0;
		bool hitsSurface = false;
		float hitDistance = minimumDistance;
		[loop]
		for (uint layer = 0; ; ++layer)
		{
			hitsSurface = TraceClosest(origin, direction, hitDistance, hit);
			if (!hitsSurface)
				break;

			surface = LoadSurface(hit, direction);
			// The camera sees through the back of surfaces, like in raster. They're solid for all other rays.
			if (bounce > 0 || !surface.hidden)
				break;

			if (layer > 256)
			{
				pathInvalid = true;
				break;
			}

			hitDistance = hit.distance + max(hit.distance * 1e-6f, 1e-5f);
		}
		minimumDistance = 0.f;

		float planetDistance;
		bool hitsPlanet = IntersectPlanet(CreateAirRay(origin, direction), planetDistance);

		if (hitsPlanet && hitsSurface)
		{
			// Geometry is allowed to be slightly below the planet surface without being covered by it.
			const float3 position = surface.position * 0.001f;
			const float altitude = SquaredOffsetToAltitude(dot(position, position) + 2.f * skyPlanetRadius * position.z);
			if (planetDistance > hit.distance * 0.001f || altitude > -planetOcclusionDepth)
				hitsPlanet = false;
			else
				hitsSurface = false;
		}

		// Light can be scattered before getting there.

		float rayEnd = hitsSurface ? hit.distance * 0.001f : maximumRayDistance;
		if (hitsPlanet)
			rayEnd = planetDistance;

		const VolumeRay ray = CreateVolumeRay(atmosphere, origin, direction, rayEnd);

		if (bounce < bindData.maxBounces && pointLightCount > 0)
			radiance += SampleVolumePointLights(atmosphere, ray, exactPhase, GetPathWeight(color), sampler);

		float scatterDistance;
		VolumeMedia media;
		float3 emitted;
		const bool scattered = TraceVolume(atmosphere, ray, exactPhase, color, sampler, scatterDistance, media, emitted);
		radiance += emitted;

		if (scattered)
		{
			if (bounce >= bindData.maxBounces || all(media.scattering <= 0.f))
				break;

			origin += direction * (scatterDistance * 1000.f);

			const float lightRandom = RandomFloat(sampler);
			const float2 random = SampleDecision(sampler);
			if (bindData.directionalLightCount > 0)
			{
				const PathTracerLight light = LoadDirectionalLight(uint(lightRandom * bindData.directionalLightCount));
				const float3 lightDirection = SampleSunDirection(light.position, random);
				const VolumeLight phase = EvaluateVolumePhase(media, dot(direction, lightDirection));
				const VolumeLight visibility = GetSunVisibility(atmosphere, origin, lightDirection, exactPhase, sampler);
				radiance += GetPathWeight(color) * (phase.narrow * visibility.narrow + phase.wide * visibility.wide) * GetSunRadiance(light.irradiance) / GetSunPdf();
			}

			// Only absorbed in this channel. The other ones can still continue, but not from here.
			if (media.scattering[color.channel] <= 0.f)
				break;

			direction = SampleVolumeDirection(media, direction, exactPhase, color, sampler);

			// The phase functions are so wide that light sampling is always better, so hitting the sun by chance doesn't count.
			sunVisible = false;
			bsdfPdf = -1.f;
		}

		else
		{
			if (!hitsSurface && !hitsPlanet)
			{
#ifdef FURNACE
				radiance += GetPathWeight(color);
#else
				if (sunVisible)
				{
					const float weight = bsdfPdf >= 0.f ? PowerHeuristic(bsdfPdf, GetSunPdf()) : 1.f;
					for (uint i = 0; i < bindData.directionalLightCount; ++i)
					{
						const PathTracerLight light = LoadDirectionalLight(i);
						if (HitsSun(direction, light.position))
							radiance += GetPathWeight(color) * GetSunRadiance(light.irradiance) * weight;
					}
				}
#endif

				break;
			}

			ShadingPoint shading;
			if (hitsSurface)
			{
				radiance += GetPathWeight(color) * surface.emissive;

				shading.position = surface.position;
				shading.geometricNormal = surface.geometricNormal;
				shading.offset = surface.offset;
				shading.basis = ComputeOrthonormalBasis(surface.normal);
				shading.view = mul(shading.basis, -direction);
				shading.bsdf = CreateBsdf(surface.baseColor, surface.metalness, surface.perceptualRoughness, shading.view.z, specularAlbedoLut);
			}

			else
			{
				// Put the position exactly on the planet surface.
				float3 position = origin * 0.001f + direction * planetDistance;
				const float3 up = normalize(position - planetCenter);
				position -= up * SquaredOffsetToAltitude(dot(position, position) + 2.f * skyPlanetRadius * position.z);

				shading.position = position * 1000.f;
				shading.geometricNormal = up;
				shading.offset = 1e-3f;
				shading.basis = ComputeOrthonormalBasis(up);
				shading.view = mul(shading.basis, -direction);
				shading.view.z = max(shading.view.z, 1e-4f);  // Rounding, this is a perfect sphere.
				shading.bsdf = CreateLambertBsdf(atmosphere.surfaceColor);
			}

			if (bounce >= bindData.maxBounces)
				break;

			const float3 weight = GetPathWeight(color);
			radiance += weight * SampleSunLight(atmosphere, shading, sampler);
			radiance += SamplePointLights(atmosphere, shading, weight, sampler);

			const float lobeRandom = SampleDecision(sampler).x;
			const float3 light = SampleBsdf(shading.bsdf, shading.view, lobeRandom, SampleDecision(sampler));
			direction = normalize(mul(light, shading.basis));

			const float3 bsdf = EvaluateShadingPoint(shading, direction, bsdfPdf);
			if (bsdfPdf <= 0.f || all(bsdf <= 0.f))
				break;

			color.throughput *= bsdf / bsdfPdf;
			origin = OffsetRayOrigin(shading.position, shading.geometricNormal, shading.offset);
			sunVisible = true;
			exactPhase = usesExactPhase;

#ifdef SUN_LIGHT_SAMPLING_ONLY
			sunVisible = false;
#elif defined(SUN_BSDF_SAMPLING_ONLY)
			bsdfPdf = -1.f;
#endif
		}

		// Only the relative values matter, so prevent them from overflowing.
		const float scale = 1.f / MaxComponent(color.ratio);
		color.throughput *= scale;
		color.ratio *= scale;

		if (bounce >= rouletteStart)
		{
			const float survival = min(MaxComponent(GetPathWeight(color)), 1.f);
			if (!(RandomFloat(sampler) < survival))
				break;

			color.throughput /= survival;
		}
	}

	return radiance;
}

// Samples from before this dispatch, for all pixels of the group.
groupshared float2 previousLuminance[64];

// Guesses the brightness of a pixel from all samples so far. Few samples say very little about a single pixel, a lot of them are
// completely black. The pixels around it make up for that until there are more.
float GetExpectedLuminance(uint groupIndex)
{
	float2 neighbors = 0.f;
	for (uint i = 0; i < 64; ++i)
		neighbors += previousLuminance[i];

	// Worth as much as this many samples of the pixel itself.
	static const float neighborSamples = 4.f;
	const float average = neighbors.x / max(neighbors.y, 1.f);
	return (previousLuminance[groupIndex].x + average * neighborSamples) / (previousLuminance[groupIndex].y + neighborSamples);
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
	const uint2 pixel = dispatchId.xy + bindData.tileOffset;

	RWTexture2D<float4> accumulation = ResourceDescriptorHeap[bindData.accumulationTexture];
	const float4 previous = all(pixel < bindData.resolution) ? accumulation[pixel] : 0.f;
	// Until there's a sample, the previous image is a better guess than nothing. Most of the time the camera just moved a bit.
	const bool hasPrevious = (bindData.sampleIndex > 0 || bindData.hasPreviousImage) && previous.w > 0.f;
	previousLuminance[groupIndex] = hasPrevious ? float2(LinearToLuminance(previous.xyz), previous.w) : 0.f;
	GroupMemoryBarrierWithGroupSync();
	expectedLuminance = GetExpectedLuminance(groupIndex);

	if (any(pixel >= bindData.resolution))
		return;

	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	const Camera camera = cameraBuffer[bindData.cameraIndex];

	PathSampler sampler = CreatePathSampler(pixel, bindData.sampleIndex);

#ifdef JITTER
	const float2 offset = SampleDecision(sampler);
#else
	const float2 offset = 0.5f;
#endif

	const float2 uv = (pixel + offset) / bindData.resolution;
	const float3 radiance = TracePath(camera.position.xyz, ComputeRayDirection(camera, uv), camera.nearPlane * length(ComputeViewSpaceRay(camera, uv)), sampler);

	// The sum of all samples, along with how many there are. The count is negative if any of the samples were invalid.
	float4 accumulated = bindData.sampleIndex > 0 ? previous : 0.f;

	if (pathInvalid || !IsFinite(radiance))
	{
		accumulated.w = -abs(accumulated.w) - 1.f;
	}

	else
	{
		accumulated.xyz += radiance;
		accumulated.w += accumulated.w < 0.f ? -1.f : 1.f;
	}

	accumulation[pixel] = accumulated;
}
