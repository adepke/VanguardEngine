// Copyright (c) 2019-2022 Andrew Depke

#ifndef __CAMERA_HLSLI__
#define __CAMERA_HLSLI__

#pragma pack_matrix(row_major)

struct Camera
{
	float4 position;  // World space.
	matrix view;
	matrix projection;
	matrix inverseView;
	matrix inverseProjection;
	float4 lastFramePosition;  // World space.
	matrix lastFrameView;
	matrix lastFrameProjection;
	matrix lastFrameInverseView;
	matrix lastFrameInverseProjection;
	float nearPlane;  // The far plane is infinite.
	float fieldOfView;  // Horizontal, radians.
	float aspectRatio;
	float padding;
};

float4 UvToClipSpace(float2 uv)
{
	uv = float2(uv.x, 1.f - uv.y);  // Reverse the y axis.
	uv = uv * 2.f - 1.f;  // Remap to [-1, 1].
	
	return float4(uv, 0.f, 1.f);  // Clip space Z of 0 due to the inverse depth buffer.
}

float2 ClipSpaceToUv(float4 clipSpace)
{
	float2 uv = float2(clipSpace.xy + 1.0) / 2.0;
	return float2(uv.x, 1.0 - uv.y);
}

// Clip space Z cannot be 0, since that's infinitely far away. Use ComputeViewSpaceRay for directions instead.
float4 ClipToViewSpace(Camera camera, float4 clipSpace)
{
	float4 viewSpace = mul(clipSpace, camera.inverseProjection);
	
	return viewSpace / viewSpace.w;  // Perspective division.
}

// The depth buffer is inversed with an infinite far plane, so depth is only ever 0 if nothing was drawn.
bool HitGeometry(float hyperbolicDepth)
{
	return hyperbolicDepth > 0.f;
}

// Returns the distance along the camera's forward axis, in meters. This is not the distance to the camera, see
// ComputeRayDistance. Depth cannot be 0, check with HitGeometry first.
float LinearizeDepth(Camera camera, float hyperbolicDepth)
{
	return camera.nearPlane / hyperbolicDepth;
}

// Maps depth to [0, 1] for debug visualizations, where 1 is infinitely far away. Handles a depth of 0.
float NormalizeDepth(Camera camera, float hyperbolicDepth)
{
	const float midpoint = 5000.f;  // Distance that maps to 0.5, in meters.

	return camera.nearPlane / (camera.nearPlane + hyperbolicDepth * midpoint);
}

// Returns the view space ray through the UV coordinates, scaled to a length of 1 along the forward axis (-Z).
float3 ComputeViewSpaceRay(Camera camera, float2 uv)
{
	return mul(UvToClipSpace(uv), camera.inverseProjection).xyz;  // No perspective division.
}

float3 ComputeRayDirection(Camera camera, float2 uv)
{
	float4 positionViewSpace = float4(ComputeViewSpaceRay(camera, uv), 0.f);
	float4 positionWorldSpace = mul(positionViewSpace, camera.inverseView);

	return normalize(positionWorldSpace.xyz);
}

// Returns the distance from the camera to the geometry in the depth buffer, in meters. This matches the distance along
// ComputeRayDirection. Depth cannot be 0, check with HitGeometry first.
float ComputeRayDistance(Camera camera, float2 uv, float hyperbolicDepth)
{
	return LinearizeDepth(camera, hyperbolicDepth) * length(ComputeViewSpaceRay(camera, uv));
}

float3 ReconstructWorldPosition(Camera camera, float2 uv, float depth)
{
	float4 positionClipSpace = UvToClipSpace(uv);
	positionClipSpace.z = depth;
	float4 positionViewSpace = ClipToViewSpace(camera, positionClipSpace);
	float4 positionWorldSpace = mul(positionViewSpace, camera.inverseView);

	return positionWorldSpace.xyz;
}

#endif  // __CAMERA_HLSLI__
