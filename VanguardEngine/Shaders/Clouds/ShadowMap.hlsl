// Copyright (c) 2019-2022 Andrew Depke

#define CLOUDS_SKIP_EMPTY_NOISE

#include "RootSignature.hlsli"
#include "Math.hlsli"
#include "Clouds/Core.hlsli"
#include "Clouds/ShadowMap.hlsli"

#ifdef CLOUDS_LOW_DETAIL
#error Low detail reduces the cloud extinction to compensate for sparse marching, which makes shadows too light.
#endif

struct BindData
{
	uint outputTexture;
	uint cascadeBuffer;
	uint cascadeIndex;
	uint resolution;
	uint weatherTexture;
	uint baseShapeNoiseTexture;
	uint baseShapeNoiseMip;
	uint stepCount;
	float2 wind;
	float time;
	float densityMultiplier;
};

ConstantBuffer<BindData> bindData : register(b0);

// Detail noise is about the same size as a texel, so it isn't worth sampling. It always erodes the base shape though,
// so apply the average erosion instead. This is (1 - mean) * 0.2, see SampleCloudDensity. The mean of the detail noise
// is about 0.718, this needs to be updated if DetailShapeMain changes.
static const float averageDetailErosion = 0.056f;

// Clouds are entirely opaque past this point.
static const float maxOpticalDepth = 10.f;

// Rays start this far towards the sun, in kilometers, so that the cloud layer is always in front of them. This needs to be
// at least 445 with the sun at the lowest angle that shadows are rendered for, see sunHorizonCutoff in Clouds.cpp.
static const float rayStartDistance = 500.f;

float3 RayMarchShadow(float3 origin, float3 direction)
{
	Texture2D<float3> weatherTexture = ResourceDescriptorHeap[bindData.weatherTexture];
	Texture3D<float> baseShapeNoiseTexture = ResourceDescriptorHeap[bindData.baseShapeNoiseTexture];
	Texture3D<float> detailShapeNoiseTexture;  // Null texture, never sampled.
	Texture3D<float4> curlNoiseTexture;  // Null texture, never sampled.

	float2 topIntersect;
	if (!RaySphereIntersectionPrecise(origin, direction, planetCenter, -planetCenter.z + cloudLayerTop, topIntersect))
		return 0.xxx;  // Missed the planet.

	// The ray exits at the bottom of the layer, unless it only grazes the layer.
	float2 bottomIntersect;
	const bool hitBottom = RaySphereIntersectionPrecise(origin, direction, planetCenter, -planetCenter.z + cloudLayerBottom, bottomIntersect);
	const float marchStart = topIntersect.x;
	const float marchLength = (hitBottom ? bottomIntersect.x : topIntersect.y) - marchStart;

	// Low sun angles have a much longer path through the layer, so increase the step count up to a limit.
	const float lengthRatio = marchLength / (cloudLayerTop - cloudLayerBottom);
	const uint steps = (uint)(bindData.stepCount * clamp(lengthRatio, 1.f, 3.f));
	const float stepSize = marchLength / steps;

	const float precipitation = SampleWeather(weatherTexture, origin).z;  // Uniform across the texture.
	const float extinctionScale = cloudExtinctionCoeff.x * 1000.f * precipitation * bindData.densityMultiplier;  // Per kilometer.

	float opticalDepth = 0.f;
	float frontDepth = -1.f;
	float backDepth = 0.f;

	for (uint i = 0; i < steps; ++i)
	{
		const float3 position = origin + direction * (marchStart + (i + 0.5f) * stepSize);

		float density = SampleCloudDensity(weatherTexture, baseShapeNoiseTexture, detailShapeNoiseTexture, curlNoiseTexture,
			position, bindData.wind, bindData.time, false, bindData.baseShapeNoiseMip);
		density = max(RemapRange(density, averageDetailErosion, 1.f, 0.f, 1.f), 0.f);

		if (density > 0.f)
		{
			// Use the edges of the step instead of the sample position, so that there's always a non-zero distance
			// to compute the mean extinction from.
			if (frontDepth < 0.f)
				frontDepth = i * stepSize;
			backDepth = (i + 1) * stepSize;

			opticalDepth += density * extinctionScale * stepSize;
			if (opticalDepth > maxOpticalDepth)
				break;
		}
	}

	if (opticalDepth <= 0.f)
		return 0.xxx;

	return float3(frontDepth, opticalDepth / (backDepth - frontDepth), opticalDepth);
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	RWTexture2DArray<float3> outputTexture = ResourceDescriptorHeap[bindData.outputTexture];
	StructuredBuffer<CloudShadowCascade> cascadeBuffer = ResourceDescriptorHeap[bindData.cascadeBuffer];
	const CloudShadowCascade cascade = cascadeBuffer[bindData.cascadeIndex];

	const float2 uv = (dispatchId.xy + 0.5f) / bindData.resolution;
	const float2 planePosition = cascade.center + (uv - 0.5f) * cascade.size;
	const float3 origin = cascade.right * planePosition.x + cascade.up * planePosition.y + cascade.sunDirection * rayStartDistance;

	outputTexture[uint3(dispatchId.xy, bindData.cascadeIndex)] = RayMarchShadow(origin, -cascade.sunDirection);
}
