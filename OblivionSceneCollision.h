#pragma once

#include "OblivionMath.h"
#include "OblivionScene.h"
#include "OblivionPhysics.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ob
{
    // Scene-level collision queries that operate on authored scene collider data.
    // These are useful in editor mode (when no runtime is active) and also
    // serve as a fallback when runtime has not been built.
    class SceneCollisionQueries
    {
    public:
        struct Hit
        {
            ObjID objectId = 0;
            uint32_t colliderIndex = 0;
            bool trigger = false;
        };

        struct RayHit
        {
            bool hit = false;
            ObjID objectId = 0;
            WorldPosition point;
            Vec3d normal;
            double distance = 0.0;
            bool trigger = false;
        };

        static bool BuildColliderAabb(const SceneDocument& scene, const SceneObjectData& object,
            PhysicsAabb& outAabb)
        {
            if (!object.hasCollider || !object.active) return false;

            WorldPosition center;
            if (!TryGetWorldPosition(scene, object.id, center))
                return false;

            const Vec3 worldScale = GetWorldScaleApprox(scene, object.id);
            const double sx = std::max(0.0001, static_cast<double>(std::abs(worldScale.x)));
            const double sy = std::max(0.0001, static_cast<double>(std::abs(worldScale.y)));
            const double sz = std::max(0.0001, static_cast<double>(std::abs(worldScale.z)));

            PhysicsCollider temp;
            temp.shape = static_cast<PhysicsShapeType>(std::clamp(object.colliderShape, 0, 2));
            temp.position = center;
            temp.active = true;
            if (temp.shape == PhysicsShapeType::Box)
            {
                temp.halfExtents = Vec3d(
                    std::max(0.001, static_cast<double>(object.colliderHalfExtents[0]) * sx),
                    std::max(0.001, static_cast<double>(object.colliderHalfExtents[1]) * sy),
                    std::max(0.001, static_cast<double>(object.colliderHalfExtents[2]) * sz));
            }
            else if (temp.shape == PhysicsShapeType::Sphere)
            {
                const double uniform = std::max(std::max(sx, sy), sz);
                temp.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * uniform);
                temp.halfExtents = Vec3d(temp.radius, temp.radius, temp.radius);
            }
            else
            {
                const double radial = std::max(sx, sz);
                temp.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * radial);
                temp.capsuleHalfHeight = std::max(0.0, static_cast<double>(object.colliderCapsuleHalfHeight) * sy);
                temp.halfExtents = Vec3d(temp.radius, temp.radius + temp.capsuleHalfHeight, temp.radius);
            }

            // For query AABB we just need the conservative extents.
            // ComputeShapeHalfExtents is private on PhysicsWorld; replicate the box case and
            // use the conservative bounds for sphere/capsule directly.
            if (temp.shape == PhysicsShapeType::Box)
            {
                // Conservative: treat as axis-aligned box in world space (rotation not applied in this foundation).
                outAabb.center = center;
                outAabb.halfExtents = temp.halfExtents;
                return true;
            }
            if (temp.shape == PhysicsShapeType::Sphere)
            {
                outAabb.center = center;
                outAabb.halfExtents = Vec3d(temp.radius, temp.radius, temp.radius);
                return true;
            }
            // Capsule
            outAabb.center = center;
            outAabb.halfExtents = Vec3d(temp.radius, temp.radius + temp.capsuleHalfHeight, temp.radius);
            return true;
        }

        static bool OverlapBox(const SceneDocument& scene, const WorldPosition& center, const Vec3d& halfExtents,
            std::vector<Hit>& outHits, bool includeTriggers = true)
        {
            outHits.clear();
            if (!center.IsCanonical()) return false;
            PhysicsWorld tempWorld;

            // Build query as a box collider in a temporary world.
            PhysicsCollider query;
            query.id = 1;
            query.bodyId = 0;
            query.position = center;
            query.shape = PhysicsShapeType::Box;
            query.halfExtents = halfExtents;
            query.active = true;

            // Instead of using a private overlap path, build a temp world with the query and each candidate.
            uint32_t nextId = 2;
            for (const SceneObjectData& object : scene.objs)
            {
                if (!object.hasCollider || !object.active) continue;
                if (!includeTriggers && object.colliderIsTrigger) continue;

                WorldPosition objPos;
                if (!TryGetWorldPosition(scene, object.id, objPos)) continue;

                PhysicsCollider c;
                c.id = nextId++;
                c.bodyId = 0;
                c.position = objPos;
                c.shape = static_cast<PhysicsShapeType>(std::clamp(object.colliderShape, 0, 2));
                c.trigger = object.colliderIsTrigger;
                c.active = true;

                const Vec3 worldScale = GetWorldScaleApprox(scene, object.id);
                const double sx = std::max(0.0001, static_cast<double>(std::abs(worldScale.x)));
                const double sy = std::max(0.0001, static_cast<double>(std::abs(worldScale.y)));
                const double sz = std::max(0.0001, static_cast<double>(std::abs(worldScale.z)));
                if (c.shape == PhysicsShapeType::Box)
                {
                    c.halfExtents = Vec3d(
                        std::max(0.001, static_cast<double>(object.colliderHalfExtents[0]) * sx),
                        std::max(0.001, static_cast<double>(object.colliderHalfExtents[1]) * sy),
                        std::max(0.001, static_cast<double>(object.colliderHalfExtents[2]) * sz));
                }
                else if (c.shape == PhysicsShapeType::Sphere)
                {
                    const double uniform = std::max(std::max(sx, sy), sz);
                    c.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * uniform);
                    c.halfExtents = Vec3d(c.radius, c.radius, c.radius);
                }
                else
                {
                    const double radial = std::max(sx, sz);
                    c.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * radial);
                    c.capsuleHalfHeight = std::max(0.0, static_cast<double>(object.colliderCapsuleHalfHeight) * sy);
                    c.halfExtents = Vec3d(c.radius, c.radius + c.capsuleHalfHeight, c.radius);
                }

                PhysicsWorld localWorld;
                if (!localWorld.AddCollider(query)) continue;
                if (!localWorld.AddCollider(c)) continue;
                std::vector<PhysicsOverlapHit> hits;
                if (!localWorld.QueryOverlapBox(center, halfExtents, hits))
                    continue;
                for (const PhysicsOverlapHit& h : hits)
                {
                    if (h.colliderId == c.id)
                    {
                        outHits.push_back(Hit{ object.id, c.id, c.trigger });
                        break;
                    }
                }
            }

            std::sort(outHits.begin(), outHits.end(), [](const Hit& a, const Hit& b) { return a.objectId < b.objectId; });
            return true;
        }

        static bool Raycast(const SceneDocument& scene, const PhysicsRay& ray,
            RayHit& outHit, bool includeTriggers = true)
        {
            outHit = RayHit{};

            PhysicsRaycastHit best;
            best.hit = false;
            best.distance = ray.maxDistance;

            for (const SceneObjectData& object : scene.objs)
            {
                if (!object.hasCollider || !object.active) continue;
                if (!includeTriggers && object.colliderIsTrigger) continue;

                WorldPosition objPos;
                if (!TryGetWorldPosition(scene, object.id, objPos)) continue;

                PhysicsCollider c;
                c.id = 1;
                c.bodyId = 0;
                c.position = objPos;
                c.shape = static_cast<PhysicsShapeType>(std::clamp(object.colliderShape, 0, 2));
                c.trigger = object.colliderIsTrigger;
                c.active = true;

                const Vec3 worldScale = GetWorldScaleApprox(scene, object.id);
                const double sx = std::max(0.0001, static_cast<double>(std::abs(worldScale.x)));
                const double sy = std::max(0.0001, static_cast<double>(std::abs(worldScale.y)));
                const double sz = std::max(0.0001, static_cast<double>(std::abs(worldScale.z)));
                if (c.shape == PhysicsShapeType::Box)
                {
                    c.halfExtents = Vec3d(
                        std::max(0.001, static_cast<double>(object.colliderHalfExtents[0]) * sx),
                        std::max(0.001, static_cast<double>(object.colliderHalfExtents[1]) * sy),
                        std::max(0.001, static_cast<double>(object.colliderHalfExtents[2]) * sz));
                }
                else if (c.shape == PhysicsShapeType::Sphere)
                {
                    const double uniform = std::max(std::max(sx, sy), sz);
                    c.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * uniform);
                    c.halfExtents = Vec3d(c.radius, c.radius, c.radius);
                }
                else
                {
                    const double radial = std::max(sx, sz);
                    c.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * radial);
                    c.capsuleHalfHeight = std::max(0.0, static_cast<double>(object.colliderCapsuleHalfHeight) * sy);
                    c.halfExtents = Vec3d(c.radius, c.radius + c.capsuleHalfHeight, c.radius);
                }

                PhysicsWorld localWorld;
                if (!localWorld.AddCollider(c)) continue;
                PhysicsRaycastHit hit;
                PhysicsRay localRay = ray;
                localRay.maxDistance = best.hit ? best.distance : ray.maxDistance;
                if (!localWorld.Raycast(localRay, hit, includeTriggers)) continue;
                if (!hit.hit) continue;
                if (!best.hit || hit.distance < best.distance)
                {
                    best = hit;
                    outHit.hit = true;
                    outHit.objectId = object.id;
                    outHit.point = hit.point;
                    outHit.normal = hit.normal;
                    outHit.distance = hit.distance;
                    outHit.trigger = hit.trigger;
                }
            }

            return true;
        }
    };
}
