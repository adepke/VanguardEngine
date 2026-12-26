// Copyright (c) 2019-2022 Andrew Depke

#ifndef __CLUSTERS_HLSLI__
#define __CLUSTERS_HLSLI__

#include "Camera.hlsli"
#include "Froxel.hlsli"

// Must match ShaderStructs.h.
struct ClusterGrid
{
	uint3 dimensions;
	uint froxelSize;  // Width and height, in pixels.
	float depthRatio;  // Depth of each slice relative to the previous one.
	float inverseLogDepthRatio;  // 1 / log(depthRatio)
	float2 padding;
};

// Light binning dispatches one group per cluster, in rows of this size. Must match ClusteredLightCulling.cpp.
static const uint clusterBinningDispatchWidth = 64;
static const uint invalidClusterIndex = 0xFFFFFFFF;

uint ClusterId2Index(uint3 dimensions, uint3 id)
{
	return id.x + (dimensions.x * (id.y + dimensions.y * id.z));
}

uint3 ClusterIndex2Id(uint3 dimensions, uint index)
{
	return uint3(index % dimensions.x, index % (dimensions.x * dimensions.y) / dimensions.x, index / (dimensions.x * dimensions.y));
}

uint3 DrawToClusterId(ClusterGrid grid, Camera camera, float2 positionSS, float depthViewSpace)
{
	// The last slice extends to infinity, so it contains everything past the end of the grid.
	const float slice = clamp(FroxelExponentialSlice(-depthViewSpace, camera.nearPlane, grid.inverseLogDepthRatio), 0.f, grid.dimensions.z - 1.f);

	// The position can be exactly on the edge of the screen.
	return uint3(min(positionSS / grid.froxelSize, grid.dimensions.xy - 1.f), slice);
}

#endif  // __CLUSTERS_HLSLI__