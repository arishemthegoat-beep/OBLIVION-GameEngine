
#pragma once

#include "OblivionMath.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>

namespace ob
{
    struct Ray
    {
        Vec3 origin;
        Vec3 direction;
    };

    struct AABB
    {
        Vec3 min;
        Vec3 max;
    };

    inline Ray MakeViewportRay(
        const FlyCam& camera,
        float mouseX,
        float mouseY,
        float viewportX,
        float viewportY,
        float viewportWidth,
        float viewportHeight,
        float fovYDeg = 60.0f)
    {
        Ray ray{};
        ray.origin = camera.pos;

        if (viewportWidth <= 0.0f || viewportHeight <= 0.0f)
        {
            ray.direction = Normalize(camera.Forward());
            return ray;
        }

        const float nx =
            2.0f * ((mouseX - viewportX) / viewportWidth) - 1.0f;

        const float ny =
            1.0f - 2.0f * ((mouseY - viewportY) / viewportHeight);

        const float aspect = viewportWidth / viewportHeight;
        const float tanHalfFov =
            std::tan(fovYDeg * kDeg2Rad * 0.5f);

        const Vec3 forward = Normalize(camera.Forward());
        const Vec3 right = Normalize(camera.Right());
        const Vec3 up = Normalize(Cross(forward, right));

        ray.direction = Normalize(
            forward +
            right * (nx * aspect * tanHalfFov) +
            up * (ny * tanHalfFov));

        return ray;
    }

    inline bool IntersectRayAABB(
        const Ray& ray,
        const AABB& box,
        float& distance)
    {
        float tMin = 0.0f;
        float tMax = FLT_MAX;

        const float origin[3] = {
            ray.origin.x, ray.origin.y, ray.origin.z
        };

        const float direction[3] = {
            ray.direction.x, ray.direction.y, ray.direction.z
        };

        const float minimum[3] = {
            box.min.x, box.min.y, box.min.z
        };

        const float maximum[3] = {
            box.max.x, box.max.y, box.max.z
        };

        for (int axis = 0; axis < 3; ++axis)
        {
            if (std::fabs(direction[axis]) < 1e-8f)
            {
                if (origin[axis] < minimum[axis] ||
                    origin[axis] > maximum[axis])
                {
                    return false;
                }

                continue;
            }

            const float invDirection = 1.0f / direction[axis];

            float t1 = (minimum[axis] - origin[axis]) * invDirection;
            float t2 = (maximum[axis] - origin[axis]) * invDirection;

            if (t1 > t2)
                std::swap(t1, t2);

            tMin = (std::max)(tMin, t1);
            tMax = (std::min)(tMax, t2);

            if (tMin > tMax)
                return false;
        }

        if (tMax < 0.0f)
            return false;

        distance = tMin;
        return true;
    }

    inline AABB TransformAABB(
        const AABB& local,
        const Mat4& world)
    {
        AABB result{
            Vec3(FLT_MAX, FLT_MAX, FLT_MAX),
            Vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX)
        };

        for (int i = 0; i < 8; ++i)
        {
            const Vec3 corner(
                (i & 1) ? local.max.x : local.min.x,
                (i & 2) ? local.max.y : local.min.y,
                (i & 4) ? local.max.z : local.min.z);

            const Vec3 p = TransformPoint(world, corner);

            result.min.x = (std::min)(result.min.x, p.x);
            result.min.y = (std::min)(result.min.y, p.y);
            result.min.z = (std::min)(result.min.z, p.z);

            result.max.x = (std::max)(result.max.x, p.x);
            result.max.y = (std::max)(result.max.y, p.y);
            result.max.z = (std::max)(result.max.z, p.z);
        }

        return result;
    }

    // Returns the index of the closest intersected object.
    // Returns -1 when no object is hit.
    inline int PickNearestAABB(
        const Ray& ray,
        const AABB* boxes,
        std::size_t count,
        float* hitDistance = nullptr)
    {
        if (!boxes || count == 0)
            return -1;

        int selectedIndex = -1;
        float nearestDistance = FLT_MAX;

        for (std::size_t i = 0; i < count; ++i)
        {
            float distance = 0.0f;

            if (IntersectRayAABB(ray, boxes[i], distance) &&
                distance < nearestDistance)
            {
                nearestDistance = distance;
                selectedIndex = static_cast<int>(i);
            }
        }

        if (selectedIndex >= 0 && hitDistance)
            *hitDistance = nearestDistance;

        return selectedIndex;
    }
}
