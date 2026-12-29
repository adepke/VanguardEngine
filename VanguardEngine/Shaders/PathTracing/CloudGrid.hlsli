// Copyright (c) 2019-2022 Andrew Depke

#ifndef __PATHTRACING_CLOUDGRID_HLSLI__
#define __PATHTRACING_CLOUDGRID_HLSLI__

// Grid with upper bounds of the density and precipitation of the clouds. Horizontally it covers the weather texture, which repeats.
// Vertically it covers the cloud layer. Keep in sync with PathTracer.h.
static const uint3 cloudGridSize = uint3(256, 256, 16);

#endif  // __PATHTRACING_CLOUDGRID_HLSLI__
