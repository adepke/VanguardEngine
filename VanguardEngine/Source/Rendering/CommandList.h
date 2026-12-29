// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>

#include <Core/Windows/DirectX12Minimal.h>

#include <cstring>

class RenderDevice;
class RenderGraph;
class PipelineState;
class RenderPipelineLayout;
class DescriptorAllocator;
struct PipelineStateReflection;
struct BufferComponent;
struct TextureComponent;

class CommandList
{
protected:
	ResourcePtr<ID3D12CommandAllocator> allocator;  // #TODO: Potentially share allocators? Something to look into in the future.
	ResourcePtr<ID3D12GraphicsCommandList5> list;
	RenderDevice* device = nullptr;
	RenderGraph* graph = nullptr;
	size_t passIndex;
	D3D12_COMMAND_LIST_TYPE commandType;

	// Stateful tracking of the bound pipeline.
	const PipelineState* boundPipeline = nullptr;

	std::vector<D3D12_RESOURCE_BARRIER> pendingBarriers;

private:
	void TransitionBarrierInternal(ID3D12Resource* resource, D3D12_RESOURCE_STATES oldState, D3D12_RESOURCE_STATES newState);
	void BindResourceInternal(const std::string& bindName, BufferHandle handle, size_t offset, bool optional);

public:
	auto* Native() const noexcept { return list.Get(); }
	auto Type() const noexcept { return commandType; }

	void Create(RenderDevice* inDevice, D3D12_COMMAND_LIST_TYPE type);
	// Prepare only needs to happen for lists used in render passes.
	void Prepare(RenderGraph* inGraph, size_t pass);
	void SetName(std::wstring_view name);

	// #TODO: Support split barriers.
	void TransitionBarrier(BufferHandle resource, D3D12_RESOURCE_STATES state);
	void TransitionBarrier(TextureHandle resource, D3D12_RESOURCE_STATES state);
	void UAVBarrier(BufferHandle resource);
	void UAVBarrier(TextureHandle resource);

	// Batch submits all pending barriers to the driver.
	void FlushBarriers();

	void BindPipelineState(const PipelineState& state);
	void BindPipeline(const RenderPipelineLayout& layout);
	// False if the bound pipeline failed to compile. Work submitted with it is silently dropped.
	bool HasValidPipeline() const;
	void BindDescriptorAllocator(DescriptorAllocator& allocator, bool visibleHeap = true);
	void BindConstants(const std::string& bindName, const std::vector<uint32_t>& data, size_t offset = 0);
	template <typename T>
	void BindConstants(const std::string& bindName, const T& data, size_t offset = 0);
	void BindResource(const std::string& bindName, BufferHandle handle, size_t offset = 0);
	void BindResourceOptional(const std::string& bindName, BufferHandle handle, size_t offset = 0);
	void BindResourceTable(const std::string& bindName, D3D12_GPU_DESCRIPTOR_HANDLE descriptor);

	// Wrap the native API to handle null pipelines.
	void Dispatch(uint32_t x, uint32_t y, uint32_t z);
	void DrawFullscreenQuad();
	void DrawInstanced(uint32_t verticesPerInstance, uint32_t instanceCount, uint32_t vertexStart, uint32_t instanceStart);
	void ExecuteIndirect(ResourcePtr<ID3D12CommandSignature>& commandSignature, uint32_t maxCommands,
		BufferComponent& argumentBuffer, uint64_t argumentBufferOffset, BufferComponent* countBuffer,
		uint64_t countBufferOffset);

	void Copy(BufferHandle destination, BufferHandle source);
	void Copy(TextureHandle destination, TextureHandle source);

	void BuildAccelerationStructure(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC& description);

	HRESULT Close();
	HRESULT Reset();
};

template <typename T>
inline void CommandList::BindConstants(const std::string& bindName, const T& data, size_t offset)
{
	std::vector<uint32_t> constants;
	constants.resize(sizeof(T) / sizeof(uint32_t));
	std::memcpy(constants.data(), &data, constants.size() * sizeof(uint32_t));

	BindConstants(bindName, constants, offset);
}

inline void CommandList::BindResource(const std::string& bindName, BufferHandle handle, size_t offset)
{
	BindResourceInternal(bindName, handle, offset, false);
}

inline void CommandList::BindResourceOptional(const std::string& bindName, BufferHandle handle, size_t offset)
{
	BindResourceInternal(bindName, handle, offset, true);
}