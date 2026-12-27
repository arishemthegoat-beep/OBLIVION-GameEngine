// ============================================================================
//  OblivionWorld.h - CPU side of the OBLIVION open-world renderer
//
//  Implements the "render only what matters" ideas of the architecture notes:
//    * world partitioning   - the world is a grid of 64 m cells
//    * frustum culling      - cells outside the camera frustum are never drawn
//    * instancing           - every tree / rock is one 32-byte record in a GPU buffer
//    * distance based LOD   - each visible cell picks a detailed, medium or cheap mesh
//    * heightmap terrain    - one shared grid mesh, heights come from a texture
//
//  NOT implemented here (later roadmap stages): clustered / virtual geometry,
//  voxel distant vegetation, instance-less proxies, hybrid GI.
//  No Windows / DirectX headers: everything in this file can be unit-tested anywhere.
// ============================================================================
#pragma once
#include "OblivionMath.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <thread>
#include <vector>
#include <algorithm>
#include <limits>
#include <cmath>
#include <cfloat>
#include <cstddef>
#include <utility>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <stdexcept>
#include <unordered_set>
#include <unordered_map>
#include <queue>
#include <iterator>
namespace ob
{
    // ----------------------------------------------------------------------------
    //  Random numbers and noise
    // ----------------------------------------------------------------------------
    struct Rng
    {
        uint32_t s;
        explicit Rng(uint32_t seed = 1u) : s(seed ? seed : 1u) {}
        uint32_t Next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }   // xorshift32
        float Float() { return (float)(Next() >> 8) * (1.0f / 16777216.0f); }    // [0,1)
        float Range(float a, float b) { return a + (b - a) * Float(); }
    };

    inline uint32_t HashU(uint32_t x, uint32_t y, uint32_t seed)
    {
        uint32_t h = x * 374761393u + y * 668265263u + seed * 2246822519u + 0x9E3779B9u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return h ^ (h >> 16);
    }

    // Smooth value noise in [0,1)
    inline float Noise2(float x, float y, uint32_t seed)
    {
        const float fx = std::floor(x), fy = std::floor(y);
        const int ix = (int)fx, iy = (int)fy;
        float tx = x - fx, ty = y - fy;
        tx = tx * tx * (3.0f - 2.0f * tx);
        ty = ty * ty * (3.0f - 2.0f * ty);
        auto v = [&](int a, int b) { return (float)(HashU((uint32_t)a, (uint32_t)b, seed) >> 8) * (1.0f / 16777216.0f); };
        const float a = v(ix, iy), b = v(ix + 1, iy), c = v(ix, iy + 1), d = v(ix + 1, iy + 1);
        return a + (b - a) * tx + (c - a) * ty + (a - b - c + d) * tx * ty;
    }

    // Fractal noise in [0,1)
    inline float Fbm(float x, float y, uint32_t seed, int octaves)
    {
        float sum = 0.0f, amp = 1.0f, norm = 0.0f;
        for (int i = 0; i < octaves; ++i)
        {
            sum += amp * Noise2(x, y, seed + (uint32_t)i * 101u);
            norm += amp;
            amp *= 0.5f;
            x *= 2.0f; y *= 2.0f;
        }
        return sum / norm;
    }

    template <class F>
    inline void ParallelFor(int count, F&& f)
    {
        if (count <= 0) return;
        unsigned t = std::thread::hardware_concurrency();
        if (t == 0) t = 4;
        if ((int)t > count) t = (unsigned)count;
        if (t <= 1) { for (int i = 0; i < count; ++i) f(i); return; }
        std::atomic<int> next(0);
        std::vector<std::thread> pool;
        pool.reserve(t);
        for (unsigned k = 0; k < t; ++k)
            pool.emplace_back([&]() {
            for (;;)
            {
                const int i = next.fetch_add(1);
                if (i >= count) break;
                f(i);
            }
                });
        for (auto& th : pool) th.join();
    }

    // ----------------------------------------------------------------------------
    //  Height field (16-bit, also uploaded to the GPU as an R16_UNORM texture)
    // ----------------------------------------------------------------------------
    // Terrain samples live in a temporary backing file once world generation is
    // complete. Height queries use a small, fixed-size LRU tile cache, so CPU
    // residency stays bounded even when the map is very large.
    struct WorldHeightBackingFile
    {
        static constexpr int kTileSize = 64;
        static constexpr size_t kCacheTileCount = 8;
        static constexpr size_t kSamplesPerTile = static_cast<size_t>(kTileSize) * kTileSize;

        struct CacheTile
        {
            int tileX = -1, tileZ = -1;
            uint64_t lastUse = 0;
            bool valid = false;
            std::array<uint16_t, kSamplesPerTile> samples{};
        };

        std::filesystem::path path;
        uint64_t bytes = 0;
        uint64_t sampleCount = 0;
        int samplesPerSide = 0;
        struct TileRequest
        {
            int tileX = 0;
            int tileZ = 0;
            float priority = 0.0f;
        };
        mutable std::mutex cacheMutex;
        mutable std::mutex fileMutex;
        mutable std::ifstream input;
        mutable std::array<CacheTile, kCacheTileCount> cache{};
        mutable uint64_t useClock = 0;
        mutable std::condition_variable cacheChanged;
        mutable std::deque<TileRequest> pendingTiles;
        mutable std::unordered_set<uint64_t> pendingTileKeys;
        mutable bool activeTile = false;
        mutable uint64_t activeTileKey = 0;
        mutable bool workerStarted = false;
        mutable bool stopping = false;
        mutable std::thread worker;
        static constexpr size_t kMaxPendingTileRequests = 64;

        static uint64_t TileKey(int tileX, int tileZ)
        {
            return (static_cast<uint64_t>(static_cast<uint32_t>(tileZ)) << 32) |
                static_cast<uint32_t>(tileX);
        }

        ~WorldHeightBackingFile()
        {
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                stopping = true;
            }
            cacheChanged.notify_all();
            if (worker.joinable()) worker.join();
            {
                std::lock_guard<std::mutex> lock(fileMutex);
                if (input.is_open()) input.close();
            }
            std::error_code ignored;
            if (!path.empty()) std::filesystem::remove(path, ignored);
        }

        uint64_t CachedBytes() const
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            const uint64_t count = static_cast<uint64_t>(std::count_if(
                cache.begin(), cache.end(), [](const CacheTile& tile) { return tile.valid; }));
            return count * kSamplesPerTile * sizeof(uint16_t);
        }

        uint64_t PendingTileCount() const
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            return static_cast<uint64_t>(pendingTileKeys.size());
        }

        bool IsTileCachedLocked(int tileX, int tileZ) const
        {
            for (const CacheTile& tile : cache)
                if (tile.valid && tile.tileX == tileX && tile.tileZ == tileZ) return true;
            return false;
        }

        bool TouchTileLocked(int tileX, int tileZ) const
        {
            for (CacheTile& tile : cache)
            {
                if (tile.valid && tile.tileX == tileX && tile.tileZ == tileZ)
                {
                    tile.lastUse = ++useClock;
                    return true;
                }
            }
            return false;
        }

        bool ReadTileFromFile(int tileX, int tileZ, CacheTile& loaded) const
        {
            if (tileX < 0 || tileZ < 0) return false;
            loaded.tileX = tileX;
            loaded.tileZ = tileZ;
            const int startX = tileX * kTileSize;
            const int startZ = tileZ * kTileSize;
            const int width = std::min(kTileSize, samplesPerSide - startX);
            const int height = std::min(kTileSize, samplesPerSide - startZ);
            if (width <= 0 || height <= 0 ||
                bytes != sampleCount * sizeof(uint16_t)) return false;
            std::lock_guard<std::mutex> fileLock(fileMutex);
            if (!input.is_open()) input.open(path, std::ios::binary | std::ios::in);
            if (!input) return false;

            for (int row = 0; row < height; ++row)
            {
                const uint64_t sampleOffset = static_cast<uint64_t>(startZ + row) *
                    static_cast<uint64_t>(samplesPerSide) + static_cast<uint64_t>(startX);
                const uint64_t byteOffset = sampleOffset * sizeof(uint16_t);
                const uint64_t rowBytes = static_cast<uint64_t>(width) * sizeof(uint16_t);
                if (byteOffset > static_cast<uint64_t>((std::numeric_limits<std::streamoff>::max)()) ||
                    rowBytes > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
                    return false;
                input.clear();
                input.seekg(static_cast<std::streamoff>(byteOffset), std::ios::beg);
                if (!input) return false;
                input.read(reinterpret_cast<char*>(loaded.samples.data() +
                    static_cast<size_t>(row) * kTileSize), static_cast<std::streamsize>(rowBytes));
                if (input.gcount() != static_cast<std::streamsize>(rowBytes)) return false;
            }
            loaded.valid = true;
            return true;
        }

        void InsertTileLocked(CacheTile loaded) const
        {
            if (!loaded.valid || TouchTileLocked(loaded.tileX, loaded.tileZ)) return;
            size_t victimIndex = 0;
            for (size_t i = 0; i < cache.size(); ++i)
            {
                if (!cache[i].valid) { victimIndex = i; break; }
                if (cache[i].lastUse < cache[victimIndex].lastUse) victimIndex = i;
            }
            loaded.lastUse = ++useClock;
            cache[victimIndex] = std::move(loaded);
        }

        bool LoadTileLocked(int tileX, int tileZ) const
        {
            if (IsTileCachedLocked(tileX, tileZ)) return true;
            CacheTile loaded;
            if (!ReadTileFromFile(tileX, tileZ, loaded)) return false;
            InsertTileLocked(std::move(loaded));
            return IsTileCachedLocked(tileX, tileZ);
        }

        void WorkerLoop() const
        {
            for (;;)
            {
                TileRequest tile;
                uint64_t key = 0;
                {
                    std::unique_lock<std::mutex> lock(cacheMutex);
                    cacheChanged.wait(lock, [&]() { return stopping || !pendingTiles.empty(); });
                    if (stopping)
                    {
                        pendingTiles.clear();
                        pendingTileKeys.clear();
                        activeTile = false;
                        cacheChanged.notify_all();
                        return;
                    }
                    tile = pendingTiles.front();
                    pendingTiles.pop_front();
                    key = TileKey(tile.tileX, tile.tileZ);
                    activeTile = true;
                    activeTileKey = key;
                }

                CacheTile loaded;
                const bool loadSucceeded = ReadTileFromFile(tile.tileX, tile.tileZ, loaded);
                {
                    std::lock_guard<std::mutex> lock(cacheMutex);
                    if (loadSucceeded && !stopping)
                        InsertTileLocked(std::move(loaded));
                    pendingTileKeys.erase(key);
                    activeTile = false;
                    activeTileKey = 0;
                }
                cacheChanged.notify_all();
            }
        }

        bool RequestTile(int tileX, int tileZ, float priority = 0.0f) const
        {
            if (samplesPerSide <= 0 || tileX < 0 || tileZ < 0 ||
                tileX * static_cast<int64_t>(kTileSize) >= samplesPerSide ||
                tileZ * static_cast<int64_t>(kTileSize) >= samplesPerSide) return false;
            if (!std::isfinite(priority)) priority = (std::numeric_limits<float>::max)();
            const uint64_t key = TileKey(tileX, tileZ);
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                if (stopping) return false;
                if (TouchTileLocked(tileX, tileZ)) return true;
                if (pendingTileKeys.count(key))
                {
                    for (TileRequest& queued : pendingTiles)
                    {
                        if (queued.tileX == tileX && queued.tileZ == tileZ)
                        {
                            queued.priority = std::min(queued.priority, priority);
                            std::stable_sort(pendingTiles.begin(), pendingTiles.end(),
                                [](const TileRequest& a, const TileRequest& b)
                                {
                                    return a.priority < b.priority;
                                });
                            break;
                        }
                    }
                    return true;
                }
                if (!workerStarted)
                {
                    try
                    {
                        worker = std::thread([this]() { WorkerLoop(); });
                        workerStarted = true;
                    }
                    catch (...) { return false; }
                }

                if (pendingTiles.size() >= kMaxPendingTileRequests)
                {
                    auto worst = std::max_element(pendingTiles.begin(), pendingTiles.end(),
                        [](const TileRequest& a, const TileRequest& b)
                        {
                            return a.priority < b.priority;
                        });
                    if (worst == pendingTiles.end() || priority >= worst->priority)
                        return false;
                    pendingTileKeys.erase(TileKey(worst->tileX, worst->tileZ));
                    pendingTiles.erase(worst);
                }

                pendingTileKeys.insert(key);
                TileRequest request{ tileX, tileZ, priority };
                const auto insertAt = std::lower_bound(pendingTiles.begin(), pendingTiles.end(), request,
                    [](const TileRequest& a, const TileRequest& b)
                    {
                        return a.priority < b.priority;
                    });
                pendingTiles.insert(insertAt, request);
            }
            cacheChanged.notify_one();
            return true;
        }

        bool ReplacePendingTileRequests(const std::vector<TileRequest>& requests) const
        {
            bool hasQueuedRequests = false;
            {
                std::lock_guard<std::mutex> lock(cacheMutex);
                if (stopping) return false;

                // A read already in progress cannot be cancelled safely. Keep
                // its key until it finishes, but replace all queued work with
                // the camera's latest window so stale travel requests drain.
                pendingTiles.clear();
                pendingTileKeys.clear();
                if (activeTile)
                    pendingTileKeys.insert(activeTileKey);

                for (const TileRequest& requested : requests)
                {
                    const int tileX = requested.tileX;
                    const int tileZ = requested.tileZ;
                    const float priority = std::isfinite(requested.priority)
                        ? requested.priority : (std::numeric_limits<float>::max)();
                    if (tileX < 0 || tileZ < 0 ||
                        tileX * static_cast<int64_t>(kTileSize) >= samplesPerSide ||
                        tileZ * static_cast<int64_t>(kTileSize) >= samplesPerSide)
                        continue;
                    if (TouchTileLocked(tileX, tileZ)) continue;

                    const uint64_t key = TileKey(tileX, tileZ);
                    if (!pendingTileKeys.insert(key).second)
                    {
                        for (TileRequest& queued : pendingTiles)
                        {
                            if (queued.tileX == tileX && queued.tileZ == tileZ)
                                queued.priority = std::min(queued.priority, priority);
                        }
                        continue;
                    }

                    if (pendingTiles.size() >= kMaxPendingTileRequests)
                    {
                        pendingTileKeys.erase(key);
                        continue;
                    }
                    pendingTiles.push_back({ tileX, tileZ, priority });
                }
                std::stable_sort(pendingTiles.begin(), pendingTiles.end(),
                    [](const TileRequest& a, const TileRequest& b)
                    {
                        return a.priority < b.priority;
                    });

                if (!pendingTiles.empty() && !workerStarted)
                {
                    try
                    {
                        worker = std::thread([this]() { WorkerLoop(); });
                        workerStarted = true;
                    }
                    catch (...)
                    {
                        for (const TileRequest& tile : pendingTiles)
                            pendingTileKeys.erase(TileKey(tile.tileX, tile.tileZ));
                        pendingTiles.clear();
                        return false;
                    }
                }
                hasQueuedRequests = !pendingTiles.empty();
            }
            if (hasQueuedRequests) cacheChanged.notify_one();
            return true;
        }

        bool RequestSampleTile(int x, int z, float priority = 0.0f) const
        {
            if (x < 0 || z < 0 || x >= samplesPerSide || z >= samplesPerSide) return false;
            return RequestTile(x / kTileSize, z / kTileSize, priority);
        }

        bool WaitForSampleTile(int x, int z, std::chrono::milliseconds timeout) const
        {
            if (x < 0 || z < 0 || x >= samplesPerSide || z >= samplesPerSide) return false;
            const int tileX = x / kTileSize;
            const int tileZ = z / kTileSize;
            const uint64_t key = TileKey(tileX, tileZ);
            std::unique_lock<std::mutex> lock(cacheMutex);
            cacheChanged.wait_for(lock, timeout, [&]() {
                return stopping || IsTileCachedLocked(tileX, tileZ) || pendingTileKeys.count(key) == 0;
                });
            return IsTileCachedLocked(tileX, tileZ);
        }

        bool ReadSample(int x, int z, uint16_t& value) const
        {
            if (samplesPerSide <= 0 || x < 0 || z < 0 || x >= samplesPerSide || z >= samplesPerSide)
                return false;

            const int tileX = x / kTileSize;
            const int tileZ = z / kTileSize;
            const int localX = x % kTileSize;
            const int localZ = z % kTileSize;
            std::lock_guard<std::mutex> lock(cacheMutex);

            if (!IsTileCachedLocked(tileX, tileZ) && !LoadTileLocked(tileX, tileZ))
                return false;
            for (CacheTile& tile : cache)
            {
                if (tile.valid && tile.tileX == tileX && tile.tileZ == tileZ)
                {
                    tile.lastUse = ++useClock;
                    value = tile.samples[static_cast<size_t>(localZ) * kTileSize + localX];
                    return true;
                }
            }
            return false;
        }

        // Non-blocking sample read for render/main-thread queries. Never performs file IO.
        // Returns false when the tile is not resident; caller may request async prefetch.
        bool TryReadSampleCached(int x, int z, uint16_t& value) const
        {
            if (samplesPerSide <= 0 || x < 0 || z < 0 || x >= samplesPerSide || z >= samplesPerSide)
                return false;

            const int tileX = x / kTileSize;
            const int tileZ = z / kTileSize;
            const int localX = x % kTileSize;
            const int localZ = z % kTileSize;
            std::lock_guard<std::mutex> lock(cacheMutex);
            for (CacheTile& tile : cache)
            {
                if (tile.valid && tile.tileX == tileX && tile.tileZ == tileZ)
                {
                    tile.lastUse = ++useClock;
                    value = tile.samples[static_cast<size_t>(localZ) * kTileSize + localX];
                    return true;
                }
            }
            return false;
        }

        bool CopyCachedTile(int tileX, int tileZ,
            std::array<uint16_t, kSamplesPerTile>& samples) const
        {
            if (tileX < 0 || tileZ < 0) return false;
            std::lock_guard<std::mutex> lock(cacheMutex);
            for (CacheTile& tile : cache)
            {
                if (tile.valid && tile.tileX == tileX && tile.tileZ == tileZ)
                {
                    tile.lastUse = ++useClock;
                    samples = tile.samples;
                    return true;
                }
            }
            return false;
        }

        bool ReadOverviewSamples(int outputSize, std::vector<uint16_t>& samples,
            std::string* error = nullptr) const
        {
            if (samplesPerSide <= 0 || outputSize <= 0 || outputSize > samplesPerSide ||
                sampleCount != static_cast<uint64_t>(samplesPerSide) * samplesPerSide ||
                bytes != sampleCount * sizeof(uint16_t))
            {
                if (error) *error = "Height-field overview dimensions are invalid";
                return false;
            }

            std::vector<uint16_t> overview(static_cast<size_t>(outputSize) * outputSize);
            std::vector<uint16_t> sourceRow(static_cast<size_t>(samplesPerSide));
            std::lock_guard<std::mutex> lock(fileMutex);
            if (!input.is_open()) input.open(path, std::ios::binary | std::ios::in);
            if (!input)
            {
                if (error) *error = "Could not open height-field backing file for overview";
                return false;
            }

            for (int outZ = 0; outZ < outputSize; ++outZ)
            {
                const int sourceZ = outputSize == 1 ? 0 : static_cast<int>(std::llround(
                    static_cast<double>(outZ) * (samplesPerSide - 1) / (outputSize - 1)));
                const uint64_t byteOffset = static_cast<uint64_t>(sourceZ) * samplesPerSide *
                    sizeof(uint16_t);
                input.clear();
                input.seekg(static_cast<std::streamoff>(byteOffset), std::ios::beg);
                if (!input)
                {
                    if (error) *error = "Could not seek to a height-field overview row";
                    return false;
                }
                const std::streamsize rowBytes = static_cast<std::streamsize>(
                    static_cast<uint64_t>(samplesPerSide) * sizeof(uint16_t));
                input.read(reinterpret_cast<char*>(sourceRow.data()), rowBytes);
                if (input.gcount() != rowBytes)
                {
                    if (error) *error = "Could not read a complete height-field overview row";
                    return false;
                }

                for (int outX = 0; outX < outputSize; ++outX)
                {
                    const int sourceX = outputSize == 1 ? 0 : static_cast<int>(std::llround(
                        static_cast<double>(outX) * (samplesPerSide - 1) / (outputSize - 1)));
                    overview[static_cast<size_t>(outZ) * outputSize + outX] =
                        sourceRow[static_cast<size_t>(sourceX)];
                }
            }
            samples = std::move(overview);
            return true;
        }

        bool ReadAllSamples(std::vector<uint16_t>& samples, std::string* error = nullptr) const
        {
            if (samplesPerSide <= 0 || sampleCount != static_cast<uint64_t>(samplesPerSide) *
                static_cast<uint64_t>(samplesPerSide) || bytes != sampleCount * sizeof(uint16_t) ||
                bytes > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
            {
                if (error) *error = "Height-field backing metadata is invalid";
                return false;
            }

            std::vector<uint16_t> loaded(static_cast<size_t>(sampleCount));
            std::lock_guard<std::mutex> lock(fileMutex);
            if (!input.is_open()) input.open(path, std::ios::binary | std::ios::in);
            if (!input)
            {
                if (error) *error = "Could not open the height-field backing file";
                return false;
            }
            input.clear();
            input.seekg(0, std::ios::beg);
            if (!input)
            {
                if (error) *error = "Could not seek to the start of the height-field backing file";
                return false;
            }
            input.read(reinterpret_cast<char*>(loaded.data()), static_cast<std::streamsize>(bytes));
            if (input.gcount() != static_cast<std::streamsize>(bytes))
            {
                if (error) *error = "Could not read the complete height-field backing file";
                return false;
            }
            samples = std::move(loaded);
            return true;
        }
    };

    struct HeightField
    {
        int   chunks = 0, quads = 0;     // chunks per side, quads per chunk side
        int   n = 0;                     // samples per side = chunks * quads + 1
        float cell = 2.0f;               // metres between two samples
        float heightScale = 380.0f;      // metres represented by the value 65535
        std::vector<uint16_t> h16;
        std::shared_ptr<WorldHeightBackingFile> backing;

        uint64_t SampleCount() const
        {
            return n > 0 ? static_cast<uint64_t>(n) * static_cast<uint64_t>(n) : 0ull;
        }

        bool HasSamples() const
        {
            const uint64_t expected = SampleCount();
            return expected != 0 && (h16.size() == expected ||
                (backing && backing->samplesPerSide == n && backing->sampleCount == expected &&
                    backing->bytes == expected * sizeof(uint16_t)));
        }

        uint64_t BackingBytes() const { return backing ? backing->bytes : 0ull; }

        uint64_t CpuResidentBytes() const
        {
            return static_cast<uint64_t>(h16.capacity()) * sizeof(uint16_t) +
                (backing ? backing->CachedBytes() : 0ull);
        }

        bool CopySamplesTo(std::vector<uint16_t>& samples, std::string* error = nullptr) const
        {
            if (h16.size() == SampleCount())
            {
                samples = h16;
                return true;
            }
            if (backing && backing->samplesPerSide == n)
                return backing->ReadAllSamples(samples, error);
            if (error) *error = "Height field has no valid sample storage";
            return false;
        }

        bool CopyOverviewTo(int maxDimension, int& overviewSize,
            std::vector<uint16_t>& samples, std::string* error = nullptr) const
        {
            overviewSize = 0;
            if (n <= 0 || maxDimension <= 0 || !HasSamples())
            {
                if (error) *error = "Height field has no valid samples for an overview";
                return false;
            }
            overviewSize = (std::min)(n, maxDimension);
            if (h16.size() == SampleCount())
            {
                std::vector<uint16_t> overview(static_cast<size_t>(overviewSize) * overviewSize);
                for (int z = 0; z < overviewSize; ++z)
                {
                    const int sourceZ = overviewSize == 1 ? 0 : static_cast<int>(std::llround(
                        static_cast<double>(z) * (n - 1) / (overviewSize - 1)));
                    for (int x = 0; x < overviewSize; ++x)
                    {
                        const int sourceX = overviewSize == 1 ? 0 : static_cast<int>(std::llround(
                            static_cast<double>(x) * (n - 1) / (overviewSize - 1)));
                        overview[static_cast<size_t>(z) * overviewSize + x] =
                            h16[static_cast<size_t>(sourceZ) * n + sourceX];
                    }
                }
                samples = std::move(overview);
                return true;
            }
            return backing && backing->samplesPerSide == n &&
                backing->ReadOverviewSamples(overviewSize, samples, error);
        }

        bool CopyTileTo(int tileX, int tileZ,
            std::array<uint16_t, WorldHeightBackingFile::kSamplesPerTile>& samples) const
        {
            if (tileX < 0 || tileZ < 0 || n <= 0 ||
                tileX * static_cast<int64_t>(WorldHeightBackingFile::kTileSize) >= n ||
                tileZ * static_cast<int64_t>(WorldHeightBackingFile::kTileSize) >= n)
                return false;
            if (backing && backing->samplesPerSide == n)
                return backing->CopyCachedTile(tileX, tileZ, samples);
            if (h16.size() != SampleCount()) return false;

            const int startX = tileX * WorldHeightBackingFile::kTileSize;
            const int startZ = tileZ * WorldHeightBackingFile::kTileSize;
            for (int localZ = 0; localZ < WorldHeightBackingFile::kTileSize; ++localZ)
            {
                const int sourceZ = (std::min)(startZ + localZ, n - 1);
                for (int localX = 0; localX < WorldHeightBackingFile::kTileSize; ++localX)
                {
                    const int sourceX = (std::min)(startX + localX, n - 1);
                    samples[static_cast<size_t>(localZ) * WorldHeightBackingFile::kTileSize + localX] =
                        h16[static_cast<size_t>(sourceZ) * n + sourceX];
                }
            }
            return true;
        }

        bool MoveSamplesToBacking(std::string* error = nullptr)
        {
            if (backing && h16.empty()) return HasSamples();
            const uint64_t expected = SampleCount();
            if (expected == 0 || h16.size() != expected ||
                expected > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
            {
                if (error) *error = "Height-field sample dimensions are invalid for backing storage";
                return false;
            }

            std::error_code ec;
            const std::filesystem::path directory =
                std::filesystem::temp_directory_path(ec) / "OblivionEngineHeightFields";
            if (ec)
            {
                if (error) *error = "Could not locate the temporary directory for height fields";
                return false;
            }
            std::filesystem::create_directories(directory, ec);
            if (ec)
            {
                if (error) *error = "Could not create the height-field backing directory";
                return false;
            }

            static std::atomic<uint64_t> nextFileId{ 1 };
            const uint64_t id = nextFileId.fetch_add(1, std::memory_order_relaxed);
            const uint64_t stamp = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const std::filesystem::path filePath = directory /
                ("height_" + std::to_string(stamp) + "_" + std::to_string(id) + ".r16");
            const uint64_t byteCount = expected * sizeof(uint16_t);
            {
                std::ofstream output(filePath, std::ios::binary | std::ios::out | std::ios::trunc);
                if (!output)
                {
                    if (error) *error = "Could not open the height-field backing file";
                    return false;
                }
                output.write(reinterpret_cast<const char*>(h16.data()), static_cast<std::streamsize>(byteCount));
                output.flush();
                if (!output)
                {
                    output.close();
                    std::filesystem::remove(filePath, ec);
                    if (error) *error = "Could not write all height-field samples";
                    return false;
                }
            }

            const uint64_t writtenBytes = std::filesystem::file_size(filePath, ec);
            if (ec || writtenBytes != byteCount)
            {
                std::filesystem::remove(filePath, ec);
                if (error) *error = "Height-field backing file size check failed";
                return false;
            }

            auto file = std::make_shared<WorldHeightBackingFile>();
            file->path = filePath;
            file->bytes = byteCount;
            file->sampleCount = expected;
            file->samplesPerSide = n;
            backing = std::move(file);
            std::vector<uint16_t>().swap(h16);
            return true;
        }

        float WorldSize() const { return (float)(n - 1) * cell; }

        float Sample(int x, int z) const
        {
            x = std::min(std::max(x, 0), n - 1);
            z = std::min(std::max(z, 0), n - 1);
            uint16_t value = 0;
            const size_t index = static_cast<size_t>(z) * static_cast<size_t>(n) + static_cast<size_t>(x);
            if (index < h16.size()) value = h16[index];
            else if (!backing || !backing->ReadSample(x, z, value)) return 0.0f;
            return (float)value * (heightScale / 65535.0f);
        }

        float SampleCached(int x, int z, bool& ok) const
        {
            ok = false;
            x = std::min(std::max(x, 0), n - 1);
            z = std::min(std::max(z, 0), n - 1);
            uint16_t value = 0;
            const size_t index = static_cast<size_t>(z) * static_cast<size_t>(n) + static_cast<size_t>(x);
            if (index < h16.size()) { value = h16[index]; ok = true; }
            else if (backing && backing->TryReadSampleCached(x, z, value)) { ok = true; }
            else
            {
                // Request async load but never block the render/main thread.
                if (backing) backing->RequestSampleTile(x, z, 0.0f);
                return 0.0f;
            }
            return (float)value * (heightScale / 65535.0f);
        }

        // bilinear height at a world position (metres)
        float HeightAt(float wx, float wz) const
        {
            float gx = wx / cell, gz = wz / cell;
            gx = std::min(std::max(gx, 0.0f), (float)(n - 1) - 1e-3f);
            gz = std::min(std::max(gz, 0.0f), (float)(n - 1) - 1e-3f);
            const int ix = (int)gx, iz = (int)gz;
            const float fx = gx - (float)ix, fz = gz - (float)iz;
            const float a = Sample(ix, iz), b = Sample(ix + 1, iz), c = Sample(ix, iz + 1), d = Sample(ix + 1, iz + 1);
            return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
        }

        // Non-blocking bilinear height query for main/render-thread use.
        // Returns false when required tiles are not resident yet (and schedules async loads).
        bool TryHeightAtCached(float wx, float wz, float& outHeight) const
        {
            outHeight = 0.0f;
            if (!(cell > 0.0f) || n <= 0) return false;
            float gx = wx / cell, gz = wz / cell;
            gx = std::min(std::max(gx, 0.0f), (float)(n - 1) - 1e-3f);
            gz = std::min(std::max(gz, 0.0f), (float)(n - 1) - 1e-3f);
            const int ix = (int)gx, iz = (int)gz;
            const float fx = gx - (float)ix, fz = gz - (float)iz;
            bool okA=false, okB=false, okC=false, okD=false;
            const float a = SampleCached(ix, iz, okA);
            const float b = SampleCached(ix + 1, iz, okB);
            const float c = SampleCached(ix, iz + 1, okC);
            const float d = SampleCached(ix + 1, iz + 1, okD);
            if (!(okA && okB && okC && okD))
                return false;
            outHeight = (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
            return true;
        }

        Vec3 NormalAt(float wx, float wz) const
        {
            const float hl = HeightAt(wx - cell, wz), hr = HeightAt(wx + cell, wz);
            const float hd = HeightAt(wx, wz - cell), hu = HeightAt(wx, wz + cell);
            return Normalize(Vec3(hl - hr, 2.0f * cell, hd - hu));
        }

        void Generate(int chunks_, int quads_, float cell_, float heightScale_, uint32_t seed)
        {
            backing.reset();
            chunks = chunks_; quads = quads_; cell = cell_; heightScale = heightScale_;
            n = chunks * quads + 1;
            h16.assign((size_t)n * n, 0);
            // Four broken mountain belts frame the existing landscape. The
            // ridge envelopes and individual massifs are evaluated directly
            // into the shared heightfield, so terrain chunks, LOD, streaming,
            // collision queries and the existing vegetation all use the same
            // continuous surface. The central valley remains open for the
            // persistent landscape population.
            struct MountainPeak { float x, z, radiusX, radiusZ, height; };
            static constexpr MountainPeak peaks[] = {
                { 0.15f, 0.105f, 0.105f, 0.095f, 0.84f },
                { 0.39f, 0.085f, 0.105f, 0.090f, 0.96f },
                { 0.66f, 0.090f, 0.110f, 0.092f, 0.79f },
                { 0.87f, 0.180f, 0.090f, 0.112f, 0.91f },
                { 0.910f,0.410f, 0.082f, 0.115f, 0.77f },
                { 0.895f,0.655f, 0.090f, 0.120f, 0.94f },
                { 0.790f,0.870f, 0.105f, 0.085f, 0.82f },
                { 0.530f,0.910f, 0.105f, 0.082f, 0.98f },
                { 0.285f,0.895f, 0.110f, 0.090f, 0.78f },
                { 0.105f,0.770f, 0.085f, 0.105f, 0.92f },
                { 0.085f,0.515f, 0.078f, 0.110f, 0.81f },
                { 0.105f,0.270f, 0.085f, 0.110f, 0.88f }
            };
            const auto smooth01 = [](float a, float b, float v) {
                const float t = std::min(std::max((v - a) / (b - a), 0.0f), 1.0f);
                return t * t * (3.0f - 2.0f * t);
            };
            const auto ridgeBelt = [&](float along, float across, float center,
                float phase, uint32_t ridgeSeed, float sideSign) {
                const float endFade = smooth01(0.015f, 0.16f, along) *
                    (1.0f - smooth01(0.84f, 0.985f, along));
                const float centerline = center + sideSign *
                    (0.020f * std::sin(along * 25.0f + phase) +
                     0.010f * std::sin(along * 57.0f - phase * 0.7f));
                const float acrossDistance = std::fabs(across - centerline);
                const float envelope = std::pow(std::max(0.0f, 1.0f - acrossDistance / 0.225f), 1.25f);
                const float profile = 0.76f + 0.14f * std::sin(along * 18.0f + phase) +
                    0.10f * std::sin(along * 39.0f - phase * 1.3f);
                const float wear = 0.76f + 0.24f *
                    (1.0f - std::fabs(2.0f * Noise2(along * 9.0f + phase, across * 9.0f, ridgeSeed) - 1.0f));
                return envelope * std::max(0.0f, profile) * wear * endFade;
            };
            ParallelFor(n, [&](int z) {
                for (int x = 0; x < n; ++x)
                {
                    const float wx = (float)x * cell, wz = (float)z * cell;
                    const float u = (n > 1) ? (float)x / (float)(n - 1) : 0.0f;
                    const float v = (n > 1) ? (float)z / (float)(n - 1) : 0.0f;
                    const float base = Fbm(wx * 0.00045f, wz * 0.00045f, seed, 5);
                    const float ridge = 1.0f - std::fabs(2.0f * Fbm(wx * 0.0011f + 37.0f, wz * 0.0011f - 11.0f, seed + 7u, 4) - 1.0f);
                    float h = (0.55f * base + 0.45f * ridge * base - 0.15f) * 1.4f;
                    h += 0.02f * (Fbm(wx * 0.008f, wz * 0.008f, seed + 3u, 3) - 0.5f);

                    float belt = ridgeBelt(u, v, 0.115f, 0.4f, seed + 31u, 1.0f);
                    belt = std::max(belt, ridgeBelt(u, v, 0.885f, 1.7f, seed + 47u, -1.0f));
                    belt = std::max(belt, ridgeBelt(v, u, 0.115f, 2.6f, seed + 61u, -1.0f));
                    belt = std::max(belt, ridgeBelt(v, u, 0.885f, 3.3f, seed + 79u, 1.0f));

                    float massif = 0.0f;
                    for (const MountainPeak& peak : peaks)
                    {
                        const float dx = (u - peak.x) / peak.radiusX;
                        const float dz = (v - peak.z) / peak.radiusZ;
                        const float gaussian = peak.height * std::exp(-0.5f * (dx * dx + dz * dz));
                        massif = std::max(massif, gaussian);
                    }

                    // Let each ridge taper before the finite heightfield edge;
                    // this avoids a hard vertical mountain cut at the horizon.
                    const float edgeFade = std::min(
                        std::min(smooth01(0.0f, 0.075f, u), smooth01(0.0f, 0.075f, v)),
                        std::min(smooth01(0.0f, 0.075f, 1.0f - u), smooth01(0.0f, 0.075f, 1.0f - v)));
                    const float mountainMask = std::min(1.0f, std::max(belt * 0.64f, massif * 0.82f)) * edgeFade;
                    const float mountainDetail = Fbm(wx * 0.0048f, wz * 0.0048f, seed + 101u, 5);
                    const float cliffDetail = Fbm(wx * 0.022f + 17.0f, wz * 0.022f - 9.0f, seed + 131u, 4);
                    const float ridgedMacro = 1.0f - std::fabs(2.0f * mountainDetail - 1.0f);
                    const float ridgedCrags = 1.0f - std::fabs(2.0f * cliffDetail - 1.0f);
                    // A ridged fractal profile creates irregular spires and
                    // saddles at 10-200 m scales instead of a smooth Gaussian dome.
                    const float mountainProfile = 0.38f + 0.44f * ridgedMacro +
                        0.18f * (ridgedCrags - 0.5f);
                    h += mountainMask * mountainProfile;
                    h = std::min(std::max(h, 0.0f), 1.0f);
                    h = std::pow(h, 1.35f);
                    h16[(size_t)z * n + x] = (uint16_t)(h * 65535.0f + 0.5f);
                }
                });
        }
    };

    // ----------------------------------------------------------------------------
    //  Procedural meshes
    // ----------------------------------------------------------------------------
    struct MeshVertex { float px, py, pz, nx, ny, nz, cr, cg, cb, tu, tv; };   // 44 bytes
    struct MeshData
    {
        std::vector<MeshVertex> v;
        std::vector<uint32_t>   idx;
    };

    inline void PushV(MeshData& m, const Vec3& p, const Vec3& n, const Vec3& c, float tu = 0.0f, float tv = 0.0f)
    {
        MeshVertex mv = { p.x, p.y, p.z, n.x, n.y, n.z, c.x, c.y, c.z, tu, tv };
        m.v.push_back(mv);
    }

    // Triangles are wound clockwise when seen from outside (Direct3D default front face).
    // Numerically that means Cross(b - a, c - a) points outwards.

    // Unit cube centred on the origin (side 1).
    inline MeshData BuildCube()
    {
        MeshData m;
        const Vec3 normals[6] = { Vec3(1, 0, 0), Vec3(-1, 0, 0), Vec3(0, 1, 0), Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(0, 0, -1) };
        const Vec3 ups[6] = { Vec3(0, 1, 0), Vec3(0, 1, 0),  Vec3(0, 0, 1), Vec3(0, 0, 1),  Vec3(0, 1, 0), Vec3(0, 1, 0) };
        const Vec3 col(0.80f, 0.80f, 0.80f);
        for (int f = 0; f < 6; ++f)
        {
            const Vec3 n = normals[f], u = ups[f];
            const Vec3 r = Cross(n, u);                 // "right" seen from outside
            const Vec3 c = n * 0.5f;
            const uint32_t b = (uint32_t)m.v.size();
            PushV(m, c - r * 0.5f - u * 0.5f, n, col, 0.0f, 0.0f);  // bottom-left
            PushV(m, c - r * 0.5f + u * 0.5f, n, col, 0.0f, 1.0f);  // top-left
            PushV(m, c + r * 0.5f + u * 0.5f, n, col, 1.0f, 1.0f);  // top-right
            PushV(m, c + r * 0.5f - u * 0.5f, n, col, 1.0f, 0.0f);  // bottom-right
            const uint32_t t[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
            m.idx.insert(m.idx.end(), t, t + 6);
        }
        return m;
    }

    // Unit sphere centred on the origin (radius 0.5).
    inline MeshData BuildSphere(int slices = 24, int stacks = 16)
    {
        MeshData m;
        const Vec3 col(0.80f, 0.80f, 0.80f);
        const float r = 0.5f;
        const float twoPi = 6.28318530718f;

        for (int i = 0; i <= stacks; ++i)
        {
            const float phi = kPi * (float)i / (float)stacks;
            const float sinPhi = std::sin(phi);
            const float cosPhi = std::cos(phi);
            for (int j = 0; j <= slices; ++j)
            {
                const float theta = twoPi * (float)j / (float)slices;
                const Vec3 n(sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta));
                PushV(m, n * r, Normalize(n), col, (float)j / (float)slices, (float)i / (float)stacks);
            }
        }

        const int ring = slices + 1;
        for (int i = 0; i < stacks; ++i)
        {
            for (int j = 0; j < slices; ++j)
            {
                const uint32_t v00 = (uint32_t)(i * ring + j);
                const uint32_t v01 = v00 + 1;
                const uint32_t v10 = (uint32_t)((i + 1) * ring + j);
                const uint32_t v11 = v10 + 1;
                const uint32_t t[6] = { v00, v01, v11, v00, v11, v10 };
                m.idx.insert(m.idx.end(), t, t + 6);
            }
        }
        return m;
    }

    // Double-sided horizontal plane centred on the origin (2x2 in XZ, y = 0).
    inline MeshData BuildPlane(float halfSize = 1.0f)
    {
        MeshData m;
        const Vec3 col(0.80f, 0.80f, 0.80f);
        const Vec3 up(0, 1, 0), dn(0, -1, 0);

        // Top face (+Y)
        PushV(m, Vec3(-halfSize, 0.0f, -halfSize), up, col, 0.0f, 0.0f);
        PushV(m, Vec3(-halfSize, 0.0f,  halfSize), up, col, 0.0f, 1.0f);
        PushV(m, Vec3( halfSize, 0.0f,  halfSize), up, col, 1.0f, 1.0f);
        PushV(m, Vec3( halfSize, 0.0f, -halfSize), up, col, 1.0f, 0.0f);
        const uint32_t topIdx[6] = { 0, 1, 2, 0, 2, 3 };
        m.idx.insert(m.idx.end(), topIdx, topIdx + 6);

        // Bottom face (-Y) so it remains visible from below
        PushV(m, Vec3(-halfSize, 0.0f, -halfSize), dn, col, 0.0f, 0.0f);
        PushV(m, Vec3( halfSize, 0.0f, -halfSize), dn, col, 1.0f, 0.0f);
        PushV(m, Vec3( halfSize, 0.0f,  halfSize), dn, col, 1.0f, 1.0f);
        PushV(m, Vec3(-halfSize, 0.0f,  halfSize), dn, col, 0.0f, 1.0f);
        const uint32_t botIdx[6] = { 4, 5, 6, 4, 6, 7 };
        m.idx.insert(m.idx.end(), botIdx, botIdx + 6);
        return m;
    }

    // Capsule centred on the origin (radius 0.5, total height 2.0).
    inline MeshData BuildCapsule(int slices = 24, int hemiStacks = 8)
    {
        MeshData m;
        const Vec3 col(0.80f, 0.80f, 0.80f);
        const float r = 0.5f;
        const float halfCyl = 0.5f;
        const float twoPi = 6.28318530718f;
        const int totalStacks = hemiStacks * 2 + 1;

        for (int i = 0; i <= totalStacks; ++i)
        {
            float phi = 0.0f;
            float yOffset = 0.0f;
            if (i <= hemiStacks)
            {
                phi = (kPi * 0.5f) * (float)i / (float)hemiStacks;
                yOffset = halfCyl;
            }
            else
            {
                phi = (kPi * 0.5f) + (kPi * 0.5f) * (float)(i - hemiStacks - 1) / (float)hemiStacks;
                yOffset = -halfCyl;
            }

            const float sinPhi = std::sin(phi);
            const float cosPhi = std::cos(phi);
            for (int j = 0; j <= slices; ++j)
            {
                const float theta = twoPi * (float)j / (float)slices;
                const Vec3 n(sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta));
                const Vec3 p(n.x * r, n.y * r + yOffset, n.z * r);
                PushV(m, p, Normalize(n), col, (float)j / (float)slices, (float)i / (float)totalStacks);
            }
        }

        const int ring = slices + 1;
        for (int i = 0; i < totalStacks; ++i)
        {
            for (int j = 0; j < slices; ++j)
            {
                const uint32_t v00 = (uint32_t)(i * ring + j);
                const uint32_t v01 = v00 + 1;
                const uint32_t v10 = (uint32_t)((i + 1) * ring + j);
                const uint32_t v11 = v10 + 1;
                const uint32_t t[6] = { v00, v01, v11, v00, v11, v10 };
                m.idx.insert(m.idx.end(), t, t + 6);
            }
        }
        return m;
    }

    // Cone / truncated cone standing on y0. rt == 0 gives a cone.
    inline void AddFrustum(MeshData& m, float y0, float rb, float rt, float h, int sides, const Vec3& col,
        bool capBottom, bool capTop)
    {
        const float twoPi = 6.28318530718f;
        const bool cone = rt <= 1e-5f;
        const float slope = (rb - rt) / h;
        auto shade = [&](float t) { const float k = 0.72f + 0.28f * t; return Vec3(col.x * k, col.y * k, col.z * k); };
        auto sideN = [&](float a) { return Normalize(Vec3(std::cos(a), slope, std::sin(a))); };
        const Vec3 cb = shade(0.0f), ct = shade(1.0f);

        for (int s = 0; s < sides; ++s)
        {
            const float a0 = twoPi * (float)s / (float)sides, a1 = twoPi * (float)(s + 1) / (float)sides;
            const float am = 0.5f * (a0 + a1);
            const float uM = 0.5f * (float)(2 * s + 1) / (float)sides;   // seam-free: shares the column boundary with its neighbours
            const uint32_t b = (uint32_t)m.v.size();
            PushV(m, Vec3(rb * std::cos(a0), y0, rb * std::sin(a0)), sideN(a0), cb, (float)s / (float)sides, 0.0f);   // b+0  bottom left
            PushV(m, Vec3(rb * std::cos(a1), y0, rb * std::sin(a1)), sideN(a1), cb, (float)(s + 1) / (float)sides, 0.0f);   // b+1  bottom right
            if (cone)
            {
                PushV(m, Vec3(0.0f, y0 + h, 0.0f), sideN(am), ct, uM, 1.0f);                     // b+2  apex
                const uint32_t t[3] = { b, b + 2, b + 1 };
                m.idx.insert(m.idx.end(), t, t + 3);
            }
            else
            {
                PushV(m, Vec3(rt * std::cos(a0), y0 + h, rt * std::sin(a0)), sideN(a0), ct, (float)s / (float)sides, 1.0f);   // b+2  top left
                PushV(m, Vec3(rt * std::cos(a1), y0 + h, rt * std::sin(a1)), sideN(a1), ct, (float)(s + 1) / (float)sides, 1.0f);   // b+3  top right
                const uint32_t t[6] = { b, b + 2, b + 3, b, b + 3, b + 1 };
                m.idx.insert(m.idx.end(), t, t + 6);
            }
        }
        auto cap = [&](float y, float r, const Vec3& nrm, const Vec3& c, bool up) {
            const uint32_t cIdx = (uint32_t)m.v.size();
            PushV(m, Vec3(0.0f, y, 0.0f), nrm, c, 0.5f, 0.5f);
            for (int s = 0; s < sides; ++s)
            {
                const float a0 = twoPi * (float)s / (float)sides, a1 = twoPi * (float)(s + 1) / (float)sides;
                const uint32_t p0 = (uint32_t)m.v.size();
                PushV(m, Vec3(r * std::cos(a0), y, r * std::sin(a0)), nrm, c, 0.5f + 0.5f * std::cos(a0), 0.5f + 0.5f * std::sin(a0));
                PushV(m, Vec3(r * std::cos(a1), y, r * std::sin(a1)), nrm, c, 0.5f + 0.5f * std::cos(a1), 0.5f + 0.5f * std::sin(a1));
                if (up) { const uint32_t t[3] = { cIdx, p0 + 1, p0 }; m.idx.insert(m.idx.end(), t, t + 3); }
                else { const uint32_t t[3] = { cIdx, p0, p0 + 1 }; m.idx.insert(m.idx.end(), t, t + 3); }
            }
            };
        if (capBottom) cap(y0, rb, Vec3(0, -1, 0), cb, false);
        if (capTop && !cone) cap(y0 + h, rt, Vec3(0, 1, 0), ct, true);
    }

    // Unit cylinder centred on the origin (radius 0.5, height 1.0).
    inline MeshData BuildCylinder(int sides = 24)
    {
        MeshData m;
        AddFrustum(m, -0.5f, 0.5f, 0.5f, 1.0f, sides, Vec3(0.80f, 0.80f, 0.80f), true, true);
        return m;
    }

    // Conifer tree, about 9 m tall.  lod 0 = detailed, 1 = medium, 2 = cheap.
    // Full, overlapping canopy cones so the tree reads as a solid mass of foliage at
    // distance instead of a thin set of specks. Canopies overlap vertically to close the
    // gaps between stacked tiers.
    inline MeshData BuildTree(int lod)
    {
        MeshData m;
        const Vec3 bark(0.30f, 0.21f, 0.13f);
        const Vec3 leafA(0.13f, 0.32f, 0.11f), leafB(0.17f, 0.39f, 0.13f), leafC(0.21f, 0.45f, 0.15f), leafD(0.24f, 0.50f, 0.17f);
        if (lod == 0)
        {
            AddFrustum(m, 0.0f, 0.42f, 0.22f, 3.4f, 10, bark, false, false);
            // Lower, widest canopy - broad base so the trunk base is fully enclosed.
            AddFrustum(m, 2.2f, 3.4f, 2.4f, 3.0f, 16, leafA, true, false);
            AddFrustum(m, 3.6f, 3.0f, 1.9f, 3.0f, 16, leafB, true, false);
            AddFrustum(m, 5.2f, 2.3f, 1.2f, 2.8f, 14, leafC, true, false);
            AddFrustum(m, 6.4f, 1.3f, 0.0f, 2.6f, 12, leafD, true, false);
        }
        else if (lod == 1)
        {
            AddFrustum(m, 0.0f, 0.40f, 0.22f, 3.4f, 6, bark, false, false);
            AddFrustum(m, 2.0f, 3.2f, 2.2f, 3.4f, 8, leafA, true, false);
            AddFrustum(m, 4.2f, 2.2f, 1.2f, 3.2f, 8, leafC, true, false);
            AddFrustum(m, 6.2f, 1.2f, 0.0f, 2.8f, 8, leafD, true, false);
        }
        else
        {
            // Far LOD: keep a solid two-tier silhouette with a broad base so the tree
            // does not collapse to a needle. Trunk hidden inside the lower canopy.
            AddFrustum(m, 0.0f, 0.34f, 0.20f, 3.0f, 5, bark, false, false);
            AddFrustum(m, 2.0f, 3.0f, 2.0f, 4.2f, 7, leafA, true, false);
            AddFrustum(m, 4.6f, 1.8f, 0.0f, 4.2f, 7, leafC, true, false);
        }
        return m;
    }

    // Rock: flat shaded deformed icosphere. lod 0 = 80 triangles, lod 1 = 20 triangles.
    inline MeshData BuildRock(int lod)
    {
        const int subdiv = lod == 0 ? 1 : 0;
        const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
        Vec3 v[12] = { Vec3(-1, t, 0), Vec3(1, t, 0), Vec3(-1, -t, 0), Vec3(1, -t, 0), Vec3(0, -1, t), Vec3(0, 1, t),
                       Vec3(0, -1, -t), Vec3(0, 1, -t), Vec3(t, 0, -1), Vec3(t, 0, 1), Vec3(-t, 0, -1), Vec3(-t, 0, 1) };
        for (int i = 0; i < 12; ++i) v[i] = Normalize(v[i]);
        const int f[20][3] = { { 0, 11, 5 },{ 0, 5, 1 },{ 0, 1, 7 },{ 0, 7, 10 },{ 0, 10, 11 },{ 1, 5, 9 },{ 5, 11, 4 },{ 11, 10, 2 },
                               { 10, 7, 6 },{ 7, 1, 8 },{ 3, 9, 4 },{ 3, 4, 2 },{ 3, 2, 6 },{ 3, 6, 8 },{ 3, 8, 9 },{ 4, 9, 5 },
                               { 2, 4, 11 },{ 6, 2, 10 },{ 8, 6, 7 },{ 9, 8, 1 } };
        struct Tri { Vec3 a, b, c; };
        std::vector<Tri> tris;
        for (int i = 0; i < 20; ++i) tris.push_back({ v[f[i][0]], v[f[i][1]], v[f[i][2]] });
        for (int s = 0; s < subdiv; ++s)
        {
            std::vector<Tri> next;
            for (const Tri& q : tris)
            {
                const Vec3 ab = Normalize(q.a + q.b), bc = Normalize(q.b + q.c), ca = Normalize(q.c + q.a);
                next.push_back({ q.a, ab, ca });
                next.push_back({ q.b, bc, ab });
                next.push_back({ q.c, ca, bc });
                next.push_back({ ab, bc, ca });
            }
            tris.swap(next);
        }
        // deform: lumpy, flattened, half buried
        auto shape = [&](const Vec3& d) {
            const float k = 1.0f + 0.28f * (Noise2(d.x * 2.3f + d.z * 1.7f, d.y * 3.1f - d.z * 1.1f, 91u) - 0.5f);
            return Vec3(d.x * k * 1.15f, d.y * k * 0.65f + 0.15f, d.z * k);
            };
        MeshData m;
        for (const Tri& q : tris)
        {
            Vec3 a = shape(q.a), b = shape(q.b), c = shape(q.c);
            Vec3 n = Cross(b - a, c - a);
            const Vec3 centre = (a + b + c) * (1.0f / 3.0f);
            if (Dot(n, centre - Vec3(0.0f, 0.15f, 0.0f)) < 0.0f) { std::swap(b, c); n = Cross(b - a, c - a); }   // make it outward
            n = Normalize(n);
            const float g = 0.40f + 0.12f * (float)(HashU((uint32_t)(int)(centre.x * 997.0f), (uint32_t)(int)(centre.z * 991.0f), 5u) & 255u) / 255.0f;
            const Vec3 col(g, g * 0.97f, g * 0.94f);
            const uint32_t base = (uint32_t)m.v.size();
            PushV(m, a, n, col, 0.0f, 0.0f); PushV(m, b, n, col, 0.0f, 1.0f); PushV(m, c, n, col, 1.0f, 0.0f);
            m.idx.push_back(base); m.idx.push_back(base + 1); m.idx.push_back(base + 2);
        }
        return m;
    }

    // ----------------------------------------------------------------------------
    //  Terrain grid: ONE (quads+1)^2 grid shared by every chunk.  Heights are fetched from the
    //  height texture in the vertex shader.  4 index buffers = 4 terrain LODs (stride 1,2,4,8).
    //  Skirts (vertical strips under the border) hide cracks between neighbouring LODs.
    //  Vertex = (gridX, gridZ, isSkirt).
    // ----------------------------------------------------------------------------
    struct TerrainGrid
    {
        int quads = 0;
        std::vector<float>    verts;     // 3 floats per vertex
        std::vector<uint32_t> idx[4];
    };

    inline TerrainGrid BuildTerrainGrid(int quads)
    {
        TerrainGrid g;
        g.quads = quads;
        const int W = quads + 1;
        for (int j = 0; j < W; ++j)
            for (int i = 0; i < W; ++i) { g.verts.push_back((float)i); g.verts.push_back((float)j); g.verts.push_back(0.0f); }
        const uint32_t skirtBase = (uint32_t)(W * W);
        for (int e = 0; e < 4; ++e)                       // 0 south(j=0) 1 north(j=quads) 2 west(i=0) 3 east(i=quads)
            for (int k = 0; k < W; ++k)
            {
                const float x = e == 2 ? 0.0f : (e == 3 ? (float)quads : (float)k);
                const float z = e == 0 ? 0.0f : (e == 1 ? (float)quads : (float)k);
                g.verts.push_back(x); g.verts.push_back(z); g.verts.push_back(1.0f);
            }
        auto gridIdx = [&](int i, int j) { return (uint32_t)(j * W + i); };
        auto skirtIdx = [&](int e, int k) { return skirtBase + (uint32_t)(e * W + k); };

        for (int lod = 0; lod < 4; ++lod)
        {
            const int s = 1 << lod;
            if (quads % s != 0) continue;
            std::vector<uint32_t>& I = g.idx[lod];
            for (int j = 0; j < quads; j += s)
                for (int i = 0; i < quads; i += s)
                {
                    const uint32_t a = gridIdx(i, j), b = gridIdx(i + s, j), c = gridIdx(i, j + s), d = gridIdx(i + s, j + s);
                    const uint32_t t[6] = { a, c, b, b, c, d };      // clockwise seen from above (+Y)
                    I.insert(I.end(), t, t + 6);
                }
            for (int k = 0; k < quads; k += s)
            {
                // each edge: strip between border vertices k, k+s and their skirt copies
                const uint32_t g0[4] = { gridIdx(k, 0),        gridIdx(k, quads),        gridIdx(0, k),        gridIdx(quads, k) };
                const uint32_t g1[4] = { gridIdx(k + s, 0),    gridIdx(k + s, quads),    gridIdx(0, k + s),    gridIdx(quads, k + s) };
                for (int e = 0; e < 4; ++e)
                {
                    const uint32_t s0 = skirtIdx(e, k), s1 = skirtIdx(e, k + s);
                    const uint32_t t[6] = { g0[e], g1[e], s1, g0[e], s1, s0 };
                    I.insert(I.end(), t, t + 6);
                }
            }
        }
        return g;
    }

    // ----------------------------------------------------------------------------
    //  Instances (trees, rocks)
    // ----------------------------------------------------------------------------
    struct Instance                       // 32 bytes, streamed to the GPU as-is
    {
        float    px, py, pz, scale;
        float    yaw;
        uint32_t tint;                    // RGBA8, rgb = random colour variation
        float    pad0, pad1;              // pad0 stores the scaled species-mesh bound radius
    };
    static_assert(sizeof(Instance) == 32, "Instance must be 32 bytes (matches the input layout)");
    // Offset verification: Instance must match InstanceGPU layout for GPU direct copy
    static_assert(offsetof(Instance, px)  == 0,  "Instance.px offset mismatch");
    static_assert(offsetof(Instance, py)  == 4,  "Instance.py offset mismatch");
    static_assert(offsetof(Instance, pz)  == 8,  "Instance.pz offset mismatch");
    static_assert(offsetof(Instance, scale) == 12, "Instance.scale offset mismatch");
    static_assert(offsetof(Instance, yaw)  == 16, "Instance.yaw offset mismatch");
    static_assert(offsetof(Instance, tint)  == 20, "Instance.tint offset mismatch");
    static_assert(offsetof(Instance, pad0) == 24, "Instance.pad0 offset mismatch");
    static_assert(offsetof(Instance, pad1) == 28, "Instance.pad1 offset mismatch");

    struct CellRange { uint32_t first = 0, count = 0; };

    // The generated world keeps cell offsets/counts in RAM and stores the
    // contiguous instance records in a temporary file. Shared ownership keeps
    // the file alive while a renderer worker reads it and removes it after the
    // world and all worker references are gone.
    struct WorldInstanceBackingFile
    {
        std::filesystem::path path;
        uint64_t bytes = 0;

        ~WorldInstanceBackingFile()
        {
            std::error_code ignored;
            if (!path.empty()) std::filesystem::remove(path, ignored);
        }
    };

    struct InstanceSet
    {
        std::vector<Instance>  inst;      // sorted by cell
        std::vector<CellRange> cells;     // chunks*chunks entries, index = cz * chunks + cx
        std::shared_ptr<WorldInstanceBackingFile> backing;
        uint64_t sourceInstanceCount = 0;

        uint64_t SourceInstanceCount() const
        {
            if (backing) return sourceInstanceCount;
            if (!inst.empty()) return static_cast<uint64_t>(inst.size());
            uint64_t count = 0;
            for (const CellRange& cell : cells) count += cell.count;
            return count;
        }

        uint64_t BackingBytes() const { return backing ? backing->bytes : 0; }

        // Reads a contiguous instance range from in-memory storage or backing.
        // Safe to call from a worker thread (opens its own file stream).
        bool ReadInstances(const CellRange& range, std::vector<Instance>& out, std::string* error = nullptr) const
        {
            out.clear();
            if (range.count == 0)
                return true;

            const uint64_t first = range.first;
            const uint64_t count = range.count;
            const uint64_t end = first + count;
            if (end < first || end > SourceInstanceCount())
            {
                if (error) *error = "World instance range is out of bounds";
                return false;
            }

            if (!inst.empty())
            {
                if (end > inst.size())
                {
                    if (error) *error = "World instance vector is smaller than its range";
                    return false;
                }
                out.assign(inst.begin() + static_cast<size_t>(first),
                    inst.begin() + static_cast<size_t>(end));
                return true;
            }

            if (!backing || backing->path.empty())
            {
                if (error) *error = "World instance backing is unavailable";
                return false;
            }

            const uint64_t byteOffset = first * sizeof(Instance);
            const uint64_t byteCount = count * sizeof(Instance);
            if (byteOffset > static_cast<uint64_t>((std::numeric_limits<std::streamoff>::max)()) ||
                byteCount > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()) ||
                byteOffset + byteCount > backing->bytes)
            {
                if (error) *error = "World instance backing range exceeds file bounds";
                return false;
            }

            std::ifstream input(backing->path, std::ios::binary | std::ios::in);
            if (!input)
            {
                if (error) *error = "Could not open world instance backing file";
                return false;
            }
            input.seekg(static_cast<std::streamoff>(byteOffset), std::ios::beg);
            if (!input)
            {
                if (error) *error = "Could not seek world instance backing file";
                return false;
            }
            out.resize(static_cast<size_t>(count));
            input.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(byteCount));
            if (!input)
            {
                out.clear();
                if (error) *error = "Could not read world instance backing range";
                return false;
            }
            return true;
        }

        bool MoveRecordsToBacking(std::string* error = nullptr)
        {
            sourceInstanceCount = static_cast<uint64_t>(inst.size());
            if (inst.empty()) return true;
            static std::atomic<uint64_t> nextFileId{ 1 };
            std::error_code ec;
            const std::filesystem::path directory =
                std::filesystem::temp_directory_path(ec) / "OblivionEngineWorldCells";
            if (ec)
            {
                if (error) *error = "Could not locate the temporary directory for world cells";
                return false;
            }
            std::filesystem::create_directories(directory, ec);
            if (ec)
            {
                if (error) *error = "Could not create the world-cell backing directory";
                return false;
            }

            const uint64_t id = nextFileId.fetch_add(1, std::memory_order_relaxed);
            const auto stamp = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const std::filesystem::path filePath = directory /
                ("cells_" + std::to_string(stamp) + "_" + std::to_string(id) + ".bin");
            const uint64_t byteCount = static_cast<uint64_t>(inst.size()) * sizeof(Instance);
            if (byteCount > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
            {
                if (error) *error = "World-cell backing file exceeds the supported size";
                return false;
            }

            {
                std::ofstream output(filePath, std::ios::binary | std::ios::out | std::ios::trunc);
                if (!output)
                {
                    if (error) *error = "Could not open the world-cell backing file";
                    return false;
                }
                output.write(reinterpret_cast<const char*>(inst.data()),
                    static_cast<std::streamsize>(byteCount));
                output.flush();
                if (!output)
                {
                    output.close();
                    std::filesystem::remove(filePath, ec);
                    if (error) *error = "Could not write all world-cell instance records";
                    return false;
                }
            }

            const uint64_t writtenBytes = std::filesystem::file_size(filePath, ec);
            if (ec || writtenBytes != byteCount)
            {
                std::filesystem::remove(filePath, ec);
                if (error) *error = "World-cell backing file size check failed";
                return false;
            }

            auto file = std::make_shared<WorldInstanceBackingFile>();
            file->path = filePath;
            file->bytes = byteCount;
            backing = std::move(file);
            std::vector<Instance>().swap(inst);
            return true;
        }
    };

    struct SpeciesParams
    {
        int      attemptsPerCell = 100;
        float    minAlt01 = 0.0f, maxAlt01 = 1.0f;   // allowed altitude as a fraction of heightScale
        float    minSlopeY = 0.8f;                   // minimum normal.y (1 = flat)
        float    minScale = 0.8f, maxScale = 1.4f;
        float    unitBoundsRadius = 0.8660254f;
        uint32_t seed = 1;
    };

    inline InstanceSet GenerateInstances(const HeightField& hf, const SpeciesParams& sp)
    {
        InstanceSet out;
        const int C = hf.chunks;
        const float cw = (float)hf.quads * hf.cell;
        out.cells.resize((size_t)C * C);
        out.inst.reserve((size_t)C * C * (size_t)sp.attemptsPerCell / 2);
        for (int cz = 0; cz < C; ++cz)
            for (int cx = 0; cx < C; ++cx)
            {
                Rng r(HashU((uint32_t)cx, (uint32_t)cz, sp.seed));
                const uint32_t first = (uint32_t)out.inst.size();
                for (int a = 0; a < sp.attemptsPerCell; ++a)
                {
                    const float x = ((float)cx + r.Float()) * cw;
                    const float z = ((float)cz + r.Float()) * cw;
                    const float y = hf.HeightAt(x, z);
                    const float alt = y / hf.heightScale;
                    const float yaw = r.Range(0.0f, 6.2831853f), sc = r.Range(sp.minScale, sp.maxScale);
                    const float t0 = r.Range(0.35f, 0.65f), t1 = r.Range(0.35f, 0.65f), t2 = r.Range(0.35f, 0.65f);
                    if (alt < sp.minAlt01 || alt > sp.maxAlt01) continue;
                    if (hf.NormalAt(x, z).y < sp.minSlopeY) continue;
                    Instance in;
                    in.px = x; in.py = y; in.pz = z; in.scale = sc; in.yaw = yaw;
                    in.tint = (uint32_t)(t0 * 255.0f) | ((uint32_t)(t1 * 255.0f) << 8) | ((uint32_t)(t2 * 255.0f) << 16) | (255u << 24);
                    in.pad0 = std::abs(sc) * sp.unitBoundsRadius;
                    in.pad1 = 0.0f;
                    out.inst.push_back(in);
                }
                CellRange cr; cr.first = first; cr.count = (uint32_t)out.inst.size() - first;
                out.cells[(size_t)cz * C + cx] = cr;
            }
        return out;
    }

    // ----------------------------------------------------------------------------
    //  The world
    // ----------------------------------------------------------------------------
    struct WorldConfig
    {
        // F4 landmass 500m x 500m (user-directed session 30; was 2048m).
        // Vertical profile preserved (same heightScale/mountain generation, normalized to world extent).
        int      chunks = 32;            // 32 x 32 cells ...
        int      quads = 32;             // ... of 32 quads ...
        float    cell = 0.48828125f;     // ... of 500/1024 m => 500 m world (0.25 km^2)
        float    heightScale = 92.8f;    // scaled with 500m landmass (was 380 @2048m; slopes preserved)
        Vec3d    origin;                 // absolute anchor; generated geometry remains region-local
        WorldPosition regionOrigin;      // optional exact anchor for coordinates beyond double precision
        bool     hasRegionOrigin = false;
        uint32_t seed = 1337;
        int      treeAttemptsPerCell = 150;
        int      rockAttemptsPerCell = 14;

        bool TryGetRegionOrigin(WorldPosition& result) const
        {
            if (hasRegionOrigin)
            {
                result = regionOrigin;
                return true;
            }
            return WorldPosition::TryFromAbsolute(origin, result);
        }
    };

    struct ChunkBounds { float minY = 0, maxY = 0; };

    // Fixed-size per-cell scene metadata lives in a backing file. The cache is
    // deliberately independent from height and instance residency so each can
    // be budgeted and evicted without invalidating the other systems.
    struct WorldCellMetadata
    {
        ChunkBounds terrainBounds;
        CellRange trees;
        CellRange rocks;
    };
    static_assert(sizeof(WorldCellMetadata) == 24,
        "World cell metadata file records must remain a stable 24-byte layout");

    class WorldCellMetadataBacking
    {
        struct CacheEntry
        {
            WorldCellMetadata metadata;
            uint64_t lastUse = 0;
        };
        struct LoadRequest
        {
            size_t index = 0;
            double priority = 0.0;
            uint64_t serial = 0;
        };
        struct RequestLater
        {
            bool operator()(const LoadRequest& a, const LoadRequest& b) const
            {
                if (a.priority != b.priority) return a.priority > b.priority;
                return a.serial > b.serial;
            }
        };

    public:
        static constexpr uint64_t kDefaultCacheBudgetBytes = 64ull * 1024ull;

        static std::shared_ptr<WorldCellMetadataBacking> Create(
            const std::vector<WorldCellMetadata>& records,
            uint64_t cacheBudgetBytes = kDefaultCacheBudgetBytes,
            std::string* error = nullptr)
        {
            static std::atomic<uint64_t> nextFileId{ 1 };
            std::error_code ec;
            const std::filesystem::path directory =
                std::filesystem::temp_directory_path(ec) / "OblivionEngineWorldCells";
            if (ec)
            {
                if (error) *error = "Could not locate the temporary directory for scene metadata";
                return {};
            }
            std::filesystem::create_directories(directory, ec);
            if (ec)
            {
                if (error) *error = "Could not create the scene-metadata backing directory";
                return {};
            }
            const uint64_t id = nextFileId.fetch_add(1, std::memory_order_relaxed);
            const uint64_t stamp = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const std::filesystem::path path = directory /
                ("metadata_" + std::to_string(stamp) + "_" + std::to_string(id) + ".bin");
            const uint64_t bytes = static_cast<uint64_t>(records.size()) * sizeof(WorldCellMetadata);
            if (bytes > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
            {
                if (error) *error = "Scene-metadata backing file exceeds the supported size";
                return {};
            }
            {
                std::ofstream output(path, std::ios::binary | std::ios::out | std::ios::trunc);
                if (!output)
                {
                    if (error) *error = "Could not open the scene-metadata backing file";
                    return {};
                }
                if (bytes != 0)
                    output.write(reinterpret_cast<const char*>(records.data()),
                        static_cast<std::streamsize>(bytes));
                output.flush();
                if (!output)
                {
                    output.close();
                    std::filesystem::remove(path, ec);
                    if (error) *error = "Could not write all scene-metadata records";
                    return {};
                }
            }
            const uint64_t actualBytes = std::filesystem::file_size(path, ec);
            if (ec || actualBytes != bytes)
            {
                std::filesystem::remove(path, ec);
                if (error) *error = "Scene-metadata backing file size check failed";
                return {};
            }
            try
            {
                return std::shared_ptr<WorldCellMetadataBacking>(
                    new WorldCellMetadataBacking(path, records.size(), bytes,
                        (std::max)(cacheBudgetBytes, static_cast<uint64_t>(sizeof(WorldCellMetadata)))));
            }
            catch (const std::exception& exception)
            {
                std::filesystem::remove(path, ec);
                if (error) *error = std::string("Could not start scene-metadata streaming: ") + exception.what();
                return {};
            }
        }

        ~WorldCellMetadataBacking()
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_stop = true;
                while (!m_requests.empty()) m_requests.pop();
                m_pending.clear();
            }
            m_requestCv.notify_all();
            if (m_worker.joinable()) m_worker.join();
            std::error_code ignored;
            std::filesystem::remove(m_path, ignored);
        }

        bool TryGetCell(size_t index, WorldCellMetadata& out)
        {
            // Fast path: Build() can prefill the whole metadata set for the
            // active world. CullWorld reads this every frame for visible cells,
            // so avoid a mutex/heap lookup when the full dataset is resident.
            if (m_allResident.load(std::memory_order_acquire) && index < m_all.size())
            {
                out = m_all[index];
                return true;
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto found = m_cache.find(index);
            if (found == m_cache.end()) return false;
            found->second.lastUse = ++m_useClock;
            out = found->second.metadata;
            return true;
        }

        void RequestCell(size_t index, double priority)
        {
            if (index >= m_cellCount || !std::isfinite(priority)) return;
            if (m_allResident.load(std::memory_order_acquire)) return;
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stop || m_cache.find(index) != m_cache.end() || m_inFlight.find(index) != m_inFlight.end())
                return;
            const auto old = m_pending.find(index);
            if (old != m_pending.end() && old->second.priority <= priority) return;
            LoadRequest request{ index, priority, ++m_nextSerial };
            m_pending[index] = request;
            m_requests.push(request);
            m_requestCv.notify_one();
        }

        bool WaitForCell(size_t index, std::chrono::milliseconds timeout)
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            return m_readyCv.wait_for(lock, timeout, [&]()
            {
                return m_cache.find(index) != m_cache.end() || m_stop || !m_lastError.empty();
            }) && m_cache.find(index) != m_cache.end();
        }

        bool ReadCellAt(std::ifstream& input, size_t index, WorldCellMetadata& out) const
        {
            if (index >= m_cellCount) return false;
            const uint64_t offset = static_cast<uint64_t>(index) * sizeof(WorldCellMetadata);
            if (offset > static_cast<uint64_t>((std::numeric_limits<std::streamoff>::max)())) return false;
            input.clear();
            input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
            if (!input) return false;
            input.read(reinterpret_cast<char*>(&out), sizeof(out));
            return static_cast<bool>(input);
        }

        void PrefillIfWithinBudget(const std::vector<WorldCellMetadata>& records)
        {
            const uint64_t bytes = static_cast<uint64_t>(records.size()) * sizeof(WorldCellMetadata);
            if (bytes == 0 || bytes > m_cacheBudgetBytes) return;
            // Publish an immutable full copy first so TryGetCell can take the
            // lock-free fast path. Build() calls this before sharing the world.
            m_all = records;
            m_allResident.store(true, std::memory_order_release);
            std::lock_guard<std::mutex> lock(m_mutex);
            for (size_t i = 0; i < records.size(); ++i)
            {
                if (m_cache.find(i) == m_cache.end())
                    m_cache[i] = CacheEntry{ records[i], ++m_useClock };
            }
        }

        const std::filesystem::path& Path() const { return m_path; }
        uint64_t BackingBytes() const { return m_backingBytes; }
        uint64_t CacheBudgetBytes() const { return m_cacheBudgetBytes; }
        bool AllResident() const { return m_allResident.load(std::memory_order_acquire); }
        uint64_t ResidentBytes() const
        {
            if (m_allResident.load(std::memory_order_acquire))
                return static_cast<uint64_t>(m_all.size()) * sizeof(WorldCellMetadata);
            std::lock_guard<std::mutex> lock(m_mutex);
            return static_cast<uint64_t>(m_cache.size()) * sizeof(WorldCellMetadata);
        }
        uint32_t ResidentCount() const
        {
            if (m_allResident.load(std::memory_order_acquire))
                return static_cast<uint32_t>((std::min<size_t>)(m_all.size(),
                    (std::numeric_limits<uint32_t>::max)()));
            std::lock_guard<std::mutex> lock(m_mutex);
            return static_cast<uint32_t>((std::min<size_t>)(m_cache.size(),
                (std::numeric_limits<uint32_t>::max)()));
        }
        uint32_t PendingCount() const
        {
            if (m_allResident.load(std::memory_order_acquire)) return 0;
            std::lock_guard<std::mutex> lock(m_mutex);
            return static_cast<uint32_t>((std::min<size_t>)(m_pending.size() + m_inFlight.size(),
                (std::numeric_limits<uint32_t>::max)()));
        }
        uint64_t LoadCount() const { std::lock_guard<std::mutex> lock(m_mutex); return m_loadCount; }
        uint64_t EvictionCount() const { std::lock_guard<std::mutex> lock(m_mutex); return m_evictionCount; }
        std::string Error() const { std::lock_guard<std::mutex> lock(m_mutex); return m_lastError; }

    private:
        WorldCellMetadataBacking(std::filesystem::path path, size_t cellCount,
            uint64_t backingBytes, uint64_t cacheBudgetBytes)
            : m_path(std::move(path)), m_cellCount(cellCount),
              m_backingBytes(backingBytes), m_cacheBudgetBytes(cacheBudgetBytes)
        {
            m_worker = std::thread(&WorldCellMetadataBacking::WorkerMain, this);
        }

        void WorkerMain()
        {
            std::ifstream input(m_path, std::ios::binary | std::ios::in);
            if (!input)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_lastError = "Could not open scene-metadata backing file for streaming";
                m_readyCv.notify_all();
                return;
            }
            for (;;)
            {
                LoadRequest request;
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    m_requestCv.wait(lock, [&]() { return m_stop || !m_requests.empty(); });
                    if (m_stop) return;
                    request = m_requests.top();
                    m_requests.pop();
                    const auto pending = m_pending.find(request.index);
                    if (pending == m_pending.end() || pending->second.serial != request.serial)
                        continue;
                    m_pending.erase(pending);
                    if (m_cache.find(request.index) != m_cache.end()) continue;
                    m_inFlight.insert(request.index);
                }

                WorldCellMetadata metadata{};
                const bool loaded = ReadCellAt(input, request.index, metadata);
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_inFlight.erase(request.index);
                    if (!loaded)
                    {
                        m_lastError = "Could not read a complete scene-metadata record";
                    }
                    else
                    {
                        while (!m_cache.empty() &&
                            (static_cast<uint64_t>(m_cache.size()) + 1) * sizeof(WorldCellMetadata) > m_cacheBudgetBytes)
                        {
                            auto oldest = m_cache.begin();
                            for (auto candidate = std::next(m_cache.begin()); candidate != m_cache.end(); ++candidate)
                                if (candidate->second.lastUse < oldest->second.lastUse) oldest = candidate;
                            m_cache.erase(oldest);
                            ++m_evictionCount;
                        }
                        m_cache[request.index] = CacheEntry{ metadata, ++m_useClock };
                        ++m_loadCount;
                    }
                }
                m_readyCv.notify_all();
            }
        }

        std::filesystem::path m_path;
        size_t m_cellCount = 0;
        uint64_t m_backingBytes = 0;
        uint64_t m_cacheBudgetBytes = 0;
        mutable std::mutex m_mutex;
        std::condition_variable m_requestCv;
        std::condition_variable m_readyCv;
        std::priority_queue<LoadRequest, std::vector<LoadRequest>, RequestLater> m_requests;
        std::unordered_map<size_t, LoadRequest> m_pending;
        std::unordered_set<size_t> m_inFlight;
        std::unordered_map<size_t, CacheEntry> m_cache;
        std::vector<WorldCellMetadata> m_all;
        std::atomic<bool> m_allResident{ false };
        std::thread m_worker;
        uint64_t m_nextSerial = 0;
        uint64_t m_useClock = 0;
        uint64_t m_loadCount = 0;
        uint64_t m_evictionCount = 0;
        std::string m_lastError;
        bool m_stop = false;
    };

    // Internal node in the world-cell visibility hierarchy. Bounds use an
    // exclusive maximum cell coordinate so odd-sized maps split without gaps.
    struct WorldCellNode
    {
        int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        float minY = 0.0f, maxY = 0.0f;
        uint32_t children[4] = { ~uint32_t(0), ~uint32_t(0), ~uint32_t(0), ~uint32_t(0) };
        uint8_t childCount = 0;
    };

    struct World
    {
        WorldConfig cfg;
        HeightField hf;
        std::vector<ChunkBounds> bounds;
        std::vector<WorldCellNode> visibilityHierarchy;
        InstanceSet trees, rocks;
        std::shared_ptr<WorldCellMetadataBacking> cellMetadata;

        // World backing data stays in a compact map-local frame. These
        // conversions are the shared boundary between that stable storage
        // frame and exact large-world coordinates used by cameras, tools,
        // terrain cells, and vegetation cells.
        bool TryGetLocalPosition(const WorldPosition& worldPosition, Vec3d& localPosition) const
        {
            WorldPosition worldOrigin;
            return cfg.TryGetRegionOrigin(worldOrigin) &&
                worldPosition.TryDeltaFrom(worldOrigin, localPosition);
        }

        bool TryGetWorldPosition(const Vec3d& localPosition, WorldPosition& worldPosition) const
        {
            WorldPosition candidate;
            if (!cfg.TryGetRegionOrigin(candidate) || !candidate.AddOffset(localPosition))
                return false;
            worldPosition = candidate;
            return true;
        }

        bool TryGetWorldCellOrigin(int cellX, int cellZ, WorldPosition& worldPosition) const
        {
            if (hf.chunks <= 0 || hf.quads <= 0 || !std::isfinite(hf.cell) || hf.cell <= 0.0f ||
                cellX < 0 || cellZ < 0 || cellX >= hf.chunks || cellZ >= hf.chunks)
                return false;

            const double cellWidth = static_cast<double>(hf.quads) * hf.cell;
            return std::isfinite(cellWidth) && cellWidth > 0.0 &&
                TryGetWorldPosition(Vec3d(static_cast<double>(cellX) * cellWidth, 0.0,
                    static_cast<double>(cellZ) * cellWidth), worldPosition);
        }

        bool TryGetCellMetadata(size_t index, WorldCellMetadata& metadata, double priority = 0.0) const
        {
            const size_t expectedCells = hf.chunks > 0 ? static_cast<size_t>(hf.chunks) * hf.chunks : 0;
            if (index >= expectedCells) return false;
            if (bounds.size() == expectedCells && trees.cells.size() == expectedCells &&
                rocks.cells.size() == expectedCells)
            {
                metadata.terrainBounds = bounds[index];
                metadata.trees = trees.cells[index];
                metadata.rocks = rocks.cells[index];
                return true;
            }
            if (!cellMetadata) return false;
            if (cellMetadata->TryGetCell(index, metadata)) return true;
            cellMetadata->RequestCell(index, priority);
            return false;
        }

        uint32_t BuildVisibilityNode(int x0, int z0, int x1, int z1)
        {
            const uint32_t nodeIndex = static_cast<uint32_t>(visibilityHierarchy.size());
            visibilityHierarchy.emplace_back();

            WorldCellNode node;
            node.x0 = x0; node.z0 = z0; node.x1 = x1; node.z1 = z1;
            if (x1 - x0 <= 8 && z1 - z0 <= 8)
            {
                node.minY = FLT_MAX;
                node.maxY = -FLT_MAX;
                for (int z = z0; z < z1; ++z)
                    for (int x = x0; x < x1; ++x)
                    {
                        const ChunkBounds& cell = bounds[static_cast<size_t>(z) * hf.chunks + x];
                        node.minY = std::min(node.minY, cell.minY);
                        node.maxY = std::max(node.maxY, cell.maxY);
                    }
            }
            else
            {
                const int xm = x0 + (x1 - x0) / 2;
                const int zm = z0 + (z1 - z0) / 2;
                int xStarts[2] = { x0, xm };
                int xEnds[2] = { xm, x1 };
                int zStarts[2] = { z0, zm };
                int zEnds[2] = { zm, z1 };
                const int xParts = x1 - x0 > 1 ? 2 : 1;
                const int zParts = z1 - z0 > 1 ? 2 : 1;
                if (xParts == 1) { xStarts[0] = x0; xEnds[0] = x1; }
                if (zParts == 1) { zStarts[0] = z0; zEnds[0] = z1; }

                node.minY = FLT_MAX;
                node.maxY = -FLT_MAX;
                for (int zi = 0; zi < zParts; ++zi)
                    for (int xi = 0; xi < xParts; ++xi)
                    {
                        const uint32_t child = BuildVisibilityNode(
                            xStarts[xi], zStarts[zi], xEnds[xi], zEnds[zi]);
                        node.children[node.childCount++] = child;
                        const WorldCellNode& childNode = visibilityHierarchy[child];
                        node.minY = std::min(node.minY, childNode.minY);
                        node.maxY = std::max(node.maxY, childNode.maxY);
                    }
            }

            visibilityHierarchy[nodeIndex] = node;
            return nodeIndex;
        }

        void BuildVisibilityHierarchy()
        {
            visibilityHierarchy.clear();
            if (hf.chunks <= 0 || bounds.size() != static_cast<size_t>(hf.chunks) * hf.chunks)
                return;

            const size_t leafCount = (static_cast<size_t>(hf.chunks) + 7) / 8;
            visibilityHierarchy.reserve(leafCount * leafCount * 2 + 1);
            BuildVisibilityNode(0, 0, hf.chunks, hf.chunks);
        }

        void Build(const WorldConfig& c)
        {
            cfg = c;
            hf.Generate(c.chunks, c.quads, c.cell, c.heightScale, c.seed);
            const int C = c.chunks;
            bounds.assign((size_t)C * C, ChunkBounds());
            ParallelFor(C, [&](int cz) {
                for (int cx = 0; cx < C; ++cx)
                {
                    float lo = FLT_MAX, hi = -FLT_MAX;
                    for (int z = 0; z <= c.quads; ++z)
                        for (int x = 0; x <= c.quads; ++x)
                        {
                            const float h = hf.Sample(cx * c.quads + x, cz * c.quads + z);
                            lo = std::min(lo, h); hi = std::max(hi, h);
                        }
                    bounds[(size_t)cz * C + cx].minY = lo;
                    bounds[(size_t)cz * C + cx].maxY = hi;
                }
                });
            SpeciesParams tp;
            tp.attemptsPerCell = c.treeAttemptsPerCell; tp.minAlt01 = 0.03f; tp.maxAlt01 = 0.60f;
            tp.minSlopeY = 0.82f; tp.minScale = 0.8f; tp.maxScale = 1.7f;
            tp.unitBoundsRadius = 9.5f; tp.seed = c.seed + 11u;
            trees = GenerateInstances(hf, tp);
            SpeciesParams rp;
            rp.attemptsPerCell = c.rockAttemptsPerCell; rp.minAlt01 = 0.0f; rp.maxAlt01 = 0.95f;
            rp.minSlopeY = 0.55f; rp.minScale = 0.6f; rp.maxScale = 2.6f;
            rp.unitBoundsRadius = 2.0f; rp.seed = c.seed + 23u;
            rocks = GenerateInstances(hf, rp);
            std::string backingError;
            if (!trees.MoveRecordsToBacking(&backingError) ||
                !rocks.MoveRecordsToBacking(&backingError))
                throw std::runtime_error(backingError.empty()
                    ? "Could not move world cells to backing storage" : backingError);
            if (!hf.MoveSamplesToBacking(&backingError))
                throw std::runtime_error(backingError.empty()
                    ? "Could not move height-field samples to backing storage" : backingError);
            BuildVisibilityHierarchy();

            const size_t cellCount = static_cast<size_t>(C) * C;
            std::vector<WorldCellMetadata> records(cellCount);
            for (size_t index = 0; index < cellCount; ++index)
            {
                records[index].terrainBounds = bounds[index];
                records[index].trees = trees.cells[index];
                records[index].rocks = rocks.cells[index];
            }
            // Keep the full metadata set resident for normal world sizes.
            // A budget smaller than the dataset causes per-frame cache thrash
            // (CullWorld requests missing cells every frame while the worker
            // keeps evicting them), which can stall the render thread.
            const uint64_t metadataBytes =
                static_cast<uint64_t>(records.size()) * sizeof(WorldCellMetadata);
            cellMetadata = WorldCellMetadataBacking::Create(records,
                (std::max)(WorldCellMetadataBacking::kDefaultCacheBudgetBytes, metadataBytes), &backingError);
            if (!cellMetadata)
                throw std::runtime_error(backingError.empty()
                    ? "Could not create scene-metadata backing storage" : backingError);
            // Default world is small enough to keep metadata resident; prefill to
            // avoid first-frame streaming churn/stall during zoomed-out culling.
            cellMetadata->PrefillIfWithinBudget(records);
            std::vector<ChunkBounds>().swap(bounds);
            std::vector<CellRange>().swap(trees.cells);
            std::vector<CellRange>().swap(rocks.cells);
        }
    };

    // ----------------------------------------------------------------------------
    //  Visibility: frustum culling + distance based LOD selection (per 64 m cell)
    // ----------------------------------------------------------------------------
    struct CullParams
    {
        float terrainLod[3] = { 220.0f, 520.0f, 1100.0f };   // < : stride 1, 2, 4 ; beyond : stride 8
        float treeLod[3] = { 140.0f, 450.0f, 2200.0f };   // < : LOD0, LOD1, LOD2 ; beyond : not drawn
        float rockLod[2] = { 120.0f, 700.0f };            // < : LOD0, LOD1 ; beyond : not drawn
        float instanceMaxHeight = 16.0f;                      // includes the scaled tree mesh height
    };

    struct CullResult
    {
        std::vector<uint32_t> terrain[4];   // chunk indices per terrain LOD
        std::vector<uint32_t> trees[3];     // cell indices per tree LOD
        std::vector<uint32_t> rocks[2];     // cell indices per rock LOD
        int cellsTotal = 0, cellsVisible = 0;

        void Clear()
        {
            for (auto& v : terrain) v.clear();
            for (auto& v : trees) v.clear();
            for (auto& v : rocks) v.clear();
            cellsTotal = cellsVisible = 0;
        }
    };

    inline int PickLod(float d, const float* limits, int count)   // returns -1 when d is beyond the last limit
    {
        for (int i = 0; i < count; ++i)
            if (d < limits[i]) return i;
        return -1;
    }

    inline void CullWorldCell(const World& w, const Frustum& fr, const Vec3& cam,
        const CullParams& cp, CullResult& out, int cx, int cz, float cellWidth,
        float fallbackMinY, float fallbackMaxY)
    {
        const size_t idx = static_cast<size_t>(cz) * w.hf.chunks + cx;
        WorldCellMetadata metadata{};
        const float centerX = (static_cast<float>(cx) + 0.5f) * cellWidth;
        const float centerZ = (static_cast<float>(cz) + 0.5f) * cellWidth;
        const double dx = static_cast<double>(centerX) - cam.x;
        const double dz = static_cast<double>(centerZ) - cam.z;
        const double metadataPriority = dx * dx + dz * dz;
        const bool metadataReady = w.TryGetCellMetadata(idx, metadata, metadataPriority);
        const float minY = metadataReady ? metadata.terrainBounds.minY : fallbackMinY;
        const float maxY = metadataReady ? metadata.terrainBounds.maxY : fallbackMaxY;
        const Vec3 mn(static_cast<float>(cx) * cellWidth, minY, static_cast<float>(cz) * cellWidth);
        const Vec3 mx(static_cast<float>(cx + 1) * cellWidth, maxY + cp.instanceMaxHeight,
            static_cast<float>(cz + 1) * cellWidth);
        if (!fr.IntersectsAABB(mn, mx)) return;

        if (out.cellsVisible < (std::numeric_limits<int>::max)())
            ++out.cellsVisible;
        const float d = DistPointAABB(cam, mn, mx);
        int terrainLod = PickLod(d, cp.terrainLod, 3);
        if (terrainLod < 0) terrainLod = 3;
        out.terrain[terrainLod].push_back(static_cast<uint32_t>(idx));

        if (metadataReady && metadata.trees.count)
        {
            const int lod = PickLod(d, cp.treeLod, 3);
            if (lod >= 0) out.trees[lod].push_back(static_cast<uint32_t>(idx));
        }
        if (metadataReady && metadata.rocks.count)
        {
            const int lod = PickLod(d, cp.rockLod, 2);
            if (lod >= 0) out.rocks[lod].push_back(static_cast<uint32_t>(idx));
        }
    }

    inline void CullWorldNode(const World& w, const Frustum& fr, const Vec3& cam,
        const CullParams& cp, CullResult& out, uint32_t nodeIndex, float cellWidth)
    {
        if (nodeIndex >= w.visibilityHierarchy.size()) return;
        const WorldCellNode& node = w.visibilityHierarchy[nodeIndex];
        const Vec3 mn(static_cast<float>(node.x0) * cellWidth, node.minY,
            static_cast<float>(node.z0) * cellWidth);
        const Vec3 mx(static_cast<float>(node.x1) * cellWidth, node.maxY + cp.instanceMaxHeight,
            static_cast<float>(node.z1) * cellWidth);
        if (!fr.IntersectsAABB(mn, mx)) return;

        if (node.childCount == 0)
        {
            for (int z = node.z0; z < node.z1; ++z)
                for (int x = node.x0; x < node.x1; ++x)
                    CullWorldCell(w, fr, cam, cp, out, x, z, cellWidth, node.minY, node.maxY);
            return;
        }

        for (uint8_t i = 0; i < node.childCount; ++i)
            CullWorldNode(w, fr, cam, cp, out, node.children[i], cellWidth);
    }

    inline void CullWorld(const World& w, const Frustum& fr, const Vec3& cam, const CullParams& cp, CullResult& out)
    {
        out.Clear();
        const int C = w.hf.chunks;
        if (C <= 0) return;
        const float cw = (float)w.hf.quads * w.hf.cell;
        const uint64_t totalCells = static_cast<uint64_t>(C) * static_cast<uint64_t>(C);
        out.cellsTotal = static_cast<int>((std::min)(totalCells,
            static_cast<uint64_t>((std::numeric_limits<int>::max)())));

        const size_t expectedCells = static_cast<size_t>(C) * C;
        const bool residentMetadata = w.bounds.size() == expectedCells &&
            w.trees.cells.size() == expectedCells && w.rocks.cells.size() == expectedCells;
        if (!residentMetadata && (!w.cellMetadata || w.cellMetadata->BackingBytes() !=
            static_cast<uint64_t>(expectedCells) * sizeof(WorldCellMetadata)))
            return;

        if (!w.visibilityHierarchy.empty())
        {
            CullWorldNode(w, fr, cam, cp, out, 0, cw);
            return;
        }

        // Keep manually assembled or older worlds renderable if they lack a
        // prebuilt hierarchy; the normal World::Build path always has one.
        for (int cz = 0; cz < C; ++cz)
            for (int cx = 0; cx < C; ++cx)
            {
                const size_t index = static_cast<size_t>(cz) * C + cx;
                const float minY = residentMetadata ? w.bounds[index].minY : 0.0f;
                const float maxY = residentMetadata ? w.bounds[index].maxY : 0.0f;
                CullWorldCell(w, fr, cam, cp, out, cx, cz, cw, minY, maxY);
            }
    }

} // namespace ob
