// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_SURFACE_HLSLI__
#define __PATHTRACING_SURFACE_HLSLI__

#include "PathTracing/Tracing.hlsli"

struct Surface
{
	float3 position;  // World space, meters.
	float3 geometricNormal;  // Always on the side of the viewer.
	float3 normal;  // With interpolation and normal mapping.
	float offset;  // Distance along the geometric normal that's needed to avoid hitting the same surface again.
	bool hidden;  // The back side of a material that isn't double sided. Raster culls these.
	float3 baseColor;
	float metalness;
	float perceptualRoughness;
	float3 emissive;
};

// The inverse transpose, scaled. Unlike the world matrix, this is correct for non-uniform scaling.
float3 TransformNormal(float3 normal, float3x3 worldMatrix)
{
	return normal.x * cross(worldMatrix[1], worldMatrix[2])
		+ normal.y * cross(worldMatrix[2], worldMatrix[0])
		+ normal.z * cross(worldMatrix[0], worldMatrix[1]);
}

Surface LoadSurface(TriangleHit hit, float3 rayDirection)
{
	const ObjectData object = LoadObject(hit.objectIndex);
	const MaterialData material = LoadMaterial(object);
	const VertexAssemblyData assembly = CreateVertexAssembly(object);
	const uint3 indices = LoadTriangleIndices(object, hit.primitiveIndex);
	const float3 weights = GetBarycentricWeights(hit.barycentrics);
	const float3x3 worldMatrix = (float3x3)object.worldMatrix;
	const float3 worldTranslation = object.worldMatrix[3].xyz;

	const float3 p0 = LoadVertexPosition(assembly, indices.x).xyz;
	const float3 p1 = LoadVertexPosition(assembly, indices.y).xyz;
	const float3 p2 = LoadVertexPosition(assembly, indices.z).xyz;
	const float3 localPosition = weights.x * p0 + weights.y * p1 + weights.z * p2;

	Surface surface;
	surface.position = mul(localPosition, worldMatrix) + worldTranslation;

	// Same as front faces in raster, which are clockwise. Can't use the facing from the ray query, since that uses the opposite
	// handedness and ignores mirrored transforms.
	const float3 frontNormal = cross(mul(p2 - p0, worldMatrix), mul(p1 - p0, worldMatrix));
	const bool frontFace = dot(frontNormal, rayDirection) < 0.f;
	surface.geometricNormal = normalize(frontFace ? frontNormal : -frontNormal);
	surface.hidden = !frontFace && !(material.flags & materialFlagDoubleSided);

	// Rounding error of the position, from the magnitude of everything that was added together.
	const float3 localMagnitude = max(abs(p0), max(abs(p1), abs(p2)));
	const float3 error = mul(localMagnitude, abs(worldMatrix)) + abs(worldTranslation);
	surface.offset = dot(error, abs(surface.geometricNormal)) * 1e-6f + 1e-6f;

	float3 normal = weights.x * LoadVertexNormal(assembly, indices.x) + weights.y * LoadVertexNormal(assembly, indices.y) + weights.z * LoadVertexNormal(assembly, indices.z);
	normal = TransformNormal(normal, worldMatrix);
	normal = dot(normal, normal) > 0.f ? normalize(normal) : surface.geometricNormal;
	// Works for back faces and mirrored transforms.
	if (dot(normal, surface.geometricNormal) < 0.f)
		normal = -normal;

	const float2 uv = weights.x * LoadVertexTexcoord(assembly, indices.x)
		+ weights.y * LoadVertexTexcoord(assembly, indices.y)
		+ weights.z * LoadVertexTexcoord(assembly, indices.z);

	if (material.normal > 0)
	{
		float4 tangent = weights.x * LoadVertexTangent(assembly, indices.x) + weights.y * LoadVertexTangent(assembly, indices.y) + weights.z * LoadVertexTangent(assembly, indices.z);
		tangent.xyz = mul(tangent.xyz, worldMatrix);
		tangent.w *= determinant(worldMatrix) < 0.f ? -1.f : 1.f;
		normal = ApplyNormalMap(normal, tangent, SampleMaterialTexture(material.normal, uv).rgb);
	}

	// A surface can't be seen from below, but interpolated and mapped normals can claim that. Bend them to be barely visible.
	const float NdotV = -dot(normal, rayDirection);
	static const float minimumNdotV = 0.01f;
	if (NdotV < minimumNdotV)
		normal = normalize(normal + (NdotV - minimumNdotV) * rayDirection);
	surface.normal = normal;

	float3 baseColor = weights.x * LoadVertexColor(assembly, indices.x).rgb + weights.y * LoadVertexColor(assembly, indices.y).rgb + weights.z * LoadVertexColor(assembly, indices.z).rgb;
	baseColor *= material.baseColorFactor.rgb;
	if (material.baseColor > 0)
		baseColor *= SampleMaterialTexture(material.baseColor, uv).rgb;
	surface.baseColor = saturate(baseColor);  // More would create energy.

	float2 metallicRoughness = float2(material.metallicFactor, material.roughnessFactor);
	if (material.metallicRoughness > 0)
		metallicRoughness *= SampleMaterialTexture(material.metallicRoughness, uv).bg;  // GLTF 2.0 spec.
	surface.metalness = saturate(metallicRoughness.x);
	surface.perceptualRoughness = saturate(metallicRoughness.y);

	surface.emissive = material.emissiveFactor;
	if (material.emissive > 0)
		surface.emissive *= SampleMaterialTexture(material.emissive, uv).rgb;

	return surface;
}

// Returns the origin for a new ray that leaves the surface.
float3 OffsetRayOrigin(float3 position, float3 geometricNormal, float offset)
{
	return position + geometricNormal * offset;
}

#endif  // __PATHTRACING_SURFACE_HLSLI__
