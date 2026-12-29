// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_RESOURCES_HLSLI__
#define __PATHTRACING_RESOURCES_HLSLI__

struct BindData
{
	uint accumulationTexture;
	uint accelerationStructure;
	uint cameraBuffer;
	uint cameraIndex;
	// Boundary
	uint objectBuffer;
	uint vertexPositionBuffer;
	uint vertexExtraBuffer;
	uint indexBuffer;
	// Boundary
	uint materialBuffer;
	uint lightBuffer;
	uint pointLightCount;
	uint directionalLightCount;
	// Boundary
	uint atmosphereBuffer;
	uint specularAlbedoTexture;
	uint2 resolution;
	// Boundary
	uint2 tileOffset;
	uint sampleIndex;
	uint maxBounces;
	// Boundary
	uint mediaVolumeBuffer;
	uint mediaVolumeCount;
	uint mediaNoiseTexture;
	uint cloudBoundsTexture;
	// Boundary
	uint cloudWeatherTexture;
	uint cloudBaseNoiseTexture;
	uint cloudDetailNoiseTexture;
	uint cloudCurlNoiseTexture;
	// Boundary
	float2 cloudWind;
	float cloudTime;
	float cloudDensityMultiplier;
	// Boundary
	float cloudCoverage;
	uint cloudCirrusTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// Set when something went wrong that makes the entire path unusable, such as a loop that never finished.
static bool pathInvalid = false;

#endif  // __PATHTRACING_RESOURCES_HLSLI__
