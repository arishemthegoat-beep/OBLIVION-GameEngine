#pragma once

// ============================================================================
// OblivionCLODHierarchyBuilder.h
// OBLIVION - Parent geometry and hierarchy construction for clustered LOD.
//
// The builder is CPU-only. Leaf clusters retain the source mesh; parent levels
// combine nearby child geometry and use QEM edge collapses where topology
// permits, with spatial clustering as a fallback for difficult meshes.
// ============================================================================

#include "OblivionClusterBuilder.h"
#include "OblivionMeshSimplifier.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace ob
{
    namespace clod
    {
        struct CLODHierarchyBuildSettings
        {
            ClusterBuildSettings leaves{};

            // Parent nodes group spatially adjacent clusters from one level.
            uint32_t childrenPerParent = 4;

            // Simplification grid size grows for each successively more distant
            // level. It is a quality knob in the source mesh's coordinate units.
            float firstParentCellSize = 0.25f;
            float parentCellSizeScale = 2.0f;
            uint32_t minimumParentTriangles = 2;
        };

        struct CLODHierarchyBuildResult
        {
            // Source vertices remain at the beginning. Simplified parent-level
            // vertices are appended and referenced with each cluster's baseVertex.
            std::vector<Vec3> positions;

            // Leaf and parent index ranges share one index array.
            std::vector<uint32_t> indices;

            ClusterHierarchy hierarchy;
            uint32_t sourceTriangleCount = 0;
            uint32_t parentClusterCount = 0;

            void Clear()
            {
                positions.clear();
                indices.clear();
                hierarchy.Clear();
                sourceTriangleCount = 0;
                parentClusterCount = 0;
            }

            bool IsValid() const
            {
                if (positions.empty() || indices.empty() ||
                    sourceTriangleCount == 0 || !hierarchy.IsValid() ||
                    hierarchy.rootIndex >= hierarchy.clusters.size())
                {
                    return false;
                }

                for (const Vec3& position : positions)
                {
                    if (!std::isfinite(position.x) ||
                        !std::isfinite(position.y) ||
                        !std::isfinite(position.z))
                    {
                        return false;
                    }
                }

                if (hierarchy.clusters[hierarchy.rootIndex].parent !=
                    MeshCluster::InvalidIndex())
                {
                    return false;
                }

                std::vector<uint8_t> reached(hierarchy.clusters.size(), 0);
                std::vector<uint32_t> stack;
                stack.push_back(hierarchy.rootIndex);
                uint64_t leafTriangles = 0;
                uint32_t parentCount = 0;

                while (!stack.empty())
                {
                    const uint32_t clusterIndex = stack.back();
                    stack.pop_back();
                    if (clusterIndex >= hierarchy.clusters.size() ||
                        reached[clusterIndex])
                    {
                        return false;
                    }
                    reached[clusterIndex] = 1;

                    const MeshCluster& cluster = hierarchy.clusters[clusterIndex];
                    if (!cluster.bounds.IsValid() ||
                        !std::isfinite(cluster.geometricError) ||
                        cluster.geometricError < 0.0f ||
                        cluster.indexCount == 0 || cluster.indexCount % 3 != 0 ||
                        cluster.firstIndex > indices.size() ||
                        cluster.indexCount > indices.size() - cluster.firstIndex ||
                        cluster.baseVertex < 0)
                    {
                        return false;
                    }

                    for (uint32_t i = 0; i < cluster.indexCount; ++i)
                    {
                        const uint64_t vertexIndex =
                            static_cast<uint64_t>(cluster.baseVertex) +
                            indices[cluster.firstIndex + i];
                        if (vertexIndex >= positions.size())
                            return false;
                    }

                    if (!cluster.HasChildren())
                    {
                        leafTriangles += cluster.indexCount / 3;
                        continue;
                    }

                    if (cluster.childCount < 2)
                        return false;
                    ++parentCount;

                    for (uint32_t i = 0; i < cluster.childCount; ++i)
                    {
                        const uint32_t childIndex =
                            hierarchy.children[cluster.firstChild + i];
                        if (childIndex >= hierarchy.clusters.size() ||
                            hierarchy.clusters[childIndex].parent != clusterIndex)
                        {
                            return false;
                        }
                        stack.push_back(childIndex);
                    }
                }

                if (leafTriangles != sourceTriangleCount ||
                    parentCount != parentClusterCount)
                    return false;

                return std::all_of(reached.begin(), reached.end(),
                    [](uint8_t value) { return value != 0; });
            }
        };

        class CLODHierarchyBuilder
        {
        public:
            bool Build(
                const std::vector<Vec3>& sourcePositions,
                const std::vector<uint32_t>& sourceIndices,
                const CLODHierarchyBuildSettings& settings,
                CLODHierarchyBuildResult& output) const
            {
                output.Clear();

                if (sourcePositions.empty() || sourceIndices.empty() ||
                    sourceIndices.size() % 3 != 0 ||
                    sourcePositions.size() > static_cast<size_t>(
                        (std::numeric_limits<int32_t>::max)()) ||
                    settings.childrenPerParent < 2 ||
                    settings.childrenPerParent > 64 ||
                    !std::isfinite(settings.firstParentCellSize) ||
                    settings.firstParentCellSize <= 0.0f ||
                    !std::isfinite(settings.parentCellSizeScale) ||
                    settings.parentCellSizeScale < 1.0f ||
                    settings.minimumParentTriangles == 0)
                {
                    return false;
                }

                for (const Vec3& position : sourcePositions)
                {
                    if (!std::isfinite(position.x) ||
                        !std::isfinite(position.y) ||
                        !std::isfinite(position.z))
                    {
                        return false;
                    }
                }

                ClusterBuildResult leafBuild;
                ClusterBuilder clusterBuilder;
                if (!clusterBuilder.Build(sourcePositions, sourceIndices,
                    settings.leaves, leafBuild) || !leafBuild.IsValid())
                {
                    return false;
                }

                output.positions = sourcePositions;
                output.indices = leafBuild.reorderedIndices;
                output.sourceTriangleCount = leafBuild.sourceTriangleCount;
                output.hierarchy.clusters.reserve(leafBuild.clusters.size());
                output.hierarchy.children.reserve(leafBuild.clusters.size() * 2);

                std::vector<uint32_t> currentLevel;
                currentLevel.reserve(leafBuild.clusters.size());
                for (const BuiltCluster& built : leafBuild.clusters)
                {
                    if (output.hierarchy.clusters.size() >=
                        static_cast<size_t>((std::numeric_limits<uint32_t>::max)()))
                    {
                        output.Clear();
                        return false;
                    }

                    MeshCluster leaf = built.mesh;
                    currentLevel.push_back(static_cast<uint32_t>(
                        output.hierarchy.clusters.size()));
                    output.hierarchy.clusters.push_back(leaf);
                }

                if (currentLevel.empty())
                {
                    output.Clear();
                    return false;
                }

                MeshSimplifier simplifier;
                float cellSize = settings.firstParentCellSize;
                while (currentLevel.size() > 1)
                {
                    std::vector<uint32_t> nextLevel;
                    nextLevel.reserve(currentLevel.size() /
                        settings.childrenPerParent +
                        (currentLevel.size() % settings.childrenPerParent != 0));

                    for (size_t first = 0; first < currentLevel.size();)
                    {
                        const size_t groupCount = std::min<size_t>(
                            settings.childrenPerParent, currentLevel.size() - first);
                        if (groupCount == 1)
                        {
                            nextLevel.push_back(currentLevel[first]);
                            ++first;
                            continue;
                        }

                        MeshCluster parent;
                        if (!BuildParent(currentLevel.data() + first,
                            static_cast<uint32_t>(groupCount), cellSize,
                            settings.minimumParentTriangles, simplifier,
                            output, parent))
                        {
                            output.Clear();
                            return false;
                        }

                        if (output.hierarchy.clusters.size() >=
                            static_cast<size_t>((std::numeric_limits<uint32_t>::max)()))
                        {
                            output.Clear();
                            return false;
                        }

                        const uint32_t parentIndex = static_cast<uint32_t>(
                            output.hierarchy.clusters.size());
                        output.hierarchy.clusters.push_back(parent);
                        if (output.hierarchy.children.size() >
                            static_cast<size_t>((std::numeric_limits<uint32_t>::max)()) -
                                groupCount ||
                            !output.hierarchy.AddChildren(parentIndex,
                            currentLevel.data() + first,
                            static_cast<uint32_t>(groupCount)))
                        {
                            output.Clear();
                            return false;
                        }

                        nextLevel.push_back(parentIndex);
                        ++output.parentClusterCount;
                        first += groupCount;
                    }

                    if (nextLevel.size() >= currentLevel.size())
                    {
                        output.Clear();
                        return false;
                    }
                    currentLevel.swap(nextLevel);

                    if (currentLevel.size() > 1)
                    {
                        const double nextCellSize =
                            static_cast<double>(cellSize) * settings.parentCellSizeScale;
                        if (!std::isfinite(nextCellSize) ||
                            nextCellSize > (std::numeric_limits<float>::max)())
                        {
                            output.Clear();
                            return false;
                        }
                        cellSize = static_cast<float>(nextCellSize);
                    }
                }

                output.hierarchy.rootIndex = currentLevel.front();
                if (!output.IsValid())
                {
                    output.Clear();
                    return false;
                }
                return true;
            }

        private:
            static bool BuildParent(
                const uint32_t* childIndices,
                uint32_t childCount,
                float cellSize,
                uint32_t minimumTriangles,
                const MeshSimplifier& simplifier,
                CLODHierarchyBuildResult& output,
                MeshCluster& parent)
            {
                if (!childIndices || childCount < 2 ||
                    !std::isfinite(cellSize) || cellSize <= 0.0f)
                {
                    return false;
                }

                std::unordered_map<uint32_t, uint32_t> vertexRemap;
                std::vector<Vec3> localPositions;
                std::vector<uint32_t> localIndices;
                uint32_t firstMaterial = 0;
                bool hasMaterial = false;
                float maximumChildError = 0.0f;

                for (uint32_t childOffset = 0; childOffset < childCount; ++childOffset)
                {
                    const uint32_t childIndex = childIndices[childOffset];
                    if (childIndex >= output.hierarchy.clusters.size())
                        return false;

                    const MeshCluster& child = output.hierarchy.clusters[childIndex];
                    if (child.firstIndex > output.indices.size() ||
                        child.indexCount > output.indices.size() - child.firstIndex ||
                        child.baseVertex < 0 || !child.bounds.IsValid() ||
                        !std::isfinite(child.geometricError) ||
                        child.geometricError < 0.0f ||
                        child.indexCount >
                            static_cast<size_t>((std::numeric_limits<uint32_t>::max)()) -
                                localIndices.size())
                    {
                        return false;
                    }

                    if (!hasMaterial)
                    {
                        firstMaterial = child.materialIndex;
                        hasMaterial = true;
                    }
                    else if (child.materialIndex != firstMaterial)
                    {
                        // Material sections must be built as separate hierarchies.
                        return false;
                    }

                    parent.bounds.Merge(child.bounds);
                    maximumChildError = std::max(maximumChildError,
                        child.geometricError);

                    for (uint32_t indexOffset = 0;
                        indexOffset < child.indexCount; ++indexOffset)
                    {
                        const uint32_t sourceIndex =
                            output.indices[child.firstIndex + indexOffset];
                        const uint64_t absoluteIndex =
                            static_cast<uint64_t>(child.baseVertex) + sourceIndex;
                        if (absoluteIndex >= output.positions.size())
                            return false;

                        const uint32_t sourceVertex =
                            static_cast<uint32_t>(absoluteIndex);
                        auto found = vertexRemap.find(sourceVertex);
                        if (found == vertexRemap.end())
                        {
                            if (localPositions.size() >= static_cast<size_t>(
                                (std::numeric_limits<uint32_t>::max)()))
                            {
                                return false;
                            }

                            const uint32_t localIndex = static_cast<uint32_t>(
                                localPositions.size());
                            vertexRemap.emplace(sourceVertex, localIndex);
                            localPositions.push_back(output.positions[sourceVertex]);
                            localIndices.push_back(localIndex);
                        }
                        else
                        {
                            localIndices.push_back(found->second);
                        }
                    }
                }

                if (localIndices.empty() || localIndices.size() % 3 != 0 ||
                    localIndices.size() > static_cast<size_t>(
                        (std::numeric_limits<uint32_t>::max)()))
                {
                    return false;
                }

                std::vector<Vec3> parentPositions;
                std::vector<uint32_t> parentIndices;
                float simplificationError = 0.0f;
                SimplifierSettings simplifySettings;
                simplifySettings.cellSize = cellSize;
                simplifySettings.minimumOutputTriangles = std::min<uint32_t>(
                    minimumTriangles,
                    static_cast<uint32_t>(localIndices.size() / 3));

                SimplifiedMesh simplified;
                bool didSimplify = simplifier.SimplifyQuadric(
                    localPositions, localIndices, simplifySettings, simplified);
                if (!didSimplify)
                {
                    // Spatial clustering remains a conservative fallback for
                    // topology that cannot safely accept an edge collapse.
                    didSimplify = simplifier.Simplify(
                        localPositions, localIndices, simplifySettings, simplified);
                }

                if (didSimplify && simplified.outputTriangleCount < localIndices.size() / 3)
                {
                    parentPositions = std::move(simplified.positions);
                    parentIndices = std::move(simplified.indices);
                    simplificationError = simplified.maximumVertexDisplacement;
                }
                else
                {
                    // Keep a valid exact parent if this geometry is too small or
                    // too thin for the voxel simplifier to reduce safely.
                    parentPositions = std::move(localPositions);
                    parentIndices = std::move(localIndices);
                }

                if (parentPositions.empty() || parentIndices.empty() ||
                    parentIndices.size() % 3 != 0 ||
                    !std::isfinite(simplificationError) || simplificationError < 0.0f)
                {
                    return false;
                }

                const uint64_t baseVertex = output.positions.size();
                const uint64_t endVertex = baseVertex + parentPositions.size();
                const uint64_t firstIndex = output.indices.size();
                const uint64_t endIndex = firstIndex + parentIndices.size();
                if (baseVertex > static_cast<uint64_t>(
                        (std::numeric_limits<int32_t>::max)()) ||
                    endVertex > static_cast<uint64_t>(
                        (std::numeric_limits<int32_t>::max)()) ||
                    endIndex > static_cast<uint64_t>(
                        (std::numeric_limits<uint32_t>::max)()) ||
                    parentIndices.size() > static_cast<size_t>(
                        (std::numeric_limits<uint32_t>::max)()))
                {
                    return false;
                }

                for (const Vec3& position : parentPositions)
                {
                    if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
                        !std::isfinite(position.z))
                    {
                        return false;
                    }
                    parent.bounds.Expand(position);
                }

                parent.firstIndex = static_cast<uint32_t>(firstIndex);
                parent.indexCount = static_cast<uint32_t>(parentIndices.size());
                parent.baseVertex = static_cast<int32_t>(baseVertex);
                parent.materialIndex = firstMaterial;
                const double accumulatedError =
                    static_cast<double>(maximumChildError) + simplificationError;
                if (!std::isfinite(accumulatedError) ||
                    accumulatedError > (std::numeric_limits<float>::max)())
                {
                    return false;
                }
                parent.geometricError = static_cast<float>(accumulatedError);

                output.positions.insert(output.positions.end(),
                    parentPositions.begin(), parentPositions.end());
                output.indices.insert(output.indices.end(),
                    parentIndices.begin(), parentIndices.end());
                return parent.bounds.IsValid();
            }
        };
    }
}
