// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Utility/Singleton.h>
#include <Rendering/RenderComponents.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/SparseVolume.h>
#include <Asset/TextureLoader.h>

#include <entt/entt.hpp>
#include <tiny_gltf.h>

#include <filesystem>
#include <list>
#include <map>
#include <optional>
#include <queue>
#include <utility>
#include <unordered_map>
#include <functional>
#include <cstdint>
#include <string>

class RenderDevice;

class AssetManager : public Singleton<AssetManager>
{
	using MaterialQueue = std::queue<std::pair<tinygltf::Material, size_t>>;

	struct ModelTexture
	{
		AssetLoader::TextureData data;  // Discarded once uploaded.
		uint32_t bindlessIndex = 0;  // 0 if not uploaded.
	};

	// Maps an (image index, sRGB) to texture.
	using ModelTextures = std::map<std::pair<int, bool>, ModelTexture>;

private:
	RenderDevice* device;
	// #TODO: Poor solution, should rework this.
	std::list<tinygltf::Model> models;
	std::list<MaterialQueue> modelMaterialQueues;
	std::list<ModelTextures> modelTextures;
	// Cache of already loaded meshes, by asset path.
	std::unordered_map<std::wstring, MeshComponent> loadedMeshes;
	// The same for volumes, but only those that are in use.
	std::unordered_map<std::wstring, SparseVolume> loadedVolumes;

	// Volumes can take up hundreds of megabytes each, so they can't be kept around forever.
	void FreeUnusedVolumes(const entt::registry& registry);

public:
	void Initialize(RenderDevice* inDevice);

	// Prepares a new model for loading.
	tinygltf::Model& BeginModel()
	{
		modelMaterialQueues.emplace_back();
		modelTextures.emplace_back();
		return models.emplace_back();
	}

	// Blocking load of the mesh data, will load materials over time. Returns nothing if the model failed to load.
	std::optional<MeshComponent> LoadModel(const std::filesystem::path& path);

	// Blocking load. Returns nothing if the volume failed to load. Has to be added to an entity before the next update.
	std::optional<SparseVolume> LoadVolume(const std::filesystem::path& path);

	// Blocking load of all textures used by the materials of the most recent model. Discards the model's source images.
	void LoadTextures();

	// Loads the asset of an entity with an AssetComponent. Adds a MeshComponent if successful, otherwise an AssetFailedComponent.
	// Volumes always get a SparseVolumeComponent instead, and a ParticipatingMediaComponent if there isn't one yet.
	void ResolveAsset(entt::registry& registry, entt::entity entity);

	// Identifies entities with unloaded AssetComponents and loads them. Doesn't retry assets that already failed.
	void ResolveAssets(entt::registry& registry);

	// Instead of loading all model materials in one frame, stagger loading out over multiple frames.
	size_t EnqueueMaterialLoad(const tinygltf::Material& material);

	void Update(const entt::registry& registry);
};