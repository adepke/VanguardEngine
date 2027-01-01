// Copyright (c) 2019-2022 Andrew Depke

#pragma once

#include <Rendering/Base.h>
#include <Rendering/ResourceHandle.h>
#include <Rendering/ShaderStructs.h>
#include <Rendering/SparseVolume.h>

// #TODO: Huge header leakage for serialization, json_fwd doesn't help here either.
#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

struct PrimitiveOffset
{
	size_t index = 0;
	size_t position = 0;
	size_t extra = 0;

	PrimitiveOffset operator+(const PrimitiveOffset& other) const
	{
		return { index + other.index, position + other.position, extra + other.extra };
	}

	PrimitiveOffset& operator+=(const PrimitiveOffset& other)
	{
		*this = *this + other;
		return *this;
	}
};

// Do not serialize this component, it is rebuilt at runtime from an AssetComponent.
struct MeshComponent
{
	struct Subset
	{
		PrimitiveOffset localOffset;
		size_t vertices;
		size_t indices;
		size_t materialIndex;
		XMFLOAT4X4 transform;  // Mesh-local space.
		XMFLOAT3 boundingSphereCenter;  // Subset-local space.
		float boundingSphereRadius;
	};

	std::vector<Subset> subsets;

	PrimitiveOffset globalOffset;

	VertexMetadata metadata;
};

// Tracks a GPU scene allocation.
// Do not serialize this component, it is managed at runtime by the renderer.
// Do not copy this component, it must be unique per instance.
struct GpuSlotComponent
{
	uint32_t baseSlot = 0;
	uint32_t count = 0;
};

// Tag for entities that have a dirty transform in the GPU scene and must be re-uploaded.
struct TransformDirtyComponent {};

struct CameraComponent
{
	NLOHMANN_DEFINE_TYPE_INTRUSIVE(CameraComponent, nearPlane, fieldOfView);

	float nearPlane = 0.1f;
	float fieldOfView = 1.57079633f;  // 90 Degrees.
};

enum class LightType
{
	Point,
	Directional
};

struct LightComponent
{
	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(LightComponent, type, color, intensity, sourceRadius);

	LightType type = LightType::Point;
	XMFLOAT3 color = { 1.f, 1.f, 1.f };
	// Point lights only.
	float intensity = 100.f;  // Irradiance at a distance of 1 meter, falls off with the squared distance.
	float sourceRadius = 0.f;

	// Distance where the irradiance of a point light falls to the cutoff, in meters. The light fades out completely there.
	float ComputeRadius(float cutoff) const
	{
		// Use the brightest channel instead of the luminance, otherwise blue lights would end too early.
		const float irradiance = std::max({ color.x, color.y, color.z, 0.f }) * intensity;
		return std::max(std::sqrt(irradiance / std::max(cutoff, 1e-6f)), 0.01f);
	}
};

enum class TimeOfDayAnimation
{
	Static,
	Cycle,
	Oscillate
};

struct TimeOfDayComponent
{
	NLOHMANN_DEFINE_TYPE_INTRUSIVE(TimeOfDayComponent, solarZenithAngle, speed, animation);

	float solarZenithAngle = 0.f;
	float speed = 0.f;
	TimeOfDayAnimation animation = TimeOfDayAnimation::Static;
};

// Considered using EnTT registry context for singleton-like behavior, but this context doesn't
// serialize. So instead, using a component like other systems.
struct WeatherComponent
{
	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WeatherComponent, coverage, precipitation, windStrength, windDirection);

	float coverage = 0.f;
	float precipitation = 0.f;
	float windStrength = 0.f;
	XMFLOAT2 windDirection = { 0.f, 0.f };
};

// Fog or smoke that fills a box. The box comes from the transform of the entity, where a scale of 1 is 1 meter.
struct ParticipatingMediaComponent
{
	// Missing fields fall back to the defaults, so that adding more of them doesn't break existing scenes.
	NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(ParticipatingMediaComponent, scattering, extinction, anisotropy, emissive,
		noiseStrength, noiseSize, noiseVelocity);

	XMFLOAT3 scattering = { 0.045f, 0.045f, 0.045f };  // Per meter.
	float extinction = 0.05f;  // Per meter.
	float anisotropy = 0.f;  // Henyey-Greenstein, from -0.9 (backward) to 0.9 (forward).
	XMFLOAT3 emissive = { 0.f, 0.f, 0.f };  // Radiance per meter.
	float noiseStrength = 0.f;  // 0 is uniform, with 1 the noise can remove all of the density.
	float noiseSize = 10.f;  // Meters until the noise repeats.
	XMFLOAT3 noiseVelocity = { 0.f, 0.f, 0.f };  // Meters per second, in the space of the box.
};

// Replaces the uniform density of the ParticipatingMediaComponent.
// Do not serialize this component, it is rebuilt at runtime from an AssetComponent.
struct SparseVolumeComponent
{
	std::optional<SparseVolume> volume;  // Empty if it failed to load, in which case the media isn't rendered.
};
