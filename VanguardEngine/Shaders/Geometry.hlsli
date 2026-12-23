// Copyright (c) 2019-2022 Andrew Depke

#ifndef __GEOMETRY_HLSLI__
#define __GEOMETRY_HLSLI__

struct Plane
{
	float3 normal;
	float distance;
};

struct ViewFrustum
{
	Plane planes[4];  // Left, right, top, bottom.
};

struct AABB
{
	float4 min;
	float4 max;
};

Plane ComputePlane(float3 a, float3 b, float3 c)
{
	Plane result;
	result.normal = normalize(cross(b - a, c - a));
	result.distance = dot(result.normal, a);
	
	return result;
}

bool LinePlaneIntersection(float3 a, float3 b, Plane plane, out float3 q)
{
	float3 vec = b - a;
	float t = (plane.distance - dot(plane.normal, a)) / dot(plane.normal, vec);
	
	if (t >= 0.f && t <= 1.f)
	{
		q = a + t * vec;
		return true;
	}
	
	q = 0.f;
	return false;
}

// Real-time rendering fourth edition.
bool SphereAABBIntersection(float3 center, float radius, AABB aabb)
{
	float3 e = max(aabb.min.xyz - center, 0);
	e += max(center - aabb.max.xyz, 0);
	float d = dot(e, e);
	if (d > radius * radius)
	{
		return false;
	}
	
	return true;
}

// Credit: https://iquilezles.org/articles/intersectors/
bool RaySphereIntersection(float3 origin, float3 direction, float3 center, float radius, out float2 solutions)
{
	float3 oc = origin - center;
	float b = dot(oc, direction);
	float c = dot(oc, oc) - radius*radius;
	float h = b*b - c;
	if (h < 0.0)
		return false;
	// Additional check to prevent intersections behind the ray.
	if (length(oc) > radius && dot(-oc, direction) < 0.f)
		return false;
	h = sqrt(h);
	solutions = float2(-b - h, -b + h);
	return true;
}

// Same as RaySphereIntersection, but far more precise for a very large sphere with the coordinate origin near its surface,
// such as the planet. Squaring the planet radius leaves only about 0.3 meters of height precision, which turns into many
// meters of distance at grazing angles. This expands the terms so that the squared center and radius cancel out before
// anything that varies per ray is added. Offers no benefit if the coordinate origin is far from the surface.
bool RaySphereIntersectionPrecise(float3 origin, float3 direction, float3 center, float radius, out float2 solutions)
{
	const float b = dot(origin, direction) - dot(center, direction);
	const float c = dot(origin, origin) - 2.f * dot(origin, center) + (dot(center, center) - radius * radius);
	const float discriminant = b * b - c;

	solutions = 0.xx;
	if (discriminant < 0.f)
		return false;
	// Additional check to prevent intersections behind the ray.
	if (c > 0.f && b > 0.f)
		return false;

	// Avoids cancellation between b and the root.
	const float q = -(b + (b >= 0.f ? 1.f : -1.f) * sqrt(discriminant));
	const float other = q != 0.f ? c / q : 0.f;
	solutions = float2(min(q, other), max(q, other));

	return true;
}

#endif  // __GEOMETRY_HLSLI__