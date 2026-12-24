// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/RenderGraphResource.h>
#include <Rendering/RenderPipeline.h>
#include <Rendering/ShaderStructs.h>

#include <entt/entt.hpp>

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

	bool dirty = true;
	ClusterGrid grid;
	BufferHandle clusterBounds;

#if ENABLE_EDITOR
	// Debugging visualizations.
	RenderPipelineLayout debugOverlayLayout;
#endif

	ResourcePtr<ID3D12CommandSignature> binningIndirectSignature;

	ClusterGrid ComputeGrid(const entt::registry& registry) const;
	// Needs to be called every time the camera resolution or FOV changes.
	void ComputeClusterGrid(CommandList& list, const RenderPipelineLayout& boundsLayout, uint32_t cameraBuffer, uint32_t clusterBoundsBuffer) const;

public:
	~ClusteredLightCulling();

	void Initialize(RenderDevice* inDevice);
	const ClusterGrid& GetGrid() const { return grid; }
	ClusterResources Render(RenderGraph& graph, const entt::registry& registry, RenderResource cameraBuffer, RenderResource depthStencil, RenderResource lightsBuffer, RenderResource instanceBuffer, MeshResources meshResources, RenderResource meshIndirectRenderArgs);
	RenderResource RenderDebugOverlay(RenderGraph& graph, RenderResource lightInfoBuffer, RenderResource clusterVisibilityBuffer);

	void MarkDirty() { dirty = true; };
};