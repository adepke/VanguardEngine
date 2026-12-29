// Copyright (c) 2019-2022 Andrew Depke

#ifndef __AUTOEXPOSURE_COMMON_HLSLI__
#define __AUTOEXPOSURE_COMMON_HLSLI__

// See AutoExposurePlan.md.

static const uint exposureHistogramBins = 256;
static const float exposureHistogramMin = -20.f;  // Log2 luminance.
static const float exposureHistogramMax = 16.f;
static const float exposureSampleWeight = 256.f;  // Samples are split between bins, which only store integers.

struct ExposureData
{
	float exposure;  // Centers the image on middle gray, which exposure fusion needs.
	float multiplier;  // Everything that's intentionally brighter or darker than that. Applied after exposure fusion, since that would cancel a part of it.
	float averageLuminance;  // Log2.
	float padding;
};

#endif  // __AUTOEXPOSURE_COMMON_HLSLI__
