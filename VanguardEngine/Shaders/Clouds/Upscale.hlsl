// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Camera.hlsli"
#include "Reprojection.hlsli"

struct BindData
{
	uint cameraBuffer;
	uint cameraIndex;
	uint timeSlice;
	uint geometryDepthTexture;
	uint newScatteringTransmittanceTexture;
	uint newDepthTexture;
	uint oldScatteringTransmittanceTexture;
	uint oldDepthTexture;
	uint outputScatteringTransmittanceTexture;
	uint outputDepthTexture;
};

ConstantBuffer<BindData> bindData : register(b0);

// 3x3 neighborhood clamp filter by Playdead Games
// From: https://github.com/playdeadgames/temporal/blob/master/Assets/Shaders/TemporalReprojection.shader
template <typename T, typename U>
T NeighborhoodClampFilter(T source, U targetTexture, uint2 location)
{
	const T a = targetTexture[location + int2(-1, -1)];
	const T b = targetTexture[location + int2(-1, 0)];
	const T c = targetTexture[location + int2(-1, 1)];
	const T d = targetTexture[location + int2(0, -1)];
	const T e = targetTexture[location + int2(0, 0)];
	const T f = targetTexture[location + int2(0, 1)];
	const T g = targetTexture[location + int2(1, -1)];
	const T h = targetTexture[location + int2(1, 0)];
	const T i = targetTexture[location + int2(1, 1)];
	
	// Compute min and max bounds.
	const T minColor = min(min(min(min(min(min(min(min(a, b), c), d), e), f), g), h), i);
	const T maxColor = max(max(max(max(max(max(max(max(a, b), c), d), e), f), g), h), i);
	
	// #TODO: in the future, consider AABB clipping to reduce color grouping.
	return clamp(source, minColor, maxColor);
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	// Low resolution renders from the current frame.
	Texture2D<float4> newScatTransTexture = ResourceDescriptorHeap[bindData.newScatteringTransmittanceTexture];
	Texture2D<float> newDepthTexture = ResourceDescriptorHeap[bindData.newDepthTexture];
	// Upscaled renders from previous frames.
	Texture2D<float4> oldScatTransTexture = ResourceDescriptorHeap[bindData.oldScatteringTransmittanceTexture];
	Texture2D<float> oldDepthTexture = ResourceDescriptorHeap[bindData.oldDepthTexture];
	// Upscaled outputs for the current frame.
	RWTexture2D<float4> outputScatTransTexture = ResourceDescriptorHeap[bindData.outputScatteringTransmittanceTexture];
	RWTexture2D<float> outputDepthTexture = ResourceDescriptorHeap[bindData.outputDepthTexture];
	
	Texture2D<float> geometryDepthTexture = ResourceDescriptorHeap[bindData.geometryDepthTexture];
	
	uint width, height;
	outputScatTransTexture.GetDimensions(width, height);
	if (dispatchId.x >= width || dispatchId.y >= height)
		return;
	
	if (bindData.oldScatteringTransmittanceTexture == 0 || bindData.oldDepthTexture == 0)
		return;
	
	StructuredBuffer<Camera> cameraBuffer = ResourceDescriptorHeap[bindData.cameraBuffer];
	Camera camera = cameraBuffer[bindData.cameraIndex];
	
	// Divide by 4 with truncation, every pixel must map 1-1 exactly. If the low res texture dimensions are smaller than
	// quarter resolution, then there will be no data in the bottom right. Cannot do an interpolated mapping with UV's
	// as this causes banding to appear.
	uint2 lowResSampleCoords = uint2(dispatchId.xy / 4.xx);
	
	float4 newScatTrans = newScatTransTexture[lowResSampleCoords];
	float newDepth = newDepthTexture[lowResSampleCoords];
	
	// UV coordinates are centered on the middle of the pixel, not the aligned corner.
	float2 newUv = (dispatchId.xy + 0.5.xx) / float2(width, height);
	float2 oldUv = ReprojectUv(camera, newUv, newDepth);
	
	// With the reprojected UV coordinates, sample the last frames upscaled data.
	float4 oldScatTrans = oldScatTransTexture.Sample(pointClamp, oldUv);
	float oldDepth = oldDepthTexture.Sample(pointClamp, oldUv);
	
	// Run through a series of history rejection tests to discard bad history.
	bool reject = false;
	
	if (any(oldUv > 1.f) || any(oldUv < 0.f))
	{
		reject = true;
	}
	
	// Occlusion detection against geometry.
	const float rawGeometryDepth = geometryDepthTexture.Sample(bilinearClamp, newUv);
	const bool hitGeometry = HitGeometry(rawGeometryDepth);
	const float geometryDepth = hitGeometry ? ComputeRayDistance(camera, newUv, rawGeometryDepth) : 0.f;
	if (hitGeometry && newDepth < 100000.f)
	{
		// Kilometers to meters.
		if (geometryDepth < newDepth * 1000.f)
		{
			reject = true;
		}
	}

	// With the new frame data and the reprojected history, produce a new upscaled render for the current frame.
	
	// Assume only sampling from the current frame render.
	float4 finalScatTrans = newScatTrans;
	float finalDepth = newDepth;
	
	float blendWeight = JitterAlignedPixel(newUv, uint2(width, height), bindData.timeSlice);

	// No reprojection if the camera didn't move.
	float2 uvDelta = newUv - oldUv;
	const bool stationaryCamera = (uvDelta.x * uvDelta.x + uvDelta.y * uvDelta.y < 0.000001) &&
		all(abs(camera.lastFramePosition.xyz - camera.position.xyz) < 0.01);

	if (!reject)
	{
		// Apply neighborhood clipping.
		// See: https://gdcvault.com/play/1022970/Temporal-Reprojection-Anti-Aliasing-in
		float4 clippedScatTrans = NeighborhoodClampFilter(oldScatTrans, newScatTransTexture, lowResSampleCoords);
		float clippedDepth = NeighborhoodClampFilter(oldDepth, newDepthTexture, lowResSampleCoords);
		
		// Unfortunately, just using the neighborhood clamped sample is not so simple.
		// Consider the situation of a small patch of clouds very far away, such that it only occupies a couple of subpixels
		// in the low resolution output. Since the ray directions get jittered, some of the upscaled pixels will sample
		// that region of clouds, while others will not, resulting in bits of cloud that flicker, as they only appear in
		// in some time slices. For the neighborhood clamping to work properly here, it would have to sample the middle
		// subpixel to fetch the "real" information for that region, but this would require doubling the cloud rendering!
		// As a result, hack it a bit and only apply the neighborhood clipping while movement is happening to hide this
		// temporal artifacts, but when the camera is still, just do a simple pass through. No need to neighborhood clip
		// during no motion anyways.
		float4 correctedScatTrans = clippedScatTrans;
		float correctedDepth = clippedDepth;
		if (stationaryCamera)
		{
			correctedScatTrans = oldScatTrans;
			correctedDepth = oldDepth;
		}
		
		// Finally, blend together. The clipping work may get entirely discarded if the pixel is not jitter aligned,
		// but oh well.
		finalScatTrans = lerp(newScatTrans, correctedScatTrans, blendWeight);
		finalDepth = lerp(newDepth, correctedDepth, blendWeight);
	}
	
	outputScatTransTexture[dispatchId.xy] = finalScatTrans;
	outputDepthTexture[dispatchId.xy] = finalDepth;
}
