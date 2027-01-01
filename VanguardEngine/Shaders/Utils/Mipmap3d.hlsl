// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Color.hlsli"
#include "Utils/Mipmap.hlsli"

struct BindData
{
	uint3 inputSize;  // Size of the input mip.
	uint mipBase;
	// Boundary
	uint inputTextureIndex;
	uint outputTextureIndex;
	uint sRGB;
};

ConstantBuffer<BindData> bindData : register(b0);

float4 DownsampleInput(uint3 texel)
{
	Texture3D<float4> inputTexture = ResourceDescriptorHeap[bindData.inputTextureIndex];
	const uint3 size = bindData.inputSize;

	if (!IsMipAxisOdd(size.x) && !IsMipAxisOdd(size.y) && !IsMipAxisOdd(size.z))
	{
		// Sampling in the middle of 8 texels averages all of them.
		return inputTexture.SampleLevel(linearMipPointClamp, (texel * 2 + 1) / float3(size), bindData.mipBase);
	}

	// Filtering only has 8 bits of precision, which isn't enough for these weights.
	const MipKernel kernelX = GetMipKernel(texel.x, size.x);
	const MipKernel kernelY = GetMipKernel(texel.y, size.y);
	const MipKernel kernelZ = GetMipKernel(texel.z, size.z);

	float4 color = 0.f;
	for (uint z = 0; z < kernelZ.taps; ++z)
	{
		for (uint y = 0; y < kernelY.taps; ++y)
		{
			for (uint x = 0; x < kernelX.taps; ++x)
			{
				const float weight = kernelX.weights[x] * kernelY.weights[y] * kernelZ.weights[z];
				color += weight * inputTexture.Load(uint4(texel * 2 + uint3(x, y, z), bindData.mipBase));
			}
		}
	}

	return color;
}

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(uint3 dispatchId : SV_DispatchThreadID)
{
	if (any(dispatchId >= max(bindData.inputSize / 2, 1)))
	{
		return;
	}

	float4 color = DownsampleInput(dispatchId);
	if (bindData.sRGB)
	{
		color.rgb = LinearToSRGB(color.rgb);
	}

	RWTexture3D<float4> outputTexture = ResourceDescriptorHeap[bindData.outputTextureIndex];
	outputTexture[dispatchId] = color;
}
