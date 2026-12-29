// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/ResourceHandle.h>

#include <filesystem>
#include <vector>
#include <cstdint>

class RenderDevice;
class CommandList;

// Utilities for CPU readback of a GPU texture.
namespace TextureCapture
{
	struct PendingReadback
	{
		BufferHandle buffer;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t rowPitch = 0;  // GPU row pitch of the readback buffer (>= width * texel size, 256-aligned).
		bool valid = false;
	};

	// Enqueues a texture into a readback buffer. One of the resolve functions must be called after the GPU executed the list.
	PendingReadback Enqueue(RenderDevice& device, CommandList& list, TextureHandle source);

	// Does a full GPU sync and resolves the readback of an RGBA8 texture into tight packed PNG bytes.
	std::vector<uint8_t> Resolve(RenderDevice& device, PendingReadback& pending);

	// Does a full GPU sync and resolves the readback of an RGBA16F texture into PFM bytes. This is a simple image format that
	// stores 32-bit floats, so nothing is lost.
	std::vector<uint8_t> ResolvePfm(RenderDevice& device, PendingReadback& pending);

	// Writes resolved bytes to a file.
	bool WriteImageFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes);
}
