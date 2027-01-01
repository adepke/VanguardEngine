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
	uint hasPreviousImage;  // Whether the accumulation has an image in it before the first sample.
};

ConstantBuffer<BindData> bindData : register(b0);

// Features that the scene doesn't use are left out of the shader. Even code that never runs makes the rest of it slower.
#ifdef POINT_LIGHTS
static const uint pointLightCount = bindData.pointLightCount;
#else
static const uint pointLightCount = 0;
#endif

#ifdef MEDIA_VOLUMES
static const uint mediaVolumeCount = bindData.mediaVolumeCount;
#else
static const uint mediaVolumeCount = 0;
#endif

// Without coverage the density is zero everywhere.
#ifdef CLOUDS
static const bool hasClouds = true;
#else
static const bool hasClouds = false;
#endif

// Set when something went wrong that makes the entire path unusable, such as a loop that never finished.
static bool pathInvalid = false;

// Luminance the pixel is expected to have, from the previous samples. 0 if that's not known.
static float expectedLuminance = 0.f;

#endif  // __PATHTRACING_RESOURCES_HLSLI__
