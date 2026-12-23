// Copyright (c) 2019-2022 Andrew Depke

#include <Editor/Picking.h>

#include <Core/CoreComponents.h>
#include <Rendering/RenderComponents.h>
#include <Rendering/Object.h>
#include <Asset/MeshGeometryUtils.h>

#include <algorithm>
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
				const float t = RaySphereIntersect(origin, direction, center, radius);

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
			}
		});

		return hit != entt::null ? hit : enclosingHit;
	}
}
