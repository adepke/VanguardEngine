// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Geometry.hlsli"
#include "Camera.hlsli"
#include "Clusters/Clusters.hlsli"

struct BindData
{
	ClusterGrid grid;
	int2 resolution;
	uint cameraBuffer;
	uint cameraIndex;
	uint boundsBuffer;
};

ConstantBuffer<BindData> bindData : register(b0);

// Computes the AABB for each froxel.
[RootSignature(RS)]
[numthreads(64, 1, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	Camera camera = cameraBuffer[bindData.cameraIndex];
	RWStructuredBuffer<AABB> clusterBounds = ResourceDescriptorHeap[bindData.boundsBuffer];

	uint3 clusterId = ClusterIndex2Id(bindData.grid.dimensions, dispatchId.x);
	
	float3 topLeft = ComputeViewSpaceRay(camera, (clusterId.xy * bindData.grid.froxelSize) / (float2)bindData.resolution);
	float3 bottomRight = ComputeViewSpaceRay(camera, ((clusterId.xy + 1) * bindData.grid.froxelSize) / (float2)bindData.resolution);

	// The last slice extends to infinity. Use a very large distance instead of an actual infinity, which would turn into
	// NaN bounds for rays aligned with an axis.
	const bool lastSlice = clusterId.z + 1 == bindData.grid.dimensions.z;
	const float near = FroxelExponentialDistance(clusterId.z, camera.nearPlane, bindData.grid.depthRatio);
	const float far = lastSlice ? 1e9f : FroxelExponentialDistance(clusterId.z + 1, camera.nearPlane, bindData.grid.depthRatio);

	// The rays have a unit length along the forward axis, so scaling by the distance lands on the slice plane.
	float3 minNear = topLeft * near;
	float3 maxNear = bottomRight * near;
	float3 minFar = topLeft * far;
	float3 maxFar = bottomRight * far;
	
	float3 minBound = min(minNear, min(maxNear, min(minFar, maxFar)));
	float3 maxBound = max(minNear, max(maxNear, max(minFar, maxFar)));
	
	AABB box = { float4(minBound, 1.f), float4(maxBound, 1.f) };
	if (dispatchId.x < bindData.grid.dimensions.x * bindData.grid.dimensions.y * bindData.grid.dimensions.z)
	{
		clusterBounds[dispatchId.x] = box;
	}
}