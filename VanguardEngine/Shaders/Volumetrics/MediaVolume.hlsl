// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Atmosphere/SkyAmbient.hlsli"
#include "Atmosphere/Visibility.hlsli"
#include "Volumetrics/MediaVolume.hlsli"
#include "Volumetrics/PhaseFunctions.hlsli"
#include "Clusters/Clusters.hlsli"
#include "Light.hlsli"
#include "RayTracing/Visibility.hlsli"

struct BindData
{
	float3 sunDirection;
	uint volumeCount;
	float3 sunColor;  // 0 without a sun.
	float globalWeatherCoverage;
	uint cameraBuffer;
	uint cameraIndex;
	uint volumeBuffer;
	uint noiseTexture;
	uint hiZTexture;  // 0 if there's none for this frame.
	uint atmosphereIrradianceBuffer;
	uint cloudShadowMap;
	uint cloudShadowCascadeBuffer;
	uint shadowRangeTexture;  // 0 if media doesn't cast shadows from the sun.
	uint shadowCurveTexture;
	uint shadowCascadeBuffer;
	uint sunVisibility;  // 0 if geometry doesn't cast shadows.
	uint localVisibility;  // 0 if geometry doesn't cast shadows.
	uint lightBuffer;
	uint lightListBuffer;
	uint lightInfoBuffer;
	ClusterGrid clusterGrid;
	uint2 resolution;
	uint localShadows;  // Whether media dims the point lights.
	// Visibility only.
	float historyWeight;
	uint visibilityHistory;  // 0 if there's no history.
	uint accelerationStructure;
	uint geometryDepthTexture;
	uint blueNoiseTexture;
	uint frame;
	// Outputs.
	uint lightingVolume;
	uint integratedVolume;
};

ConstantBuffer<BindData> bindData : register(b0);

Camera LoadCamera()
{
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	return cameraBuffer[bindData.cameraIndex];
}

// Culling
// Each group finds the volumes that overlap any of its froxels, so that the froxels only have to consider those.

static const uint threadCount = 64;

groupshared uint groupVolumes[4];

// Tests a frustum shaped region against a volume, along the axes of the volume. The rays are the edges of the frustum.
bool OverlapsMedia(MediaVolume volume, float3 origin, float3 rays[4], float near, float far)
{
	const float3 localOrigin = PositionToMediaSpace(volume, origin);
	float3 low = 1e30f;
	float3 high = -1e30f;
	for (uint i = 0; i < 4; ++i)
	{
		const float3 localRay = DirectionToMediaSpace(volume, rays[i]);
		const float3 a = localOrigin + localRay * near;
		const float3 b = localOrigin + localRay * far;
		low = min(low, min(a, b));
		high = max(high, max(a, b));
	}

	return all(low <= volume.halfSize) && all(high >= -volume.halfSize);
}

// Must be called by all threads in a group of 4x4x4 froxels. The margin has to be at least 1, since media is averaged over the size of a froxel.
uint4 CullMediaVolumes(Camera camera, uint3 groupId, uint groupIndex, float3 volumeSize, float near, float far, float margin)
{
	if (groupIndex < 4)
		groupVolumes[groupIndex] = 0;

	GroupMemoryBarrierWithGroupSync();

	// Enlarged by the margin on each side, in froxels.
	const float2 low = GetFroxelUv(groupId.xy * 4.f - margin, volumeSize.xy);
	const float2 high = GetFroxelUv(groupId.xy * 4.f + 3.f + margin, volumeSize.xy);
	const float3 rays[4] = {
		ComputeRayDirection(camera, low),
		ComputeRayDirection(camera, float2(high.x, low.y)),
		ComputeRayDirection(camera, float2(low.x, high.y)),
		ComputeRayDirection(camera, high)
	};

	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];
	for (uint i = groupIndex; i < bindData.volumeCount; i += threadCount)
	{
		// The slices are curved, so they extend a bit past the plane between the corners.
		if (OverlapsMedia(volumes[i], camera.position.xyz, rays, near, far * 1.01f))
			InterlockedOr(groupVolumes[i / 32], 1u << (i % 32));
	}

	GroupMemoryBarrierWithGroupSync();

	return uint4(groupVolumes[0], groupVolumes[1], groupVolumes[2], groupVolumes[3]);
}

// Returns the distance to the farthest surface that's visible through a froxel, including the pixels that interpolate with it.
float GetFarthestSurface(Camera camera, float2 uv, float2 volumeSize)
{
	if (bindData.hiZTexture == 0)
		return 1e30f;

	Texture2D<float> hiZTexture = ResourceDescriptorHeap[bindData.hiZTexture];
	uint width, height, mipCount;
	hiZTexture.GetDimensions(0, width, height, mipCount);

	// The sampler returns the minimum of the closest texels, which covers at least half a texel in every direction. Use the first
	// mip where that's at least one froxel.
	const float2 froxelTexels = float2(width, height) / (volumeSize - 1.f);
	const float mip = ceil(log2(2.f * max(froxelTexels.x, froxelTexels.y)));
	if (mip >= mipCount)
		return 1e30f;

	const float depth = hiZTexture.SampleLevel(linearMipPointClampMinimum, uv, max(mip, 0.f));

	// The margin is for the pixels at the edges, where the distance is a bit longer for the same depth.
	return HitGeometry(depth) ? ComputeRayDistance(camera, uv, depth) * 1.01f : 1e30f;
}

// Point lights
// The lights come from the clusters, which are used for surfaces as well.

struct LightIterator
{
	StructuredBuffer<Light> lights;
	StructuredBuffer<uint> list;
	uint offset;
	uint count;

	Light Get(uint index)
	{
		return lights[list[offset + index]];
	}
};

LightIterator LoadLights(Camera camera, float2 uv, float distance)
{
	LightIterator output;
	output.lights = ResourceDescriptorHeap[bindData.lightBuffer];
	output.list = ResourceDescriptorHeap[bindData.lightListBuffer];

	StructuredBuffer<uint2> lightInfoBuffer = ResourceDescriptorHeap[bindData.lightInfoBuffer];
	const float viewSpaceDepth = -distance / length(ComputeViewSpaceRay(camera, uv));
	const uint3 clusterId = DrawToClusterId(bindData.clusterGrid, camera, uv * bindData.resolution, viewSpaceDepth);
	const uint2 lightInfo = lightInfoBuffer[ClusterId2Index(bindData.clusterGrid.dimensions, clusterId)];
	output.offset = lightInfo.x;
	output.count = lightInfo.y;

	return output;
}

// Visibility
// Accumulates whether geometry blocks the lights. This doesn't depend on the media, so moving media doesn't leave a trail. Each froxel
// stores the sum of the visibility and the number of samples. This way filtering ignores froxels without samples, such as those
// behind geometry.

// Whether anything reads the visibility of a froxel, which includes its neighbors.
bool IsNearMedia(Camera camera, uint4 mask, float2 uv, float2 volumeSize, float start, float end)
{
	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];

	const float3 direction = ComputeRayDirection(camera, uv);
	const float center = 0.5f * (start + end);
	const float2 size = 2.f * abs(float2(camera.inverseProjection._m00, camera.inverseProjection._m11)) / (volumeSize - 1.f) * center;
	const float3 right = camera.inverseView[0].xyz * size.x;
	const float3 up = camera.inverseView[1].xyz * size.y;

	uint index;
	while (NextMediaVolume(mask, index))
	{
		const MediaVolume volume = volumes[index];
		const float3 footprint = GetMediaFootprint(volume, right * 4.f, up * 4.f, direction * (2.f * (end - start)));
		if (all(abs(PositionToMediaSpace(volume, camera.position.xyz + direction * center)) <= volume.halfSize + 0.5f * footprint))
			return true;
	}

	return false;
}

// Returns a random point in the froxel, or in the center without a history. Returns false if it's behind a surface.
bool SampleFroxel(Camera camera, uint3 froxel, float2 volumeSize, float start, float end, uint sampleIndex, out float2 uv, out float distance)
{
	float3 noise = 0.5f;
	if (bindData.historyWeight > 0.f)
	{
		Texture2D<float> blueNoiseTexture = ResourceDescriptorHeap[bindData.blueNoiseTexture];
		noise = GetFroxelNoise(blueNoiseTexture, froxel, bindData.frame + sampleIndex * 257);
	}

	uv = GetFroxelSampleUv(froxel.xy, volumeSize, noise.xy);

	Texture2D<float> geometryDepthTexture = ResourceDescriptorHeap[bindData.geometryDepthTexture];
	end = min(end, LoadGeometryDistance(camera, geometryDepthTexture, uv));
	distance = lerp(start, end, noise.z);

	return end > start;
}

// Froxels that just became visible take more samples, otherwise they're noisy.
uint GetVisibilitySampleCount(float historySamples)
{
	return bindData.historyWeight > 0.f && historySamples < 2.f ? 4 : 1;
}

[RootSignature(RS)]
[numthreads(4, 4, 4)]
void SunVisibilityMain(uint3 dispatchId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
	RWTexture3D<float2> output = ResourceDescriptorHeap[bindData.sunVisibility];

	const Camera camera = LoadCamera();
	const uint4 mask = CullMediaVolumes(camera, groupId, groupIndex, mediaVolumeSize, GetMediaSliceStart(groupId.z * 4), GetMediaSliceEnd(groupId.z * 4 + 3), 2.f);
	const float2 uv = GetFroxelUv(dispatchId.xy, mediaVolumeSize.xy);
	const float start = GetMediaSliceStart(dispatchId.z);
	const float end = GetMediaSliceEnd(dispatchId.z);

	if (!any(mask) || start >= GetFarthestSurface(camera, uv, mediaVolumeSize.xy) || !IsNearMedia(camera, mask, uv, mediaVolumeSize.xy, start, end))
	{
		output[dispatchId] = 0.f;
		return;
	}

	float2 visibility = 0.f;
	float2 previousUv;
	float previousDistance;
	if (bindData.visibilityHistory != 0 && ReprojectFroxel(camera, uv, 0.5f * (start + end), mediaVolumeSize.xy, previousUv, previousDistance))
	{
		Texture3D<float2> history = ResourceDescriptorHeap[bindData.visibilityHistory];
		visibility = bindData.historyWeight * history.SampleLevel(bilinearClamp, GetFroxelCoord(previousUv, GetMediaVisibilitySlice(previousDistance), mediaVolumeSize), 0);
	}

	RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
	const uint sampleCount = GetVisibilitySampleCount(visibility.y);
	for (uint i = 0; i < sampleCount; ++i)
	{
		float2 sampleUv;
		float sampleDistance;
		if (SampleFroxel(camera, dispatchId, mediaVolumeSize.xy, start, end, i, sampleUv, sampleDistance))
		{
			// The bias prevents acne from samples landing just above the depth surface.
			const float3 position = camera.position.xyz + ComputeRayDirection(camera, sampleUv) * sampleDistance;
			visibility += float2(TraceVisibility(accelerationStructure, position, bindData.sunDirection, 0.05f, 100000.f) ? 1.f : 0.f, 1.f);
		}
	}

	output[dispatchId] = visibility;
}

// Light that reaches a position if there's no geometry in the way.
float3 ComputeUnblockedLight(Camera camera, Light light, float3 position, float lightDistance)
{
	float3 color = light.color * ComputeLightAttenuation(light, lightDistance);

	// Lights that are hidden by media don't matter. Without this, the geometry in front of them would darken all of the other lights.
	if (any(light.mediaMask) && any(color > 0.f))
	{
		StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];
		Texture3D<float> noiseTexture = ResourceDescriptorHeap[bindData.noiseTexture];
		color *= GetMediaTransmittance(volumes, noiseTexture, light.mediaMask, position, light.position, camera.position.xyz);
	}

	return color;
}

// Stores the fraction of the light that isn't blocked for red, green and blue, combined for all of the lights. With a single number
// for all of the colors, a blocked light would tint the light of the others.
[RootSignature(RS)]
[numthreads(4, 4, 4)]
void LocalVisibilityMain(uint3 dispatchId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
	RWTexture3D<float4> output = ResourceDescriptorHeap[bindData.localVisibility];

	const Camera camera = LoadCamera();
	const uint4 mask = CullMediaVolumes(camera, groupId, groupIndex, mediaLocalVolumeSize, GetMediaLocalSliceStart(groupId.z * 4), GetMediaLocalSliceEnd(groupId.z * 4 + 3), 2.f);
	const float2 uv = GetFroxelUv(dispatchId.xy, mediaLocalVolumeSize.xy);
	const float start = GetMediaLocalSliceStart(dispatchId.z);
	const float end = GetMediaLocalSliceEnd(dispatchId.z);

	if (!any(mask) || start >= GetFarthestSurface(camera, uv, mediaLocalVolumeSize.xy) || !IsNearMedia(camera, mask, uv, mediaLocalVolumeSize.xy, start, end))
	{
		output[dispatchId] = 0.f;
		return;
	}

	float4 visibility = 0.f;
	float2 previousUv;
	float previousDistance;
	if (bindData.visibilityHistory != 0 && ReprojectFroxel(camera, uv, 0.5f * (start + end), mediaLocalVolumeSize.xy, previousUv, previousDistance))
	{
		Texture3D<float4> history = ResourceDescriptorHeap[bindData.visibilityHistory];
		visibility = bindData.historyWeight * history.SampleLevel(bilinearClamp, GetFroxelCoord(previousUv, GetMediaLocalVisibilitySlice(previousDistance), mediaLocalVolumeSize), 0);
	}

	RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
	const uint sampleCount = GetVisibilitySampleCount(visibility.w);
	for (uint i = 0; i < sampleCount; ++i)
	{
		float2 sampleUv;
		float sampleDistance;
		if (!SampleFroxel(camera, dispatchId, mediaLocalVolumeSize.xy, start, end, i, sampleUv, sampleDistance))
			continue;

		const float3 position = camera.position.xyz + ComputeRayDirection(camera, sampleUv) * sampleDistance;
		LightIterator lights = LoadLights(camera, sampleUv, sampleDistance);

		float brightnessSum = 0.f;
		for (uint j = 0; j < lights.count; ++j)
		{
			const Light light = lights.Get(j);
			if (light.type == LightType::Point)
				brightnessSum += dot(ComputeUnblockedLight(camera, light, position, length(light.position - position)), 1.f);
		}

		if (brightnessSum <= 0.f)
			continue;

		float3 total = 0.f;
		float3 visible = 0.f;
		bool changed = false;
		for (uint k = 0; k < lights.count; ++k)
		{
			const Light light = lights.Get(k);
			if (light.type != LightType::Point)
				continue;

			// Don't trace rays for lights that hardly contribute.
			const float lightDistance = length(light.position - position);
			const float3 color = ComputeUnblockedLight(camera, light, position, lightDistance);
			if (dot(color, 1.f) < 0.01f * brightnessSum)
				continue;

			total += color;
			changed = changed || light.changed != 0;
			if (TraceVisibility(accelerationStructure, position, (light.position - position) / max(lightDistance, 1e-4f), 0.f, lightDistance))
				visible += color;
		}

		// React faster if a light moves or turns on, since the history doesn't know whether it's blocked.
		if (changed && i == 0)
			visibility *= 0.5f;

		// Colors that aren't in any of the lights use the average, for neighbors that interpolate with this froxel.
		const float average = dot(visible, 1.f) / dot(total, 1.f);
		visibility += float4(select(total > 1e-4f * dot(total, 1.f), visible / max(total, 1e-20f), average), 1.f);
	}

	output[dispatchId] = visibility;
}

// Lighting
// Computes the light that leaves each slice towards the camera, and the optical depth of the slice. There's no history and nothing
// is random, so moving media doesn't leave a trail.

struct Froxel
{
	float3 direction;  // From the camera.
	float start;  // Distance from the camera.
	float end;
	float visibleEnd;  // Before the end if there's a surface in between.
	float3 position;  // Center of the visible part, in world space.
	// The size of the froxel in world space.
	float3 right;
	float3 up;
};

// Everything per meter.
struct MediaSample
{
	float extinction;
	float3 scattering;
	float3 emissive;
	float anisotropy;
	float distance;  // Average distance from the camera, weighted by how visible the media is.
};

MediaSample SampleMedia(Froxel froxel, float3 cameraPosition, uint4 mask)
{
	static const uint sampleCount = 4;  // Slices are a lot deeper than they are wide.

	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];
	Texture3D<float> noiseTexture = ResourceDescriptorHeap[bindData.noiseTexture];

	const float sampleLength = (froxel.visibleEnd - froxel.start) / sampleCount;

	MediaSample output;
	output.extinction = 0.f;
	output.scattering = 0.f;
	output.emissive = 0.f;
	output.anisotropy = 0.f;

	float anisotropyWeight = 0.f;
	float4 extinctionSamples = 0.f;
	float4 distanceSamples = 0.f;  // Weighted by extinction.

	uint index;
	while (NextMediaVolume(mask, index))
	{
		const MediaVolume volume = volumes[index];
		const float3 footprint = GetMediaFootprint(volume, froxel.right, froxel.up, froxel.direction * sampleLength);
		const float3 localOrigin = PositionToMediaSpace(volume, cameraPosition);
		const float3 localDirection = DirectionToMediaSpace(volume, froxel.direction);
		const float2 intersection = IntersectMedia(volume, cameraPosition, froxel.direction, 0.f);

		float density = 0.f;
		for (uint i = 0; i < sampleCount; ++i)
		{
			const float distance = froxel.start + (i + 0.5f) * sampleLength;
			const float densitySample = SampleMediaDensity(volume, noiseTexture, localOrigin + localDirection * distance, footprint);
			density += densitySample;
			extinctionSamples[i] += volume.extinction * densitySample;

			// Center of the part that's inside of the volume.
			const float insideStart = max(distance - 0.5f * sampleLength, intersection.x);
			const float insideEnd = min(distance + 0.5f * sampleLength, intersection.y);
			distanceSamples[i] += volume.extinction * densitySample * (insideEnd > insideStart ? 0.5f * (insideStart + insideEnd) : distance);
		}
		density /= sampleCount;

		const float3 scattering = volume.scattering * density;
		const float weight = scattering.x + scattering.y + scattering.z;

		output.extinction += volume.extinction * density;
		output.scattering += scattering;
		output.emissive += volume.emissive * density;
		output.anisotropy += volume.anisotropy * weight;
		anisotropyWeight += weight;
	}

	output.anisotropy /= max(anisotropyWeight, 1e-12f);

	// The slice can start or end outside of a volume. The light is different there, so it can't be sampled in the center of the slice.
	const float4 previousExtinction = float4(0.f, extinctionSamples.x, extinctionSamples.x + extinctionSamples.y, dot(extinctionSamples.xyz, 1.f));
	const float4 visibility = exp(-previousExtinction * sampleLength);
	const float visibilitySum = dot(visibility, extinctionSamples);
	output.distance = visibilitySum > 0.f ? dot(visibility, distanceSamples) / visibilitySum : 0.5f * (froxel.start + froxel.visibleEnd);

	const float fade = GetMediaFade(0.5f * (froxel.start + froxel.visibleEnd));
	output.extinction *= fade;
	output.scattering *= fade;
	output.emissive *= fade;

	return output;
}

// Fraction of the froxel that the sun reaches, only considering geometry.
float LoadSunVisibility(uint3 froxelId)
{
	if (bindData.sunVisibility == 0)
		return 1.f;

	Texture3D<float2> visibilityVolume = ResourceDescriptorHeap[bindData.sunVisibility];

	// Blur the 3x3 neighbors within the slice, since there are too few samples to be free of noise. Linear filtering does most of the work.
	float2 visibility = 0.f;
	for (uint i = 0; i < 4; ++i)
	{
		const float2 offset = float2(i & 1, i >> 1) - 0.5f;
		visibility += visibilityVolume.SampleLevel(bilinearClamp, (froxelId + float3(offset, 0.f) + 0.5f) / mediaVolumeSize, 0);
	}

	// There are no samples if all of them landed behind a surface. Use what's in front of it.
	for (uint slice = froxelId.z; visibility.y < 0.001f && slice > 0 && froxelId.z - slice < 4; --slice)
		visibility = visibilityVolume[uint3(froxelId.xy, slice - 1)];

	return visibility.y < 0.001f ? 1.f : visibility.x / visibility.y;
}

// Fraction of the light from the point lights that reaches the froxel, only considering geometry.
float3 LoadLocalVisibility(float2 uv, float distance)
{
	if (bindData.localVisibility == 0)
		return 1.f;

	Texture3D<float4> visibilityVolume = ResourceDescriptorHeap[bindData.localVisibility];
	const float slice = GetMediaLocalVisibilitySlice(distance);
	float4 visibility = visibilityVolume.SampleLevel(bilinearClamp, GetFroxelCoord(uv, slice, mediaLocalVolumeSize), 0);
	if (visibility.w < 0.001f)
		visibility = visibilityVolume.SampleLevel(bilinearClamp, GetFroxelCoord(uv, max(slice - 1.f, 0.f), mediaLocalVolumeSize), 0);

	return visibility.w < 0.001f ? 1.f : visibility.xyz / visibility.w;
}

// Light from the point lights that is scattered towards the camera, on average within the slice.
float3 ComputePointLights(Camera camera, float2 uv, Froxel froxel, MediaSample media)
{
	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];
	Texture3D<float> noiseTexture = ResourceDescriptorHeap[bindData.noiseTexture];

	const float3 position = camera.position.xyz + froxel.direction * media.distance;
	const float minimumHeight = 0.5f * max(length(froxel.right), length(froxel.up));

	float3 output = 0.f;
	LightIterator lights = LoadLights(camera, uv, media.distance);
	for (uint i = 0; i < lights.count; ++i)
	{
		// The sun is handled separately.
		const Light light = lights.Get(i);
		if (light.type != LightType::Point)
			continue;

		const float3 lightOffset = light.position - position;
		const float lightDistance = length(lightOffset);
		const float window = ComputeLightWindow(light, lightDistance);
		if (window <= 0.f)
			continue;

		// Average of 1 / distance^2 along the slice. Using the distance of the center instead makes the glow around lights pulse when the
		// camera moves. The height is the distance between the light and the ray, start and end are relative to the closest point on the ray.
		const float closest = dot(light.position - camera.position.xyz, froxel.direction);
		const float height = max(length(light.position - camera.position.xyz - froxel.direction * closest), minimumHeight);
		const float start = froxel.start - closest;
		const float end = froxel.visibleEnd - closest;
		const float attenuation = atan2(height * (end - start), height * height + start * end) / (height * (end - start));

		const float phase = HenyeyGreensteinPhase(dot(froxel.direction, lightOffset / max(lightDistance, 1e-4f)), media.anisotropy);
		float transmittance = 1.f;
		if (bindData.localShadows != 0)
			transmittance = GetMediaTransmittance(volumes, noiseTexture, light.mediaMask, position, light.position, camera.position.xyz);

		output += light.color * (window * attenuation * phase * transmittance);
	}

	return any(output > 0.f) ? output * LoadLocalVisibility(uv, media.distance) : 0.f;
}

[RootSignature(RS)]
[numthreads(4, 4, 4)]
void LightingMain(uint3 dispatchId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
	RWTexture3D<float4> output = ResourceDescriptorHeap[bindData.lightingVolume];

	const Camera camera = LoadCamera();
	const uint4 mask = CullMediaVolumes(camera, groupId, groupIndex, mediaVolumeSize, GetMediaSliceStart(groupId.z * 4), GetMediaSliceEnd(groupId.z * 4 + 3), 1.f);
	if (!any(mask))
	{
		output[dispatchId] = 0.f;
		return;
	}

	const float2 uv = GetFroxelUv(dispatchId.xy, mediaVolumeSize.xy);
	const float farthestSurface = GetFarthestSurface(camera, uv, mediaVolumeSize.xy);

	Froxel froxel;
	froxel.start = GetMediaSliceStart(dispatchId.z);
	froxel.end = GetMediaSliceEnd(dispatchId.z);

	// Nothing reads the slices that are entirely behind the surface.
	if (froxel.start >= farthestSurface)
	{
		output[dispatchId] = 0.f;
		return;
	}

	// Only the media in front of the surface matters, but the slice is interpolated over its entire length. Averaging over the entire
	// slice would make a thin layer of fog in front of a surface too faint.
	froxel.visibleEnd = min(froxel.end, farthestSurface);
	froxel.direction = ComputeRayDirection(camera, uv);

	const float sliceLength = froxel.end - froxel.start;
	const float center = 0.5f * (froxel.start + froxel.visibleEnd);
	const float2 size = 2.f * abs(float2(camera.inverseProjection._m00, camera.inverseProjection._m11)) / (mediaVolumeSize.xy - 1.f)
		* center / length(ComputeViewSpaceRay(camera, uv));
	froxel.position = camera.position.xyz + froxel.direction * center;
	froxel.right = camera.inverseView[0].xyz * size.x;
	froxel.up = camera.inverseView[1].xyz * size.y;

	const MediaSample media = SampleMedia(froxel, camera.position.xyz, mask);
	if (media.extinction <= 0.f && !any(media.emissive > 0.f))
	{
		output[dispatchId] = 0.f;
		return;
	}

	const float opticalDepth = media.extinction * sliceLength;
	const float averageTransmittance = GetAverageTransmittance(opticalDepth);

	float3 light = ComputePointLights(camera, uv, froxel, media) * averageTransmittance;

	if (any(bindData.sunColor > 0.f))
	{
		StructuredBuffer<float3> atmosphereIrradiance = ResourceDescriptorHeap[bindData.atmosphereIrradianceBuffer];

		// The same as the lighting on surfaces, see Forward.hlsl.
		const float phase = HenyeyGreensteinPhase(dot(froxel.direction, bindData.sunDirection), media.anisotropy);
		const float cloudVisibility = CalculateSunVisibility(froxel.position / 1000.f, bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer);
		const float visibility = cloudVisibility * LoadSunVisibility(dispatchId);
		float sunTransmittance = averageTransmittance;

		if (bindData.shadowRangeTexture != 0 && visibility > 0.f)
		{
			MediaShadowMap shadowMap;
			shadowMap.ranges = ResourceDescriptorHeap[bindData.shadowRangeTexture];
			shadowMap.curves = ResourceDescriptorHeap[bindData.shadowCurveTexture];
			shadowMap.cascades = ResourceDescriptorHeap[bindData.shadowCascadeBuffer];

			// The shadow is different at both ends of the slice, assume that the media in between is uniform. Using a single shadow for
			// the slice causes stripes in dense media.
			const float startTransmittance = SampleMediaShadow(shadowMap, camera.position.xyz + froxel.direction * froxel.start);
			const float endTransmittance = SampleMediaShadow(shadowMap, camera.position.xyz + froxel.direction * froxel.visibleEnd);
			const float shadowDepth = log(max(startTransmittance, 1e-7f) / max(endTransmittance, 1e-7f)) * sliceLength / (froxel.visibleEnd - froxel.start);
			sunTransmittance = startTransmittance * GetAverageTransmittance(opticalDepth + shadowDepth);
		}

		light += LoadSunIrradianceCamera(atmosphereIrradiance) * bindData.sunColor * (phase * visibility * sunTransmittance);

		// The sky is close enough to uniform that the phase function doesn't matter.
		const float skyVisibility = CalculateSkyVisibility(camera.position.xyz / 1000.f, bindData.globalWeatherCoverage);
		light += max(SkySHAverageRadiance(LoadSkySHCamera(atmosphereIrradiance)), 0.f) * (skyVisibility * averageTransmittance);
	}

	light = media.scattering * sliceLength * light + media.emissive * sliceLength * averageTransmittance;

	// Media very close to a bright light can exceed the range of a 16-bit float.
	output[dispatchId] = float4(min(light, 65504.f), opticalDepth);
}

// Integration
// Each thread adds up one column of slices from front to back.

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void IntegrationMain(uint3 dispatchId : SV_DispatchThreadID)
{
	Texture3D<float4> lighting = ResourceDescriptorHeap[bindData.lightingVolume];
	RWTexture3D<float4> output = ResourceDescriptorHeap[bindData.integratedVolume];

	float3 light = 0.f;
	float opticalDepth = 0.f;
	for (uint slice = 0; slice < (uint)mediaVolumeSize.z; ++slice)
	{
		const float4 sliceLighting = lighting[uint3(dispatchId.xy, slice)];
		light += exp(-opticalDepth) * sliceLighting.xyz;
		opticalDepth += sliceLighting.w;

		output[uint3(dispatchId.xy, slice)] = float4(min(light, 65504.f), exp(-opticalDepth));
	}
}
