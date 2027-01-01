// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/RenderComponents.h>
#include <Rendering/SparseVolume.h>

#include <filesystem>
#include <optional>

class RenderDevice;
class MeshFactory;

namespace AssetLoader
{
	// Returns nothing if the asset failed to load.
	std::optional<MeshComponent> LoadMesh(RenderDevice& device, MeshFactory& factory, const std::filesystem::path& path);

	// Whether the asset is a volume instead of a mesh. Only looks at the extension.
	bool IsVolume(const std::filesystem::path& path);

	// Returns nothing if the asset failed to load.
	std::optional<SparseVolume> LoadVolume(RenderDevice& device, const std::filesystem::path& path);
}