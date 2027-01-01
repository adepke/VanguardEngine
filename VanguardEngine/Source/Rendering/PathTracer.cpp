// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/PathTracer.h>
#include <Rendering/Device.h>
#include <Rendering/CommandList.h>
#include <Rendering/RenderGraph.h>
#include <Rendering/RenderPass.h>
#include <Rendering/RenderPipeline.h>
#include <Rendering/RenderComponents.h>
#include <Rendering/AccelerationStructures.h>
#include <Rendering/Atmosphere.h>
#include <Rendering/ParticipatingMedia.h>
#include <Rendering/Clouds.h>
#include <Rendering/Renderer.h>
#include <Rendering/Object.h>
#include <Core/CoreComponents.h>
#include <Core/ConsoleVariable.h>
#include <Core/CommandLine.h>
#include <Core/Globals.h>

#include <algorithm>
#include <span>

// See PathTracing/Lights.hlsli.
struct PathTracerLight
{
	XMFLOAT3 position;
	float sourceRadius = 0.f;
	XMFLOAT3 irradiance;
	float padding = 0.f;
};

template <typename T>
static void AppendState(std::vector<std::byte>& state, std::span<const T> data)
{
	const auto bytes = std::as_bytes(data);
	state.insert(state.end(), bytes.begin(), bytes.end());
}

template <typename T>
static void AppendState(std::vector<std::byte>& state, const T& data)
{
	AppendState(state, std::span<const T>{ &data, 1 });
}

PathTracer::~PathTracer()
{
	if (!device)
	{
		return;
	}

	auto& resourceManager = device->GetResourceManager();

	for (const auto texture : { accumulation, specularAlbedo, cloudBounds })
	{
		if (resourceManager.Valid(texture))
		{
			resourceManager.Destroy(texture);
		}
	}
}

void PathTracer::Initialize(RenderDevice* inDevice)
{
	device = inDevice;

	CvarCreate("pathTracerEnabled", "Enables the reference path tracer (requires rayTracingEnabled). 0=off, 1=on", 0);
	CvarCreate("pathTracerSplit", "Where the path traced part of the image starts, everything to the left of it is raster. 0=only path traced, 1=only raster", 0.5f);
	CvarCreate("pathTracerSamplesPerFrame", "Path traced samples per pixel in each frame. More is slower, but converges in less time overall", 1);
	CvarCreate("pathTracerSampleLimit", "Stops path tracing after this many samples per pixel. 0=never", 0);
	CvarCreate("pathTracerMaxBounces", "Hard limit on how often path traced light can bounce, including off the air and clouds. Paths usually end sooner, once they stop mattering", 1024);
	CvarCreate("pathTracerJitter", "Antialiasing of path traced images. 0=off, 1=on", 1);

	// Only for validating the path tracer itself.
	CvarCreate("pathTracerCloudExactPhase", "Keeps the narrow forward scattering of clouds for the entire path, instead of only until the first wide scattering. Extremely noisy, for validation", 0);
	CvarCreate("pathTracerFurnace", "Path tracer validation, replaces all lights with a uniform white environment. Everything that doesn't absorb light must disappear. 0=off, 1=on", 0);
	CvarCreate("pathTracerMaterialMode", "Path tracer validation, changes all materials. 0=normal, 1=no multiple scattering compensation, 2=only diffuse", 0);
	CvarCreate("pathTracerSampler", "Path tracer validation, selects the random numbers. 0=Sobol, 1=white noise", 0);
	CvarCreate("pathTracerSunSampling", "Path tracer validation, selects how surfaces find the sun. All must converge to the same image. 0=MIS, 1=only light sampling, 2=only BSDF sampling", 0);
	CvarCreate("pathTracerColorChannel", "Path tracer validation, only traces a single color channel. Must converge to the same values. 0=all, 1=red, 2=green, 3=blue", 0);

	specularAlbedo = device->GetResourceManager().Create(TextureDescription{
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.width = specularAlbedoSize,
		.height = specularAlbedoSize,
		.format = DXGI_FORMAT_R32G32_FLOAT
	}, VGText("Path tracer specular albedo"));

	cloudBounds = device->GetResourceManager().Create(TextureDescription{
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.width = cloudGridSize,
		.height = cloudGridSize,
		.depth = cloudGridHeight,
		.format = DXGI_FORMAT_R32G32_FLOAT
	}, VGText("Path tracer cloud bounds"));
}

bool PathTracer::IsSupported() const
{
	return device->supportsRayTracing && *CvarGet("rayTracingEnabled", int) != 0;
}

bool PathTracer::IsEnabled() const
{
	return IsSupported() && *CvarGet("pathTracerEnabled", int) != 0;
}

void PathTracer::EnsureAccumulation(uint32_t width, uint32_t height)
{
	if (width == accumulationWidth && height == accumulationHeight)
	{
		return;
	}

	Release();

	accumulation = device->GetResourceManager().Create(TextureDescription{
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.width = width,
		.height = height,
		.format = DXGI_FORMAT_R32G32B32A32_FLOAT
	}, VGText("Path tracer accumulation"));

	accumulationWidth = width;
	accumulationHeight = height;
}

void PathTracer::Release()
{
	auto& resourceManager = device->GetResourceManager();
	if (resourceManager.Valid(accumulation))
	{
		// Could still be in use by the last frames.
		resourceManager.AddFrameResource(device->GetFrameIndex(), accumulation);
		accumulation = {};
	}

	accumulationWidth = 0;
	accumulationHeight = 0;
	sampleCount = 0;
	accumulationHasImage = false;
}

void PathTracer::Invalidate()
{
	sampleCount = 0;
	specularAlbedoValid = false;
	cloudBoundsValid = false;
}

RenderResource PathTracer::Render(RenderGraph& graph, const entt::registry& registry, const AtmosphereData& atmosphere, const AccelerationStructureResources& asResources,
	const PathTracerInputs& inputs)
{
	VGScopedCPUStat("Path Tracer");

	const uint32_t width = device->renderWidth;
	const uint32_t height = device->renderHeight;

	EnsureAccumulation(width, height);

	// The raster light buffer has a range limit and other data that isn't physically based, so don't reuse that.

	std::vector<PathTracerLight> lights;
	std::vector<PathTracerLight> directionalLights;
	registry.view<const TransformComponent, const LightComponent>().each([&](auto entity, const auto& transform, const auto& light)
	{
		if (light.type == LightType::Point)
		{
			// Lights that don't emit anything would only waste samples.
			if (light.intensity > 0.f && (light.color.x > 0.f || light.color.y > 0.f || light.color.z > 0.f))
			{
				lights.emplace_back(PathTracerLight{
					.position = transform.translation,
					.sourceRadius = light.sourceRadius,
					.irradiance = { light.color.x * light.intensity, light.color.y * light.intensity, light.color.z * light.intensity }
				});
			}
		}

		else if (light.type == LightType::Directional)
		{
			const auto direction = ComputeLightDirection(transform);
			directionalLights.emplace_back(PathTracerLight{
				.position = { -direction.x, -direction.y, -direction.z },
				.irradiance = { light.color.x * atmosphere.solarIrradiance.x, light.color.y * atmosphere.solarIrradiance.y, light.color.z * atmosphere.solarIrradiance.z }
			});
		}
	});

	const bool furnace = *CvarGet("pathTracerFurnace", int) != 0;
	if (furnace)
	{
		lights.clear();
		directionalLights.clear();
	}

	const auto pointLightCount = static_cast<uint32_t>(lights.size());
	const auto directionalLightCount = static_cast<uint32_t>(directionalLights.size());
	lights.insert(lights.end(), directionalLights.begin(), directionalLights.end());
	if (lights.empty())
	{
		lights.emplace_back();  // Buffers can't be empty.
	}

	auto& resourceManager = device->GetResourceManager();
	const auto lightBuffer = resourceManager.Create(BufferDescription{
		.updateRate = ResourceFrequency::Dynamic,
		.bindFlags = BindFlag::ShaderResource,
		.accessFlags = AccessFlag::CPUWrite,
		.size = lights.size(),
		.stride = sizeof(PathTracerLight)
	}, VGText("Path tracer light buffer"));
	resourceManager.AddFrameResource(device->GetFrameIndex(), lightBuffer);
	resourceManager.Write(lightBuffer, lights);

	const auto mediaVolumeCount = static_cast<uint32_t>(inputs.mediaNoise ? inputs.mediaVolumes.size() : 0);
	std::optional<BufferHandle> mediaVolumeBuffer;
	if (mediaVolumeCount > 0)
	{
		mediaVolumeBuffer = resourceManager.Create(BufferDescription{
			.updateRate = ResourceFrequency::Dynamic,
			.bindFlags = BindFlag::ShaderResource,
			.accessFlags = AccessFlag::CPUWrite,
			.size = mediaVolumeCount,
			.stride = sizeof(MediaVolume)
		}, VGText("Path tracer media volumes"));
		resourceManager.AddFrameResource(device->GetFrameIndex(), *mediaVolumeBuffer);
		resourceManager.Write(*mediaVolumeBuffer, inputs.mediaVolumes);
	}

	const auto maxBounces = static_cast<uint32_t>(std::max(*CvarGet("pathTracerMaxBounces", int), 0));

	auto traceLayout = RenderPipelineLayout{}
		.ComputeShader({ "PathTracing/PathTrace", "Main" })
		.ForceOptimization();  // Too slow to be usable otherwise.
	// Leaves out everything that the scene doesn't have.
	if (pointLightCount > 0)
		traceLayout.Macro({ "POINT_LIGHTS" });
	if (mediaVolumeCount > 0)
		traceLayout.Macro({ "MEDIA_VOLUMES" });
	if (inputs.weather.coverage > 0.f)
		traceLayout.Macro({ "CLOUDS" });
	if (*CvarGet("pathTracerCloudExactPhase", int) != 0)
		traceLayout.Macro({ "CLOUD_EXACT_PHASE" });
	if (*CvarGet("pathTracerJitter", int) != 0)
		traceLayout.Macro({ "JITTER" });
	if (furnace)
		traceLayout.Macro({ "FURNACE" });
	if (*CvarGet("pathTracerSampler", int) == 1)
		traceLayout.Macro({ "WHITE_NOISE" });
	if (const int sunSampling = *CvarGet("pathTracerSunSampling", int); sunSampling == 1)
		traceLayout.Macro({ "SUN_LIGHT_SAMPLING_ONLY" });
	else if (sunSampling == 2)
		traceLayout.Macro({ "SUN_BSDF_SAMPLING_ONLY" });
	if (const int channel = *CvarGet("pathTracerColorChannel", int); channel >= 1 && channel <= 3)
		traceLayout.Macro({ "FORCED_CHANNEL", channel - 1 });
	if (const int materialMode = *CvarGet("pathTracerMaterialMode", int); materialMode == 1)
		traceLayout.Macro({ "NO_ENERGY_COMPENSATION" });
	else if (materialMode == 2)
		traceLayout.Macro({ "LAMBERT_ONLY" });

	const XMFLOAT2 wind = { inputs.weather.windDirection.x * inputs.weather.windStrength, inputs.weather.windDirection.y * inputs.weather.windStrength };
	const auto time = static_cast<float>(Renderer::Get().GetAppTime());

	// Start over if anything changed. This compares the actual contents, since some components are updated every frame without changing.

	std::vector<std::byte> newState;
	AppendState(newState, globalViewMatrix);
	AppendState(newState, globalProjectionMatrix);
	AppendState(newState, atmosphere);
	AppendState(newState, std::span<const PathTracerLight>{ lights });
	AppendState(newState, pointLightCount);
	AppendState(newState, std::span<const D3D12_RAYTRACING_INSTANCE_DESC>{ asResources.instances });
	AppendState(newState, inputs.materialVersion);
	AppendState(newState, std::span<const MediaVolume>{ inputs.mediaVolumes });
	AppendState(newState, maxBounces);
	AppendState(newState, inputs.weather.coverage);
	// Nothing else about the clouds matters without coverage. Otherwise wind would keep restarting clear skies.
	if (inputs.weather.coverage > 0.f)
	{
		// Time has no effect without wind.
		AppendState(newState, XMFLOAT2{ wind.x * time, wind.y * time });
		AppendState(newState, wind);
		AppendState(newState, inputs.weather.precipitation);
		AppendState(newState, inputs.cloudDensityMultiplier);
	}
	AppendState(newState, std::hash<RenderPipelineLayout>{}(traceLayout));  // All of the other settings.

	if (newState != sceneState)
	{
		sceneState = std::move(newState);
		sampleCount = 0;
		cloudBoundsValid = false;
	}

	const auto specularAlbedoTag = graph.Import(specularAlbedo);
	if (!specularAlbedoValid)
	{
		auto& albedoPass = graph.AddPass("Path Tracer Specular Albedo Pass", ExecutionQueue::Compute);
		albedoPass.Write(specularAlbedoTag, TextureView{}.UAV("", 0));
		albedoPass.Bind([this, specularAlbedoTag](CommandList& list, RenderPassResources& resources)
		{
			list.BindPipeline(RenderPipelineLayout{}
				.ComputeShader({ "PathTracing/SpecularAlbedo", "Main" })
				.ForceOptimization());

			struct {
				uint32_t outputTexture;
			} bindData;

			bindData.outputTexture = resources.Get(specularAlbedoTag);

			list.BindConstants("bindData", bindData);
			list.Dispatch((specularAlbedoSize + 7) / 8, (specularAlbedoSize + 7) / 8, 1);

			specularAlbedoValid = list.HasValidPipeline();
		});
	}

	const auto cloudBoundsTag = graph.Import(cloudBounds);
	if (!cloudBoundsValid)
	{
		auto& boundsPass = graph.AddPass("Path Tracer Cloud Bounds Pass", ExecutionQueue::Compute);
		boundsPass.Read(inputs.clouds.weather, ResourceBind::SRV);
		boundsPass.Write(cloudBoundsTag, TextureView{}.UAV("", 0));
		boundsPass.Bind([this, cloudBoundsTag, weatherTag = inputs.clouds.weather](CommandList& list, RenderPassResources& resources)
		{
			list.BindPipeline(RenderPipelineLayout{}
				.ComputeShader({ "PathTracing/CloudBounds", "Main" })
				.ForceOptimization());

			struct {
				uint32_t weatherTexture;
				uint32_t outputTexture;
			} bindData;

			bindData.weatherTexture = resources.Get(weatherTag);
			bindData.outputTexture = resources.Get(cloudBoundsTag);

			list.BindConstants("bindData", bindData);
			list.Dispatch(cloudGridSize / 8, cloudGridSize / 8, cloudGridHeight);

			cloudBoundsValid = list.HasValidPipeline();
		});
	}

	auto samples = static_cast<uint32_t>(std::clamp(*CvarGet("pathTracerSamplesPerFrame", int), 1, 64));
	if (const int limit = *CvarGet("pathTracerSampleLimit", int); limit > 0)
	{
		samples = std::min(samples, static_cast<uint32_t>(limit) - std::min(sampleCount, static_cast<uint32_t>(limit)));
	}

	const auto accumulationTag = graph.Import(accumulation);

	if (samples > 0)
	{
		const auto lightBufferTag = graph.Import(lightBuffer);
		const auto mediaVolumeTag = mediaVolumeBuffer ? std::make_optional(graph.Import(*mediaVolumeBuffer)) : std::nullopt;
		const auto mediaNoiseTag = inputs.mediaNoise;
		const auto tlasTag = asResources.valid ? std::make_optional(asResources.tlasTag) : std::nullopt;

		auto& tracePass = graph.AddPass("Path Trace Pass", ExecutionQueue::Compute);
		tracePass.Read(inputs.cameraBuffer, ResourceBind::SRV);
		tracePass.Read(inputs.objectBuffer, ResourceBind::SRV);
		tracePass.Read(inputs.vertexPositionBuffer, ResourceBind::SRV);
		tracePass.Read(inputs.vertexExtraBuffer, ResourceBind::SRV);
		tracePass.Read(inputs.materialBuffer, ResourceBind::SRV);
		tracePass.Read(inputs.atmosphereBuffer, ResourceBind::SRV);
		tracePass.Read(specularAlbedoTag, ResourceBind::SRV);
		tracePass.Read(lightBufferTag, ResourceBind::SRV);
		if (tlasTag)
			tracePass.Read(*tlasTag, ResourceBind::AS);
		if (mediaVolumeTag)
		{
			tracePass.Read(*mediaVolumeTag, ResourceBind::SRV);
			tracePass.Read(*mediaNoiseTag, ResourceBind::SRV);
		}
		const auto cloudTags = inputs.clouds;
		tracePass.Read(cloudBoundsTag, ResourceBind::SRV);
		tracePass.Read(cloudTags.weather, ResourceBind::SRV);
		tracePass.Read(cloudTags.baseShapeNoise, ResourceBind::SRV);
		tracePass.Read(cloudTags.detailShapeNoise, ResourceBind::SRV);
		tracePass.Read(cloudTags.curlNoise, ResourceBind::SRV);
		tracePass.Read(cloudTags.cloudsCirrus, ResourceBind::SRV);
		tracePass.Write(accumulationTag, TextureView{}.UAV("", 0));
		tracePass.Bind([=, this, cloudDensityMultiplier = inputs.cloudDensityMultiplier, cloudCoverage = inputs.weather.coverage](CommandList& list, RenderPassResources& resources)
		{
			list.BindPipeline(traceLayout);

			struct {
				uint32_t accumulationTexture;
				uint32_t accelerationStructure;
				uint32_t cameraBuffer;
				uint32_t cameraIndex;
				// Boundary
				uint32_t objectBuffer;
				uint32_t vertexPositionBuffer;
				uint32_t vertexExtraBuffer;
				uint32_t indexBuffer;
				// Boundary
				uint32_t materialBuffer;
				uint32_t lightBuffer;
				uint32_t pointLightCount;
				uint32_t directionalLightCount;
				// Boundary
				uint32_t atmosphereBuffer;
				uint32_t specularAlbedoTexture;
				uint32_t resolution[2];
				// Boundary
				uint32_t tileOffset[2];
				uint32_t sampleIndex;
				uint32_t maxBounces;
				// Boundary
				uint32_t mediaVolumeBuffer;
				uint32_t mediaVolumeCount;
				uint32_t mediaNoiseTexture;
				uint32_t cloudBoundsTexture;
				// Boundary
				uint32_t cloudWeatherTexture;
				uint32_t cloudBaseNoiseTexture;
				uint32_t cloudDetailNoiseTexture;
				uint32_t cloudCurlNoiseTexture;
				// Boundary
				XMFLOAT2 cloudWind;
				float cloudTime;
				float cloudDensityMultiplier;
				// Boundary
				float cloudCoverage;
				uint32_t cloudCirrusTexture;
				uint32_t hasPreviousImage;
			} bindData{};

			bindData.accumulationTexture = resources.Get(accumulationTag);
			bindData.accelerationStructure = tlasTag ? resources.Get(*tlasTag) : 0;
			bindData.cameraBuffer = resources.Get(inputs.cameraBuffer);
			bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
			bindData.objectBuffer = resources.Get(inputs.objectBuffer);
			bindData.vertexPositionBuffer = resources.Get(inputs.vertexPositionBuffer);
			bindData.vertexExtraBuffer = resources.Get(inputs.vertexExtraBuffer);
			// Always in a state that shaders can read from, so this isn't tracked by the graph.
			bindData.indexBuffer = device->GetResourceManager().Get(inputs.indexBuffer).SRV->bindlessIndex;
			bindData.materialBuffer = resources.Get(inputs.materialBuffer);
			bindData.lightBuffer = resources.Get(lightBufferTag);
			bindData.pointLightCount = pointLightCount;
			bindData.directionalLightCount = directionalLightCount;
			bindData.atmosphereBuffer = resources.Get(inputs.atmosphereBuffer);
			bindData.specularAlbedoTexture = resources.Get(specularAlbedoTag);
			bindData.resolution[0] = width;
			bindData.resolution[1] = height;
			bindData.maxBounces = maxBounces;
			bindData.mediaVolumeBuffer = mediaVolumeTag ? resources.Get(*mediaVolumeTag) : 0;
			bindData.mediaVolumeCount = mediaVolumeCount;
			bindData.mediaNoiseTexture = mediaVolumeTag ? resources.Get(*mediaNoiseTag) : 0;
			bindData.cloudBoundsTexture = resources.Get(cloudBoundsTag);
			bindData.cloudWeatherTexture = resources.Get(cloudTags.weather);
			bindData.cloudBaseNoiseTexture = resources.Get(cloudTags.baseShapeNoise);
			bindData.cloudDetailNoiseTexture = resources.Get(cloudTags.detailShapeNoise);
			bindData.cloudCurlNoiseTexture = resources.Get(cloudTags.curlNoise);
			bindData.cloudWind = wind;
			bindData.cloudTime = time;
			bindData.cloudDensityMultiplier = cloudDensityMultiplier;
			bindData.cloudCoverage = cloudCoverage;
			bindData.cloudCirrusTexture = resources.Get(cloudTags.cloudsCirrus);
			// Only affects noise, but captures have to be reproducible.
			bindData.hasPreviousImage = accumulationHasImage && !GCommandLineOptions.headless;

			// Split up the work, so that Windows doesn't kill the application if a single dispatch would take too long.
			constexpr uint32_t tileSize = 512;
			static_assert(tileSize % 8 == 0, "Tiles must be evenly divisible by the group size.");

			for (uint32_t sample = 0; sample < samples; ++sample)
			{
				bindData.sampleIndex = sampleCount + sample;

				for (uint32_t y = 0; y < height; y += tileSize)
				{
					for (uint32_t x = 0; x < width; x += tileSize)
					{
						bindData.tileOffset[0] = x;
						bindData.tileOffset[1] = y;
						list.BindConstants("bindData", bindData);
						list.Dispatch((std::min(width - x, tileSize) + 7) / 8, (std::min(height - y, tileSize) + 7) / 8, 1);
					}
				}

				list.UAVBarrier(resources.GetTexture(accumulationTag));
				list.FlushBarriers();
			}

			// Nothing was traced if the shader failed to compile.
			if (list.HasValidPipeline())
			{
				sampleCount += samples;
				accumulationHasImage = true;
			}
		});
	}

	auto& resolvePass = graph.AddPass("Path Trace Resolve Pass", ExecutionQueue::Compute);
	const auto outputTag = resolvePass.Create(TransientTextureDescription{
		.format = DXGI_FORMAT_R16G16B16A16_FLOAT
	}, VGText("Path tracer output HDR sRGB"));
	resolvePass.Read(accumulationTag, ResourceBind::SRV);
	resolvePass.Write(outputTag, TextureView{}.UAV("", 0));
	resolvePass.Bind([accumulationTag, outputTag, width, height](CommandList& list, RenderPassResources& resources)
	{
		list.BindPipeline(RenderPipelineLayout{}
			.ComputeShader({ "PathTracing/Resolve", "Main" }));

		struct {
			uint32_t accumulationTexture;
			uint32_t outputTexture;
		} bindData;

		bindData.accumulationTexture = resources.Get(accumulationTag);
		bindData.outputTexture = resources.Get(outputTag);

		list.BindConstants("bindData", bindData);
		list.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
	});

	return outputTag;
}
