// Copyright (c) 2019-2022 Andrew Depke

#include <Asset/VdbLoader.h>
#include <Asset/Blosc.h>
#include <Threading/ParallelFor.h>
#include <Utility/StringTools.h>

#include <DirectXPackedVector.h>
#include <stb_image.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace AssetLoader
{
	namespace
	{
		constexpr int64_t vdbMagic = 0x56444220;  // " BDV"
		constexpr uint32_t minimumVersion = 222;  // Older files store the values of nodes differently.
		constexpr uint32_t newestVersion = 225;  // Tested up to here.

		constexpr std::string_view floatGridType = "Tree_float_5_4_3";

		constexpr uint32_t compressionZip = 1 << 0;
		constexpr uint32_t compressionActiveMask = 1 << 1;  // Inactive voxels aren't stored.
		constexpr uint32_t compressionBlosc = 1 << 2;

		// The tree has a fixed layout: a root, 32^3 upper nodes, 16^3 lower nodes, and 8^3 leaves.
		constexpr int32_t leafLog2 = 3;
		constexpr int32_t lowerLog2 = 4;
		constexpr int32_t upperLog2 = 5;
		constexpr int32_t lowerNodeSize = VdbGrid::leafSize << lowerLog2;
		constexpr int32_t upperNodeSize = lowerNodeSize << upperLog2;
		constexpr size_t leafMaskSize = VdbGrid::leafVoxels / 8;

		// Reads past the end return zeros, and are only reported by Valid(). This way it's enough to check once in a while.
		class VdbReader
		{
		private:
			std::span<const uint8_t> file;
			size_t position = 0;
			bool valid = true;

		public:
			VdbReader(std::span<const uint8_t> inFile) : file(inFile) {}

			bool Valid() const { return valid; }
			int64_t Position() const { return position; }

			void Seek(int64_t target)
			{
				if (target < 0 || static_cast<uint64_t>(target) > file.size())
				{
					valid = false;
					return;
				}

				position = static_cast<size_t>(target);
			}

			// Returns an empty span if there aren't enough bytes left.
			std::span<const uint8_t> ReadBytes(size_t size)
			{
				if (!valid || size > file.size() - position)
				{
					valid = false;
					return {};
				}

				const auto result = file.subspan(position, size);
				position += size;
				return result;
			}

			template <typename T>
			T Read()
			{
				static_assert(std::is_trivially_copyable_v<T>);

				T result{};
				if (const auto bytes = ReadBytes(sizeof(T)); !bytes.empty())
				{
					std::memcpy(&result, bytes.data(), sizeof(T));
				}

				return result;
			}

			std::string_view ReadString()
			{
				const auto bytes = ReadBytes(Read<uint32_t>());
				return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
			}
		};

		// Values of a node that haven't been decompressed yet.
		struct StoredValues
		{
			std::span<const uint8_t> data;
			uint32_t count = 0;
			bool compressed = false;
		};

		struct Leaf
		{
			XMINT3 origin;
			const uint8_t* activeMask;
			StoredValues values;
		};

		struct Tree
		{
			uint32_t compression = 0;
			bool halfPrecision = false;
			std::vector<Leaf> leaves;
			std::vector<VdbTile> tiles;  // Only active ones.
		};

		bool IsBitSet(const uint8_t* mask, uint32_t index)
		{
			return (mask[index / 8] >> (index % 8)) & 1;
		}

		uint32_t CountBits(std::span<const uint8_t> mask)
		{
			uint32_t count = 0;
			for (const auto byte : mask)
			{
				count += std::popcount(byte);
			}

			return count;
		}

		// Negative and invalid densities don't make any sense.
		float SanitizeDensity(float density)
		{
			return std::isfinite(density) && density > 0.f ? density : 0.f;
		}

		// Returns the class of the grid if the metadata has one.
		std::string_view ReadMetadata(VdbReader& reader)
		{
			std::string_view gridClass;

			const auto count = reader.Read<uint32_t>();
			for (uint32_t i = 0; i < count && reader.Valid(); ++i)
			{
				const auto name = reader.ReadString();
				const auto type = reader.ReadString();
				const auto value = reader.ReadString();  // Stored the same way, no matter the type.

				if (name == "class" && type == "string")
				{
					gridClass = value;
				}
			}

			return gridClass;
		}

		// Returns nothing if the type isn't supported.
		std::optional<XMFLOAT3> ReadVoxelSize(VdbReader& reader)
		{
			const auto type = reader.ReadString();

			double matrix[3][3] = {};
			if (type == "AffineMap" || type == "UnitaryMap")
			{
				for (uint32_t row = 0; row < 4; ++row)
				{
					for (uint32_t column = 0; column < 4; ++column)
					{
						const auto value = reader.Read<double>();
						if (row < 3 && column < 3)
						{
							matrix[row][column] = value;
						}
					}
				}
			}

			else if (type == "ScaleMap" || type == "UniformScaleMap" || type == "ScaleTranslateMap" || type == "UniformScaleTranslateMap")
			{
				if (type.ends_with("TranslateMap"))
				{
					reader.ReadBytes(3 * sizeof(double));
				}

				for (uint32_t i = 0; i < 3; ++i)
				{
					matrix[i][i] = reader.Read<double>();
				}

				reader.ReadBytes(12 * sizeof(double));  // Several other forms of the scale.
			}

			else if (type == "TranslationMap")
			{
				reader.ReadBytes(3 * sizeof(double));
				matrix[0][0] = matrix[1][1] = matrix[2][2] = 1.0;
			}

			else
			{
				return std::nullopt;
			}

			float size[3];
			bool rotated = false;
			for (uint32_t i = 0; i < 3; ++i)
			{
				const auto* axis = matrix[i];
				size[i] = static_cast<float>(std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]));
				rotated |= std::abs(axis[i]) < size[i] * 0.9999f;

				if (!std::isfinite(size[i]) || size[i] <= 0.f)
				{
					return std::nullopt;
				}
			}

			if (rotated)
			{
				VGLogWarning(logAsset, "The VDB grid is rotated or sheared, which is ignored.");
			}

			return XMFLOAT3{ size[0], size[1], size[2] };
		}

		StoredValues ReadValues(VdbReader& reader, const Tree& tree, std::span<const uint8_t> activeMask)
		{
			const auto count = static_cast<uint32_t>(activeMask.size() * 8);

			// Describes the values of inactive voxels. They count as empty here, so just skip over them.
			const auto mode = reader.Read<uint8_t>();
			const bool oneInactiveValue = mode == 2 || mode == 4;
			const bool twoInactiveValues = mode == 5;
			const bool selectionMask = mode >= 3 && mode <= 5;
			const bool allStored = mode == 6 || !(tree.compression & compressionActiveMask);

			reader.ReadBytes((twoInactiveValues ? 2 : oneInactiveValue ? 1 : 0) * sizeof(float));  // Not affected by half precision.
			reader.ReadBytes(selectionMask ? activeMask.size() : 0);

			StoredValues values;
			values.count = allStored ? count : CountBits(activeMask);
			const size_t size = values.count * (tree.halfPrecision ? sizeof(uint16_t) : sizeof(float));

			if (!(tree.compression & (compressionZip | compressionBlosc)))
			{
				values.data = reader.ReadBytes(size);
				return values;
			}

			// Special case in the format, this doesn't even have a size.
			if (tree.halfPrecision && values.count == 0)
			{
				return values;
			}

			// Blocks that didn't get any smaller aren't compressed, which is stored as a negative size.
			const auto storedSize = reader.Read<int64_t>();
			values.compressed = storedSize > 0;
			if (values.compressed)
			{
				values.data = reader.ReadBytes(static_cast<uint64_t>(storedSize));
			}

			else if (storedSize == -static_cast<int64_t>(size))
			{
				values.data = reader.ReadBytes(size);
			}

			else
			{
				reader.Seek(-1);  // Damaged.
			}

			return values;
		}

		// Returns false if the data is damaged.
		bool DecompressValues(const StoredValues& values, const Tree& tree, std::span<const uint8_t> activeMask, float* output)
		{
			const auto count = static_cast<uint32_t>(activeMask.size() * 8);
			std::fill_n(output, count, 0.f);

			if (values.count == 0)
			{
				return true;
			}

			const size_t valueSize = tree.halfPrecision ? sizeof(uint16_t) : sizeof(float);
			const size_t size = values.count * valueSize;
			const auto* source = values.data.data();

			if (values.compressed)
			{
				thread_local std::vector<uint8_t> decompressed;
				decompressed.resize(size);

				if (tree.compression & compressionBlosc)
				{
					if (!Blosc::Decompress(values.data, decompressed))
					{
						return false;
					}
				}

				else if (values.data.size() > std::numeric_limits<int>::max() ||
					stbi_zlib_decode_buffer(reinterpret_cast<char*>(decompressed.data()), static_cast<int>(size),
						reinterpret_cast<const char*>(values.data.data()), static_cast<int>(values.data.size())) != static_cast<int>(size))
				{
					return false;
				}

				source = decompressed.data();
			}

			const bool allStored = values.count == count;
			uint32_t stored = 0;
			for (uint32_t i = 0; i < count; ++i)
			{
				if (!IsBitSet(activeMask.data(), i))
				{
					continue;
				}

				const auto* value = source + (allStored ? i : stored) * valueSize;
				++stored;

				if (tree.halfPrecision)
				{
					uint16_t half;
					std::memcpy(&half, value, sizeof(half));
					output[i] = SanitizeDensity(PackedVector::XMConvertHalfToFloat(half));
				}

				else
				{
					float density;
					std::memcpy(&density, value, sizeof(density));
					output[i] = SanitizeDensity(density);
				}
			}

			return true;
		}

		// Reads an upper or lower node, and everything below it. The values of leaves are stored separately.
		bool ReadNode(VdbReader& reader, Tree& tree, XMINT3 origin, int32_t sizeLog2, int32_t childSize)
		{
			const uint32_t childCount = 1u << (3 * sizeLog2);
			const auto childMask = reader.ReadBytes(childCount / 8);
			const auto activeMask = reader.ReadBytes(childCount / 8);
			if (!reader.Valid())
			{
				return false;
			}

			const auto storedValues = ReadValues(reader, tree, activeMask);
			std::vector<float> values(childCount);
			if (!reader.Valid() || !DecompressValues(storedValues, tree, activeMask, values.data()))
			{
				return false;
			}

			for (uint32_t i = 0; i < childCount; ++i)
			{
				const int32_t axisMask = (1 << sizeLog2) - 1;
				const XMINT3 childOrigin = {
					origin.x + static_cast<int32_t>(i >> (2 * sizeLog2)) * childSize,
					origin.y + (static_cast<int32_t>(i >> sizeLog2) & axisMask) * childSize,
					origin.z + (static_cast<int32_t>(i) & axisMask) * childSize
				};

				if (!IsBitSet(childMask.data(), i))
				{
					if (IsBitSet(activeMask.data(), i))
					{
						tree.tiles.emplace_back(childOrigin, childSize, values[i]);
					}
				}

				else if (childSize == VdbGrid::leafSize)
				{
					const auto leafMask = reader.ReadBytes(leafMaskSize);
					if (!reader.Valid())
					{
						return false;
					}

					tree.leaves.emplace_back(childOrigin, leafMask.data());
				}

				else if (!ReadNode(reader, tree, childOrigin, lowerLog2, VdbGrid::leafSize))
				{
					return false;
				}
			}

			return true;
		}

		bool ReadTree(VdbReader& reader, Tree& tree)
		{
			const auto tileCount = reader.Read<uint32_t>();
			const auto childCount = reader.Read<uint32_t>();

			const auto ReadOrigin = [&reader]()
			{
				const auto origin = reader.Read<XMINT3>();
				// Also makes sure that adding the size of the node can't overflow.
				if ((origin.x | origin.y | origin.z) & (upperNodeSize - 1))
				{
					reader.Seek(-1);  // Damaged.
				}

				return origin;
			};

			for (uint32_t i = 0; i < tileCount && reader.Valid(); ++i)
			{
				const auto origin = ReadOrigin();
				const auto density = SanitizeDensity(reader.Read<float>());
				if (reader.Read<uint8_t>() != 0)
				{
					tree.tiles.emplace_back(origin, upperNodeSize, density);
				}
			}

			for (uint32_t i = 0; i < childCount && reader.Valid(); ++i)
			{
				const auto origin = ReadOrigin();
				if (!reader.Valid() || !ReadNode(reader, tree, origin, upperLog2, lowerNodeSize))
				{
					return false;
				}
			}

			// The values of all leaves are at the end, in the same order.
			for (auto& leaf : tree.leaves)
			{
				const auto activeMask = reader.ReadBytes(leafMaskSize);
				if (!reader.Valid() || std::memcmp(activeMask.data(), leaf.activeMask, leafMaskSize) != 0)
				{
					return false;
				}

				leaf.values = ReadValues(reader, tree, activeMask);
			}

			return reader.Valid();
		}

		// Returns false if there aren't any active voxels.
		bool ComputeBounds(const Tree& tree, XMINT3& minimum, XMINT3& maximum)
		{
			constexpr auto lowest = std::numeric_limits<int32_t>::min();
			constexpr auto highest = std::numeric_limits<int32_t>::max();
			minimum = { highest, highest, highest };
			maximum = { lowest, lowest, lowest };

			const auto Grow = [&](int32_t x, int32_t y, int32_t z)
			{
				minimum = { std::min(minimum.x, x), std::min(minimum.y, y), std::min(minimum.z, z) };
				maximum = { std::max(maximum.x, x), std::max(maximum.y, y), std::max(maximum.z, z) };
			};

			for (const auto& tile : tree.tiles)
			{
				const int32_t last = tile.size - 1;
				Grow(tile.origin.x, tile.origin.y, tile.origin.z);
				Grow(tile.origin.x + last, tile.origin.y + last, tile.origin.z + last);
			}

			for (const auto& leaf : tree.leaves)
			{
				// Each byte is a row along Z, and 8 of them are a slice.
				uint8_t rows[3] = {};  // Which coordinates have at least one active voxel, for each axis.
				for (uint32_t i = 0; i < leafMaskSize; ++i)
				{
					if (leaf.activeMask[i] != 0)
					{
						rows[0] |= 1 << (i / 8);
						rows[1] |= 1 << (i % 8);
						rows[2] |= leaf.activeMask[i];
					}
				}

				if (rows[0] != 0)
				{
					Grow(leaf.origin.x + std::countr_zero(rows[0]), leaf.origin.y + std::countr_zero(rows[1]), leaf.origin.z + std::countr_zero(rows[2]));
					Grow(leaf.origin.x + std::bit_width(rows[0]) - 1, leaf.origin.y + std::bit_width(rows[1]) - 1, leaf.origin.z + std::bit_width(rows[2]) - 1);
				}
			}

			return minimum.x <= maximum.x;
		}

		// Where to find a grid in the file, and what's in it.
		struct GridEntry
		{
			std::string_view name;
			std::string_view type;
			bool halfPrecision;
			bool instance;  // Shares the tree of another grid.
			int64_t position;
		};

		// Continues at the next entry, which is after the contents of this grid.
		GridEntry ReadGridEntry(VdbReader& reader)
		{
			GridEntry entry;

			// Grids with the same name are numbered.
			entry.name = reader.ReadString();
			entry.name = entry.name.substr(0, entry.name.find('\x1e'));

			constexpr std::string_view halfSuffix = "_HalfFloat";
			entry.type = reader.ReadString();
			entry.halfPrecision = entry.type.ends_with(halfSuffix);
			if (entry.halfPrecision)
			{
				entry.type.remove_suffix(halfSuffix.size());
			}

			entry.instance = !reader.ReadString().empty();
			entry.position = reader.Read<int64_t>();
			reader.Read<int64_t>();  // Position of the leaf values.
			const auto end = reader.Read<int64_t>();
			reader.Seek(end >= reader.Position() ? end : -1);  // Going back would never end.

			return entry;
		}

		// Most programs call it density. Otherwise use the first grid of floats that isn't known to be something else.
		std::string_view FindDensityGrid(const std::vector<GridEntry>& grids)
		{
			constexpr std::string_view densityName = "density";
			constexpr std::string_view otherNames[] = {
				"temperature", "heat", "flame", "flames", "fuel", "v", "vel", "velocity",
				"vel_x", "vel_y", "vel_z", "vel.x", "vel.y", "vel.z", "velocity_x", "velocity_y", "velocity_z"
			};

			std::string_view fallback = densityName;
			for (const auto& grid : grids)
			{
				if (grid.name == densityName)
				{
					return densityName;
				}

				if (fallback == densityName && grid.type == floatGridType && std::ranges::find(otherNames, grid.name) == std::end(otherNames))
				{
					fallback = grid.name;
				}
			}

			return fallback;
		}

		// Reads a grid, starting at the compression flags.
		std::optional<VdbGrid> ReadGrid(VdbReader& reader, bool halfPrecision, const std::wstring& name)
		{
			Tree tree;
			tree.halfPrecision = halfPrecision;
			tree.compression = reader.Read<uint32_t>();

			if (ReadMetadata(reader) == "level set")
			{
				VGLogWarning(logAsset, "VDB grid '{}' is a level set, only fog volumes are supported.", name);
				return std::nullopt;
			}

			const auto voxelSize = ReadVoxelSize(reader);
			if (reader.Valid() && !voxelSize)
			{
				VGLogWarning(logAsset, "VDB grid '{}' has an unsupported transform.", name);
				return std::nullopt;
			}

			reader.Read<uint32_t>();  // Number of buffers, always 1.

			if (const auto background = reader.Read<float>(); reader.Valid() && background != 0.f)
			{
				VGLogWarning(logAsset, "VDB grid '{}' has a background of {}, only fog volumes with an empty background are supported.", name, background);
				return std::nullopt;
			}

			if (!reader.Valid() || !ReadTree(reader, tree))
			{
				VGLogWarning(logAsset, "VDB grid '{}' is damaged.", name);
				return std::nullopt;
			}

			XMINT3 maximum;
			VdbGrid grid;
			if (!ComputeBounds(tree, grid.minimum, maximum))
			{
				VGLogWarning(logAsset, "VDB grid '{}' is empty.", name);
				return std::nullopt;
			}

			const int64_t size[] = {
				static_cast<int64_t>(maximum.x) - grid.minimum.x + 1,
				static_cast<int64_t>(maximum.y) - grid.minimum.y + 1,
				static_cast<int64_t>(maximum.z) - grid.minimum.z + 1
			};

			if (std::max({ size[0], size[1], size[2] }) > std::numeric_limits<int32_t>::max())
			{
				VGLogWarning(logAsset, "VDB grid '{}' is damaged.", name);
				return std::nullopt;
			}

			grid.size = { static_cast<uint32_t>(size[0]), static_cast<uint32_t>(size[1]), static_cast<uint32_t>(size[2]) };
			grid.voxelSize = *voxelSize;

			grid.leaves.resize(tree.leaves.size());
			grid.densities.resize(tree.leaves.size() * VdbGrid::leafVoxels);

			struct LeafDensity
			{
				float highest;
				double sum;
				uint32_t count;  // Without the empty voxels.
			};

			std::vector<LeafDensity> leafDensities(tree.leaves.size());
			std::atomic<bool> valid = true;
			ParallelFor(tree.leaves.size(), [&](size_t i)
			{
				const auto& leaf = tree.leaves[i];
				grid.leaves[i] = leaf.origin;

				auto* densities = &grid.densities[i * VdbGrid::leafVoxels];
				if (!DecompressValues(leaf.values, tree, { leaf.activeMask, leafMaskSize }, densities))
				{
					valid = false;
				}

				LeafDensity leafDensity{};
				for (size_t j = 0; j < VdbGrid::leafVoxels; ++j)
				{
					leafDensity.highest = std::max(leafDensity.highest, densities[j]);
					leafDensity.sum += densities[j];
					leafDensity.count += densities[j] > 0.f;
				}

				leafDensities[i] = leafDensity;
			});

			if (!valid)
			{
				VGLogWarning(logAsset, "VDB grid '{}' is damaged.", name);
				return std::nullopt;
			}

			grid.tiles = std::move(tree.tiles);

			grid.highestDensity = 0.f;
			double sum = 0.0;
			double count = 0.0;
			for (const auto& density : leafDensities)
			{
				grid.highestDensity = std::max(grid.highestDensity, density.highest);
				sum += density.sum;
				count += density.count;
			}

			for (const auto& tile : grid.tiles)
			{
				if (tile.density > 0.f)
				{
					const double voxels = std::pow(static_cast<double>(tile.size), 3.0);
					grid.highestDensity = std::max(grid.highestDensity, tile.density);
					sum += tile.density * voxels;
					count += voxels;
				}
			}

			if (grid.highestDensity <= 0.f)
			{
				VGLogWarning(logAsset, "VDB grid '{}' has no density in it.", name);
				return std::nullopt;
			}

			grid.averageDensity = static_cast<float>(sum / count);

			return grid;
		}
	}

	std::optional<VdbGrid> LoadVdbGrid(std::span<const uint8_t> file, std::string_view name)
	{
		VGScopedCPUStat("Load VDB Grid");

		VdbReader reader{ file };

		if (reader.Read<int64_t>() != vdbMagic)
		{
			VGLogWarning(logAsset, "Not a VDB file.");
			return std::nullopt;
		}

		const auto version = reader.Read<uint32_t>();
		if (version < minimumVersion)
		{
			VGLogWarning(logAsset, "The VDB file has version {}, but only {} and newer are supported.", version, minimumVersion);
			return std::nullopt;
		}

		if (version > newestVersion)
		{
			VGLogWarning(logAsset, "The VDB file has version {}, which is newer than expected. It might not load correctly.", version);
		}

		reader.ReadBytes(2 * sizeof(uint32_t));  // Version of the library.
		const bool hasOffsets = reader.Read<uint8_t>() != 0;
		reader.ReadBytes(36);  // Unique identifier.
		ReadMetadata(reader);

		if (reader.Valid() && !hasOffsets)
		{
			VGLogWarning(logAsset, "The VDB file has no grid offsets, which isn't supported.");
			return std::nullopt;
		}

		std::vector<GridEntry> grids;
		const auto gridCount = reader.Read<uint32_t>();
		for (uint32_t i = 0; i < gridCount && reader.Valid(); ++i)
		{
			grids.emplace_back(ReadGridEntry(reader));
		}

		if (!reader.Valid())
		{
			VGLogWarning(logAsset, "The VDB file is damaged.");
			return std::nullopt;
		}

		if (name.empty())
		{
			name = FindDensityGrid(grids);
		}

		const auto wideName = Str2WideStr(std::string{ name });
		const GridEntry* grid = nullptr;
		std::wstring otherNames;
		for (const auto& entry : grids)
		{
			if (entry.name != name)
			{
				otherNames += (otherNames.empty() ? VGText("") : VGText(", ")) + Str2WideStr(std::string{ entry.name });
			}

			else if (!grid)
			{
				grid = &entry;
			}

			else
			{
				VGLogWarning(logAsset, "The VDB file has several grids called '{}', only the first one is used.", wideName);
				break;
			}
		}

		if (!grid)
		{
			VGLogWarning(logAsset, "The VDB file has no grid called '{}', only: {}.", wideName, otherNames);
			return std::nullopt;
		}

		if (grid->type != floatGridType)
		{
			VGLogWarning(logAsset, "VDB grid '{}' has the type '{}', only floats are supported.", wideName, Str2WideStr(std::string{ grid->type }));
			return std::nullopt;
		}

		if (grid->instance)
		{
			VGLogWarning(logAsset, "VDB grid '{}' is an instance of another grid, which isn't supported.", wideName);
			return std::nullopt;
		}

		reader.Seek(grid->position);
		return ReadGrid(reader, grid->halfPrecision, wideName);
	}
}
