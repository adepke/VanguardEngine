// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/ResourceManager.h>
#include <Rendering/Device.h>
#include <Utility/AlignedSize.h>
#include <Rendering/ResourceFormat.h>
#include <Core/Config.h>
#include <Utility/Math.h>

#include <D3D12MemAlloc.h>

#include <cstring>
#include <algorithm>
#include <cmath>

size_t ResourceManager::ComputeBufferWidth(const BufferDescription& description) const
{
	return description.size * (description.stride > 0 ? description.stride : GetResourceFormatSize(*description.format) / 8);
}

void ResourceManager::CreateResourceViews(BufferComponent& target)
{
	VGScopedCPUStat("Create Buffer Views");

	if (target.description.bindFlags & BindFlag::ConstantBuffer)
	{
		target.CBV = device->AllocateDescriptor(DescriptorType::Default);

		D3D12_CONSTANT_BUFFER_VIEW_DESC viewDesc{};
		viewDesc.BufferLocation = target.Native()->GetGPUVirtualAddress();
		viewDesc.SizeInBytes = static_cast<UINT>(AlignedSize(ComputeBufferWidth(target.description), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT));  // Constant buffers require alignment.

		device->Native()->CreateConstantBufferView(&viewDesc, *target.CBV);
	}

	if (target.description.bindFlags & BindFlag::AccelerationStructure)
	{
		target.SRV = device->AllocateDescriptor(DescriptorType::Default);

		D3D12_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = DXGI_FORMAT_UNKNOWN;
		viewDesc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
		viewDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		viewDesc.RaytracingAccelerationStructure.Location = target.Native()->GetGPUVirtualAddress();

		device->Native()->CreateShaderResourceView(nullptr, &viewDesc, *target.SRV);
	}

	if (target.description.bindFlags & BindFlag::ShaderResource)
	{
		target.SRV = device->AllocateDescriptor(DescriptorType::Default);

		D3D12_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = target.description.format ? *target.description.format : DXGI_FORMAT_UNKNOWN;  // Structured buffers don't have a format.
		viewDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
		viewDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		viewDesc.Buffer.FirstElement = 0;
		viewDesc.Buffer.NumElements = static_cast<UINT>(target.description.size);
		viewDesc.Buffer.StructureByteStride = !target.description.format || *target.description.format == DXGI_FORMAT_UNKNOWN ? static_cast<UINT>(target.description.stride) : 0;  // Structured buffers must have a stride.
		viewDesc.Buffer.Flags = target.description.format == DXGI_FORMAT_R32_TYPELESS ? D3D12_BUFFER_SRV_FLAG_RAW : D3D12_BUFFER_SRV_FLAG_NONE;  // Byte address buffers (32 bit typeless) need the raw flag.

		device->Native()->CreateShaderResourceView(target.Native(), &viewDesc, *target.SRV);
	}

	if (target.description.bindFlags & BindFlag::UnorderedAccess)
	{
		target.UAV = device->AllocateDescriptor(DescriptorType::Default);

		D3D12_UNORDERED_ACCESS_VIEW_DESC viewDesc{};
		viewDesc.Format = target.description.format ? *target.description.format : DXGI_FORMAT_UNKNOWN;  // Structured buffers don't have a format.
		viewDesc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
		viewDesc.Buffer.FirstElement = 0;
		viewDesc.Buffer.NumElements = static_cast<UINT>(target.description.size);
		viewDesc.Buffer.StructureByteStride = !target.description.format || *target.description.format == DXGI_FORMAT_UNKNOWN ? static_cast<UINT>(target.description.stride) : 0;  // Structured buffers must have a stride.
		viewDesc.Buffer.CounterOffsetInBytes = 0;
		viewDesc.Buffer.Flags = target.description.format == DXGI_FORMAT_R32_TYPELESS ? D3D12_BUFFER_UAV_FLAG_RAW : D3D12_BUFFER_UAV_FLAG_NONE;  // Byte address buffers (32 bit typeless) need the raw flag.

		ID3D12Resource* uavCounter = nullptr;

		if (target.description.uavCounter)
		{
			BufferDescription uavDesc{
				.updateRate = ResourceFrequency::Static,  // Must be default heap for UAV access.
				.bindFlags = 0,
				.accessFlags = AccessFlag::GPUWrite | AccessFlag::CPUWrite,  // CPU write for counter resetting.
				.size = 1,
				.stride = 0,
				.uavCounter = false,
				.format = DXGI_FORMAT_R32_TYPELESS
			};

			target.counterBuffer = Create(uavDesc, VGText("UAV counter buffer"));
			const auto& component = Get(target.counterBuffer);
			uavCounter = component.allocation->GetResource();
		}

		device->Native()->CreateUnorderedAccessView(target.Native(), uavCounter, &viewDesc, *target.UAV);
	}
}

void ResourceManager::CreateResourceViews(TextureComponent& target)
{
	VGScopedCPUStat("Create Texture Views");

	if (target.description.bindFlags & BindFlag::RenderTarget)
	{
		target.RTV = device->AllocateDescriptor(DescriptorType::RenderTarget);

		D3D12_RENDER_TARGET_VIEW_DESC viewDesc{};
		viewDesc.Format = target.description.format;
		switch (target.Native()->GetDesc().Dimension)  // #TODO: Support texture arrays and multi-sample textures.
		{
		case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
			viewDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE1D;
			viewDesc.Texture1D.MipSlice = 0;
			break;
		case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
			viewDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
			viewDesc.Texture2D.MipSlice = 0;
			viewDesc.Texture2D.PlaneSlice = 0;
			break;
		case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
			viewDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
			viewDesc.Texture3D.MipSlice = 0;
			viewDesc.Texture3D.FirstWSlice = 0;
			viewDesc.Texture3D.WSize = -1;
			break;
		default:
			VGLogError(logRendering, "Render target views for textures in {} dimension is unsupported.", target.Native()->GetDesc().Dimension);
		}

		device->Native()->CreateRenderTargetView(target.Native(), &viewDesc, *target.RTV);
	}

	if (target.description.bindFlags & BindFlag::DepthStencil)
	{
		target.DSV = device->AllocateDescriptor(DescriptorType::DepthStencil);

		D3D12_DEPTH_STENCIL_VIEW_DESC viewDesc{};
		viewDesc.Format = target.description.format;

		// If the given format isn't a depth format, we need to convert.
		viewDesc.Format = ConvertResourceFormatToTypedDepth(viewDesc.Format);

		switch (target.Native()->GetDesc().Dimension)  // #TODO: Support texture arrays and multi-sample textures.
		{
		case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
			viewDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE1D;
			viewDesc.Texture1D.MipSlice = 0;
			break;
		case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
			viewDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
			viewDesc.Texture2D.MipSlice = 0;
			break;
		default:
			VGLogError(logRendering, "Depth stencil views for textures in {} dimension is unsupported.", target.Native()->GetDesc().Dimension);
		}
		viewDesc.Flags = (target.description.accessFlags & AccessFlag::GPUWrite) ? D3D12_DSV_FLAG_NONE : (D3D12_DSV_FLAG_READ_ONLY_DEPTH | D3D12_DSV_FLAG_READ_ONLY_STENCIL);

		device->Native()->CreateDepthStencilView(target.Native(), &viewDesc, *target.DSV);
	}

	if (target.description.bindFlags & BindFlag::ShaderResource)
	{
		target.SRV = device->AllocateDescriptor(DescriptorType::Default);

		D3D12_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = target.description.format;

		// Using a depth stencil via SRV requires special formatting.
		if (target.description.bindFlags & BindFlag::DepthStencil)
		{
			viewDesc.Format = ConvertResourceFormatToTypedNonDepth(viewDesc.Format);
		}

		switch (target.Native()->GetDesc().Dimension)  // #TODO: Support texture arrays and multi-sample textures.
		{
		case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
			viewDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
			viewDesc.Texture1D.MostDetailedMip = 0;
			viewDesc.Texture1D.MipLevels = -1;
			viewDesc.Texture1D.ResourceMinLODClamp = 0.f;
			break;
		case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
			if (target.description.depth == 1)
			{
				viewDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
				viewDesc.Texture2D.MostDetailedMip = 0;
				viewDesc.Texture2D.MipLevels = -1;
				viewDesc.Texture2D.PlaneSlice = 0;
				viewDesc.Texture2D.ResourceMinLODClamp = 0.f;
				break;
			}

			else if (target.description.depth == 6)
			{
				viewDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
				viewDesc.TextureCube.MostDetailedMip = 0;
				viewDesc.TextureCube.MipLevels = -1;
				viewDesc.TextureCube.ResourceMinLODClamp = 0.f;
				break;
			}

			else
			{
				viewDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
				viewDesc.Texture2DArray.MostDetailedMip = 0;
				viewDesc.Texture2DArray.MipLevels = -1;
				viewDesc.Texture2DArray.FirstArraySlice = 0;
				viewDesc.Texture2DArray.ArraySize = target.description.depth;
				viewDesc.Texture2DArray.PlaneSlice = 0;
				viewDesc.Texture2DArray.ResourceMinLODClamp = 0.f;
				break;
			}
		case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
			viewDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
			viewDesc.Texture3D.MostDetailedMip = 0;
			viewDesc.Texture3D.MipLevels = -1;
			viewDesc.Texture3D.ResourceMinLODClamp = 0.f;
			break;
		default:
			VGLogError(logRendering, "Shader resource views for textures in {} dimension is unsupported.", target.Native()->GetDesc().Dimension);
		}
		viewDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

		device->Native()->CreateShaderResourceView(target.Native(), &viewDesc, *target.SRV);
	}

	if (target.description.bindFlags & BindFlag::UnorderedAccess)
	{
		// #TODO: Texture UAVs.
	}
}

void ResourceManager::SetResourceName(ResourcePtr<D3D12MA::Allocation>& target, const std::wstring_view name)
{
#if !BUILD_RELEASE
	target->SetName(name.data());  // Set the name in the allocator.
	const auto result = target->GetResource()->SetName(name.data());  // Set the name in the API.
	if (FAILED(result))
	{
		VGLogWarning(logRendering, "Failed to set resource name to: '{}': {}", name, result);
	}
#endif
}

void ResourceManager::ReportBufferAllocation(const BufferHandle handle)
{
	const auto description = Get(handle).Native()->GetDesc();
	const auto allocation = device->Native()->GetResourceAllocationInfo(0, 1, &description);

	memoryInfo.bufferCount++;
	memoryInfo.bufferBytes += allocation.SizeInBytes;
}

void ResourceManager::ReportTextureAllocation(const TextureHandle handle)
{
	const auto description = Get(handle).Native()->GetDesc();
	const auto allocation = device->Native()->GetResourceAllocationInfo(0, 1, &description);

	memoryInfo.textureCount++;
	memoryInfo.textureBytes += allocation.SizeInBytes;
}

void ResourceManager::ReportBufferFree(const BufferHandle handle)
{
	const auto description = Get(handle).Native()->GetDesc();
	const auto allocation = device->Native()->GetResourceAllocationInfo(0, 1, &description);

	memoryInfo.bufferCount--;
	memoryInfo.bufferBytes -= allocation.SizeInBytes;
}

void ResourceManager::ReportTextureFree(const TextureHandle handle)
{
	const auto description = Get(handle).Native()->GetDesc();
	const auto allocation = device->Native()->GetResourceAllocationInfo(0, 1, &description);

	memoryInfo.textureCount--;
	memoryInfo.textureBytes -= allocation.SizeInBytes;
}

void ResourceManager::Initialize(RenderDevice* inDevice, size_t bufferedFrames)
{
	VGScopedCPUStat("Resource Manager Initialize");

	device = inDevice;
	frameCount = bufferedFrames;

	uploadResources.resize(frameCount);
	uploadOffsets.resize(frameCount);
	uploadPtrs.resize(frameCount);

	frameBuffers.resize(frameCount);
	frameTextures.resize(frameCount);
	frameDescriptors.resize(frameCount);

	constexpr auto uploadResourceSize = 1024 * 1024 * 512;

	for (uint32_t i = 0; i < frameCount; ++i)
	{
		D3D12_RESOURCE_DESC resourceDesc{};
		resourceDesc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
		resourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		resourceDesc.Width = uploadResourceSize;
		resourceDesc.Height = 1;
		resourceDesc.DepthOrArraySize = 1;
		resourceDesc.Format = DXGI_FORMAT_UNKNOWN;
		resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;  // Buffers are always row major.
		resourceDesc.MipLevels = 1;
		resourceDesc.SampleDesc.Count = 1;
		resourceDesc.SampleDesc.Quality = 0;
		resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

		D3D12MA::ALLOCATION_DESC allocationDesc{};
		allocationDesc.HeapType = D3D12_HEAP_TYPE_UPLOAD;
		allocationDesc.Flags = D3D12MA::ALLOCATION_FLAG_NONE;

		ID3D12Resource* rawResource = nullptr;
		D3D12MA::Allocation* allocationHandle = nullptr;

		// Upload heap resources must always be in generic read state.
		auto result = device->allocator->CreateResource(&allocationDesc, &resourceDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, &allocationHandle, IID_PPV_ARGS(&rawResource));
		if (FAILED(result))
		{
			VGLogError(logRendering, "Failed to allocate write upload resource: {}", result);

			continue;
		}

		D3D12_RANGE range{ 0, 0 };

		result = allocationHandle->GetResource()->Map(0, &range, &uploadPtrs[i]);
		if (FAILED(result))
		{
			VGLogError(logRendering, "Failed to map upload resource: {}", result);

			continue;
		}

		uploadResources[i] = std::move(ResourcePtr<D3D12MA::Allocation>{ allocationHandle });

		SetResourceName(uploadResources[i], VGText("Upload heap"));
	}

	mipmapper.Initialize(*device);
}

bool ResourceManager::ReserveUploadSpace(size_t bytes)
{
	const auto frameIndex = device->GetFrameIndex();
	const auto capacity = uploadResources[frameIndex]->GetResource()->GetDesc().Width;

	if (bytes > capacity)
	{
		VGLogCritical(logRendering, "Upload of {} bytes exceeds the entire upload arena capacity of {} bytes. "
			"Increase the arena size or route this resource through a dedicated staging buffer.", bytes, capacity);

		return false;
	}

	// Check if we have frame in the budget, or if we need to flush.
	if (uploadOffsets[frameIndex] + bytes > capacity)
	{
		VGLog(logRendering, "Upload arena full ({} / {} bytes used), flushing to reclaim space.",
			uploadOffsets[frameIndex], capacity);

		device->FlushUploadWork();
		uploadOffsets[frameIndex] = 0;
	}

	return true;
}

const BufferHandle ResourceManager::Create(const BufferDescription& description, const std::wstring_view name)
{
	VGScopedCPUStat("Create Buffer");

	// Early validation.
	VGAssert(description.size > 0, "Failed to create buffer, must have non-zero size.");
	if (description.bindFlags & BindFlag::ConstantBuffer)
	{
		VGAssert(ComputeBufferWidth(description) <= 65536, "Failed to create buffer, size of %zu exceeds maximum for a constant buffer.", ComputeBufferWidth(description));
	}
	if (description.uavCounter)
	{
		VGAssert(description.bindFlags & BindFlag::UnorderedAccess, "Buffer cannot have a UAV counter without also having the unordered access bind flag.");
	}
	if (description.bindFlags & BindFlag::AccelerationStructure)
	{
		VGAssert(description.updateRate == ResourceFrequency::Static, "Acceleration structures must be static.");
		VGAssert(!(description.bindFlags & ~BindFlag::AccelerationStructure), "Acceleration structures cannot have any other bind flags.");
	}

	D3D12_RESOURCE_DESC resourceDesc{};
	resourceDesc.Alignment = 0;  // Let the device determine the alignment, see: https://docs.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_resource_desc#alignment
	resourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	resourceDesc.Width = ComputeBufferWidth(description);
	resourceDesc.Height = 1;
	resourceDesc.DepthOrArraySize = 1;
	resourceDesc.Format = DXGI_FORMAT_UNKNOWN;  // Buffers must have unknown format, see: https://docs.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_resource_desc#buffers
	resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	resourceDesc.MipLevels = 1;
	resourceDesc.SampleDesc.Count = 1;
	resourceDesc.SampleDesc.Quality = 0;
	resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

	// Constant buffers need to be aligned to D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT.
	if (description.bindFlags & BindFlag::ConstantBuffer)
	{
		resourceDesc.Width = AlignedSize(resourceDesc.Width, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
	}

	if (description.bindFlags & BindFlag::UnorderedAccess)
	{
		resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	}

	// See: https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#acceleration-structure-memory-restrictions
	else if (description.bindFlags & BindFlag::AccelerationStructure)
	{
		resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	}

	// Counter resources need UAV access allowed.
	else if (description.size == 1 && description.stride == 0 && description.format == DXGI_FORMAT_R32_TYPELESS && !description.uavCounter)
	{
		resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	}

	D3D12MA::ALLOCATION_DESC allocationDesc{};
	switch (description.updateRate)
	{
	case ResourceFrequency::Static: allocationDesc.HeapType = D3D12_HEAP_TYPE_DEFAULT; break;
	case ResourceFrequency::Dynamic: allocationDesc.HeapType = D3D12_HEAP_TYPE_UPLOAD; break;
	case ResourceFrequency::Readback: allocationDesc.HeapType = D3D12_HEAP_TYPE_READBACK; break;
	}
	allocationDesc.Flags = D3D12MA::ALLOCATION_FLAG_NONE;

	auto resourceState = D3D12_RESOURCE_STATE_COPY_DEST;

	if (description.updateRate == ResourceFrequency::Dynamic)
	{
		resourceState = D3D12_RESOURCE_STATE_GENERIC_READ;
	}
	else if (description.updateRate == ResourceFrequency::Readback)
	{
		// Readback heap resources must be created in COPY_DEST and stay there.
		resourceState = D3D12_RESOURCE_STATE_COPY_DEST;
	}

	if (description.bindFlags & BindFlag::AccelerationStructure)
	{
		// ASBs must always be in RAYTRACING_ACCELERATION_STRUCTURE.
		resourceState = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
	}

	ID3D12Resource* rawResource = nullptr;
	D3D12MA::Allocation* allocationHandle = nullptr;

	auto result = device->allocator->CreateResource(&allocationDesc, &resourceDesc, resourceState, nullptr, &allocationHandle, IID_PPV_ARGS(&rawResource));
	if (FAILED(result))
	{
		VGLogError(logRendering, "Failed to allocate buffer: {}", result);

		return { entt::null };
	}

	rawResource->Release();  // D3D12MA adds it's own ref, but we're not interested in maintaining both the allocation and the resource.

	BufferComponent bufferComponent;
	bufferComponent.allocation.Reset(allocationHandle);
	bufferComponent.state = resourceState;
	bufferComponent.description = description;

	const auto handle = BufferHandle{ registry.create() };
	registry.emplace<BufferComponent>(handle.handle, std::move(bufferComponent));

	auto& component = Get(handle);

	CreateResourceViews(component);
	NameResource(handle, name);

	ReportBufferAllocation(handle);

	return handle;
}

const TextureHandle ResourceManager::Create(const TextureDescription& description, const std::wstring_view name)
{
	VGScopedCPUStat("Create Texture");

	// Early validation.
	VGAssert(description.width > 0 && description.height > 0 && description.depth > 0, "Failed to create texture, must have non-zero dimensions.");
	VGAssert(!description.array || description.depth > 0, "Failed to create texture, array textures must have non-zero depth.");

	D3D12_RESOURCE_DESC resourceDesc{};
	resourceDesc.Alignment = 0;  // Let the device determine the alignment, see: https://docs.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_resource_desc#alignment
	resourceDesc.Dimension = description.height > 1 ? (description.depth > 1 && !description.array ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D) : D3D12_RESOURCE_DIMENSION_TEXTURE1D;
	resourceDesc.Width = description.width;
	resourceDesc.Height = description.height;
	resourceDesc.DepthOrArraySize = description.depth;
	resourceDesc.Format = description.format;
	resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;  // Prefer to let the adapter choose the most efficient layout, see: https://docs.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_texture_layout
	resourceDesc.MipLevels = description.mipMapping ? 0 : 1;  // Automatically determine mip levels if we're mipmapping this texture.
	if (description.mipLevels > 0)
	{
		resourceDesc.MipLevels = description.mipLevels;
	}
	resourceDesc.SampleDesc.Count = 1;
	resourceDesc.SampleDesc.Quality = 0;
	resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

	if (description.bindFlags & BindFlag::RenderTarget)
	{
		resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	}

	if (description.bindFlags & BindFlag::DepthStencil)
	{
		if (description.depth > 1)
		{
			VGLogWarning(logRendering, "3D textures cannot have depth stencil binding.");
		}

		else
		{
			resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

			if ((description.bindFlags & BindFlag::ShaderResource) == 0)
			{
				resourceDesc.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
			}
		}
	}

	// Mipmapping requires a UAV.
	if (description.bindFlags & BindFlag::UnorderedAccess || description.mipMapping)
	{
		resourceDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
	}

	D3D12MA::ALLOCATION_DESC allocationDesc{};
	allocationDesc.HeapType = D3D12_HEAP_TYPE_DEFAULT;
	allocationDesc.Flags = D3D12MA::ALLOCATION_FLAG_NONE;

	if (description.bindFlags & BindFlag::RenderTarget)
	{
		// Render targets deserve their own partition. #TODO: Only apply this flag if the render target resolution is >=50% of the full screen resolution?
		allocationDesc.Flags |= D3D12MA::ALLOCATION_FLAG_COMMITTED;
	}

	auto resourceState = D3D12_RESOURCE_STATE_COPY_DEST;

	if (description.bindFlags & BindFlag::DepthStencil)
	{
		// Depth stencil textures cannot be in standard shader resource format if we don't have an SRV binding. Guess the initial state to try and avoid an immediate transition.
		resourceState = (description.accessFlags & AccessFlag::GPUWrite) ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_DEPTH_READ;
	}

	else if (description.bindFlags & BindFlag::UnorderedAccess)
	{
		// If we have unordered access, we'll probably write to the texture initially via a UAV.
		resourceState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	}

	ID3D12Resource* rawResource = nullptr;
	D3D12MA::Allocation* allocationHandle = nullptr;

	D3D12_CLEAR_VALUE clearValue{};
	bool useClearValue = false;

	if (description.bindFlags & BindFlag::RenderTarget)
	{
		useClearValue = true;

		clearValue.Format = description.format;
		clearValue.Color[0] = 0.f;
		clearValue.Color[1] = 0.f;
		clearValue.Color[2] = 0.f;
		clearValue.Color[3] = 1.f;
	}

	else if (description.bindFlags & BindFlag::DepthStencil)
	{
		useClearValue = true;

		clearValue.Format = description.format;

		// We can't have a typeless clear value, so convert the format if needed.
		switch (clearValue.Format)
		{
		case DXGI_FORMAT_R32_TYPELESS: clearValue.Format = DXGI_FORMAT_D32_FLOAT; break;
		case DXGI_FORMAT_R24G8_TYPELESS: clearValue.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; break;
		}

		clearValue.DepthStencil.Depth = 0.f;  // Inverse Z.
		clearValue.DepthStencil.Stencil = 0;
	}

	auto result = device->allocator->CreateResource(&allocationDesc, &resourceDesc, resourceState, useClearValue ? &clearValue : nullptr, &allocationHandle, IID_PPV_ARGS(&rawResource));
	if (FAILED(result))
	{
		VGLogError(logRendering, "Failed to allocate texture: {}", result);

		return { entt::null };
	}

	rawResource->Release();  // D3D12MA adds it's own ref, but we're not interested in maintaining both the allocation and the resource.

	TextureComponent textureComponent;
	textureComponent.allocation.Reset(allocationHandle);
	textureComponent.state = resourceState;
	textureComponent.description = description;

	const auto handle = TextureHandle{ registry.create() };
	registry.emplace<TextureComponent>(handle.handle, std::move(textureComponent));

	auto& component = Get(handle);

	CreateResourceViews(component);
	NameResource(handle, name);

	ReportTextureAllocation(handle);

	return handle;
}

const TextureHandle ResourceManager::CreateFromSwapChain(void* surface, const std::wstring_view name)
{
	VGScopedCPUStat("Create From Swap Chain");

	TextureDescription description{};
	description.bindFlags = BindFlag::RenderTarget;
	description.accessFlags = AccessFlag::GPUWrite;
	description.width = device->renderWidth;
	description.height = device->renderHeight;
	description.depth = 1;
	description.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;  // SRGB swap chain.

	TextureComponent textureComponent;
	textureComponent.allocation.Reset(new D3D12MA::Allocation{ device->allocator->m_Pimpl, 0, 0, false });
	textureComponent.state = D3D12_RESOURCE_STATE_COMMON;  // Swap chain back buffers always start out in the common state.
	textureComponent.description = description;

	const auto handle = TextureHandle{ registry.create() };
	registry.emplace<TextureComponent>(handle.handle, std::move(textureComponent));

	auto& component = Get(handle);

	component.allocation->CreateManual(static_cast<ID3D12Resource*>(surface), device->allocator->m_Pimpl);

	CreateResourceViews(component);
	NameResource(handle, name);

	ReportTextureAllocation(handle);

	return handle;
}

void ResourceManager::Read(BufferHandle source, std::vector<uint8_t>& output)
{
	VGScopedCPUStat("Buffer Read");

	auto& component = Get(source);

	VGAssert(component.description.updateRate == ResourceFrequency::Readback,
		"Failed to read buffer, only readback heap buffers can be read back to the CPU.");

	const auto byteWidth = ComputeBufferWidth(component.description);
	output.resize(byteWidth);

	// Read the entire allocated buffer range. In the future, the resource manager could accept
	// a specific range to read instead of the whole thing.
	D3D12_RANGE readRange{ 0, byteWidth };
	void* mapped = nullptr;
	if (FAILED(component.Native()->Map(0, &readRange, &mapped)) || !mapped)
	{
		VGLogError(logRendering, "Failed to map readback buffer.");
		output.clear();
		return;
	}

	std::memcpy(output.data(), mapped, byteWidth);

	// We didn't write anything, so the written range is empty.
	D3D12_RANGE writtenRange{ 0, 0 };
	component.Native()->Unmap(0, &writtenRange);
}

void ResourceManager::Write(BufferHandle target, const std::vector<uint8_t>& source, size_t targetOffset)
{
	auto& component = Get(target);

	if (component.description.updateRate == ResourceFrequency::Static)
	{
		VGScopedCPUStat("Buffer Write Static");

		VGAssert(component.description.accessFlags & AccessFlag::CPUWrite, "Failed to write to static buffer, no CPU write access.");
		VGAssert(ComputeBufferWidth(component.description) - targetOffset >= source.size(),
			"Failed to write to static buffer, source buffer is larger than target. Buffer width: %ull, source size: %ull, offset: %ull", ComputeBufferWidth(component.description), source.size(), targetOffset);

		const auto frameIndex = device->GetFrameIndex();

		// Split up large writes, since they might not fit in the upload arena all at once.
		constexpr size_t maxChunkBytes = 128 * 1024 * 1024;

		for (size_t sourceOffset = 0; sourceOffset < source.size(); sourceOffset += maxChunkBytes)
		{
			const auto chunkBytes = std::min(source.size() - sourceOffset, maxChunkBytes);

			if (!ReserveUploadSpace(chunkBytes))
			{
				VGLogError(logRendering, "Failed to write to static buffer, could not reserve space.");
				return;
			}

			std::memcpy(static_cast<uint8_t*>(uploadPtrs[frameIndex]) + uploadOffsets[frameIndex], source.data() + sourceOffset, chunkBytes);

			// Ensure we're in the proper state.
			if (component.state != D3D12_RESOURCE_STATE_COPY_DEST)
			{
				device->GetDirectList().TransitionBarrier(target, D3D12_RESOURCE_STATE_COPY_DEST);
				device->GetDirectList().FlushBarriers();
			}

			auto* targetCommandList = device->GetDirectList().Native();  // Small writes are more efficiently performed on the direct/compute queue.
			targetCommandList->CopyBufferRegion(component.Native(), targetOffset + sourceOffset, uploadResources[frameIndex]->GetResource(), uploadOffsets[frameIndex], chunkBytes);

			uploadOffsets[frameIndex] += chunkBytes;
		}
	}

	else
	{
		VGScopedCPUStat("Buffer Write Dynamic");

		VGAssert(component.state == D3D12_RESOURCE_STATE_GENERIC_READ, "Dynamic buffers must always be in the generic read state.");
		VGAssert(component.description.accessFlags & AccessFlag::CPUWrite, "Failed to write to dynamic buffer, no CPU write access.");
		VGAssert(ComputeBufferWidth(component.description) - targetOffset >= source.size(),
			"Failed to write to dynamic buffer, source is larger than target. Buffer width: %ull, source size: %ull, offset: %ull", ComputeBufferWidth(component.description), source.size(), targetOffset);

		void* mappedPtr = nullptr;

		D3D12_RANGE readRange{ 0, 0 };  // We don't want to read any data here, so set the end range equal to the begin range.
		D3D12_RANGE writeRange{ targetOffset, targetOffset + source.size() };

		auto result = component.Native()->Map(0, &readRange, &mappedPtr);
		if (FAILED(result))
		{
			VGLogError(logRendering, "Failed to map buffer resource during resource write: {}", result);

			return;
		}

		auto* offsetMappedPtr = static_cast<uint8_t*>(mappedPtr) + targetOffset;
		std::memcpy(offsetMappedPtr, source.data(), source.size());

		component.Native()->Unmap(0, &writeRange);
	}
}

void ResourceManager::Write(TextureHandle target, const std::vector<uint8_t>& source)
{
	VGScopedCPUStat("Texture Write");

	auto& component = Get(target);

	VGAssert(component.description.accessFlags & AccessFlag::CPUWrite, "Failed to write to texture, no CPU write access.");
	VGAssert(component.description.width * component.description.height * component.description.depth * (GetResourceFormatSize(component.description.format) / 8) >= source.size(),
		"Failed to write to texture, source is larger than target.");

	const auto frameIndex = device->GetFrameIndex();

	D3D12_RESOURCE_DESC probeDesc = component.Native()->GetDesc();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT probeFootprint;
	uint64_t subresourceCopySize = 0;
	device->Native()->GetCopyableFootprints(&probeDesc, 0, 1, 0, &probeFootprint, nullptr, nullptr, &subresourceCopySize);

	const bool isArray = component.description.depth > 1 && component.description.array;
	const size_t slices = isArray ? component.description.depth : 1;
	// Worst case: each slice is placement-aligned then consumes a full subresource copy, plus initial alignment slack.
	const size_t reserveBytes = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT + slices * AlignedSize(subresourceCopySize, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);

	if (!ReserveUploadSpace(reserveBytes))
	{
		VGLogError(logRendering, "Failed to write to texture, could not reserve space.");
		return;
	}

	// Texture placed footprint source copies need to be aligned to D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT. Buffers don't
	// need this alignment, so only align here.
	uploadOffsets[frameIndex] = AlignedSize(uploadOffsets[frameIndex], D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);

	D3D12_TEXTURE_COPY_LOCATION sourceCopyDesc{};
	sourceCopyDesc.pResource = uploadResources[frameIndex]->GetResource();
	sourceCopyDesc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;

	D3D12_RESOURCE_DESC targetDescriptionCopy = component.Native()->GetDesc();

	uint64_t requiredCopySize;
	device->Native()->GetCopyableFootprints(&targetDescriptionCopy, 0, 1, uploadOffsets[frameIndex], &sourceCopyDesc.PlacedFootprint, nullptr, nullptr, &requiredCopySize);

	std::vector<uint8_t> alignedSource;
	auto* sourcePtr = &source;  // We might need to change the source data if we hit a misalignment.

	// Check conditions could be improved, but we essentially need to check if the source data's rows aren't aligned to D3D12_TEXTURE_DATA_PITCH_ALIGNMENT.
	// If they aren't, we need to pad the source data.
	// https://docs.microsoft.com/en-us/windows/win32/direct3d12/upload-and-readback-of-texture-data
	if ((component.description.width * GetResourceFormatSize(component.description.format) / 8) % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT != 0)
	{
		VGScopedCPUStat("Source Padding");

		// Log a message since this isn't a cheap and should probably be avoided.
		VGLog(logRendering, "Texture write misalignment, padding out source data.");

		const auto bytesPerPixel = static_cast<size_t>(GetResourceFormatSize(component.description.format) / 8);
		const auto tightRowBytes = static_cast<size_t>(component.description.width) * bytesPerPixel;
		const auto paddedRowBytes = static_cast<size_t>(sourceCopyDesc.PlacedFootprint.Footprint.RowPitch);
		const auto paddedSliceBytes = paddedRowBytes * component.description.height;

		alignedSource.assign(paddedSliceBytes * component.description.depth, 0);

		VGAssert(source.size() <= alignedSource.size(), "Expected different aligned size, something probably broke with texture writes.");

		// #TODO: Assuming a full resource write here.
		for (int i = 0; i < component.description.depth; ++i)
		{
			for (int j = 0; j < component.description.height; ++j)
			{
				const auto destOffset = j * paddedRowBytes + i * paddedSliceBytes;
				const auto sourceOffset = (j + i * component.description.height) * tightRowBytes;

				std::memcpy(alignedSource.data() + destOffset, source.data() + sourceOffset, tightRowBytes);
			}
		}

		sourcePtr = &alignedSource;
	}

	// Arena space was already reserved above, so this copy is guaranteed to fit.
	std::memcpy(static_cast<uint8_t*>(uploadPtrs[frameIndex]) + uploadOffsets[frameIndex], sourcePtr->data(), sourcePtr->size());

	// Ensure we're in the proper state.
	if (component.state != D3D12_RESOURCE_STATE_COPY_DEST)
	{
		device->GetDirectList().TransitionBarrier(target, D3D12_RESOURCE_STATE_COPY_DEST);
		device->GetDirectList().FlushBarriers();
	}

	// Texture arrays need special handling.
	// #TODO: Only texture 2D arrays are support for now.
	if (component.description.depth > 1 && component.description.array)
	{
		int slices = component.description.depth;
		for (int i = 0; i < slices; ++i)
		{
			D3D12_TEXTURE_COPY_LOCATION targetCopyDesc{};
			targetCopyDesc.pResource = component.Native();
			targetCopyDesc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			targetCopyDesc.SubresourceIndex = i * component.Native()->GetDesc().MipLevels;

			// #TODO: Support custom copy sizes.
			D3D12_BOX sourceBox{};
			sourceBox.left = 0;
			sourceBox.top = 0;
			sourceBox.front = 0;
			sourceBox.right = component.description.width;
			sourceBox.bottom = component.description.height;
			sourceBox.back = 1;

			auto* targetCommandList = device->GetDirectList().Native();  // Small writes are more efficiently performed on the direct/compute queue.
			targetCommandList->CopyTextureRegion(&targetCopyDesc, 0, 0, 0, &sourceCopyDesc, &sourceBox);

			uploadOffsets[frameIndex] += requiredCopySize;
			uploadOffsets[frameIndex] = AlignedSize(uploadOffsets[frameIndex], D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
			device->Native()->GetCopyableFootprints(&targetDescriptionCopy, 0, 1, uploadOffsets[frameIndex], &sourceCopyDesc.PlacedFootprint, nullptr, nullptr, &requiredCopySize);
		}
	}

	else
	{
		D3D12_TEXTURE_COPY_LOCATION targetCopyDesc{};
		targetCopyDesc.pResource = component.Native();
		targetCopyDesc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		targetCopyDesc.SubresourceIndex = 0;

		// #TODO: Support custom copy sizes.
		D3D12_BOX sourceBox{};
		sourceBox.left = 0;
		sourceBox.top = 0;
		sourceBox.front = 0;
		sourceBox.right = component.description.width;
		sourceBox.bottom = component.description.height;
		sourceBox.back = component.description.depth;

		auto* targetCommandList = device->GetDirectList().Native();  // Small writes are more efficiently performed on the direct/compute queue.
		targetCommandList->CopyTextureRegion(&targetCopyDesc, 0, 0, 0, &sourceCopyDesc, &sourceBox);

		uploadOffsets[frameIndex] += requiredCopySize;
	}
}

void ResourceManager::WriteMips(TextureHandle target, const std::vector<uint8_t>& source)
{
	VGScopedCPUStat("Texture Write Mips");

	auto& component = Get(target);

	VGAssert(component.description.accessFlags & AccessFlag::CPUWrite, "Failed to write to texture, no CPU write access.");
	VGAssert(component.description.depth == 1, "Failed to write to texture, only 2D textures are supported.");

	const auto frameIndex = device->GetFrameIndex();
	const auto description = component.Native()->GetDesc();
	const uint32_t mipLevels = description.MipLevels;

	auto& list = device->GetDirectList();
	size_t sourceOffset = 0;

	// Reserve space for each mip individually, since all of them might not fit in the upload arena at once.
	for (uint32_t i = 0; i < mipLevels; ++i)
	{
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		UINT rowCount = 0;  // Rows of blocks for compressed formats, otherwise rows of pixels.
		UINT64 rowSize = 0;
		UINT64 uploadSize = 0;
		device->Native()->GetCopyableFootprints(&description, i, 1, 0, &footprint, &rowCount, &rowSize, &uploadSize);

		if (sourceOffset + rowCount * rowSize > source.size())
		{
			VGLogError(logRendering, "Failed to write mip {} to texture, source is only {} bytes.", i, source.size());
			return;
		}

		// Include some slack for aligning the start.
		if (!ReserveUploadSpace(uploadSize + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT))
		{
			VGLogError(logRendering, "Failed to write to texture, could not reserve space.");
			return;
		}

		uploadOffsets[frameIndex] = AlignedSize(uploadOffsets[frameIndex], D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
		footprint.Offset = uploadOffsets[frameIndex];

		for (uint32_t row = 0; row < rowCount; ++row)
		{
			std::memcpy(static_cast<uint8_t*>(uploadPtrs[frameIndex]) + footprint.Offset + row * (size_t)footprint.Footprint.RowPitch, source.data() + sourceOffset, rowSize);
			sourceOffset += rowSize;
		}

		list.TransitionBarrier(target, D3D12_RESOURCE_STATE_COPY_DEST);
		list.FlushBarriers();

		D3D12_TEXTURE_COPY_LOCATION sourceLocation{};
		sourceLocation.pResource = uploadResources[frameIndex]->GetResource();
		sourceLocation.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		sourceLocation.PlacedFootprint = footprint;

		D3D12_TEXTURE_COPY_LOCATION targetLocation{};
		targetLocation.pResource = component.Native();
		targetLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		targetLocation.SubresourceIndex = i;

		list.Native()->CopyTextureRegion(&targetLocation, 0, 0, 0, &sourceLocation, nullptr);

		uploadOffsets[frameIndex] += uploadSize;
	}
}

void ResourceManager::GenerateMipmaps(CommandList& list, TextureHandle texture)
{
	VGScopedCPUStat("Generate mipmaps");
	VGScopedGPUStat("Generate mipmaps", device->GetDirectContext(), list.Native());

	auto& textureComponent = Get(texture);
	VGAssert(textureComponent.description.mipMapping, "Textures must have mipmapping enabled in order to generate mipmaps.");

	// Transition to UAV state.
	list.TransitionBarrier(texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list.FlushBarriers();

	if (textureComponent.description.depth > 1 && !textureComponent.description.array)
	{
		mipmapper.Generate3D(*device, list, texture, textureComponent);
	}

	else
	{
		mipmapper.Generate2D(*device, list, texture, textureComponent);
	}
}

void ResourceManager::CleanupFrameResources(size_t frame)
{
	VGScopedCPUStat("Cleanup Frame Resources");

	const size_t frameIndex = frame % frameCount;

	uploadOffsets[frameIndex] = 0;

	for (const auto buffer : frameBuffers[frameIndex])
	{
		Destroy(buffer);
	}

	frameBuffers[frameIndex].clear();

	for (const auto texture : frameTextures[frameIndex])
	{
		Destroy(texture);
	}

	frameTextures[frameIndex].clear();

	for (auto& descriptor : frameDescriptors[frameIndex])
	{
		descriptor.Free();
	}

	frameDescriptors[frameIndex].clear();
}