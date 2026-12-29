// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/Clouds.h>
#include <Rendering/RenderGraphResource.h>
#include <Rendering/RenderPipeline.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/ShaderStructs.h>

#include <entt/entt.hpp>

#include <array>
#include <optional>
#include <vector>

class RenderDevice;
class RenderGraph;

// Must match Media.hlsli.
struct MediaVolume
{
	XMFLOAT3 center;  // World space.
	float extinction;
	// The axes of the box in world space, normalized.
	XMFLOAT3 axisX;
	float anisotropy;
	XMFLOAT3 axisY;
	float noiseStrength;
	XMFLOAT3 axisZ;
	float noiseScale;  // Repetitions per meter.
	XMFLOAT3 halfSize;
	float padding0;
	XMFLOAT3 scattering;
	float padding1;
	XMFLOAT3 emissive;
	float padding2;
	XMFLOAT3 noiseOffset;  // In repetitions.
	float padding3;
};

// Shadows from the sun, cast by media. See Media.hlsli.
struct MediaShadowResources
{
	RenderResource rangeTexture;
	RenderResource curveTexture;
	RenderResource cascadeBuffer;
};

// Only valid for the current frame, and only if there's any media in range.
struct MediaResources
{
	uint32_t volumeCount;
	RenderResource volumeBuffer;
	RenderResource noise;
	std::optional<MediaShadowResources> shadows;
};

// What lights the media.
struct MediaLightingInputs
{
	RenderResource cameraBuffer;
	RenderResource depthStencil;
	RenderResource atmosphereIrradiance;
	RenderResource lightBuffer;
	RenderResource lightList;
	RenderResource lightInfo;
	ClusterGrid clusterGrid;
	std::optional<RenderResource> hiZ;
	std::optional<RenderResource> accelerationStructure;
	std::optional<CloudShadowResources> cloudShadows;
	XMFLOAT3 sunDirection;  // Towards the sun.
	XMFLOAT3 sunColor;  // 0 without a sun.
	bool hasPointLights;
	float globalWeatherCoverage;
};

// Localized fog, smoke, etc. Does not include clouds, see Clouds.h for that.
class ParticipatingMedia
{
private:
	RenderDevice* device = nullptr;

	std::vector<MediaVolume> volumes;  // For the current frame, closest first.
	std::vector<MediaVolume> allVolumes;  // Including those that are out of range.
	bool reportedLimit = false;

	TextureHandle noise;  // 3D, single channel.
	bool noiseDirty = true;

	static constexpr uint32_t shadowCascadeCount = 3;  // Must match Media.hlsli.

	TextureHandle shadowRangeTexture;  // 2D array, one slice per cascade.
	BufferHandle shadowCascadeBuffer;

	// Accumulated visibility of lights in each froxel. The two textures are swapped every frame.
	struct VisibilityHistory
	{
		std::array<TextureHandle, 2> textures;
		uint32_t index = 0;
		std::optional<uint32_t> lastFrame;  // When it was last rendered.
	};

	VisibilityHistory sunVisibility;
	VisibilityHistory localVisibility;

	RenderPipelineLayout noiseLayout;
	RenderPipelineLayout shadowMapLayout;
	RenderPipelineLayout sunVisibilityLayout;
	RenderPipelineLayout localVisibilityLayout;
	RenderPipelineLayout lightingLayout;
	RenderPipelineLayout integrationLayout;
	RenderPipelineLayout referenceLayout;

	XMFLOAT3 cameraPosition = { 0.f, 0.f, 0.f };

public:
	~ParticipatingMedia();
	void Initialize(RenderDevice* inDevice);
	void Update(const entt::registry& registry);

	// Returns the volumes that can be in between a point light and anything that it lights, one bit per volume.
	XMUINT4 GetLightMask(XMFLOAT3 position, float radius) const;

	// Width and height of a froxel, relative to its distance from the camera.
	static float GetFroxelSize(float fieldOfView);

	// Imports the noise, and renders it the first time. Empty if there's no media at all.
	std::optional<RenderResource> ImportNoise(RenderGraph& graph);

	// Imports what's shared between all of the users of media. Empty if there's no media in range.
	std::optional<MediaResources> Import(RenderGraph& graph, std::optional<RenderResource> noiseTag);

	// Every volume in the scene, without the limits on range and count.
	const std::vector<MediaVolume>& GetAllVolumes() const { return allVolumes; }

	// Renders the shadows that media casts from the sun, and adds them to the resources. Does nothing if the sun is below the horizon.
	void RenderSunShadows(RenderGraph& graph, MediaResources& media, XMFLOAT3 sunDirection);

	// Returns the light and transmittance between the camera and each slice, see MediaVolume.hlsli.
	RenderResource Render(RenderGraph& graph, const MediaResources& media, const MediaLightingInputs& inputs);

	// Returns the light and transmittance for every pixel, from a very slow ray march. Only for checking the quality of everything else.
	RenderResource RenderReference(RenderGraph& graph, const MediaResources& media, const MediaLightingInputs& inputs);
};
