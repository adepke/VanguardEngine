// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace AssetLoader
{
	// Cube of voxels that all have the same density.
	struct VdbTile
	{
		XMINT3 origin;
		int32_t size;
		float density;
	};

	// Everything that isn't part of a leaf or a tile is empty.
	struct VdbGrid
	{
		static constexpr int32_t leafSize = 8;
		static constexpr size_t leafVoxels = leafSize * leafSize * leafSize;

		// Bounds of all active voxels. Leaves and tiles can reach outside of them, but leaves are empty there.
		XMINT3 minimum;
		XMUINT3 size;
		XMFLOAT3 voxelSize;  // Files don't specify the unit, but it's usually meters. Often just 1.
		float highestDensity;  // Always above 0.
		float averageDensity;  // Without the empty voxels.

		std::vector<XMINT3> leaves;  // Lowest voxel of each leaf.
		std::vector<float> densities;  // Every voxel of each leaf, in the same order. Z changes the fastest, then Y.
		std::vector<VdbTile> tiles;
	};

	// Loads a single grid from the contents of an OpenVDB file. Only supports fog volumes, which are grids of floats. Returns nothing
	// if the grid doesn't exist, has no density in it, or isn't supported. Without a name, it loads the one that's most likely the density.
	std::optional<VdbGrid> LoadVdbGrid(std::span<const uint8_t> file, std::string_view name = {});
}
