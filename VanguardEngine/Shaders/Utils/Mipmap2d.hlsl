// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Color.hlsli"
#include "Utils/Mipmap.hlsli"

struct BindData
{
	uint2 inputSize;  // Size of the input mip.
	uint mipBase;
	uint mipCount;
	// Boundary
	uint4 outputTextureIndices;
	// Boundary
	uint inputTextureIndex;
	uint sRGB;
	uint isArray;  // Every layer is a slice of the dispatch.
};

ConstantBuffer<BindData> bindData : register(b0);

// Separated channels to reduce bank conflicts.
groupshared float groupRed[64];
groupshared float groupGreen[64];
groupshared float groupBlue[64];
groupshared float groupAlpha[64];

void StoreGroupColor(uint index, float4 color)
{
	groupRed[index] = color.r;
	groupGreen[index] = color.g;
	groupBlue[index] = color.b;
	groupAlpha[index] = color.a;
}

float4 LoadGroupColor(uint index)
{
	return float4(groupRed[index], groupGreen[index], groupBlue[index], groupAlpha[index]);
}

float4 LoadInput(uint3 texel)
{
	if (bindData.isArray)
	{
		Texture2DArray<float4> inputTexture = ResourceDescriptorHeap[bindData.inputTextureIndex];
		return inputTexture.Load(uint4(texel, bindData.mipBase));
	}

	Texture2D<float4> inputTexture = ResourceDescriptorHeap[bindData.inputTextureIndex];
	return inputTexture.Load(uint3(texel.xy, bindData.mipBase));
}

float4 SampleInput(float2 uv, uint layer)
{
	if (bindData.isArray)
	{
		Texture2DArray<float4> inputTexture = ResourceDescriptorHeap[bindData.inputTextureIndex];
		return inputTexture.SampleLevel(linearMipPointClamp, float3(uv, layer), bindData.mipBase);
	}

	Texture2D<float4> inputTexture = ResourceDescriptorHeap[bindData.inputTextureIndex];
	return inputTexture.SampleLevel(linearMipPointClamp, uv, bindData.mipBase);
}

float4 DownsampleInput(uint3 dispatchId)
{
	const uint2 size = bindData.inputSize;
	const uint2 texel = GetMipTexel(dispatchId.xy, max(size / 2, 1));

	if (!IsMipAxisOdd(size.x) && !IsMipAxisOdd(size.y))
	{
		// Sampling in the middle of 4 texels averages all of them.
		return SampleInput((texel * 2 + 1) / float2(size), dispatchId.z);
	}

	// Filtering only has 8 bits of precision, which isn't enough for these weights.
	const MipKernel kernelX = GetMipKernel(texel.x, size.x);
	const MipKernel kernelY = GetMipKernel(texel.y, size.y);

	float4 color = 0.f;
	for (uint y = 0; y < kernelY.taps; ++y)
	{
		for (uint x = 0; x < kernelX.taps; ++x)
		{
			color += kernelX.weights[x] * kernelY.weights[y] * LoadInput(uint3(texel * 2 + uint2(x, y), dispatchId.z));
		}
	}

	return color;
}

void WriteMip(float4 color, uint3 texel, uint outputIndex)
{
	if (bindData.sRGB)
	{
		color.rgb = LinearToSRGB(color.rgb);
	}

	// Writes outside of the mip are discarded.
	if (bindData.isArray)
	{
		RWTexture2DArray<float4> mip = ResourceDescriptorHeap[bindData.outputTextureIndices[outputIndex]];
		mip[texel] = color;
	}

	else
	{
		RWTexture2D<float4> mip = ResourceDescriptorHeap[bindData.outputTextureIndices[outputIndex]];
		mip[texel.xy] = color;
	}
}

struct Input
{
	uint groupIndex : SV_GroupIndex;
	uint3 dispatchId : SV_DispatchThreadID;
};

[RootSignature(RS)]
[numthreads(8, 8, 1)]
void Main(Input input)
{
	// Only the first mip has to handle odd sizes, the mipmapper starts a new dispatch when one comes up.
	float4 sourceSample = DownsampleInput(input.dispatchId);

	WriteMip(sourceSample, input.dispatchId, 0);
	
	if (bindData.mipCount == 1)
	{
		return;
	}
	
	StoreGroupColor(input.groupIndex, sourceSample);
	
	GroupMemoryBarrierWithGroupSync();
	
	// X and Y are even.
	if ((input.groupIndex & 0x9) == 0)
	{
		sourceSample += LoadGroupColor(input.groupIndex + 0x01);
		sourceSample += LoadGroupColor(input.groupIndex + 0x08);
		sourceSample += LoadGroupColor(input.groupIndex + 0x09);
		
		sourceSample *= 0.25;

		WriteMip(sourceSample, uint3(input.dispatchId.xy / 2, input.dispatchId.z), 1);

		StoreGroupColor(input.groupIndex, sourceSample);
	}
	
	if (bindData.mipCount == 2)
	{
		return;
	}
	
	GroupMemoryBarrierWithGroupSync();
	
	// X and Y are multiples of 4.
	if ((input.groupIndex & 0x1B) == 0)
	{
		sourceSample += LoadGroupColor(input.groupIndex + 0x02);
		sourceSample += LoadGroupColor(input.groupIndex + 0x10);
		sourceSample += LoadGroupColor(input.groupIndex + 0x12);
		
		sourceSample *= 0.25;

		WriteMip(sourceSample, uint3(input.dispatchId.xy / 4, input.dispatchId.z), 2);
		
		StoreGroupColor(input.groupIndex, sourceSample);
	}
	
	if (bindData.mipCount == 3)
	{
		return;
	}
	
	GroupMemoryBarrierWithGroupSync();
	
	// X and Y are multiples of 8 (only one thread qualifies).
	if (input.groupIndex == 0)
	{
		sourceSample += LoadGroupColor(input.groupIndex + 0x04);
		sourceSample += LoadGroupColor(input.groupIndex + 0x20);
		sourceSample += LoadGroupColor(input.groupIndex + 0x24);
		
		sourceSample *= 0.25;
		
		WriteMip(sourceSample, uint3(input.dispatchId.xy / 8, input.dispatchId.z), 3);
	}
}