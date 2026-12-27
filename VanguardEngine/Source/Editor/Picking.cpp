// Copyright (c) 2019-2022 Andrew Depke

#include <Editor/Picking.h>

#include <Core/CoreComponents.h>
#include <Core/ConsoleVariable.h>
#include <Rendering/RenderComponents.h>
#include <Rendering/Object.h>
#include <Asset/MeshGeometryUtils.h>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace DirectX;

// #TODO: Consolidate into a common header.
float RaySphereIntersect(XMVECTOR origin, XMVECTOR direction, XMVECTOR sphereCenter, float sphereRadius)
{
	const XMVECTOR offset = XMVectorSubtract(origin, sphereCenter);
	const float b = XMVectorGetX(XMVector3Dot(direction, offset));
	const float c = XMVectorGetX(XMVector3Dot(offset, offset)) - sphereRadius * sphereRadius;

	// Origin inside the sphere counts as a hit at t = 0.
	if (c <= 0.f)
	{
		return 0.f;
	}

	// Sphere is entirely behind the ray.
	if (b > 0.f)
	{
		return -1.f;
	}

	const float discriminant = b * b - c;
	if (discriminant < 0.f)
	{
		return -1.f;
	}

	return -b - std::sqrt(discriminant);
}

// Intersects a box with a size of 1, centered at the origin of the given transform. Returns the distance where the ray exits
// the box, 0 if the origin is inside, or -1 if there's no hit.
float RayBoxExitIntersect(XMVECTOR origin, XMVECTOR direction, const XMMATRIX& boxMatrix)
{
	// The direction isn't normalized after the transform, so that the distances are still in world space.
	const XMMATRIX inverseMatrix = XMMatrixInverse(nullptr, boxMatrix);
	XMFLOAT3 localOrigin, localDirection;
	XMStoreFloat3(&localOrigin, XMVector3TransformCoord(origin, inverseMatrix));
	XMStoreFloat3(&localDirection, XMVector3TransformNormal(direction, inverseMatrix));

	float entry = -std::numeric_limits<float>::max();
	float exit = std::numeric_limits<float>::max();

	const auto intersectAxis = [&](float axisOrigin, float axisDirection)
	{
		// Avoids dividing 0 by 0.
		if (std::abs(axisDirection) < 1e-7f)
		{
			axisDirection = 1e-7f;
		}

		const float a = (-0.5f - axisOrigin) / axisDirection;
		const float b = (0.5f - axisOrigin) / axisDirection;
		entry = std::max(entry, std::min(a, b));
		exit = std::min(exit, std::max(a, b));
	};

	intersectAxis(localOrigin.x, localDirection.x);
	intersectAxis(localOrigin.y, localDirection.y);
	intersectAxis(localOrigin.z, localDirection.z);

	// Missed, or the box is entirely behind the ray.
	if (exit < entry || exit < 0.f)
	{
		return -1.f;
	}

	return entry <= 0.f ? 0.f : exit;
}

namespace Picking
{
	void ProjectUIToWorld(float mouseX, float mouseY,
		float viewportWidth, float viewportHeight,
		float uvCropX, float uvCropY,
		const XMMATRIX& view, const XMMATRIX& projection,
		XMVECTOR& origin, XMVECTOR& direction)
	{
		// Pixel -> UV inside the (possibly larger) render target. The scene image samples the
		// render target with the [uvCrop, 1 - uvCrop] window, so remap accordingly.
		const float u = uvCropX + (mouseX / viewportWidth) * (1.f - 2.f * uvCropX);
		const float v = uvCropY + (mouseY / viewportHeight) * (1.f - 2.f * uvCropY);

		// UV -> NDC.
		const float ndcX = u * 2.f - 1.f;
		const float ndcY = -(v * 2.f - 1.f);

		const XMMATRIX viewProjection = XMMatrixMultiply(view, projection);
		const XMMATRIX invViewProjection = XMMatrixInverse(nullptr, viewProjection);

		// The near plane is at z=1 due to the inverse depth. TransformCoord performs the perspective divide, giving us
		// a proper world-space point.
		origin = XMVector3TransformCoord(XMVectorSet(ndcX, ndcY, 1.f, 1.f), invViewProjection);

		// The far plane at z=0 is infinitely far away, so unprojecting it gives a direction (w=0) instead of a point.
		direction = XMVector3Normalize(XMVector4Transform(XMVectorSet(ndcX, ndcY, 0.f, 1.f), invViewProjection));
	}

	entt::entity Pick(const entt::registry& registry, XMVECTOR origin, XMVECTOR direction)
	{
		entt::entity hit = entt::null;
		float bestT = std::numeric_limits<float>::max();

		// Large entities like terrain have massive bounding spheres that always win (t=0), so
		// try to find the smallest selected radius and prefer that, otherwise fall back to
		// closest sphere.
		entt::entity enclosingHit = entt::null;
		float enclosingRadius = std::numeric_limits<float>::max();

		const auto testHit = [&](entt::entity entity, float t, float radius)
		{
			if (t > 0.f && t < bestT)
			{
				bestT = t;
				hit = entity;
			}

			else if (t == 0.f && radius < enclosingRadius)
			{
				enclosingRadius = radius;
				enclosingHit = entity;
			}
		};

		const auto view = registry.view<const TransformComponent, const MeshComponent>();
		view.each([&](auto entity, const TransformComponent& transform, const MeshComponent& mesh)
		{
			const auto entityMatrix = BuildObjectWorldMatrix(transform);

			// Search against all subset bounding spheres to find the best match for the entity.
			for (const auto& subset : mesh.subsets)
			{
				const auto worldMatrix = XMMatrixMultiply(XMLoadFloat4x4(&subset.transform), entityMatrix);
				const auto center = XMVector3Transform(XMLoadFloat3(&subset.boundingSphereCenter), worldMatrix);
				const float radius = subset.boundingSphereRadius * MeshGeometry::MaxScaleAxis(worldMatrix);

				testHit(entity, RaySphereIntersect(origin, direction, center, radius), radius);
			}
		});

		// Media is see-through, so entities inside of a volume need to be selectable. Comparing against the exit of the volume
		// prefers anything inside of it, but still prefers the volume over anything behind it.
		const auto mediaView = registry.view<const TransformComponent, const ParticipatingMediaComponent>();
		mediaView.each([&](auto entity, const TransformComponent& transform, const ParticipatingMediaComponent&)
		{
			// Flat volumes aren't rendered, and their transform can't be inverted.
			if (std::min({ std::abs(transform.scale.x), std::abs(transform.scale.y), std::abs(transform.scale.z) }) < 0.001f)
			{
				return;
			}

			const float radius = 0.5f * XMVectorGetX(XMVector3Length(XMLoadFloat3(&transform.scale)));
			testHit(entity, RayBoxExitIntersect(origin, direction, BuildObjectWorldMatrix(transform)), radius);
		});

		// The range of a point light is invisible and often covers most of the scene, so it can't compete with other entities.
		// Clicking near the position of a light selects it like any other entity, but anywhere else in range is only a fallback.
		constexpr float lightHandleSize = 0.025f;  // Relative to the distance from the camera, for a constant size on the screen.
		const float lightCutoff = *CvarGet("lightCutoff", float);
		entt::entity lightHit = entt::null;
		float bestLightOffset = std::numeric_limits<float>::max();

		const auto lightView = registry.view<const TransformComponent, const LightComponent>();
		lightView.each([&](auto entity, const TransformComponent& transform, const LightComponent& light)
		{
			if (light.type != LightType::Point)
			{
				return;
			}

			// Find the point on the ray closest to the light, ignoring lights behind the camera.
			const XMVECTOR toLight = XMVectorSubtract(XMLoadFloat3(&transform.translation), origin);
			const float t = XMVectorGetX(XMVector3Dot(toLight, direction));
			if (t <= 0.f)
			{
				return;
			}

			const float radius = light.ComputeRadius(lightCutoff);
			const float distance = XMVectorGetX(XMVector3Length(XMVectorSubtract(toLight, XMVectorScale(direction, t))));
			if (distance > radius)
			{
				return;
			}

			const float offset = distance / t;
			if (offset < lightHandleSize)
			{
				testHit(entity, t, radius);
			}

			// Ranges tend to overlap, so prefer the light that appears closest to the cursor.
			if (offset < bestLightOffset)
			{
				bestLightOffset = offset;
				lightHit = entity;
			}
		});

		if (hit != entt::null)
		{
			return hit;
		}

		return enclosingHit != entt::null ? enclosingHit : lightHit;
	}
}
