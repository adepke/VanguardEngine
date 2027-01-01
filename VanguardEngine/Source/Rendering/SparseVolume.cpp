// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/SparseVolume.h>
#include <Rendering/Device.h>
#include <Rendering/Resource.h>
#include <Asset/VdbLoader.h>
#include <Threading/ParallelFor.h>
#include <Utility/AlignedSize.h>

#include <DirectXPackedVector.h>

#include <algorithm>
#include <vector>

// Expands the grid into tightly packed texels.
std::vector<uint8_t> BuildDensityTexels(const AssetLoader::VdbGrid& grid, XMUINT3 size)
{
	VGScopedCPUStat("Build Density Texels");

	using AssetLoader::VdbGrid;

	std::vector<uint8_t> data(static_cast<size_t>(size.x) * size.y * size.z * sizeof(PackedVector::HALF));
	auto* texels = reinterpret_cast<PackedVector::HALF*>(data.data());

	const auto PackDensity = [&grid](float density)
	{
		return PackedVector::XMConvertFloatToHalf(density / grid.highestDensity * SparseVolume::densityScale);
	};

	// Leaves can start outside of the bounds, but don't have any density there.
	const auto GetTexel = [&](XMINT3 origin, int64_t x, int64_t y, int64_t z)
	{
		x += static_cast<int64_t>(origin.x) - grid.minimum.x;
		y += static_cast<int64_t>(origin.y) - grid.minimum.y;
		z += static_cast<int64_t>(origin.z) - grid.minimum.z;
		return texels + (z * size.y + y) * size.x + x;
	};

	ParallelFor(grid.leaves.size(), [&](size_t i)
	{
		const auto* densities = &grid.densities[i * VdbGrid::leafVoxels];
		for (int32_t x = 0; x < VdbGrid::leafSize; ++x)
		{
			for (int32_t y = 0; y < VdbGrid::leafSize; ++y)
			{
				for (int32_t z = 0; z < VdbGrid::leafSize; ++z)
				{
					if (const auto density = *densities++; density > 0.f)
					{
						*GetTexel(grid.leaves[i], x, y, z) = PackDensity(density);
					}
				}
			}
		}
	});

	ParallelFor(grid.tiles.size(), [&](size_t i)
	{
		const auto& tile = grid.tiles[i];
		const auto density = PackDensity(tile.density);
		for (int32_t z = 0; z < tile.size; ++z)
		{
			for (int32_t y = 0; y < tile.size; ++y)
			{
				std::fill_n(GetTexel(tile.origin, 0, y, z), tile.size, density);
			}
		}
	});

	return data;
}

XMFLOAT3 SparseVolume::GetDefaultSize() const
{
	constexpr float shortestSide = 0.1f;
	constexpr float longestSide = 500.f;
	constexpr float fallbackSide = 10.f;

	XMFLOAT3 result = { size.x * voxelSize.x, size.y * voxelSize.y, size.z * voxelSize.z };
	const float side = std::max({ result.x, result.y, result.z });

	// Programs without units export voxels with a size of exactly 1.
	const bool unitless = voxelSize.x == 1.f && voxelSize.y == 1.f && voxelSize.z == 1.f;
	if (unitless || side < shortestSide || side > longestSide)
	{
		const float scale = fallbackSide / side;
		result = { result.x * scale, result.y * scale, result.z * scale };
	}

	return result;
}

std::optional<SparseVolume> CreateSparseVolume(RenderDevice& device, const AssetLoader::VdbGrid& grid, std::wstring_view name)
{
	VGScopedCPUStat("Create Sparse Volume");

	auto& resourceManager = device.GetResourceManager();

	// With a height or depth of 1 it wouldn't be a 3D texture anymore, so add empty voxels to flat grids.
	const XMUINT3 size = { std::max(grid.size.x, 2u), std::max(grid.size.y, 2u), std::max(grid.size.z, 2u) };

	if (std::max({ size.x, size.y, size.z }) > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION)
	{
		VGLogWarning(logRendering, "Volume '{}' is too large: {}x{}x{} voxels, but only {} are supported along each axis.", name, size.x, size.y, size.z, D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION);
		return std::nullopt;
	}

	// The texture is written all at once, so it has to fit into the upload arena.
	const size_t uploadSize = AlignedSize(size.x * sizeof(PackedVector::HALF), D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) * size.y * size.z;
	if (uploadSize + 2 * D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT > ResourceManager::uploadCapacity)
	{
		VGLogWarning(logRendering, "Volume '{}' is too large: {}x{}x{} voxels are {} MB, but only {} MB are supported.", name, size.x, size.y, size.z, uploadSize >> 20, ResourceManager::uploadCapacity >> 20);
		return std::nullopt;
	}

	const auto density = resourceManager.Create(TextureDescription{
		.bindFlags = BindFlag::ShaderResource,
		.accessFlags = AccessFlag::CPUWrite,
		.width = size.x,
		.height = size.y,
		.depth = size.z,
		.format = DXGI_FORMAT_R16_FLOAT,
		.mipMapping = true
	}, name);

	if (!resourceManager.Valid(density))
	{
		return std::nullopt;
	}

	auto& list = device.GetDirectList();
	resourceManager.Write(density, BuildDensityTexels(grid, size));
	resourceManager.GenerateMipmaps(list, density);
	// Non pixel state so that compute and ray tracing can read it too.
	list.TransitionBarrier(density, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

	return SparseVolume{
		.density = density,
		.size = size,
		.minimum = grid.minimum,
		.voxelSize = grid.voxelSize,
		.highestDensity = grid.highestDensity,
		.averageDensity = grid.averageDensity
	};
}
