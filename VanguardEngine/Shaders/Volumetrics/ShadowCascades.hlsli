// Copyright (c) 2019-2022 Andrew Depke

#ifndef __SHADOWCASCADES_HLSLI__
#define __SHADOWCASCADES_HLSLI__

// Cascaded shadow maps for volumetrics, where each texel is a ray traveling away from the sun. Shared by the clouds and media.

// Describes a cascade as it was last rendered, which is not necessarily this frame. The units are up to the user.
// Must match ShaderStructs.h.
struct ShadowCascade
{
	float3 right;
	float size;  // Width of the entire cascade. 0 if the cascade is unused.
	float3 up;
	float padding0;
	float3 sunDirection;  // Towards the sun.
	float padding1;
	float2 center;  // Projected onto right and up.
	float2 padding2;
};

// Position within the cascade, from -1 to 1.
float2 GetShadowCascadePosition(ShadowCascade cascade, float3 position)
{
	return (float2(dot(position, cascade.right), dot(position, cascade.up)) - cascade.center) * 2.f / cascade.size;
}

// How much of the cascade to use, the rest is blended with the next cascade. 0 if the position is outside of the cascade.
float GetShadowCascadeWeight(float2 cascadePosition)
{
	const float blendRegion = 0.1f;  // Outer fraction of each cascade that blends into the next.

	const float edgeDistance = 1.f - max(abs(cascadePosition.x), abs(cascadePosition.y));
	return saturate(edgeDistance / blendRegion);
}

// Where the ray of a texel crosses the plane through the coordinate origin, facing the sun.
float3 GetShadowCascadeRayOrigin(ShadowCascade cascade, float2 uv)
{
	const float2 planePosition = cascade.center + (uv - 0.5f) * cascade.size;
	return cascade.right * planePosition.x + cascade.up * planePosition.y;
}

#endif  // __SHADOWCASCADES_HLSLI__
