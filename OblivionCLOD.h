
#pragma once

// ============================================================================
// OblivionCLOD.h
// OBLIVION - Clustered Level of Detail foundation
//
// CPU-side geometry hierarchy and screen-space-error LOD selection.
// DirectX 11 compatible. No DirectX dependency.
//
// Coordinate convention:
//   Left-handed, +Y up, +Z forward.
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cassert>

namespace ob
{
    namespace clod
    {

        // ---------------------------------------------------------------------------
        // Basic math
        // ---------------------------------------------------------------------------

        struct Vec3
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
        };

        inline Vec3 Add(const Vec3& a, const Vec3& b)
        {
            return { a.x + b.x, a.y + b.y, a.z + b.z };
        }

        inline Vec3 Sub(const Vec3& a, const Vec3& b)
        {
            return { a.x - b.x, a.y - b.y, a.z - b.z };
        }

        inline Vec3 Mul(const Vec3& a, float s)
        {
            return { a.x * s, a.y * s, a.z * s };
        }

        inline float Dot(const Vec3& a, const Vec3& b)
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        inline float LengthSquared(const Vec3& v)
        {
            return Dot(v, v);
        }

        inline float Length(const Vec3& v)
        {
            return std::sqrt(LengthSquared(v));
        }

        // ---------------------------------------------------------------------------
        // Axis-aligned bounding box
        // ---------------------------------------------------------------------------

        struct AABB
        {
            Vec3 min;
            Vec3 max;

            AABB()
            {
                Reset();
            }

            void Reset()
            {
                const float inf = std::numeric_limits<float>::max();

                min = { inf, inf, inf };
                max = { -inf, -inf, -inf };
            }

            bool IsValid() const
            {
                return min.x <= max.x &&
                    min.y <= max.y &&
                    min.z <= max.z;
            }

            void Expand(const Vec3& p)
            {
                min.x = std::min(min.x, p.x);
                min.y = std::min(min.y, p.y);
                min.z = std::min(min.z, p.z);

                max.x = std::max(max.x, p.x);
                max.y = std::max(max.y, p.y);
                max.z = std::max(max.z, p.z);
            }

            void Merge(const AABB& b)
            {
                if (!b.IsValid())
                    return;

                Expand(b.min);
                Expand(b.max);
            }

            Vec3 Center() const
            {
                return Mul(Add(min, max), 0.5f);
            }

            Vec3 Extents() const
            {
                return Mul(Sub(max, min), 0.5f);
            }

            float Radius() const
            {
                return Length(Extents());
            }
        };

        inline float DistanceSquaredToAABB(
            const Vec3& p,
            const AABB& b)
        {
            const float dx = std::max(
                std::max(b.min.x - p.x, 0.0f),
                p.x - b.max.x);

            const float dy = std::max(
                std::max(b.min.y - p.y, 0.0f),
                p.y - b.max.y);

            const float dz = std::max(
                std::max(b.min.z - p.z, 0.0f),
                p.z - b.max.z);

            return dx * dx + dy * dy + dz * dz;
        }

        // ---------------------------------------------------------------------------
        // Frustum
        // Plane convention: dot(normal, point) + distance >= 0 is inside.
        // ---------------------------------------------------------------------------

        struct Plane
        {
            Vec3 normal;
            float distance = 0.0f;
        };

        struct Frustum
        {
            // Left, right, bottom, top, near, far.
            std::array<Plane, 6> planes{};

            bool Intersects(const AABB& box) const
            {
                if (!box.IsValid())
                    return false;

                for (const Plane& plane : planes)
                {
                    Vec3 positive;

                    positive.x =
                        plane.normal.x >= 0.0f
                        ? box.max.x : box.min.x;

                    positive.y =
                        plane.normal.y >= 0.0f
                        ? box.max.y : box.min.y;

                    positive.z =
                        plane.normal.z >= 0.0f
                        ? box.max.z : box.min.z;

                    if (Dot(plane.normal, positive) +
                        plane.distance < 0.0f)
                    {
                        return false;
                    }
                }

                return true;
            }
        };

        // ---------------------------------------------------------------------------
        // Camera parameters used by the LOD selector
        // ---------------------------------------------------------------------------

        struct Camera
        {
            Vec3 position{};

            // Perspective projection.
            float verticalFovRadians = 1.04719755f;
            float viewportHeight = 1080.0f;

            // Orthographic projection. When orthographicHeight > 0 the selector uses
            // a constant screen-space error scale (no distance falloff), which is
            // appropriate for orthographic/editor views.
            float orthographicHeight = 0.0f;

            float nearPlane = 0.1f;
            float farPlane = 100000.0f;
        };

        // ---------------------------------------------------------------------------
        // Geometry cluster
        //
        // Mesh ranges refer to renderer-owned vertex/index buffers.
        // This structure does not own GPU resources.
        // ---------------------------------------------------------------------------

        struct MeshCluster
        {
            uint32_t firstIndex = 0;
            uint32_t indexCount = 0;

            int32_t baseVertex = 0;

            AABB bounds{};
            Vec3  boundingSphereCenter{};
            float boundingSphereRadius = 0.0f;

            // Geometric deviation estimate in world units. Builders based on
            // vertex clustering may report an estimate rather than a full
            // Hausdorff surface-error bound.
            float geometricError = 0.0f;

            // Parent cluster index. Invalid for the root.
            uint32_t parent = InvalidIndex();

            // Children are contiguous in the hierarchy's child-index array.
            uint32_t firstChild = 0;
            uint32_t childCount = 0;

            uint32_t materialIndex = 0;

            uint32_t flags = 0;

            static constexpr uint32_t InvalidIndex()
            {
                return 0xFFFFFFFFu;
            }

            bool HasChildren() const
            {
                return childCount != 0;
            }
        };

        static_assert(
            MeshCluster::InvalidIndex() == 0xFFFFFFFFu,
            "Invalid cluster index must remain UINT_MAX");

        // ---------------------------------------------------------------------------
        // Cluster hierarchy
        // ---------------------------------------------------------------------------

        struct ClusterHierarchy
        {
            std::vector<MeshCluster> clusters;

            // Child indices are stored separately to avoid fixed-size child arrays.
            std::vector<uint32_t> children;

            uint32_t rootIndex = MeshCluster::InvalidIndex();

            void Clear()
            {
                clusters.clear();
                children.clear();
                rootIndex = MeshCluster::InvalidIndex();
            }

            bool IsValid() const
            {
                if (clusters.empty())
                    return false;

                if (rootIndex >= clusters.size())
                    return false;

                for (uint32_t i = 0; i < clusters.size(); ++i)
                {
                    const MeshCluster& c = clusters[i];

                    if (!c.bounds.IsValid())
                        return false;

                    if (c.childCount == 0)
                        continue;

                    if (c.firstChild > children.size())
                        return false;

                    if (c.childCount > children.size() - c.firstChild)
                        return false;

                    for (uint32_t j = 0; j < c.childCount; ++j)
                    {
                        const uint32_t child =
                            children[c.firstChild + j];

                        if (child >= clusters.size())
                            return false;

                        if (clusters[child].parent != i)
                            return false;
                    }
                }

                return true;
            }

            bool AddChildren(
                uint32_t parentIndex,
                const uint32_t* childIndices,
                uint32_t count)
            {
                if (parentIndex >= clusters.size())
                    return false;

                if (!childIndices || count == 0)
                    return false;

                if (clusters[parentIndex].HasChildren())
                    return false;

                const uint32_t first =
                    static_cast<uint32_t>(children.size());

                for (uint32_t i = 0; i < count; ++i)
                {
                    const uint32_t child = childIndices[i];

                    if (child >= clusters.size() || child == parentIndex)
                        return false;

                    if (clusters[child].parent !=
                        MeshCluster::InvalidIndex())
                    {
                        return false;
                    }
                }

                children.insert(
                    children.end(),
                    childIndices,
                    childIndices + count);

                clusters[parentIndex].firstChild = first;
                clusters[parentIndex].childCount = count;

                for (uint32_t i = 0; i < count; ++i)
                    clusters[childIndices[i]].parent = parentIndex;

                return true;
            }
        };

        // ---------------------------------------------------------------------------
        // Screen-space error
        //
        // Perspective (vertical FOV):
        //   errorPixels = worldError * viewportHeight
        //               / (2 * max(distance, nearPlane) * tan(verticalFov / 2))
        //
        // Orthographic (orthographicHeight > 0, world units visible vertically):
        //   errorPixels = worldError * viewportHeight / orthographicHeight
        //
        // Distance is measured to the cluster bounds (conservative closest point),
        // not the center. Invalid/extreme values return +INF (conservative: keep
        // detail) when the error itself is valid and positive, or 0 when inputs are
        // unusable. The caller treats +INF as "always refine".
        // ---------------------------------------------------------------------------

        struct ScreenSpaceErrorResult
        {
            float pixels = 0.0f;
            bool  valid = false;
        };

        inline float SafeFinitePositive(float v, float fallback)
        {
            return (std::isfinite(v) && v > 0.0f) ? v : fallback;
        }

        inline float CalculateScreenSpaceError(
            float worldError,
            float distanceToBounds,
            const Camera& camera)
        {
            // Invalid geometric error: no basis for refinement.
            if (!std::isfinite(worldError) || worldError <= 0.0f)
                return 0.0f;

            if (!std::isfinite(camera.viewportHeight) || camera.viewportHeight <= 0.0f)
                return 0.0f;

            // Orthographic projection: constant scale, no distance falloff.
            if (std::isfinite(camera.orthographicHeight) && camera.orthographicHeight > 0.0f)
            {
                const float pixelsPerUnit = camera.viewportHeight / camera.orthographicHeight;
                if (!std::isfinite(pixelsPerUnit) || pixelsPerUnit <= 0.0f)
                    return 0.0f;
                const float err = worldError * pixelsPerUnit;
                return std::isfinite(err) ? err : (std::numeric_limits<float>::max)();
            }

            // Perspective projection.
            if (!std::isfinite(camera.verticalFovRadians) || camera.verticalFovRadians <= 0.0f)
                return 0.0f;
            const float halfFov = camera.verticalFovRadians * 0.5f;
            // Reject degenerate/over-wide FOVs.
            if (!(halfFov > 1.0e-4f && halfFov < 1.55334303f /*~89 deg*/))
                return 0.0f;
            const float tanHalfFov = std::tan(halfFov);
            if (!std::isfinite(tanHalfFov) || tanHalfFov <= 1.0e-6f)
                return 0.0f;

            // Distance to bounds is conservative (0 when camera is inside bounds).
            // Clamp to near plane to avoid division by zero / behind-camera blowup.
            float safeDistance = distanceToBounds;
            if (!std::isfinite(safeDistance))
                safeDistance = SafeFinitePositive(camera.nearPlane, 0.1f);
            safeDistance = (std::max)(safeDistance, SafeFinitePositive(camera.nearPlane, 0.1f));
            safeDistance = (std::max)(safeDistance, 1.0e-4f);

            const float denominator = 2.0f * safeDistance * tanHalfFov;
            if (!std::isfinite(denominator) || denominator <= 0.0f)
                return (std::numeric_limits<float>::max)();

            const float err = worldError * camera.viewportHeight / denominator;
            if (!std::isfinite(err))
                return (err > 0.0f) ? (std::numeric_limits<float>::max)() : 0.0f;
            return (std::max)(0.0f, err);
        }

        // ---------------------------------------------------------------------------
        // LOD selection settings
        // ---------------------------------------------------------------------------

        struct LODSettings
        {
            // Maximum permitted projected geometric error.
            float targetPixelError = 1.5f;

            // Prevent pathological hierarchy traversal.
            uint32_t maxTraversalDepth = 32;

            // A cluster must have children before refinement is possible.
            bool enableFrustumCulling = true;

            // Hysteresis band ratio around targetPixelError.
            // Refine when error > target * (1 + hysteresisRatio).
            // Collapse when error < target * (1 - hysteresisRatio).
            // 0 disables hysteresis.
            float hysteresisRatio = 0.10f;

            // Deterministic transition window in frames for dithered LOD crossfade.
            // 0 disables dithered transitions (hysteresis still applies).
            uint8_t transitionFrames = 6;
        };

        struct VisibleCluster
        {
            uint32_t clusterIndex = 0;
            float screenSpaceError = 0.0f;
            // Transition dither (deterministic, complementary, no holes/double draw):
            //   lodFade >= 0.999          => fully visible (no dither)
            //   lodFade in (0,0.999), lodFadeComplement=false => keep when threshold < lodFade
            //   lodFade in (0,0.999), lodFadeComplement=true  => keep when threshold >= lodFade
            // For a transition pair use the SAME lodFade=t (new-side progress) and set
            // complement=true on the old side. This gives exact complementary coverage.
            float lodFade = 1.0f;
            bool lodFadeComplement = false;
        };

        struct LODSelectionStats
        {
            uint32_t visitedNodes = 0;
            uint32_t frustumCulledNodes = 0;
            uint32_t selectedClusters = 0;
            uint32_t refinedNodes = 0;
            uint32_t forcedRefineNodes = 0;
            uint32_t transitionNodes = 0;
            uint32_t invalidMetricNodes = 0;
            float    maxScreenSpaceError = 0.0f;
            void Reset()
            {
                visitedNodes = 0; frustumCulledNodes = 0; selectedClusters = 0;
                refinedNodes = 0; forcedRefineNodes = 0; transitionNodes = 0;
                invalidMetricNodes = 0; maxScreenSpaceError = 0.0f;
            }
        };

        // ---------------------------------------------------------------------------
        // Persistent per-object selection state (bounded, no per-frame alloc after
        // initial sizing). Stores the previous frame's node decision so hysteresis
        // and deterministic transitions can be applied without heap churn.
        // ---------------------------------------------------------------------------

        struct CLODSelectionState
        {
            enum NodeDecision : uint8_t { DecisionNone = 0, DecisionLeaf = 1, DecisionRefined = 2 };

            uint64_t frameIndex = 0;
            uint32_t hierarchyClusterCount = 0;
            uint32_t hierarchyChildrenCount = 0;
            uint32_t rootIndex = MeshCluster::InvalidIndex();

            std::vector<uint8_t> nodeState;         // current frame decision per cluster
            std::vector<uint8_t> prevNodeState;     // previous frame decision per cluster
            std::vector<uint8_t> transitionRemain;   // frames remaining (counts down)
            std::vector<uint8_t> transitionDir;     // 1 = refining (leaf->children), 0 = collapsing (children->leaf)
            std::vector<uint8_t> transitionTotal;   // total frames for stable fade normalization

            void Reset()
            {
                frameIndex = 0;
                hierarchyClusterCount = 0;
                hierarchyChildrenCount = 0;
                rootIndex = MeshCluster::InvalidIndex();
                nodeState.clear();
                prevNodeState.clear();
                transitionRemain.clear();
                transitionDir.clear();
                transitionTotal.clear();
            }

            void EnsureSize(uint32_t clusterCount)
            {
                if (nodeState.size() != clusterCount)
                {
                    nodeState.assign(clusterCount, DecisionNone);
                    prevNodeState.assign(clusterCount, DecisionNone);
                    transitionRemain.assign(clusterCount, 0);
                    transitionDir.assign(clusterCount, 0);
                    transitionTotal.assign(clusterCount, 0);
                    hierarchyClusterCount = clusterCount;
                }
            }

            void BeginFrame(uint64_t frame, uint32_t clusterCount, uint32_t childrenCount, uint32_t root)
            {
                if (hierarchyClusterCount != clusterCount || hierarchyChildrenCount != childrenCount || rootIndex != root)
                {
                    Reset();
                    hierarchyClusterCount = clusterCount;
                    hierarchyChildrenCount = childrenCount;
                    rootIndex = root;
                    EnsureSize(clusterCount);
                }
                EnsureSize(clusterCount);
                if (frame != frameIndex)
                {
                    prevNodeState.swap(nodeState);
                    std::fill(nodeState.begin(), nodeState.end(), static_cast<uint8_t>(DecisionNone));
                    // Count down active transitions deterministically.
                    for (size_t i = 0; i < transitionRemain.size(); ++i)
                    {
                        if (transitionRemain[i] > 0)
                            --transitionRemain[i];
                        if (transitionRemain[i] == 0)
                            transitionTotal[i] = 0;
                    }
                    frameIndex = frame;
                    hierarchyChildrenCount = childrenCount;
                    rootIndex = root;
                }
            }

            bool WasLeaf(uint32_t node) const
            {
                return node < prevNodeState.size() && prevNodeState[node] == DecisionLeaf;
            }
            bool WasRefined(uint32_t node) const
            {
                return node < prevNodeState.size() && prevNodeState[node] == DecisionRefined;
            }
        };

        // ---------------------------------------------------------------------------
        // Hierarchical LOD selector
        //
        // Selects either a parent representation or its child representations.
        // The hierarchy must contain valid parent and child mesh representations.
        //
        // With CLODSelectionState: applies hysteresis (separate refine/collapse
        // thresholds) and deterministic complementary-dither transitions to prevent
        // popping / rapid switching. Selection is a cut through the hierarchy: no
        // node is rendered twice except during an explicit complementary transition.
        // ---------------------------------------------------------------------------

        class LODSelector
        {
        public:

            bool Select(
                const ClusterHierarchy& hierarchy,
                const Camera& camera,
                const Frustum& frustum,
                const LODSettings& settings,
                std::vector<VisibleCluster>& output) const
            {
                LODSelectionStats stats;
                return Select(hierarchy, camera, frustum, settings, output, nullptr, 0, &stats);
            }

            bool Select(
                const ClusterHierarchy& hierarchy,
                const Camera& camera,
                const Frustum& frustum,
                const LODSettings& settings,
                std::vector<VisibleCluster>& output,
                CLODSelectionState* state,
                uint64_t frameIndex,
                LODSelectionStats* outStats = nullptr) const
            {
                output.clear();
                LODSelectionStats localStats;
                LODSelectionStats& stats = outStats ? *outStats : localStats;
                stats.Reset();

                if (!hierarchy.IsValid())
                    return false;

                if (!(settings.targetPixelError > 0.0f) || !std::isfinite(settings.targetPixelError))
                    return false;

                if (settings.maxTraversalDepth == 0)
                    return false;

                if (state)
                {
                    state->BeginFrame(frameIndex,
                        static_cast<uint32_t>(hierarchy.clusters.size()),
                        static_cast<uint32_t>(hierarchy.children.size()),
                        hierarchy.rootIndex);
                }

                Visit(
                    hierarchy,
                    hierarchy.rootIndex,
                    0,
                    1.0f,
                    camera,
                    frustum,
                    settings,
                    state,
                    output,
                    stats);

                return true;
            }

        private:

            static float Clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

            void EmitLeaf(
                const ClusterHierarchy& hierarchy,
                uint32_t clusterIndex,
                uint32_t depth,
                float fade,
                bool fadeComplement,
                const Camera& camera,
                const Frustum& frustum,
                const LODSettings& settings,
                CLODSelectionState* state,
                std::vector<VisibleCluster>& output,
                LODSelectionStats& stats) const
            {
                (void)depth;
                if (clusterIndex >= hierarchy.clusters.size())
                    return;
                const MeshCluster& cluster = hierarchy.clusters[clusterIndex];
                if (settings.enableFrustumCulling && !frustum.Intersects(cluster.bounds))
                {
                    ++stats.frustumCulledNodes;
                    return;
                }
                const float distance = std::sqrt(DistanceSquaredToAABB(camera.position, cluster.bounds));
                const float error = CalculateScreenSpaceError(cluster.geometricError, distance, camera);
                if (!std::isfinite(error))
                    ++stats.invalidMetricNodes;
                const float errFinite = std::isfinite(error) ? error : 0.0f;
                stats.maxScreenSpaceError = (std::max)(stats.maxScreenSpaceError, errFinite);
                if (state && clusterIndex < state->nodeState.size())
                    state->nodeState[clusterIndex] = CLODSelectionState::DecisionLeaf;
                output.push_back({ clusterIndex, errFinite, Clamp01(fade), fadeComplement });
                ++stats.selectedClusters;
            }

            void Visit(
                const ClusterHierarchy& hierarchy,
                uint32_t clusterIndex,
                uint32_t depth,
                float inheritedFade,
                const Camera& camera,
                const Frustum& frustum,
                const LODSettings& settings,
                CLODSelectionState* state,
                std::vector<VisibleCluster>& output,
                LODSelectionStats& stats) const
            {
                VisitImpl(hierarchy, clusterIndex, depth, inheritedFade, false, camera, frustum, settings, state, output, stats);
            }


            void VisitImpl(
                const ClusterHierarchy& hierarchy,
                uint32_t clusterIndex,
                uint32_t depth,
                float inheritedFade,
                bool complementDither,
                const Camera& camera,
                const Frustum& frustum,
                const LODSettings& settings,
                CLODSelectionState* state,
                std::vector<VisibleCluster>& output,
                LODSelectionStats& stats) const
            {
                if (clusterIndex >= hierarchy.clusters.size())
                    return;

                if (depth > settings.maxTraversalDepth)
                    return;

                ++stats.visitedNodes;
                const MeshCluster& cluster = hierarchy.clusters[clusterIndex];

                if (settings.enableFrustumCulling && !frustum.Intersects(cluster.bounds))
                {
                    ++stats.frustumCulledNodes;
                    return;
                }

                const float distance = std::sqrt(
                    DistanceSquaredToAABB(camera.position, cluster.bounds));

                const float error = CalculateScreenSpaceError(
                    cluster.geometricError, distance, camera);
                if (!std::isfinite(error) && cluster.geometricError > 0.0f)
                    ++stats.invalidMetricNodes;
                const float errFinite = std::isfinite(error) ? error : 0.0f;
                stats.maxScreenSpaceError = (std::max)(stats.maxScreenSpaceError, errFinite);

                const bool hasChildren = cluster.HasChildren() && (depth < settings.maxTraversalDepth);
                if (!hasChildren)
                {
                    if (state && clusterIndex < state->nodeState.size())
                        state->nodeState[clusterIndex] = CLODSelectionState::DecisionLeaf;
                    output.push_back({ clusterIndex, errFinite, Clamp01(inheritedFade), complementDither });
                    ++stats.selectedClusters;
                    return;
                }

                // Hysteresis: separate refine/collapse thresholds.
                const float h = std::clamp(settings.hysteresisRatio, 0.0f, 0.49f);
                const float refineThreshold = settings.targetPixelError * (1.0f + h);
                const float collapseThreshold = settings.targetPixelError * (1.0f - h);

                bool wantRefine = false;
                if (!std::isfinite(error))
                {
                    // Conservative: unknown/infinite error means keep detail.
                    wantRefine = true;
                    ++stats.forcedRefineNodes;
                }
                else if (state && state->WasRefined(clusterIndex))
                {
                    // Previously refined: only collapse when clearly below collapse threshold.
                    wantRefine = (error > collapseThreshold);
                }
                else if (state && state->WasLeaf(clusterIndex))
                {
                    // Previously leaf: only refine when clearly above refine threshold.
                    wantRefine = (error > refineThreshold);
                }
                else
                {
                    wantRefine = (error > settings.targetPixelError);
                }

                // Transition detection/ownership.
                // Nested transitions (inside an already-dithered parent transition) are
                // suppressed to keep complementary coverage exact (no holes / double draw).
                const bool allowTransition = (inheritedFade >= 0.999f && !complementDither);
                bool inTransition = false;
                bool transitionRefining = wantRefine; // true=leaf->children, false=children->leaf
                float transitionT = 1.0f; // 0..1 progress toward new state
                if (state && settings.transitionFrames > 0 && clusterIndex < state->transitionRemain.size())
                {
                    const bool wasLeaf = state->WasLeaf(clusterIndex);
                    const bool wasRefined = state->WasRefined(clusterIndex);
                    const bool decisionFlipped =
                        (wantRefine && wasLeaf) || (!wantRefine && wasRefined);

                    if (decisionFlipped && allowTransition)
                    {
                        state->transitionRemain[clusterIndex] = settings.transitionFrames;
                        state->transitionTotal[clusterIndex] = settings.transitionFrames;
                        state->transitionDir[clusterIndex] = wantRefine ? 1u : 0u;
                    }

                    if (state->transitionRemain[clusterIndex] > 0)
                    {
                        // If the desired direction changed mid-transition, restart for determinism.
                        const bool dirRefining = state->transitionDir[clusterIndex] != 0;
                        if (dirRefining != wantRefine && (wasLeaf || wasRefined) && allowTransition)
                        {
                            state->transitionRemain[clusterIndex] = settings.transitionFrames;
                            state->transitionTotal[clusterIndex] = settings.transitionFrames;
                            state->transitionDir[clusterIndex] = wantRefine ? 1u : 0u;
                        }
                        const uint8_t total = (std::max<uint8_t>)(1u, state->transitionTotal[clusterIndex]);
                        const uint8_t remain = (std::min)(state->transitionRemain[clusterIndex], total);
                        const float done = 1.0f - (static_cast<float>(remain) / static_cast<float>(total));
                        transitionT = Clamp01(done);
                        transitionRefining = state->transitionDir[clusterIndex] != 0;
                        inTransition = transitionT < 1.0f;
                    }

                    // Nested transition suppression: snap to stable side (no holes/double draw).
                    if (inTransition && !allowTransition)
                        inTransition = false;
                }

                if (inTransition)
                {
                    ++stats.transitionNodes;
                    // Complementary dither: no pixel is rendered by both sides.
                    // Use ONE progress value t=newFade for both sides:
                    //   new side: rendered when threshold < t
                    //   old side: rendered when threshold >= t (complement)
                    // This guarantees exact pixel coverage (no holes, no overlap).
                    const float newFade = Clamp01(inheritedFade * transitionT);
                    const float oldFade = newFade;
                    // During transition we disable frustum culling for the complementary
                    // pair. The parent node already passed frustum culling; independently
                    // culling one side would create holes because fades are complementary.
                    LODSettings noCullSettings = settings;
                    noCullSettings.enableFrustumCulling = false;

                    if (transitionRefining)
                    {
                        // Old = leaf (complement), New = children.
                        EmitLeaf(hierarchy, clusterIndex, depth, oldFade, true /*complement*/, camera, frustum, noCullSettings, state, output, stats);
                        // Mark as refined for state tracking of the new side.
                        if (state && clusterIndex < state->nodeState.size())
                            state->nodeState[clusterIndex] = CLODSelectionState::DecisionRefined;
                        ++stats.refinedNodes;
                        for (uint32_t i = 0; i < cluster.childCount; ++i)
                        {
                            const uint32_t childIndex = hierarchy.children[cluster.firstChild + i];
                            VisitImpl(hierarchy, childIndex, depth + 1, newFade, false /*new side*/, camera, frustum, noCullSettings, state, output, stats);
                        }
                    }
                    else
                    {
                        // Old = children (complement), New = leaf.
                        // Render children with old/complement fade.
                        if (state && clusterIndex < state->nodeState.size())
                            state->nodeState[clusterIndex] = CLODSelectionState::DecisionRefined;
                        ++stats.refinedNodes;
                        for (uint32_t i = 0; i < cluster.childCount; ++i)
                        {
                            const uint32_t childIndex = hierarchy.children[cluster.firstChild + i];
                            VisitImpl(hierarchy, childIndex, depth + 1, oldFade, true /*old side complement*/, camera, frustum, noCullSettings, state, output, stats);
                        }
                        // Render collapsing leaf as new side.
                        EmitLeaf(hierarchy, clusterIndex, depth, newFade, false, camera, frustum, noCullSettings, state, output, stats);
                        // Final state for this frame is leaf once collapsed.
                        if (state && clusterIndex < state->nodeState.size())
                            state->nodeState[clusterIndex] = CLODSelectionState::DecisionLeaf;
                    }
                    return;
                }

                if (!wantRefine)
                {
                    if (state && clusterIndex < state->nodeState.size())
                        state->nodeState[clusterIndex] = CLODSelectionState::DecisionLeaf;
                    output.push_back({ clusterIndex, errFinite, Clamp01(inheritedFade), complementDither });
                    ++stats.selectedClusters;
                    return;
                }

                if (state && clusterIndex < state->nodeState.size())
                    state->nodeState[clusterIndex] = CLODSelectionState::DecisionRefined;
                ++stats.refinedNodes;
                for (uint32_t i = 0; i < cluster.childCount; ++i)
                {
                    const uint32_t childIndex = hierarchy.children[cluster.firstChild + i];
                    VisitImpl(hierarchy, childIndex, depth + 1, inheritedFade, complementDither, camera, frustum, settings, state, output, stats);
                }
            }
        };

        // ---------------------------------------------------------------------------
        // Renderer statistics
        // ---------------------------------------------------------------------------

        struct CLODStatistics
        {
            uint32_t totalClusters = 0;
            uint32_t visibleClusters = 0;
            uint32_t culledClusters = 0;

            uint64_t submittedIndices = 0;

            float maximumScreenSpaceError = 0.0f;

            void Reset()
            {
                totalClusters = 0;
                visibleClusters = 0;
                culledClusters = 0;
                submittedIndices = 0;
                maximumScreenSpaceError = 0.0f;
            }

            void Accumulate(
                const ClusterHierarchy& hierarchy,
                const std::vector<VisibleCluster>& visible)
            {
                Reset();

                totalClusters =
                    static_cast<uint32_t>(hierarchy.clusters.size());

                visibleClusters =
                    static_cast<uint32_t>(visible.size());

                culledClusters =
                    totalClusters > visibleClusters
                    ? totalClusters - visibleClusters
                    : 0;

                for (const VisibleCluster& item : visible)
                {
                    if (item.clusterIndex >= hierarchy.clusters.size())
                        continue;

                    const MeshCluster& cluster =
                        hierarchy.clusters[item.clusterIndex];

                    submittedIndices += cluster.indexCount;

                    maximumScreenSpaceError =
                        std::max(
                            maximumScreenSpaceError,
                            item.screenSpaceError);
                }
            }
        };

    } // namespace clod
} // namespace ob
#pragma once
