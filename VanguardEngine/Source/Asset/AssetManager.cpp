// Copyright (c) 2019-2022 Andrew Depke

#include <Asset/AssetManager.h>
#include <Asset/AssetLoader.h>
#include <Asset/AssetComponents.h>
#include <Core/Base.h>
#include <Core/ConsoleVariable.h>
#include <Rendering/Renderer.h>
#include <Rendering/ShaderStructs.h>
#include <Threading/ParallelFor.h>
#include <Utility/StringTools.h>

#include <algorithm>
#include <chrono>
#include <vector>

// Finds the image used by a texture. Returns -1 if there isn't one.
int GetTextureImage(const tinygltf::Model& model, int textureIndex)
{
	if (textureIndex < 0 || textureIndex >= (int)model.textures.size())
	{
		return -1;
	}

	// An invalid source is not necessarily an error, could be from an unsupported extension.
	const auto source = model.textures[textureIndex].source;
	return source < (int)model.images.size() ? source : -1;
}

// Used as the key for assets that are already loaded.
std::wstring GetAssetKey(const std::filesystem::path& path)
{
	// Find the canonical representation of the path.
	std::error_code ec;
	const auto canonical = std::filesystem::weakly_canonical(path, ec);
	return (ec ? path : canonical).generic_wstring();
}

// Files only contain the density, so this has to guess what the media is made of.
ParticipatingMediaComponent GetDefaultMedia(const SparseVolume& volume)
{
	// Optical depth along the longest side, if all of it had the average density. Sizes and densities vary a lot between files, so
	// using the same extinction for all of them would make some invisible and others solid. The same goes for the highest density,
	// which can be a lot higher than everything else.
	constexpr float opticalDepth = 10.f;
	constexpr float albedo = 0.9f;

	const auto size = volume.GetDefaultSize();
	const float extinction = opticalDepth / (std::max({ size.x, size.y, size.z }) * volume.averageDensity);

	return ParticipatingMediaComponent{
		.scattering = { extinction * albedo, extinction * albedo, extinction * albedo },
		.extinction = extinction
	};
}

void AssetManager::FreeUnusedVolumes(const entt::registry& registry)
{
	if (loadedVolumes.empty())
	{
		return;
	}

	auto& resourceManager = device->GetResourceManager();
	std::erase_if(loadedVolumes, [&](const auto& loaded)
	{
		for (const auto& [entity, component] : registry.view<const SparseVolumeComponent>().each())
		{
			if (component.volume && component.volume->density.handle == loaded.second.density.handle)
			{
				return false;
			}
		}

		// Frames in flight can still be reading it.
		resourceManager.AddFrameResource(device->GetFrameIndex(), loaded.second.density);
		return true;
	});
}

void AssetManager::Initialize(RenderDevice* inDevice)
{
	device = inDevice;

	CvarCreate("textureCompression", "Compress model textures to BC7. Only affects models loaded afterwards. 0=off, 1=on", 1);
}

std::optional<MeshComponent> AssetManager::LoadModel(const std::filesystem::path& path)
{
	const auto key = GetAssetKey(path);

	// Check cache for a pre-existing version, otherwise fall back to loading it from disk.
	if (const auto it = loadedMeshes.find(key); it != loadedMeshes.end())
	{
		return it->second;
	}

	const auto component = AssetLoader::LoadMesh(*device, *Renderer::Get().meshFactory, path);

	// Don't cache failed loads, so that they can be retried.
	if (component)
	{
		loadedMeshes.emplace(key, *component);
	}

	return component;
}

std::optional<SparseVolume> AssetManager::LoadVolume(const std::filesystem::path& path)
{
	const auto key = GetAssetKey(path);
	if (const auto it = loadedVolumes.find(key); it != loadedVolumes.end())
	{
		return it->second;
	}

	const auto volume = AssetLoader::LoadVolume(*device, path);
	if (volume)
	{
		loadedVolumes.emplace(key, *volume);
	}

	return volume;
}

void AssetManager::LoadTextures()
{
	VGScopedCPUStat("Load Textures");

	auto& model = models.back();
	auto& textures = modelTextures.back();
	const auto Request = [&](int textureIndex, bool sRGB)
	{
		if (const auto image = GetTextureImage(model, textureIndex); image >= 0)
		{
			textures.try_emplace({ image, sRGB });
		}
	};

	for (const auto& material : model.materials)
	{
		Request(material.pbrMetallicRoughness.baseColorTexture.index, true);
		Request(material.pbrMetallicRoughness.metallicRoughnessTexture.index, false);
		Request(material.normalTexture.index, false);
		Request(material.occlusionTexture.index, false);
		Request(material.emissiveTexture.index, true);
	}

	const bool compress = *CvarGet("textureCompression", int) > 0;
	const auto start = std::chrono::steady_clock::now();

	// The map isn't modified while loading, so it's safe to write to the values from multiple threads.
	std::vector<ModelTextures::value_type*> work;
	for (auto& texture : textures)
	{
		work.emplace_back(&texture);
	}

	if (work.size() > 0)
	{
		VGLog(logAsset, "Loading {} textures.", work.size());
	}

	ParallelFor(work.size(), [&](size_t i)
	{
		auto& [key, texture] = *work[i];
		const auto [imageIndex, sRGB] = key;
		const auto& image = model.images[imageIndex];

		if (auto loaded = AssetLoader::LoadTextureData(image.image, sRGB, compress))
		{
			texture.data = std::move(*loaded);
		}

		else
		{
			VGLogWarning(logAsset, "Failed to load image {} '{}', skipping.", imageIndex, Str2WideStr(image.name));
		}
	});

	// These are no longer needed, and can be very large.
	for (auto& image : model.images)
	{
		image.image = {};
	}

	if (work.size() > 0)
	{
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		VGLog(logAsset, "Loaded {} textures in {} ms.", work.size(), elapsed);
	}
}

void AssetManager::ResolveAsset(entt::registry& registry, entt::entity entity)
{
	const auto& asset = registry.get<AssetComponent>(entity);

	// Prefer the relative, fall back to absolute.
	auto path = asset.relativePath;
	if (!std::filesystem::exists(path))
	{
		path = asset.absolutePath;
		if (!std::filesystem::exists(path))
		{
			VGLogWarning(logAsset, "Asset path '{}' not found for entity, skipping resolution.",
				asset.relativePath.generic_wstring());
			registry.emplace<AssetFailedComponent>(entity);
			if (AssetLoader::IsVolume(asset.relativePath))
			{
				registry.emplace_or_replace<SparseVolumeComponent>(entity);  // Otherwise the media turns into a solid box.
			}
			return;
		}
	}

	if (AssetLoader::IsVolume(path))
	{
		const auto volume = LoadVolume(path);
		registry.emplace_or_replace<SparseVolumeComponent>(entity, volume);

		if (volume)
		{
			// Never replaces the settings from a scene.
			registry.get_or_emplace<ParticipatingMediaComponent>(entity, GetDefaultMedia(*volume));
		}

		else
		{
			registry.emplace<AssetFailedComponent>(entity);
		}
	}

	else if (const auto mesh = LoadModel(path))
	{
		registry.emplace<MeshComponent>(entity, *mesh);
	}

	else
	{
		registry.emplace<AssetFailedComponent>(entity);
	}
}

void AssetManager::ResolveAssets(entt::registry& registry)
{
	// Get all entities with an AssetComponent that haven't been loaded yet.
	const auto view = registry.view<AssetComponent>(entt::exclude<MeshComponent, SparseVolumeComponent, AssetFailedComponent>);
	for (const auto entity : view)
	{
		ResolveAsset(registry, entity);
	}
}

size_t AssetManager::EnqueueMaterialLoad(const tinygltf::Material& material)
{
	VGAssert(models.size() > 0, "No models available to queue materials for.");
	VGAssert(modelMaterialQueues.size() == models.size(), "Material queues are out of sync with models.");

	const auto index = Renderer::Get().materialFactory->Create();

	modelMaterialQueues.back().emplace(std::make_pair(material, index));

	return index;
}

void AssetManager::Update(const entt::registry& registry)
{
	FreeUnusedVolumes(registry);

	tinygltf::Model* model = nullptr;
	MaterialQueue* queue = nullptr;
	ModelTextures* textures = nullptr;

	while (models.size() > 0)
	{
		queue = &modelMaterialQueues.front();
		if (queue->size() == 0)
		{
			models.pop_front();
			modelMaterialQueues.pop_front();
			modelTextures.pop_front();
		}

		else
		{
			model = &models.front();
			textures = &modelTextures.front();
			break;
		}
	}

	if (!model)
		return;

	auto [material, bufferIndex] = queue->front();
	queue->pop();

	// Create a single material and upload it to the GPU.

	const auto CreateTexture = [&](int index, std::wstring_view name, bool sRGB) -> uint32_t
	{
		const auto it = textures->find({ GetTextureImage(*model, index), sRGB });
		if (it == textures->end())
		{
			return 0;
		}

		auto& texture = it->second;
		if (texture.bindlessIndex > 0 || texture.data.data.empty())  // No data if the load failed.
		{
			return texture.bindlessIndex;
		}

		auto& resourceManager = device->GetResourceManager();

		const auto resource = resourceManager.Create(TextureDescription{
			.bindFlags = BindFlag::ShaderResource,
			.accessFlags = AccessFlag::CPUWrite,
			.width = texture.data.width,
			.height = texture.data.height,
			.format = texture.data.format,
			.mipLevels = texture.data.mipLevels
		}, name);

		if (resourceManager.Valid(resource))
		{
			resourceManager.WriteMips(resource, texture.data.data);
			// Non pixel state so path tracer can read too.
			device->GetDirectList().TransitionBarrier(resource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			texture.bindlessIndex = resourceManager.Get(resource).SRV->bindlessIndex;
		}

		texture.data = {};

		return texture.bindlessIndex;
	};

	MaterialData materialData{};
	// #TODO: Include asset name in texture name.
	materialData.baseColor = CreateTexture(material.pbrMetallicRoughness.baseColorTexture.index, VGText("Base color asset texture"), true);
	materialData.metallicRoughness = CreateTexture(material.pbrMetallicRoughness.metallicRoughnessTexture.index, VGText("Metallic roughness asset texture"), false);
	materialData.normal = CreateTexture(material.normalTexture.index, VGText("Normal asset texture"), false);
	materialData.occlusion = CreateTexture(material.occlusionTexture.index, VGText("Occlusion asset texture"), false);
	materialData.emissive = CreateTexture(material.emissiveTexture.index, VGText("Emissive asset texture"), true);
	materialData.emissiveFactor.x = static_cast<float>(material.emissiveFactor[0]);
	materialData.emissiveFactor.y = static_cast<float>(material.emissiveFactor[1]);
	materialData.emissiveFactor.z = static_cast<float>(material.emissiveFactor[2]);
	materialData.baseColorFactor.x = static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[0]);
	materialData.baseColorFactor.y = static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[1]);
	materialData.baseColorFactor.z = static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[2]);
	materialData.baseColorFactor.w = static_cast<float>(material.pbrMetallicRoughness.baseColorFactor[3]);
	materialData.metallicFactor = static_cast<float>(material.pbrMetallicRoughness.metallicFactor);
	materialData.roughnessFactor = static_cast<float>(material.pbrMetallicRoughness.roughnessFactor);
	materialData.alphaCutoff = static_cast<float>(material.alphaCutoff);
	materialData.flags = 0;

	if (material.alphaMode == "MASK")
	{
		materialData.flags |= materialFlagAlphaMask;
	}

	else if (material.alphaMode == "BLEND")
	{
		materialData.flags |= materialFlagAlphaBlend;
		// #TODO: transparents aren't supported, so just treat this as a cutoff for now.
		materialData.alphaCutoff = 0.5f;
	}

	if (material.doubleSided)
	{
		materialData.flags |= materialFlagDoubleSided;
	}

	const auto materialBuffer = Renderer::Get().materialFactory->materialBuffer;

	device->GetResourceManager().Write(materialBuffer, materialData, bufferIndex * sizeof(MaterialData));

	Renderer::Get().materialFactory->MarkLoaded(bufferIndex, materialData.flags);
}
