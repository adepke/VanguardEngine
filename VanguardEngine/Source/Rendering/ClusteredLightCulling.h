// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/RenderGraphResource.h>
#include <Rendering/RenderPipeline.h>
#include <Rendering/ShaderStructs.h>
#include <Rendering/ParticipatingMedia.h>

#include <entt/entt.hpp>

#include <optional>

// #TEMP
struct MeshResources
{
	RenderResource positionTag;
	RenderResource extraTag;
};

class RenderDevice;
class CommandList;
class RenderGraph;

struct ClusterResources
{
	RenderResource lightList;
	RenderResource lightInfo;
	RenderResource lightVisibility;
};

class ClusteredLightCulling
{
private:
	RenderDevice* device = nullptr;

	// Everything that the grid and the cluster bounds depend on.
	struct GridInputs
	{
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t froxelSize = 0;
		float nearPlane = 0.f;
		float fieldOfView = 0.f;

		bool operator==(const GridInputs&) const = default;
	};

	GridInputs boundsInputs;  // From when the cluster bounds were last computed.
	ClusterGrid grid;
	BufferHandle clusterBounds;

#if ENABLE_EDITOR
	// Debugging visualizations.
	RenderPipelineLayout debugOverlayLayout;
#endif

	ResourcePtr<ID3D12CommandSignature> binningIndirectSignature;

	// Empty if there's no camera.
	std::optional<GridInputs> GetGridInputs(const entt::registry& registry) const;
	ClusterGrid ComputeGrid(const GridInputs& inputs) const;
	// Needs to be called every time the grid inputs change.
	void ComputeClusterGrid(CommandList& list, const RenderPipelineLayout& boundsLayout, uint32_t cameraBuffer, uint32_t clusterBoundsBuffer) const;

public:
	~ClusteredLightCulling();

	void Initialize(RenderDevice* inDevice);
	const ClusterGrid& GetGrid() const { return grid; }
	ClusterResources Render(RenderGraph& graph, const entt::registry& registry, RenderResource cameraBuffer, RenderResource depthStencil, RenderResource lightsBuffer, RenderResource instanceBuffer, MeshResources meshResources, RenderResource meshIndirectRenderArgs, const std::optional<MediaResources>& media);
	RenderResource RenderDebugOverlay(RenderGraph& graph, RenderResource lightInfoBuffer, RenderResource clusterVisibilityBuffer);

};