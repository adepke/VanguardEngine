// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "VertexAssembly.hlsli"
#include "Object.hlsli"
#include "Camera.hlsli"
#include "Material.hlsli"
#include "Light.hlsli"
#include "Clusters/Clusters.hlsli"
#include "IBL/ImageBasedLighting.hlsli"
#include "Atmosphere/Atmosphere.hlsli"
#include "Atmosphere/SkyAmbient.hlsli"
#include "Atmosphere/Visibility.hlsli"
#include "Volumetrics/Media.hlsli"
#include "RayTracing/Visibility.hlsli"
#include "Color.hlsli"

struct ClusterData
{
	ClusterGrid grid;
	uint lightListBuffer;
	uint lightInfoBuffer;
	float2 padding;
};

struct IblData
{
	uint irradianceTexture;
	uint prefilterTexture;
	uint brdfTexture;
	uint prefilterLevels;
};

struct BindData
{
	uint batchId;
	uint objectBuffer;
	uint cameraBuffer;
	uint cameraIndex;
	uint vertexPositionBuffer;
	uint vertexExtraBuffer;
	uint materialBuffer;
	uint lightBuffer;
	uint atmosphereIrradianceBuffer;
	float globalWeatherCoverage;
	uint cloudShadowMap;
	uint sunShadowTexture;
	ClusterData clusterData;
	IblData iblData;
	uint2 outputResolution;
	uint cloudShadowCascadeBuffer;
	uint mediaVolumeBuffer;
	uint mediaNoiseTexture;
	uint mediaShadowRangeTexture;
	uint mediaShadowCurveTexture;
	uint mediaShadowCascadeBuffer;
	uint accelerationStructure;
};

ConstantBuffer<BindData> bindData : register(b0);

struct VertexIn
{
	uint vertexId : SV_VertexID;
	uint instanceId : SV_InstanceID;
};

struct PixelIn
{
	float4 positionCS : SV_POSITION;  // Clip space in VS, screen space in PS.
	float3 position : POSITION;  // World space.
	float3 normal : NORMAL;  // World space.
	float2 uv : UV;
	float4 tangent : TANGENT;  // World space. Bitangent sign in w component.
	float depthVS : DEPTH;  // View space.
	float4 color : COLOR;
	uint instanceId : SV_InstanceID;
};

struct LocalLight
{
	float3 color;  // Light reflected towards the camera, without shadows.
	float luminance;
	uint index;
};

// Returns whether geometry doesn't block a point light. The normal is from the geometry, without normal mapping.
bool TraceLocalLight(float3 lightPosition, float3 surfacePosition, float3 geometricNormal, float viewDistance)
{
	// Backfacing surfaces shadow themselves, don't waste a ray. Small triangles have a lot of helper lanes, which aren't visible.
	if (IsHelperLane() || dot(lightPosition - surfacePosition, geometricNormal) <= 0.f)
		return false;

	// Avoids self intersection. The position is interpolated instead of reconstructed from depth, so it needs less of an offset than the sun.
	const float3 origin = surfacePosition + geometricNormal * max(0.005f, 0.0005f * viewDistance);
	const float3 offset = lightPosition - origin;
	const float distance = length(offset);

	RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
	return TraceVisibility(accelerationStructure, origin, offset / max(distance, 1e-4f), 0.f, distance);
}

[RootSignature(RS)]
PixelIn VSMain(VertexIn input)
{
	StructuredBuffer<ObjectData> objectBuffer = ResourceDescriptorHeap[bindData.objectBuffer];
	ObjectData object = objectBuffer[bindData.batchId + input.instanceId];
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	Camera camera = cameraBuffer[bindData.cameraIndex];
	
	VertexAssemblyData assemblyData;
	assemblyData.positionBuffer = bindData.vertexPositionBuffer;
	assemblyData.extraBuffer = bindData.vertexExtraBuffer;
	assemblyData.metadata = object.vertexMetadata;
	
	float4 position = LoadVertexPosition(assemblyData, input.vertexId);
	float4 normal = float4(LoadVertexNormal(assemblyData, input.vertexId), 0.f);
	float2 uv = LoadVertexTexcoord(assemblyData, input.vertexId);
	float4 tangent = LoadVertexTangent(assemblyData, input.vertexId);
	float4 color = LoadVertexColor(assemblyData, input.vertexId);
	
	// Support negatively scaled geometry. This flips the handedness of the bitangent sign.
	float mirror = determinant((float3x3)object.worldMatrix) < 0.f ? -1.f : 1.f;

	PixelIn output;
	output.positionCS = position;
	output.positionCS = mul(output.positionCS, object.worldMatrix);
	output.positionCS = mul(output.positionCS, camera.view);
	output.depthVS = output.positionCS.z;
	output.positionCS = mul(output.positionCS, camera.projection);
	output.position = mul(position, object.worldMatrix).xyz;
	output.normal = normalize(mul(normal, object.worldMatrix)).xyz;
	output.uv = uv;
	output.tangent = float4(mul(float4(tangent.xyz, 0.f), object.worldMatrix).xyz, tangent.w * mirror);
	output.color = color;
	output.instanceId = input.instanceId;

	return output;
}

[RootSignature(RS)]
float4 PSMain(PixelIn input, bool frontFace : SV_IsFrontFace) : SV_Target
{
	StructuredBuffer<ObjectData> objectBuffer = ResourceDescriptorHeap[bindData.objectBuffer];
	ObjectData object = objectBuffer[bindData.batchId + input.instanceId];
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	Camera camera = cameraBuffer[bindData.cameraIndex];
	StructuredBuffer<MaterialData> materialBuffer = ResourceDescriptorHeap[bindData.materialBuffer];
	MaterialData material = materialBuffer[object.materialIndex];
	
	// Software backface culling for dynamic material support. #TODO: partition these to get hardware
	// back.
	clip((frontFace || (material.flags & materialFlagDoubleSided)) ? 1 : -1);

	float4 baseColor = input.color;
	if (material.baseColor > 0)
	{
		Texture2D<float4> baseColorMap = ResourceDescriptorHeap[material.baseColor];
		baseColor *= baseColorMap.Sample(anisotropicWrap, input.uv);
	}

	baseColor *= material.baseColorFactor;
	clip(MaterialAlphaTest(material, baseColor.a) ? -1 : 1);

	float2 metallicRoughness = { 1.0, 1.0 };
	// Invert normal for back faces so we get proper lighting.
	float3 normal = frontFace ? input.normal : -input.normal;
	float ambientOcclusion = 1.0;
	float3 emissive = { 1.0, 1.0, 1.0 };

	if (material.metallicRoughness > 0)
	{
		Texture2D<float4> metallicRoughnessMap = ResourceDescriptorHeap[material.metallicRoughness];
		metallicRoughness = metallicRoughnessMap.Sample(anisotropicWrap, input.uv).bg;  // GLTF 2.0 spec.
	}

	if (material.normal > 0)
	{
		// Re-orthonormalize the tangent frame. This isn't free, but the mesh data I work with
		// doesn't provide perfect tangents. Could experiment with asset pre-processing offline
		// to ensure the tangents are high quality here, but for now it's probably not expensive
		// enough to do that.
		float3 t = input.tangent.xyz - normal * dot(normal, input.tangent.xyz);
		float tangentLengthSq = dot(t, t);

		if (tangentLengthSq < 1e-12f)
		{
			// Tangent collapsed onto the normal, it's useless. Come up with some abitrary tangent instead.
			float3 up = abs(normal.y) < 0.999f ? float3(0, 1, 0) : float3(1, 0, 0);
			t = normalize(cross(up, normal));
		}

		else
		{
			t *= rsqrt(tangentLengthSq);
		}
		
		float3 b = cross(normal, t) * (input.tangent.w < 0.f ? -1.f : 1.f);
		float3x3 TBN = float3x3(t, b, normal);

		Texture2D<float4> normalMap = ResourceDescriptorHeap[material.normal];
		float3 tangentNormal = normalMap.Sample(anisotropicWrap, input.uv).rgb;
		tangentNormal = tangentNormal * 2.0 - 1.0;  // Remap from [0, 1] to [-1, 1].
		normal = normalize(mul(tangentNormal, TBN));  // Convert the normal vector from tangent space to world space.
	}

	if (material.occlusion > 0)
	{
		Texture2D<float4> occlusionMap = ResourceDescriptorHeap[material.occlusion];
		ambientOcclusion = occlusionMap.Sample(anisotropicWrap, input.uv).r;
	}

	if (material.emissive > 0)
	{
		Texture2D<float4> emissiveMap = ResourceDescriptorHeap[material.emissive];
		emissive = emissiveMap.Sample(anisotropicWrap, input.uv).rgb;
	}
	
	metallicRoughness *= float2(material.metallicFactor, material.roughnessFactor);
	emissive *= material.emissiveFactor;

	float4 output;
	output.rgb = float3(0.0, 0.0, 0.0);
	output.a = baseColor.a;

	float3 viewDirection = normalize(camera.position.xyz - input.position);
	float3 normalDirection = normal;
	
	Material materialSample;
	materialSample.baseColor = baseColor;
	materialSample.metalness = metallicRoughness.r;
	materialSample.roughness = metallicRoughness.g * metallicRoughness.g;  // Alpha. Perceptually linear roughness remapping, from observations by Disney.
	materialSample.normal = normal;
	materialSample.occlusion = ambientOcclusion;
	materialSample.emissive = emissive;
	
	StructuredBuffer<Light> lights = ResourceDescriptorHeap[bindData.lightBuffer];
	StructuredBuffer<uint> clusteredLightList = ResourceDescriptorHeap[bindData.clusterData.lightListBuffer];
	StructuredBuffer<uint2> clusteredLightInfo = ResourceDescriptorHeap[bindData.clusterData.lightInfoBuffer];
	StructuredBuffer<float3> atmosphereIrradiance = ResourceDescriptorHeap[bindData.atmosphereIrradianceBuffer];
	
#ifdef MAX_LOCAL_SHADOW_LIGHTS
	// Sort the N strongest lights for this pixel, so we can cast shadows from them. A cluster could contain
	// up to 256 lights so we can't just trace them all.
	const float3 geometricNormal = normalize(frontFace ? input.normal : -input.normal);
	const float viewDistance = length(camera.position.xyz - input.position);
	LocalLight strongestLights[MAX_LOCAL_SHADOW_LIGHTS];  // Sorted, strongest first.
	[unroll]
	for (uint slot = 0; slot < MAX_LOCAL_SHADOW_LIGHTS; ++slot)
		strongestLights[slot] = (LocalLight)0;
	float3 remainingLight = 0.f;  // From all of the other point lights.
#endif

	uint3 clusterId = DrawToClusterId(bindData.clusterData.grid, camera, input.positionCS.xy, input.depthVS);
	uint2 lightInfo = clusteredLightInfo[ClusterId2Index(bindData.clusterData.grid.dimensions, clusterId)];
	for (uint i = 0; i < lightInfo.y; ++i)
	{
		uint lightIndex = clusteredLightList[lightInfo.x + i];
		Light light = lights[lightIndex];
		
		// Directional lights are just the combined irradiance of the sun and sky.
		if (light.type == LightType::Directional)
		{
			float3 cameraPositionAtmoSpace = ComputeAtmosphereCameraPosition(camera);
			// Convert to kilometers. The atmosphere should probably provide a helper function to convert, but oh well.
			float3 hitPositionAtmoSpace = input.position / 1000.f;

			const float sunVisibility = CalculateSunVisibility(hitPositionAtmoSpace, bindData.globalWeatherCoverage, bindData.cloudShadowMap, bindData.cloudShadowCascadeBuffer);
			const float skyVisibility = CalculateSkyVisibility(cameraPositionAtmoSpace, bindData.globalWeatherCoverage);

			// Sun contribution is directional, so feed it into the BRDF path.
			const float3 sunIrradiance = LoadSunIrradianceCamera(atmosphereIrradiance);
			light.color *= sunIrradiance * sunVisibility;
			
			// Screen space shadow mask from the sun.
			if (bindData.sunShadowTexture > 0)
			{
				Texture2D<float2> sunShadowTexture = ResourceDescriptorHeap[bindData.sunShadowTexture];
				light.color *= sunShadowTexture.Load(int3(input.positionCS.xy, 0)).x;
			}
			
#ifdef MEDIA_SUN_SHADOWS
			MediaShadowMap mediaShadowMap;
			mediaShadowMap.ranges = ResourceDescriptorHeap[bindData.mediaShadowRangeTexture];
			mediaShadowMap.curves = ResourceDescriptorHeap[bindData.mediaShadowCurveTexture];
			mediaShadowMap.cascades = ResourceDescriptorHeap[bindData.mediaShadowCascadeBuffer];
			if (any(light.color > 0.f))
				light.color *= SampleMediaShadow(mediaShadowMap, input.position);
#endif

			// Sky contribution comes from a SH probe at the camera. Note the clamp is to prevent negatives
			// on sharp peaks.
			const SH::L2_RGB skySH = LoadSkySHCamera(atmosphereIrradiance);
			const float3 skyIrradiance = max(SH::CalculateIrradiance(skySH, normal), 0.0.xxx);
			
			// Feed sky diffuse directly into the output, without going through the directional BRDF, as sky contribution
			// is from the entire hemisphere.
			// #TODO: refactor this out of the light loop.
			const float3 skyDiffuseAlbedo = materialSample.baseColor.rgb * (1.0 - materialSample.metalness);
			output.rgb += (skyVisibility * materialSample.occlusion) * skyIrradiance * skyDiffuseAlbedo / pi;
		}
		
#ifdef MEDIA_LOCAL_SHADOWS
		// Analytical approximation for any participating media that can shadow this light. This is far from accurate,
		// will need to pivot to using a proper ray march here and maybe for the sun too?
		const float3 lightOffset = light.position - input.position;
		if (any(light.mediaMask) && length(lightOffset) < light.radius && dot(lightOffset, normalDirection) > 0.f)
		{
			StructuredBuffer<MediaVolume> mediaVolumes = ResourceDescriptorHeap[bindData.mediaVolumeBuffer];
			Texture3D<float> mediaNoiseTexture = ResourceDescriptorHeap[bindData.mediaNoiseTexture];
			light.color *= GetMediaTransmittance(mediaVolumes, mediaNoiseTexture, light.mediaMask, input.position, light.position, camera.position.xyz);
		}
#endif

		LightSample sample = SampleLight(light, materialSample, camera, viewDirection, input.position, normalDirection);

#ifdef MAX_LOCAL_SHADOW_LIGHTS
		if (light.type == LightType::Point)
		{
			LocalLight localLight;
			localLight.color = sample.diffuse.rgb;
			localLight.luminance = LinearToLuminance(localLight.color);
			localLight.index = lightIndex;

			if (localLight.luminance <= 0.f)
				continue;

			// The array is only ever indexed with constants, since dynamic indexing is slower than the rays.
			[unroll]
			for (uint slot = 0; slot < MAX_LOCAL_SHADOW_LIGHTS; ++slot)
			{
				if (localLight.luminance > strongestLights[slot].luminance)
				{
					const LocalLight weaker = strongestLights[slot];
					strongestLights[slot] = localLight;
					localLight = weaker;
				}
			}
			remainingLight += localLight.color;
		
			continue;  // We're going to apply all the point light contributions later, after shadowing the best N lights.
		}
#endif

		output.rgb += sample.diffuse.rgb;
	}

#ifdef MAX_LOCAL_SHADOW_LIGHTS
	// Includes the sun and sky, so lights that are hardly visible in daylight don't need rays.
	float totalLuminance = LinearToLuminance(output.rgb + remainingLight);
	[unroll]
	for (uint slot = 0; slot < MAX_LOCAL_SHADOW_LIGHTS; ++slot)
		totalLuminance += strongestLights[slot].luminance;

	float tracedLuminance = 0.f;
	float visibleLuminance = 0.f;
	for (uint i = 0; i < MAX_LOCAL_SHADOW_LIGHTS; ++i)
	{
		const LocalLight localLight = strongestLights[0];
		if (localLight.luminance <= 0.f)
			break;

		// Move the next light to the front.
		[unroll]
		for (uint slot = 0; slot + 1 < MAX_LOCAL_SHADOW_LIGHTS; ++slot)
			strongestLights[slot] = strongestLights[slot + 1];
		strongestLights[MAX_LOCAL_SHADOW_LIGHTS - 1] = (LocalLight)0;

		// Don't trace rays for lights that hardly contribute.
		if (localLight.luminance < 0.01f * totalLuminance)
		{
			remainingLight += localLight.color;
			continue;
		}

		tracedLuminance += localLight.luminance;
		if (TraceLocalLight(lights[localLight.index].position, input.position, geometricNormal, viewDistance))
		{
			visibleLuminance += localLight.luminance;
			output.rgb += localLight.color;
		}
	}

	// Without rays for these, assume that they're blocked as much as the others.
	output.rgb += remainingLight * (tracedLuminance > 0.f ? visibleLuminance / tracedLuminance : 1.f);
#endif
	
	// Ambient diffuse comes from the SH sky, while ambient specular comes from IBL.
	TextureCube<float4> prefilterMap = ResourceDescriptorHeap[bindData.iblData.prefilterTexture];
	Texture2D<float4> brdfMap = ResourceDescriptorHeap[bindData.iblData.brdfTexture];
	output.rgb += ComputeIBLSpecular(normalDirection, viewDirection, materialSample, bindData.iblData.prefilterLevels,
		prefilterMap, brdfMap, bilinearClamp);
	
	output.rgb += materialSample.emissive;

	// Surfaces very close to a point light can exceed the range of the render target. Infinity would spread through the bloom.
	output.rgb = min(output.rgb, 65504.f);

	return output;
}