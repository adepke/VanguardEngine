// Copyright (c) 2019-2022 Andrew Depke

#include <Asset/TextureLoader.h>
#include <Core/Config.h>
#include <Rendering/Device.h>
#include <Rendering/Resource.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image_resize.h>
#include <bc7enc.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>

namespace AssetLoader
{
	namespace
	{
		// Increment this whenever the output changes, such as the encoder, its settings, or mip generation. Invalidates all
		// existing cache files.
		constexpr uint32_t cacheVersion = 1;
		constexpr uint32_t cacheMagic = 0x43544756;  // "VGTC"

		constexpr uint32_t maxTextureSize = 16384;  // D3D12 limit.
		constexpr uint32_t blockSize = 4;
		constexpr size_t blockBytes = 16;

		// See: https://learn.microsoft.com/en-us/windows/win32/direct3ddds/dx-graphics-dds-pguide
		struct DDSHeader
		{
			uint32_t magic = 0x20534444;  // "DDS "
			uint32_t size = 124;
			uint32_t flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000;  // Caps, height, width, pixel format, mip count, linear size.
			uint32_t height = 0;
			uint32_t width = 0;
			uint32_t linearSize = 0;  // Size of the top mip.
			uint32_t depth = 1;
			uint32_t mipLevels = 0;

			// This part of the header is unused by the DDS format, so store our own data.
			uint32_t cacheMagic = AssetLoader::cacheMagic;
			uint32_t cacheVersion = AssetLoader::cacheVersion;
			uint32_t sourceSizeLow = 0;
			uint32_t sourceSizeHigh = 0;
			uint32_t reserved[7] = {};

			uint32_t formatSize = 32;
			uint32_t formatFlags = 0x4;  // Four character code.
			uint32_t formatCode = 0x30315844;  // "DX10"
			uint32_t formatUnused[5] = {};
			uint32_t caps = 0x8 | 0x1000 | 0x400000;  // Complex, texture, mipmap.
			uint32_t capsUnused[4] = {};

			// DX10 extension.
			uint32_t format = DXGI_FORMAT_UNKNOWN;
			uint32_t dimension = 3;  // 2D texture.
			uint32_t miscFlags = 0;
			uint32_t arraySize = 1;
			uint32_t miscFlags2 = 0;
		};

		static_assert(sizeof(DDSHeader) == 4 + 124 + 20);

		constexpr DXGI_FORMAT GetFormat(bool sRGB, bool compressed)
		{
			if (compressed)
			{
				return sRGB ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
			}

			return sRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
		}

		constexpr uint32_t GetMipLevels(uint32_t width, uint32_t height)
		{
			return std::bit_width(std::max(width, height));
		}

		constexpr size_t GetMipSize(uint32_t width, uint32_t height, bool compressed)
		{
			if (compressed)
			{
				return ((width + blockSize - 1) / blockSize) * (size_t)((height + blockSize - 1) / blockSize) * blockBytes;
			}

			return (size_t)width * height * 4;
		}

		constexpr size_t GetTextureSize(uint32_t width, uint32_t height, uint32_t mipLevels, bool compressed)
		{
			size_t bytes = 0;
			for (uint32_t i = 0; i < mipLevels; ++i)
			{
				bytes += GetMipSize(std::max(width >> i, 1u), std::max(height >> i, 1u), compressed);
			}

			return bytes;
		}

		bool Resize(const uint8_t* source, uint32_t sourceWidth, uint32_t sourceHeight, uint8_t* destination, uint32_t width, uint32_t height, bool sRGB, stbir_filter filter)
		{
			// The premultiplied flag is just used to prevent weighting the color by alpha.
			return stbir_resize_uint8_generic(source, sourceWidth, sourceHeight, 0, destination, width, height, 0, 4, 3, STBIR_FLAG_ALPHA_PREMULTIPLIED,
				STBIR_EDGE_WRAP, filter, sRGB ? STBIR_COLORSPACE_SRGB : STBIR_COLORSPACE_LINEAR, nullptr) != 0;
		}

		void CompressMip(const uint8_t* source, uint32_t width, uint32_t height, uint8_t* destination)
		{
			static std::once_flag initialized;
			std::call_once(initialized, bc7enc_compress_block_init);

			bc7enc_compress_block_params params;
			bc7enc_compress_block_params_init(&params);
			// Weight all channels equally, since not all textures are colors.
			bc7enc_compress_block_params_init_linear_weights(&params);
			// Nearly the same quality as the maximum of 64, but much faster.
			params.m_max_partitions = 16;

			for (uint32_t blockY = 0; blockY < height; blockY += blockSize)
			{
				for (uint32_t blockX = 0; blockX < width; blockX += blockSize)
				{
					uint8_t pixels[blockSize * blockSize * 4];

					// Repeat the edge pixels for mips that don't fill the entire block.
					for (uint32_t y = 0; y < blockSize; ++y)
					{
						for (uint32_t x = 0; x < blockSize; ++x)
						{
							const size_t sourceX = std::min(blockX + x, width - 1);
							const size_t sourceY = std::min(blockY + y, height - 1);
							std::memcpy(pixels + (y * blockSize + x) * 4, source + (sourceY * width + sourceX) * 4, 4);
						}
					}

					bc7enc_compress_block(destination, pixels, &params);
					destination += blockBytes;
				}
			}
		}

		// Decodes an image and builds a full mip chain.
		std::optional<TextureData> DecodeTexture(std::span<const uint8_t> source, bool sRGB)
		{
			VGScopedCPUStat("Decode Texture");

			int sourceWidth = 0;
			int sourceHeight = 0;
			int sourceChannels = 0;
			std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> decoded{
				stbi_load_from_memory(source.data(), (int)source.size(), &sourceWidth, &sourceHeight, &sourceChannels, STBI_rgb_alpha), stbi_image_free };

			if (!decoded || sourceWidth <= 0 || sourceHeight <= 0 || sourceWidth > maxTextureSize || sourceHeight > maxTextureSize)
			{
				return std::nullopt;
			}

			TextureData result;
			result.width = (sourceWidth + blockSize - 1) / blockSize * blockSize;
			result.height = (sourceHeight + blockSize - 1) / blockSize * blockSize;
			result.mipLevels = GetMipLevels(result.width, result.height);
			result.format = GetFormat(sRGB, false);
			result.data.resize(GetTextureSize(result.width, result.height, result.mipLevels, false));

			uint8_t* mip = result.data.data();
			if (result.width == sourceWidth && result.height == sourceHeight)
			{
				std::memcpy(mip, decoded.get(), GetMipSize(result.width, result.height, false));
			}

			else if (!Resize(decoded.get(), sourceWidth, sourceHeight, mip, result.width, result.height, sRGB, STBIR_FILTER_DEFAULT))
			{
				return std::nullopt;
			}

			decoded.reset();  // Many of these run at once, so keep the memory usage down.

			for (uint32_t i = 1; i < result.mipLevels; ++i)
			{
				const auto previousWidth = std::max(result.width >> (i - 1), 1u);
				const auto previousHeight = std::max(result.height >> (i - 1), 1u);
				uint8_t* nextMip = mip + GetMipSize(previousWidth, previousHeight, false);

				if (!Resize(mip, previousWidth, previousHeight, nextMip, std::max(result.width >> i, 1u), std::max(result.height >> i, 1u), sRGB, STBIR_FILTER_BOX))
				{
					return std::nullopt;
				}

				mip = nextMip;
			}

			return result;
		}

		TextureData CompressTexture(const TextureData& source, bool sRGB)
		{
			VGScopedCPUStat("Compress Texture");

			TextureData result{
				.width = source.width,
				.height = source.height,
				.mipLevels = source.mipLevels,
				.format = GetFormat(sRGB, true)
			};
			result.data.resize(GetTextureSize(result.width, result.height, result.mipLevels, true));

			const uint8_t* sourceMip = source.data.data();
			uint8_t* mip = result.data.data();
			for (uint32_t i = 0; i < result.mipLevels; ++i)
			{
				const auto width = std::max(result.width >> i, 1u);
				const auto height = std::max(result.height >> i, 1u);

				CompressMip(sourceMip, width, height, mip);

				sourceMip += GetMipSize(width, height, false);
				mip += GetMipSize(width, height, true);
			}

			return result;
		}

		std::filesystem::path GetTextureCachePath(std::span<const uint8_t> source, bool sRGB)
		{
			// 64 bit FNV-1a.
			uint64_t hash = 0xcbf29ce484222325;
			for (const auto byte : source)
			{
				hash = (hash ^ byte) * 0x100000001b3;
			}

			return Config::cachePath / "Textures" / std::format("{:016x}_{}.dds", hash, sRGB ? "srgb" : "linear");
		}

		// Returns nothing if the file doesn't exist, is incomplete, or was written by a different version of the loader. Doesn't
		// verify the contents of the texture itself.
		std::optional<TextureData> ReadTextureCache(const std::filesystem::path& path, size_t sourceSize, bool sRGB)
		{
			std::ifstream file{ path, std::ios::binary | std::ios::ate };
			if (!file)
			{
				return std::nullopt;
			}

			const auto fileSize = (size_t)file.tellg();
			file.seekg(0);

			DDSHeader header;
			if (!file.read((char*)&header, sizeof(header)))
			{
				return std::nullopt;
			}

			const DDSHeader expected;
			if (header.magic != expected.magic || header.cacheMagic != expected.cacheMagic || header.cacheVersion != expected.cacheVersion ||
				header.sourceSizeLow != (uint32_t)sourceSize || header.sourceSizeHigh != (uint32_t)((uint64_t)sourceSize >> 32) ||
				header.format != GetFormat(sRGB, true) ||
				header.width == 0 || header.width > maxTextureSize || header.width % blockSize != 0 ||
				header.height == 0 || header.height > maxTextureSize || header.height % blockSize != 0 ||
				header.mipLevels != GetMipLevels(header.width, header.height))
			{
				return std::nullopt;
			}

			const auto dataSize = GetTextureSize(header.width, header.height, header.mipLevels, true);
			if (fileSize != sizeof(header) + dataSize)
			{
				return std::nullopt;
			}

			TextureData result{
				.width = header.width,
				.height = header.height,
				.mipLevels = header.mipLevels,
				.format = (DXGI_FORMAT)header.format
			};
			result.data.resize(dataSize);
			if (!file.read((char*)result.data.data(), dataSize))
			{
				return std::nullopt;
			}

			return result;
		}

		// Returns true if successful.
		bool WriteTextureCache(const std::filesystem::path& path, size_t sourceSize, const TextureData& texture)
		{
			std::error_code error;
			std::filesystem::create_directories(path.parent_path(), error);

			DDSHeader header;
			header.width = texture.width;
			header.height = texture.height;
			header.linearSize = (uint32_t)GetMipSize(texture.width, texture.height, true);
			header.mipLevels = texture.mipLevels;
			header.sourceSizeLow = (uint32_t)sourceSize;
			header.sourceSizeHigh = (uint32_t)((uint64_t)sourceSize >> 32);
			header.format = texture.format;

			// Write to a temporary file and then rename it, so that a partially written file is never visible. The name needs to
			// be unique, since other threads and engine instances can write the same texture.
			static std::atomic<uint32_t> counter = 0;
			auto temporaryPath = path;
			temporaryPath += std::format(".{}.{}.tmp", GetCurrentProcessId(), counter++);

			std::ofstream file{ temporaryPath, std::ios::binary | std::ios::trunc };
			file.write((const char*)&header, sizeof(header));
			file.write((const char*)texture.data.data(), texture.data.size());
			file.close();

			if (file)
			{
				std::filesystem::rename(temporaryPath, path, error);
				if (!error)
				{
					return true;
				}
			}

			std::filesystem::remove(temporaryPath, error);

			return false;
		}
	}

	std::optional<TextureData> LoadTextureData(std::span<const uint8_t> source, bool sRGB, bool compress)
	{
		VGScopedCPUStat("Load Texture Data");

		// Decoding is fast enough to not need caching.
		if (!compress)
		{
			return DecodeTexture(source, sRGB);
		}

		const auto cachePath = GetTextureCachePath(source, sRGB);
		if (auto cached = ReadTextureCache(cachePath, source.size(), sRGB))
		{
			return cached;
		}

		const auto decoded = DecodeTexture(source, sRGB);
		if (!decoded)
		{
			return std::nullopt;
		}

		auto result = CompressTexture(*decoded, sRGB);
		if (!WriteTextureCache(cachePath, source.size(), result))
		{
			VGLogWarning(logAsset, "Failed to write texture cache file '{}'.", cachePath.generic_wstring());
		}

		return result;
	}

	TextureHandle LoadTextureFile(RenderDevice& device, std::filesystem::path path, bool sRGB)
	{
		VGScopedCPUStat("Load Texture File");

		int pixelsX;
		int pixelsY;
		int componentsPerPixel;

		unsigned char* data = nullptr;

		{
			VGScopedCPUStat("STB Load");

			data = stbi_load(path.generic_string().c_str(), &pixelsX, &pixelsY, &componentsPerPixel, STBI_rgb_alpha);
		}

		if (!data)
		{
			VGLogError(logAsset, "Failed to load texture at '{}'.", path.generic_wstring());
			return {};
		}

		std::vector<uint8_t> dataResource;

		{
			VGScopedCPUStat("Copy");

			dataResource.resize(static_cast<size_t>(pixelsX) * static_cast<size_t>(pixelsY) * static_cast<size_t>(STBI_rgb_alpha));

			std::memcpy(dataResource.data(), data, dataResource.size());

			STBI_FREE(data);
		}

		TextureDescription description{};
		description.bindFlags = BindFlag::ShaderResource;
		description.accessFlags = AccessFlag::CPUWrite;
		description.width = pixelsX;
		description.height = pixelsY;
		description.format = sRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;

		// #TODO: Derive name from asset name + texture type.
		auto textureResource = device.GetResourceManager().Create(description, VGText("Asset texture"));

		device.GetResourceManager().Write(textureResource, dataResource);

		device.GetDirectList().TransitionBarrier(textureResource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

		return textureResource;
	}
}
