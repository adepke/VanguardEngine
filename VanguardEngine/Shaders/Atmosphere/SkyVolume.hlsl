// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Froxel.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Atmosphere/Sky.hlsli"
#include "Atmosphere/SkyVolume.hlsli"

struct BindData
{
	float3 sunDirection;
	uint atmosphereBuffer;
	uint cameraBuffer;
	uint cameraIndex;
	float globalWeatherCoverage;
	uint cloudShadowMap;  // 0 if clouds don't cast light shafts.
	uint cloudShadowCascadeBuffer;
	uint visibilityVolume;
	// Visibility only.
	uint visibilityHistory;  // 0 if there's no history.
	uint accelerationStructure;
	uint geometryDepthTexture;
	uint blueNoiseTexture;
	uint frame;
	// Scattering only.
	uint transmittanceLut;
	uint multipleScatteringLut;
	uint outputScattering;
	uint outputTransmittance;
	uint outputSkyShadow;
	uint outputGroundShadow;
};

ConstantBuffer<BindData> bindData : register(b0);

Camera LoadCamera()
{
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	return cameraBuffer[bindData.cameraIndex];
}

// Visibility
// Each froxel accumulates one randomly placed sample per frame, stored as (sum of the visibility, number of samples). This way
// filtering ignores froxels without samples, such as those behind geometry.

// Fraction of the history that is kept every frame.
static const float visibilityHistoryDecay = 16.f / 17.f;

float2 SampleVisibilityHistory(Camera camera, uint3 froxel)
{
	if (bindData.visibilityHistory == 0)
		return 0.f;

	Texture3D<float2> history = ResourceDescriptorHeap[bindData.visibilityHistory];

	const float2 uv = GetFroxelUv(froxel.xy, skyVolumeSize.xy);
	const float distance = GetSkyVisibilitySliceDistance(froxel.z) * 1000.f;  // Kilometers to meters.

	float2 previousUv;
	float previousDistance;
	if (!ReprojectFroxel(camera, uv, distance, skyVolumeSize.xy, previousUv, previousDistance))
		return 0.f;

	return history.SampleLevel(bilinearClamp, GetSkyVisibilityCoord(previousUv, previousDistance * 0.001f), 0);
}

float TraceGeometryVisibility(float3 position)
{
	RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];

	RayDesc ray;
	ray.Origin = position * 1000.f;  // Kilometers to meters.
	ray.Direction = bindData.sunDirection;
	ray.TMin = 0.1f;  // Small bias against acne from samples landing just above the depth surface.
	ray.TMax = 100000.f;

	RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
	query.TraceRayInline(accelerationStructure, RAY_FLAG_NONE, 0xFF, ray);
	query.Proceed();

	return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.f : 1.f;
}

// Returns (visibility, 1), or 0 if the sampled point is behind a surface.
float2 SampleVisibility(Camera camera, uint3 froxel)
{
	Texture2D<float> blueNoiseTexture = ResourceDescriptorHeap[bindData.blueNoiseTexture];
	const float3 noise = GetFroxelNoise(blueNoiseTexture, froxel, bindData.frame);

	// Compose interpolates between froxels, so the pixels that read this one are up to a full froxel away. Sample all of them, with
	// the same weights as the interpolation. Mirrored at the edges of the screen.
	float2 uv = abs(GetFroxelUv(froxel.xy + GetFroxelTentOffset(noise.xy), skyVolumeSize.xy));
	uv = 1.f - abs(1.f - uv);

	float start = GetSkyVolumeSliceDistance(froxel.z - 1.f);
	float end = GetSkyVolumeSliceDistance(froxel.z);

	// Only the air in front of the geometry matters. Samples inside of the geometry would be in shadow, and darken it.
	Texture2D<float> geometryDepthTexture = ResourceDescriptorHeap[bindData.geometryDepthTexture];
	uint width, height;
	geometryDepthTexture.GetDimensions(width, height);
	const float geometryDepth = geometryDepthTexture.Load(uint3(min(uv * float2(width, height), float2(width, height) - 1.f), 0));
	if (HitGeometry(geometryDepth))
	{
		end = min(end, ComputeRayDistance(camera, uv, geometryDepth) * 0.001f);  // Meters to kilometers.
		if (end <= start)
			return 0.f;
	}

	const float3 origin = ComputeAtmosphereCameraPosition(camera);
	const float3 direction = ComputeRayDirection(camera, uv);
	const float distance = lerp(start, end, noise.z);
	const float3 position = origin + direction * distance;
	const float altitude = AdvanceSkyRay(CreateSkyRay(origin, direction, bindData.sunDirection), distance).altitude;

	// Don't stop right at the planet surface, since the sky just above the horizon also reads the froxels just below it.
	// The planet isn't visible from below its surface, so then there's nothing to stop at.
	const bool aboveSurface = dot(origin, origin) + 2.f * skyPlanetRadius * origin.z >= 0.f;
	if (aboveSurface && altitude < -planetOcclusionDepth)
		return 0.f;

	float visibility = CalculateSunVisibility(position, bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer);

#ifdef SKY_GEOMETRY_SHADOWS
	if (visibility > 0.01f)
		visibility *= TraceGeometryVisibility(position);
#endif

	return float2(visibility, 1.f);
}

[RootSignature(RS)]
[numthreads(4, 4, 4)]
void VisibilityMain(uint3 dispatchId : SV_DispatchThreadID)
{
	RWTexture3D<float2> output = ResourceDescriptorHeap[bindData.visibilityVolume];

	// There's nothing in front of the first slice, but the history can still interpolate with it.
	if (dispatchId.z == 0)
	{
		output[dispatchId] = 0.f;
		return;
	}

	// Always decay, otherwise froxels that rarely have a sample would take forever to react to a moving sun.
	const Camera camera = LoadCamera();
	output[dispatchId] = SampleVisibilityHistory(camera, dispatchId) * visibilityHistoryDecay + SampleVisibility(camera, dispatchId);
}

// Scattering
// Each thread marches one view ray through all of the slices.

// Returns the fraction of light that's left with the shadows.
float3 GetShadowFraction(float3 scattering, float3 shadowed)
{
	return 1.f - shadowed / max(scattering + shadowed, 1e-12f);  // Can be 0 at night.
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void ScatteringMain(uint3 dispatchId : SV_DispatchThreadID)
{
	StructuredBuffer<AtmosphereData> atmosphereBuffer = ResourceDescriptorHeap[bindData.atmosphereBuffer];
	const AtmosphereData atmosphere = atmosphereBuffer[0];
	const Camera camera = LoadCamera();

	SkyMediaLuts luts;
	luts.transmittance = ResourceDescriptorHeap[bindData.transmittanceLut];
	luts.multipleScattering = ResourceDescriptorHeap[bindData.multipleScatteringLut];

	RWTexture3D<float4> outputScattering = ResourceDescriptorHeap[bindData.outputScattering];
	RWTexture3D<float4> outputTransmittance = ResourceDescriptorHeap[bindData.outputTransmittance];
	RWTexture2D<float4> outputSkyShadow = ResourceDescriptorHeap[bindData.outputSkyShadow];
	RWTexture2D<float4> outputGroundShadow = ResourceDescriptorHeap[bindData.outputGroundShadow];

	const float3 origin = ComputeAtmosphereCameraPosition(camera);
	const float3 direction = ComputeRayDirection(camera, GetFroxelUv(dispatchId.xy, skyVolumeSize.xy));
	const SkyRay ray = CreateSkyRay(origin, direction, bindData.sunDirection);

	// Rays that miss the ground stop at the horizon, so that this is continuous.
	const float horizonDistance = sqrt(AltitudeToSquaredOffset(ray.altitude));
	const bool hitsGround = ray.viewZenith < GetSkyHorizonZenith(ray.altitude);
	const float groundDistance = hitsGround ? DistanceToSkyGround(ray.altitude, ray.viewZenith) : horizonDistance;

	outputScattering[uint3(dispatchId.xy, 0)] = 0.f;
	outputTransmittance[uint3(dispatchId.xy, 0)] = 1.f;

	// The volume itself doesn't stop at the ground, since only what's in front of the ground reads it. If it did stop, then distant
	// geometry at the horizon would blend with rays that end early.
	float3 scattering = 0.f;
	float3 shadowed = 0.f;  // The light that is lost to the shadows.
	float3 groundScattering = 0.f;
	float3 groundShadowed = 0.f;
	float3 transmittance = 1.f;
	float visibility = 1.f;
	for (uint slice = 1; slice < (uint)skyVolumeSize.z; ++slice)
	{
		const float start = GetSkyVolumeSliceDistance(slice - 1.f);
		const float end = GetSkyVolumeSliceDistance(slice);

#ifdef SKY_SHADOWS
		// Froxels without samples use the visibility of the previous slice.
		Texture3D<float2> visibilityVolume = ResourceDescriptorHeap[bindData.visibilityVolume];
		const float2 visibilitySamples = visibilityVolume[uint3(dispatchId.xy, slice)];
		if (visibilitySamples.y > 0.001f)
			visibility = visibilitySamples.x / visibilitySamples.y;
#endif

		const SkyStep skyStep = IntegrateSkyStep(atmosphere, luts, ray, start, end);
		const float3 stepScattering = transmittance * (skyStep.sunScattering * visibility + skyStep.multipleScattering) * atmosphere.solarIrradiance;
		const float3 stepShadowed = transmittance * skyStep.sunScattering * (1.f - visibility) * atmosphere.solarIrradiance;
		const float groundFraction = saturate((groundDistance - start) / (end - start));

		scattering += stepScattering;
		shadowed += stepShadowed;
		groundScattering += stepScattering * groundFraction;
		groundShadowed += stepShadowed * groundFraction;
		transmittance *= skyStep.transmittance;

		outputScattering[uint3(dispatchId.xy, slice)] = float4(scattering, 1.f);
		outputTransmittance[uint3(dispatchId.xy, slice)] = float4(transmittance, 1.f);
	}

#ifdef SKY_SHADOWS
	float3 pastTransmittance = transmittance;
	float3 pastShadowed;
	groundScattering += IntegrateSkyPastVolume(atmosphere, luts, ray, origin, direction, groundDistance,
		bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer, pastTransmittance, pastShadowed);
	groundShadowed += pastShadowed;

	pastTransmittance = transmittance;
	scattering += IntegrateSkyPastVolume(atmosphere, luts, ray, origin, direction, DistanceToSkyTop(atmosphere, ray.altitude, ray.viewZenith),
		bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer, pastTransmittance, pastShadowed);
	shadowed += pastShadowed;
#endif

	outputSkyShadow[dispatchId.xy] = float4(GetShadowFraction(scattering, shadowed), 1.f);
	outputGroundShadow[dispatchId.xy] = float4(GetShadowFraction(groundScattering, groundShadowed), 1.f);
}
