#pragma once

// ============================================================================
// OblivionMeshProcessing.h
// OBLIVION - CPU mesh preprocessing, validation, optimization, and statistics.
//
// This module operates on the renderer's canonical interleaved vertex layout:
//   float3 position, float3 normal, float3 color, float2 uv  (11 floats).
//
// It is intentionally D3D11/asset-format agnostic except for that layout.
// The output is safe to upload to GPU buffers and to feed into CLOD building.
//
// Conventions:
//   - Left-handed, +Y up, +Z forward (positions/normals are treated as vectors).
//   - Row-vector math is used elsewhere; this module only processes mesh data.
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ob
{
    struct MeshProcessingStats
    {
        uint32_t inputVertices = 0;
        uint32_t inputIndices = 0;
        uint32_t inputTriangles = 0;
        uint32_t outputVertices = 0;
        uint32_t outputIndices = 0;
        uint32_t outputTriangles = 0;
        uint32_t removedDegenerateTriangles = 0;
        uint32_t removedInvalidIndexTriangles = 0;
        uint32_t removedNonFiniteVertices = 0;
        uint32_t deduplicatedVertices = 0;
        uint32_t optimizedVertexCache = 0; // 1 when cache optimization ran
        uint32_t optimizedVertexFetch = 0; // 1 when fetch optimization ran
        bool     normalsGenerated = false;
        bool     boundsValid = false;
        float    boundingSphereRadius = 0.0f;
        float    aabbMin[3] = { 0,0,0 };
        float    aabbMax[3] = { 0,0,0 };
    };

    struct MeshProcessingSettings
    {
        bool validate = true;
        bool removeDegenerateTriangles = true;
        bool deduplicateVertices = true;
        bool optimizeVertexCache = true;
        bool optimizeVertexFetch = true;
        bool generateMissingNormals = true;
        bool normalizeNormals = true;
        float degenerateAreaEpsilon = 1.0e-20f;
        uint32_t vertexCacheSize = 32; // post-transform cache model
    };

    struct MeshProcessingResult
    {
        std::vector<float> vertices;   // 11 floats per vertex
        std::vector<uint32_t> indices;
        MeshProcessingStats stats;
        std::string error;
        bool ok = false;
    };

    namespace meshproc_detail
    {
        inline bool IsFiniteFloat(float v) { return std::isfinite(v) != 0; }

        inline bool IsFiniteVertex(const float* v)
        {
            for (int i = 0; i < 11; ++i)
                if (!IsFiniteFloat(v[i])) return false;
            return true;
        }

        inline void Normalize3(float& x, float& y, float& z)
        {
            const double l2 = static_cast<double>(x) * x + static_cast<double>(y) * y + static_cast<double>(z) * z;
            if (l2 > 1.0e-20 && std::isfinite(l2))
            {
                const float inv = static_cast<float>(1.0 / std::sqrt(l2));
                x *= inv; y *= inv; z *= inv;
            }
            else
            {
                x = 0.0f; y = 1.0f; z = 0.0f;
            }
        }

        inline void Cross3(float ax, float ay, float az, float bx, float by, float bz,
            float& rx, float& ry, float& rz)
        {
            rx = ay * bz - az * by;
            ry = az * bx - ax * bz;
            rz = ax * by - ay * bx;
        }

        struct VertexKey
        {
            // Full attribute identity for deduplication. Float bits are compared
            // exactly; callers should sanitize NaNs before dedup.
            uint32_t bits[11]{};

            bool operator==(const VertexKey& o) const
            {
                return std::memcmp(bits, o.bits, sizeof(bits)) == 0;
            }
        };

        struct VertexKeyHash
        {
            size_t operator()(const VertexKey& k) const noexcept
            {
                // FNV-1a over raw bits.
                uint64_t h = 14695981039346656037ull;
                for (int i = 0; i < 11; ++i)
                {
                    const uint32_t v = k.bits[i];
                    for (int b = 0; b < 4; ++b)
                    {
                        h ^= static_cast<uint64_t>((v >> (b * 8)) & 0xFFu);
                        h *= 1099511628211ull;
                    }
                }
                return static_cast<size_t>(h);
            }
        };

        inline VertexKey MakeKey(const float* v)
        {
            VertexKey k;
            for (int i = 0; i < 11; ++i)
                std::memcpy(&k.bits[i], &v[i], sizeof(uint32_t));
            return k;
        }

        inline bool TriangleAreaIsDegenerate(const float* a, const float* b, const float* c, float eps)
        {
            const float abx = b[0] - a[0], aby = b[1] - a[1], abz = b[2] - a[2];
            const float acx = c[0] - a[0], acy = c[1] - a[1], acz = c[2] - a[2];
            float nx, ny, nz;
            Cross3(abx, aby, abz, acx, acy, acz, nx, ny, nz);
            const double area2 = static_cast<double>(nx) * nx + static_cast<double>(ny) * ny + static_cast<double>(nz) * nz;
            return !(area2 > static_cast<double>(eps));
        }

        // --- Vertex cache optimization (Forsyth-style linear scoring) ---
        struct CacheVertex
        {
            int cachePosition = -1;
            float score = 0.0f;
            uint32_t activeTriangleCount = 0;
            std::vector<uint32_t> triangles;
        };

        inline float CachePositionScore(int cachePos, uint32_t cacheSize)
        {
            if (cachePos < 0) return 0.0f;
            if (cachePos >= static_cast<int>(cacheSize)) return 0.0f;
            // Approximate the classic table for a 32-entry cache; clamp for others.
            static const float table[32] = {
                0.75f,0.75f,0.75f,
                0.70f,0.68f,0.66f,0.64f,0.62f,0.60f,0.58f,0.56f,0.54f,0.52f,0.50f,
                0.48f,0.46f,0.44f,0.42f,0.40f,0.38f,0.36f,0.34f,0.32f,0.30f,0.28f,
                0.26f,0.24f,0.22f,0.20f,0.18f,0.16f
            };
            const int idx = (cachePos < 32) ? cachePos : 31;
            return table[idx];
        }

        inline float VertexValenceScore(uint32_t activeTriangleCount)
        {
            if (activeTriangleCount == 0) return -1.0f;
            const float valenceBoostScale = 2.0f;
            const float valenceBoostPower = 0.5f;
            return valenceBoostScale * std::pow(1.0f / static_cast<float>(activeTriangleCount), valenceBoostPower);
        }

        inline float VertexScore(const CacheVertex& v, uint32_t cacheSize)
        {
            if (v.activeTriangleCount == 0) return -1.0f;
            return CachePositionScore(v.cachePosition, cacheSize) + VertexValenceScore(v.activeTriangleCount);
        }

        inline void OptimizeVertexCacheIndices(std::vector<uint32_t>& indices, uint32_t vertexCount, uint32_t cacheSize)
        {
            if (indices.size() < 3 || indices.size() % 3 != 0 || vertexCount == 0) return;
            cacheSize = std::clamp<uint32_t>(cacheSize, 12, 64);
            const uint32_t triCount = static_cast<uint32_t>(indices.size() / 3);

            std::vector<CacheVertex> verts(vertexCount);
            for (uint32_t t = 0; t < triCount; ++t)
            {
                for (int c = 0; c < 3; ++c)
                {
                    const uint32_t v = indices[t * 3 + c];
                    if (v < vertexCount)
                    {
                        verts[v].triangles.push_back(t);
                        verts[v].activeTriangleCount++;
                    }
                }
            }
            for (uint32_t v = 0; v < vertexCount; ++v)
                verts[v].score = VertexScore(verts[v], cacheSize);

            std::vector<uint8_t> triEmitted(triCount, 0);
            std::vector<float> triScore(triCount, 0.0f);
            auto computeTriScore = [&](uint32_t t) -> float {
                const uint32_t a = indices[t * 3 + 0], b = indices[t * 3 + 1], c = indices[t * 3 + 2];
                if (a >= vertexCount || b >= vertexCount || c >= vertexCount) return -1.0f;
                return verts[a].score + verts[b].score + verts[c].score;
            };
            for (uint32_t t = 0; t < triCount; ++t) triScore[t] = computeTriScore(t);

            std::vector<uint32_t> out;
            out.reserve(indices.size());
            std::vector<int32_t> cache;
            cache.reserve(cacheSize + 3);

            uint32_t emitted = 0;
            auto pushToCache = [&](int32_t vtx)
            {
                for (size_t i = 0; i < cache.size(); ++i)
                {
                    if (cache[i] == vtx) { cache.erase(cache.begin() + static_cast<ptrdiff_t>(i)); break; }
                }
                cache.insert(cache.begin(), vtx);
                if (cache.size() > cacheSize) cache.resize(cacheSize);
            };

            while (emitted < triCount)
            {
                uint32_t cur = UINT32_MAX;
                float curScore = -2.0f;
                for (int32_t cv : cache)
                {
                    if (cv < 0 || static_cast<uint32_t>(cv) >= vertexCount) continue;
                    for (uint32_t t : verts[static_cast<uint32_t>(cv)].triangles)
                    {
                        if (!triEmitted[t] && triScore[t] > curScore) { curScore = triScore[t]; cur = t; }
                    }
                }
                if (cur == UINT32_MAX)
                {
                    for (uint32_t t = 0; t < triCount; ++t)
                    {
                        if (!triEmitted[t] && triScore[t] > curScore) { curScore = triScore[t]; cur = t; }
                    }
                    if (cur == UINT32_MAX) break;
                }

                const uint32_t ia = indices[cur * 3 + 0];
                const uint32_t ib = indices[cur * 3 + 1];
                const uint32_t ic = indices[cur * 3 + 2];
                out.push_back(ia); out.push_back(ib); out.push_back(ic);
                triEmitted[cur] = 1;
                ++emitted;

                pushToCache(static_cast<int32_t>(ia));
                pushToCache(static_cast<int32_t>(ib));
                pushToCache(static_cast<int32_t>(ic));

                auto decActive = [&](uint32_t v) { if (v < vertexCount && verts[v].activeTriangleCount > 0) verts[v].activeTriangleCount--; };
                decActive(ia); decActive(ib); decActive(ic);

                std::vector<uint32_t> touched;
                touched.reserve(cache.size() + 3);
                for (int32_t cv : cache) if (cv >= 0 && static_cast<uint32_t>(cv) < vertexCount) touched.push_back(static_cast<uint32_t>(cv));
                touched.push_back(ia); touched.push_back(ib); touched.push_back(ic);
                std::sort(touched.begin(), touched.end());
                touched.erase(std::unique(touched.begin(), touched.end()), touched.end());

                for (uint32_t v : touched)
                {
                    verts[v].cachePosition = -1;
                    for (size_t i = 0; i < cache.size(); ++i)
                        if (cache[i] == static_cast<int32_t>(v)) { verts[v].cachePosition = static_cast<int>(i); break; }
                    verts[v].score = VertexScore(verts[v], cacheSize);
                }
                for (uint32_t v : touched)
                {
                    for (uint32_t t : verts[v].triangles)
                    {
                        if (!triEmitted[t]) triScore[t] = computeTriScore(t);
                    }
                }
            }

            if (out.size() == indices.size()) indices.swap(out);
        }
    } // namespace meshproc_detail

    inline MeshProcessingResult PreprocessMesh(
        const std::vector<float>& inputVertices,
        const std::vector<uint32_t>& inputIndices,
        const MeshProcessingSettings& settings = {})
    {
        MeshProcessingResult out;
        out.stats.inputVertices = static_cast<uint32_t>(inputVertices.size() / 11);
        out.stats.inputIndices = static_cast<uint32_t>(inputIndices.size());
        out.stats.inputTriangles = static_cast<uint32_t>(inputIndices.size() / 3);

        if (inputVertices.empty() || inputIndices.empty()) { out.error = "Mesh has no vertices or indices."; return out; }
        if (inputVertices.size() % 11 != 0) { out.error = "Mesh vertex buffer is not a multiple of 11 floats."; return out; }
        if (inputIndices.size() % 3 != 0) { out.error = "Mesh index buffer is not a multiple of 3."; return out; }

        const size_t inVertCount = inputVertices.size() / 11;
        if (inVertCount > static_cast<size_t>((std::numeric_limits<uint32_t>::max)())) { out.error = "Mesh has too many vertices."; return out; }

        std::vector<float> verts = inputVertices;
        std::vector<uint8_t> vertexValid(inVertCount, 1);
        for (size_t i = 0; i < inVertCount; ++i)
        {
            float* v = &verts[i * 11];
            if (!meshproc_detail::IsFiniteVertex(v))
            {
                vertexValid[i] = 0;
                out.stats.removedNonFiniteVertices++;
                std::fill(v, v + 11, 0.0f);
                v[4] = 1.0f; v[6] = 1.0f; v[7] = 1.0f; v[8] = 1.0f;
                continue;
            }
            if (settings.normalizeNormals) meshproc_detail::Normalize3(v[3], v[4], v[5]);
        }

        std::vector<uint32_t> indices;
        indices.reserve(inputIndices.size());
        for (size_t t = 0; t + 2 < inputIndices.size(); t += 3)
        {
            const uint32_t a = inputIndices[t + 0];
            const uint32_t b = inputIndices[t + 1];
            const uint32_t c = inputIndices[t + 2];
            if (a >= inVertCount || b >= inVertCount || c >= inVertCount || !vertexValid[a] || !vertexValid[b] || !vertexValid[c])
            { out.stats.removedInvalidIndexTriangles++; continue; }
            if (a == b || b == c || c == a) { out.stats.removedDegenerateTriangles++; continue; }
            if (settings.removeDegenerateTriangles &&
                meshproc_detail::TriangleAreaIsDegenerate(&verts[a * 11], &verts[b * 11], &verts[c * 11], settings.degenerateAreaEpsilon))
            { out.stats.removedDegenerateTriangles++; continue; }
            indices.push_back(a); indices.push_back(b); indices.push_back(c);
        }

        if (indices.empty()) { out.error = "Mesh has no valid triangles after validation."; return out; }

        // Generate missing normals from area-weighted face normals.
        if (settings.generateMissingNormals)
        {
            std::vector<double> accum(verts.size(), 0.0);
            std::vector<uint8_t> hadNormal(inVertCount, 0);
            for (size_t i = 0; i < inVertCount; ++i)
            {
                const float nx = verts[i * 11 + 3], ny = verts[i * 11 + 4], nz = verts[i * 11 + 5];
                hadNormal[i] = ((static_cast<double>(nx)*nx + static_cast<double>(ny)*ny + static_cast<double>(nz)*nz) > 1.0e-12) ? 1 : 0;
            }
            bool anyMissing = false;
            for (size_t t = 0; t + 2 < indices.size(); t += 3)
            {
                const uint32_t ia = indices[t], ib = indices[t + 1], ic = indices[t + 2];
                if (!hadNormal[ia] || !hadNormal[ib] || !hadNormal[ic]) anyMissing = true;
                const float* a = &verts[ia * 11]; const float* b = &verts[ib * 11]; const float* c = &verts[ic * 11];
                const float abx = b[0]-a[0], aby = b[1]-a[1], abz = b[2]-a[2];
                const float acx = c[0]-a[0], acy = c[1]-a[1], acz = c[2]-a[2];
                float nx, ny, nz; meshproc_detail::Cross3(abx,aby,abz, acx,acy,acz, nx,ny,nz);
                for (uint32_t idxV : { ia, ib, ic }) { if (hadNormal[idxV]) continue; accum[idxV*11+3]+=nx; accum[idxV*11+4]+=ny; accum[idxV*11+5]+=nz; }
            }
            if (anyMissing)
            {
                out.stats.normalsGenerated = true;
                for (size_t i = 0; i < inVertCount; ++i)
                {
                    if (hadNormal[i]) continue;
                    float nx = static_cast<float>(accum[i*11+3]), ny = static_cast<float>(accum[i*11+4]), nz = static_cast<float>(accum[i*11+5]);
                    meshproc_detail::Normalize3(nx, ny, nz);
                    verts[i*11+3]=nx; verts[i*11+4]=ny; verts[i*11+5]=nz;
                }
            }
        }

        // Deduplicate by full-attribute identity.
        std::vector<float> dedupVerts;
        std::vector<uint32_t> dedupIndices;
        dedupIndices.reserve(indices.size());
        if (settings.deduplicateVertices)
        {
            dedupVerts.reserve(verts.size());
            std::unordered_map<meshproc_detail::VertexKey, uint32_t, meshproc_detail::VertexKeyHash> map;
            map.reserve(inVertCount);
            std::vector<uint32_t> remap(inVertCount, UINT32_MAX);
            for (uint32_t idxV : indices)
            {
                uint32_t newIndex = remap[idxV];
                if (newIndex == UINT32_MAX)
                {
                    const float* v = &verts[static_cast<size_t>(idxV) * 11];
                    auto key = meshproc_detail::MakeKey(v);
                    auto found = map.find(key);
                    if (found != map.end()) { newIndex = found->second; }
                    else { newIndex = static_cast<uint32_t>(dedupVerts.size() / 11); dedupVerts.insert(dedupVerts.end(), v, v + 11); map.emplace(key, newIndex); }
                    remap[idxV] = newIndex;
                }
                dedupIndices.push_back(newIndex);
            }
            out.stats.deduplicatedVertices = static_cast<uint32_t>(inVertCount > dedupVerts.size()/11 ? inVertCount - (dedupVerts.size()/11) : 0);
        }
        else
        {
            dedupVerts = verts;
            dedupIndices = indices;
        }

        if (dedupIndices.empty() || dedupVerts.empty()) { out.error = "Mesh lost all geometry during preprocessing."; return out; }

        if (settings.optimizeVertexCache && dedupIndices.size() >= 3)
        {
            meshproc_detail::OptimizeVertexCacheIndices(dedupIndices, static_cast<uint32_t>(dedupVerts.size() / 11), settings.vertexCacheSize);
            out.stats.optimizedVertexCache = 1;
        }

        if (settings.optimizeVertexFetch)
        {
            const uint32_t vCount = static_cast<uint32_t>(dedupVerts.size() / 11);
            std::vector<uint32_t> remap(vCount, UINT32_MAX);
            std::vector<float> newVerts;
            newVerts.reserve(dedupVerts.size());
            uint32_t next = 0;
            for (uint32_t& idxV : dedupIndices)
            {
                if (idxV >= vCount) { out.error = "Index out of range during vertex fetch optimization."; return out; }
                uint32_t mapped = remap[idxV];
                if (mapped == UINT32_MAX)
                {
                    mapped = next++;
                    remap[idxV] = mapped;
                    const float* src = &dedupVerts[static_cast<size_t>(idxV) * 11];
                    newVerts.insert(newVerts.end(), src, src + 11);
                }
                idxV = mapped;
            }
            dedupVerts.swap(newVerts);
            out.stats.optimizedVertexFetch = 1;
        }

        // Bounds.
        {
            float minP[3] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
            float maxP[3] = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max() };
            double cx = 0, cy = 0, cz = 0;
            const size_t vCount = dedupVerts.size() / 11;
            for (size_t i = 0; i < vCount; ++i)
            {
                const float* v = &dedupVerts[i * 11];
                minP[0] = (std::min)(minP[0], v[0]); minP[1] = (std::min)(minP[1], v[1]); minP[2] = (std::min)(minP[2], v[2]);
                maxP[0] = (std::max)(maxP[0], v[0]); maxP[1] = (std::max)(maxP[1], v[1]); maxP[2] = (std::max)(maxP[2], v[2]);
                cx += v[0]; cy += v[1]; cz += v[2];
            }
            cx /= static_cast<double>(vCount); cy /= static_cast<double>(vCount); cz /= static_cast<double>(vCount);
            double r2 = 0.0;
            for (size_t i = 0; i < vCount; ++i)
            {
                const float* v = &dedupVerts[i * 11];
                const double dx = v[0] - cx, dy = v[1] - cy, dz = v[2] - cz;
                r2 = (std::max)(r2, dx * dx + dy * dy + dz * dz);
            }
            out.stats.boundsValid = true;
            out.stats.boundingSphereRadius = static_cast<float>(std::sqrt(r2));
            std::copy(minP, minP + 3, out.stats.aabbMin);
            std::copy(maxP, maxP + 3, out.stats.aabbMax);
        }

        out.vertices = std::move(dedupVerts);
        out.indices = std::move(dedupIndices);
        out.stats.outputVertices = static_cast<uint32_t>(out.vertices.size() / 11);
        out.stats.outputIndices = static_cast<uint32_t>(out.indices.size());
        out.stats.outputTriangles = static_cast<uint32_t>(out.indices.size() / 3);
        out.ok = (out.stats.outputVertices > 0 && out.stats.outputTriangles > 0);
        if (!out.ok) out.error = "Mesh preprocessing produced empty output.";
        return out;
    }
}
