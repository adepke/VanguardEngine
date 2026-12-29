// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "ToneMapping.hlsli"
#include "ExposureFusion/Common.hlsli"
#include "AutoExposure/Common.hlsli"

struct FusionData
{
	uint enabled;
	uint lightnessTexture;
	uint weightTexture;
	uint fusedTexture;
	float highlights;
	float shadows;
	float2 padding;
};

struct BindData
{
	uint mainOutput;
	uint toneMapper;  // Tone mapping function
	uint exposureBuffer;
	float pathTracerSplit;  // Everything to the right of this uses the path traced image instead.
	uint pathTracerOutput;
	float3 padding;
	FusionData fusion;
	FusionData pathTracerFusion;
};

ConstantBuffer<BindData> bindData : register(b0);

struct VSInput
{
	uint vertexID : SV_VertexID;
};

struct PSInput
{
	float4 positionCS : SV_POSITION;
	float2 uv : UV;
};

[RootSignature(RS)]
PSInput VSMain(VSInput input)
{
	PSInput output;
	output.uv = float2((input.vertexID << 1) & 2, input.vertexID & 2);
	output.positionCS = float4((output.uv.x - 0.5) * 2.0, -(output.uv.y - 0.5) * 2.0, 0, 1);

	return output;
}

// Returns how much brighter or darker a pixel should be, in stops.
float ComputeLocalExposure(FusionData fusion, float2 uv, float exposedLuminance)
{
	Texture2D<float4> lightnessTexture = ResourceDescriptorHeap[NonUniformResourceIndex(fusion.lightnessTexture)];
	Texture2D<float4> weightTexture = ResourceDescriptorHeap[NonUniformResourceIndex(fusion.weightTexture)];
	Texture2D<float> fusedTexture = ResourceDescriptorHeap[NonUniformResourceIndex(fusion.fusedTexture)];

	float2 dimensions;
	fusedTexture.GetDimensions(dimensions.x, dimensions.y);
	const FusionUpsampleFilter filter = CreateFusionUpsampleFilter(uv, dimensions);

	// One more level of the pyramid, which adds the detail that half resolution doesn't have.
	const float stops = ComputeFusionStops(exposedLuminance);
	const float3 lightness = ComputeFusionLightness(stops + GetFusionBrackets(fusion.highlights, fusion.shadows));
	const float3 detail = lightness - FusionUpsample<float4>(lightnessTexture, filter).rgb;
	const float fused = FusionUpsample<float>(fusedTexture, filter) + dot(FusionUpsample<float4>(weightTexture, filter).rgb, detail);

	return clamp(InvertFusionLightness(fused) - stops, -fusion.highlights, fusion.shadows);
}

[RootSignature(RS)]
float4 PSMain(PSInput input) : SV_Target
{
	const bool pathTraced = input.uv.x >= bindData.pathTracerSplit;
	Texture2D<float4> mainOutput = ResourceDescriptorHeap[NonUniformResourceIndex(pathTraced ? bindData.pathTracerOutput : bindData.mainOutput)];
	const float4 mainOutputHDR = mainOutput.Sample(bilinearWrap, input.uv);

	// Apply scene exposure prior to tone mapping.
	StructuredBuffer<ExposureData> exposureBuffer = ResourceDescriptorHeap[bindData.exposureBuffer];
	const ExposureData exposure = exposureBuffer[0];
	float3 hdrColor = mainOutputHDR.rgb * exposure.exposure;

	FusionData fusion = bindData.fusion;
	if (pathTraced)
		fusion = bindData.pathTracerFusion;

	if (fusion.enabled)
		hdrColor *= exp2(ComputeLocalExposure(fusion, input.uv, LinearToLuminance(hdrColor)));

	hdrColor *= exposure.multiplier;

	const float3 toneMapped = ToneMap(hdrColor, bindData.toneMapper);

	return float4(toneMapped, 1.f);
}