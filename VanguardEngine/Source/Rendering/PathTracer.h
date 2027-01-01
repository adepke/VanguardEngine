// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/RenderGraphResource.h>

#include <entt/entt.hpp>

#include <cstddef>
#include <optional>
#include <vector>

class RenderDevice;
class RenderGraph;
struct AtmosphereData;
struct AccelerationStructureResources;
struct MediaVolume;
struct CloudResources;
struct WeatherComponent;

struct PathTracerInputs
{
	RenderResource cameraBuffer;
	RenderResource objectBuffer;
	RenderResource vertexPositionBuffer;
	RenderResource vertexExtraBuffer;
	RenderResource materialBuffer;
	RenderResource atmosphereBuffer;
	BufferHandle indexBuffer;
	uint32_t materialVersion;  // Changes when any material does.
	const std::vector<MediaVolume>& mediaVolumes;
	std::optional<RenderResource> mediaNoise;  // Always valid if there are volumes.
	const CloudResources& clouds;
	const WeatherComponent& weather;
	float cloudDensityMultiplier;
};

// Reference path tracer that accumulates samples. Used for tuning the rasterizer since this is way too slow for real time.
class PathTracer
{
private:
	RenderDevice* device = nullptr;

	// Sum of all samples.
	TextureHandle accumulation;
	uint32_t accumulationWidth = 0;
	uint32_t accumulationHeight = 0;
	uint32_t sampleCount = 0;
	bool accumulationHasImage = false;  // Stays true after starting over, the old samples are only replaced by new ones.

	// Everything that has an effect on the image. Samples are thrown away when this changes.
	std::vector<std::byte> sceneState;

	static constexpr uint32_t specularAlbedoSize = 128;
	TextureHandle specularAlbedo;
	bool specularAlbedoValid = false;

	// Upper bounds of the density and precipitation of the clouds, for skipping empty space. Keep in sync with CloudGrid.hlsli.
	static constexpr uint32_t cloudGridSize = 256;
	static constexpr uint32_t cloudGridHeight = 16;
	TextureHandle cloudBounds;
	bool cloudBoundsValid = false;

	void EnsureAccumulation(uint32_t width, uint32_t height);

public:
	~PathTracer();
	void Initialize(RenderDevice* inDevice);

	// True if turned on, and the hardware is capable of it.
	bool IsEnabled() const;
	// False if the hardware isn't capable of path tracing, or ray tracing is turned off.
	bool IsSupported() const;

	// Adds more samples, and returns the average of all of them. This is linear HDR, the same as raster before post processing.
	RenderResource Render(RenderGraph& graph, const entt::registry& registry, const AtmosphereData& atmosphere, const AccelerationStructureResources& asResources,
		const PathTracerInputs& inputs);

	// Starts over, needed after reloading shaders.
	void Invalidate();
	// Frees the samples. Call this while the path tracer isn't enabled.
	void Release();

	uint32_t GetSampleCount() const { return sampleCount; }
};
