// Copyright (c) 2019-2022 Andrew Depke

#ifndef __MIPMAP_HLSLI__
#define __MIPMAP_HLSLI__

// Texel of the first output mip that a thread computes. Threads outside of the mip repeat it, so that averaging several threads is
// still correct once an axis can't get any smaller. That only happens if the size is a power of 2, otherwise they're never used.
template <typename T>
T GetMipTexel(T dispatchId, T outputSize)
{
	return select(dispatchId < outputSize, dispatchId, dispatchId & (outputSize - 1));
}

// Whether halving the axis needs more than the average of 2 texels.
bool IsMipAxisOdd(uint inputSize)
{
	return inputSize > 1 && inputSize % 2 != 0;
}

// Box filter for halving a single axis, starting at twice the output texel.
//
// Sizes are rounded down, so with an odd size each output texel covers slightly more than 2 texels, which takes 3 of them. All input
// texels contribute the same amount in total, so this preserves the average of the texture.
// See: https://nvpro-samples.github.io/vk_compute_mipmaps/docs/strategy.md.html
struct MipKernel
{
	uint taps;
	float weights[3];
};

MipKernel GetMipKernel(uint outputTexel, uint inputSize)
{
	MipKernel kernel;
	kernel.taps = min(inputSize, 2);
	kernel.weights[0] = 1.f / kernel.taps;
	kernel.weights[1] = 1.f / kernel.taps;
	kernel.weights[2] = 0.f;

	if (IsMipAxisOdd(inputSize))
	{
		const uint outputSize = inputSize / 2;
		kernel.taps = 3;
		kernel.weights[0] = float(outputSize - outputTexel) / inputSize;
		kernel.weights[1] = float(outputSize) / inputSize;
		kernel.weights[2] = float(outputTexel + 1) / inputSize;
	}

	return kernel;
}

#endif  // __MIPMAP_HLSLI__
