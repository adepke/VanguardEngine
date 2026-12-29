// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_SAMPLER_HLSLI__
#define __PATHTRACING_SAMPLER_HLSLI__

// Random numbers for path tracing. Important decisions use a 2D Sobol sequence with hash-based Owen scrambling, which converges
// faster than white noise. Each decision is an independently shuffled and scrambled copy, so there's no limit on the dimensions.
// See: Practical Hash-based Owen Scrambling (Burley 2020) [https://jcgt.org/published/0009/04/01/]
//
// Loops that take an unpredictable number of samples use a separate PCG stream instead.

struct PathSampler
{
	uint pixelSeed;
	uint sampleIndex;  // Must count up from 0 for each pixel.
	uint decision;
	uint state;  // PCG stream.
};

// Decisions that can be made for each vertex of a path.
static const uint samplerDecisionsPerVertex = 8;

// Murmur3 finalizer.
uint HashUint(uint x)
{
	x ^= x >> 16;
	x *= 0x85ebca6b;
	x ^= x >> 13;
	x *= 0xc2b2ae35;
	x ^= x >> 16;
	return x;
}

// Never returns 1.
float UintToUnitFloat(uint x)
{
	return (x >> 8) * (1.f / 16777216.f);
}

// Owen scrambling, all in base 2.
uint OwenScramble(uint x, uint seed)
{
	x = reversebits(x);
	// Improved Laine-Karras permutation by Nathan Vegdahl.
	x ^= x * 0x3d20adea;
	x += seed;
	x *= (seed >> 16) | 1;
	x ^= x * 0x05526c56;
	x ^= x * 0x53a22864;
	return reversebits(x);
}

uint2 Sobol2D(uint index)
{
	// The generator matrix of the second dimension is a Pascal triangle, which can be applied without a table.
	uint second = index;
	second ^= (second >> 1) & 0x55555555;
	second ^= (second >> 2) & 0x33333333;
	second ^= (second >> 4) & 0x0F0F0F0F;
	second ^= (second >> 8) & 0x00FF00FF;
	second ^= second >> 16;
	return reversebits(uint2(index, second));
}

PathSampler CreatePathSampler(uint2 pixel, uint sampleIndex)
{
	PathSampler sampler;
	sampler.pixelSeed = HashUint(pixel.x + HashUint(pixel.y + 0x9e3779b9));
	sampler.sampleIndex = sampleIndex;
	sampler.decision = 0;
	sampler.state = HashUint(sampler.pixelSeed ^ HashUint(sampleIndex + 0x7f4a7c15));
	return sampler;
}

// Keeps the decisions of each vertex the same in every sample, even if a previous vertex skipped some of them.
void StartVertex(inout PathSampler sampler, uint vertex)
{
	sampler.decision = (vertex + 1) * samplerDecisionsPerVertex;
}

float RandomFloat(inout PathSampler sampler)
{
	// PCG-RXS-M-XS.
	const uint state = sampler.state;
	sampler.state = state * 747796405u + 2891336453u;
	const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return UintToUnitFloat((word >> 22u) ^ word);
}

float2 SampleDecision(inout PathSampler sampler)
{
#ifdef WHITE_NOISE
	const float x = RandomFloat(sampler);
	return float2(x, RandomFloat(sampler));
#else
	const uint seed = HashUint(sampler.pixelSeed + sampler.decision * 0x9e3779b9);
	++sampler.decision;

	const uint2 sobol = Sobol2D(OwenScramble(sampler.sampleIndex, seed));
	return float2(
		UintToUnitFloat(OwenScramble(sobol.x, HashUint(seed ^ 0xa511e9b3))),
		UintToUnitFloat(OwenScramble(sobol.y, HashUint(seed ^ 0x63d83595))));
#endif
}

#endif  // __PATHTRACING_SAMPLER_HLSLI__
