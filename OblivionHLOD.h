#pragma once

// ============================================================================
// OblivionHLOD.h
// OBLIVION - World-cell HLOD/proxy representation (Milestone 3 Stage 4 / M7)
//
// First Stage 4 slice:
//   - data structures for per-64m-cell world HLOD proxies
//   - CPU builder that generates a cheap proxy mesh from real cell instances
//     (trees/rocks) using existing 64m world cells and region coordinates
//   - bounded async builder/cache (worker thread, LRU byte budget, safe fallback)
//   - no renderer draw-path switch yet; existing terrain/vegetation paths remain
//     the source of truth until HLOD selection/render integration is wired
//
// Coordinate conventions:
//   - proxy vertices are in WORLD-LOCAL space (same frame as World/Instance px/py/pz)
//   - cell identity uses existing world cell indices (cz*chunks + cx)
//   - exact large-world placement is represented via WorldPosition cell origin
//   - mesh vertex layout matches OblivionWorld::MeshVertex (11 floats)
// ============================================================================

#include "OblivionWorld.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ob
{
    struct HLODAABB
    {
        float minX =  std::numeric_limits<float>::infinity();
        float minY =  std::numeric_limits<float>::infinity();
        float minZ =  std::numeric_limits<float>::infinity();
        float maxX = -std::numeric_limits<float>::infinity();
        float maxY = -std::numeric_limits<float>::infinity();
        float maxZ = -std::numeric_limits<float>::infinity();

        void Reset()
        {
            minX = minY = minZ =  std::numeric_limits<float>::infinity();
            maxX = maxY = maxZ = -std::numeric_limits<float>::infinity();
        }
        void Add(float x, float y, float z)
        {
            minX = std::min(minX, x); minY = std::min(minY, y); minZ = std::min(minZ, z);
            maxX = std::max(maxX, x); maxY = std::max(maxY, y); maxZ = std::max(maxZ, z);
        }
        bool Valid() const
        {
            return minX <= maxX && minY <= maxY && minZ <= maxZ &&
                std::isfinite(minX) && std::isfinite(minY) && std::isfinite(minZ) &&
                std::isfinite(maxX) && std::isfinite(maxY) && std::isfinite(maxZ);
        }
    };

    struct HLODProxyBuildSettings
    {
        uint32_t maxTreeInstances = 96;
        uint32_t maxRockInstances = 48;
        bool includeTrees = true;
        bool includeRocks = true;
        // When true, tree cross-quads are rotated by instance yaw. Rocks are
        // always oriented by yaw. Keeping this deterministic makes tests stable.
        bool applyYaw = true;
    };

    struct HLODCellProxyStats
    {
        uint32_t sourceTreeInstances = 0;
        uint32_t sourceRockInstances = 0;
        uint32_t usedTreeInstances = 0;
        uint32_t usedRockInstances = 0;
        uint32_t vertices = 0;
        uint32_t indices = 0;
        uint32_t triangles = 0;
        // Per-part index ranges (trees are appended first, then rocks).
        uint32_t treeFirstIndex = 0;
        uint32_t treeIndexCount = 0;
        uint32_t rockFirstIndex = 0;
        uint32_t rockIndexCount = 0;
        bool completeSourceCoverage = false; // true only when every source instance was represented
    };

    struct HLODCellProxyBuildResult
    {
        uint32_t cellIndex = (std::numeric_limits<uint32_t>::max)();
        int cellX = 0;
        int cellZ = 0;
        WorldPosition cellOrigin; // exact region+local origin of cell min corner
        bool hasCellOrigin = false;
        HLODAABB localBounds{};
        std::vector<MeshVertex> vertices;
        std::vector<uint32_t> indices;
        HLODCellProxyStats stats{};
        uint64_t buildMicroseconds = 0;
        bool ok = false;
        std::string error;

        void Clear()
        {
            cellIndex = (std::numeric_limits<uint32_t>::max)();
            cellX = 0;
            cellZ = 0;
            cellOrigin = WorldPosition{};
            hasCellOrigin = false;
            localBounds = HLODAABB{};
            vertices.clear();
            indices.clear();
            stats = HLODCellProxyStats{};
            buildMicroseconds = 0;
            ok = false;
            error.clear();
        }

        bool HasGeometry() const { return ok && !indices.empty() && !vertices.empty(); }
        bool HasTreeGeometry() const { return ok && stats.treeIndexCount > 0; }
        bool HasRockGeometry() const { return ok && stats.rockIndexCount > 0; }

        size_t ApproxBytes() const
        {
            return sizeof(*this) + vertices.capacity() * sizeof(MeshVertex) + indices.capacity() * sizeof(uint32_t) + error.capacity();
        }
    };

    namespace hlod_detail
    {
        inline void PushVertex(std::vector<MeshVertex>& out, HLODAABB& bounds,
            float px, float py, float pz,
            float nx, float ny, float nz,
            float cr, float cg, float cb,
            float tu, float tv)
        {
            MeshVertex v{};
            v.px = px; v.py = py; v.pz = pz;
            v.nx = nx; v.ny = ny; v.nz = nz;
            v.cr = cr; v.cg = cg; v.cb = cb;
            v.tu = tu; v.tv = tv;
            out.push_back(v);
            bounds.Add(px, py, pz);
        }

        inline void PushTriangle(std::vector<uint32_t>& indices, uint32_t a, uint32_t b, uint32_t c)
        {
            indices.push_back(a);
            indices.push_back(b);
            indices.push_back(c);
        }

        inline void DecodeTint(uint32_t tint, float& r, float& g, float& b)
        {
            r = static_cast<float>((tint >> 0) & 0xFFu) / 255.0f;
            g = static_cast<float>((tint >> 8) & 0xFFu) / 255.0f;
            b = static_cast<float>((tint >> 16) & 0xFFu) / 255.0f;
        }

        inline void RotateYaw(float x, float z, float yaw, float& outX, float& outZ)
        {
            const float c = std::cos(yaw);
            const float s = std::sin(yaw);
            outX = x * c - z * s;
            outZ = x * s + z * c;
        }

        inline void Normalize3(float& x, float& y, float& z)
        {
            const float lenSq = x * x + y * y + z * z;
            if (lenSq > 1e-20f && std::isfinite(lenSq))
            {
                const float inv = 1.0f / std::sqrt(lenSq);
                x *= inv; y *= inv; z *= inv;
                return;
            }
            x = 0.0f; y = 1.0f; z = 0.0f;
        }

        // Cheap tree proxy: two crossed vertical quads (4 triangles).
        // Preserves a distant tree silhouette with very low triangle cost.
        inline void AppendTreeProxy(const Instance& inst, bool applyYaw,
            std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, HLODAABB& bounds)
        {
            float tintR = 1.0f, tintG = 1.0f, tintB = 1.0f;
            DecodeTint(inst.tint, tintR, tintG, tintB);
            const float trunkR = 0.35f * tintR;
            const float trunkG = 0.24f * tintG;
            const float trunkB = 0.16f * tintB;
            const float leafR = 0.18f * tintR;
            const float leafG = 0.42f * tintG;
            const float leafB = 0.18f * tintB;

            const float s = (std::max)(0.05f, inst.scale);
            const float halfW = 1.15f * s;
            const float topH = 8.8f * s;
            const float yaw = applyYaw ? inst.yaw : 0.0f;

            const float dirs[2][2] = { { 1.0f, 0.0f }, { 0.0f, 1.0f } };
            for (int d = 0; d < 2; ++d)
            {
                float dx = dirs[d][0];
                float dz = dirs[d][1];
                float rx = dx, rz = dz;
                if (applyYaw)
                    RotateYaw(dx, dz, yaw, rx, rz);

                float nx = -rz;
                float ny = 0.0f;
                float nz = rx;
                Normalize3(nx, ny, nz);

                const uint32_t base = static_cast<uint32_t>(vertices.size());
                const float x0 = inst.px - rx * halfW;
                const float z0 = inst.pz - rz * halfW;
                const float x1 = inst.px + rx * halfW;
                const float z1 = inst.pz + rz * halfW;
                const float y0 = inst.py;
                const float y1 = inst.py + topH;

                PushVertex(vertices, bounds, x0, y0, z0, nx, ny, nz, trunkR, trunkG, trunkB, 0.0f, 1.0f);
                PushVertex(vertices, bounds, x1, y0, z1, nx, ny, nz, trunkR, trunkG, trunkB, 1.0f, 1.0f);
                PushVertex(vertices, bounds, x1, y1, z1, nx, ny, nz, leafR,  leafG,  leafB,  1.0f, 0.0f);
                PushVertex(vertices, bounds, x0, y1, z0, nx, ny, nz, leafR,  leafG,  leafB,  0.0f, 0.0f);
                // Double-sided so proxy remains visible regardless of winding/view.
                PushTriangle(indices, base + 0, base + 1, base + 2);
                PushTriangle(indices, base + 0, base + 2, base + 3);
                PushTriangle(indices, base + 0, base + 2, base + 1);
                PushTriangle(indices, base + 0, base + 3, base + 2);
            }
        }

        // Cheap rock proxy: yaw-rotated box (12 triangles).
        inline void AppendRockProxy(const Instance& inst, bool applyYaw,
            std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, HLODAABB& bounds)
        {
            float tintR = 1.0f, tintG = 1.0f, tintB = 1.0f;
            DecodeTint(inst.tint, tintR, tintG, tintB);
            const float r = 0.42f * tintR;
            const float g = 0.41f * tintG;
            const float b = 0.39f * tintB;
            const float s = (std::max)(0.05f, inst.scale);
            const float hx = 1.15f * s;
            const float hy = 0.65f * s;
            const float hz = 1.0f * s;
            const float yaw = applyYaw ? inst.yaw : 0.0f;

            struct P { float x, y, z; };
            const P corners[8] = {
                { -hx, 0.0f, -hz }, { +hx, 0.0f, -hz }, { +hx, 0.0f, +hz }, { -hx, 0.0f, +hz },
                { -hx, hy * 2.0f, -hz }, { +hx, hy * 2.0f, -hz }, { +hx, hy * 2.0f, +hz }, { -hx, hy * 2.0f, +hz }
            };

            auto emitFace = [&](int i0, int i1, int i2, int i3, float nx, float ny, float nz)
            {
                float rnx = nx, rnz = nz;
                if (applyYaw)
                    RotateYaw(nx, nz, yaw, rnx, rnz);
                const uint32_t base = static_cast<uint32_t>(vertices.size());
                const int ids[4] = { i0, i1, i2, i3 };
                const float uvs[4][2] = { {0,1},{1,1},{1,0},{0,0} };
                for (int k = 0; k < 4; ++k)
                {
                    const P& c = corners[ids[k]];
                    float px = c.x, pz = c.z;
                    if (applyYaw)
                        RotateYaw(c.x, c.z, yaw, px, pz);
                    PushVertex(vertices, bounds,
                        inst.px + px, inst.py + c.y, inst.pz + pz,
                        rnx, ny, rnz, r, g, b, uvs[k][0], uvs[k][1]);
                }
                PushTriangle(indices, base + 0, base + 1, base + 2);
                PushTriangle(indices, base + 0, base + 2, base + 3);
            };

            emitFace(4, 5, 6, 7, 0.0f, 1.0f, 0.0f);
            emitFace(3, 2, 1, 0, 0.0f, -1.0f, 0.0f);
            emitFace(1, 2, 6, 5, 1.0f, 0.0f, 0.0f);
            emitFace(0, 4, 7, 3, -1.0f, 0.0f, 0.0f);
            emitFace(2, 3, 7, 6, 0.0f, 0.0f, 1.0f);
            emitFace(0, 1, 5, 4, 0.0f, 0.0f, -1.0f);
        }
    }

    // Build a cheap HLOD proxy mesh for one 64m world cell.
    // - Reads real per-cell instance ranges from World metadata/backing.
    // - Produces deterministic geometry in world-local coordinates.
    // - Integrated with existing world cell indexing and region cell origins.
    // - Safe fallback: returns ok=false with error when data is unavailable.
    inline HLODCellProxyBuildResult BuildWorldCellHLODProxy(
        const World& world,
        uint32_t cellIndex,
        const HLODProxyBuildSettings& settings = {})
    {
        HLODCellProxyBuildResult result;
        result.cellIndex = cellIndex;
        const auto t0 = std::chrono::high_resolution_clock::now();

        const int chunks = world.hf.chunks;
        const int quads = world.hf.quads;
        const float cellSize = world.hf.cell;
        if (chunks <= 0 || quads <= 0 || !(cellSize > 0.0f) || !std::isfinite(cellSize))
        {
            result.error = "Invalid world grid for HLOD build";
            return result;
        }

        const size_t expectedCells = static_cast<size_t>(chunks) * static_cast<size_t>(chunks);
        if (cellIndex >= expectedCells)
        {
            result.error = "HLOD cell index out of range";
            return result;
        }

        result.cellX = static_cast<int>(cellIndex % static_cast<uint32_t>(chunks));
        result.cellZ = static_cast<int>(cellIndex / static_cast<uint32_t>(chunks));
        result.hasCellOrigin = world.TryGetWorldCellOrigin(result.cellX, result.cellZ, result.cellOrigin);
        if (!result.hasCellOrigin)
        {
            result.error = "Could not resolve world cell origin for HLOD build";
            return result;
        }

        WorldCellMetadata metadata{};
        if (!world.TryGetCellMetadata(cellIndex, metadata))
        {
            // Request was queued by TryGetCellMetadata when backing exists; caller may retry.
            result.error = world.cellMetadata ? "World cell metadata not resident yet" : "World cell metadata unavailable";
            return result;
        }

        std::vector<Instance> treeInstances;
        std::vector<Instance> rockInstances;
        std::string readError;
        if (settings.includeTrees && metadata.trees.count > 0)
        {
            if (!world.trees.ReadInstances(metadata.trees, treeInstances, &readError))
            {
                result.error = "Failed reading tree instances for HLOD: " + readError;
                return result;
            }
        }
        if (settings.includeRocks && metadata.rocks.count > 0)
        {
            readError.clear();
            if (!world.rocks.ReadInstances(metadata.rocks, rockInstances, &readError))
            {
                result.error = "Failed reading rock instances for HLOD: " + readError;
                return result;
            }
        }

        result.stats.sourceTreeInstances = static_cast<uint32_t>((std::min<size_t>)(treeInstances.size(),
            static_cast<size_t>((std::numeric_limits<uint32_t>::max)())));
        result.stats.sourceRockInstances = static_cast<uint32_t>((std::min<size_t>)(rockInstances.size(),
            static_cast<size_t>((std::numeric_limits<uint32_t>::max)())));

        const uint32_t treeCount = (std::min<uint32_t>)(result.stats.sourceTreeInstances, settings.maxTreeInstances);
        const uint32_t rockCount = (std::min<uint32_t>)(result.stats.sourceRockInstances, settings.maxRockInstances);

        HLODAABB bounds;
        result.vertices.clear();
        result.indices.clear();
        result.vertices.reserve(static_cast<size_t>(treeCount) * 16 + static_cast<size_t>(rockCount) * 24);
        result.indices.reserve(static_cast<size_t>(treeCount) * 24 + static_cast<size_t>(rockCount) * 36);

        result.stats.treeFirstIndex = static_cast<uint32_t>(result.indices.size());
        for (uint32_t i = 0; i < treeCount; ++i)
        {
            hlod_detail::AppendTreeProxy(treeInstances[i], settings.applyYaw, result.vertices, result.indices, bounds);
            ++result.stats.usedTreeInstances;
        }
        result.stats.treeIndexCount = static_cast<uint32_t>(result.indices.size()) - result.stats.treeFirstIndex;

        result.stats.rockFirstIndex = static_cast<uint32_t>(result.indices.size());
        for (uint32_t i = 0; i < rockCount; ++i)
        {
            hlod_detail::AppendRockProxy(rockInstances[i], settings.applyYaw, result.vertices, result.indices, bounds);
            ++result.stats.usedRockInstances;
        }
        result.stats.rockIndexCount = static_cast<uint32_t>(result.indices.size()) - result.stats.rockFirstIndex;

        // A cell can be legitimately empty (no vegetation). Keep a valid empty proxy
        // with the terrain bounds so callers can distinguish "built empty" from "missing".
        if (bounds.Valid())
        {
            result.localBounds = bounds;
        }
        else
        {
            const float x0 = static_cast<float>(result.cellX) * static_cast<float>(quads) * cellSize;
            const float z0 = static_cast<float>(result.cellZ) * static_cast<float>(quads) * cellSize;
            const float x1 = x0 + static_cast<float>(quads) * cellSize;
            const float z1 = z0 + static_cast<float>(quads) * cellSize;
            result.localBounds = HLODAABB{};
            result.localBounds.Add(x0, metadata.terrainBounds.minY, z0);
            result.localBounds.Add(x1, metadata.terrainBounds.maxY, z1);
        }

        result.stats.vertices = static_cast<uint32_t>(result.vertices.size());
        result.stats.indices = static_cast<uint32_t>(result.indices.size());
        result.stats.triangles = result.stats.indices / 3;
        result.stats.completeSourceCoverage =
            result.stats.usedTreeInstances == result.stats.sourceTreeInstances &&
            result.stats.usedRockInstances == result.stats.sourceRockInstances;
        result.ok = true;
        const auto t1 = std::chrono::high_resolution_clock::now();
        result.buildMicroseconds = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        return result;
    }

    // Bounded async HLOD proxy cache. Builds are performed on a worker thread.
    // This is integrated with existing 64m world-cell indexing and World data
    // (metadata backing + instance backing). Safe fallback: missing/failed proxy
    // is reported by TryGet/Build status and caller keeps existing path.
    class WorldHLODProxyCache
    {
    public:
        struct Stats
        {
            uint32_t resident = 0;
            uint32_t pending = 0;
            uint64_t residentBytes = 0;
            uint64_t budgetBytes = 0;
            uint64_t builds = 0;
            uint64_t buildFailures = 0;
            uint64_t evictions = 0;
            uint64_t requests = 0;
        };

        WorldHLODProxyCache() = default;
        ~WorldHLODProxyCache() { Shutdown(); }

        WorldHLODProxyCache(const WorldHLODProxyCache&) = delete;
        WorldHLODProxyCache& operator=(const WorldHLODProxyCache&) = delete;

        void Initialize(const World* world,
            uint64_t budgetBytes = 32ull * 1024ull * 1024ull,
            HLODProxyBuildSettings settings = {})
        {
            Shutdown();
            std::lock_guard<std::mutex> lock(m_mutex);
            m_world = world;
            m_budgetBytes = (std::max<uint64_t>)(budgetBytes, 256ull * 1024ull);
            m_settings = settings;
            m_stop = false;
            m_builds = 0;
            m_buildFailures = 0;
            m_evictions = 0;
            m_requests = 0;
            m_useClock = 0;
            m_cache.clear();
            m_pending.clear();
            m_queue.clear();
            m_worker = std::thread([this]() { WorkerMain(); });
        }

        void Shutdown()
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_worker.joinable() && m_stop)
                    return;
                m_stop = true;
            }
            m_cv.notify_all();
            if (m_worker.joinable())
                m_worker.join();
            std::lock_guard<std::mutex> lock(m_mutex);
            m_queue.clear();
            m_pending.clear();
            m_cache.clear();
            m_world = nullptr;
        }

        void SetBudgetBytes(uint64_t budgetBytes)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_budgetBytes = (std::max<uint64_t>)(budgetBytes, 256ull * 1024ull);
            EvictLocked();
        }

        void Request(uint32_t cellIndex, double priority = 0.0)
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_stop || !m_world) return;
                ++m_requests;
                auto it = m_cache.find(cellIndex);
                if (it != m_cache.end())
                {
                    it->second.lastUse = ++m_useClock;
                    return;
                }
                if (m_pending.find(cellIndex) != m_pending.end())
                    return;
                m_pending.insert(cellIndex);
                m_queue.push_back(Req{ cellIndex, priority });
            }
            m_cv.notify_one();
        }

        bool TryGet(uint32_t cellIndex, HLODCellProxyBuildResult& out)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto it = m_cache.find(cellIndex);
            if (it == m_cache.end())
                return false;
            it->second.lastUse = ++m_useClock;
            out = it->second.result;
            return true;
        }

        // Lightweight selection read: copies metadata/stats/bounds/origin but NOT vertex/index payload.
        // Use this for per-frame selection; fetch full geometry only when queuing a GPU upload.
        bool TryGetProxyInfo(uint32_t cellIndex, HLODCellProxyBuildResult& out)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto it = m_cache.find(cellIndex);
            if (it == m_cache.end())
                return false;
            it->second.lastUse = ++m_useClock;
            const auto& src = it->second.result;
            out.Clear();
            out.cellIndex = src.cellIndex;
            out.cellX = src.cellX;
            out.cellZ = src.cellZ;
            out.cellOrigin = src.cellOrigin;
            out.hasCellOrigin = src.hasCellOrigin;
            out.localBounds = src.localBounds;
            out.stats = src.stats;
            out.buildMicroseconds = src.buildMicroseconds;
            out.ok = src.ok;
            // Intentionally omit vertices/indices/error string to avoid per-frame heap copies.
            return true;
        }

        bool Contains(uint32_t cellIndex) const
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            return m_cache.find(cellIndex) != m_cache.end();
        }

        Stats GetStats() const
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            Stats s;
            s.resident = static_cast<uint32_t>((std::min<size_t>)(m_cache.size(), (std::numeric_limits<uint32_t>::max)()));
            s.pending = static_cast<uint32_t>((std::min<size_t>)(m_pending.size(), (std::numeric_limits<uint32_t>::max)()));
            s.residentBytes = m_residentBytes;
            s.budgetBytes = m_budgetBytes;
            s.builds = m_builds;
            s.buildFailures = m_buildFailures;
            s.evictions = m_evictions;
            s.requests = m_requests;
            return s;
        }

    private:
        struct Req { uint32_t cellIndex = 0; double priority = 0.0; };
        struct Entry { HLODCellProxyBuildResult result; uint64_t lastUse = 0; size_t bytes = 0; };

        void EvictLocked()
        {
            while (m_residentBytes > m_budgetBytes && !m_cache.empty())
            {
                auto victim = m_cache.begin();
                for (auto it = m_cache.begin(); it != m_cache.end(); ++it)
                {
                    if (it->second.lastUse < victim->second.lastUse)
                        victim = it;
                }
                m_residentBytes -= (std::min)(m_residentBytes, static_cast<uint64_t>(victim->second.bytes));
                m_cache.erase(victim);
                ++m_evictions;
            }
        }

        void WorkerMain()
        {
            for (;;)
            {
                Req req;
                const World* world = nullptr;
                HLODProxyBuildSettings settings;
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    m_cv.wait(lock, [&]() { return m_stop || !m_queue.empty(); });
                    if (m_stop)
                        return;
                    // Pick highest-priority request (small queue; linear scan is fine).
                    size_t best = 0;
                    for (size_t i = 1; i < m_queue.size(); ++i)
                    {
                        if (m_queue[i].priority > m_queue[best].priority)
                            best = i;
                    }
                    req = m_queue[best];
                    m_queue.erase(m_queue.begin() + static_cast<std::ptrdiff_t>(best));
                    world = m_world;
                    settings = m_settings;
                }

                if (!world)
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_pending.erase(req.cellIndex);
                    continue;
                }

                HLODCellProxyBuildResult built = BuildWorldCellHLODProxy(*world, req.cellIndex, settings);

                std::lock_guard<std::mutex> lock(m_mutex);
                m_pending.erase(req.cellIndex);
                if (m_stop)
                    return;
                if (!built.ok)
                {
                    ++m_buildFailures;
                    // Safe fallback: do not cache failure; caller can request again when
                    // metadata becomes resident. Existing render path remains unchanged.
                    continue;
                }
                ++m_builds;
                Entry e;
                e.result = std::move(built);
                e.bytes = e.result.ApproxBytes();
                e.lastUse = ++m_useClock;
                auto existing = m_cache.find(req.cellIndex);
                if (existing != m_cache.end())
                {
                    m_residentBytes -= (std::min)(m_residentBytes, static_cast<uint64_t>(existing->second.bytes));
                    existing->second = std::move(e);
                }
                else
                {
                    m_cache.emplace(req.cellIndex, std::move(e));
                }
                m_residentBytes += m_cache[req.cellIndex].bytes;
                EvictLocked();
            }
        }

        mutable std::mutex m_mutex;
        std::condition_variable m_cv;
        std::thread m_worker;
        std::deque<Req> m_queue;
        std::unordered_map<uint32_t, Entry> m_cache;
        std::unordered_set<uint32_t> m_pending;
        const World* m_world = nullptr;
        HLODProxyBuildSettings m_settings{};
        uint64_t m_budgetBytes = 32ull * 1024ull * 1024ull;
        uint64_t m_residentBytes = 0;
        uint64_t m_useClock = 0;
        uint64_t m_builds = 0;
        uint64_t m_buildFailures = 0;
        uint64_t m_evictions = 0;
        uint64_t m_requests = 0;
        bool m_stop = true;
    };
}

