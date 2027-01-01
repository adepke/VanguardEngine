// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <lz4.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Blosc
{
	// Decompresses a chunk of Blosc 1 data, which is a small container around LZ4. Only supports what OpenVDB writes: LZ4 with
	// optional byte shuffling. The target must have the exact size of the decompressed data. Returns false if the chunk is
	// invalid, but there's no checksum, so damaged data isn't always detected. Thread safe.
	inline bool Decompress(std::span<const uint8_t> source, std::span<uint8_t> target)
	{
		constexpr size_t headerSize = 16;
		constexpr uint8_t flagShuffle = 1 << 0;
		constexpr uint8_t flagStored = 1 << 1;
		constexpr uint8_t flagsUnsupported = (1 << 2) | (1 << 3);  // Bit shuffling and delta encoding.
		constexpr uint8_t flagNoSplit = 1 << 4;
		constexpr uint8_t codecLZ4 = 1;  // In the upper 3 bits of the flags.

		const auto read = [&](size_t offset) -> size_t
		{
			uint32_t value;
			std::memcpy(&value, source.data() + offset, sizeof(value));
			return value;
		};

		if (source.size() < headerSize)
		{
			return false;
		}

		const uint8_t flags = source[2];
		const size_t typeSize = source[3];
		const size_t blockSize = read(8);
		if (source[0] != 2 || read(4) != target.size() || read(12) != source.size())
		{
			return false;
		}

		if (target.empty())
		{
			return true;
		}

		if (flags & flagStored)
		{
			if (source.size() != headerSize + target.size())
			{
				return false;
			}

			std::memcpy(target.data(), source.data() + headerSize, target.size());
			return true;
		}

		if (source[1] != 1 || (flags & flagsUnsupported) || flags >> 5 != codecLZ4 || typeSize == 0 || blockSize == 0 || blockSize > target.size())
		{
			return false;
		}

		// The header is followed by the offset of each block.
		const size_t blockCount = (target.size() + blockSize - 1) / blockSize;
		if (blockCount > (source.size() - headerSize) / sizeof(uint32_t))
		{
			return false;
		}

		const bool shuffled = (flags & flagShuffle) && typeSize > 1;
		thread_local std::vector<uint8_t> scratch;
		scratch.resize(shuffled ? blockSize : 0);

		for (size_t block = 0; block < blockCount; ++block)
		{
			const auto output = target.subspan(block * blockSize, std::min(blockSize, target.size() - block * blockSize));
			auto* decompressed = shuffled ? scratch.data() : output.data();

			// Blocks are usually split into one stream for each byte of the type.
			const bool split = !(flags & flagNoSplit) && typeSize <= 16 && output.size() / typeSize >= 128 && output.size() == blockSize;
			const size_t streamCount = split ? typeSize : 1;
			const size_t streamSize = output.size() / streamCount;
			if (streamSize * streamCount != output.size())
			{
				return false;
			}

			size_t offset = read(headerSize + block * sizeof(uint32_t));
			for (size_t stream = 0; stream < streamCount; ++stream)
			{
				if (offset > source.size() - sizeof(uint32_t))
				{
					return false;
				}

				const size_t compressedSize = read(offset);
				offset += sizeof(uint32_t);
				if (compressedSize > source.size() - offset)
				{
					return false;
				}

				const auto* input = source.data() + offset;
				auto* streamOutput = decompressed + stream * streamSize;
				if (compressedSize == streamSize)
				{
					std::memcpy(streamOutput, input, streamSize);  // Couldn't be compressed.
				}

				else if (LZ4_decompress_safe(reinterpret_cast<const char*>(input), reinterpret_cast<char*>(streamOutput),
					static_cast<int>(compressedSize), static_cast<int>(streamSize)) != static_cast<int>(streamSize))
				{
					return false;
				}

				offset += compressedSize;
			}

			if (shuffled)
			{
				// All of the first bytes are stored together, then all of the second bytes, and so on.
				const size_t elements = output.size() / typeSize;
				for (size_t i = 0; i < elements; ++i)
				{
					for (size_t j = 0; j < typeSize; ++j)
					{
						output[i * typeSize + j] = decompressed[j * elements + i];
					}
				}

				const size_t remainder = output.size() % typeSize;
				std::memcpy(output.data() + output.size() - remainder, decompressed + output.size() - remainder, remainder);
			}
		}

		return true;
	}
}
