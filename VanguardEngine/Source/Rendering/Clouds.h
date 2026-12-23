// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/RenderPipeline.h>
#include <Rendering/RenderGraphResource.h>
#include <Rendering/ResourceHandle.h>

#include <array>
#include <optional>

class RenderDevice;
class RenderGraph;
class CommandList;
class Atmosphere;
struct WeatherComponent;
struct AccelerationStructureResources;

// Only valid if cloud shadows are being rendered.
struct CloudShadowResources
{
	RenderResource shadowMap;
	RenderResource cascadeBuffer;
};

struct CloudResources
{
	RenderResource cloudsScatteringTransmittance;
	RenderResource cloudsDepth;
	RenderResource cloudsVisibilityMap;
	RenderResource cloudsCirrus;
	RenderResource weather;
	std::optional<CloudShadowResources> shadows;
};

class Clouds
{
public:
	float densityMultiplier = 1.8f;
	int msOctaves = 14;  // Number of multiple-scattering octaves

private:
	RenderDevice* device;

	bool dirty = true;

	static const int weatherSize = 1024;
	static_assert(weatherSize % 8 == 0, "Weather size must be evenly divisible by 8.");

	static const int environmentCloudsSize = 256;
	static_assert(environmentCloudsSize % 8 == 0, "Environment clouds size must be evenly divisible by 8.");
	// Exponential moving average weighting. Lower values smooth the env map updates.
	static constexpr float environmentBlendFactor = 0.15f;

	RenderPipelineLayout weatherLayout;
	RenderPipelineLayout baseNoiseLayout;
	RenderPipelineLayout detailNoiseLayout;
	RenderPipelineLayout curlNoiseLayout;
	RenderPipelineLayout environmentBakeLayout;
	RenderPipelineLayout environmentCompositeLayout;  // Composites the cube over the IBL sky luminance.
	RenderPipelineLayout shadowMapLayout;

	TextureHandle weather;  // 2D, channels: coverage, type, precipitation.
	// Schneider separates density noise into FBM components and composes them while
	// raymarching, but we can merge them here to reduce memory bandwidth at no fidelty
	// loss (see frostbite slides).
	TextureHandle baseShapeNoise;  // 3D, single channel.
	TextureHandle detailShapeNoise;  // 3D, single channel.
	TextureHandle curlShapeNoise;  // 3D, 4 channel (3 in use).

	// Cirrus clouds are not raymarched, they come from a painted texture.
	TextureHandle cirrusClouds;

	// Cubemap of temporally accumulated clouds at the camera location, for IBL and reflections.
	TextureHandle environmentClouds;  // 3D, 4 channel.
	// Tracks accumulation frames, set to 0 for a full re-bake of the cube.
	uint32_t environmentBakeCounter = 0;

	static constexpr uint32_t shadowMaxCascades = 4;  // Keep in sync with ShadowMap.hlsli.

	// Describes a cascade as it was last rendered. All units are in kilometers.
	struct ShadowCascade
	{
		XMFLOAT3 right;
		float size = 0.f;  // 0 if the cascade is unused.
		XMFLOAT3 up;
		float padding0;
		XMFLOAT3 sunDirection;  // Towards the sun.
		float padding1;
		XMFLOAT2 center;  // Projected onto right and up.
		XMFLOAT2 padding2;
	};

	TextureHandle shadowMap;  // 2D array, one slice per cascade. See ShadowMap.hlsli for the encoding.
	BufferHandle shadowCascadeBuffer;
	std::array<ShadowCascade, shadowMaxCascades> shadowCascades;
	// Last used cvar values, everything is thrown away if any of these change.
	uint32_t shadowCascadeCount = 0;
	uint32_t shadowResolution = 0;
	float shadowExtent = 0.f;
	float shadowCascadeScale = 0.f;
	bool shadowMapValid = false;  // If false, all cascades are rendered in the next update.
	uint32_t shadowUpdateCounter = 0;  // Selects which of the outer cascades to update.

	RenderResource lastFrameScatteringUpscaled;
	RenderResource lastFrameDepthUpscaled;
	RenderResource lastFrameVisibilityUpscaled;

	void GenerateWeather(CommandList& list, uint32_t weatherTexture, const WeatherComponent& weather);
	void GenerateNoise(CommandList& list, uint32_t baseShapeTexture, uint32_t detailShapeTexture, uint32_t curlShapeTexture);
	std::optional<CloudShadowResources> RenderShadowMap(RenderGraph& graph, const entt::registry& registry, float solarZenithAngle, XMFLOAT2 wind,
		const RenderResource weatherTag, const RenderResource baseShapeNoiseTag);

public:
	~Clouds();

	void Initialize(RenderDevice* inDevice);
	// tlasTag enables ray traced geometry occlusion in the sky visibility march when available.
	CloudResources Render(RenderGraph& graph, entt::registry& registry, const Atmosphere& atmosphere, const RenderResource cameraBuffer, const RenderResource depthStencil, const RenderResource atmosphereIrradiance, const RenderResource luminanceTag, const AccelerationStructureResources& asResources);
};