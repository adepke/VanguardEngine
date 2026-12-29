// Copyright (c) 2019-2022 Andrew Depke

#include <Rendering/ParticipatingMedia.h>
#include <Rendering/Device.h>
#include <Rendering/Object.h>
#include <Rendering/Renderer.h>
#include <Rendering/RenderComponents.h>
#include <Rendering/RenderGraph.h>
#include <Rendering/RenderPass.h>
#include <Rendering/RenderUtils.h>
#include <Core/CoreComponents.h>

#include <algorithm>
#include <cmath>
#include <utility>

constexpr size_t maxVolumes = 128;  // Sets of volumes are stored as 128-bit masks.

// Must match Media.hlsli.
constexpr float mediaRange = 500.f;
constexpr uint32_t noiseSize = 128;

// Must match MediaVolume.hlsli.
constexpr uint32_t mediaVolumeWidth = 240;
constexpr uint32_t mediaVolumeHeight = 136;
constexpr uint32_t mediaVolumeDepth = 128;
constexpr uint32_t mediaLocalVolumeWidth = 120;
constexpr uint32_t mediaLocalVolumeHeight = 68;
constexpr uint32_t mediaLocalVolumeDepth = 64;

// Must match Media.hlsli.
constexpr uint32_t shadowPoints = 32;

constexpr uint32_t shadowResolution = 256;
static_assert(shadowResolution % 8 == 0, "Shadow resolution must be evenly divisible by 8.");

// Width of the first cascade in meters, and the size ratio between adjacent cascades. The last one covers the entire range.
constexpr float shadowExtent = 64.f;
constexpr float shadowCascadeScale = 4.f;

// No sunlight is left once the sun is a few degrees below the horizon. The same as for clouds.
constexpr float sunHorizonCutoff = -0.07f;

// Distance between a point and the box of a volume, 0 if it's inside.
static float GetDistanceToVolume(const MediaVolume& volume, XMFLOAT3 position)
{
	const auto offset = XMVectorSubtract(XMLoadFloat3(&position), XMLoadFloat3(&volume.center));
	const auto getAxisDistance = [&](const XMFLOAT3& axis, float halfSize)
	{
		return std::max(std::abs(XMVectorGetX(XMVector3Dot(offset, XMLoadFloat3(&axis)))) - halfSize, 0.f);
	};

	const float x = getAxisDistance(volume.axisX, volume.halfSize.x);
	const float y = getAxisDistance(volume.axisY, volume.halfSize.y);
	const float z = getAxisDistance(volume.axisZ, volume.halfSize.z);

	return std::sqrt(x * x + y * y + z * z);
}

ParticipatingMedia::~ParticipatingMedia()
{
	auto& resourceManager = device->GetResourceManager();
	resourceManager.Destroy(noise);
	resourceManager.Destroy(shadowRangeTexture);
	resourceManager.Destroy(shadowCascadeBuffer);
	for (const auto& history : { sunVisibility, localVisibility })
	{
		for (const auto texture : history.textures)
		{
			if (resourceManager.Valid(texture))
				resourceManager.Destroy(texture);
		}
	}
}

void ParticipatingMedia::Initialize(RenderDevice* inDevice)
{
	VGScopedCPUStat("Participating Media Initialize");

	device = inDevice;

	CvarCreate("mediaEnabled", "Controls rendering of participating media, such as fog and smoke volumes. 0=off, 1=on", 1);
	CvarCreate("mediaShadowsEnabled", "Participating media casts shadows from the sun. 0=off, 1=on", 1);
	CvarCreate("mediaLocalShadowsEnabled", "Participating media casts shadows from point lights, and geometry casts them onto media. 0=off, 1=on", 1);
	CvarCreate("mediaHistoryWeight", "Fraction of the geometry shadows on participating media to keep from the last frame. At 0 the shadows are blocky, but don't lag behind", 0.875f);
	CvarCreate("mediaReference", "Renders participating media with a very slow ray march for every pixel, for comparisons. 0=off, 1=on", 0);
	CvarCreate("mediaDebugMotion", "Moves all participating media back and forth once per second, by this many meters", 0.f);

	noiseLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaNoise", "Main" });

	shadowMapLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaShadowMap", "Main" });

	sunVisibilityLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaVolume", "SunVisibilityMain" });

	localVisibilityLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaVolume", "LocalVisibilityMain" });

	lightingLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaVolume", "LightingMain" });

	integrationLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaVolume", "IntegrationMain" });

	referenceLayout = RenderPipelineLayout{}
		.ComputeShader({ "Volumetrics/MediaReference", "Main" });

	noise = device->GetResourceManager().Create(TextureDescription{
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.width = noiseSize,
		.height = noiseSize,
		.depth = noiseSize,
		.format = DXGI_FORMAT_R8_UNORM,
		.mipMapping = true
	}, VGText("Participating media noise"));

	shadowRangeTexture = device->GetResourceManager().Create(TextureDescription{
		.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
		.accessFlags = AccessFlag::GPUWrite,
		.width = shadowResolution,
		.height = shadowResolution,
		.depth = shadowCascadeCount,
		.format = DXGI_FORMAT_R32G32_FLOAT,
		.array = true
	}, VGText("Participating media shadow ranges"));

	shadowCascadeBuffer = device->GetResourceManager().Create(BufferDescription{
		.updateRate = ResourceFrequency::Static,
		.bindFlags = BindFlag::ShaderResource,
		.accessFlags = AccessFlag::CPUWrite,
		.size = shadowCascadeCount,
		.stride = sizeof(ShadowCascade)
	}, VGText("Participating media shadow cascades"));
}

void ParticipatingMedia::Update(const entt::registry& registry)
{
	VGScopedCPUStat("Update Participating Media");

	volumes.clear();
	allVolumes.clear();

	if (*CvarGet("mediaEnabled", int) == 0)
	{
		return;
	}

	registry.view<const TransformComponent, const CameraComponent>().each([this](auto entity, const auto& transform, const auto& camera)
	{
		// #TODO: Support more than one camera.
		cameraPosition = transform.translation;
	});

	const auto time = Renderer::Get().GetAppTime();
	const auto debugMotion = *CvarGet("mediaDebugMotion", float) * std::sin(static_cast<float>(Renderer::Get().GetAppFrame() % 60) * XM_2PI / 60.f);

	std::vector<std::pair<float, MediaVolume>> candidates;
	registry.view<const TransformComponent, const ParticipatingMediaComponent>().each([&](auto entity, const auto& transform, const auto& media)
	{
		// Mirroring a box has no effect on its shape.
		const XMFLOAT3 size = { std::abs(transform.scale.x), std::abs(transform.scale.y), std::abs(transform.scale.z) };
		if (std::min({ size.x, size.y, size.z }) < 0.001f)
		{
			return;
		}

		TransformComponent unscaled = transform;
		unscaled.scale = { 1.f, 1.f, 1.f };
		XMFLOAT4X4 matrix;
		XMStoreFloat4x4(&matrix, BuildObjectWorldMatrix(unscaled));

		const float noiseScale = 1.f / std::max(media.noiseSize, 0.01f);
		const auto getNoiseOffset = [&](float velocity)
		{
			// Wrapped, so that it doesn't lose precision over time.
			const double offset = -static_cast<double>(velocity) * noiseScale * time;
			return static_cast<float>(offset - std::floor(offset));
		};

		const MediaVolume volume{
			.center = { transform.translation.x + debugMotion, transform.translation.y, transform.translation.z },
			.extinction = std::max(media.extinction, 0.f),
			.axisX = { matrix._11, matrix._12, matrix._13 },
			.anisotropy = std::clamp(media.anisotropy, -0.9f, 0.9f),
			.axisY = { matrix._21, matrix._22, matrix._23 },
			.noiseStrength = std::clamp(media.noiseStrength, 0.f, 1.f),
			.axisZ = { matrix._31, matrix._32, matrix._33 },
			.noiseScale = noiseScale,
			.halfSize = { size.x * 0.5f, size.y * 0.5f, size.z * 0.5f },
			.scattering = media.scattering,
			.emissive = media.emissive,
			.noiseOffset = { getNoiseOffset(media.noiseVelocity.x), getNoiseOffset(media.noiseVelocity.y), getNoiseOffset(media.noiseVelocity.z) }
		};

		allVolumes.emplace_back(volume);

		const float distance = GetDistanceToVolume(volume, cameraPosition);
		if (distance < mediaRange)
		{
			candidates.emplace_back(distance, volume);
		}
	});

	std::stable_sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) { return left.first < right.first; });

	if (candidates.size() > maxVolumes)
	{
		if (!reportedLimit)
		{
			VGLogWarning(logRendering, "There are {} participating media volumes in range, only the closest {} will be rendered.", candidates.size(), maxVolumes);
			reportedLimit = true;
		}

		candidates.resize(maxVolumes);
	}

	volumes.reserve(candidates.size());
	for (const auto& [distance, volume] : candidates)
	{
		volumes.emplace_back(volume);
	}
}

XMUINT4 ParticipatingMedia::GetLightMask(XMFLOAT3 position, float radius) const
{
	uint32_t mask[4] = {};
	for (size_t i = 0; i < volumes.size(); ++i)
	{
		if (GetDistanceToVolume(volumes[i], position) < radius)
		{
			mask[i / 32] |= 1u << (i % 32);
		}
	}

	return { mask[0], mask[1], mask[2], mask[3] };
}

float ParticipatingMedia::GetFroxelSize(float fieldOfView)
{
	// The width is about the same as the height.
	return 2.f * std::tan(fieldOfView / 4.f) / (mediaVolumeHeight - 1.f);
}

std::optional<RenderResource> ParticipatingMedia::ImportNoise(RenderGraph& graph)
{
	if (allVolumes.empty())
	{
		return std::nullopt;
	}

	const auto noiseTag = graph.Import(noise);

	if (noiseDirty)
	{
		auto& noisePass = graph.AddPass("Media Noise Pass", ExecutionQueue::Compute);
		noisePass.Write(noiseTag, TextureView{}.UAV("", 0));
		noisePass.Bind([this, noiseTag](CommandList& list, RenderPassResources& resources)
		{
			struct
			{
				uint32_t outputTexture;
			} bindData;

			bindData.outputTexture = resources.Get(noiseTag);

			list.BindPipeline(noiseLayout);
			list.BindConstants("bindData", bindData);
			list.Dispatch(noiseSize / 4, noiseSize / 4, noiseSize / 4);

			list.UAVBarrier(noise);
			list.FlushBarriers();

			device->GetResourceManager().GenerateMipmaps(list, noise);
		});

		noiseDirty = false;
	}

	return noiseTag;
}

std::optional<MediaResources> ParticipatingMedia::Import(RenderGraph& graph, std::optional<RenderResource> noiseTag)
{
	if (volumes.empty() || !noiseTag)
	{
		return std::nullopt;
	}

	auto& resourceManager = device->GetResourceManager();

	const auto volumeBuffer = resourceManager.Create(BufferDescription{
		.updateRate = ResourceFrequency::Dynamic,
		.bindFlags = BindFlag::ShaderResource,
		.accessFlags = AccessFlag::CPUWrite,
		.size = volumes.size(),
		.stride = sizeof(MediaVolume)
	}, VGText("Participating media volumes"));
	resourceManager.AddFrameResource(device->GetFrameIndex(), volumeBuffer);
	resourceManager.Write(volumeBuffer, volumes);

	return MediaResources{
		.volumeCount = static_cast<uint32_t>(volumes.size()),
		.volumeBuffer = graph.Import(volumeBuffer),
		.noise = *noiseTag
	};
}

void ParticipatingMedia::RenderSunShadows(RenderGraph& graph, MediaResources& media, XMFLOAT3 sunDirection)
{
	if (*CvarGet("mediaShadowsEnabled", int) == 0 || sunDirection.z < sunHorizonCutoff)
	{
		return;
	}

	// Media moves, so all of the cascades are updated every frame.
	std::vector<ShadowCascade> cascades;
	for (uint32_t i = 0; i < shadowCascadeCount; ++i)
	{
		const float size = shadowExtent * std::pow(shadowCascadeScale, static_cast<float>(i));
		cascades.emplace_back(RenderUtils::ComputeShadowCascade(sunDirection, cameraPosition, size, shadowResolution));
	}
	device->GetResourceManager().Write(shadowCascadeBuffer, cascades);

	auto& shadowPass = graph.AddPass("Media Shadow Map Pass", ExecutionQueue::Compute);

	MediaShadowResources shadows;
	shadows.rangeTexture = graph.Import(shadowRangeTexture);
	shadows.cascadeBuffer = graph.Import(shadowCascadeBuffer);
	shadows.curveTexture = shadowPass.Create(TransientTextureDescription{
		.width = shadowResolution,
		.height = shadowResolution,
		.depth = shadowPoints * shadowCascadeCount,
		.format = DXGI_FORMAT_R16G16_UNORM
	}, VGText("Media shadow curves"));

	shadowPass.Read(media.volumeBuffer, ResourceBind::SRV);
	shadowPass.Read(media.noise, ResourceBind::SRV);
	shadowPass.Read(shadows.cascadeBuffer, ResourceBind::SRV);
	shadowPass.Write(shadows.rangeTexture, TextureView{}.UAV("", 0));
	shadowPass.Write(shadows.curveTexture, TextureView{}.UAV("", 0));
	shadowPass.Bind([=, this, volumeBuffer = media.volumeBuffer, noiseTag = media.noise, volumeCount = media.volumeCount](CommandList& list, RenderPassResources& resources)
	{
		struct
		{
			XMFLOAT3 cameraPosition;
			uint32_t volumeCount;
			uint32_t volumeBuffer;
			uint32_t noiseTexture;
			uint32_t cascadeBuffer;
			uint32_t cascadeIndex;
			uint32_t resolution;
			uint32_t rangeTexture;
			uint32_t curveTexture;
		} bindData;

		bindData.cameraPosition = cameraPosition;
		bindData.volumeCount = volumeCount;
		bindData.volumeBuffer = resources.Get(volumeBuffer);
		bindData.noiseTexture = resources.Get(noiseTag);
		bindData.cascadeBuffer = resources.Get(shadows.cascadeBuffer);
		bindData.resolution = shadowResolution;
		bindData.rangeTexture = resources.Get(shadows.rangeTexture);
		bindData.curveTexture = resources.Get(shadows.curveTexture);

		list.BindPipeline(shadowMapLayout);

		// Each cascade writes to separate slices, so no barriers are needed in between.
		for (uint32_t i = 0; i < shadowCascadeCount; ++i)
		{
			bindData.cascadeIndex = i;
			list.BindConstants("bindData", bindData);
			list.Dispatch(shadowResolution / 8, shadowResolution / 8, 1);
		}
	});

	media.shadows = shadows;
}

RenderResource ParticipatingMedia::Render(RenderGraph& graph, const MediaResources& media, const MediaLightingInputs& inputs)
{
	// Must match MediaVolume.hlsl.
	struct BindData
	{
		XMFLOAT3 sunDirection;
		uint32_t volumeCount;
		XMFLOAT3 sunColor;
		float globalWeatherCoverage;
		uint32_t cameraBuffer;
		uint32_t cameraIndex;
		uint32_t volumeBuffer;
		uint32_t noiseTexture;
		uint32_t hiZTexture;
		uint32_t atmosphereIrradianceBuffer;
		uint32_t cloudShadowMap;
		uint32_t cloudShadowCascadeBuffer;
		uint32_t shadowRangeTexture;
		uint32_t shadowCurveTexture;
		uint32_t shadowCascadeBuffer;
		uint32_t sunVisibility;
		uint32_t localVisibility;
		uint32_t lightBuffer;
		uint32_t lightListBuffer;
		uint32_t lightInfoBuffer;
		ClusterGrid clusterGrid;
		uint32_t resolution[2];
		uint32_t localShadows;
		float historyWeight;
		uint32_t visibilityHistory;
		uint32_t accelerationStructure;
		uint32_t geometryDepthTexture;
		uint32_t blueNoiseTexture;
		uint32_t frame;
		uint32_t lightingVolume;
		uint32_t integratedVolume;
	};

	const bool localShadows = *CvarGet("mediaLocalShadowsEnabled", int) > 0;
	const auto frame = Renderer::Get().GetAppFrame();

	// Everything that all of the passes need, to find the media and the point lights in a froxel.
	const auto readShared = [&](RenderPass& pass)
	{
		pass.Read(media.volumeBuffer, ResourceBind::SRV);
		pass.Read(media.noise, ResourceBind::SRV);
		pass.Read(inputs.cameraBuffer, ResourceBind::SRV);
		pass.Read(inputs.lightBuffer, ResourceBind::SRV);
		pass.Read(inputs.lightList, ResourceBind::SRV);
		pass.Read(inputs.lightInfo, ResourceBind::SRV);
		if (inputs.hiZ)
			pass.Read(*inputs.hiZ, ResourceBind::SRV);
	};

	const auto bindShared = [=, this](RenderPassResources& resources)
	{
		BindData bindData{};
		bindData.sunDirection = inputs.sunDirection;
		bindData.sunColor = inputs.sunColor;
		bindData.volumeCount = media.volumeCount;
		bindData.cameraBuffer = resources.Get(inputs.cameraBuffer);
		bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
		bindData.volumeBuffer = resources.Get(media.volumeBuffer);
		bindData.noiseTexture = resources.Get(media.noise);
		bindData.hiZTexture = inputs.hiZ ? resources.Get(*inputs.hiZ) : 0;
		bindData.lightBuffer = resources.Get(inputs.lightBuffer);
		bindData.lightListBuffer = resources.Get(inputs.lightList);
		bindData.lightInfoBuffer = resources.Get(inputs.lightInfo);
		bindData.clusterGrid = inputs.clusterGrid;
		bindData.resolution[0] = device->renderWidth;
		bindData.resolution[1] = device->renderHeight;
		return bindData;
	};

	const auto renderVisibility = [&](VisibilityHistory& history, std::string_view name, const RenderPipelineLayout& layout, uint32_t BindData::* output,
		uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT format)
	{
		auto& resourceManager = device->GetResourceManager();
		if (!resourceManager.Valid(history.textures[0]))
		{
			for (auto& texture : history.textures)
			{
				texture = resourceManager.Create(TextureDescription{
					.bindFlags = BindFlag::ShaderResource | BindFlag::UnorderedAccess,
					.accessFlags = AccessFlag::GPUWrite,
					.width = width,
					.height = height,
					.depth = depth,
					.format = format
				}, VGText("Media visibility volume"));
			}
		}

		const auto historyWeight = std::clamp(*CvarGet("mediaHistoryWeight", float), 0.f, 0.99f);
		const bool historyValid = historyWeight > 0.f && history.lastFrame && *history.lastFrame + 1 == frame;
		const auto historyTag = graph.Import(history.textures[history.index]);
		const auto outputTag = graph.Import(history.textures[1 - history.index]);
		const auto blueNoiseTag = graph.Import(RenderUtils::Get().blueNoise);

		auto& pass = graph.AddPass(name, ExecutionQueue::Compute);
		readShared(pass);
		pass.Read(historyTag, ResourceBind::SRV);
		pass.Read(blueNoiseTag, ResourceBind::SRV);
		pass.Read(inputs.depthStencil, ResourceBind::SRV);
		pass.Read(*inputs.accelerationStructure, ResourceBind::AS);
		pass.Write(outputTag, TextureView{}.UAV("", 0));
		pass.Bind([=, &layout](CommandList& list, RenderPassResources& resources)
		{
			auto bindData = bindShared(resources);
			bindData.*output = resources.Get(outputTag);
			bindData.historyWeight = historyWeight;
			bindData.visibilityHistory = historyValid ? resources.Get(historyTag) : 0;
			bindData.accelerationStructure = resources.Get(*inputs.accelerationStructure);
			bindData.geometryDepthTexture = resources.Get(inputs.depthStencil);
			bindData.blueNoiseTexture = resources.Get(blueNoiseTag);
			bindData.frame = frame;

			list.BindPipeline(layout);
			list.BindConstants("bindData", bindData);
			list.Dispatch(width / 4, height / 4, depth / 4);
		});

		history.index = 1 - history.index;
		history.lastFrame = frame;

		return outputTag;
	};

	// Without ray tracing, geometry doesn't cast any shadows on media.
	const bool sunVisible = inputs.sunDirection.z >= sunHorizonCutoff && (inputs.sunColor.x > 0.f || inputs.sunColor.y > 0.f || inputs.sunColor.z > 0.f);
	std::optional<RenderResource> sunVisibilityTag;
	if (inputs.accelerationStructure && sunVisible)
	{
		sunVisibilityTag = renderVisibility(sunVisibility, "Media Sun Visibility Pass", sunVisibilityLayout, &BindData::sunVisibility,
			mediaVolumeWidth, mediaVolumeHeight, mediaVolumeDepth, DXGI_FORMAT_R16G16_FLOAT);
	}

	std::optional<RenderResource> localVisibilityTag;
	if (inputs.accelerationStructure && inputs.hasPointLights && localShadows)
	{
		localVisibilityTag = renderVisibility(localVisibility, "Media Local Visibility Pass", localVisibilityLayout, &BindData::localVisibility,
			mediaLocalVolumeWidth, mediaLocalVolumeHeight, mediaLocalVolumeDepth, DXGI_FORMAT_R16G16B16A16_FLOAT);
	}

	const TransientTextureDescription volumeDescription{
		.width = mediaVolumeWidth,
		.height = mediaVolumeHeight,
		.depth = mediaVolumeDepth,
		.format = DXGI_FORMAT_R16G16B16A16_FLOAT
	};

	auto& lightingPass = graph.AddPass("Media Lighting Pass", ExecutionQueue::Compute);
	const auto lightingTag = lightingPass.Create(volumeDescription, VGText("Media lighting volume"));
	lightingPass.Write(lightingTag, TextureView{}.UAV("", 0));
	readShared(lightingPass);
	lightingPass.Read(inputs.atmosphereIrradiance, ResourceBind::SRV);
	if (inputs.cloudShadows)
	{
		lightingPass.Read(inputs.cloudShadows->shadowMap, ResourceBind::SRV);
		lightingPass.Read(inputs.cloudShadows->cascadeBuffer, ResourceBind::SRV);
	}
	if (media.shadows)
	{
		lightingPass.Read(media.shadows->rangeTexture, ResourceBind::SRV);
		lightingPass.Read(media.shadows->curveTexture, ResourceBind::SRV);
		lightingPass.Read(media.shadows->cascadeBuffer, ResourceBind::SRV);
	}
	if (sunVisibilityTag)
		lightingPass.Read(*sunVisibilityTag, ResourceBind::SRV);
	if (localVisibilityTag)
		lightingPass.Read(*localVisibilityTag, ResourceBind::SRV);
	lightingPass.Bind([=, this](CommandList& list, RenderPassResources& resources)
	{
		auto bindData = bindShared(resources);
		bindData.globalWeatherCoverage = inputs.globalWeatherCoverage;
		bindData.atmosphereIrradianceBuffer = resources.Get(inputs.atmosphereIrradiance);
		bindData.cloudShadowMap = inputs.cloudShadows ? resources.Get(inputs.cloudShadows->shadowMap) : 0;
		bindData.cloudShadowCascadeBuffer = inputs.cloudShadows ? resources.Get(inputs.cloudShadows->cascadeBuffer) : 0;
		bindData.shadowRangeTexture = media.shadows ? resources.Get(media.shadows->rangeTexture) : 0;
		bindData.shadowCurveTexture = media.shadows ? resources.Get(media.shadows->curveTexture) : 0;
		bindData.shadowCascadeBuffer = media.shadows ? resources.Get(media.shadows->cascadeBuffer) : 0;
		bindData.sunVisibility = sunVisibilityTag ? resources.Get(*sunVisibilityTag) : 0;
		bindData.localVisibility = localVisibilityTag ? resources.Get(*localVisibilityTag) : 0;
		bindData.localShadows = localShadows ? 1 : 0;
		bindData.lightingVolume = resources.Get(lightingTag);

		list.BindPipeline(lightingLayout);
		list.BindConstants("bindData", bindData);
		list.Dispatch(mediaVolumeWidth / 4, mediaVolumeHeight / 4, mediaVolumeDepth / 4);
	});

	auto& integrationPass = graph.AddPass("Media Integration Pass", ExecutionQueue::Compute);
	const auto integratedTag = integrationPass.Create(volumeDescription, VGText("Media integrated volume"));
	integrationPass.Write(integratedTag, TextureView{}.UAV("", 0));
	integrationPass.Read(lightingTag, ResourceBind::SRV);
	integrationPass.Bind([=, this](CommandList& list, RenderPassResources& resources)
	{
		BindData bindData{};
		bindData.lightingVolume = resources.Get(lightingTag);
		bindData.integratedVolume = resources.Get(integratedTag);

		list.BindPipeline(integrationLayout);
		list.BindConstants("bindData", bindData);
		list.Dispatch(mediaVolumeWidth / 8, mediaVolumeHeight / 8, 1);
	});

	return integratedTag;
}

RenderResource ParticipatingMedia::RenderReference(RenderGraph& graph, const MediaResources& media, const MediaLightingInputs& inputs)
{
	auto& pass = graph.AddPass("Media Reference Pass", ExecutionQueue::Compute);
	const auto outputTag = pass.Create(TransientTextureDescription{
		.format = DXGI_FORMAT_R16G16B16A16_FLOAT
	}, VGText("Media reference"));
	pass.Write(outputTag, TextureView{}.UAV("", 0));
	pass.Read(media.volumeBuffer, ResourceBind::SRV);
	pass.Read(media.noise, ResourceBind::SRV);
	pass.Read(inputs.cameraBuffer, ResourceBind::SRV);
	pass.Read(inputs.depthStencil, ResourceBind::SRV);
	pass.Read(inputs.lightBuffer, ResourceBind::SRV);
	pass.Read(inputs.atmosphereIrradiance, ResourceBind::SRV);
	if (inputs.cloudShadows)
	{
		pass.Read(inputs.cloudShadows->shadowMap, ResourceBind::SRV);
		pass.Read(inputs.cloudShadows->cascadeBuffer, ResourceBind::SRV);
	}
	if (inputs.accelerationStructure)
		pass.Read(*inputs.accelerationStructure, ResourceBind::AS);
	pass.Bind([=, this](CommandList& list, RenderPassResources& resources)
	{
		struct
		{
			XMFLOAT3 sunDirection;
			uint32_t volumeCount;
			XMFLOAT3 sunColor;
			float globalWeatherCoverage;
			uint32_t cameraBuffer;
			uint32_t cameraIndex;
			uint32_t volumeBuffer;
			uint32_t noiseTexture;
			uint32_t atmosphereIrradianceBuffer;
			uint32_t cloudShadowMap;
			uint32_t cloudShadowCascadeBuffer;
			uint32_t accelerationStructure;
			uint32_t geometryDepthTexture;
			uint32_t lightBuffer;
			uint32_t sunShadows;
			uint32_t localShadows;
			uint32_t outputTexture;
		} bindData;

		bindData.sunDirection = inputs.sunDirection;
		bindData.volumeCount = media.volumeCount;
		bindData.sunColor = inputs.sunColor;
		bindData.globalWeatherCoverage = inputs.globalWeatherCoverage;
		bindData.cameraBuffer = resources.Get(inputs.cameraBuffer);
		bindData.cameraIndex = 0;  // #TODO: Support multiple cameras.
		bindData.volumeBuffer = resources.Get(media.volumeBuffer);
		bindData.noiseTexture = resources.Get(media.noise);
		bindData.atmosphereIrradianceBuffer = resources.Get(inputs.atmosphereIrradiance);
		bindData.cloudShadowMap = inputs.cloudShadows ? resources.Get(inputs.cloudShadows->shadowMap) : 0;
		bindData.cloudShadowCascadeBuffer = inputs.cloudShadows ? resources.Get(inputs.cloudShadows->cascadeBuffer) : 0;
		bindData.accelerationStructure = inputs.accelerationStructure ? resources.Get(*inputs.accelerationStructure) : 0;
		bindData.geometryDepthTexture = resources.Get(inputs.depthStencil);
		bindData.lightBuffer = resources.Get(inputs.lightBuffer);
		bindData.sunShadows = media.shadows ? 1 : 0;
		bindData.localShadows = *CvarGet("mediaLocalShadowsEnabled", int) > 0 ? 1 : 0;
		bindData.outputTexture = resources.Get(outputTag);

		list.BindPipeline(referenceLayout);
		list.BindConstants("bindData", bindData);
		list.Dispatch((device->renderWidth + 7) / 8, (device->renderHeight + 7) / 8, 1);
	});

	return outputTag;
}
