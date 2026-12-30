// Copyright (c) 2019-2022 Andrew Depke

#ifndef __LIGHT_HLSLI__
#define __LIGHT_HLSLI__

#include "BRDF.hlsli"
#include "Material.hlsli"
#include "Camera.hlsli"

enum class LightType
{
	Point,
	Directional
};

struct Light
{
	float3 position;
	LightType type;
	// Boundary
	float3 color;  // Combined diffuse and specular. For point lights, this is the irradiance at a distance of 1 meter.
	float luminance;  // Nits.
	float3 direction;
	float radius;  // Point lights have no effect past this distance, in meters.
	// Boundary
	uint4 mediaMask;  // Participating media that can be between a point light and what it lights. One bit per volume.
	uint changed;  // Whether a point light moved or changed its brightness since the last frame.
	float sourceRadius;  // How large the point light source is. Does not create soft shadows.
	float2 padding;
};

// Fades to 0 at the radius of the light, needed for clustered light culling. This barely affects anything closer to the light.
float ComputeLightWindow(Light light, float distance)
{
	const float fraction = distance / light.radius;
	const float window = saturate(1.f - fraction * fraction * fraction * fraction);
	return window * window;
}

float ComputeLightAttenuation(Light light, float distance)
{
	const float minimumDistance = 0.01f;  // Prevents division by 0.
	return ComputeLightWindow(light, distance) / max(distance * distance, minimumDistance * minimumDistance);
}

struct LightSample
{
	float4 diffuse;
};

LightSample SampleLight(Light light, Material material, Camera camera, float3 viewDirection, float3 surfacePosition, float3 surfaceNormal)
{
	LightSample output;
	
	float3 lightDirection;
	float3 radiance = light.color;
	
	switch (light.type)
	{
		case LightType::Point:
		{
			lightDirection  = normalize(light.position - surfacePosition);
			
			float distance = length(light.position - surfacePosition);
			float attenuation = ComputeLightAttenuation(light, distance);
			radiance *= attenuation;
			break;
		}
		case LightType::Directional:
		{
			lightDirection = normalize(-light.direction);
			break;
		}
	}
	
	float3 halfwayDirection = normalize(viewDirection + lightDirection);

	output.diffuse.rgb = BRDF(surfaceNormal, viewDirection, halfwayDirection, lightDirection, material.baseColor.rgb, material.metalness, material.roughness, radiance);
	output.diffuse.a = 1.0;
	
	return output;
}

#endif  // __LIGHT_HLSLI__