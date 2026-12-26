// Copyright (c) 2019-2022 Andrew Depke

#include "RootSignature.hlsli"
#include "Clusters/Clusters.hlsli"

struct BindData
{
	uint denseClusterListBuffer;
	uint indirectBuffer;
};

ConstantBuffer<BindData> bindData : register(b0);

[RootSignature(RS)]
[numthreads(1, 1, 1)]
void Main()
{
	RWStructuredBuffer<uint> denseClusterListBuffer = ResourceDescriptorHeap[bindData.denseClusterListBuffer];
	RWStructuredBuffer<uint3> indirectBuffer = ResourceDescriptorHeap[bindData.indirectBuffer];

	uint activeClusters = denseClusterListBuffer.IncrementCounter();

	// Dispatch one group for each active cluster. There can be more than fit in a single dimension, so use two of them.
	const uint width = clusterBinningDispatchWidth;
	indirectBuffer[0] = uint3(min(activeClusters, width), (activeClusters + width - 1) / width, 1);

	// Mark the groups past the end of the last row, so that they don't do anything.
	if (activeClusters > width)
	{
		for (uint i = activeClusters; i % width != 0; ++i)
			denseClusterListBuffer[i] = invalidClusterIndex;
	}
}