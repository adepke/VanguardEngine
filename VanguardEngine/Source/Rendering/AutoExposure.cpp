// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/AutoExposure.h>
#include <Rendering/RenderGraph.h>
#include <Rendering/RenderPass.h>
#include <Rendering/RenderGraphResourceManager.h>
#include <Rendering/RenderUtils.h>
#include <Rendering/Renderer.h>
#include <Rendering/Device.h>
#include <Rendering/CommandList.h>
#include <Core/ConsoleVariable.h>
#include <Core/Globals.h>

#include <algorithm>
#include <optional>

// Must match AutoExposure/Common.hlsli.
constexpr uint32_t histogramBins = 256;

struct ExposureData
{
	float exposure;
	float multiplier;
	float averageLuminance;
	float padding;
};

AutoExposure::~AutoExposure()
{
	if (device && device->GetResourceManager().Valid(exposureBuffer))
	{
		device->GetResourceManager().Destroy(exposureBuffer);
	}
}

void AutoExposure::Initialize(RenderDevice* inDevice)
{
	device = inDevice;

	CvarCreate("autoExposure", "Picks the exposure from the brightness of the image, instead of using the exposure cvar. 0=off, 1=on", 1);
	CvarCreate("exposureCompensation", "Makes the image brighter or darker than auto exposure would, in stops", 0.f);
	CvarCreate("autoExposureAdaptation", "How much of a brightness difference auto exposure removes. 0=none, 1=noon and night look the same", 0.75f);
	CvarCreate("autoExposureMinLuminance", "Darkest average that auto exposure adapts to, in log2 luminance. Lower values make nights brighter", -10.f);
	CvarCreate("autoExposureSpeedBright", "How fast auto exposure adapts to a brighter image, per second", 3.f);
	CvarCreate("autoExposureSpeedDark", "How fast auto exposure adapts to a darker image, per second", 1.f);

	histogramLayout = RenderPipelineLayout{}
		.ComputeShader({ "AutoExposure/Histogram.hlsl", "Main" });

	adaptLayout = RenderPipelineLayout{}
		.ComputeShader({ "AutoExposure/Adapt.hlsl", "Main" });

	exposureBuffer = device->GetResourceManager().Create(BufferDescription{
		.updateRate = ResourceFrequency::Static,
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.size = 1,
		.stride = sizeof(ExposureData)
	}, VGText("Exposure"));
}

bool AutoExposure::IsActive()
{
	// Debug views were made for the default manual exposure.
	return *CvarGet("autoExposure", int) != 0
		&& *CvarGet("rtDebugView", int) == 0
		&& *CvarGet("cloudDebugVisualization", int) == 0
		&& *CvarGet("pathTracerFurnace", int) == 0;
}

RenderResource AutoExposure::Render(RenderGraph& graph, const RenderResource hdrSource, bool loading)
{
	const bool active = IsActive();
	if (!active)
	{
		// The brightness isn't tracked while it's off.
		resetPending = true;
	}

	const auto exposureTag = graph.Import(exposureBuffer);

	auto& pass = graph.AddPass("Auto Exposure Pass", ExecutionQueue::Compute);
	pass.Write(exposureTag, ResourceBind::UAV);
	std::optional<RenderResource> histogramTag;
	if (active)
	{
		pass.Read(hdrSource, ResourceBind::SRV);
		histogramTag = pass.Create(TransientBufferDescription{
			.updateRate = ResourceFrequency::Static,  // Unordered access.
			.size = histogramBins,
			.stride = sizeof(uint32_t)
		}, VGText("Exposure histogram"));
		pass.Write(*histogramTag, BufferView{}
			.UAV("uav_visible")
			.UAV("uav_nonvisible", 0, 0, HeapType::NonVisible));
	}

	const auto [width, height] = graph.GetBackBufferResolution(device);
	// Captures must not depend on the frames before them.
	const bool jump = resetPending || GCommandLineOptions.headless;
	const float deltaTime = std::max(Renderer::Get().lastFrameTime, 0.f) / 1000000.f;

	pass.Bind([this, hdrSource, exposureTag, histogramTag, width, height, jump, loading, deltaTime](CommandList& list, RenderPassResources& resources)
	{
		// Every second pixel in both directions.
		const uint32_t samplesX = (width + 1) / 2;
		const uint32_t samplesY = (height + 1) / 2;

		bool metered = false;
		if (histogramTag)
		{
			const auto histogram = resources.GetBuffer(*histogramTag);
			RenderUtils::Get().ClearUAV(list, histogram, resources.Get(*histogramTag, "uav_visible"), resources.GetDescriptor(*histogramTag, "uav_nonvisible"));
			list.UAVBarrier(histogram);
			list.FlushBarriers();

			list.BindPipeline(histogramLayout);

			struct BindData
			{
				uint32_t inputTexture;
				uint32_t histogramBuffer;
			} bindData;

			bindData.inputTexture = resources.Get(hdrSource);
			bindData.histogramBuffer = resources.Get(*histogramTag, "uav_visible");
			list.BindConstants("bindData", bindData);

			list.Dispatch((samplesX + 15) / 16, (samplesY + 15) / 16, 1);
			list.UAVBarrier(histogram);
			list.FlushBarriers();

			// Falls back to manual exposure if the shader failed to compile.
			metered = list.HasValidPipeline();
		}

		list.BindPipeline(adaptLayout);

		struct BindData
		{
			uint32_t exposureBuffer;
			uint32_t histogramBuffer;
			uint32_t sampleCount;
			float manualExposure;
			uint32_t jump;
			float deltaTime;
			float speedBright;
			float speedDark;
			float adaptation;
			float compensation;
			float minLuminance;
		} bindData;

		bindData.exposureBuffer = resources.Get(exposureTag);
		bindData.histogramBuffer = histogramTag ? resources.Get(*histogramTag, "uav_visible") : 0;
		bindData.sampleCount = metered ? samplesX * samplesY : 0;
		bindData.manualExposure = *CvarGet("exposure", float);
		bindData.jump = jump;
		bindData.deltaTime = deltaTime;
		bindData.speedBright = std::max(*CvarGet("autoExposureSpeedBright", float), 0.f);
		bindData.speedDark = std::max(*CvarGet("autoExposureSpeedDark", float), 0.f);
		bindData.adaptation = *CvarGet("autoExposureAdaptation", float);
		bindData.compensation = *CvarGet("exposureCompensation", float);
		bindData.minLuminance = std::clamp(*CvarGet("autoExposureMinLuminance", float), -20.f, 4.f);
		list.BindConstants("bindData", bindData);

		list.Dispatch(1, 1, 1);

		// Materials are white until they're loaded, so the brightness isn't final before that.
		resetPending = !metered || !list.HasValidPipeline() || (jump && loading);
	});

	return exposureTag;
}
