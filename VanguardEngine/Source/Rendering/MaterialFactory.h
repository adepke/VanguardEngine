// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>

#include <vector>

class RenderDevice;

class MaterialFactory
{
public:
	BufferHandle materialBuffer;

private:
	size_t count = 0;
	size_t capacity = 0;
	size_t pending = 0;  // Materials in the load queue.
	uint32_t version = 0;
	// CPU copy of the flags of each material. The material table only exists on the GPU, but building the TLAS on the CPU needs to know
	// which materials are alpha tested.
	std::vector<uint32_t> flags;

public:
	MaterialFactory(RenderDevice* device, size_t maxMaterials);

	size_t Create();
	void MarkLoaded(size_t index, uint32_t materialFlags);
	size_t GetPendingCount() const { return pending; }
	uint32_t GetFlags(size_t index) const { return index < flags.size() ? flags[index] : 0; }  // 0 until the material is loaded.
	uint32_t GetVersion() const { return version; }  // Changes when any material does.
};
