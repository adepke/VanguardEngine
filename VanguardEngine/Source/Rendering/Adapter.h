// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>

#include <Core/Windows/DirectX12Minimal.h>

// Physical video memory, in bytes.
struct VideoMemoryInfo
{
	uint64_t usage = 0;  // How much this process is currently using.
	uint64_t budget = 0;  // How much the OS allows this process to use before it starts paging. Changes over time.
	uint64_t capacity = 0;  // Total dedicated memory on the adapter.
};

class Adapter
{
private:
	ResourcePtr<IDXGIAdapter3> adapterResource;
	uint64_t videoMemoryCapacity = 0;

public:
	auto* Native() const noexcept { return adapterResource.Get(); }

	void Initialize(ResourcePtr<IDXGIFactory7>& factory, D3D_FEATURE_LEVEL featureLevel, bool software);

	VideoMemoryInfo QueryVideoMemory() const;
};