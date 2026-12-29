// Copyright (c) 2019-2022 Andrew Depke

#ifndef __CLOUDS_DENSITY_HLSLI__
#define __CLOUDS_DENSITY_HLSLI__

#include "Math.hlsli"
#include "Constants.hlsli"

// Describes shape and physical aspects of the clouds. Decoupled and shared between multiple renderers.
// Positions in kilometers.

static const float cloudWeatherFrequency = 0.015;

// Cloud particle coefficients, per meter at density 1. Coefficients try to approximate real
// cloud behavior. Multiple sources were used to derive these numbers, but I did not do an
// extensive read into any of them and instead I'm using more artistic license here.
// References:
// 0.05/m: http://www.patarnott.com/satsens/pdf/opticalPropertiesCloudsReview.pdf
// 0.026/m: https://amt.copernicus.org/articles/14/4959/2021
#ifndef CLOUDS_LOW_DETAIL
static const float3 cloudScatteringCoeff = 0.03.xxx;
#else
static const float3 cloudScatteringCoeff = 0.006.xxx;  // Compensates the sparse low-detail march.
#endif
static const float3 cloudAbsorptionCoeff = 0.xxx;  // Cloud albedo ~= 1.
static const float3 cloudExtinctionCoeff = cloudScatteringCoeff + cloudAbsorptionCoeff;

// Effective water-droplet diameter. Typical cumulus cloud droplets are 5-15 um. Larger
// values (20-50 um) produce a sharper forward peak / silver lining.
static const float cloudDropletDiameter = 12.0;  // Microns

float3 SampleWeather(Texture2D<float3> weatherTexture, float3 position)
{
	return weatherTexture.SampleLevel(bilinearWrap, position.xy * cloudWeatherFrequency + (0.5.xx), 0);
}

float SampleBaseShape(Texture3D<float> noiseTexture, float3 position, uint mip)
{
	const float frequency = 0.18;
	return noiseTexture.SampleLevel(bilinearWrap, position * frequency, mip);
}

float SampleDetailShape(Texture3D<float> noiseTexture, float3 position, float3 curlOffset)
{
	const float frequency = 5.5;
	return noiseTexture.SampleLevel(bilinearWrap, position * frequency + curlOffset, 0);
}

float3 SampleCurlNoise(Texture3D<float4> noiseTexture, float3 position)
{
	const float frequency = 3.0;  // Should be lower than detail noise frequency.
	return noiseTexture.SampleLevel(bilinearWrap, position * frequency, 0).xyz;
}

// Returns unbounded height fraction. Positions below the cloud layer will be <0, positions above
// be >1.
float GetHeightFractionForPoint(float3 position, float2 cloudMinMax)
{
	const float planetRadius = 6360.0;  // #TODO: Get from atmosphere data.

	float3 planetVector = position - planetCenter;

	return (length(planetVector) - planetRadius - cloudMinMax.x) / (cloudMinMax.y - cloudMinMax.x);
}

float GetDensityHeightGradientForPoint(float3 position, float cloudType)
{
	const float fraction = saturate(GetHeightFractionForPoint(position, float2(cloudLayerBottom, cloudLayerTop)));

	// Cloud type: 0.0=stratocumulus, 0.5=cumulus, 1.0=cumulonimbus
	float a, b, c;

	// Stratocumulus
	a = 0.2;
	b = 0.28;
	c = 0.39;
	float stratocumulus = saturate(RemapRange(fraction, 0.1, a, 0, 1)) * saturate(RemapRange(fraction, b, c, 1, 0));

	// Cumulus
	a = 0.19;
	b = 0.38;
	c = 0.78;
	float cumulus = saturate(RemapRange(fraction, 0.08, a, 0, 1)) * saturate(RemapRange(fraction, b, c, 1, 0));

	// Cumulonimbus
	a = 0.12;
	b = 0.8;
	c = 0.95;
	float cumulonimbus = saturate(RemapRange(fraction, 0, a, 0, 1)) * saturate(RemapRange(fraction, b, c, 1, 0));

	float gradient = lerp(stratocumulus, cumulus, saturate(cloudType * 2.0));
	gradient = lerp(gradient, cumulonimbus, saturate(cloudType * 2.0 - 1.0));

	return gradient;
}

float SampleCloudDensity(Texture2D<float3> weatherTexture, Texture3D<float> baseNoise, Texture3D<float> detailNoise,
	Texture3D<float4> curlNoise, float3 position, float2 wind, float time, bool detailSample, uint mip)
{
#ifdef CLOUDS_LOW_DETAIL
	detailSample = false;
#endif

	float3 weather = SampleWeather(weatherTexture, position);
	float coverage = weather.x;
	const float type = weather.y;

	const float heightFraction = saturate(GetHeightFractionForPoint(position, float2(cloudLayerBottom, cloudLayerTop)));
	// Shorter clouds taper off towards the top, while staying more flat on the bottom.
	const float shortCoverage = pow(coverage, (heightFraction * 3.8 + 0.1));
	// Taller clouds form an anvil-like shape.
	const float tallCoverage = pow(coverage, 1.0 - 0.8 * abs(heightFraction - 0.6));
	coverage = lerp(shortCoverage, tallCoverage, type + 0.1);

	const float heightGradient = GetDensityHeightGradientForPoint(position, type);

#ifdef CLOUDS_SKIP_EMPTY_NOISE
	// The base shape can only reduce the density from here, so skip the noise if the remap below is always zero.
	// This is slower in the primary cloud ray march, so it needs to be opted into.
	if (heightGradient <= 1.0 - coverage)
		return 0.0;
#endif

	// Apply wind distortion for sampling density noise.
	const float timeDilation = 0.3;
	position.xy += wind * time * timeDilation;
	position.xy += heightFraction * wind * 9.0 * timeDilation;

	float baseShape = SampleBaseShape(baseNoise, position, mip);
	float finalShape = baseShape * heightGradient;  // Apply the gradient early to potentially early-out of the detail sample.
	finalShape = RemapRange(finalShape, 1.0 - coverage, 1.0, 0.0, 1.0);
	finalShape = finalShape * coverage;  // Improve appearance of smaller clouds.

	// Added coverage check since the remap breaks if it's zero. Note that this case only happens during cone
	// sampling, since the base shape acts as a convex hull and cannot be zero when the detail wouldn't be normally.
	if (detailSample && finalShape > 0.0)
	{
		// Perturb the detail shape by wind distortion - stronger towards the bottom of the clouds.
		const float curlDistortion = 0.4;
		const float3 curl = SampleCurlNoise(curlNoise, position);
		const float3 curlOffset = curl * (1.0 - heightFraction) * curlDistortion;
		
		float detailShape = SampleDetailShape(detailNoise, position, curlOffset);

		// Gradient from wispy to billowy shapes by height.
		detailShape = lerp(detailShape, 1.0 - detailShape, saturate(heightFraction * 10.0));

		// Erode the final shape.
		finalShape = RemapRange(finalShape, detailShape * 0.2, 1.0, 0.0, 1.0);
	}
	
	return max(finalShape, 0);  // #TODO: Should be able to remove the max.
}

#endif  // __CLOUDS_DENSITY_HLSLI__
