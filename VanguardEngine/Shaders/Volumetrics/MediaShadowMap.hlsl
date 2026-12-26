// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Volumetrics/Media.hlsli"

struct BindData
{
	float3 cameraPosition;
	uint volumeCount;
	uint volumeBuffer;
	uint noiseTexture;
	uint cascadeBuffer;
	uint cascadeIndex;
	uint resolution;
	uint rangeTexture;
	uint curveTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

static const uint threadCount = 64;

// Separate stretches of media along a ray. Each one needs at least a point at both ends.
static const uint maxStretches = mediaShadowPoints / 2;

groupshared uint groupVolumes[4];

// Sorted and without any overlap. The last element is only used temporarily.
struct Stretches
{
	float2 ranges[maxStretches + 1];
	uint count;
};

void InsertStretch(inout Stretches stretches, float2 range)
{
	// Find the stretches that overlap with the new one, and merge them.
	uint first = 0;
	while (first < stretches.count && stretches.ranges[first].y < range.x)
		++first;
	uint last = first;
	while (last < stretches.count && stretches.ranges[last].x <= range.y)
	{
		range = float2(min(range.x, stretches.ranges[last].x), max(range.y, stretches.ranges[last].y));
		++last;
	}

	if (last == first)
	{
		// Nothing to merge, so make space.
		for (uint i = stretches.count; i > first; --i)
			stretches.ranges[i] = stretches.ranges[i - 1];
		++stretches.count;
	}
	else
	{
		const uint removed = last - first - 1;
		if (removed > 0)
		{
			for (uint i = last; i < stretches.count; ++i)
				stretches.ranges[i - removed] = stretches.ranges[i];
			stretches.count -= removed;
		}
	}

	stretches.ranges[first] = range;

	// Too many, merge the two that are closest to each other.
	if (stretches.count > maxStretches)
	{
		uint closest = 0;
		float closestGap = 1e30f;
		for (uint i = 0; i + 1 < stretches.count; ++i)
		{
			const float gap = stretches.ranges[i + 1].x - stretches.ranges[i].y;
			if (gap < closestGap)
			{
				closest = i;
				closestGap = gap;
			}
		}

		stretches.ranges[closest].y = stretches.ranges[closest + 1].y;
		for (uint j = closest + 1; j + 1 < stretches.count; ++j)
			stretches.ranges[j] = stretches.ranges[j + 1];
		--stretches.count;
	}
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];
	Texture3D<float> noiseTexture = ResourceDescriptorHeap[bindData.noiseTexture];
	StructuredBuffer<ShadowCascade> cascades = ResourceDescriptorHeap[bindData.cascadeBuffer];
	RWTexture2DArray<float2> rangeTexture = ResourceDescriptorHeap[bindData.rangeTexture];
	RWTexture3D<float2> curveTexture = ResourceDescriptorHeap[bindData.curveTexture];

	const ShadowCascade cascade = cascades[bindData.cascadeIndex];
	const float texelSize = cascade.size / bindData.resolution;

	// Find the volumes that cover any of the texels in the group.
	if (groupIndex < 4)
		groupVolumes[groupIndex] = 0;

	GroupMemoryBarrierWithGroupSync();

	const float3 groupCenter = GetShadowCascadeRayOrigin(cascade, (groupId.xy * 8.f + 4.f) / bindData.resolution);
	for (uint i = groupIndex; i < bindData.volumeCount; i += threadCount)
	{
		const MediaVolume volume = volumes[i];
		const float2 offset = float2(dot(volume.center - groupCenter, cascade.right), dot(volume.center - groupCenter, cascade.up));
		const float2 halfExtent = float2(
			dot(abs(DirectionToMediaSpace(volume, cascade.right)), volume.halfSize),
			dot(abs(DirectionToMediaSpace(volume, cascade.up)), volume.halfSize));

		if (all(abs(offset) <= halfExtent + 5.f * texelSize))
			InterlockedOr(groupVolumes[i / 32], 1u << (i % 32));
	}

	GroupMemoryBarrierWithGroupSync();

	const uint4 mask = uint4(groupVolumes[0], groupVolumes[1], groupVolumes[2], groupVolumes[3]);
	const float3 origin = GetShadowCascadeRayOrigin(cascade, (dispatchId.xy + 0.5f) / bindData.resolution);
	const float3 direction = -cascade.sunDirection;

	Stretches stretches;
	stretches.count = 0;
	uint4 remaining = mask;
	uint index;
	while (NextMediaVolume(remaining, index))
	{
		// The edges are as soft as a texel.
		const MediaVolume volume = volumes[index];
		const float3 padding = 0.5f * GetMediaFootprint(volume, cascade.right * texelSize, cascade.up * texelSize, 0.f);
		const float2 intersection = IntersectMedia(volume, origin, direction, padding);
		if (intersection.y > intersection.x)
			InsertStretch(stretches, intersection);
	}

	if (stretches.count == 0)
	{
		rangeTexture[uint3(dispatchId.xy, bindData.cascadeIndex)] = float2(1e30f, 1e30f);
		return;
	}

	const float2 range = float2(stretches.ranges[0].x, stretches.ranges[stretches.count - 1].y);
	rangeTexture[uint3(dispatchId.xy, bindData.cascadeIndex)] = range;

	// Longer stretches get more points. The square root prevents a very long stretch from taking all of them.
	float totalWeight = 0.f;
	for (uint j = 0; j < stretches.count; ++j)
		totalWeight += sqrt(stretches.ranges[j].y - stretches.ranges[j].x);

	const uint extraPoints = mediaShadowPoints - 2 * stretches.count;
	float weight = 0.f;
	uint pointIndex = 0;
	float opticalDepth = 0.f;
	for (uint k = 0; k < stretches.count; ++k)
	{
		const float2 stretch = stretches.ranges[k];
		weight += sqrt(stretch.y - stretch.x);

		const uint lastPoint = 2 * (k + 1) + (uint)round(extraPoints * saturate(weight / totalWeight)) - 1;
		const float stepSize = (stretch.y - stretch.x) / (lastPoint - pointIndex);
		const uint firstPoint = pointIndex;
		for (; pointIndex <= lastPoint; ++pointIndex)
		{
			const float depth = stretch.x + (pointIndex - firstPoint) * stepSize;
			if (pointIndex > firstPoint)
			{
				const float3 position = origin + direction * (depth - 0.5f * stepSize);
				float extinction = 0.f;

				remaining = mask;
				while (NextMediaVolume(remaining, index))
				{
					const MediaVolume volume = volumes[index];
					const float3 footprint = GetMediaFootprint(volume, cascade.right * texelSize, cascade.up * texelSize, direction * stepSize);
					extinction += volume.extinction * SampleMediaDensity(volume, noiseTexture, PositionToMediaSpace(volume, position), footprint);
				}

				opticalDepth += extinction * stepSize * GetMediaFade(length(position - bindData.cameraPosition));
			}

			curveTexture[uint3(dispatchId.xy, bindData.cascadeIndex * mediaShadowPoints + pointIndex)] = float2(
				(depth - range.x) / (range.y - range.x),
				min(opticalDepth / mediaShadowMaxOpticalDepth, 1.f));
		}
	}
}
