// Copyright (c) 2019-2022 Andrew Depke

#ifndef __ATMOSPHERE_HLSLI__
#define __ATMOSPHERE_HLSLI__

#include "Constants.hlsli"
#include "Camera.hlsli"
#include "Math.hlsli"
#include "Volumetrics/PhaseFunctions.hlsli"

// Description of the atmosphere, shared by everything that renders it. See Sky.hlsli for the scattering.

// Density = exponentialCoefficient * exp(exponentialScale * height) + heightScale * height + offset
struct DensityLayer
{
	float width;  // Altitude that the density is mirrored at, for layers that fall off in both directions. 0 = not mirrored.
	float exponentialCoefficient;
	float exponentialScale;
	float heightScale;
	// Boundary
	float offset;
	float3 padding;
};

struct AtmosphereData
{
	float radiusTop;  // Planet center to the end of the atmosphere. The planet radius is constant, see planetCenter.
	float3 padding0;
	
	DensityLayer rayleighDensity;
	float3 rayleighScattering;  // Air molecule scattering, absorption is considered negligible.
	float padding1;
	
	DensityLayer mieDensity;
	float3 mieScattering;
	float padding2;
	float3 mieExtinction;
	float padding3;
	
	DensityLayer absorptionDensity;
	float3 absorptionExtinction;
	float padding4;
	
	float3 surfaceColor;  // Average albedo of the planet surface.
	float padding5;
	
	float3 solarIrradiance;  // #TODO: Separate sun data out of the atmosphere.
	float padding6;
};

static const float mieAnisotropy = 0.8f;

float GetAtmosphereLayerDensity(DensityLayer layer, float height)
{
	if (layer.width > 0.f)
		height = layer.width - abs(height - layer.width);

	return saturate(layer.exponentialCoefficient * exp(layer.exponentialScale * height) + layer.heightScale * height + layer.offset);
}

float3 GetSolarRadiance(AtmosphereData atmosphere)
{
	return atmosphere.solarIrradiance / (pi * sunAngularRadius * sunAngularRadius);
}

float3 ComputeAtmosphereCameraPosition(Camera camera)
{
	return camera.position.xyz / 1000.f;  // Atmosphere distances work in terms of kilometers due to floating point precision, so convert.
}

#endif  // __ATMOSPHERE_HLSLI__
