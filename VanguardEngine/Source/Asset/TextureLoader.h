// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/ResourceHandle.h>

#include <dxgiformat.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

class RenderDevice;

namespace AssetLoader
{
	// A texture that's ready to upload to the GPU.
	struct TextureData
	{
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t mipLevels = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		std::vector<uint8_t> data;  // All mips from largest to smallest, tightly packed.
	};

	// Loads an encoded image (PNG, JPG, etc.) from memory with a full mip chain, optionally compressed to BC7. Compressed
	// textures are cached on disk, so this is only slow the first time. The size is rounded up to a multiple of 4, as required
	// by block compression. Returns nothing if the image can't be decoded. Thread safe.
	std::optional<TextureData> LoadTextureData(std::span<const uint8_t> source, bool sRGB, bool compress);

	// Loads an image file and uploads it to the GPU as is, without mips or compression.
	TextureHandle LoadTextureFile(RenderDevice& device, std::filesystem::path path, bool sRGB);
}
