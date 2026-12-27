
#pragma once

// ============================================================================
// OblivionClusterBuilder.h
// OBLIVION - Offline mesh cluster construction
//
// Builds spatially coherent triangle clusters from indexed mesh geometry.
// Does not simplify geometry or allocate GPU resources.
//
// Requires:
//   OblivionCLOD.h
// ============================================================================

#include "OblivionCLOD.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace ob
{
    namespace clod
    {

        struct ClusterBuildSettings
        {
            // Maximum triangles in one cluster.
            uint32_t maxTrianglesPerCluster = 128;

            // Minimum number of triangles required for a cluster.
            uint32_t minTrianglesPerCluster = 16;

            // Enable spatial ordering before grouping.
            bool spatialSort = true;
        };

        struct ClusterNormalCone
        {
            Vec3 axis{};
            float cutoff = -1.0f;

            // A negative cutoff means the cone is invalid or disabled.
            bool IsValid() const
            {
                return cutoff >= -1.0f && cutoff <= 1.0f;
            }
        };

        struct BuiltCluster
        {
            MeshCluster mesh{};

            ClusterNormalCone normalCone{};

            uint32_t triangleCount = 0;
        };

        struct ClusterBuildResult
        {
            std::vector<uint32_t> reorderedIndices;
            std::vector<BuiltCluster> clusters;

            uint32_t sourceTriangleCount = 0;
            uint32_t builtTriangleCount = 0;

            bool IsValid() const
            {
                if (sourceTriangleCount != builtTriangleCount)
                    return false;

                uint64_t totalIndices = 0;

                for (const BuiltCluster& cluster : clusters)
                {
                    if (cluster.triangleCount == 0)
                        return false;

                    if (cluster.mesh.indexCount !=
                        cluster.triangleCount * 3)
                        return false;

                    if (cluster.mesh.firstIndex > reorderedIndices.size())
                        return false;

                    if (cluster.mesh.indexCount >
                        reorderedIndices.size() - cluster.mesh.firstIndex)
                        return false;

                    if (!cluster.mesh.bounds.IsValid())
                        return false;

                    totalIndices += cluster.mesh.indexCount;
                }

                return totalIndices == reorderedIndices.size();
            }

            void Clear()
            {
                reorderedIndices.clear();
                clusters.clear();

                sourceTriangleCount = 0;
                builtTriangleCount = 0;
            }
        };

        namespace detail
        {

            struct Triangle
            {
                uint32_t i0 = 0;
                uint32_t i1 = 0;
                uint32_t i2 = 0;

                Vec3 centroid{};

                Vec3 normal{};

                float area = 0.0f;

                uint32_t morton = 0;
            };

            inline Vec3 Cross(const Vec3& a, const Vec3& b)
            {
                return {
                    a.y * b.z - a.z * b.y,
                    a.z * b.x - a.x * b.z,
                    a.x * b.y - a.y * b.x
                };
            }

            inline Vec3 Normalize(const Vec3& v)
            {
                const float len = Length(v);

                if (len <= 1.0e-8f)
                    return {};

                return Mul(v, 1.0f / len);
            }

            inline bool IsFinite(const Vec3& v)
            {
                return std::isfinite(v.x) &&
                    std::isfinite(v.y) &&
                    std::isfinite(v.z);
            }

            inline uint32_t ExpandBits10(uint32_t v)
            {
                v &= 0x000003FFu;
                v = (v | (v << 16)) & 0x030000FFu;
                v = (v | (v << 8)) & 0x0300F00Fu;
                v = (v | (v << 4)) & 0x030C30C3u;
                v = (v | (v << 2)) & 0x09249249u;

                return v;
            }

            inline uint32_t EncodeMorton3D(
                uint32_t x,
                uint32_t y,
                uint32_t z)
            {
                return ExpandBits10(x) |
                    (ExpandBits10(y) << 1) |
                    (ExpandBits10(z) << 2);
            }

            inline uint32_t Quantize(
                float value,
                float minimum,
                float maximum)
            {
                const float range = maximum - minimum;

                if (range <= 1.0e-8f)
                    return 0;

                const float normalized =
                    std::clamp((value - minimum) / range, 0.0f, 1.0f);

                return static_cast<uint32_t>(
                    normalized * 1023.0f + 0.5f);
            }

            inline uint32_t TriangleMorton(
                const Vec3& center,
                const AABB& bounds)
            {
                return EncodeMorton3D(
                    Quantize(center.x, bounds.min.x, bounds.max.x),
                    Quantize(center.y, bounds.min.y, bounds.max.y),
                    Quantize(center.z, bounds.min.z, bounds.max.z));
            }

            inline bool BuildTriangle(
                const std::vector<Vec3>& positions,
                uint32_t i0,
                uint32_t i1,
                uint32_t i2,
                Triangle& output)
            {
                if (i0 >= positions.size() ||
                    i1 >= positions.size() ||
                    i2 >= positions.size())
                {
                    return false;
                }

                const Vec3& a = positions[i0];
                const Vec3& b = positions[i1];
                const Vec3& c = positions[i2];

                if (!IsFinite(a) || !IsFinite(b) || !IsFinite(c))
                    return false;

                const Vec3 ab = Sub(b, a);
                const Vec3 ac = Sub(c, a);

                const Vec3 cross = Cross(ab, ac);

                const float crossLength = Length(cross);

                output.i0 = i0;
                output.i1 = i1;
                output.i2 = i2;

                output.centroid = Mul(Add(Add(a, b), c), 1.0f / 3.0f);

                output.area = crossLength * 0.5f;

                output.normal = Normalize(cross);

                return true;
            }

            inline ClusterNormalCone BuildNormalCone(
                const std::vector<Triangle>& triangles,
                uint32_t first,
                uint32_t count)
            {
                ClusterNormalCone cone{};

                Vec3 sum{};

                for (uint32_t i = 0; i < count; ++i)
                {
                    const Triangle& triangle = triangles[first + i];

                    if (triangle.area <= 1.0e-8f)
                        continue;

                    sum = Add(
                        sum,
                        Mul(triangle.normal, triangle.area));
                }

                const float sumLength = Length(sum);

                if (sumLength <= 1.0e-8f)
                    return cone;

                cone.axis = Mul(sum, 1.0f / sumLength);

                float minimumDot = 1.0f;

                for (uint32_t i = 0; i < count; ++i)
                {
                    const Triangle& triangle = triangles[first + i];

                    if (triangle.area <= 1.0e-8f)
                        continue;

                    minimumDot = std::min(
                        minimumDot,
                        Dot(cone.axis, triangle.normal));
                }

                cone.cutoff = std::clamp(minimumDot, -1.0f, 1.0f);

                return cone;
            }

            inline AABB BuildBounds(
                const std::vector<Triangle>& triangles,
                uint32_t first,
                uint32_t count,
                const std::vector<Vec3>& positions)
            {
                AABB bounds;

                for (uint32_t i = 0; i < count; ++i)
                {
                    const Triangle& t = triangles[first + i];

                    bounds.Expand(positions[t.i0]);
                    bounds.Expand(positions[t.i1]);
                    bounds.Expand(positions[t.i2]);
                }

                return bounds;
            }

        } // namespace detail

        // ============================================================================
        // Cluster builder
        // ============================================================================

        class ClusterBuilder
        {
        public:

            bool Build(
                const std::vector<Vec3>& positions,
                const std::vector<uint32_t>& indices,
                const ClusterBuildSettings& settings,
                ClusterBuildResult& output) const
            {
                output.Clear();

                if (positions.empty() || indices.empty())
                    return false;

                if (indices.size() % 3 != 0)
                    return false;

                if (settings.maxTrianglesPerCluster == 0)
                    return false;

                if (settings.minTrianglesPerCluster == 0 ||
                    settings.minTrianglesPerCluster >
                    settings.maxTrianglesPerCluster)
                {
                    return false;
                }

                const size_t triangleCount = indices.size() / 3;

                if (triangleCount >
                    static_cast<size_t>(
                        std::numeric_limits<uint32_t>::max() / 3))
                {
                    return false;
                }

                std::vector<detail::Triangle> triangles;
                triangles.reserve(triangleCount);

                AABB globalBounds;

                // Validate and build triangles.
                for (size_t i = 0; i < indices.size(); i += 3)
                {
                    detail::Triangle triangle;

                    if (!detail::BuildTriangle(
                        positions,
                        indices[i],
                        indices[i + 1],
                        indices[i + 2],
                        triangle))
                    {
                        output.Clear();
                        return false;
                    }

                    triangles.push_back(triangle);

                    globalBounds.Expand(
                        positions[triangle.i0]);

                    globalBounds.Expand(
                        positions[triangle.i1]);

                    globalBounds.Expand(
                        positions[triangle.i2]);
                }

                if (!globalBounds.IsValid())
                    return false;

                // Assign spatial Morton keys.
                if (settings.spatialSort)
                {
                    for (detail::Triangle& triangle : triangles)
                    {
                        triangle.morton =
                            detail::TriangleMorton(
                                triangle.centroid,
                                globalBounds);
                    }

                    std::stable_sort(
                        triangles.begin(),
                        triangles.end(),
                        [](const detail::Triangle& a,
                            const detail::Triangle& b)
                        {
                            return a.morton < b.morton;
                        });
                }

                const uint32_t totalTriangles =
                    static_cast<uint32_t>(triangles.size());

                output.sourceTriangleCount = totalTriangles;

                output.reorderedIndices.reserve(indices.size());

                const uint32_t maxTriangles =
                    settings.maxTrianglesPerCluster;

                const uint32_t minTriangles =
                    settings.minTrianglesPerCluster;

                uint32_t firstTriangle = 0;

                while (firstTriangle < totalTriangles)
                {
                    const uint32_t remaining =
                        totalTriangles - firstTriangle;

                    uint32_t count =
                        std::min(maxTriangles, remaining);

                    // Avoid creating a tiny final cluster.
                    if (remaining > maxTriangles &&
                        remaining - maxTriangles < minTriangles)
                    {
                        count = remaining / 2;

                        count = std::max(
                            minTriangles,
                            count);

                        count = std::min(
                            count,
                            maxTriangles);
                    }

                    if (count == 0 || count > remaining)
                    {
                        output.Clear();
                        return false;
                    }

                    BuiltCluster built{};

                    built.triangleCount = count;

                    built.mesh.firstIndex =
                        static_cast<uint32_t>(
                            output.reorderedIndices.size());

                    built.mesh.indexCount = count * 3;

                    built.mesh.baseVertex = 0;

                    built.mesh.bounds =
                        detail::BuildBounds(
                            triangles,
                            firstTriangle,
                            count,
                            positions);

                    // For leaf clusters, the geometric error represents the maximum deviation
                    // if we were to skip this level (e.g., render parent instead).
                    // Since this builder does not simplify, we use a fraction of the
                    // bounding sphere radius as a conservative error estimate.
                    built.mesh.geometricError = built.mesh.bounds.Radius() * 0.3f;

                    built.normalCone =
                        detail::BuildNormalCone(
                            triangles,
                            firstTriangle,
                            count);

                    built.mesh.parent =
                        MeshCluster::InvalidIndex();

                    built.mesh.firstChild = 0;
                    built.mesh.childCount = 0;

                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const detail::Triangle& triangle =
                            triangles[firstTriangle + i];

                        output.reorderedIndices.push_back(triangle.i0);
                        output.reorderedIndices.push_back(triangle.i1);
                        output.reorderedIndices.push_back(triangle.i2);
                    }

                    output.clusters.push_back(built);

                    firstTriangle += count;
                }

                output.builtTriangleCount =
                    totalTriangles;

                return output.IsValid();
            }
        };

    } // namespace clod
} // namespace ob
