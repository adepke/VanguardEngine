// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/Mipmapping.h>
#include <Rendering/Base.h>
#include <Rendering/Device.h>
#include <Rendering/CommandList.h>
#include <Rendering/ResourceFormat.h>

#include <algorithm>
#include <utility>

constexpr uint32_t GetMipSize(uint32_t size, uint32_t mip)
{
	return std::max(size >> mip, 1u);
}

constexpr uint32_t GetGroupCount(uint32_t size)
{
	constexpr uint32_t groupSize = 8;
	return (size + groupSize - 1) / groupSize;
}

void Mipmapper::Initialize(RenderDevice& device)
{
	layout2dState.Build(device, ComputePipelineStateDescription{
		.shader = { "Utils/Mipmap2d", "Main" }
	});

	layout3dState.Build(device, ComputePipelineStateDescription{
		.shader = { "Utils/Mipmap3d", "Main" }
	});
}

void Mipmapper::Generate2D(RenderDevice& device, CommandList& list, TextureHandle texture, TextureComponent& component)
{
	constexpr uint32_t maxDispatchMips = 4;

	const uint32_t width = component.description.width;
	const uint32_t height = component.description.height;
	const uint32_t layers = component.description.depth;
	const uint32_t mipLevels = component.Native()->GetDesc().MipLevels;

	auto& resourceManager = device.GetResourceManager();
	const auto frameIndex = device.GetFrameIndex();

	auto inputTextureIndex = component.SRV->bindlessIndex;

	// The default SRV of a 6 layer texture is a cube view, but the shader always reads arrays as a Texture2DArray. Mismatched
	// view dimensions read back as black, so create a matching view.
	if (layers > 1)
	{
		auto descriptor = device.AllocateDescriptor(DescriptorType::Default);

		D3D12_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = component.description.format;
		viewDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
		viewDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		viewDesc.Texture2DArray.MostDetailedMip = 0;
		viewDesc.Texture2DArray.MipLevels = -1;
		viewDesc.Texture2DArray.FirstArraySlice = 0;
		viewDesc.Texture2DArray.ArraySize = layers;
		viewDesc.Texture2DArray.PlaneSlice = 0;
		viewDesc.Texture2DArray.ResourceMinLODClamp = 0.f;

		device.Native()->CreateShaderResourceView(component.Native(), &viewDesc, descriptor);

		inputTextureIndex = descriptor.bindlessIndex;

		resourceManager.AddFrameDescriptor(frameIndex, std::move(descriptor));
	}

	list.BindDescriptorAllocator(device.GetDescriptorAllocator());
	list.BindPipelineState(layout2dState);

	for (uint32_t mipBase = 0; mipBase + 1 < mipLevels;)
	{
		struct BindData
		{
			uint32_t inputWidth;
			uint32_t inputHeight;
			uint32_t mipBase;
			uint32_t mipCount;
			// Boundary
			uint32_t outputTextureIndices[4];
			// Boundary
			uint32_t inputTextureIndex;
			uint32_t sRGB;
			uint32_t isArray;
		} bindData{};

		// The first mip can be made from any size, but the rest are made from 2x2 texels of the previous one.
		const auto canHalve = [](uint32_t size) { return size == 1 || size % 2 == 0; };
		const uint32_t maxMips = std::min(mipLevels - mipBase - 1, maxDispatchMips);
		uint32_t mipCount = 1;
		while (mipCount < maxMips && canHalve(GetMipSize(width, mipBase + mipCount)) && canHalve(GetMipSize(height, mipBase + mipCount)))
		{
			++mipCount;
		}

		bindData.inputWidth = GetMipSize(width, mipBase);
		bindData.inputHeight = GetMipSize(height, mipBase);
		bindData.mipBase = mipBase;
		bindData.mipCount = mipCount;
		bindData.inputTextureIndex = inputTextureIndex;
		bindData.sRGB = IsResourceFormatSRGB(component.description.format);
		bindData.isArray = layers > 1;

		// Allocate UAVs.
		for (uint32_t i = 0; i < mipCount; ++i)
		{
			auto descriptor = device.AllocateDescriptor(DescriptorType::Default);

			D3D12_UNORDERED_ACCESS_VIEW_DESC viewDesc{};
			viewDesc.Format = ConvertResourceFormatToLinear(component.description.format);
			if (layers > 1)
			{
				viewDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
				viewDesc.Texture2DArray.MipSlice = mipBase + i + 1;
				viewDesc.Texture2DArray.FirstArraySlice = 0;
				viewDesc.Texture2DArray.ArraySize = layers;
				viewDesc.Texture2DArray.PlaneSlice = 0;
			}

			else
			{
				viewDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
				viewDesc.Texture2D.MipSlice = mipBase + i + 1;
				viewDesc.Texture2D.PlaneSlice = 0;
			}

			device.Native()->CreateUnorderedAccessView(component.Native(), nullptr, &viewDesc, descriptor);

			bindData.outputTextureIndices[i] = descriptor.bindlessIndex;

			resourceManager.AddFrameDescriptor(frameIndex, std::move(descriptor));
		}

		list.BindConstants("bindData", bindData);

		// All layers at once, they don't depend on each other.
		list.Dispatch(GetGroupCount(GetMipSize(width, mipBase + 1)), GetGroupCount(GetMipSize(height, mipBase + 1)), layers);

		list.UAVBarrier(texture);
		list.FlushBarriers();

		mipBase += mipCount;
	}
}

void Mipmapper::Generate3D(RenderDevice& device, CommandList& list, TextureHandle texture, TextureComponent& component)
{
	const uint32_t width = component.description.width;
	const uint32_t height = component.description.height;
	const uint32_t depth = component.description.depth;
	const uint32_t mipLevels = component.Native()->GetDesc().MipLevels;

	list.BindDescriptorAllocator(device.GetDescriptorAllocator());
	list.BindPipelineState(layout3dState);

	// Unlike 2D, there's nothing to gain from several mips per dispatch. The first mip is already 7/8 of all texels, and sharing the
	// results within a group costs about as much as reading them again.
	for (uint32_t mipBase = 0; mipBase + 1 < mipLevels; ++mipBase)
	{
		struct BindData
		{
			uint32_t inputWidth;
			uint32_t inputHeight;
			uint32_t inputDepth;
			uint32_t mipBase;
			// Boundary
			uint32_t inputTextureIndex;
			uint32_t outputTextureIndex;
			uint32_t sRGB;
		} bindData{};

		bindData.inputWidth = GetMipSize(width, mipBase);
		bindData.inputHeight = GetMipSize(height, mipBase);
		bindData.inputDepth = GetMipSize(depth, mipBase);
		bindData.mipBase = mipBase;
		bindData.inputTextureIndex = component.SRV->bindlessIndex;
		bindData.sRGB = IsResourceFormatSRGB(component.description.format);

		auto descriptor = device.AllocateDescriptor(DescriptorType::Default);

		D3D12_UNORDERED_ACCESS_VIEW_DESC viewDesc{
			.Format = ConvertResourceFormatToLinear(component.description.format),
			.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D,
			.Texture3D = {
				.MipSlice = mipBase + 1,
				.FirstWSlice = 0,
				.WSize = -1u
			}
		};

		device.Native()->CreateUnorderedAccessView(component.Native(), nullptr, &viewDesc, descriptor);

		bindData.outputTextureIndex = descriptor.bindlessIndex;

		device.GetResourceManager().AddFrameDescriptor(device.GetFrameIndex(), std::move(descriptor));

		list.BindConstants("bindData", bindData);
		list.Dispatch(GetGroupCount(GetMipSize(width, mipBase + 1)), GetGroupCount(GetMipSize(height, mipBase + 1)), GetMipSize(depth, mipBase + 1));

		list.UAVBarrier(texture);
		list.FlushBarriers();
	}
}
