// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Clusters/Clusters.hlsli"

#ifdef MEDIA
#include "Geometry.hlsli"
#include "Volumetrics/Media.hlsli"
#endif

struct BindData
{
	ClusterGrid grid;
	uint visibilityBuffer;
	uint denseListBuffer;
	// Media only.
	uint cameraBuffer;
	uint cameraIndex;
	uint clusterBoundsBuffer;
	uint volumeBuffer;
	uint volumeCount;
	float froxelSize;  // Of the media, relative to the distance.
};

ConstantBuffer<BindData> bindData : register(b0);

#ifdef MEDIA
// Whether the lighting of any media reads the lights of a cluster.
bool ContainsMedia(uint clusterIndex)
{
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	const Camera camera = cameraBuffer[bindData.cameraIndex];
	StructuredBuffer<AABB> clusterBounds = ResourceDescriptorHeap[bindData.clusterBoundsBuffer];
	StructuredBuffer<MediaVolume> volumes = ResourceDescriptorHeap[bindData.volumeBuffer];

	// The bounds are in view space, where the forward axis is -Z.
	const AABB bounds = clusterBounds[clusterIndex];
	if (-bounds.max.z > mediaRange)
		return false;

	const float3 center = 0.5f * (bounds.min.xyz + bounds.max.xyz);
	const float3 extent = 0.5f * (bounds.max.xyz - bounds.min.xyz);

	// Edges of media are as soft as a froxel.
	const float margin = -bounds.min.z * bindData.froxelSize;

	for (uint i = 0; i < bindData.volumeCount; ++i)
	{
		const MediaVolume volume = volumes[i];
		const float3 offset = mul(float4(volume.center, 1.f), camera.view).xyz - center;
		const float3x3 axes = float3x3(
			mul(float4(volume.axisX, 0.f), camera.view).xyz,
			mul(float4(volume.axisY, 0.f), camera.view).xyz,
			mul(float4(volume.axisZ, 0.f), camera.view).xyz);

		// Look for an axis that separates the two boxes. The third set of axes, between their edges, isn't worth it.
		const float3 halfSize = volume.halfSize + margin;
		if (all(abs(offset) <= extent + mul(halfSize, abs(axes))) && all(abs(mul(axes, offset)) <= halfSize + mul(abs(axes), extent)))
			return true;
	}

	return false;
}
#endif

[RootSignature(RS)]
[numthreads(64, 1, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	// #TODO: Consider using LDS (groupshared) for atomic counting, then update the result buffer at the end.

	Buffer<uint> clusterVisibilityBuffer = ResourceDescriptorHeap[bindData.visibilityBuffer];
	RWStructuredBuffer<uint> denseClusterList = ResourceDescriptorHeap[bindData.denseListBuffer];
	
	if (dispatchId.x < bindData.grid.dimensions.x * bindData.grid.dimensions.y * bindData.grid.dimensions.z)
	{
		bool active = clusterVisibilityBuffer[dispatchId.x] != 0;
#ifdef MEDIA
		active = active || ContainsMedia(dispatchId.x);
#endif

		if (active)
		{
			// Increment the count and store the cluster id.
			uint i = denseClusterList.IncrementCounter();
			denseClusterList[i] = dispatchId.x;
		}
	}
}
