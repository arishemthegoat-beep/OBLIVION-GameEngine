#pragma once


// ============================================================================
// OblivionMeshSimplifier.h
// OBLIVION - Offline mesh simplification
//
// Generates reduced mesh representations using spatial vertex clustering or
// topology-aware Quadric Error Metrics edge collapses.
//
// IMPORTANT:
// - This is a geometry-only simplifier.
// - Process separate material sections independently.
// - Vertex attributes such as normals, UVs and tangents must be rebuilt or
//   transferred by a later attribute-aware pipeline.
// - Geometric error reports maximum source-vertex displacement.
// - It is not a full Hausdorff surface-error bound.
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "OblivionCLOD.h"

namespace ob
{
    namespace clod
    {

        struct SimplifierSettings
        {
            // World-space clustering cell size.
            float cellSize = 0.5f;

            // Reject triangles whose resulting area is effectively zero.
            float minimumDoubleArea = 1.0e-8f;

            // Prevent accidental extreme reductions.
            uint32_t minimumOutputTriangles = 1;

            // Target ratio used by the optional quadric-error simplifier.
            float targetTriangleRatio = 0.5f;

            // Keep open mesh boundaries on their existing boundary edges.
            bool preserveBoundaries = true;
        };

        struct SimplifiedMesh
        {
            std::vector<Vec3> positions;
            std::vector<uint32_t> indices;

            uint32_t sourceVertexCount = 0;
            uint32_t sourceTriangleCount = 0;

            uint32_t outputVertexCount = 0;
            uint32_t outputTriangleCount = 0;

            // Maximum distance from a source vertex to its cluster representative.
            float maximumVertexDisplacement = 0.0f;

            bool IsValid() const
            {
                if (positions.empty() || indices.empty())
                    return false;

                if (indices.size() % 3 != 0)
                    return false;

                if (outputVertexCount != positions.size())
                    return false;

                if (outputTriangleCount != indices.size() / 3)
                    return false;

                for (uint32_t index : indices)
                {
                    if (index >= positions.size())
                        return false;
                }

                return true;
            }

            void Clear()
            {
                positions.clear();
                indices.clear();

                sourceVertexCount = 0;
                sourceTriangleCount = 0;

                outputVertexCount = 0;
                outputTriangleCount = 0;

                maximumVertexDisplacement = 0.0f;
            }
        };

        namespace simplifier_detail
        {

            using Quadric = std::array<double, 10>;

            struct TriangleKey
            {
                uint32_t a = 0;
                uint32_t b = 0;
                uint32_t c = 0;

                bool operator==(const TriangleKey& other) const
                {
                    return a == other.a && b == other.b && c == other.c;
                }
            };

            struct TriangleKeyHash
            {
                size_t operator()(const TriangleKey& key) const
                {
                    uint64_t value = (static_cast<uint64_t>(key.a) << 32) | key.b;
                    value ^= static_cast<uint64_t>(key.c) * 0x9e3779b97f4a7c15ULL;
                    value ^= value >> 30;
                    value *= 0xbf58476d1ce4e5b9ULL;
                    value ^= value >> 27;
                    value *= 0x94d049bb133111ebULL;
                    value ^= value >> 31;
                    return static_cast<size_t>(value);
                }
            };

            inline TriangleKey MakeTriangleKey(uint32_t a, uint32_t b, uint32_t c)
            {
                if (a > b) std::swap(a, b);
                if (b > c) std::swap(b, c);
                if (a > b) std::swap(a, b);
                return { a, b, c };
            }

            inline void AddPlane(Quadric& q, double a, double b, double c, double d)
            {
                const double p[4] = { a, b, c, d };
                size_t out = 0;
                for (size_t row = 0; row < 4; ++row)
                    for (size_t col = row; col < 4; ++col)
                        q[out++] += p[row] * p[col];
            }

            inline Quadric AddQuadrics(const Quadric& a, const Quadric& b)
            {
                Quadric result{};
                for (size_t i = 0; i < result.size(); ++i)
                    result[i] = a[i] + b[i];
                return result;
            }

            inline double Evaluate(const Quadric& q, const Vec3& p)
            {
                const double x = p.x;
                const double y = p.y;
                const double z = p.z;
                return q[0] * x * x + 2.0 * q[1] * x * y +
                    2.0 * q[2] * x * z + 2.0 * q[3] * x +
                    q[4] * y * y + 2.0 * q[5] * y * z +
                    2.0 * q[6] * y + q[7] * z * z +
                    2.0 * q[8] * z + q[9];
            }

            inline bool SolveOptimalPosition(const Quadric& q, Vec3& position)
            {
                double matrix[3][4] = {
                    { q[0], q[1], q[2], -q[3] },
                    { q[1], q[4], q[5], -q[6] },
                    { q[2], q[5], q[7], -q[8] }
                };

                for (size_t column = 0; column < 3; ++column)
                {
                    size_t pivot = column;
                    for (size_t row = column + 1; row < 3; ++row)
                        if (std::fabs(matrix[row][column]) > std::fabs(matrix[pivot][column]))
                            pivot = row;

                    if (!std::isfinite(matrix[pivot][column]) ||
                        std::fabs(matrix[pivot][column]) < 1.0e-12)
                        return false;

                    if (pivot != column)
                        for (size_t k = column; k < 4; ++k)
                            std::swap(matrix[pivot][k], matrix[column][k]);

                    const double divisor = matrix[column][column];
                    for (size_t k = column; k < 4; ++k)
                        matrix[column][k] /= divisor;

                    for (size_t row = 0; row < 3; ++row)
                    {
                        if (row == column)
                            continue;
                        const double factor = matrix[row][column];
                        for (size_t k = column; k < 4; ++k)
                            matrix[row][k] -= factor * matrix[column][k];
                    }
                }

                position = {
                    static_cast<float>(matrix[0][3]),
                    static_cast<float>(matrix[1][3]),
                    static_cast<float>(matrix[2][3])
                };
                return std::isfinite(position.x) &&
                    std::isfinite(position.y) &&
                    std::isfinite(position.z);
            }

            inline Vec3 ClosestPointOnSegment(const Vec3& p, const Vec3& a, const Vec3& b)
            {
                const Vec3 edge = Sub(b, a);
                const float lengthSquared = Dot(edge, edge);
                if (!std::isfinite(lengthSquared) || lengthSquared <= 1.0e-20f)
                    return a;
                const float t = std::clamp(Dot(Sub(p, a), edge) / lengthSquared, 0.0f, 1.0f);
                return Add(a, Mul(edge, t));
            }

            inline uint64_t MakeEdgeKey(uint32_t a, uint32_t b)
            {
                if (a > b)
                    std::swap(a, b);
                return (static_cast<uint64_t>(a) << 32) | b;
            }

            struct QuadricVertex
            {
                Vec3 position;
                Quadric quadric{};
                std::vector<uint32_t> sourceVertices;
                bool active = true;
                bool boundary = false;
            };

            struct QuadricEdge
            {
                uint32_t a = 0;
                uint32_t b = 0;
                uint32_t incidence = 0;
                uint32_t opposite[2] = {};
            };

            struct GridKey
            {
                int64_t x = 0;
                int64_t y = 0;
                int64_t z = 0;

                bool operator==(const GridKey& other) const
                {
                    return x == other.x &&
                        y == other.y &&
                        z == other.z;
                }
            };

            inline uint64_t Mix64(uint64_t x)
            {
                x ^= x >> 30;
                x *= 0xbf58476d1ce4e5b9ULL;
                x ^= x >> 27;
                x *= 0x94d049bb133111ebULL;
                x ^= x >> 31;

                return x;
            }

            struct GridKeyHash
            {
                size_t operator()(const GridKey& key) const
                {
                    const uint64_t hx =
                        Mix64(static_cast<uint64_t>(key.x));

                    const uint64_t hy =
                        Mix64(static_cast<uint64_t>(key.y));

                    const uint64_t hz =
                        Mix64(static_cast<uint64_t>(key.z));

                    return static_cast<size_t>(
                        hx ^ (hy << 1) ^ (hz << 7));
                }
            };

            struct Accumulator
            {
                double x = 0.0;
                double y = 0.0;
                double z = 0.0;

                uint32_t count = 0;

                void Add(const Vec3& p)
                {
                    x += p.x;
                    y += p.y;
                    z += p.z;
                    ++count;
                }

                Vec3 Average() const
                {
                    if (count == 0)
                        return {};

                    const double inv = 1.0 / count;

                    return {
                        static_cast<float>(x * inv),
                        static_cast<float>(y * inv),
                        static_cast<float>(z * inv)
                    };
                }
            };

            inline bool IsFinite(const Vec3& p)
            {
                return std::isfinite(p.x) &&
                    std::isfinite(p.y) &&
                    std::isfinite(p.z);
            }

            inline bool MakeGridKey(
                const Vec3& p,
                const Vec3& origin,
                float cellSize,
                GridKey& key)
            {
                const double x =
                    std::floor(
                        (static_cast<double>(p.x) - origin.x) /
                        cellSize);

                const double y =
                    std::floor(
                        (static_cast<double>(p.y) - origin.y) /
                        cellSize);

                const double z =
                    std::floor(
                        (static_cast<double>(p.z) - origin.z) /
                        cellSize);

                const double minimum =
                    static_cast<double>(
                        std::numeric_limits<int64_t>::min());

                const double maximum =
                    static_cast<double>(
                        std::numeric_limits<int64_t>::max());

                if (!std::isfinite(x) ||
                    !std::isfinite(y) ||
                    !std::isfinite(z) ||
                    x < minimum || x >= maximum ||
                    y < minimum || y >= maximum ||
                    z < minimum || z >= maximum)
                {
                    return false;
                }

                key.x = static_cast<int64_t>(x);
                key.y = static_cast<int64_t>(y);
                key.z = static_cast<int64_t>(z);

                return true;
            }

            inline Vec3 Cross(const Vec3& a, const Vec3& b)
            {
                return {
                    a.y * b.z - a.z * b.y,
                    a.z * b.x - a.x * b.z,
                    a.x * b.y - a.y * b.x
                };
            }

            inline float DistanceSquared(
                const Vec3& a,
                const Vec3& b)
            {
                const Vec3 d = Sub(a, b);
                return Dot(d, d);
            }

            inline bool IsNonDegenerate(
                const Vec3& a,
                const Vec3& b,
                const Vec3& c,
                float minimumDoubleArea)
            {
                const Vec3 ab = Sub(b, a);
                const Vec3 ac = Sub(c, a);

                const Vec3 cross = Cross(ab, ac);

                const float doubleAreaSquared =
                    Dot(cross, cross);

                return std::isfinite(doubleAreaSquared) &&
                    doubleAreaSquared >
                    minimumDoubleArea * minimumDoubleArea;
            }

        } // namespace simplifier_detail

        class MeshSimplifier
        {
        public:

            bool Simplify(
                const std::vector<Vec3>& sourcePositions,
                const std::vector<uint32_t>& sourceIndices,
                const SimplifierSettings& settings,
                SimplifiedMesh& output) const
            {
                output.Clear();

                if (sourcePositions.empty() ||
                    sourceIndices.empty())
                {
                    return false;
                }

                if (sourceIndices.size() % 3 != 0)
                    return false;

                if (!std::isfinite(settings.cellSize) ||
                    settings.cellSize <= 0.0f)
                {
                    return false;
                }

                if (!std::isfinite(settings.minimumDoubleArea) ||
                    settings.minimumDoubleArea < 0.0f)
                {
                    return false;
                }

                if (settings.minimumOutputTriangles == 0)
                    return false;

                if (sourcePositions.size() >
                    static_cast<size_t>(
                        std::numeric_limits<uint32_t>::max()))
                {
                    return false;
                }

                if (sourceIndices.size() >
                    static_cast<size_t>(
                        std::numeric_limits<uint32_t>::max()))
                {
                    return false;
                }

                for (uint32_t index : sourceIndices)
                {
                    if (index >= sourcePositions.size())
                        return false;

                    if (!simplifier_detail::IsFinite(
                        sourcePositions[index]))
                    {
                        return false;
                    }
                }

                output.sourceVertexCount =
                    static_cast<uint32_t>(
                        sourcePositions.size());

                output.sourceTriangleCount =
                    static_cast<uint32_t>(
                        sourceIndices.size() / 3);

                // Find bounds using referenced vertices.
                AABB bounds;

                for (uint32_t index : sourceIndices)
                    bounds.Expand(sourcePositions[index]);

                if (!bounds.IsValid())
                    return false;

                const Vec3 origin = bounds.min;

                using GridMap =
                    std::unordered_map<
                    simplifier_detail::GridKey,
                    uint32_t,
                    simplifier_detail::GridKeyHash>;

                GridMap grid;

                std::vector<simplifier_detail::Accumulator>
                    accumulators;

                std::vector<uint32_t> remap(
                    sourcePositions.size(),
                    MeshCluster::InvalidIndex());

                grid.reserve(sourcePositions.size());
                accumulators.reserve(sourcePositions.size());

                // ---------------------------------------------------------------
                // Stage 1: Assign source vertices to spatial grid cells.
                // ---------------------------------------------------------------

                for (uint32_t sourceIndex : sourceIndices)
                {
                    if (remap[sourceIndex] !=
                        MeshCluster::InvalidIndex())
                    {
                        continue;
                    }

                    const Vec3& position =
                        sourcePositions[sourceIndex];

                    simplifier_detail::GridKey key;

                    if (!simplifier_detail::MakeGridKey(
                        position,
                        origin,
                        settings.cellSize,
                        key))
                    {
                        output.Clear();
                        return false;
                    }

                    auto found = grid.find(key);

                    uint32_t outputIndex = 0;

                    if (found == grid.end())
                    {
                        if (accumulators.size() >=
                            static_cast<size_t>(
                                std::numeric_limits<uint32_t>::max()))
                        {
                            output.Clear();
                            return false;
                        }

                        outputIndex =
                            static_cast<uint32_t>(
                                accumulators.size());

                        grid.emplace(key, outputIndex);

                        accumulators.emplace_back();
                    }
                    else
                    {
                        outputIndex = found->second;
                    }

                    remap[sourceIndex] = outputIndex;

                    accumulators[outputIndex].Add(position);
                }

                if (accumulators.empty())
                {
                    output.Clear();
                    return false;
                }

                // ---------------------------------------------------------------
                // Stage 2: Calculate representative vertex positions.
                // ---------------------------------------------------------------

                output.positions.reserve(accumulators.size());

                for (const auto& accumulator : accumulators)
                {
                    if (accumulator.count == 0)
                    {
                        output.Clear();
                        return false;
                    }

                    const Vec3 representative =
                        accumulator.Average();

                    if (!simplifier_detail::IsFinite(representative))
                    {
                        output.Clear();
                        return false;
                    }

                    output.positions.push_back(representative);
                }

                // ---------------------------------------------------------------
                // Stage 3: Measure maximum source-vertex displacement.
                // ---------------------------------------------------------------

                float maximumDisplacementSquared = 0.0f;

                for (uint32_t sourceIndex : sourceIndices)
                {
                    const uint32_t outputIndex =
                        remap[sourceIndex];

                    if (outputIndex >= output.positions.size())
                    {
                        output.Clear();
                        return false;
                    }

                    const float distanceSquared =
                        simplifier_detail::DistanceSquared(
                            sourcePositions[sourceIndex],
                            output.positions[outputIndex]);

                    if (!std::isfinite(distanceSquared))
                    {
                        output.Clear();
                        return false;
                    }

                    maximumDisplacementSquared =
                        std::max(
                            maximumDisplacementSquared,
                            distanceSquared);
                }

                output.maximumVertexDisplacement =
                    std::sqrt(maximumDisplacementSquared);

                // ---------------------------------------------------------------
                // Stage 4: Remap triangles and discard degenerates.
                // ---------------------------------------------------------------

                output.indices.reserve(sourceIndices.size());

                for (size_t i = 0;
                    i < sourceIndices.size();
                    i += 3)
                {
                    const uint32_t a =
                        remap[sourceIndices[i]];

                    const uint32_t b =
                        remap[sourceIndices[i + 1]];

                    const uint32_t c =
                        remap[sourceIndices[i + 2]];

                    if (a == b || b == c || c == a)
                        continue;

                    if (a >= output.positions.size() ||
                        b >= output.positions.size() ||
                        c >= output.positions.size())
                    {
                        output.Clear();
                        return false;
                    }

                    const Vec3& pa = output.positions[a];
                    const Vec3& pb = output.positions[b];
                    const Vec3& pc = output.positions[c];

                    if (!simplifier_detail::IsNonDegenerate(
                        pa,
                        pb,
                        pc,
                        settings.minimumDoubleArea))
                    {
                        continue;
                    }

                    // Original triangle winding is preserved.
                    output.indices.push_back(a);
                    output.indices.push_back(b);
                    output.indices.push_back(c);
                }

                output.outputVertexCount =
                    static_cast<uint32_t>(
                        output.positions.size());

                output.outputTriangleCount =
                    static_cast<uint32_t>(
                        output.indices.size() / 3);

                if (output.outputTriangleCount <
                    settings.minimumOutputTriangles)
                {
                    output.Clear();
                    return false;
                }

                if (output.outputTriangleCount >
                    output.sourceTriangleCount)
                {
                    output.Clear();
                    return false;
                }

                return output.IsValid();
            }

            // Quadric Error Metrics edge-collapse simplification. This is a
            // geometry-only path: callers must simplify separate material
            // sections independently and rebuild/interpolate vertex attributes.
            bool SimplifyQuadric(
                const std::vector<Vec3>& sourcePositions,
                const std::vector<uint32_t>& sourceIndices,
                const SimplifierSettings& settings,
                SimplifiedMesh& output) const
            {
                using namespace simplifier_detail;
                using Triangle = std::array<uint32_t, 3>;

                output.Clear();
                if (sourcePositions.empty() || sourceIndices.empty() ||
                    sourceIndices.size() % 3 != 0 ||
                    sourcePositions.size() > static_cast<size_t>((std::numeric_limits<uint32_t>::max)()) ||
                    sourceIndices.size() > static_cast<size_t>((std::numeric_limits<uint32_t>::max)()) ||
                    settings.minimumOutputTriangles == 0 ||
                    !std::isfinite(settings.minimumDoubleArea) || settings.minimumDoubleArea < 0.0f ||
                    !std::isfinite(settings.targetTriangleRatio) ||
                    settings.targetTriangleRatio <= 0.0f || settings.targetTriangleRatio >= 1.0f)
                {
                    return false;
                }

                output.sourceVertexCount = static_cast<uint32_t>(sourcePositions.size());
                output.sourceTriangleCount = static_cast<uint32_t>(sourceIndices.size() / 3);

                std::vector<QuadricVertex> vertices;
                std::vector<uint32_t> inputToLocal(sourcePositions.size(), MeshCluster::InvalidIndex());
                vertices.reserve(std::min(sourcePositions.size(), sourceIndices.size()));

                for (uint32_t sourceIndex : sourceIndices)
                {
                    if (sourceIndex >= sourcePositions.size() || !IsFinite(sourcePositions[sourceIndex]))
                    {
                        output.Clear();
                        return false;
                    }

                    if (inputToLocal[sourceIndex] != MeshCluster::InvalidIndex())
                        continue;

                    if (vertices.size() >= static_cast<size_t>((std::numeric_limits<uint32_t>::max)()))
                    {
                        output.Clear();
                        return false;
                    }

                    QuadricVertex vertex;
                    vertex.position = sourcePositions[sourceIndex];
                    vertex.sourceVertices.push_back(sourceIndex);
                    inputToLocal[sourceIndex] = static_cast<uint32_t>(vertices.size());
                    vertices.push_back(std::move(vertex));
                }

                std::vector<Triangle> triangles;
                std::unordered_set<TriangleKey, TriangleKeyHash> uniqueTriangles;
                triangles.reserve(sourceIndices.size() / 3);
                uniqueTriangles.reserve(sourceIndices.size() / 3);
                for (size_t i = 0; i < sourceIndices.size(); i += 3)
                {
                    const Triangle triangle = {
                        inputToLocal[sourceIndices[i]],
                        inputToLocal[sourceIndices[i + 1]],
                        inputToLocal[sourceIndices[i + 2]]
                    };
                    if (triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[2] == triangle[0])
                        continue;

                    const Vec3& a = vertices[triangle[0]].position;
                    const Vec3& b = vertices[triangle[1]].position;
                    const Vec3& c = vertices[triangle[2]].position;
                    if (!IsNonDegenerate(a, b, c, settings.minimumDoubleArea))
                        continue;

                    const TriangleKey key = MakeTriangleKey(triangle[0], triangle[1], triangle[2]);
                    if (uniqueTriangles.insert(key).second)
                        triangles.push_back(triangle);
                }

                if (triangles.empty() || settings.minimumOutputTriangles > triangles.size())
                {
                    output.Clear();
                    return false;
                }

                const uint32_t targetTriangleCount = std::max(
                    settings.minimumOutputTriangles,
                    static_cast<uint32_t>(std::ceil(
                        static_cast<double>(triangles.size()) * settings.targetTriangleRatio)));
                if (targetTriangleCount >= triangles.size())
                {
                    output.Clear();
                    return false;
                }

                // Build one normalized face-plane quadric per referenced vertex.
                for (const Triangle& triangle : triangles)
                {
                    const Vec3& pa = vertices[triangle[0]].position;
                    const Vec3& pb = vertices[triangle[1]].position;
                    const Vec3& pc = vertices[triangle[2]].position;
                    const Vec3 normal = Cross(Sub(pb, pa), Sub(pc, pa));
                    const double lengthSquared = static_cast<double>(normal.x) * normal.x +
                        static_cast<double>(normal.y) * normal.y +
                        static_cast<double>(normal.z) * normal.z;
                    if (!std::isfinite(lengthSquared) || lengthSquared <= 0.0)
                    {
                        output.Clear();
                        return false;
                    }

                    const double inverseLength = 1.0 / std::sqrt(lengthSquared);
                    const double nx = normal.x * inverseLength;
                    const double ny = normal.y * inverseLength;
                    const double nz = normal.z * inverseLength;
                    const double d = -(nx * pa.x + ny * pa.y + nz * pa.z);
                    for (uint32_t vertexIndex : triangle)
                        AddPlane(vertices[vertexIndex].quadric, nx, ny, nz, d);
                }

                bool collapsedAnyEdge = false;
                while (triangles.size() > targetTriangleCount)
                {
                    std::unordered_map<uint64_t, QuadricEdge> edges;
                    std::vector<std::vector<uint32_t>> neighbors(vertices.size());
                    std::vector<std::vector<size_t>> incidentFaces(vertices.size());
                    edges.reserve(triangles.size() * 3);

                    auto addEdge = [&](uint32_t a, uint32_t b, uint32_t opposite)
                    {
                        const uint64_t key = MakeEdgeKey(a, b);
                        auto found = edges.find(key);
                        if (found == edges.end())
                        {
                            QuadricEdge edge;
                            edge.a = std::min(a, b);
                            edge.b = std::max(a, b);
                            edge.incidence = 1;
                            edge.opposite[0] = opposite;
                            edges.emplace(key, edge);
                        }
                        else
                        {
                            if (found->second.incidence < 2)
                                found->second.opposite[found->second.incidence] = opposite;
                            ++found->second.incidence;
                        }
                        neighbors[a].push_back(b);
                        neighbors[b].push_back(a);
                    };

                    for (size_t faceIndex = 0; faceIndex < triangles.size(); ++faceIndex)
                    {
                        const Triangle& triangle = triangles[faceIndex];
                        for (uint32_t vertexIndex : triangle)
                            incidentFaces[vertexIndex].push_back(faceIndex);
                        addEdge(triangle[0], triangle[1], triangle[2]);
                        addEdge(triangle[1], triangle[2], triangle[0]);
                        addEdge(triangle[2], triangle[0], triangle[1]);
                    }

                    for (QuadricVertex& vertex : vertices)
                        vertex.boundary = false;
                    for (auto& pair : edges)
                    {
                        const QuadricEdge& edge = pair.second;
                        if (edge.incidence == 1)
                        {
                            vertices[edge.a].boundary = true;
                            vertices[edge.b].boundary = true;
                        }
                    }
                    for (std::vector<uint32_t>& adjacent : neighbors)
                    {
                        std::sort(adjacent.begin(), adjacent.end());
                        adjacent.erase(std::unique(adjacent.begin(), adjacent.end()), adjacent.end());
                    }

                    double bestCost = (std::numeric_limits<double>::infinity)();
                    uint64_t bestKey = (std::numeric_limits<uint64_t>::max)();
                    uint32_t bestKeep = MeshCluster::InvalidIndex();
                    uint32_t bestRemove = MeshCluster::InvalidIndex();
                    Vec3 bestPosition{};

                    for (const auto& pair : edges)
                    {
                        const uint64_t edgeKey = pair.first;
                        const QuadricEdge& edge = pair.second;
                        if (edge.incidence == 0 || edge.incidence > 2 ||
                            !vertices[edge.a].active || !vertices[edge.b].active)
                            continue;

                        if (settings.preserveBoundaries)
                        {
                            const bool aBoundary = vertices[edge.a].boundary;
                            const bool bBoundary = vertices[edge.b].boundary;
                            if (aBoundary != bBoundary || (aBoundary && edge.incidence != 1))
                                continue;
                        }

                        // Link condition: the common one-ring must match the
                        // opposite vertices of the triangles incident to this edge.
                        bool linkValid = true;
                        uint32_t commonCount = 0;
                        for (uint32_t adjacent : neighbors[edge.a])
                        {
                            if (!std::binary_search(neighbors[edge.b].begin(), neighbors[edge.b].end(), adjacent))
                                continue;
                            ++commonCount;
                            bool isExpected = false;
                            for (uint32_t i = 0; i < edge.incidence; ++i)
                                isExpected = isExpected || edge.opposite[i] == adjacent;
                            if (!isExpected)
                            {
                                linkValid = false;
                                break;
                            }
                        }
                        if (!linkValid || commonCount != edge.incidence)
                            continue;

                        const Quadric combined = AddQuadrics(
                            vertices[edge.a].quadric,
                            vertices[edge.b].quadric);
                        const Vec3& pa = vertices[edge.a].position;
                        const Vec3& pb = vertices[edge.b].position;
                        const bool boundaryEdge = edge.incidence == 1;
                        std::array<Vec3, 4> candidates = {
                            pa,
                            pb,
                            Mul(Add(pa, pb), 0.5f),
                            Mul(Add(pa, pb), 0.5f)
                        };
                        size_t candidateCount = 3;
                        Vec3 optimum;
                        if (SolveOptimalPosition(combined, optimum))
                        {
                            candidates[candidateCount++] = boundaryEdge
                                ? ClosestPointOnSegment(optimum, pa, pb)
                                : optimum;
                        }

                        uint32_t keep = edge.a;
                        uint32_t remove = edge.b;
                        if (vertices[keep].sourceVertices.size() < vertices[remove].sourceVertices.size())
                            std::swap(keep, remove);

                        std::vector<size_t> affectedFaces = incidentFaces[edge.a];
                        affectedFaces.insert(affectedFaces.end(),
                            incidentFaces[edge.b].begin(), incidentFaces[edge.b].end());
                        std::sort(affectedFaces.begin(), affectedFaces.end());
                        affectedFaces.erase(std::unique(affectedFaces.begin(), affectedFaces.end()), affectedFaces.end());

                        for (size_t candidateIndex = 0; candidateIndex < candidateCount; ++candidateIndex)
                        {
                            const Vec3& candidate = candidates[candidateIndex];
                            if (!IsFinite(candidate))
                                continue;

                            bool geometryValid = true;
                            for (size_t faceIndex : affectedFaces)
                            {
                                const Triangle& face = triangles[faceIndex];
                                const bool hasA = face[0] == keep || face[1] == keep || face[2] == keep;
                                const bool hasB = face[0] == remove || face[1] == remove || face[2] == remove;
                                if (hasA && hasB)
                                    continue;

                                Triangle collapsedFace = face;
                                for (uint32_t& index : collapsedFace)
                                    if (index == remove)
                                        index = keep;
                                if (collapsedFace[0] == collapsedFace[1] ||
                                    collapsedFace[1] == collapsedFace[2] ||
                                    collapsedFace[2] == collapsedFace[0])
                                    continue;

                                auto positionAfterCollapse = [&](uint32_t index) -> Vec3
                                {
                                    return index == keep || index == remove
                                        ? candidate
                                        : vertices[index].position;
                                };
                                const Vec3 oldNormal = Cross(
                                    Sub(vertices[face[1]].position, vertices[face[0]].position),
                                    Sub(vertices[face[2]].position, vertices[face[0]].position));
                                const Vec3 newNormal = Cross(
                                    Sub(positionAfterCollapse(collapsedFace[1]), positionAfterCollapse(collapsedFace[0])),
                                    Sub(positionAfterCollapse(collapsedFace[2]), positionAfterCollapse(collapsedFace[0])));
                                const float normalAgreement = Dot(oldNormal, newNormal);
                                if (!IsFinite(newNormal) || !std::isfinite(normalAgreement) ||
                                    normalAgreement <= 0.0f ||
                                    !IsNonDegenerate(
                                        positionAfterCollapse(collapsedFace[0]),
                                        positionAfterCollapse(collapsedFace[1]),
                                        positionAfterCollapse(collapsedFace[2]),
                                        settings.minimumDoubleArea))
                                {
                                    geometryValid = false;
                                    break;
                                }
                            }
                            if (!geometryValid)
                                continue;

                            double cost = Evaluate(combined, candidate);
                            if (!std::isfinite(cost))
                                continue;
                            cost = std::max(0.0, cost);
                            if (cost < bestCost || (cost == bestCost && edgeKey < bestKey))
                            {
                                bestCost = cost;
                                bestKey = edgeKey;
                                bestKeep = keep;
                                bestRemove = remove;
                                bestPosition = candidate;
                            }
                        }
                    }

                    if (bestKeep == MeshCluster::InvalidIndex() ||
                        bestRemove == MeshCluster::InvalidIndex())
                        break;

                    std::vector<Triangle> collapsedTriangles;
                    std::unordered_set<TriangleKey, TriangleKeyHash> collapsedKeys;
                    collapsedTriangles.reserve(triangles.size());
                    collapsedKeys.reserve(triangles.size());
                    for (Triangle face : triangles)
                    {
                        const bool hasKeep = face[0] == bestKeep || face[1] == bestKeep || face[2] == bestKeep;
                        const bool hasRemove = face[0] == bestRemove || face[1] == bestRemove || face[2] == bestRemove;
                        if (hasKeep && hasRemove)
                            continue;
                        for (uint32_t& index : face)
                            if (index == bestRemove)
                                index = bestKeep;
                        if (face[0] == face[1] || face[1] == face[2] || face[2] == face[0])
                            continue;
                        auto positionAfterCollapse = [&](uint32_t index) -> Vec3
                        {
                            return index == bestKeep ? bestPosition : vertices[index].position;
                        };
                        if (!IsNonDegenerate(positionAfterCollapse(face[0]), positionAfterCollapse(face[1]),
                            positionAfterCollapse(face[2]), settings.minimumDoubleArea))
                        {
                            // These are faces not incident to the selected edge;
                            // a degeneracy here indicates invalid input state.
                            output.Clear();
                            return false;
                        }
                        const TriangleKey key = MakeTriangleKey(face[0], face[1], face[2]);
                        if (collapsedKeys.insert(key).second)
                            collapsedTriangles.push_back(face);
                    }

                    if (collapsedTriangles.size() < settings.minimumOutputTriangles ||
                        collapsedTriangles.size() >= triangles.size())
                        break;

                    vertices[bestKeep].quadric = AddQuadrics(
                        vertices[bestKeep].quadric,
                        vertices[bestRemove].quadric);
                    vertices[bestKeep].position = bestPosition;
                    vertices[bestKeep].sourceVertices.insert(
                        vertices[bestKeep].sourceVertices.end(),
                        vertices[bestRemove].sourceVertices.begin(),
                        vertices[bestRemove].sourceVertices.end());
                    vertices[bestRemove].sourceVertices.clear();
                    vertices[bestRemove].active = false;
                    triangles.swap(collapsedTriangles);
                    collapsedAnyEdge = true;
                }

                if (!collapsedAnyEdge || triangles.size() < settings.minimumOutputTriangles)
                {
                    output.Clear();
                    return false;
                }

                std::vector<uint32_t> localToOutput(vertices.size(), MeshCluster::InvalidIndex());
                output.positions.reserve(vertices.size());
                for (uint32_t i = 0; i < vertices.size(); ++i)
                {
                    if (!vertices[i].active || vertices[i].sourceVertices.empty())
                        continue;
                    localToOutput[i] = static_cast<uint32_t>(output.positions.size());
                    output.positions.push_back(vertices[i].position);
                }

                output.indices.reserve(triangles.size() * 3);
                for (const Triangle& triangle : triangles)
                {
                    for (uint32_t index : triangle)
                    {
                        if (index >= localToOutput.size() ||
                            localToOutput[index] == MeshCluster::InvalidIndex())
                        {
                            output.Clear();
                            return false;
                        }
                        output.indices.push_back(localToOutput[index]);
                    }
                }

                float maximumDisplacementSquared = 0.0f;
                for (uint32_t vertexIndex = 0; vertexIndex < vertices.size(); ++vertexIndex)
                {
                    const uint32_t outputIndex = localToOutput[vertexIndex];
                    if (outputIndex == MeshCluster::InvalidIndex())
                        continue;
                    for (uint32_t sourceIndex : vertices[vertexIndex].sourceVertices)
                    {
                        const float distanceSquared = DistanceSquared(
                            sourcePositions[sourceIndex], output.positions[outputIndex]);
                        if (!std::isfinite(distanceSquared))
                        {
                            output.Clear();
                            return false;
                        }
                        maximumDisplacementSquared = std::max(maximumDisplacementSquared, distanceSquared);
                    }
                }

                output.maximumVertexDisplacement = std::sqrt(maximumDisplacementSquared);
                output.outputVertexCount = static_cast<uint32_t>(output.positions.size());
                output.outputTriangleCount = static_cast<uint32_t>(output.indices.size() / 3);
                if (output.outputTriangleCount >= output.sourceTriangleCount || !output.IsValid())
                {
                    output.Clear();
                    return false;
                }
                return true;
            }
        };

    } // namespace clod
} // namespace ob
