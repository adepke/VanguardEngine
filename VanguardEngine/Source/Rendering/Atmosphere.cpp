// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/Atmosphere.h>
#include <Rendering/Device.h>
#include <Rendering/Renderer.h>
#include <Rendering/RenderGraph.h>
#include <Rendering/RenderPass.h>
#include <Rendering/ResourceManager.h>
#include <Rendering/ShaderStructs.h>
#include <Rendering/AccelerationStructures.h>
#include <Rendering/RenderUtils.h>
#include <Core/CoreComponents.h>
#include <Rendering/RenderComponents.h>

#include <vector>
#include <cmath>
#include <optional>

// Must match SkyVolume.hlsli.
constexpr uint32_t skyVolumeWidth = 240;
constexpr uint32_t skyVolumeHeight = 136;
constexpr uint32_t skyVolumeDepth = 64;

Atmosphere::~Atmosphere()
{
	device->GetResourceManager().Destroy(modelBuffer);
	device->GetResourceManager().Destroy(luminanceTexture);
	for (const auto volume : skyVisibilityVolumes)
		device->GetResourceManager().Destroy(volume);
}

void Atmosphere::Initialize(RenderDevice* inDevice, entt::registry& registry)
{
	device = inDevice;

	CvarCreate("atmosphereVisibility", "Controls rendering of volumetric light shafts in the atmosphere. 0=off, 1=on", 1);
	CvarCreate("atmosphereVisibilityContributeGeometry", "Geometry casts volumetric light shafts. 0=off, 1=on", 1);
	CvarCreate("atmosphereVisibilityContributeClouds", "Clouds cast volumetric light shafts, requires cloudShadowMapEnabled. 0=off, 1=on", 1);

	skyAmbientPrecomputeLayout = RenderPipelineLayout{}
		.ComputeShader({ "Atmosphere/SkyAmbientPrecompute", "Main" });

	luminancePrecomputeLayout = RenderPipelineLayout{}
		.ComputeShader({ "Atmosphere/Luminance", "Main" });

	skyTransmittanceLayout = RenderPipelineLayout{}
		.ComputeShader({ "Atmosphere/SkyLuts", "TransmittanceMain" });

	skyMultipleScatteringLayout = RenderPipelineLayout{}
		.ComputeShader({ "Atmosphere/SkyLuts", "MultipleScatteringMain" });

	skyViewLayout = RenderPipelineLayout{}
		.ComputeShader({ "Atmosphere/SkyLuts", "SkyViewMain" });

	skyIrradianceLayout = RenderPipelineLayout{}
		.ComputeShader({ "Atmosphere/SkyLuts", "IrradianceMain" });

	BufferDescription modelDesc{
		.updateRate = ResourceFrequency::Static,
		.bindFlags = BindFlag::ShaderResource,
		.accessFlags = AccessFlag::CPUWrite,
		.size = 1,
		.stride = sizeof(AtmosphereData)
	};

	modelBuffer = device->GetResourceManager().Create(modelDesc, VGText("Atmosphere model data"));

	TextureDescription luminanceDesc{
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.width = luminanceTextureSize,
		.height = luminanceTextureSize,
		.depth = 6,  // Texture cube.
		.format = DXGI_FORMAT_R16G16B16A16_FLOAT,
		.mipMapping = true,
		.array = true
	};

	luminanceTexture = device->GetResourceManager().Create(luminanceDesc, VGText("Atmosphere luminance"));

	for (auto& volume : skyVisibilityVolumes)
	{
		volume = device->GetResourceManager().Create(TextureDescription{
			.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
			.accessFlags = AccessFlag::GPUWrite,
			.width = skyVolumeWidth,
			.height = skyVolumeHeight,
			.depth = skyVolumeDepth,
			.format = DXGI_FORMAT_R16G16_FLOAT
		}, VGText("Sky visibility volume"));
	}

	// Earth's atmosphere, from Hillaire and Bruneton.
	XMFLOAT3 rayleighScattering = { 0.005802f, 0.013558f, 0.0331f };
	float mieScattering = 0.003996f;  // Matches the default haze in the editor.
	float mieExtinction = 1.11f * mieScattering;
	XMFLOAT3 ozoneAbsorption = { 0.00065f, 0.001881f, 0.000085f };

	model.radiusTop = 6460.f;  // Kilometers.
	model.rayleighDensity.width = 0.f;
	model.rayleighDensity.exponentialCoefficient = 1.f;
	model.rayleighDensity.exponentialScale = -1.f / 8.f;
	model.rayleighDensity.heightScale = 0.f;
	model.rayleighDensity.offset = 0.f;
	model.rayleighScattering = rayleighScattering;
	model.mieDensity.width = 0.f;
	model.mieDensity.exponentialCoefficient = 1.f;
	model.mieDensity.exponentialScale = -1.f / 1.2f;
	model.mieDensity.heightScale = 0.f;
	model.mieDensity.offset = 0.f;
	model.mieScattering = { mieScattering, mieScattering, mieScattering };
	model.mieExtinction = { mieExtinction, mieExtinction, mieExtinction };
	model.absorptionDensity.width = 25.f;
	model.absorptionDensity.exponentialCoefficient = 0.f;
	model.absorptionDensity.exponentialScale = 0.f;
	model.absorptionDensity.heightScale = 1.f / 15.f;
	model.absorptionDensity.offset = -2.f / 3.f;
	model.absorptionExtinction = ozoneAbsorption;
	model.surfaceColor = { 0.1f, 0.1f, 0.1f };
	model.solarIrradiance = { 1.474f, 1.8504f, 1.91198f };

	sunLight = registry.create();
	registry.emplace<NameComponent>(sunLight, "Sun");
	registry.emplace<TransformComponent>(sunLight);
	// Note that directional light colors act as a multiplier against the sun, unlike other light types.
	registry.emplace<LightComponent>(sunLight, LightComponent{ .type = LightType::Directional, .color = { 1.f, 1.f, 1.f } });
	registry.emplace<TimeOfDayComponent>(sunLight, TimeOfDayComponent{ .solarZenithAngle = 0.f, .speed = 1.f, .animation = TimeOfDayAnimation::Oscillate });
}

AtmosphereResources Atmosphere::RenderSkyLuts(RenderGraph& graph, RenderResource cameraBuffer, const entt::registry& registry)
{
	const auto sunDirection = GetSunDirection(registry);

	AtmosphereResources atmosphereResources;
	atmosphereResources.modelBuffer = graph.Import(modelBuffer);

	if (dirty)
	{
		device->GetResourceManager().Write(modelBuffer, model);
		dirty = false;
	}

	// These sizes must match Sky.hlsli.
	const auto createLut = [](RenderPass& pass, uint32_t width, uint32_t height, const std::wstring& name)
	{
		const auto lut = pass.Create(TransientTextureDescription{
			.width = width,
			.height = height,
			.format = DXGI_FORMAT_R16G16B16A16_FLOAT
		}, name);
		pass.Write(lut, TextureView{}.UAV("", 0));
		return lut;
	};

	auto& luts = atmosphereResources;

	const auto bindPass = [=, &luts](RenderPass& pass, const RenderPipelineLayout& layout, uint32_t dispatchX, uint32_t dispatchY,
		RenderResource output, bool readTransmittance, bool readMultipleScattering)
	{
		pass.Read(luts.modelBuffer, ResourceBind::SRV);
		pass.Read(cameraBuffer, ResourceBind::SRV);
		if (readTransmittance)
			pass.Read(luts.transmittance, ResourceBind::SRV);
		if (readMultipleScattering)
			pass.Read(luts.multipleScattering, ResourceBind::SRV);

		pass.Bind([=, &layout, modelBufferTag = luts.modelBuffer, transmittance = luts.transmittance, multipleScattering = luts.multipleScattering]
			(CommandList& list, RenderPassResources& resources)
		{
			struct
			{
				XMFLOAT3 sunDirection;
				uint32_t atmosphereBuffer;
				uint32_t cameraBuffer;
				uint32_t cameraIndex;
				uint32_t transmittanceLut;
				uint32_t multipleScatteringLut;
				uint32_t outputTexture;
			} bindData;

			bindData.atmosphereBuffer = resources.Get(modelBufferTag);
			bindData.cameraBuffer = resources.Get(cameraBuffer);
			bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
			bindData.sunDirection = sunDirection;
			bindData.transmittanceLut = readTransmittance ? resources.Get(transmittance) : 0;
			bindData.multipleScatteringLut = readMultipleScattering ? resources.Get(multipleScattering) : 0;
			bindData.outputTexture = resources.Get(output, "");

			list.BindPipeline(layout);
			list.BindConstants("bindData", bindData);
			list.Dispatch(dispatchX, dispatchY, 1);
		});
	};

	auto& transmittancePass = graph.AddPass("Sky Transmittance LUT Pass", ExecutionQueue::Compute);
	luts.transmittance = createLut(transmittancePass, 256, 64, VGText("Sky transmittance LUT"));
	bindPass(transmittancePass, skyTransmittanceLayout, 256 / 8, 64 / 8, luts.transmittance, false, false);

	auto& multipleScatteringPass = graph.AddPass("Sky Multiple Scattering LUT Pass", ExecutionQueue::Compute);
	luts.multipleScattering = createLut(multipleScatteringPass, 32, 32, VGText("Sky multiple scattering LUT"));
	bindPass(multipleScatteringPass, skyMultipleScatteringLayout, 32, 32, luts.multipleScattering, true, false);

	auto& skyViewPass = graph.AddPass("Sky View LUT Pass", ExecutionQueue::Compute);
	luts.skyView = createLut(skyViewPass, 192, 108, VGText("Sky view LUT"));
	bindPass(skyViewPass, skyViewLayout, 192 / 8, (108 + 7) / 8, luts.skyView, true, true);

	auto& irradiancePass = graph.AddPass("Sky Irradiance LUT Pass", ExecutionQueue::Compute);
	luts.irradiance = createLut(irradiancePass, 64, 2, VGText("Sky irradiance LUT"));
	bindPass(irradiancePass, skyIrradianceLayout, 64, 2, luts.irradiance, true, true);

	return luts;
}

SkyVolumeResources Atmosphere::RenderSkyVolume(RenderGraph& graph, const AtmosphereResources& atmosphereResources, RenderResource cameraBuffer,
	RenderResource depthStencil, const std::optional<CloudShadowResources>& cloudShadows, const std::optional<RenderResource>& accelerationStructure,
	bool renderShadows, XMFLOAT3 sunDirection, float globalWeatherCoverage)
{
	struct BindData
	{
		XMFLOAT3 sunDirection;
		uint32_t atmosphereBuffer;
		uint32_t cameraBuffer;
		uint32_t cameraIndex;
		float globalWeatherCoverage;
		uint32_t cloudShadowMap;
		uint32_t cloudShadowCascadeBuffer;
		uint32_t visibilityVolume;
		uint32_t visibilityHistory;
		uint32_t accelerationStructure;
		uint32_t geometryDepthTexture;
		uint32_t blueNoiseTexture;
		uint32_t frame;
		uint32_t transmittanceLut;
		uint32_t multipleScatteringLut;
		uint32_t outputScattering;
		uint32_t outputTransmittance;
		uint32_t outputSkyShadow;
		uint32_t outputGroundShadow;
	};

	const auto readShared = [&](RenderPass& pass)
	{
		pass.Read(atmosphereResources.modelBuffer, ResourceBind::SRV);
		pass.Read(cameraBuffer, ResourceBind::SRV);
		if (cloudShadows)
		{
			pass.Read(cloudShadows->shadowMap, ResourceBind::SRV);
			pass.Read(cloudShadows->cascadeBuffer, ResourceBind::SRV);
		}
	};

	const auto bindShared = [=](RenderPassResources& resources)
	{
		BindData bindData{};
		bindData.atmosphereBuffer = resources.Get(atmosphereResources.modelBuffer);
		bindData.cameraBuffer = resources.Get(cameraBuffer);
		bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
		bindData.sunDirection = sunDirection;
		bindData.globalWeatherCoverage = globalWeatherCoverage;
		bindData.cloudShadowMap = cloudShadows ? resources.Get(cloudShadows->shadowMap) : 0;
		bindData.cloudShadowCascadeBuffer = cloudShadows ? resources.Get(cloudShadows->cascadeBuffer) : 0;
		return bindData;
	};

	RenderResource visibilityTag;
	if (renderShadows)
	{
		const auto historyTag = graph.Import(skyVisibilityVolumes[skyVisibilityIndex]);
		visibilityTag = graph.Import(skyVisibilityVolumes[1 - skyVisibilityIndex]);
		const auto blueNoiseTag = graph.Import(RenderUtils::Get().blueNoise);

		auto& visibilityPass = graph.AddPass("Sky Visibility Volume Pass", ExecutionQueue::Compute);
		readShared(visibilityPass);
		visibilityPass.Read(historyTag, ResourceBind::SRV);
		visibilityPass.Read(depthStencil, ResourceBind::SRV);
		visibilityPass.Read(blueNoiseTag, ResourceBind::SRV);
		if (accelerationStructure)
			visibilityPass.Read(*accelerationStructure, ResourceBind::AS);
		visibilityPass.Write(visibilityTag, TextureView{}.UAV("", 0));
		visibilityPass.Bind([=, historyValid = skyVisibilityValid](CommandList& list, RenderPassResources& resources)
		{
			auto layout = RenderPipelineLayout{}
				.ComputeShader({ "Atmosphere/SkyVolume", "VisibilityMain" });

			if (accelerationStructure)
				layout.Macro({ "SKY_GEOMETRY_SHADOWS" });

			auto bindData = bindShared(resources);
			bindData.visibilityVolume = resources.Get(visibilityTag, "");
			bindData.visibilityHistory = historyValid ? resources.Get(historyTag) : 0;
			bindData.accelerationStructure = accelerationStructure ? resources.Get(*accelerationStructure) : 0;
			bindData.geometryDepthTexture = resources.Get(depthStencil);
			bindData.blueNoiseTexture = resources.Get(blueNoiseTag);
			bindData.frame = Renderer::Get().GetAppFrame();

			list.BindPipeline(layout);
			list.BindConstants("bindData", bindData);
			list.Dispatch(skyVolumeWidth / 4, skyVolumeHeight / 4, skyVolumeDepth / 4);
		});

		skyVisibilityIndex = 1 - skyVisibilityIndex;
	}

	skyVisibilityValid = renderShadows;

	auto& scatteringPass = graph.AddPass("Sky Volume Pass", ExecutionQueue::Compute);

	const auto createOutput = [&](uint32_t depth, const std::wstring& name)
	{
		const auto output = scatteringPass.Create(TransientTextureDescription{
			.width = skyVolumeWidth,
			.height = skyVolumeHeight,
			.depth = depth,
			.format = DXGI_FORMAT_R16G16B16A16_FLOAT
		}, name);
		scatteringPass.Write(output, TextureView{}.UAV("", 0));
		return output;
	};

	SkyVolumeResources volume;
	volume.scattering = createOutput(skyVolumeDepth, VGText("Sky volume scattering"));
	volume.transmittance = createOutput(skyVolumeDepth, VGText("Sky volume transmittance"));
	volume.skyShadow = createOutput(1, VGText("Sky shadow"));
	volume.groundShadow = createOutput(1, VGText("Sky ground shadow"));

	readShared(scatteringPass);
	scatteringPass.Read(atmosphereResources.transmittance, ResourceBind::SRV);
	scatteringPass.Read(atmosphereResources.multipleScattering, ResourceBind::SRV);
	if (renderShadows)
		scatteringPass.Read(visibilityTag, ResourceBind::SRV);
	scatteringPass.Bind([=](CommandList& list, RenderPassResources& resources)
	{
		auto layout = RenderPipelineLayout{}
			.ComputeShader({ "Atmosphere/SkyVolume", "ScatteringMain" });

		if (renderShadows)
			layout.Macro({ "SKY_SHADOWS" });

		auto bindData = bindShared(resources);
		bindData.visibilityVolume = renderShadows ? resources.Get(visibilityTag) : 0;
		bindData.transmittanceLut = resources.Get(atmosphereResources.transmittance);
		bindData.multipleScatteringLut = resources.Get(atmosphereResources.multipleScattering);
		bindData.outputScattering = resources.Get(volume.scattering, "");
		bindData.outputTransmittance = resources.Get(volume.transmittance, "");
		bindData.outputSkyShadow = resources.Get(volume.skyShadow, "");
		bindData.outputGroundShadow = resources.Get(volume.groundShadow, "");

		list.BindPipeline(layout);
		list.BindConstants("bindData", bindData);
		list.Dispatch(skyVolumeWidth / 8, skyVolumeHeight / 8, 1);
	});

	return volume;
}

XMFLOAT3 Atmosphere::GetSunDirection(const entt::registry& registry) const
{
	const auto* timeOfDay = registry.valid(sunLight) ? registry.try_get<TimeOfDayComponent>(sunLight) : nullptr;
	const float solarZenithAngle = timeOfDay ? timeOfDay->solarZenithAngle : 0.f;

	return { std::sin(solarZenithAngle), 0.f, std::cos(solarZenithAngle) };
}

void Atmosphere::Render(RenderGraph& graph, AtmosphereResources atmosphereResources, CloudResources cloudResources, RenderResource cameraBuffer,
	RenderResource depthStencil, RenderResource outputHDR, const AccelerationStructureResources& asResources, std::optional<RenderResource> mediaVolume,
	const std::optional<MediaShadowResources>& mediaShadows, entt::registry& registry)
{
	const auto sunDirection = GetSunDirection(registry);

	WeatherComponent weatherComp{};
	registry.view<const WeatherComponent>().each([&weatherComp](auto entity, const auto& weather)
	{
		weatherComp = weather;
	});

	const bool skyShadows = *CvarGet("atmosphereVisibility", int) > 0;

	// What casts light shafts.
	std::optional<CloudShadowResources> skyCloudShadows;
	if (skyShadows && *CvarGet("atmosphereVisibilityContributeClouds", int) > 0)
		skyCloudShadows = cloudResources.shadows;
	std::optional<RenderResource> skyAccelerationStructure;
	if (skyShadows && asResources.valid && *CvarGet("atmosphereVisibilityContributeGeometry", int) > 0)
		skyAccelerationStructure = asResources.tlasTag;

	const auto skyVolume = RenderSkyVolume(graph, atmosphereResources, cameraBuffer, depthStencil, skyCloudShadows, skyAccelerationStructure,
		skyShadows, sunDirection, weatherComp.coverage);

	auto& composePass = graph.AddPass("Sky Atmosphere Compose Pass", ExecutionQueue::Compute);
	composePass.Read(skyVolume.scattering, ResourceBind::SRV);
	composePass.Read(skyVolume.transmittance, ResourceBind::SRV);
	composePass.Read(skyVolume.skyShadow, ResourceBind::SRV);
	composePass.Read(skyVolume.groundShadow, ResourceBind::SRV);
	composePass.Read(cameraBuffer, ResourceBind::SRV);
	composePass.Read(atmosphereResources.modelBuffer, ResourceBind::SRV);
	composePass.Read(atmosphereResources.transmittance, ResourceBind::SRV);
	composePass.Read(atmosphereResources.multipleScattering, ResourceBind::SRV);
	composePass.Read(atmosphereResources.skyView, ResourceBind::SRV);
	composePass.Read(atmosphereResources.irradiance, ResourceBind::SRV);
	composePass.Read(cloudResources.cloudsScatteringTransmittance, ResourceBind::SRV);
	composePass.Read(cloudResources.cloudsDepth, ResourceBind::SRV);
	composePass.Read(cloudResources.cloudsCirrus, ResourceBind::SRV);
	if (cloudResources.shadows)
	{
		composePass.Read(cloudResources.shadows->shadowMap, ResourceBind::SRV);
		composePass.Read(cloudResources.shadows->cascadeBuffer, ResourceBind::SRV);
	}
	if (mediaVolume)
		composePass.Read(*mediaVolume, ResourceBind::SRV);
	if (mediaShadows)
	{
		composePass.Read(mediaShadows->rangeTexture, ResourceBind::SRV);
		composePass.Read(mediaShadows->curveTexture, ResourceBind::SRV);
		composePass.Read(mediaShadows->cascadeBuffer, ResourceBind::SRV);
	}
	composePass.Read(depthStencil, ResourceBind::SRV);
	composePass.Write(outputHDR, TextureView{}.UAV("", 0));
	composePass.Bind([&, cameraBuffer, atmosphereResources, cloudResources, depthStencil, outputHDR, sunDirection, weatherComp, skyVolume, skyCloudShadows, mediaVolume, mediaShadows]
		(CommandList& list, RenderPassResources& resources)
	{
		auto composeLayout = RenderPipelineLayout{}
			.ComputeShader({ "Atmosphere/Compose", "Main" });

		const int cloudDebugMode = *CvarGet("cloudDebugVisualization", int);
		if (cloudDebugMode == 1)
			composeLayout.Macro({ "CLOUDS_DEBUG_TRANSMITTANCE" });
		else if (cloudDebugMode == 4)
			composeLayout.Macro({ "CLOUDS_DEBUG_SHADOW" });
		if (mediaVolume)
			composeLayout.Macro({ "MEDIA" });
		if (mediaVolume && *CvarGet("mediaReference", int) > 0)
			composeLayout.Macro({ "MEDIA_REFERENCE" });
		if (mediaShadows)
			composeLayout.Macro({ "MEDIA_SUN_SHADOWS" });

		list.BindPipeline(composeLayout);

		struct {
			XMFLOAT3 sunDirection;
			float globalWeatherCoverage;
			XMFLOAT2 wind;
			float time;
			uint32_t cameraBuffer;
			uint32_t cameraIndex;
			uint32_t atmosphereBuffer;
			uint32_t cloudsScatteringTransmittanceTexture;
			uint32_t cloudsDepthTexture;
			uint32_t cloudsCirrusTexture;
			uint32_t cloudShadowMap;
			uint32_t geometryDepthTexture;
			uint32_t outputTexture;
			uint32_t cloudShadowCascadeBuffer;
			uint32_t skyTransmittanceLut;
			uint32_t skyMultipleScatteringLut;
			uint32_t skyViewLut;
			uint32_t skyIrradianceLut;
			uint32_t skyVolumeScattering;
			uint32_t skyVolumeTransmittance;
			uint32_t skyShadow;
			uint32_t skyGroundShadow;
			uint32_t skyCloudShadowMap;
			uint32_t mediaVolume;
			uint32_t mediaShadowRangeTexture;
			uint32_t mediaShadowCurveTexture;
			uint32_t mediaShadowCascadeBuffer;
		} bindData;

		bindData.cameraBuffer = resources.Get(cameraBuffer);
		bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
		bindData.atmosphereBuffer = resources.Get(atmosphereResources.modelBuffer);
		bindData.cloudsScatteringTransmittanceTexture = resources.Get(cloudResources.cloudsScatteringTransmittance);
		bindData.cloudsDepthTexture = resources.Get(cloudResources.cloudsDepth);
		bindData.cloudsCirrusTexture = resources.Get(cloudResources.cloudsCirrus);
		bindData.cloudShadowMap = cloudResources.shadows ? resources.Get(cloudResources.shadows->shadowMap) : 0;
		bindData.cloudShadowCascadeBuffer = cloudResources.shadows ? resources.Get(cloudResources.shadows->cascadeBuffer) : 0;
		bindData.geometryDepthTexture = resources.Get(depthStencil);
		bindData.outputTexture = resources.Get(outputHDR, "");
		bindData.sunDirection = sunDirection;
		bindData.globalWeatherCoverage = weatherComp.coverage;
		bindData.time = Renderer::Get().GetAppTime();
		bindData.wind = { weatherComp.windDirection.x * weatherComp.windStrength, weatherComp.windDirection.y * weatherComp.windStrength };
		bindData.skyTransmittanceLut = resources.Get(atmosphereResources.transmittance);
		bindData.skyMultipleScatteringLut = resources.Get(atmosphereResources.multipleScattering);
		bindData.skyViewLut = resources.Get(atmosphereResources.skyView);
		bindData.skyIrradianceLut = resources.Get(atmosphereResources.irradiance);
		bindData.skyVolumeScattering = resources.Get(skyVolume.scattering);
		bindData.skyVolumeTransmittance = resources.Get(skyVolume.transmittance);
		bindData.skyShadow = resources.Get(skyVolume.skyShadow);
		bindData.skyGroundShadow = resources.Get(skyVolume.groundShadow);
		bindData.skyCloudShadowMap = skyCloudShadows ? resources.Get(skyCloudShadows->shadowMap) : 0;
		bindData.mediaVolume = mediaVolume ? resources.Get(*mediaVolume) : 0;
		bindData.mediaShadowRangeTexture = mediaShadows ? resources.Get(mediaShadows->rangeTexture) : 0;
		bindData.mediaShadowCurveTexture = mediaShadows ? resources.Get(mediaShadows->curveTexture) : 0;
		bindData.mediaShadowCascadeBuffer = mediaShadows ? resources.Get(mediaShadows->cascadeBuffer) : 0;

		list.BindConstants("bindData", bindData);

		const auto& outputComponent = device->GetResourceManager().Get(resources.GetTexture(outputHDR));
		const auto dispatchX = std::ceil(outputComponent.description.width / 8.f);
		const auto dispatchY = std::ceil(outputComponent.description.height / 8.f);

		list.Dispatch(dispatchX, dispatchY, 1);
	});
}

std::pair<RenderResource, RenderResource> Atmosphere::RenderEnvironmentMap(RenderGraph& graph, AtmosphereResources atmosphereResources, RenderResource cameraBuffer,
	entt::registry& registry)
{
	const auto luminanceTag = graph.Import(luminanceTexture);
	const auto sunDirection = GetSunDirection(registry);

	WeatherComponent weatherComp{};
	registry.view<const WeatherComponent>().each([&weatherComp](auto entity, const auto& weather)
	{
		weatherComp = weather;
	});

	auto& luminancePass = graph.AddPass("Atmosphere Luminance Pass", ExecutionQueue::Compute);
	luminancePass.Read(cameraBuffer, ResourceBind::SRV);
	luminancePass.Read(atmosphereResources.modelBuffer, ResourceBind::SRV);
	luminancePass.Read(atmosphereResources.transmittance, ResourceBind::SRV);
	luminancePass.Read(atmosphereResources.multipleScattering, ResourceBind::SRV);
	luminancePass.Read(atmosphereResources.skyView, ResourceBind::SRV);
	luminancePass.Read(atmosphereResources.irradiance, ResourceBind::SRV);
	luminancePass.Write(luminanceTag, TextureView{}.UAV("", 0));
	luminancePass.Bind([this, cameraBuffer, atmosphereResources, luminanceTag, sunDirection, weatherComp]
		(CommandList& list, RenderPassResources& resources)
	{
		struct
		{
			XMFLOAT3 sunDirection;
			float globalWeatherCoverage;
			uint32_t atmosphereBuffer;
			uint32_t cameraBuffer;
			uint32_t cameraIndex;
			uint32_t transmittanceLut;
			uint32_t multipleScatteringLut;
			uint32_t skyViewLut;
			uint32_t irradianceLut;
			uint32_t luminanceTexture;
		} bindData;

		bindData.sunDirection = sunDirection;
		bindData.globalWeatherCoverage = weatherComp.coverage;
		bindData.atmosphereBuffer = resources.Get(atmosphereResources.modelBuffer);
		bindData.cameraBuffer = resources.Get(cameraBuffer);
		bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
		bindData.transmittanceLut = resources.Get(atmosphereResources.transmittance);
		bindData.multipleScatteringLut = resources.Get(atmosphereResources.multipleScattering);
		bindData.skyViewLut = resources.Get(atmosphereResources.skyView);
		bindData.irradianceLut = resources.Get(atmosphereResources.irradiance);
		bindData.luminanceTexture = resources.Get(luminanceTag);

		list.BindPipeline(luminancePrecomputeLayout);
		list.BindConstants("bindData", bindData);

		list.Dispatch(luminanceTextureSize / 8, luminanceTextureSize / 8, 6);
	});

	// Gather sky ambient lighting at multiple probes, captured in spherical harmonics.
	auto& ambientPass = graph.AddPass("Atmosphere Sky Ambient Precompute Pass", ExecutionQueue::Compute);
	ambientPass.Read(cameraBuffer, ResourceBind::SRV);
	ambientPass.Read(atmosphereResources.modelBuffer, ResourceBind::SRV);
	ambientPass.Read(atmosphereResources.transmittance, ResourceBind::SRV);
	ambientPass.Read(atmosphereResources.multipleScattering, ResourceBind::SRV);
	ambientPass.Read(atmosphereResources.irradiance, ResourceBind::SRV);
	const auto skyAmbient = ambientPass.Create(TransientBufferDescription{
		.updateRate = ResourceFrequency::Static,  // Unordered access.
		.size = 20,
		.stride = sizeof(XMFLOAT3)
	}, VGText("Atmosphere sky ambient"));
	ambientPass.Write(skyAmbient, ResourceBind::UAV);
	ambientPass.Bind([this, cameraBuffer, atmosphereResources, skyAmbient, sunDirection, weatherComp](CommandList& list, RenderPassResources& resources)
	{
		struct
		{
			XMFLOAT3 sunDirection;
			float globalWeatherCoverage;
			uint32_t atmosphereBuffer;
			uint32_t cameraBuffer;
			uint32_t cameraIndex;
			uint32_t transmittanceLut;
			uint32_t multipleScatteringLut;
			uint32_t irradianceLut;
			uint32_t atmosphereIrradianceBuffer;
		} bindData;

		bindData.sunDirection = sunDirection;
		bindData.globalWeatherCoverage = weatherComp.coverage;
		bindData.atmosphereBuffer = resources.Get(atmosphereResources.modelBuffer);
		bindData.cameraBuffer = resources.Get(cameraBuffer);
		bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
		bindData.transmittanceLut = resources.Get(atmosphereResources.transmittance);
		bindData.multipleScatteringLut = resources.Get(atmosphereResources.multipleScattering);
		bindData.irradianceLut = resources.Get(atmosphereResources.irradiance);
		bindData.atmosphereIrradianceBuffer = resources.Get(skyAmbient);

		list.BindPipeline(skyAmbientPrecomputeLayout);
		list.BindConstants("bindData", bindData);

		// One group for each probe.
		list.Dispatch(2, 1, 1);
	});

	return std::make_pair(luminanceTag, skyAmbient);
}

void Atmosphere::GenerateLuminanceMips(RenderGraph& graph, RenderResource luminanceTag)
{
	auto& mipPass = graph.AddPass("Atmosphere Luminance Mip Pass", ExecutionQueue::Compute);
	mipPass.Write(luminanceTag, TextureView{}.UAV("", 0));
	mipPass.Bind([this](CommandList& list, RenderPassResources& resources)
	{
		list.UAVBarrier(luminanceTexture);
		list.FlushBarriers();

		device->GetResourceManager().GenerateMipmaps(list, luminanceTexture);
	});
}
