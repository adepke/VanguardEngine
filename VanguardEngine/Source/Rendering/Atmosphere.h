// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/RenderGraphResource.h>
#include <Rendering/RenderPipeline.h>
#include <Rendering/Clouds.h>
#include <Rendering/ParticipatingMedia.h>

#include <entt/entt.hpp>

#include <array>
#include <optional>
#include <utility>

class PipelineBuilder;
class RenderDevice;
class RenderGraph;
class CommandList;
struct AccelerationStructureResources;

struct DensityLayer
{
	float width;  // Altitude that the density is mirrored at, for layers that fall off in both directions. 0 = not mirrored.
	float exponentialCoefficient;
	float exponentialScale;
	float heightScale;
	// Boundary
	float offset;
	XMFLOAT3 padding;
};

struct AtmosphereData
{
	float radiusTop;  // Planet center to the end of the atmosphere. The planet radius is constant, see Constants.hlsli.
	XMFLOAT3 padding0;

	DensityLayer rayleighDensity;
	XMFLOAT3 rayleighScattering;  // Air molecule scattering, absorption is considered negligible.
	float padding1;

	DensityLayer mieDensity;
	XMFLOAT3 mieScattering;
	float padding2;
	XMFLOAT3 mieExtinction;
	float padding3;

	DensityLayer absorptionDensity;
	XMFLOAT3 absorptionExtinction;
	float padding4;

	XMFLOAT3 surfaceColor;  // Average albedo of the planet surface.
	float padding5;

	XMFLOAT3 solarIrradiance;  // #TODO: Separate sun data out of the atmosphere.
	float padding6;
};

// Only valid for the current frame.
struct AtmosphereResources
{
	RenderResource modelBuffer;

	// LUTs, see Sky.hlsli.
	RenderResource transmittance;
	RenderResource multipleScattering;
	RenderResource skyView;
	RenderResource irradiance;
};

// Only valid for the current frame.
struct SkyVolumeResources
{
	RenderResource scattering;
	RenderResource transmittance;
	RenderResource skyShadow;
	RenderResource groundShadow;
};

class Atmosphere
{
public:
	AtmosphereData model;
	entt::entity sunLight;  // Directional light entity for direct solar illumination.

private:
	RenderDevice* device = nullptr;

	bool dirty = true;  // Needs to update the model buffer.

	// Storing the atmosphere model data in root descriptors is too expensive and doesn't leave sufficient space for other data,
	// so cache it in a buffer and pass that around instead.
	BufferHandle modelBuffer;

	RenderPipelineLayout skyAmbientPrecomputeLayout;

	// IBL Prefilter base mip is 128x128, so could probably cut this down to that size with no visible loss?
	static constexpr uint32_t luminanceTextureSize = 256;
	static_assert(luminanceTextureSize % 8 == 0, "luminanceTextureSize must be evenly divisible by 8.");

	TextureHandle luminanceTexture;
	RenderPipelineLayout luminancePrecomputeLayout;

	RenderPipelineLayout skyTransmittanceLayout;
	RenderPipelineLayout skyMultipleScatteringLayout;
	RenderPipelineLayout skyViewLayout;
	RenderPipelineLayout skyIrradianceLayout;

	// Accumulated visibility of the sun in each froxel, see SkyVolume.hlsl. The two textures are swapped every frame.
	std::array<TextureHandle, 2> skyVisibilityVolumes;
	uint32_t skyVisibilityIndex = 0;
	bool skyVisibilityValid = false;  // False if the visibility wasn't rendered in the last frame.

	SkyVolumeResources RenderSkyVolume(RenderGraph& graph, const AtmosphereResources& atmosphereResources, RenderResource cameraBuffer,
		RenderResource depthStencil, const std::optional<CloudShadowResources>& cloudShadows, const std::optional<RenderResource>& accelerationStructure,
		bool renderShadows, XMFLOAT3 sunDirection, float globalWeatherCoverage);

public:
	~Atmosphere();
	void Initialize(RenderDevice* inDevice, entt::registry& registry);

	// Everything else that uses the atmosphere depends on these.
	AtmosphereResources RenderSkyLuts(RenderGraph& graph, RenderResource cameraBuffer, const entt::registry& registry);
	void Render(RenderGraph& graph, AtmosphereResources atmosphereResources, CloudResources cloudResources, RenderResource cameraBuffer,
		RenderResource depthStencil, RenderResource outputHDRs, const AccelerationStructureResources& asResources, std::optional<RenderResource> mediaVolume,
		const std::optional<MediaShadowResources>& mediaShadows, entt::registry& registry);
	std::pair<RenderResource, RenderResource> RenderEnvironmentMap(RenderGraph& graph, AtmosphereResources atmosphereResources, RenderResource cameraBuffer,
		entt::registry& registry);
	// Separated from RenderEnvironmentMap so other systems can contribute to the cube before mipmapping.
	void GenerateLuminanceMips(RenderGraph& graph, RenderResource luminanceTag);
	uint32_t GetLuminanceTextureSize() const { return luminanceTextureSize; }
	// Direction towards the sun. Straight up if there's no sun entity.
	XMFLOAT3 GetSunDirection(const entt::registry& registry) const;
	void MarkModelDirty() { dirty = true; }
};
