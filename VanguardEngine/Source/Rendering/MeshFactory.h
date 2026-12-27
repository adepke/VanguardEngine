// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/PrimitiveAssembly.h>
#include <Rendering/RenderComponents.h>

#include <vector>
#include <utility>
#include <optional>
#include <string_view>

class RenderDevice;

struct MeshInstance
{
	size_t assembly = 0;  // Index into a list of primitive assemblies.
	size_t material = 0;  // Index into the material table.
	XMFLOAT4X4 transform;  // Mesh-local space.
	XMFLOAT3 boundingSphereCenter{ 0.f, 0.f, 0.f };  // Subset-local space.
	float boundingSphereRadius = 0.f;
};

class MeshFactory
{
private:
	RenderDevice* device = nullptr;

public:
	BufferHandle indexBuffer;
	BufferHandle vertexPositionBuffer;  // Stores vertex positions.
	BufferHandle vertexExtraBuffer;  // Stores all other vertex attributes.

private:
	size_t indexOffset = 0;
	size_t vertexPositionOffset = 0;
	size_t vertexExtrasOffset = 0;

	// Creates one of the geometry buffers, ready to be read from.
	BufferHandle CreateGeometryBuffer(size_t bytes, uint32_t bindFlags, D3D12_RESOURCE_STATES state, const std::wstring_view name);

	// Makes sure the buffer can fit the required number of bytes. If it can't, replaces the buffer with a larger one,
	// preserving its contents. Returns false if this isn't possible, in which case the buffer is left untouched.
	bool ReserveGeometryBuffer(BufferHandle& buffer, size_t usedBytes, size_t requiredBytes, const std::wstring_view name);

	// Returns nothing if the mesh doesn't fit.
	std::optional<PrimitiveOffset> AllocateMesh(const std::vector<uint8_t>& vertexPositionData, const std::vector<uint8_t>& vertexExtraData,
		const std::vector<uint8_t>& indexData);

public:
	MeshFactory(RenderDevice* inDevice);
	~MeshFactory();

	// Returns nothing if the mesh doesn't fit.
	std::optional<MeshComponent> CreateMeshComponent(const std::vector<PrimitiveAssembly>& assemblies, const std::vector<MeshInstance>& instances);
};
