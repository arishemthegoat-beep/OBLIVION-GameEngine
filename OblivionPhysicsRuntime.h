#pragma once

#include "OblivionMath.h"
#include "OblivionScene.h"
#include "OblivionPhysics.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ob
{
    struct PhysicsRuntimeStats
    {
        int bodyCount = 0;
        int colliderCount = 0;
        int dynamicBodyCount = 0;
        int staticBodyCount = 0;
        int kinematicBodyCount = 0;
        int activeContactCount = 0;
        size_t lastCandidatePairs = 0;
        int lastSubsteps = 0;
        double lastStepSeconds = 0.0;
        size_t movedBodies = 0;
    };

    // Bridges the editor/runtime scene representation to the PhysicsWorld.
    // The scene remains the source of truth for authoring; this runtime builds
    // a physics snapshot for Play mode and writes dynamic-body motion back.
    class ScenePhysicsRuntime
    {
    public:
        void Reset()
        {
            m_world.Clear();
            m_objectToBody.clear();
            m_bodyToObject.clear();
            m_stats = PhysicsRuntimeStats{};
            m_built = false;
            m_lastError.clear();
        }

        bool BuildFromScene(const SceneDocument& scene)
        {
            Reset();
            m_world.SetGravity(Vec3d(0.0, -9.81, 0.0));

            uint32_t nextBodyId = 1;
            uint32_t nextColliderId = 1;

            for (const SceneObjectData& object : scene.objs)
            {
                if (!object.active) continue;
                if (!object.hasPhysicsBody && !object.hasCollider) continue;

                WorldPosition worldPosition;
                if (!TryGetWorldPosition(scene, object.id, worldPosition))
                {
                    m_lastError = "Physics build failed: invalid world position for object '" + object.name + "'";
                    Reset();
                    return false;
                }

                const Vec3 worldScale = GetWorldScaleApprox(scene, object.id);

                uint32_t bodyId = 0;
                if (object.hasPhysicsBody)
                {
                    PhysicsBody body;
                    body.id = nextBodyId++;
                    body.position = worldPosition;
                    body.type = static_cast<PhysicsBodyType>(std::clamp(object.physicsBodyType, 0, 2));
                    body.mass = std::max(0.0001, static_cast<double>(object.physicsMass));
                    body.useGravity = object.physicsUseGravity;
                    body.gravityScale = static_cast<double>(object.physicsGravityScale);
                    body.linearDamping = std::max(0.0, static_cast<double>(object.physicsLinearDamping));
                    body.restitution = std::clamp(static_cast<double>(object.physicsRestitution), 0.0, 1.0);
                    body.active = object.active;
                    body.NormalizeType();
                    if (!m_world.AddBody(body))
                    {
                        m_lastError = "Physics build failed: could not add body for object '" + object.name + "'";
                        Reset();
                        return false;
                    }
                    bodyId = body.id;
                    m_objectToBody[object.id] = bodyId;
                    m_bodyToObject[bodyId] = object.id;
                }

                if (object.hasCollider)
                {
                    PhysicsCollider collider;
                    collider.id = nextColliderId++;
                    collider.bodyId = bodyId;
                    collider.position = worldPosition;
                    collider.shape = static_cast<PhysicsShapeType>(std::clamp(object.colliderShape, 0, 2));
                    collider.trigger = object.colliderIsTrigger;
                    collider.active = object.active;

                    const double sx = std::max(0.0001, static_cast<double>(std::abs(worldScale.x)));
                    const double sy = std::max(0.0001, static_cast<double>(std::abs(worldScale.y)));
                    const double sz = std::max(0.0001, static_cast<double>(std::abs(worldScale.z)));

                    if (collider.shape == PhysicsShapeType::Box)
                    {
                        collider.halfExtents = Vec3d(
                            std::max(0.001, static_cast<double>(object.colliderHalfExtents[0]) * sx),
                            std::max(0.001, static_cast<double>(object.colliderHalfExtents[1]) * sy),
                            std::max(0.001, static_cast<double>(object.colliderHalfExtents[2]) * sz));
                    }
                    else if (collider.shape == PhysicsShapeType::Sphere)
                    {
                        const double uniform = std::max(std::max(sx, sy), sz);
                        collider.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * uniform);
                        collider.halfExtents = Vec3d(collider.radius, collider.radius, collider.radius);
                    }
                    else // Capsule
                    {
                        const double radial = std::max(sx, sz);
                        collider.radius = std::max(0.001, static_cast<double>(object.colliderRadius) * radial);
                        collider.capsuleHalfHeight = std::max(0.0, static_cast<double>(object.colliderCapsuleHalfHeight) * sy);
                        collider.halfExtents = Vec3d(collider.radius, collider.radius + collider.capsuleHalfHeight, collider.radius);
                    }

                    if (!m_world.AddCollider(collider))
                    {
                        m_lastError = "Physics build failed: could not add collider for object '" + object.name + "'";
                        Reset();
                        return false;
                    }
                }
            }

            m_built = true;
            RefreshStats(0.0);
            return true;
        }

        bool Step(SceneDocument& scene, double deltaSeconds)
        {
            if (!m_built)
            {
                m_lastError = "Physics runtime step called before build";
                return false;
            }
            if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0)
            {
                m_lastError = "Physics runtime step received invalid delta time";
                return false;
            }
            if (deltaSeconds == 0.0)
            {
                RefreshStats(0.0);
                return true;
            }

            if (!SyncKinematicBodiesFromScene(scene))
                return false;

            if (!m_world.Step(deltaSeconds, m_world.Gravity()))
            {
                m_lastError = "Physics world step failed";
                return false;
            }

            if (!WriteDynamicBodiesBackToScene(scene))
                return false;

            RefreshStats(deltaSeconds);
            return true;
        }

        bool SyncTransformsFromScene(const SceneDocument& scene)
        {
            if (!m_built) return false;
            for (const auto& pair : m_objectToBody)
            {
                const SceneObjectData* object = FindObj(scene, pair.first);
                PhysicsBody* body = m_world.FindBody(pair.second);
                if (!object || !body) continue;
                WorldPosition worldPosition;
                if (!TryGetWorldPosition(scene, object->id, worldPosition))
                    return false;
                body->position = worldPosition;
                body->active = object->active;
            }
            return true;
        }

        bool Raycast(const PhysicsRay& ray, PhysicsRaycastHit& hit, bool includeTriggers = true)
        {
            return m_world.Raycast(ray, hit, includeTriggers);
        }

        bool QueryOverlapBox(const WorldPosition& center, const Vec3d& halfExtents,
            std::vector<PhysicsOverlapHit>& hits)
        {
            return m_world.QueryOverlapBox(center, halfExtents, hits);
        }

        const PhysicsRuntimeStats& Stats() const { return m_stats; }
        const std::string& LastError() const { return m_lastError; }
        PhysicsWorld& World() { return m_world; }
        const PhysicsWorld& World() const { return m_world; }
        bool IsBuilt() const { return m_built; }

        uint32_t BodyIdForObject(ObjID objectId) const
        {
            const auto it = m_objectToBody.find(objectId);
            return it == m_objectToBody.end() ? 0 : it->second;
        }

        ObjID ObjectIdForBody(uint32_t bodyId) const
        {
            const auto it = m_bodyToObject.find(bodyId);
            return it == m_bodyToObject.end() ? 0 : it->second;
        }

    private:
        static bool DecomposeMatrixPosition(const Mat4& m, Vec3& outPos)
        {
            outPos = Vec3(m.m[3][0], m.m[3][1], m.m[3][2]);
            return std::isfinite(outPos.x) && std::isfinite(outPos.y) && std::isfinite(outPos.z);
        }

        bool SyncKinematicBodiesFromScene(const SceneDocument& scene)
        {
            for (auto& pair : m_objectToBody)
            {
                const SceneObjectData* object = FindObj(scene, pair.first);
                PhysicsBody* body = m_world.FindBody(pair.second);
                if (!object || !body) continue;
                if (!body->IsKinematic()) continue;
                WorldPosition worldPosition;
                if (!TryGetWorldPosition(scene, object->id, worldPosition))
                {
                    m_lastError = "Physics sync failed: invalid kinematic object position";
                    return false;
                }
                body->position = worldPosition;
            }
            return true;
        }

        bool WriteDynamicBodiesBackToScene(SceneDocument& scene)
        {
            for (auto& pair : m_objectToBody)
            {
                SceneObjectData* object = FindObj(scene, pair.first);
                const PhysicsBody* body = m_world.FindBody(pair.second);
                if (!object || !body) continue;
                if (!body->IsDynamic()) continue;

                // Write world position back. For root objects with exact world positions,
                // preserve region+local form. For regular local-position roots/children,
                // convert through the parent transform.
                if (object->parentId == 0)
                {
                    if (object->hasWorldPosition)
                    {
                        object->worldPosition = body->position;
                        object->pos[0] = static_cast<float>(body->position.local.x);
                        object->pos[1] = static_cast<float>(body->position.local.y);
                        object->pos[2] = static_cast<float>(body->position.local.z);
                    }
                    else
                    {
                        // Approximate absolute position from region-local.
                        const Vec3d abs = body->position.ToAbsoluteApproximate();
                        object->pos[0] = static_cast<float>(abs.x);
                        object->pos[1] = static_cast<float>(abs.y);
                        object->pos[2] = static_cast<float>(abs.z);
                    }
                }
                else
                {
                    // Child: convert body world position to local space relative to parent world transform.
                    WorldPosition parentWorld;
                    if (!TryGetWorldPosition(scene, object->parentId, parentWorld))
                    {
                        m_lastError = "Physics writeback failed: invalid parent world position";
                        return false;
                    }
                    Vec3d delta;
                    if (!body->position.TryDeltaFrom(parentWorld, delta))
                    {
                        m_lastError = "Physics writeback failed: could not compute local delta";
                        return false;
                    }
                    // This is a simplification (ignores parent rotation/scale for translation-only body).
                    // Sufficient for the current physics foundation.
                    object->pos[0] = static_cast<float>(delta.x);
                    object->pos[1] = static_cast<float>(delta.y);
                    object->pos[2] = static_cast<float>(delta.z);
                }
            }
            return true;
        }

        void RefreshStats(double deltaSeconds)
        {
            m_stats = PhysicsRuntimeStats{};
            m_stats.bodyCount = static_cast<int>(m_world.Bodies().size());
            m_stats.colliderCount = static_cast<int>(m_world.Colliders().size());
            for (const PhysicsBody& body : m_world.Bodies())
            {
                if (body.IsDynamic()) ++m_stats.dynamicBodyCount;
                else if (body.IsKinematic()) ++m_stats.kinematicBodyCount;
                else ++m_stats.staticBodyCount;
            }
            m_stats.activeContactCount = static_cast<int>(m_world.Contacts().size());
            m_stats.lastCandidatePairs = m_world.LastCandidatePairCount();
            m_stats.lastSubsteps = m_world.LastSubstepCount();
            m_stats.lastStepSeconds = deltaSeconds;
            m_stats.movedBodies = m_world.LastMovedBodyCount();
        }

        PhysicsWorld m_world;
        std::unordered_map<ObjID, uint32_t> m_objectToBody;
        std::unordered_map<uint32_t, ObjID> m_bodyToObject;
        PhysicsRuntimeStats m_stats;
        std::string m_lastError;
        bool m_built = false;
    };
}
