// Copyright (c) 2019-2022 Andrew Depke

#ifndef __RAYTRACING_VISIBILITY_HLSLI__
#define __RAYTRACING_VISIBILITY_HLSLI__

// Returns whether there's no geometry along a ray. All units are in meters.
bool TraceVisibility(RaytracingAccelerationStructure accelerationStructure, float3 origin, float3 direction, float minimumDistance, float maximumDistance)
{
	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = direction;
	ray.TMin = minimumDistance;
	ray.TMax = maximumDistance;

	RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
	query.TraceRayInline(accelerationStructure, RAY_FLAG_NONE, 0xFF, ray);
	query.Proceed();

	return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

#endif  // __RAYTRACING_VISIBILITY_HLSLI__
