// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/RenderComponents.h>

#include <filesystem>
#include <optional>

class RenderDevice;
class MeshFactory;

namespace AssetLoader
{
	// Returns nothing if the asset failed to load.
	std::optional<MeshComponent> LoadMesh(RenderDevice& device, MeshFactory& factory, const std::filesystem::path& path);
}