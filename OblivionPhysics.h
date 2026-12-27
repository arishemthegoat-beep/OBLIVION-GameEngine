#pragma once

#include "OblivionMath.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ob
{
    enum class PhysicsBodyType : uint8_t
    {
        Static = 0,
        Dynamic = 1,
        Kinematic = 2
    };

    enum class PhysicsShapeType : uint8_t
    {
        Box = 0,
        Sphere = 1,
        Capsule = 2
    };

    struct PhysicsBody
    {
        uint32_t id = 0;
        WorldPosition position;
        Vec3d velocity;
        double mass = 1.0;
        double restitution = 0.0;
        double linearDamping = 0.0;
        double gravityScale = 1.0;
        PhysicsBodyType type = PhysicsBodyType::Dynamic;
        bool dynamic = true;      // legacy compatibility
        bool kinematic = false;   // legacy compatibility
        bool useGravity = true;
        bool active = true;

        void NormalizeType()
        {
            if (type == PhysicsBodyType::Static)
            {
                dynamic = false;
                kinematic = false;
            }
            else if (type == PhysicsBodyType::Kinematic)
            {
                dynamic = false;
                kinematic = true;
            }
            else
            {
                dynamic = true;
                kinematic = false;
                type = PhysicsBodyType::Dynamic;
            }
        }

        double InverseMass() const
        {
            const PhysicsBodyType resolved = type == PhysicsBodyType::Dynamic && dynamic && !kinematic
                ? PhysicsBodyType::Dynamic
                : (type == PhysicsBodyType::Kinematic || kinematic ? PhysicsBodyType::Kinematic : PhysicsBodyType::Static);
            return resolved == PhysicsBodyType::Dynamic && active && std::isfinite(mass) && mass > 0.0
                ? 1.0 / mass : 0.0;
        }

        bool IsDynamic() const
        {
            return type == PhysicsBodyType::Dynamic && dynamic && !kinematic;
        }

        bool IsKinematic() const
        {
            return type == PhysicsBodyType::Kinematic || kinematic;
        }
    };

    struct PhysicsCollider
    {
        uint32_t id = 0;
        uint32_t bodyId = 0; // zero means the collider is static
        WorldPosition position;
        Vec3d localCenter;
        Vec3d halfExtents = Vec3d(0.5, 0.5, 0.5); // box half extents (legacy / box shape)
        Vec3d rotationRadians;
        PhysicsShapeType shape = PhysicsShapeType::Box;
        double radius = 0.5;            // sphere/capsule radius
        double capsuleHalfHeight = 0.5; // cylinder half-height along local Y, excluding hemispheres
        bool trigger = false;
        bool active = true;
    };

    struct PhysicsContact
    {
        uint32_t colliderA = 0;
        uint32_t colliderB = 0;
        uint32_t bodyA = 0;
        uint32_t bodyB = 0;
        Vec3d point;
        Vec3d normal;
        double penetration = 0.0;
        bool trigger = false;
    };

    struct PhysicsAabb
    {
        WorldPosition center;
        Vec3d halfExtents;
    };

    struct PhysicsRay
    {
        WorldPosition origin;
        Vec3d direction; // normalized
        double maxDistance = 1000.0;
    };

    struct PhysicsRaycastHit
    {
        bool hit = false;
        uint32_t colliderId = 0;
        uint32_t bodyId = 0;
        WorldPosition point;
        Vec3d normal;
        double distance = 0.0;
        bool trigger = false;
    };

    struct PhysicsOverlapHit
    {
        uint32_t colliderId = 0;
        uint32_t bodyId = 0;
        bool trigger = false;
    };

    // A deterministic rigid-body foundation. Positions are always held
    // as region-plus-local coordinates; only short collision deltas are
    // converted to doubles. The broad phase partitions the world into 64 m
    // X/Z cells inside signed 64-bit regions.
    class PhysicsWorld
    {
    public:
        static constexpr double kBroadphaseCellSize = 64.0;
        static constexpr double kMaxHalfExtent = 4096.0;
        static constexpr double kMaxRayDistance = 1000000.0;

        void Clear()
        {
            m_bodies.clear();
            m_colliders.clear();
            m_proxies.clear();
            m_buckets.clear();
            m_contacts.clear();
            m_accumulator = 0.0;
            m_droppedTimeSeconds = 0.0;
            m_lastSubsteps = 0;
            m_lastCandidatePairs = 0;
            m_lastMovedBodies = 0;
            m_overflowRejections = 0;
            m_broadphaseValid = false;
        }

        void SetGravity(const Vec3d& gravity)
        {
            if (Finite(gravity)) m_gravity = gravity;
        }

        const Vec3d& Gravity() const { return m_gravity; }

        bool AddBody(const PhysicsBody& body)
        {
            if (!body.id || !body.position.IsCanonical() || FindBody(body.id) ||
                !Finite(body.velocity) || !std::isfinite(body.mass) || body.mass < 0.0 ||
                !std::isfinite(body.restitution) || !std::isfinite(body.gravityScale) ||
                !std::isfinite(body.linearDamping) || body.linearDamping < 0.0)
                return false;
            PhysicsBody stored = body;
            stored.NormalizeType();
            m_bodies.push_back(stored);
            InvalidateBroadphase();
            return true;
        }

        bool UpdateBody(const PhysicsBody& body)
        {
            PhysicsBody* existing = FindBody(body.id);
            if (!existing || !body.position.IsCanonical() || !Finite(body.velocity) ||
                !std::isfinite(body.mass) || body.mass < 0.0 ||
                !std::isfinite(body.restitution) || !std::isfinite(body.gravityScale) ||
                !std::isfinite(body.linearDamping) || body.linearDamping < 0.0)
                return false;
            PhysicsBody stored = body;
            stored.NormalizeType();
            *existing = stored;
            InvalidateBroadphase();
            return true;
        }

        bool AddCollider(const PhysicsCollider& collider)
        {
            if (!collider.id || FindCollider(collider.id) || !collider.position.IsCanonical() ||
                !Finite(collider.localCenter) || !Finite(collider.halfExtents) ||
                !Finite(collider.rotationRadians) || !ValidShape(collider) ||
                (collider.bodyId && !FindBody(collider.bodyId)))
                return false;
            m_colliders.push_back(collider);
            InvalidateBroadphase();
            return true;
        }

        bool UpdateCollider(const PhysicsCollider& collider)
        {
            PhysicsCollider* existing = FindCollider(collider.id);
            if (!existing || !collider.position.IsCanonical() ||
                !Finite(collider.localCenter) || !Finite(collider.halfExtents) ||
                !Finite(collider.rotationRadians) || !ValidShape(collider) ||
                (collider.bodyId && !FindBody(collider.bodyId)))
                return false;
            *existing = collider;
            InvalidateBroadphase();
            return true;
        }

        bool RemoveBody(uint32_t id)
        {
            const auto it = std::find_if(m_bodies.begin(), m_bodies.end(),
                [id](const PhysicsBody& body) { return body.id == id; });
            if (it == m_bodies.end()) return false;
            m_bodies.erase(it);
            m_colliders.erase(std::remove_if(m_colliders.begin(), m_colliders.end(),
                [id](const PhysicsCollider& collider) { return collider.bodyId == id; }),
                m_colliders.end());
            InvalidateBroadphase();
            return true;
        }

        bool RemoveCollider(uint32_t id)
        {
            const auto it = std::find_if(m_colliders.begin(), m_colliders.end(),
                [id](const PhysicsCollider& collider) { return collider.id == id; });
            if (it == m_colliders.end()) return false;
            m_colliders.erase(it);
            InvalidateBroadphase();
            return true;
        }

        PhysicsBody* FindBody(uint32_t id)
        {
            const auto it = std::find_if(m_bodies.begin(), m_bodies.end(),
                [id](const PhysicsBody& body) { return body.id == id; });
            return it == m_bodies.end() ? nullptr : &*it;
        }

        const PhysicsBody* FindBody(uint32_t id) const
        {
            const auto it = std::find_if(m_bodies.begin(), m_bodies.end(),
                [id](const PhysicsBody& body) { return body.id == id; });
            return it == m_bodies.end() ? nullptr : &*it;
        }

        PhysicsCollider* FindCollider(uint32_t id)
        {
            const auto it = std::find_if(m_colliders.begin(), m_colliders.end(),
                [id](const PhysicsCollider& collider) { return collider.id == id; });
            return it == m_colliders.end() ? nullptr : &*it;
        }

        const PhysicsCollider* FindCollider(uint32_t id) const
        {
            const auto it = std::find_if(m_colliders.begin(), m_colliders.end(),
                [id](const PhysicsCollider& collider) { return collider.id == id; });
            return it == m_colliders.end() ? nullptr : &*it;
        }

        bool TryGetColliderAabb(uint32_t colliderId, PhysicsAabb& result) const
        {
            const PhysicsCollider* collider = FindCollider(colliderId);
            if (!collider || !collider->active) return false;

            WorldPosition center = collider->position;
            if (collider->bodyId)
            {
                const PhysicsBody* body = FindBody(collider->bodyId);
                if (!body) return false;
                center = body->position;
            }
            if (!center.AddOffset(collider->localCenter)) return false;

            Vec3d half;
            if (!ComputeShapeHalfExtents(*collider, half)) return false;
            result = PhysicsAabb{ center, half };
            return true;
        }

        bool QueryAabb(const PhysicsAabb& query, std::vector<uint32_t>& colliderIds)
        {
            colliderIds.clear();
            if (!query.center.IsCanonical() || !ValidExtents(query.halfExtents) ||
                !BuildBroadphase())
                return false;

            std::vector<CellKey> keys;
            if (!BuildCellKeys(query, keys)) return false;

            std::unordered_set<size_t> candidates;
            for (const CellKey& key : keys)
            {
                const auto it = m_buckets.find(key);
                if (it != m_buckets.end())
                    candidates.insert(it->second.begin(), it->second.end());
            }

            for (size_t proxyIndex : candidates)
            {
                const Proxy& proxy = m_proxies[proxyIndex];
                if (OverlapsAabb(query, PhysicsAabb{ proxy.center, proxy.halfExtents }))
                    colliderIds.push_back(proxy.colliderId);
            }
            std::sort(colliderIds.begin(), colliderIds.end());
            colliderIds.erase(std::unique(colliderIds.begin(), colliderIds.end()), colliderIds.end());
            return true;
        }

        bool QueryOverlapBox(const WorldPosition& center, const Vec3d& halfExtents,
            std::vector<PhysicsOverlapHit>& hits)
        {
            return QueryOverlapShape(PhysicsShapeType::Box, center, halfExtents, 0.0, 0.0, hits);
        }

        bool QueryOverlapSphere(const WorldPosition& center, double radius,
            std::vector<PhysicsOverlapHit>& hits)
        {
            return QueryOverlapShape(PhysicsShapeType::Sphere, center, Vec3d(radius, radius, radius), radius, 0.0, hits);
        }

        bool QueryOverlapCapsule(const WorldPosition& center, double radius, double capsuleHalfHeight,
            std::vector<PhysicsOverlapHit>& hits)
        {
            return QueryOverlapShape(PhysicsShapeType::Capsule, center, Vec3d(radius, radius + capsuleHalfHeight, radius),
                radius, capsuleHalfHeight, hits);
        }

        bool Raycast(const PhysicsRay& ray, PhysicsRaycastHit& hit, bool includeTriggers = true)
        {
            hit = PhysicsRaycastHit{};
            if (!ray.origin.IsCanonical() || !Finite(ray.direction) ||
                !std::isfinite(ray.maxDistance) || ray.maxDistance < 0.0 ||
                ray.maxDistance > kMaxRayDistance || !BuildBroadphase())
                return false;

            const double dirLen = Length3(ray.direction);
            if (!(dirLen > 1e-9)) return false;
            const Vec3d dir(ray.direction.x / dirLen, ray.direction.y / dirLen, ray.direction.z / dirLen);

            // Conservative broadphase: walk ray AABB through covered cells.
            const PhysicsAabb rayBounds = MakeRayBounds(ray.origin, dir, ray.maxDistance);
            std::vector<CellKey> keys;
            if (!BuildCellKeys(rayBounds, keys)) return false;
            std::unordered_set<size_t> candidates;
            for (const CellKey& key : keys)
            {
                const auto it = m_buckets.find(key);
                if (it != m_buckets.end()) candidates.insert(it->second.begin(), it->second.end());
            }

            double bestDistance = ray.maxDistance;
            for (size_t proxyIndex : candidates)
            {
                const Proxy& proxy = m_proxies[proxyIndex];
                if (!includeTriggers && proxy.trigger) continue;
                const PhysicsCollider* collider = FindCollider(proxy.colliderId);
                if (!collider || !collider->active) continue;
                if (!includeTriggers && collider->trigger) continue;

                Vec3d localOrigin;
                if (!ray.origin.TryDeltaFrom(proxy.center, localOrigin)) continue;
                double distance = 0.0;
                Vec3d normal;
                if (!RaycastShape(*collider, proxy.halfExtents, localOrigin, dir, bestDistance, distance, normal))
                    continue;
                if (distance < 0.0 || distance > bestDistance) continue;

                hit.hit = true;
                hit.colliderId = proxy.colliderId;
                hit.bodyId = proxy.bodyId;
                hit.distance = distance;
                hit.normal = normal;
                hit.trigger = collider->trigger;
                hit.point = ray.origin;
                if (!hit.point.AddOffset(Vec3d(dir.x * distance, dir.y * distance, dir.z * distance)))
                    return false;
                bestDistance = distance;
            }
            return true;
        }

        bool Step(double deltaSeconds, const Vec3d& gravity = Vec3d(0.0, -9.81, 0.0))
        {
            if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0 || !Finite(gravity))
                return false;

            m_contacts.clear();
            m_lastSubsteps = 0;
            m_lastCandidatePairs = 0;
            m_lastMovedBodies = 0;
            if (deltaSeconds == 0.0) return BuildBroadphase();

            const double maxAccumulated = kFixedStep * kMaxSubsteps;
            if (deltaSeconds > maxAccumulated)
            {
                m_droppedTimeSeconds += deltaSeconds - maxAccumulated;
                deltaSeconds = maxAccumulated;
            }
            m_accumulator += deltaSeconds;
            while (m_accumulator >= kFixedStep && m_lastSubsteps < kMaxSubsteps)
            {
                if (!IntegrateBodies(kFixedStep, gravity)) return false;
                if (!BuildBroadphase()) return false;
                ResolveContacts();
                m_accumulator -= kFixedStep;
                ++m_lastSubsteps;
            }
            return BuildBroadphase();
        }

        const std::vector<PhysicsBody>& Bodies() const { return m_bodies; }
        const std::vector<PhysicsCollider>& Colliders() const { return m_colliders; }
        const std::vector<PhysicsContact>& Contacts() const { return m_contacts; }
        size_t LastCandidatePairCount() const { return m_lastCandidatePairs; }
        int LastSubstepCount() const { return m_lastSubsteps; }
        size_t LastMovedBodyCount() const { return m_lastMovedBodies; }
        uint64_t OverflowRejectionCount() const { return m_overflowRejections; }
        double DroppedTimeSeconds() const { return m_droppedTimeSeconds; }

    private:
        struct CellKey
        {
            int64_t regionX = 0, regionZ = 0;
            uint16_t cellX = 0, cellZ = 0;
            bool operator==(const CellKey& other) const
            {
                return regionX == other.regionX && regionZ == other.regionZ &&
                    cellX == other.cellX && cellZ == other.cellZ;
            }
        };

        struct CellKeyHash
        {
            size_t operator()(const CellKey& key) const
            {
                size_t h = std::hash<int64_t>{}(key.regionX);
                h ^= std::hash<int64_t>{}(key.regionZ) + 0x9e3779b9u + (h << 6) + (h >> 2);
                h ^= std::hash<uint32_t>{}((static_cast<uint32_t>(key.cellX) << 16) | key.cellZ) +
                    0x9e3779b9u + (h << 6) + (h >> 2);
                return h;
            }
        };

        struct Proxy
        {
            uint32_t colliderId = 0;
            uint32_t bodyId = 0;
            WorldPosition center;
            Vec3d halfExtents;
            bool trigger = false;
        };

        static constexpr double kFixedStep = 1.0 / 60.0;
        static constexpr int kMaxSubsteps = 8;
        static constexpr int kCellsPerRegion = 1024;

        static bool Finite(const Vec3d& v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        static double Length3(const Vec3d& v)
        {
            return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        }

        static double Dot3(const Vec3d& a, const Vec3d& b)
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        static Vec3d Normalize3(const Vec3d& v, const Vec3d& fallback = Vec3d(0.0, 1.0, 0.0))
        {
            const double len = Length3(v);
            return len > 1e-12 ? Vec3d(v.x / len, v.y / len, v.z / len) : fallback;
        }

        static bool ValidExtents(const Vec3d& h)
        {
            return Finite(h) && h.x > 0.0 && h.y > 0.0 && h.z > 0.0 &&
                h.x <= kMaxHalfExtent && h.y <= kMaxHalfExtent && h.z <= kMaxHalfExtent;
        }

        static bool ValidShape(const PhysicsCollider& collider)
        {
            if (collider.shape == PhysicsShapeType::Box)
                return ValidExtents(collider.halfExtents);
            if (collider.shape == PhysicsShapeType::Sphere)
                return std::isfinite(collider.radius) && collider.radius > 0.0 && collider.radius <= kMaxHalfExtent;
            if (collider.shape == PhysicsShapeType::Capsule)
                return std::isfinite(collider.radius) && collider.radius > 0.0 && collider.radius <= kMaxHalfExtent &&
                    std::isfinite(collider.capsuleHalfHeight) && collider.capsuleHalfHeight >= 0.0 &&
                    collider.capsuleHalfHeight <= kMaxHalfExtent &&
                    (collider.radius + collider.capsuleHalfHeight) <= kMaxHalfExtent;
            return false;
        }

        static bool TransformHalfExtents(const PhysicsCollider& collider, Vec3d& out)
        {
            if (!ValidExtents(collider.halfExtents) || !Finite(collider.rotationRadians))
                return false;
            const double cx = std::cos(collider.rotationRadians.x);
            const double sx = std::sin(collider.rotationRadians.x);
            const double cy = std::cos(collider.rotationRadians.y);
            const double sy = std::sin(collider.rotationRadians.y);
            const double cz = std::cos(collider.rotationRadians.z);
            const double sz = std::sin(collider.rotationRadians.z);

            // Rz * Ry * Rx, converted to an axis-aligned world bound.
            const double r00 = cz * cy;
            const double r01 = cz * sy * sx - sz * cx;
            const double r02 = cz * sy * cx + sz * sx;
            const double r10 = sz * cy;
            const double r11 = sz * sy * sx + cz * cx;
            const double r12 = sz * sy * cx - cz * sx;
            const double r20 = -sy;
            const double r21 = cy * sx;
            const double r22 = cy * cx;
            out = Vec3d(
                std::abs(r00) * collider.halfExtents.x + std::abs(r01) * collider.halfExtents.y + std::abs(r02) * collider.halfExtents.z,
                std::abs(r10) * collider.halfExtents.x + std::abs(r11) * collider.halfExtents.y + std::abs(r12) * collider.halfExtents.z,
                std::abs(r20) * collider.halfExtents.x + std::abs(r21) * collider.halfExtents.y + std::abs(r22) * collider.halfExtents.z);
            return ValidExtents(out);
        }

        static bool ComputeShapeHalfExtents(const PhysicsCollider& collider, Vec3d& out)
        {
            if (collider.shape == PhysicsShapeType::Box)
                return TransformHalfExtents(collider, out);
            if (collider.shape == PhysicsShapeType::Sphere)
            {
                out = Vec3d(collider.radius, collider.radius, collider.radius);
                return ValidExtents(out);
            }
            if (collider.shape == PhysicsShapeType::Capsule)
            {
                // Conservative AABB for a Y-axis capsule, rotated by the same
                // rotation as box colliders. This is a foundation approximation.
                const double axisHalf = collider.capsuleHalfHeight + collider.radius;
                PhysicsCollider proxy = collider;
                proxy.shape = PhysicsShapeType::Box;
                proxy.halfExtents = Vec3d(collider.radius, axisHalf, collider.radius);
                return TransformHalfExtents(proxy, out);
            }
            return false;
        }
        static bool AddRangeForAxis(const WorldPosition& low, const WorldPosition& high,
            bool xAxis, std::vector<std::pair<int64_t, std::pair<int, int>>>& ranges)
        {
            ranges.clear();
            const int64_t lowRegion = xAxis ? low.regionX : low.regionZ;
            const int64_t highRegion = xAxis ? high.regionX : high.regionZ;
            const double lowLocal = xAxis ? low.local.x : low.local.z;
            const double highLocal = xAxis ? high.local.x : high.local.z;
            if (highRegion < lowRegion) return false;

            // Cap to a small number of regions/cells to prevent pathological broadphase explosions.
            // Large-world objects should be split; this foundation supports practical collider sizes.
            constexpr uint64_t kMaxRegionSpan = 4;
            const uint64_t regionSpan = static_cast<uint64_t>(highRegion) - static_cast<uint64_t>(lowRegion);
            if (regionSpan > kMaxRegionSpan)
                return false;

            const int lowCell = std::clamp(static_cast<int>(std::floor(lowLocal / kBroadphaseCellSize)),
                0, kCellsPerRegion - 1);
            const int highCell = std::clamp(static_cast<int>(std::floor(highLocal / kBroadphaseCellSize)),
                0, kCellsPerRegion - 1);

            if (lowRegion == highRegion)
            {
                if (highCell < lowCell) return false;
                ranges.emplace_back(lowRegion, std::make_pair(lowCell, highCell));
                return true;
            }

            // First region: lowCell..end
            ranges.emplace_back(lowRegion, std::make_pair(lowCell, kCellsPerRegion - 1));
            // Middle full regions
            int64_t currentRegion = lowRegion;
            for (uint64_t i = 1; i < regionSpan; ++i)
            {
                if (currentRegion == (std::numeric_limits<int64_t>::max)())
                    return false;
                ++currentRegion;
                ranges.emplace_back(currentRegion, std::make_pair(0, kCellsPerRegion - 1));
            }
            // Last region: 0..highCell
            ranges.emplace_back(highRegion, std::make_pair(0, highCell));
            return true;
        }

        static bool BuildCellKeys(const PhysicsAabb& aabb, std::vector<CellKey>& keys)
        {
            keys.clear();
            if (!aabb.center.IsCanonical() || !ValidExtents(aabb.halfExtents)) return false;
            WorldPosition low = aabb.center;
            WorldPosition high = aabb.center;
            if (!low.AddOffset(Vec3d(-aabb.halfExtents.x, -aabb.halfExtents.y, -aabb.halfExtents.z)) ||
                !high.AddOffset(aabb.halfExtents))
                return false;

            std::vector<std::pair<int64_t, std::pair<int, int>>> xRanges, zRanges;
            if (!AddRangeForAxis(low, high, true, xRanges) ||
                !AddRangeForAxis(low, high, false, zRanges))
                return false;

            constexpr size_t kMaxKeys = 4096;
            const size_t estimated =
                static_cast<size_t>(std::max<size_t>(1, xRanges.size())) *
                static_cast<size_t>(std::max<size_t>(1, zRanges.size()));
            // Rough guard; exact count checked below.
            if (estimated > kMaxKeys * 4) return false;

            for (const auto& x : xRanges)
            {
                for (int cellX = x.second.first; cellX <= x.second.second; ++cellX)
                {
                    for (const auto& z : zRanges)
                    {
                        for (int cellZ = z.second.first; cellZ <= z.second.second; ++cellZ)
                        {
                            if (keys.size() >= kMaxKeys)
                                return false;
                            keys.push_back(CellKey{ x.first, z.first,
                                static_cast<uint16_t>(cellX), static_cast<uint16_t>(cellZ) });
                        }
                    }
                }
            }
            return !keys.empty();
        }

        static bool OverlapsAabb(const PhysicsAabb& a, const PhysicsAabb& b,
            Vec3d* normal = nullptr, double* penetration = nullptr)
        {
            Vec3d delta;
            if (!b.center.TryDeltaFrom(a.center, delta)) return false;
            const double px = a.halfExtents.x + b.halfExtents.x - std::abs(delta.x);
            const double py = a.halfExtents.y + b.halfExtents.y - std::abs(delta.y);
            const double pz = a.halfExtents.z + b.halfExtents.z - std::abs(delta.z);
            if (px <= 0.0 || py <= 0.0 || pz <= 0.0) return false;
            if (normal || penetration)
            {
                int axis = px <= py && px <= pz ? 0 : (py <= pz ? 1 : 2);
                const double component = axis == 0 ? delta.x : (axis == 1 ? delta.y : delta.z);
                if (normal)
                    *normal = axis == 0 ? Vec3d(component >= 0.0 ? 1.0 : -1.0, 0.0, 0.0) :
                        (axis == 1 ? Vec3d(0.0, component >= 0.0 ? 1.0 : -1.0, 0.0) :
                            Vec3d(0.0, 0.0, component >= 0.0 ? 1.0 : -1.0));
                if (penetration) *penetration = axis == 0 ? px : (axis == 1 ? py : pz);
            }
            return true;
        }

        static Vec3d ClosestPointOnAabb(const Vec3d& localPoint, const Vec3d& halfExtents)
        {
            return Vec3d(
                std::clamp(localPoint.x, -halfExtents.x, halfExtents.x),
                std::clamp(localPoint.y, -halfExtents.y, halfExtents.y),
                std::clamp(localPoint.z, -halfExtents.z, halfExtents.z));
        }

        static double DistancePointToAabb(const Vec3d& localPoint, const Vec3d& halfExtents, Vec3d& normalOut)
        {
            const Vec3d closest = ClosestPointOnAabb(localPoint, halfExtents);
            const Vec3d diff(localPoint.x - closest.x, localPoint.y - closest.y, localPoint.z - closest.z);
            const double dist = Length3(diff);
            if (dist > 1e-9)
            {
                normalOut = Vec3d(diff.x / dist, diff.y / dist, diff.z / dist);
                return dist;
            }

            // Inside the box: choose nearest face.
            const double dx = halfExtents.x - std::abs(localPoint.x);
            const double dy = halfExtents.y - std::abs(localPoint.y);
            const double dz = halfExtents.z - std::abs(localPoint.z);
            if (dx <= dy && dx <= dz)
                normalOut = Vec3d(localPoint.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
            else if (dy <= dz)
                normalOut = Vec3d(0.0, localPoint.y >= 0.0 ? 1.0 : -1.0, 0.0);
            else
                normalOut = Vec3d(0.0, 0.0, localPoint.z >= 0.0 ? 1.0 : -1.0);
            return 0.0;
        }

        static bool OverlapsSphereSphere(const PhysicsAabb& a, double radiusA,
            const PhysicsAabb& b, double radiusB, Vec3d* normal, double* penetration)
        {
            Vec3d delta;
            if (!b.center.TryDeltaFrom(a.center, delta)) return false;
            const double dist = Length3(delta);
            const double radiusSum = radiusA + radiusB;
            if (dist > radiusSum) return false;
            const Vec3d n = dist > 1e-9
                ? Vec3d(delta.x / dist, delta.y / dist, delta.z / dist)
                : Vec3d(0.0, 1.0, 0.0);
            if (normal) *normal = n;
            if (penetration) *penetration = radiusSum - dist;
            return true;
        }

        static bool OverlapsSphereBox(const PhysicsAabb& sphere, double radius,
            const PhysicsAabb& box, const Vec3d& boxHalfExtents, bool sphereIsA,
            Vec3d* normal, double* penetration)
        {
            Vec3d delta;
            if (!sphere.center.TryDeltaFrom(box.center, delta)) return false;
            const Vec3d closest = ClosestPointOnAabb(delta, boxHalfExtents);
            const Vec3d diff(delta.x - closest.x, delta.y - closest.y, delta.z - closest.z);
            const double dist = Length3(diff);
            if (dist > radius) return false;
            Vec3d n;
            double pen = 0.0;
            if (dist > 1e-9)
            {
                n = Vec3d(diff.x / dist, diff.y / dist, diff.z / dist);
                pen = radius - dist;
            }
            else
            {
                // Sphere center inside box.
                const double dx = boxHalfExtents.x - std::abs(delta.x);
                const double dy = boxHalfExtents.y - std::abs(delta.y);
                const double dz = boxHalfExtents.z - std::abs(delta.z);
                if (dx <= dy && dx <= dz)
                    n = Vec3d(delta.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
                else if (dy <= dz)
                    n = Vec3d(0.0, delta.y >= 0.0 ? 1.0 : -1.0, 0.0);
                else
                    n = Vec3d(0.0, 0.0, delta.z >= 0.0 ? 1.0 : -1.0);
                pen = radius + (dx <= dy && dx <= dz ? dx : (dy <= dz ? dy : dz));
            }
            if (!sphereIsA)
            {
                n.x = -n.x; n.y = -n.y; n.z = -n.z;
            }
            if (normal) *normal = n;
            if (penetration) *penetration = pen;
            return true;
        }

        static bool OverlapsCapsuleSphere(const PhysicsAabb& capsule, double radius, double capsuleHalfHeight,
            const PhysicsAabb& sphere, double sphereRadius, bool capsuleIsA, Vec3d* normal, double* penetration)
        {
            Vec3d delta;
            if (!sphere.center.TryDeltaFrom(capsule.center, delta)) return false;
            // Closest point on capsule segment to sphere center in capsule local space.
            const double clampedY = std::clamp(delta.y, -capsuleHalfHeight, capsuleHalfHeight);
            const Vec3d closestOnSegment(0.0, clampedY, 0.0);
            const Vec3d diff(delta.x - closestOnSegment.x, delta.y - closestOnSegment.y, delta.z - closestOnSegment.z);
            const double dist = Length3(diff);
            const double radiusSum = radius + sphereRadius;
            if (dist > radiusSum) return false;
            Vec3d n = dist > 1e-9 ? Vec3d(diff.x / dist, diff.y / dist, diff.z / dist) : Vec3d(0.0, 1.0, 0.0);
            if (!capsuleIsA) { n.x = -n.x; n.y = -n.y; n.z = -n.z; }
            if (normal) *normal = n;
            if (penetration) *penetration = radiusSum - dist;
            return true;
        }

        static bool OverlapsCapsuleBox(const PhysicsAabb& capsule, double radius, double capsuleHalfHeight,
            const PhysicsAabb& box, const Vec3d& boxHalfExtents, bool capsuleIsA, Vec3d* normal, double* penetration)
        {
            Vec3d delta;
            if (!capsule.center.TryDeltaFrom(box.center, delta)) return false;
            // Approximate: treat the capsule as a sphere centered at closest segment point to the box.
            const double clampedY = std::clamp(delta.y, -boxHalfExtents.y, boxHalfExtents.y);
            const double segY = std::clamp(clampedY, -capsuleHalfHeight, capsuleHalfHeight);
            const Vec3d capsulePoint(0.0, segY, 0.0);
            const Vec3d local(delta.x - capsulePoint.x, delta.y - capsulePoint.y, delta.z - capsulePoint.z);
            const Vec3d closest = ClosestPointOnAabb(local, boxHalfExtents);
            const Vec3d diff(local.x - closest.x, local.y - closest.y, local.z - closest.z);
            const double dist = Length3(diff);
            if (dist > radius) return false;
            Vec3d n;
            double pen = 0.0;
            if (dist > 1e-9)
            {
                n = Vec3d(diff.x / dist, diff.y / dist, diff.z / dist);
                pen = radius - dist;
            }
            else
            {
                // Deep overlap: choose nearest AABB face from the capsule point.
                const double dx = boxHalfExtents.x - std::abs(local.x);
                const double dy = boxHalfExtents.y - std::abs(local.y);
                const double dz = boxHalfExtents.z - std::abs(local.z);
                if (dx <= dy && dx <= dz)
                    n = Vec3d(local.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
                else if (dy <= dz)
                    n = Vec3d(0.0, local.y >= 0.0 ? 1.0 : -1.0, 0.0);
                else
                    n = Vec3d(0.0, 0.0, local.z >= 0.0 ? 1.0 : -1.0);
                pen = radius + (dx <= dy && dx <= dz ? dx : (dy <= dz ? dy : dz));
            }
            if (!capsuleIsA) { n.x = -n.x; n.y = -n.y; n.z = -n.z; }
            if (normal) *normal = n;
            if (penetration) *penetration = pen;
            return true;
        }

        static bool OverlapsCapsuleCapsule(const PhysicsAabb& a, double radiusA, double halfHeightA,
            const PhysicsAabb& b, double radiusB, double halfHeightB, Vec3d* normal, double* penetration)
        {
            Vec3d delta;
            if (!b.center.TryDeltaFrom(a.center, delta)) return false;
            // Closest points on two vertical segments (same axis) in A's local space.
            const double aY = std::clamp(delta.y, -halfHeightA, halfHeightA);
            const double bY = std::clamp(aY, delta.y - halfHeightB, delta.y + halfHeightB);
            // Recompute aY against bY.
            const double aY2 = std::clamp(bY, -halfHeightA, halfHeightA);
            const Vec3d pointA(0.0, aY2, 0.0);
            const Vec3d pointB(delta.x, bY, delta.z);
            const Vec3d diff(pointB.x - pointA.x, pointB.y - pointA.y, pointB.z - pointA.z);
            const double dist = Length3(diff);
            const double radiusSum = radiusA + radiusB;
            if (dist > radiusSum) return false;
            Vec3d n = dist > 1e-9 ? Vec3d(diff.x / dist, diff.y / dist, diff.z / dist) : Vec3d(0.0, 1.0, 0.0);
            if (normal) *normal = n;
            if (penetration) *penetration = radiusSum - dist;
            return true;
        }

        static bool OverlapsShapes(const Proxy& a, const Proxy& b, const PhysicsCollider& ca, const PhysicsCollider& cb,
            Vec3d* normal, double* penetration)
        {
            // Box-box fast path preserves existing exact behavior.
            if (ca.shape == PhysicsShapeType::Box && cb.shape == PhysicsShapeType::Box)
                return OverlapsAabb(PhysicsAabb{ a.center, a.halfExtents }, PhysicsAabb{ b.center, b.halfExtents }, normal, penetration);

            if (ca.shape == PhysicsShapeType::Sphere && cb.shape == PhysicsShapeType::Sphere)
                return OverlapsSphereSphere(PhysicsAabb{ a.center, a.halfExtents }, ca.radius,
                    PhysicsAabb{ b.center, b.halfExtents }, cb.radius, normal, penetration);

            if (ca.shape == PhysicsShapeType::Sphere && cb.shape == PhysicsShapeType::Box)
                return OverlapsSphereBox(PhysicsAabb{ a.center, a.halfExtents }, ca.radius,
                    PhysicsAabb{ b.center, b.halfExtents }, b.halfExtents, true, normal, penetration);
            if (ca.shape == PhysicsShapeType::Box && cb.shape == PhysicsShapeType::Sphere)
                return OverlapsSphereBox(PhysicsAabb{ b.center, b.halfExtents }, cb.radius,
                    PhysicsAabb{ a.center, a.halfExtents }, a.halfExtents, false, normal, penetration);

            if (ca.shape == PhysicsShapeType::Capsule && cb.shape == PhysicsShapeType::Sphere)
                return OverlapsCapsuleSphere(PhysicsAabb{ a.center, a.halfExtents }, ca.radius, ca.capsuleHalfHeight,
                    PhysicsAabb{ b.center, b.halfExtents }, cb.radius, true, normal, penetration);
            if (ca.shape == PhysicsShapeType::Sphere && cb.shape == PhysicsShapeType::Capsule)
                return OverlapsCapsuleSphere(PhysicsAabb{ b.center, b.halfExtents }, cb.radius, cb.capsuleHalfHeight,
                    PhysicsAabb{ a.center, a.halfExtents }, ca.radius, false, normal, penetration);

            if (ca.shape == PhysicsShapeType::Capsule && cb.shape == PhysicsShapeType::Box)
                return OverlapsCapsuleBox(PhysicsAabb{ a.center, a.halfExtents }, ca.radius, ca.capsuleHalfHeight,
                    PhysicsAabb{ b.center, b.halfExtents }, b.halfExtents, true, normal, penetration);
            if (ca.shape == PhysicsShapeType::Box && cb.shape == PhysicsShapeType::Capsule)
                return OverlapsCapsuleBox(PhysicsAabb{ b.center, b.halfExtents }, cb.radius, cb.capsuleHalfHeight,
                    PhysicsAabb{ a.center, a.halfExtents }, a.halfExtents, false, normal, penetration);

            if (ca.shape == PhysicsShapeType::Capsule && cb.shape == PhysicsShapeType::Capsule)
                return OverlapsCapsuleCapsule(PhysicsAabb{ a.center, a.halfExtents }, ca.radius, ca.capsuleHalfHeight,
                    PhysicsAabb{ b.center, b.halfExtents }, cb.radius, cb.capsuleHalfHeight, normal, penetration);

            // Fallback: conservative AABB overlap.
            return OverlapsAabb(PhysicsAabb{ a.center, a.halfExtents }, PhysicsAabb{ b.center, b.halfExtents }, normal, penetration);
        }
        static PhysicsAabb MakeRayBounds(const WorldPosition& origin, const Vec3d& dir, double maxDistance)
        {
            WorldPosition end = origin;
            end.AddOffset(Vec3d(dir.x * maxDistance, dir.y * maxDistance, dir.z * maxDistance));
            // Build an AABB covering both points in a robust way: use the center midpoint.
            Vec3d delta;
            if (!end.TryDeltaFrom(origin, delta))
                return PhysicsAabb{ origin, Vec3d(1.0, 1.0, 1.0) };
            const Vec3d half(std::abs(delta.x) * 0.5 + 0.5, std::abs(delta.y) * 0.5 + 0.5, std::abs(delta.z) * 0.5 + 0.5);
            WorldPosition center = origin;
            center.AddOffset(Vec3d(delta.x * 0.5, delta.y * 0.5, delta.z * 0.5));
            return PhysicsAabb{ center, half };
        }

        static bool RaycastAabb(const Vec3d& localOrigin, const Vec3d& dir, const Vec3d& halfExtents,
            double maxDistance, double& distanceOut, Vec3d& normalOut)
        {
            double tMin = 0.0;
            double tMax = maxDistance;
            Vec3d normalMin;
            Vec3d normalMax;

            auto slab = [&](double origin, double direction, double minB, double maxB, int axis) -> bool
            {
                const double epsilon = 1e-12;
                if (std::abs(direction) < epsilon)
                    return origin >= minB && origin <= maxB;

                double t1 = (minB - origin) / direction;
                double t2 = (maxB - origin) / direction;
                Vec3d n1;
                Vec3d n2;
                if (axis == 0) { n1 = Vec3d(-1, 0, 0); n2 = Vec3d(1, 0, 0); }
                else if (axis == 1) { n1 = Vec3d(0, -1, 0); n2 = Vec3d(0, 1, 0); }
                else { n1 = Vec3d(0, 0, -1); n2 = Vec3d(0, 0, 1); }
                if (t1 > t2) { std::swap(t1, t2); std::swap(n1, n2); }
                if (t1 > tMin) { tMin = t1; normalMin = n1; }
                if (t2 < tMax) { tMax = t2; normalMax = n2; }
                return tMin <= tMax;
            };

            if (!slab(localOrigin.x, dir.x, -halfExtents.x, halfExtents.x, 0)) return false;
            if (!slab(localOrigin.y, dir.y, -halfExtents.y, halfExtents.y, 1)) return false;
            if (!slab(localOrigin.z, dir.z, -halfExtents.z, halfExtents.z, 2)) return false;
            if (tMax < 0.0) return false;
            if (tMin >= 0.0)
            {
                distanceOut = tMin;
                normalOut = normalMin;
                return true;
            }
            // Origin inside box.
            distanceOut = 0.0;
            normalOut = Vec3d(0.0, 1.0, 0.0);
            return true;
        }

        static bool RaycastSphere(const Vec3d& localOrigin, const Vec3d& dir, double radius,
            double maxDistance, double& distanceOut, Vec3d& normalOut)
        {
            const double b = 2.0 * Dot3(localOrigin, dir);
            const double c = Dot3(localOrigin, localOrigin) - radius * radius;
            const double discriminant = b * b - 4.0 * c;
            if (discriminant < 0.0) return false;
            const double sqrtD = std::sqrt(discriminant);
            double t = (-b - sqrtD) * 0.5;
            if (t < 0.0) t = (-b + sqrtD) * 0.5;
            if (t < 0.0 || t > maxDistance) return false;
            distanceOut = t;
            normalOut = Normalize3(Vec3d(localOrigin.x + dir.x * t, localOrigin.y + dir.y * t, localOrigin.z + dir.z * t));
            return true;
        }

        static bool RaycastCapsule(const Vec3d& localOrigin, const Vec3d& dir, double radius, double halfHeight,
            double maxDistance, double& distanceOut, Vec3d& normalOut)
        {
            // Ray vs infinite cylinder around Y axis.
            bool hit = false;
            double bestT = maxDistance;
            Vec3d bestN;

            const double a = dir.x * dir.x + dir.z * dir.z;
            const double b = 2.0 * (localOrigin.x * dir.x + localOrigin.z * dir.z);
            const double c = localOrigin.x * localOrigin.x + localOrigin.z * localOrigin.z - radius * radius;
            if (std::abs(a) > 1e-12)
            {
                const double disc = b * b - 4.0 * a * c;
                if (disc >= 0.0)
                {
                    const double sqrtD = std::sqrt(disc);
                    double t = (-b - sqrtD) / (2.0 * a);
                    if (t < 0.0) t = (-b + sqrtD) / (2.0 * a);
                    if (t >= 0.0 && t <= maxDistance)
                    {
                        const double y = localOrigin.y + dir.y * t;
                        if (std::abs(y) <= halfHeight)
                        {
                            hit = true;
                            bestT = t;
                            bestN = Normalize3(Vec3d(localOrigin.x + dir.x * t, 0.0, localOrigin.z + dir.z * t));
                        }
                    }
                }
            }

            // Top and bottom hemisphere caps.
            double tCap = 0.0;
            Vec3d nCap;
            if (RaycastSphere(Vec3d(localOrigin.x, localOrigin.y - halfHeight, localOrigin.z), dir, radius, maxDistance, tCap, nCap))
            {
                const double y = localOrigin.y + dir.y * tCap;
                if (y >= halfHeight - 1e-6 && tCap < bestT)
                {
                    hit = true; bestT = tCap; bestN = nCap;
                }
            }
            if (RaycastSphere(Vec3d(localOrigin.x, localOrigin.y + halfHeight, localOrigin.z), dir, radius, maxDistance, tCap, nCap))
            {
                const double y = localOrigin.y + dir.y * tCap;
                if (y <= -halfHeight + 1e-6 && tCap < bestT)
                {
                    hit = true; bestT = tCap; bestN = nCap;
                }
            }

            if (!hit) return false;
            distanceOut = bestT;
            normalOut = bestN;
            return true;
        }

        static bool RaycastShape(const PhysicsCollider& collider, const Vec3d& /*proxyHalfExtents*/,
            const Vec3d& localOrigin, const Vec3d& dir, double maxDistance,
            double& distanceOut, Vec3d& normalOut)
        {
            // Note: rotation is ignored for this foundation raycast (axis-aligned local space).
            // Box uses its half extents; sphere/capsule use radius/halfHeight.
            if (collider.shape == PhysicsShapeType::Box)
                return RaycastAabb(localOrigin, dir, collider.halfExtents, maxDistance, distanceOut, normalOut);
            if (collider.shape == PhysicsShapeType::Sphere)
                return RaycastSphere(localOrigin, dir, collider.radius, maxDistance, distanceOut, normalOut);
            if (collider.shape == PhysicsShapeType::Capsule)
                return RaycastCapsule(localOrigin, dir, collider.radius, collider.capsuleHalfHeight, maxDistance, distanceOut, normalOut);
            return false;
        }

        bool QueryOverlapShape(PhysicsShapeType shape, const WorldPosition& center, const Vec3d& halfExtents,
            double radius, double capsuleHalfHeight, std::vector<PhysicsOverlapHit>& hits)
        {
            hits.clear();
            PhysicsCollider queryCollider;
            queryCollider.shape = shape;
            queryCollider.position = center;
            queryCollider.halfExtents = halfExtents;
            queryCollider.radius = radius;
            queryCollider.capsuleHalfHeight = capsuleHalfHeight;
            queryCollider.active = true;
            Vec3d queryHalf;
            if (!ComputeShapeHalfExtents(queryCollider, queryHalf) || !BuildBroadphase())
                return false;

            const PhysicsAabb queryAabb{ center, queryHalf };
            std::vector<CellKey> keys;
            if (!BuildCellKeys(queryAabb, keys)) return false;

            std::unordered_set<size_t> candidates;
            for (const CellKey& key : keys)
            {
                const auto it = m_buckets.find(key);
                if (it != m_buckets.end()) candidates.insert(it->second.begin(), it->second.end());
            }

            Proxy queryProxy;
            queryProxy.colliderId = UINT32_MAX;
            queryProxy.bodyId = 0;
            queryProxy.center = center;
            queryProxy.halfExtents = queryHalf;
            queryProxy.trigger = true;

            for (size_t proxyIndex : candidates)
            {
                const Proxy& proxy = m_proxies[proxyIndex];
                const PhysicsCollider* collider = FindCollider(proxy.colliderId);
                if (!collider || !collider->active) continue;
                if (!OverlapsShapes(queryProxy, proxy, queryCollider, *collider, nullptr, nullptr))
                    continue;
                hits.push_back(PhysicsOverlapHit{ proxy.colliderId, proxy.bodyId, collider->trigger });
            }

            std::sort(hits.begin(), hits.end(), [](const PhysicsOverlapHit& a, const PhysicsOverlapHit& b)
            {
                if (a.colliderId != b.colliderId) return a.colliderId < b.colliderId;
                return a.bodyId < b.bodyId;
            });
            hits.erase(std::unique(hits.begin(), hits.end(), [](const PhysicsOverlapHit& a, const PhysicsOverlapHit& b)
            {
                return a.colliderId == b.colliderId && a.bodyId == b.bodyId;
            }), hits.end());
            return true;
        }
        bool BuildBroadphase()
        {
            if (m_broadphaseValid) return true;
            m_proxies.clear();
            m_buckets.clear();
            std::vector<CellKey> keys;
            for (const PhysicsCollider& collider : m_colliders)
            {
                if (!collider.active) continue;
                PhysicsAabb aabb;
                if (!TryGetColliderAabb(collider.id, aabb)) return false;
                Proxy proxy{ collider.id, collider.bodyId, aabb.center, aabb.halfExtents, collider.trigger };
                if (!BuildCellKeys(aabb, keys)) return false;
                const size_t proxyIndex = m_proxies.size();
                m_proxies.push_back(proxy);
                for (const CellKey& key : keys)
                    m_buckets[key].push_back(proxyIndex);
            }
            m_broadphaseValid = true;
            return true;
        }

        bool IntegrateBodies(double dt, const Vec3d& gravity)
        {
            bool valid = true;
            m_lastMovedBodies = 0;
            for (PhysicsBody& body : m_bodies)
            {
                if (!body.active) continue;
                if (!body.IsDynamic()) continue;
                if (body.InverseMass() <= 0.0) continue;
                PhysicsBody candidate = body;
                if (candidate.useGravity)
                {
                    candidate.velocity.x += gravity.x * candidate.gravityScale * dt;
                    candidate.velocity.y += gravity.y * candidate.gravityScale * dt;
                    candidate.velocity.z += gravity.z * candidate.gravityScale * dt;
                }

                // Simple linear damping.
                if (candidate.linearDamping > 0.0)
                {
                    const double damping = std::max(0.0, 1.0 - candidate.linearDamping * dt);
                    candidate.velocity.x *= damping;
                    candidate.velocity.y *= damping;
                    candidate.velocity.z *= damping;
                }

                const Vec3d movement(candidate.velocity.x * dt,
                    candidate.velocity.y * dt, candidate.velocity.z * dt);
                if (!Finite(candidate.velocity) || !candidate.position.AddOffset(movement))
                {
                    ++m_overflowRejections;
                    valid = false;
                    continue;
                }
                body = candidate;
                ++m_lastMovedBodies;
            }
            if (m_lastMovedBodies > 0) InvalidateBroadphase();
            return valid;
        }

        void ResolveContacts()
        {
            std::unordered_set<uint64_t> seenPairs;
            std::vector<std::pair<size_t, size_t>> pairs;
            for (const auto& bucket : m_buckets)
            {
                const std::vector<size_t>& indices = bucket.second;
                for (size_t a = 0; a < indices.size(); ++a)
                    for (size_t b = a + 1; b < indices.size(); ++b)
                    {
                        size_t first = indices[a], second = indices[b];
                        if (first == second) continue;
                        if (first > second) std::swap(first, second);
                        const uint64_t key = (static_cast<uint64_t>(first) << 32) |
                            static_cast<uint64_t>(second);
                        if (seenPairs.insert(key).second)
                            pairs.emplace_back(first, second);
                    }
            }
            m_lastCandidatePairs = pairs.size();
            for (const auto& pair : pairs)
            {
                Proxy& a = m_proxies[pair.first];
                Proxy& b = m_proxies[pair.second];
                if (a.bodyId && a.bodyId == b.bodyId) continue;

                const PhysicsCollider* colliderA = FindCollider(a.colliderId);
                const PhysicsCollider* colliderB = FindCollider(b.colliderId);
                if (!colliderA || !colliderB) continue;

                Vec3d normal;
                double penetration = 0.0;
                if (!OverlapsShapes(a, b, *colliderA, *colliderB, &normal, &penetration))
                    continue;

                PhysicsContact contact;
                contact.colliderA = a.colliderId;
                contact.colliderB = b.colliderId;
                contact.bodyA = a.bodyId;
                contact.bodyB = b.bodyId;
                contact.normal = normal;
                contact.penetration = penetration;
                contact.trigger = a.trigger || b.trigger || colliderA->trigger || colliderB->trigger;
                // Store a conservative representative point (collider A center in world space).
                contact.point = a.center.ToAbsoluteApproximate();
                {
                    Vec3d delta;
                    if (b.center.TryDeltaFrom(a.center, delta))
                    {
                        WorldPosition midpoint = a.center;
                        if (midpoint.AddOffset(Vec3d(delta.x * 0.5, delta.y * 0.5, delta.z * 0.5)))
                            contact.point = midpoint.ToAbsoluteApproximate();
                    }
                }
                m_contacts.push_back(contact);
                if (contact.trigger) continue;

                PhysicsBody* bodyA = a.bodyId ? FindBody(a.bodyId) : nullptr;
                PhysicsBody* bodyB = b.bodyId ? FindBody(b.bodyId) : nullptr;
                const double invA = bodyA ? bodyA->InverseMass() : 0.0;
                const double invB = bodyB ? bodyB->InverseMass() : 0.0;
                const double invSum = invA + invB;
                if (invSum <= 0.0) continue;

                Vec3d relativeVelocity(
                    (bodyB ? bodyB->velocity.x : 0.0) - (bodyA ? bodyA->velocity.x : 0.0),
                    (bodyB ? bodyB->velocity.y : 0.0) - (bodyA ? bodyA->velocity.y : 0.0),
                    (bodyB ? bodyB->velocity.z : 0.0) - (bodyA ? bodyA->velocity.z : 0.0));
                const double normalSpeed = relativeVelocity.x * normal.x +
                    relativeVelocity.y * normal.y + relativeVelocity.z * normal.z;
                if (normalSpeed < 0.0)
                {
                    const double restitution = (std::min)(bodyA ? bodyA->restitution : 0.0,
                        bodyB ? bodyB->restitution : 0.0);
                    const double impulse = -(1.0 + std::clamp(restitution, 0.0, 1.0)) *
                        normalSpeed / invSum;
                    if (bodyA)
                    {
                        bodyA->velocity.x -= normal.x * impulse * invA;
                        bodyA->velocity.y -= normal.y * impulse * invA;
                        bodyA->velocity.z -= normal.z * impulse * invA;
                    }
                    if (bodyB)
                    {
                        bodyB->velocity.x += normal.x * impulse * invB;
                        bodyB->velocity.y += normal.y * impulse * invB;
                        bodyB->velocity.z += normal.z * impulse * invB;
                    }
                }

                const double correctionMagnitude = (std::max)(penetration - 0.001, 0.0) * 0.8 / invSum;
                const Vec3d correction(normal.x * correctionMagnitude,
                    normal.y * correctionMagnitude, normal.z * correctionMagnitude);
                if (bodyA && invA > 0.0)
                    bodyA->position.AddOffset(Vec3d(-correction.x * invA,
                        -correction.y * invA, -correction.z * invA));
                if (bodyB && invB > 0.0)
                    bodyB->position.AddOffset(Vec3d(correction.x * invB,
                        correction.y * invB, correction.z * invB));
            }
            if (!m_contacts.empty()) InvalidateBroadphase();
        }

        void InvalidateBroadphase()
        {
            m_broadphaseValid = false;
        }

        std::vector<PhysicsBody> m_bodies;
        std::vector<PhysicsCollider> m_colliders;
        std::vector<Proxy> m_proxies;
        std::unordered_map<CellKey, std::vector<size_t>, CellKeyHash> m_buckets;
        std::vector<PhysicsContact> m_contacts;
        Vec3d m_gravity = Vec3d(0.0, -9.81, 0.0);
        double m_accumulator = 0.0;
        double m_droppedTimeSeconds = 0.0;
        int m_lastSubsteps = 0;
        size_t m_lastCandidatePairs = 0;
        size_t m_lastMovedBodies = 0;
        uint64_t m_overflowRejections = 0;
        bool m_broadphaseValid = false;
    };
}


