// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_TRACING_HLSLI__
#define __PATHTRACING_TRACING_HLSLI__

#include "Object.hlsli"
#include "Material.hlsli"
#include "PathTracing/Resources.hlsli"

// Traces rays against the scene, with alpha testing. All units are in meters.

struct TriangleHit
{
	float distance;
	uint objectIndex;
	uint primitiveIndex;
	float2 barycentrics;
};

ObjectData LoadObject(uint objectIndex)
{
	StructuredBuffer<ObjectData> objectBuffer = ResourceDescriptorHeap[bindData.objectBuffer];
	return objectBuffer[objectIndex];
}

MaterialData LoadMaterial(ObjectData object)
{
	StructuredBuffer<MaterialData> materialBuffer = ResourceDescriptorHeap[bindData.materialBuffer];
	return materialBuffer[object.materialIndex];
}

VertexAssemblyData CreateVertexAssembly(ObjectData object)
{
	VertexAssemblyData assembly;
	assembly.positionBuffer = bindData.vertexPositionBuffer;
	assembly.extraBuffer = bindData.vertexExtraBuffer;
	assembly.padding = 0.f;
	assembly.metadata = object.vertexMetadata;
	return assembly;
}

uint3 LoadTriangleIndices(ObjectData object, uint primitiveIndex)
{
	StructuredBuffer<uint> indexBuffer = ResourceDescriptorHeap[bindData.indexBuffer];
	const uint first = object.indexOffset + primitiveIndex * 3;
	return uint3(indexBuffer[first], indexBuffer[first + 1], indexBuffer[first + 2]);
}

float3 GetBarycentricWeights(float2 barycentrics)
{
	return float3(1.f - barycentrics.x - barycentrics.y, barycentrics);
}

// Textures always use the most detailed mip. Accumulating many samples filters the shaded result instead of the texture, which is
// more accurate than mipmaps.
float4 SampleMaterialTexture(uint textureIndex, float2 uv)
{
	Texture2D<float4> materialTexture = ResourceDescriptorHeap[NonUniformResourceIndex(textureIndex)];
	return materialTexture.SampleLevel(bilinearWrap, uv, 0);
}

// Returns whether the hit is part of the surface.
bool PassesAlphaTest(uint objectIndex, uint primitiveIndex, float2 barycentrics)
{
	const ObjectData object = LoadObject(objectIndex);
	const MaterialData material = LoadMaterial(object);
	const VertexAssemblyData assembly = CreateVertexAssembly(object);
	const uint3 indices = LoadTriangleIndices(object, primitiveIndex);
	const float3 weights = GetBarycentricWeights(barycentrics);

	float alpha = material.baseColorFactor.a * dot(weights, float3(
		LoadVertexColor(assembly, indices.x).a,
		LoadVertexColor(assembly, indices.y).a,
		LoadVertexColor(assembly, indices.z).a));

	if (material.baseColor > 0)
	{
		const float2 uv = weights.x * LoadVertexTexcoord(assembly, indices.x)
			+ weights.y * LoadVertexTexcoord(assembly, indices.y)
			+ weights.z * LoadVertexTexcoord(assembly, indices.z);
		alpha *= SampleMaterialTexture(material.baseColor, uv).a;
	}

	return !MaterialAlphaTest(material, alpha);
}

bool TraceClosest(float3 origin, float3 direction, float minimumDistance, out TriangleHit hit)
{
	hit = (TriangleHit)0;

	// Scenes without any meshes don't have an acceleration structure.
	if (bindData.accelerationStructure == 0)
		return false;

	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = direction;
	ray.TMin = minimumDistance;
	ray.TMax = 1e9f;

	RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
	RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
	query.TraceRayInline(accelerationStructure, RAY_FLAG_NONE, 0xFF, ray);

	// Only alpha tested geometry produces candidates.
	while (query.Proceed())
	{
		if (PassesAlphaTest(query.CandidateInstanceID(), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics()))
			query.CommitNonOpaqueTriangleHit();
	}

	if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
	{
		hit.distance = query.CommittedRayT();
		hit.objectIndex = query.CommittedInstanceID();
		hit.primitiveIndex = query.CommittedPrimitiveIndex();
		hit.barycentrics = query.CommittedTriangleBarycentrics();
		return true;
	}

	return false;
}

// Returns whether there's no geometry along the ray.
bool TraceShadow(float3 origin, float3 direction, float maximumDistance)
{
	if (bindData.accelerationStructure == 0)
		return true;

	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = direction;
	ray.TMin = 0.f;
	ray.TMax = maximumDistance;

	RaytracingAccelerationStructure accelerationStructure = ResourceDescriptorHeap[bindData.accelerationStructure];
	RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
	query.TraceRayInline(accelerationStructure, RAY_FLAG_NONE, 0xFF, ray);

	while (query.Proceed())
	{
		if (PassesAlphaTest(query.CandidateInstanceID(), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics()))
			query.CommitNonOpaqueTriangleHit();
	}

	return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

#endif  // __PATHTRACING_TRACING_HLSLI__
