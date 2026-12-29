// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/RenderPipeline.h>
#include <Rendering/RenderGraphResource.h>
#include <Rendering/ResourceHandle.h>

class RenderDevice;
class RenderGraph;

class AutoExposure
{
private:
	RenderDevice* device = nullptr;

	RenderPipelineLayout histogramLayout;
	RenderPipelineLayout adaptLayout;

	BufferHandle exposureBuffer;  // Kept between frames.
	bool resetPending = true;

public:
	~AutoExposure();

	void Initialize(RenderDevice* inDevice);

	// False if manual exposure is used, which is always the case for debug views.
	static bool IsActive();

	// Skips the transition to the new brightness, such as after loading a scene.
	void Reset() { resetPending = true; }

	// Returns a buffer with the exposure, which is also valid for manual exposure. Call once per frame.
	RenderResource Render(RenderGraph& graph, const RenderResource hdrSource, bool loading);
};
