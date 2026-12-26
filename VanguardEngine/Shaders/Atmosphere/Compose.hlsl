// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Geometry.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Atmosphere/Sky.hlsli"
#include "Atmosphere/SkyVolume.hlsli"
#include "Atmosphere/Visibility.hlsli"
#include "Volumetrics/MediaVolume.hlsli"

struct BindData
{
	float3 sunDirection;
	float globalWeatherCoverage;
	float2 wind;
	float time;
	uint cameraBuffer;
	uint cameraIndex;
	uint atmosphereBuffer;
	uint cloudsScatteringTransmittanceTexture;
	uint cloudsDepthTexture;
	uint cloudsCirrusTexture;
	uint cloudShadowMap;
	uint geometryDepthTexture;
	uint outputTexture;
	uint cloudShadowCascadeBuffer;
	uint skyTransmittanceLut;
	uint skyMultipleScatteringLut;
	uint skyViewLut;
	uint skyIrradianceLut;
	uint skyVolumeScattering;
	uint skyVolumeTransmittance;
	uint skyShadow;
	uint skyGroundShadow;
	uint skyCloudShadowMap;  // For the light shafts, 0 if clouds don't cast any.
	uint mediaVolume;
	uint mediaShadowRangeTexture;
	uint mediaShadowCurveTexture;
	uint mediaShadowCascadeBuffer;
};

ConstantBuffer<BindData> bindData : register(b0);

float3 SampleCirrusClouds(Texture2D<float4> cirrusTexture, float3 planetCenter, float3 cameraPosition, float3 rayDirection, out float3 hitPosition)
{
	hitPosition = 0.xxx;
	
	const float planetRadius = 6360.0;
	float2 topBoundaryIntersect;
	if (!RaySphereIntersection(cameraPosition, rayDirection, planetCenter, planetRadius + cirrusCloudAltitude, topBoundaryIntersect))
	{
		// Outside the cirrus layer.
		return 0.xxx;
	}
	
	float distanceToLayer = topBoundaryIntersect.y;
	hitPosition = rayDirection * distanceToLayer + cameraPosition;
	
	// Convert the hit position to global space instead of in atmosphere-local space, otherwise the spherical
	// coordinates will not be correct. Note that the returned hit position is local space, so that the distance through
	// the atmosphere is correct.
	float3 hitGlobalSpace = hitPosition + planetCenter;
	
	// Convert the cartesian direction to normalized spherical coordinates.
	// Note that the X axis is used as the polar axis, instead of Z to focus spherical distortion towards the horizon,
	// instead of straight up.
	const float radius = length(hitGlobalSpace);
	const float theta = atan(hitGlobalSpace.y / hitGlobalSpace.z);
	const float phi = acos(hitGlobalSpace.x / radius);
	
	const float uvScale = 120.f;
	float2 uv = float2(-phi * uvScale, -theta * uvScale);
	
	// Apply wind by scrolling the UV coordinates. Wind tends to move faster as you get higher in the atmosphere,
	// so scale faster than the rest of the clouds.
	uv += bindData.wind * bindData.time * 0.038;
	
	float opacityScale = smoothstep(0.f, 0.4f, bindData.globalWeatherCoverage) * 0.15f;
	
	return cirrusTexture.Sample(bilinearWrap, uv).aaa * opacityScale;
}

#ifdef CLOUDS_DEBUG_SHADOW
// Displays the cloud shadow on a surface, tinted by cascade.
float3 DebugCloudShadow(float3 position)
{
	static const float3 cascadeTints[cloudShadowMaxCascades + 1] = {
		float3(1.0, 0.6, 0.6),
		float3(0.6, 1.0, 0.6),
		float3(0.6, 0.6, 1.0),
		float3(1.0, 1.0, 0.6),
		float3(1.0, 1.0, 1.0)  // Outside of the shadow map.
	};

	uint cascade;
	const float visibility = CalculateSunVisibility(position, bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer, cascade);
	return visibility * cascadeTints[cascade] * 0.1f;  // Compensate for the default exposure.
}
#endif

SkyMediaLuts LoadSkyMediaLuts()
{
	SkyMediaLuts luts;
	luts.transmittance = ResourceDescriptorHeap[bindData.skyTransmittanceLut];
	luts.multipleScattering = ResourceDescriptorHeap[bindData.skyMultipleScatteringLut];
	return luts;
}

// Light scattered between the camera and the ground, or space.
float3 GetSkyScattering(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, float2 uv, bool hitsGround)
{
	Texture2D<float4> skyViewLut = ResourceDescriptorHeap[bindData.skyViewLut];
	float3 scattering = GetUnshadowedSkyScattering(atmosphere, luts, skyViewLut, ray, hitsGround);

	// The volume knows how much of the light is left with shadows.
	if (ray.altitude <= GetSkyThickness(atmosphere))
	{
		Texture2D<float4> shadow = ResourceDescriptorHeap[hitsGround ? bindData.skyGroundShadow : bindData.skyShadow];
		scattering *= shadow.SampleLevel(bilinearClamp, GetSkyVolumeCoord(uv, 0.f).xy, 0).xyz;
	}

	return scattering;
}

// Light scattered between the camera and a distance along the ray in kilometers, and the transmittance.
float3 GetSkyAerialPerspective(AtmosphereData atmosphere, SkyMediaLuts luts, SkyRay ray, float3 origin, float3 direction, float2 uv, float distance, out float3 transmittance)
{
	if (ray.altitude > GetSkyThickness(atmosphere))
		return IntegrateSkyToDistance(atmosphere, luts, ray, distance, skyRayMarchSteps, transmittance);

	Texture3D<float4> scatteringVolume = ResourceDescriptorHeap[bindData.skyVolumeScattering];
	Texture3D<float4> transmittanceVolume = ResourceDescriptorHeap[bindData.skyVolumeTransmittance];
	const float3 coord = GetSkyVolumeCoord(uv, distance);
	float3 scattering = scatteringVolume.SampleLevel(bilinearClamp, coord, 0).xyz;
	transmittance = transmittanceVolume.SampleLevel(bilinearClamp, coord, 0).xyz;

	if (distance > skyVolumeRange)
	{
		float3 shadowed;
		scattering += IntegrateSkyPastVolume(atmosphere, luts, ray, origin, direction, distance,
			bindData.globalWeatherCoverage, bindData.skyCloudShadowMap, bindData.cloudShadowCascadeBuffer, transmittance, shadowed);
	}

	return scattering;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	StructuredBuffer<AtmosphereData> atmosphereBuffer = ResourceDescriptorHeap[bindData.atmosphereBuffer];
	Texture2D<float4> cloudsScatteringTransmittanceTexture = ResourceDescriptorHeap[bindData.cloudsScatteringTransmittanceTexture];
	Texture2D<float> cloudsDepthTexture = ResourceDescriptorHeap[bindData.cloudsDepthTexture];
	Texture2D<float4> cloudsCirrusTexture = ResourceDescriptorHeap[bindData.cloudsCirrusTexture];
	Texture2D<float> geometryDepthTexture = ResourceDescriptorHeap[bindData.geometryDepthTexture];
	RWTexture2D<float4> outputTexture = ResourceDescriptorHeap[bindData.outputTexture];

	uint width, height;
	outputTexture.GetDimensions(width, height);
	if (dispatchId.x >= width || dispatchId.y >= height)
		return;

	Camera camera = cameraBuffer[bindData.cameraIndex];
	
	AtmosphereData atmosphere = atmosphereBuffer[0];
	
	float2 uv = (dispatchId.xy + 0.5.xx) / float2(width, height);
	
	const float rawGeometryDepth = geometryDepthTexture[dispatchId.xy];
	bool hitSurface = HitGeometry(rawGeometryDepth);
	const float geometryDepth = hitSurface ? ComputeRayDistance(camera, uv, rawGeometryDepth) : 0.f;
	float cloudsDepth = cloudsDepthTexture.Sample(bilinearClamp, uv) * 1000.f;  // Kilometers to meters.

	const float3 sunDirection = bindData.sunDirection;
	float3 rayDirection = ComputeRayDirection(camera, uv);
	float3 cameraPosition = ComputeAtmosphereCameraPosition(camera);
	
	// The following sequence is a correct composition of volumetrics and geometry. It is not optimized at all
	// however, so some of the work can likely be cut out.
	
	float3 finalColor = 0.xxx;

	float2 planetIntersect;
	const bool hitPlanet = RaySphereIntersectionPrecise(cameraPosition, rayDirection, planetCenter, -planetCenter.z, planetIntersect) && planetIntersect.x > 0.f;

	// The planet isn't in the depth buffer, and there's no far plane to clip geometry that's on the other side of it.
	if (hitSurface && hitPlanet && planetIntersect.x < geometryDepth * 0.001)
	{
		const float3 geometryPosition = cameraPosition + rayDirection * (geometryDepth * 0.001);
		const float altitude = length(geometryPosition - planetCenter) + planetCenter.z;
		hitSurface = altitude > -planetOcclusionDepth;
	}

	const SkyMediaLuts skyLuts = LoadSkyMediaLuts();
	Texture2D<float4> skyIrradianceLut = ResourceDescriptorHeap[bindData.skyIrradianceLut];
	const SkyRay skyRay = CreateSkyRay(cameraPosition, rayDirection, sunDirection);

	// Everything behind the clouds, and the light scattered in front of it.
	float3 background = 0.f;
	float3 backgroundScattering;
	float3 backgroundTransmittance;
	float3 sunDisk = 0.f;

	if (hitSurface)
	{
		// Hit solid geometry, the direct lighting is already done in the forward pass.

		const float depth = geometryDepth * 0.001;  // Meters to kilometers.
		background = outputTexture[dispatchId.xy].xyz;
		backgroundScattering = GetSkyAerialPerspective(atmosphere, skyLuts, skyRay, cameraPosition, rayDirection, uv, depth, backgroundTransmittance);

#ifdef CLOUDS_DEBUG_SHADOW
		background = DebugCloudShadow(cameraPosition + rayDirection * depth);
#endif
	}

	else if (hitPlanet)
	{
		// Hit the planet, compute the sun and sky light reflecting off.

		const float3 hitPosition = cameraPosition + rayDirection * planetIntersect.x;
		float sunVisibility = CalculateSunVisibility(hitPosition, bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer);
#ifdef MEDIA_SUN_SHADOWS
		MediaShadowMap mediaShadowMap;
		mediaShadowMap.ranges = ResourceDescriptorHeap[bindData.mediaShadowRangeTexture];
		mediaShadowMap.curves = ResourceDescriptorHeap[bindData.mediaShadowCurveTexture];
		mediaShadowMap.cascades = ResourceDescriptorHeap[bindData.mediaShadowCascadeBuffer];
		sunVisibility *= SampleMediaShadow(mediaShadowMap, hitPosition * 1000.f);  // Kilometers to meters.
#endif
		const float skyVisibility = CalculateSkyVisibility(hitPosition, bindData.globalWeatherCoverage);
		background = GetPlanetRadiance(atmosphere, skyLuts, skyIrradianceLut, skyRay, sunVisibility, skyVisibility);

		// The slices of the volume are too far apart for looking down from a high altitude, since the haze is only
		// near the ground. The scattering is from the sky view LUT, which doesn't have that problem.
		backgroundTransmittance = GetSkyGroundTransmittance(atmosphere, skyRay);
		backgroundScattering = GetSkyScattering(atmosphere, skyLuts, skyRay, uv, true);

#ifdef CLOUDS_DEBUG_SHADOW
		background = DebugCloudShadow(hitPosition);
#endif
	}

	else
	{
		SkyRay entryRay = skyRay;
		float entryDistance;
		backgroundTransmittance = EnterSky(atmosphere, entryRay, entryDistance) ? GetSkyTransmittance(atmosphere, skyLuts, entryRay.altitude, entryRay.viewZenith) : 1.f;
		backgroundScattering = GetSkyScattering(atmosphere, skyLuts, skyRay, uv, false);

		// Cirrus clouds are thin enough to only add light.
		float3 cirrusPosition;
		float3 cirrusColor = SampleCirrusClouds(cloudsCirrusTexture, planetCenter, cameraPosition, rayDirection, cirrusPosition);
		if (any(cirrusColor > 0.f))
		{
			// Lit like a surface facing up, using the sun direction as the normal vector causes artifacts when the sun is setting.
			// The irradiance on the cirrus clouds is not impacted by visibility, so skip that computation.
			const float sunZenith = dot(normalize(cirrusPosition - planetCenter), sunDirection);
			cirrusColor *= atmosphere.solarIrradiance * GetSkySunTransmittance(atmosphere, skyLuts, cirrusCloudAltitude, sunZenith) * saturate(sunZenith)
				+ GetSkyIrradiance(skyIrradianceLut, cirrusCloudAltitude, sunZenith);

			float3 cirrusTransmittance;
			GetSkyAerialPerspective(atmosphere, skyLuts, skyRay, cameraPosition, rayDirection, uv, length(cirrusPosition - cameraPosition), cirrusTransmittance);
			backgroundScattering += cirrusColor * cirrusTransmittance;
		}

		if (dot(rayDirection, sunDirection) > cos(sunAngularRadius))
		{
			sunDisk = GetSolarRadiance(atmosphere);
		}
	}

	// Compose the clouds on top. The background scattering includes what's in front of the clouds, so only the part behind them
	// is attenuated by the clouds.
	if (cloudsDepth < 1000000 && (!hitSurface || geometryDepth > cloudsDepth))
	{
		const float4 cloudsCombined = cloudsScatteringTransmittanceTexture.Sample(bilinearClamp, uv);  // scat=0, trans=1 when no data available
		float3 cloudsScattering = cloudsCombined.xyz;
		float cloudsTransmittance = cloudsCombined.w;

		float3 perspectiveTransmittance;
		const float3 perspectiveScattering = GetSkyAerialPerspective(atmosphere, skyLuts, skyRay, cameraPosition, rayDirection, uv, cloudsDepth * 0.001, perspectiveTransmittance);

#if defined(CLOUDS_DEBUG_SHADOW)
		finalColor = background * cloudsTransmittance + cloudsScattering;
#elif defined(CLOUDS_DEBUG_TRANSMITTANCE)
		finalColor = perspectiveScattering + perspectiveTransmittance * cloudsTransmittance;
#else
		// The scattering comes from different LUTs, so it can be slightly less than what's in front of the clouds.
		const float3 scatteringBehind = max(backgroundScattering - perspectiveScattering, 0.f);
		finalColor = perspectiveScattering + perspectiveTransmittance * cloudsScattering
			+ cloudsTransmittance * (scatteringBehind + backgroundTransmittance * background);

		// The clouds stop marching before they're fully opaque. The sun is so bright that it would still be visible through them.
		finalColor += max(cloudsTransmittance - 0.01f, 0.f) * backgroundTransmittance * sunDisk;
#endif
	}

	else
	{
#ifdef CLOUDS_DEBUG_SHADOW
		finalColor = background;
#else
		finalColor = backgroundScattering + backgroundTransmittance * (background + sunDisk);
#endif
	}

#ifdef MEDIA
	// Media is in front of everything else. The planet isn't in the depth buffer.
	const float mediaDistance = hitSurface ? geometryDepth : (hitPlanet ? planetIntersect.x * 1000.f : mediaRange);
#ifdef MEDIA_REFERENCE
	Texture2D<float4> mediaReference = ResourceDescriptorHeap[bindData.mediaVolume];
	const float4 media = mediaReference[dispatchId.xy];
#else
	Texture3D<float4> mediaVolume = ResourceDescriptorHeap[bindData.mediaVolume];
	const float4 media = SampleMediaVolume(mediaVolume, uv, mediaDistance);
#endif
	finalColor = media.xyz + media.w * finalColor;
#endif
	
	outputTexture[dispatchId.xy] = float4(finalColor, 1);
}