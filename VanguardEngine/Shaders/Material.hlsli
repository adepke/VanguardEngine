// Copyright (c) 2019-2022 Andrew Depke

#ifndef __MATERIAL_HLSLI__
#define __MATERIAL_HLSLI__

static const uint materialFlagAlphaMask = 1 << 0;
static const uint materialFlagAlphaBlend = 1 << 1;
static const uint materialFlagDoubleSided = 1 << 2;

struct MaterialData
{
	uint baseColor;
	uint metallicRoughness;
	uint normal;
	uint occlusion;
	// Boundary
	uint emissive;
	float3 emissiveFactor;
	// Boundary
	float4 baseColorFactor;
	// Boundary
	float metallicFactor;
	float roughnessFactor;
	float alphaCutoff;
    uint flags;
};

// Returns true when the fragment should be discarded.
bool MaterialAlphaTest(MaterialData material, float alpha)
{
	// #TODO: this is wrong for blending, need to properly support transparents.
	if (material.flags & (materialFlagAlphaMask | materialFlagAlphaBlend))
	{
		return alpha < material.alphaCutoff;
	}

	return false;
}

// Converts a normal map sample to world space. The bitangent sign is in the w component of the tangent.
float3 ApplyNormalMap(float3 normal, float4 tangent, float3 normalSample)
{
	// Re-orthonormalize the tangent frame. This isn't free, but the mesh data I work with
	// doesn't provide perfect tangents. Could experiment with asset pre-processing offline
	// to ensure the tangents are high quality here, but for now it's probably not expensive
	// enough to do that.
	float3 t = tangent.xyz - normal * dot(normal, tangent.xyz);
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

	float3 b = cross(normal, t) * (tangent.w < 0.f ? -1.f : 1.f);
	float3x3 TBN = float3x3(t, b, normal);

	float3 tangentNormal = normalSample * 2.0 - 1.0;  // Remap from [0, 1] to [-1, 1].
	return normalize(mul(tangentNormal, TBN));  // Convert the normal vector from tangent space to world space.
}

struct Material
{
	float4 baseColor;
	// Boundary
	float metalness;
	float3 normal;
	// Boundary
	float roughness;
	float3 emissive;
	// Boundary
	float occlusion;
	float3 padding;
};

#endif  // __MATERIAL_HLSLI__