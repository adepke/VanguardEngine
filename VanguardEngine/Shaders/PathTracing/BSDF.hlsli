// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_BSDF_HLSLI__
#define __PATHTRACING_BSDF_HLSLI__

#include "Constants.hlsli"
#include "Color.hlsli"
#include "Math.hlsli"

// Physically based version of the GLTF metallic-roughness material. This is separate from BRDF.hlsli on purpose, since that one
// makes approximations for performance which the path tracer is supposed to reveal.
//
// - Specular is GGX with height-correlated Smith shadowing and Schlick Fresnel.
// - Light that scatters between microfacets multiple times is compensated for, see: Practical multiple scattering compensation
//   for microfacet models (Turquin 2019) [https://blog.selfshadow.com/publications/turquin/ms_comp_final.pdf]
// - Diffuse is Lambert, and only receives what isn't reflected by the specular.
//
// All directions are in tangent space, where the normal is +Z, and point away from the surface.

// Smoother surfaces would need to be handled as perfect mirrors.
static const float minimumPerceptualRoughness = 0.04f;

float SmithLambdaTerm(float cosine, float alpha2)
{
	return sqrt(alpha2 + (1.f - alpha2) * cosine * cosine);
}

float GgxDistribution(float3 halfway, float alpha)
{
	// Unlike the textbook version, this doesn't lose precision for smooth surfaces.
	const float d = dot(halfway.xy, halfway.xy) / (alpha * alpha) + halfway.z * halfway.z;
	return 1.f / (pi * alpha * alpha * d * d);
}

// Height-correlated Smith masking-shadowing, divided by 4 * NdotV * NdotL.
float GgxVisibility(float NdotV, float NdotL, float alpha)
{
	const float alpha2 = alpha * alpha;
	return 0.5f / (NdotL * SmithLambdaTerm(NdotV, alpha2) + NdotV * SmithLambdaTerm(NdotL, alpha2));
}

float SchlickWeight(float cosine)
{
	const float x = saturate(1.f - cosine);
	const float x2 = x * x;
	return x2 * x2 * x;
}

// Bounded VNDF sampling (Eto and Tokuyoshi 2023), based on spherical caps (Dupuy and Benyoub 2023). Has fewer directions that end
// up below the surface than sampling all visible normals.
float GgxSamplingBound(float3 view, float alpha)
{
	const float s = 1.f + length(view.xy);
	const float s2 = s * s;
	const float alpha2 = alpha * alpha;
	return (1.f - alpha2) * s2 / (s2 + alpha2 * view.z * view.z);
}

// The result can be below the surface, which has to count as a sample without any light.
float3 SampleGgx(float3 view, float alpha, float2 random)
{
	const float3 viewStretched = normalize(float3(view.xy * alpha, view.z));
	const float bound = GgxSamplingBound(view, alpha) * viewStretched.z;
	const float z = mad(1.f - random.y, 1.f + bound, -bound);
	const float sinTheta = sqrt(saturate(1.f - z * z));
	const float phi = 2.f * pi * random.x;
	const float3 halfwayStretched = viewStretched + float3(sinTheta * cos(phi), sinTheta * sin(phi), z);
	const float3 halfway = normalize(float3(halfwayStretched.xy * alpha, halfwayStretched.z));
	return 2.f * dot(view, halfway) * halfway - view;
}

float SampleGgxPdf(float3 view, float3 halfway, float alpha)
{
	const float stretch = length(float3(view.xy * alpha, view.z));
	return GgxDistribution(halfway, alpha) / (2.f * (GgxSamplingBound(view, alpha) * view.z + stretch));
}

float3 SampleCosineHemisphere(float2 random)
{
	const float radius = sqrt(random.x);
	const float phi = 2.f * pi * random.y;
	return float3(radius * cos(phi), radius * sin(phi), sqrt(1.f - random.x));
}

struct Bsdf
{
	float3 diffuse;  // Albedo.
	float alpha;
	float3 dielectric;  // Reflectance at normal incidence, weight is separate.
	float dielectricWeight;
	float3 metal;
	float3 metalWeight;
	float specularProbability;  // To sample the specular lobe instead of the diffuse one.
};

Bsdf CreateLambertBsdf(float3 albedo)
{
	Bsdf bsdf = (Bsdf)0;
	bsdf.diffuse = albedo;
	bsdf.alpha = 1.f;
	return bsdf;
}

// The LUT has the albedo of the specular without compensation, as a scale and bias for the reflectance.
Bsdf CreateBsdf(float3 baseColor, float metalness, float perceptualRoughness, float NdotV, Texture2D<float2> specularAlbedoLut)
{
#ifdef LAMBERT_ONLY
	return CreateLambertBsdf(baseColor);
#else
	perceptualRoughness = clamp(perceptualRoughness, minimumPerceptualRoughness, 1.f);

	float width, height;
	specularAlbedoLut.GetDimensions(width, height);
	const float2 lut = specularAlbedoLut.SampleLevel(bilinearClamp,
		float2(UnitRangeToTextureCoord(NdotV, width), UnitRangeToTextureCoord(perceptualRoughness, height)), 0);
	const float singleScatter = lut.x + lut.y;

	Bsdf bsdf;
	bsdf.alpha = perceptualRoughness * perceptualRoughness;
	bsdf.dielectric = 0.04f;
	bsdf.metal = baseColor;

#ifdef NO_ENERGY_COMPENSATION
	const float dielectricCompensation = 1.f;
	const float3 metalCompensation = 1.f;
#else
	// Uses the average Fresnel reflectance over the hemisphere.
	const float missing = (1.f - singleScatter) / singleScatter;
	const float dielectricCompensation = 1.f + (0.04f + (1.f - 0.04f) / 21.f) * missing;
	const float3 metalCompensation = 1.f + (baseColor + (1.f - baseColor) / 21.f) * missing;
#endif

	bsdf.dielectricWeight = (1.f - metalness) * dielectricCompensation;
	bsdf.metalWeight = metalness * metalCompensation;

	const float dielectricAlbedo = dielectricCompensation * (0.04f * lut.x + lut.y);
	bsdf.diffuse = baseColor * (1.f - metalness) * (1.f - dielectricAlbedo);

	// The probability must be the same for all channels, otherwise the color of the path would need to be corrected.
	const float specularLuminance = LinearToLuminance(bsdf.dielectricWeight * (0.04f * lut.x + lut.y) + bsdf.metalWeight * (baseColor * lut.x + lut.y));
	const float diffuseLuminance = LinearToLuminance(bsdf.diffuse);
	bsdf.specularProbability = diffuseLuminance > 0.f ? clamp(specularLuminance / (specularLuminance + diffuseLuminance), 0.1f, 0.9f) : 1.f;

	return bsdf;
#endif
}

// Returns the BSDF multiplied by the cosine of the light direction. The pdf is for SampleBsdf.
float3 EvaluateBsdf(Bsdf bsdf, float3 view, float3 light, out float pdf)
{
	pdf = 0.f;
	if (view.z <= 0.f || light.z <= 0.f)
		return 0.f;

	float3 result = bsdf.diffuse / pi;
	pdf = (1.f - bsdf.specularProbability) * light.z / pi;

	if (bsdf.specularProbability > 0.f)
	{
		const float3 halfway = normalize(view + light);
		const float fresnel = SchlickWeight(dot(view, halfway));
		const float3 reflectance = bsdf.dielectricWeight * lerp(bsdf.dielectric, 1.f, fresnel) + bsdf.metalWeight * lerp(bsdf.metal, 1.f, fresnel);

		result += reflectance * GgxDistribution(halfway, bsdf.alpha) * GgxVisibility(view.z, light.z, bsdf.alpha);
		pdf += bsdf.specularProbability * SampleGgxPdf(view, halfway, bsdf.alpha);
	}

	return result * light.z;
}

// Returns a direction to the light, which can be below the surface.
float3 SampleBsdf(Bsdf bsdf, float3 view, float lobeRandom, float2 random)
{
	return lobeRandom < bsdf.specularProbability ? SampleGgx(view, bsdf.alpha, random) : SampleCosineHemisphere(random);
}

#endif  // __PATHTRACING_BSDF_HLSLI__
