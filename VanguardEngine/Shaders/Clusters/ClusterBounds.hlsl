// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Geometry.hlsli"
#include "Camera.hlsli"
#include "Clusters/Clusters.hlsli"

struct BindData
{
	int3 gridDimensions;
	float nearK;
	// Boundary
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

	uint3 clusterId = ClusterIndex2Id(bindData.gridDimensions, dispatchId.x);
	
	float3 topLeft = ComputeViewSpaceRay(camera, (clusterId.xy * FROXEL_SIZE) / (float2)bindData.resolution);
	float3 bottomRight = ComputeViewSpaceRay(camera, ((clusterId.xy + 1) * FROXEL_SIZE) / (float2)bindData.resolution);

	// The last slice extends to infinity. Use a very large distance instead of an actual infinity, which would turn into
	// NaN bounds for rays aligned with an axis.
	const bool lastSlice = clusterId.z + 1 == (uint)bindData.gridDimensions.z;
	const float near = camera.nearPlane * pow(abs(bindData.nearK), clusterId.z);
	const float far = lastSlice ? 1e9f : camera.nearPlane * pow(abs(bindData.nearK), clusterId.z + 1);

	// The rays have a unit length along the forward axis, so scaling by the distance lands on the slice plane.
	float3 minNear = topLeft * near;
	float3 maxNear = bottomRight * near;
	float3 minFar = topLeft * far;
	float3 maxFar = bottomRight * far;
	
	float3 minBound = min(minNear, min(maxNear, min(minFar, maxFar)));
	float3 maxBound = max(minNear, max(maxNear, max(minFar, maxFar)));
	
	AABB box = { float4(minBound, 1.f), float4(maxBound, 1.f) };
	if (dispatchId.x < bindData.gridDimensions.x * bindData.gridDimensions.y * bindData.gridDimensions.z)
	{
		clusterBounds[dispatchId.x] = box;
	}
}