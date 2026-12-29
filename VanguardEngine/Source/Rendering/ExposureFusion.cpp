// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/ExposureFusion.h>
#include <Rendering/RenderGraph.h>
#include <Rendering/RenderPass.h>
#include <Rendering/RenderGraphResourceManager.h>
#include <Rendering/Device.h>
#include <Rendering/CommandList.h>
#include <Core/ConsoleVariable.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// Shorter side of the coarsest level. This is a fixed size, since it has a large effect on the result, which shouldn't depend on the resolution.
// Lower values keep more contrast, but brighten small windows in dark rooms instead of darkening them.
constexpr uint32_t coarsestSize = 16;

// Must match the state used by the render graph, otherwise the tracked state is wrong.
constexpr auto shaderResourceState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

struct FusionLevel
{
	uint32_t width;
	uint32_t height;
	RenderResource lightness;
	RenderResource weights;
	RenderResource fused;
};

void ExposureFusion::Initialize(RenderDevice* inDevice)
{
	device = inDevice;

	CvarCreate("exposureFusion", "Local exposure that keeps detail in very bright and dark areas. 0=off, 1=on", 1);
	CvarCreate("exposureFusionHighlights", "Stops between the middle and the dark exposure, up to 3. Higher values keep more detail in highlights", 1.5f);
	CvarCreate("exposureFusionShadows", "Stops between the middle and the bright exposure, up to 3. Higher values keep more detail in shadows", 1.5f);

	setupLayout = RenderPipelineLayout{}
		.ComputeShader({ "ExposureFusion/Setup.hlsl", "Main" });

	downsampleLayout = RenderPipelineLayout{}
		.ComputeShader({ "ExposureFusion/Downsample.hlsl", "Main" });

	reconstructLayout = RenderPipelineLayout{}
		.ComputeShader({ "ExposureFusion/Reconstruct.hlsl", "Main" });

	reconstructCoarsestLayout = RenderPipelineLayout{}
		.ComputeShader({ "ExposureFusion/Reconstruct.hlsl", "Main" })
		.Macro({ "COARSEST_LEVEL" });
}

std::optional<ExposureFusionResources> ExposureFusion::Render(RenderGraph& graph, const RenderResource hdrSource, const RenderResource exposureBuffer)
{
	const auto [outputWidth, outputHeight] = graph.GetBackBufferResolution(device);
	const uint32_t shorterSide = std::min(outputWidth, outputHeight);

	// Too small for a pyramid.
	if (*CvarGet("exposureFusion", int) == 0 || shorterSide < coarsestSize * 4)
	{
		return std::nullopt;
	}

	// Contrast around middle gray inverts at higher values.
	const float highlights = std::clamp(*CvarGet("exposureFusionHighlights", float), 0.f, 3.f);
	const float shadows = std::clamp(*CvarGet("exposureFusionShadows", float), 0.f, 3.f);

	// The passes run after this function returns, so they need their own copy of everything.

	// Quarter resolution is what WeakKnight proposes, but I found that half res can be noticably higher
	// quality in some cases while being practically identical to full resolution, and is only marginally
	// more expensive to run. This way I don't need to care about both a normal quality and high quality
	// local tone mapper.
	std::vector<FusionLevel> levels;
	levels.emplace_back(FusionLevel{ .width = outputWidth / 2, .height = outputHeight / 2 });
	while (std::min(levels.back().width, levels.back().height) / 2 > coarsestSize)
	{
		levels.emplace_back(FusionLevel{ .width = levels.back().width / 2, .height = levels.back().height / 2 });
	}

	const float coarsestScale = static_cast<float>(coarsestSize) / shorterSide;
	levels.emplace_back(FusionLevel{
		.width = static_cast<uint32_t>(std::lround(outputWidth * coarsestScale)),
		.height = static_cast<uint32_t>(std::lround(outputHeight * coarsestScale))
	});

	auto& setupPass = graph.AddPass("Exposure Fusion Setup Pass", ExecutionQueue::Compute);
	setupPass.Read(hdrSource, ResourceBind::SRV);
	setupPass.Read(exposureBuffer, ResourceBind::SRV);
	for (auto& level : levels)
	{
		// Bloom keeps all levels in the mips of one texture, which can't be in different states. Using a texture for each level avoids that.
		const auto CreateTexture = [&](DXGI_FORMAT format, const std::wstring& name)
		{
			const auto texture = setupPass.Create(TransientTextureDescription{
				.width = level.width,
				.height = level.height,
				.format = format
			}, name);
			// This pass only writes to the first level, but textures don't allow UAVs unless there's a pass where that's the only view.
			setupPass.Write(texture, TextureView{}.UAV("", 0));
			return texture;
		};

		level.lightness = CreateTexture(DXGI_FORMAT_R16G16B16A16_UNORM, VGText("Exposure fusion lightness"));
		level.weights = CreateTexture(DXGI_FORMAT_R16G16B16A16_UNORM, VGText("Exposure fusion weights"));
		level.fused = CreateTexture(DXGI_FORMAT_R32_FLOAT, VGText("Exposure fusion result"));  // Not always between 0 and 1.
	}
	setupPass.Bind([this, hdrSource, level = levels.front(), exposureBuffer, highlights, shadows](CommandList& list, RenderPassResources& resources)
	{
		list.BindPipeline(setupLayout);

		struct BindData
		{
			uint32_t inputTexture;
			uint32_t lightnessTexture;
			uint32_t weightTexture;
			uint32_t exposureBuffer;
			float highlights;
			float shadows;
		} bindData;

		bindData.inputTexture = resources.Get(hdrSource);
		bindData.lightnessTexture = resources.Get(level.lightness);
		bindData.weightTexture = resources.Get(level.weights);
		bindData.exposureBuffer = resources.Get(exposureBuffer);
		bindData.highlights = highlights;
		bindData.shadows = shadows;
		list.BindConstants("bindData", bindData);

		list.Dispatch((level.width + 7) / 8, (level.height + 7) / 8, 1);
	});

	const auto writeView = TextureView{}
		.SRV("srv")
		.UAV("uav", 0);

	auto& downsamplePass = graph.AddPass("Exposure Fusion Downsample Pass", ExecutionQueue::Compute);
	downsamplePass.Read(levels.front().lightness, ResourceBind::SRV);
	downsamplePass.Read(levels.front().weights, ResourceBind::SRV);
	for (size_t i = 1; i < levels.size(); ++i)
	{
		downsamplePass.Write(levels[i].lightness, writeView);
		downsamplePass.Write(levels[i].weights, writeView);
	}
	downsamplePass.Bind([this, levels](CommandList& list, RenderPassResources& resources)
	{
		list.BindPipeline(downsampleLayout);

		for (size_t i = 1; i < levels.size(); ++i)
		{
			const auto& input = levels[i - 1];
			const auto& output = levels[i];
			const std::string inputView = i > 1 ? "srv" : "";

			struct BindData
			{
				uint32_t lightnessInput;
				uint32_t weightInput;
				uint32_t lightnessOutput;
				uint32_t weightOutput;
			} bindData;

			bindData.lightnessInput = resources.Get(input.lightness, inputView);
			bindData.weightInput = resources.Get(input.weights, inputView);
			bindData.lightnessOutput = resources.Get(output.lightness, "uav");
			bindData.weightOutput = resources.Get(output.weights, "uav");
			list.BindConstants("bindData", bindData);

			list.TransitionBarrier(resources.GetTexture(output.lightness), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			list.TransitionBarrier(resources.GetTexture(output.weights), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			list.FlushBarriers();

			list.Dispatch((output.width + 7) / 8, (output.height + 7) / 8, 1);

			list.TransitionBarrier(resources.GetTexture(output.lightness), shaderResourceState);
			list.TransitionBarrier(resources.GetTexture(output.weights), shaderResourceState);
		}
	});

	auto& reconstructPass = graph.AddPass("Exposure Fusion Reconstruct Pass", ExecutionQueue::Compute);
	for (const auto& level : levels)
	{
		reconstructPass.Read(level.lightness, ResourceBind::SRV);
		reconstructPass.Read(level.weights, ResourceBind::SRV);
		reconstructPass.Write(level.fused, writeView);
	}
	reconstructPass.Bind([this, levels](CommandList& list, RenderPassResources& resources)
	{
		for (size_t i = levels.size(); i-- > 0;)
		{
			const auto& level = levels[i];
			const bool coarsest = i == levels.size() - 1;

			list.BindPipeline(coarsest ? reconstructCoarsestLayout : reconstructLayout);

			struct BindData
			{
				uint32_t lightnessTexture;
				uint32_t weightTexture;
				uint32_t coarseLightnessTexture;
				uint32_t coarseFusedTexture;
				uint32_t outputTexture;
			} bindData;

			bindData.lightnessTexture = resources.Get(level.lightness);
			bindData.weightTexture = resources.Get(level.weights);
			bindData.coarseLightnessTexture = coarsest ? 0 : resources.Get(levels[i + 1].lightness);
			bindData.coarseFusedTexture = coarsest ? 0 : resources.Get(levels[i + 1].fused, "srv");
			bindData.outputTexture = resources.Get(level.fused, "uav");
			list.BindConstants("bindData", bindData);

			list.TransitionBarrier(resources.GetTexture(level.fused), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			list.FlushBarriers();

			list.Dispatch((level.width + 7) / 8, (level.height + 7) / 8, 1);

			list.TransitionBarrier(resources.GetTexture(level.fused), shaderResourceState);
		}
	});

	return ExposureFusionResources{
		.lightness = levels.front().lightness,
		.weights = levels.front().weights,
		.fused = levels.front().fused,
		.highlights = highlights,
		.shadows = shadows
	};
}
