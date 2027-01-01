// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_VOLUME_HLSLI__
#define __PATHTRACING_VOLUME_HLSLI__

#include "Color.hlsli"
#include "Volumetrics/Media.hlsli"
#include "PathTracing/Air.hlsli"
#include "PathTracing/Clouds.hlsli"
#include "PathTracing/Lights.hlsli"
#include "PathTracing/Tracing.hlsli"

// Everything that light can scatter off without hitting a surface: the atmosphere, and boxes of participating media. Both can
// overlap. Unlike in raster, media has no maximum distance and doesn't fade out.
//
// Distances along rays are in kilometers, and coefficients are per kilometer.

// For rays that don't hit anything.
static const float maximumRayDistance = 1e6f;

struct VolumeRay
{
	float3 origin;  // Meters.
	float3 direction;
	float end;
	AirRay air;
	// Range inside of the atmosphere. Empty if the ray misses it.
	float airStart;
	float airEnd;
	// Ranges inside of the clouds, see IntersectAltitudes.
	float4 clouds;
	float4 cirrus;
};

// Light that's scattered by a narrow angle is treated differently from everything else, see Clouds.hlsli.
struct VolumeLight
{
	float3 narrow;
	float3 wide;
};

VolumeRay CreateVolumeRay(AtmosphereData atmosphere, float3 origin, float3 direction, float end)
{
	VolumeRay ray;
	ray.origin = origin;
	ray.direction = direction;
	ray.end = end;
	ray.air = CreateAirRay(origin, direction);
	ray.airStart = end;
	ray.airEnd = end;
	ray.clouds = 0.f;
	ray.cirrus = 0.f;

	if (hasClouds)
	{
		ray.clouds = IntersectAltitudes(ray.air, cloudLayerBottom, cloudLayerTop, end);
		ray.cirrus = IntersectAltitudes(ray.air, cirrusBottom, cirrusTop, end);
	}

	float start, exit;
	if (IntersectAir(atmosphere, ray.air, start, exit) && start < end)
	{
		ray.airStart = start;
		ray.airEnd = min(exit, end);
	}

	return ray;
}

MediaVolume LoadMediaVolume(uint index)
{
	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.mediaVolumeBuffer];
	MediaVolume volume = volumes[index];

	volume.extinction *= 1000.f;
	volume.scattering = min(volume.scattering * 1000.f, volume.extinction);  // More would create energy.
	volume.emissive *= 1000.f;

#ifdef FURNACE
	volume.scattering = volume.extinction;
	volume.emissive = 0.f;
#endif

	return volume;
}

// Range of the ray inside of the box. The exit is before the entry if it misses.
float2 IntersectMediaVolume(MediaVolume volume, VolumeRay ray)
{
	return IntersectMedia(volume, ray.origin, ray.direction, 0.f) * 0.001f;
}

// Gaps in the density, which is 1 - noiseStrength * noise. Always the most detailed mip, there's no need to filter.
float SampleMediaVolumeNoise(MediaVolume volume, VolumeRay ray, float distance)
{
	Texture3D<float> noiseTexture = ResourceDescriptorHeap[bindData.mediaNoiseTexture];
	const float3 localPosition = PositionToMediaSpace(volume, ray.origin + ray.direction * (distance * 1000.f));
	return noiseTexture.SampleLevel(bilinearWrap, localPosition * volume.noiseScale + volume.noiseOffset, 0);
}

// The ray is split into segments. Each has a constant majorant, which is an upper bound of the extinction in all channels.
struct VolumeSegment
{
	float start;
	float end;
	bool inAir;
	float majorant;
};

struct VolumeIterator
{
	float position;
	// The range before the atmosphere, then the segments of the atmosphere, and then the range behind it.
	uint step;
	float stepEnd;
	bool inAir;
};

VolumeIterator BeginVolumeSegments()
{
	return (VolumeIterator)0;
}

// Shortens the segment to the end of the range if it starts inside of it, or to the start of it otherwise. Returns whether it's inside.
bool ClipVolumeSegment(inout VolumeSegment segment, float2 range)
{
	if (range.y <= max(range.x, segment.start))
		return false;

	const bool inside = range.x <= segment.start;
	segment.end = min(segment.end, inside ? range.y : range.x);
	return inside;
}

// Returns false at the end of the ray.
bool NextVolumeSegment(AtmosphereData atmosphere, VolumeRay ray, bool exactPhase, inout VolumeIterator iterator, out VolumeSegment segment)
{
	segment = (VolumeSegment)0;

	while (iterator.position >= iterator.stepEnd)
	{
		if (iterator.step > airSegmentCount + 1)
			return false;

		iterator.inAir = false;
		if (iterator.step == 0)
		{
			iterator.stepEnd = ray.airStart;
			iterator.step = 1 + GetFirstAirSegment(ray.air);
		}

		else if (iterator.step <= airSegmentCount)
		{
			iterator.stepEnd = GetAirSegmentEnd(ray.air, iterator.step - 1, iterator.position, ray.airEnd);
			iterator.inAir = true;
			++iterator.step;
		}

		else
		{
			iterator.stepEnd = ray.end;
			++iterator.step;
		}
	}

	segment.start = iterator.position;
	segment.end = iterator.stepEnd;
	segment.inAir = iterator.inAir;

	// Split at the sides of all boxes.
	for (uint i = 0; i < mediaVolumeCount; ++i)
	{
		const MediaVolume volume = LoadMediaVolume(i);
		const float2 range = IntersectMediaVolume(volume, ray);
		if (!ClipVolumeSegment(segment, range))
			continue;

		segment.majorant += volume.extinction;
		// Light that's emitted is only found at collisions, so there have to be some even if the media is transparent.
		if (any(volume.emissive > 0.f))
			segment.majorant += 1.f / (range.y - range.x);
	}

	if (hasClouds)
	{
		const bool inFirstCirrus = ClipVolumeSegment(segment, ray.cirrus.xy);
		const bool inSecondCirrus = ClipVolumeSegment(segment, ray.cirrus.zw);
		if (inFirstCirrus || inSecondCirrus)
			segment.majorant += cirrusMajorant;

		const bool inFirstClouds = ClipVolumeSegment(segment, ray.clouds.xy);
		const bool inSecondClouds = ClipVolumeSegment(segment, ray.clouds.zw);
		if (inFirstClouds || inSecondClouds)
		{
			const CloudCell cell = GetCloudCell(ray.air, ray.origin, ray.direction, segment.start, exactPhase);
			segment.end = min(segment.end, cell.end);
			segment.majorant += cell.majorant;
		}
	}

	if (segment.inAir)
		segment.majorant += GetAirMajorant(atmosphere, GetAirAltitude(ray.air, segment.start), GetAirAltitude(ray.air, segment.end));

	iterator.position = segment.end;
	return true;
}

// Everything at a single point.
struct VolumeMedia
{
	SkyMedia air;
	float3 localScattering;
	float localAnisotropy;
	float cloudNarrowScattering;  // Forward peak of the droplets, zero if it's left out.
	float cloudWideScattering;
	float cirrusScattering;
	float3 scattering;  // Total.
	float3 extinction;  // Total.
	float3 emissive;
};

VolumeMedia SampleVolumeMedia(AtmosphereData atmosphere, VolumeRay ray, float distance, bool inAir, bool exactPhase, inout PathSampler sampler)
{
	VolumeMedia media = (VolumeMedia)0;

	if (inAir)
	{
		media.air = SampleSkyMedia(atmosphere, GetAirAltitude(ray.air, distance));
		media.scattering = media.air.rayleighScattering + media.air.mieScattering;
		media.extinction = media.air.extinction;
	}

	// Overlapping boxes can scatter light differently. Only one of them is used, picked by how much it scatters. This has to be
	// independent of the color channel. The rest is made up for by scaling the scattering.
	float totalWeight = 0.f;
	float pickedWeight = 0.f;
	for (uint i = 0; i < mediaVolumeCount; ++i)
	{
		const MediaVolume volume = LoadMediaVolume(i);
		const float2 range = IntersectMediaVolume(volume, ray);
		if (distance < range.x || distance >= range.y)
			continue;

		float density = 1.f;
		if (volume.noiseStrength > 0.f)
			density -= volume.noiseStrength * SampleMediaVolumeNoise(volume, ray, distance);

		media.extinction += volume.extinction * density;
		media.emissive += volume.emissive * density;

		const float3 scattering = volume.scattering * density;
		const float weight = LinearToLuminance(scattering);
		if (weight <= 0.f)
			continue;

		totalWeight += weight;
		if (RandomFloat(sampler) * totalWeight < weight)
		{
			media.localScattering = scattering;
			media.localAnisotropy = volume.anisotropy;
			pickedWeight = weight;
		}
	}

	if (pickedWeight > 0.f)
	{
		media.localScattering *= totalWeight / pickedWeight;
		media.scattering += media.localScattering;
	}

	if (!hasClouds)
		return media;

	const float altitude = GetAirAltitude(ray.air, distance);
	const float3 position = ray.origin * 0.001f + ray.direction * distance;
	if (altitude > cloudLayerBottom && altitude < cloudLayerTop)
	{
		const float2 cloud = SampleCloudCoefficients(position);
		const float skipped = cloud.x * GetSkippedCloudScattering(exactPhase);
		media.cloudNarrowScattering = exactPhase ? cloud.x * (1.f - cloudLobes.weightDraine) : 0.f;
		media.cloudWideScattering = cloud.x - skipped - media.cloudNarrowScattering;
		media.scattering += cloud.x - skipped;
		media.extinction += cloud.y - skipped;
	}

	else if (altitude > cirrusBottom && altitude < cirrusTop)
	{
		media.cirrusScattering = SampleCirrusScattering(position);
		media.scattering += media.cirrusScattering;
		media.extinction += media.cirrusScattering;
	}

	return media;
}

// Scattering coefficient multiplied by the phase function.
VolumeLight EvaluateVolumePhase(VolumeMedia media, float cosine)
{
	VolumeLight phase;
	phase.narrow = 0.f;
	phase.wide = EvaluateAirPhase(media.air, cosine) + media.localScattering * HenyeyGreensteinPhase(cosine, media.localAnisotropy);

	if (media.cloudNarrowScattering > 0.f)
		phase.narrow = media.cloudNarrowScattering * HenyeyGreensteinPhase(cosine, cloudLobes.anisotropyHG);
	if (media.cloudWideScattering > 0.f)
		phase.wide += media.cloudWideScattering * DrainePhase(cosine, cloudLobes.anisotropyDraine, cloudLobes.alpha);
	if (media.cirrusScattering > 0.f)
		phase.wide += media.cirrusScattering * HenyeyGreensteinPhase(cosine, cirrusAnisotropy);

	return phase;
}

// Follows the ray until it's scattered. Returns false if it reaches the end instead. The scattering coefficient isn't applied to the
// throughput yet if it does, see SampleVolumeDirection. Also returns the light emitted by media on the way.
bool TraceVolume(AtmosphereData atmosphere, VolumeRay ray, bool exactPhase, inout PathColor color, inout PathSampler sampler, out float distance, out VolumeMedia media, out float3 emitted)
{
	distance = ray.end;
	media = (VolumeMedia)0;
	emitted = 0.f;

	float opticalDepth = -log(1.f - RandomFloat(sampler));
	uint iterations = 0;

	VolumeIterator iterator = BeginVolumeSegments();
	VolumeSegment segment;
	while (NextVolumeSegment(atmosphere, ray, exactPhase, iterator, segment))
	{
		float current = segment.start;

		while (true)
		{
			const float remaining = segment.majorant * (segment.end - current);
			if (opticalDepth >= remaining)
			{
				opticalDepth -= remaining;
				break;
			}

			if (++iterations > 8192)
			{
				pathInvalid = true;
				return false;
			}

			current += opticalDepth / segment.majorant;
			opticalDepth = -log(1.f - RandomFloat(sampler));

			media = SampleVolumeMedia(atmosphere, ray, current, segment.inAir, exactPhase, sampler);
			emitted += GetPathWeight(color) * media.emissive / segment.majorant;

			// The bounds of the clouds are derived by hand from how the density is calculated. Make it obvious if they no longer match.
			if (media.cloudWideScattering > 0.f && any(media.extinction > segment.majorant * 1.01f))
				pathInvalid = true;

			// Rounding can cause the random number to miss even if the media is as dense as the majorant.
			const float heroExtinction = media.extinction[color.channel];
			const float3 empty = max(segment.majorant - media.extinction, 0.f);
			if (RandomFloat(sampler) * segment.majorant < heroExtinction || empty[color.channel] <= 0.f)
			{
				color.throughput /= heroExtinction;
				color.ratio *= media.extinction / heroExtinction;
				distance = current;
				return true;
			}

			// Nothing was hit, but this is more likely to happen in some channels than others.
			color.throughput *= empty / empty[color.channel];
			color.ratio *= empty / empty[color.channel];
		}
	}

	return false;
}

// Ratio tracking, which is only correct on average. Follows both ways to handle narrow scattering at the same time.
VolumeLight GetCloudTransmittance(VolumeRay ray, float end, bool exactPhase, inout PathSampler sampler)
{
	if (!hasClouds)
	{
		VolumeLight clear;
		clear.narrow = 1.f;
		clear.wide = 1.f;
		return clear;
	}

	float2 transmittance = 1.f;  // Exact, and without the narrow scattering.
	uint iterations = 0;

	const float4 clouds = min(ray.clouds, end);
	for (uint i = 0; i < 2; ++i)
	{
		const float2 range = i == 0 ? clouds.xy : clouds.zw;
		float start = range.x;
		float opticalDepth = -log(1.f - RandomFloat(sampler));

		while (start < range.y)
		{
			CloudCell cell = GetCloudCell(ray.air, ray.origin, ray.direction, start, exactPhase);
			cell.end = min(cell.end, range.y);

			while (true)
			{
				const float remaining = cell.majorant * (cell.end - start);
				if (opticalDepth >= remaining)
				{
					opticalDepth -= remaining;
					break;
				}

				if (++iterations > 8192)
				{
					pathInvalid = true;
					return (VolumeLight)0;
				}

				start += opticalDepth / cell.majorant;
				opticalDepth = -log(1.f - RandomFloat(sampler));

				const float2 cloud = SampleCloudCoefficients(ray.origin * 0.001f + ray.direction * start);
				const float skipped = cloud.x * GetSkippedCloudScattering(false);
				transmittance *= saturate(1.f - float2(exactPhase ? cloud.y : 0.f, cloud.y - skipped) / cell.majorant);

				// Stop early if there isn't much light left. Shadow rays are most of the cost of thick clouds, so this has a high
				// threshold. The noise barely increases. The second one is always larger.
				static const float threshold = 0.4f;
				if (transmittance.y < threshold)
				{
					if (RandomFloat(sampler) * threshold >= transmittance.y)
						return (VolumeLight)0;
					transmittance *= threshold / transmittance.y;
				}
			}

			start = cell.end;
		}
	}

	// Cirrus clouds are so thin that sampling them a few times is enough.
	const float4 cirrus = min(ray.cirrus, end);
	for (uint j = 0; j < 2; ++j)
	{
		const float2 range = j == 0 ? cirrus.xy : cirrus.zw;
		float distance = range.x;
		while (range.x < range.y)
		{
			distance += -log(1.f - RandomFloat(sampler)) / cirrusMajorant;
			if (distance >= range.y)
				break;

			transmittance *= saturate(1.f - SampleCirrusScattering(ray.origin * 0.001f + ray.direction * distance) / cirrusMajorant);
		}
	}

	VolumeLight result;
	result.narrow = transmittance.x;
	result.wide = transmittance.y;
#ifdef CLOUD_EXACT_PHASE
	result.wide = transmittance.x;
#endif
	return result;
}

// How much light isn't scattered along the ray. The result depends on how the light is scattered at the end of it. The narrow one is
// only needed if the path hasn't been scattered by a wide angle yet.
VolumeLight GetVolumeTransmittance(AtmosphereData atmosphere, VolumeRay ray, float end, bool exactPhase, inout PathSampler sampler)
{
	float3 transmittance = 1.f;

	const float airEnd = min(ray.airEnd, end);
	if (ray.airStart < airEnd)
		transmittance = GetAirTransmittance(atmosphere, ray.air, ray.airStart, airEnd);

	for (uint i = 0; i < mediaVolumeCount; ++i)
	{
		const MediaVolume volume = LoadMediaVolume(i);
		float2 range = IntersectMediaVolume(volume, ray);
		range = float2(max(range.x, 0.f), min(range.y, end));
		if (range.y <= range.x)
			continue;

		// The part of the density that's always there is exact.
		transmittance *= exp(-volume.extinction * (1.f - volume.noiseStrength) * (range.y - range.x));

		// The noise adds up to noiseStrength on top of that. This uses residual ratio tracking, which is only correct on average.
		const float majorant = volume.extinction * volume.noiseStrength;
		if (majorant <= 0.f)
			continue;

		float distance = range.x;
		for (uint iteration = 0; ; ++iteration)
		{
			distance += -log(1.f - RandomFloat(sampler)) / majorant;
			if (distance >= range.y)
				break;

			transmittance *= SampleMediaVolumeNoise(volume, ray, distance);

			// Stop early if there's barely any light left.
			const float remaining = max(transmittance.x, max(transmittance.y, transmittance.z));
			if (remaining < 0.05f)
			{
				if (RandomFloat(sampler) * 0.05f >= remaining)
					return (VolumeLight)0;
				transmittance *= 0.05f / remaining;
			}

			if (iteration > 8192)
			{
				pathInvalid = true;
				return (VolumeLight)0;
			}
		}
	}

	const VolumeLight clouds = GetCloudTransmittance(ray, end, exactPhase, sampler);

	VolumeLight result;
	result.narrow = transmittance * clouds.narrow;
	result.wide = transmittance * clouds.wide;
	return result;
}

// Continues the path in a new direction, after it was scattered.
float3 SampleVolumeDirection(VolumeMedia media, float3 direction, inout bool exactPhase, inout PathColor color, inout PathSampler sampler)
{
	const uint channel = color.channel;

	float cosine;
	float random = RandomFloat(sampler) * media.scattering[channel];
	const bool narrow = random < media.cloudNarrowScattering;
	random -= media.cloudNarrowScattering;

	if (narrow)
		cosine = SampleHenyeyGreensteinCosine(cloudLobes.anisotropyHG, RandomFloat(sampler));
	else if (random < media.cloudWideScattering)
		cosine = SampleDraineCosine(cloudLobes.anisotropyDraine, cloudLobes.alpha, sampler);
	else if ((random -= media.cloudWideScattering) < media.cirrusScattering)
		cosine = SampleHenyeyGreensteinCosine(cirrusAnisotropy, RandomFloat(sampler));
	else if ((random -= media.cirrusScattering) < media.air.rayleighScattering[channel])
		cosine = SampleRayleighCosine(RandomFloat(sampler));
	else if (random < media.air.rayleighScattering[channel] + media.air.mieScattering[channel])
		cosine = SampleMieCosine(mieAnisotropy, sampler);
	else
		cosine = SampleHenyeyGreensteinCosine(media.localAnisotropy, RandomFloat(sampler));

#ifndef CLOUD_EXACT_PHASE
	exactPhase = exactPhase && narrow;
#endif

	// The mix of phase functions is different for each channel, so the probability of picking this direction is as well. Narrow and
	// wide scattering are separate, since the path continues differently.
	const VolumeLight phases = EvaluateVolumePhase(media, cosine);
	const float3 phase = narrow ? phases.narrow : phases.wide;
	const float3 probability = phase / max(media.scattering, 1e-20f);
	color.throughput *= phase / probability[channel];
	color.ratio *= probability / probability[channel];

	const float sinTheta = sqrt(saturate(1.f - cosine * cosine));
	const float phi = 2.f * pi * RandomFloat(sampler);
	const float3 local = float3(sinTheta * cos(phi), sinTheta * sin(phi), cosine);
	return normalize(mul(local, ComputeOrthonormalBasis(direction)));
}

// Follows the majorants until reaching a distance or an optical depth, whichever comes first. Returns the optical depth.
float FollowMajorants(AtmosphereData atmosphere, VolumeRay ray, bool exactPhase, float maximumDistance, float maximumOpticalDepth, out float distance, out VolumeSegment segment)
{
	distance = 0.f;
	float opticalDepth = 0.f;

	VolumeIterator iterator = BeginVolumeSegments();
	while (NextVolumeSegment(atmosphere, ray, exactPhase, iterator, segment))
	{
		const float remaining = maximumOpticalDepth - opticalDepth;
		const float end = min(segment.end, maximumDistance);
		if (segment.majorant * (end - segment.start) > remaining)  // Never true for empty segments, even if nothing remains.
		{
			distance = segment.start + remaining / segment.majorant;
			return maximumOpticalDepth;
		}

		opticalDepth += segment.majorant * (end - segment.start);
		distance = end;
		if (maximumDistance <= segment.end)
			break;
	}

	return opticalDepth;
}

// Estimates how much light from a point light is scattered once along the ray, without shadows. See SampleVolumePointLights. This is
// close to the highest value that's likely to be found by a sample, not the average.
float3 EstimateVolumePointLight(AtmosphereData atmosphere, VolumeRay ray, bool exactPhase, PathTracerLight light, float2 range, float projection, float height, float angle)
{
	// Cosine of the smallest and largest angle that light can be scattered by along the ray.
	const float2 offsets = projection - range;
	const float2 cosines = offsets / sqrt(height * height + offsets * offsets);

	const bool inClouds = ray.clouds.x < ray.clouds.y || ray.clouds.z < ray.clouds.w || ray.cirrus.x < ray.cirrus.y || ray.cirrus.z < ray.cirrus.w;
	float density = inClouds ? GetCloudScale() : 0.f;  // Highest scattering coefficient, except for clear air.

	// Enough for every phase function that isn't in the forward direction.
	float phase = max(0.25f, MiePhase(cosines.x, mieAnisotropy));
	if (inClouds)
	{
		phase = max(phase, HenyeyGreensteinPhase(cosines.x, cirrusAnisotropy));
		phase = max(phase, DrainePhase(cosines.x, cloudLobes.anisotropyDraine, cloudLobes.alpha));
		if (exactPhase)
			phase = max(phase, HenyeyGreensteinPhase(cosines.x, cloudLobes.anisotropyHG));
	}

	for (uint i = 0; i < mediaVolumeCount; ++i)
	{
		const MediaVolume volume = LoadMediaVolume(i);
		const float2 volumeRange = IntersectMediaVolume(volume, ray);
		if (max(volumeRange.x, 0.f) >= min(volumeRange.y, ray.end))
			continue;

		density += max(volume.scattering.x, max(volume.scattering.y, volume.scattering.z));
		phase = max(phase, HenyeyGreensteinPhase(volume.anisotropy >= 0.f ? cosines.x : cosines.y, volume.anisotropy));
	}

	// All of the light could be scattered at the point closest to the light, but not more than that.
	const float closest = clamp(projection, range.x, range.y) - projection;
	float falloff = 1.f / (height * height + closest * closest);
	if (density > 0.f)
	{
		// Single samples can be a lot brighter than that, if they happen to be inside of a cloud. The geometric mean of both is
		// roughly the root mean square of all samples, which is the best choice for skipping some of them.
		falloff = max(falloff, sqrt(falloff * density * angle / height));
	}
	else
	{
		// Clear air is so thin that it only scatters a small part of it.
		falloff = min(falloff, GetAirMajorant(atmosphere, 0.f, 0.f) * angle / height);
	}

	return light.irradiance * falloff * phase * 1e-6f;  // The irradiance is at 1 meter.
}

// Light from point lights that's scattered once along the ray, towards its origin.
//
// This has its own sample, separate from where the path is scattered. Otherwise paths that happen to scatter close to a light would
// be extremely bright. Combines two ways to pick a distance with MIS: equiangular sampling, which cancels out the falloff of the
// light, and following the density of the media. See: Importance sampling techniques for path tracing in participating media
// (Kulla and Fajardo 2012).
//
// Includes the weight of the path.
float3 SampleVolumePointLights(AtmosphereData atmosphere, VolumeRay ray, bool exactPhase, float3 pathWeight, inout PathSampler sampler)
{
	const float2 random = SampleDecision(sampler);

	// Skip the parts at the start and end that don't scatter anything.
	float2 range = ray.airStart < ray.airEnd ? float2(ray.airStart, ray.airEnd) : float2(ray.end, 0.f);
	for (uint i = 0; i < mediaVolumeCount; ++i)
	{
		float2 volumeRange = IntersectMediaVolume(LoadMediaVolume(i), ray);
		volumeRange = float2(max(volumeRange.x, 0.f), min(volumeRange.y, ray.end));
		if (volumeRange.x < volumeRange.y)
			range = float2(min(range.x, volumeRange.x), max(range.y, volumeRange.y));
	}
	const float4 layers[] = { ray.clouds, ray.cirrus };
	for (uint k = 0; k < 2; ++k)
	{
		if (layers[k].x < layers[k].y)
			range = float2(min(range.x, layers[k].x), max(range.y, layers[k].y));
		if (layers[k].z < layers[k].w)
			range = float2(min(range.x, layers[k].z), max(range.y, layers[k].w));
	}
	if (range.x >= range.y)
		return 0.f;

	// Pick a light by how much of it reaches the ray, the same way as for surfaces. This is the integral of the falloff.
	const uint candidates = min(pointLightCount, 64);
	float totalWeight = 0.f;
	float pickedWeight = 0.f;
	PathTracerLight light = (PathTracerLight)0;
	float projection = 0.f;  // Distance along the ray to the point closest to the light.
	float height = 0.f;  // Distance between that point and the light.
	float angle = 0.f;  // Covered by the range, as seen from the light.

	for (uint j = 0; j < candidates; ++j)
	{
		const uint first = j * pointLightCount / candidates;
		const uint groupSize = (j + 1) * pointLightCount / candidates - first;
		const PathTracerLight candidate = LoadPointLight(first + (groupSize > 1 ? uint(RandomFloat(sampler) * groupSize) : 0));

		const float3 offset = (candidate.position - ray.origin) * 0.001f;
		const float candidateProjection = dot(offset, ray.direction);
		const float candidateHeight = max(length(offset - ray.direction * candidateProjection), 1e-7f);
		const float candidateAngle = atan2(candidateHeight * (range.y - range.x),
			candidateHeight * candidateHeight + (range.x - candidateProjection) * (range.y - candidateProjection));

		const float target = LinearToLuminance(candidate.irradiance) * candidateAngle / candidateHeight;
		if (target <= 0.f)
			continue;

		const float weight = target * groupSize;
		totalWeight += weight;
		if (RandomFloat(sampler) * totalWeight < weight)
		{
			pickedWeight = target;
			light = candidate;
			projection = candidateProjection;
			height = candidateHeight;
			angle = candidateAngle;
		}
	}

	if (pickedWeight <= 0.f)
		return 0.f;

	// Everything after this has to step through the clouds, which isn't worth it for most lights.
	const float3 weight = pathWeight * totalWeight / pickedWeight;
	const float probability = GetLightSamplingProbability(weight * EstimateVolumePointLight(atmosphere, ray, exactPhase, light, range, projection, height, angle));
	if (RandomFloat(sampler) >= probability)
		return 0.f;

	// Following the density only makes sense if there's enough of it.
	float distance;
	VolumeSegment segment;
	const float collisionProbability = 1.f - exp(-FollowMajorants(atmosphere, ray, exactPhase, ray.end, 1e30f, distance, segment));
	const float densityProbability = 0.5f * collisionProbability;

	float opticalDepth;
	if (random.x < densityProbability)
	{
		opticalDepth = FollowMajorants(atmosphere, ray, exactPhase, ray.end, -log(1.f - random.y * collisionProbability), distance, segment);
	}

	else
	{
		const float startAngle = atan((range.x - projection) / height);
		const float target = clamp(projection + height * tan(startAngle + random.y * angle), range.x, range.y);
		opticalDepth = FollowMajorants(atmosphere, ray, exactPhase, target, 1e30f, distance, segment);
	}

	const float densityPdf = 0.5f * segment.majorant * exp(-opticalDepth);
	const float relative = distance - projection;
	const float equiangularPdf = (1.f - densityProbability) * height / (angle * (height * height + relative * relative));

	const VolumeMedia media = SampleVolumeMedia(atmosphere, ray, distance, segment.inAir, exactPhase, sampler);
	if (all(media.scattering <= 0.f))
		return 0.f;

	const float3 position = ray.origin + ray.direction * (distance * 1000.f);
	const float3 offset = light.position - position;
	const float squaredDistance = dot(offset, offset);
	if (squaredDistance <= 0.f)
		return 0.f;

	const float lightDistance = sqrt(squaredDistance);
	const float3 lightDirection = offset / lightDistance;
	const float visibleDistance = max(lightDistance - light.sourceRadius, 0.f);
	if (!TraceShadow(position, lightDirection, visibleDistance))
		return 0.f;

	// Ignores the planet, the same as for surfaces.
	const VolumeRay lightRay = CreateVolumeRay(atmosphere, position, lightDirection, visibleDistance * 0.001f);
	const VolumeLight transmittance = GetVolumeTransmittance(atmosphere, ray, distance, exactPhase, sampler);
	const VolumeLight lightTransmittance = GetVolumeTransmittance(atmosphere, lightRay, lightRay.end, exactPhase, sampler);
	const VolumeLight phase = EvaluateVolumePhase(media, dot(ray.direction, lightDirection));

	return (exactPhase ? transmittance.narrow : transmittance.wide) * (phase.narrow * lightTransmittance.narrow + phase.wide * lightTransmittance.wide)
		* light.irradiance / squaredDistance
		* weight / (probability * (densityPdf + equiangularPdf));
}

#endif  // __PATHTRACING_VOLUME_HLSLI__
