// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>

#include <cstdint>
#include <optional>
#include <string_view>

class RenderDevice;

namespace AssetLoader
{
	struct VdbGrid;
}

// Density that varies within a box, on the GPU. Covers all active voxels of a grid.
struct SparseVolume
{
	// The highest density is stored as this value instead of 1. Mips are the average density, so sparse regions get very close to 0.
	// They would round down to it in 16 bits, and then look like they're empty.
	static constexpr float densityScale = 32768.f;

	TextureHandle density;  // 3D, single channel. Has all mips.
	XMUINT3 size;  // In voxels.
	XMINT3 minimum;  // Position of the first voxel in the grid.
	XMFLOAT3 voxelSize;  // See VdbGrid.
	float highestDensity;
	float averageDensity;  // Without the empty voxels.

	// Dimensions of the box around the voxels in meters, before it's scaled by anything. Falls back to a reasonable size if the file
	// doesn't have usable units.
	XMFLOAT3 GetDefaultSize() const;
};

// Uploads a grid to the GPU and generates its mips. Returns nothing if the grid is too large.
std::optional<SparseVolume> CreateSparseVolume(RenderDevice& device, const AssetLoader::VdbGrid& grid, std::wstring_view name);
