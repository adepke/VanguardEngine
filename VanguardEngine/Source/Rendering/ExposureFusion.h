// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/RenderPipeline.h>
#include <Rendering/RenderGraphResource.h>

#include <optional>

class RenderDevice;
class RenderGraph;

// Most detailed level of each pyramid, and how they were created. The post process combines them with the full resolution image.
struct ExposureFusionResources
{
	RenderResource lightness;
	RenderResource weights;
	RenderResource fused;
	float highlights;
	float shadows;
};

// Local tonemapping using fusion approach.
// See: https://bartwronski.com/2022/02/28/exposure-fusion-local-tonemapping-for-real-time-rendering/
// and: https://github.com/WeakKnight/LocalExposure
class ExposureFusion
{
private:
	RenderDevice* device = nullptr;

	RenderPipelineLayout setupLayout;
	RenderPipelineLayout downsampleLayout;
	RenderPipelineLayout reconstructLayout;
	RenderPipelineLayout reconstructCoarsestLayout;

public:
	void Initialize(RenderDevice* inDevice);

	// Can be called several times per frame, for different images. Empty if it's turned off.
	std::optional<ExposureFusionResources> Render(RenderGraph& graph, const RenderResource hdrSource, const RenderResource exposureBuffer);
};
