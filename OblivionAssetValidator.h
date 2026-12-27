#pragma once

// =============================================================================
//  OblivionAssetValidator.h
//  Standalone, deterministic, GUI-free asset validation and quality reporting
//  subsystem for OBLIVION Game Engine (Direct3D 11 FL11 target).
//
//  Design goals:
//   - Zero third-party dependencies (C++20 STL + Windows WIC/OLE only).
//   - Isolated from Renderer.h / OblivionTexture.h / OblivionStressAssets.h
//     so it can be built, tested, and integrated independently.
//   - Streaming OBJ parser for very large assets (e.g. 244 MiB bush_rose.obj)
//     with bounded memory caps.
//   - Real image inspection (actual decoded dimensions, pixel format, channel
//     count, alpha usage, normal-map sanity, DDS header/payload checks).
//   - Deterministic JSON and human-readable Markdown report generation.
//   - All memory figures are explicitly labeled as ESTIMATES (not queried GPU
//     driver allocation bytes).
// =============================================================================

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <dxgiformat.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace ob::validation
{
    // -------------------------------------------------------------------------
    //  Constants matching OBLIVION's D3D11 FL11 renderer conventions
    //  (verified from Renderer.h / OblivionObjImporter.h / OblivionTexture.h).
    // -------------------------------------------------------------------------
    inline constexpr uint32_t kRendererVertexStrideBytes = 44; // 11 floats: pos3+nrm3+col3+uv2
    inline constexpr uint32_t kRendererIndexStrideBytes  = 4;  // DXGI_FORMAT_R32_UINT
    inline constexpr bool     kRendererHasVertexTangents = false;
    inline constexpr bool     kRendererHasSecondaryUV    = false;
    inline constexpr bool     kRendererSupportsFullPBR   = true;  // LightingPBR (GGX/Smith/Schlick) wired in Renderer.h HLSL; all 6 map channels consumed
    inline constexpr uint32_t kD3D11MaxTex2DDim          = 16384;
    inline constexpr uint32_t kEngineDefaultMaxTexDim    = 4096;

    // -------------------------------------------------------------------------
    //  Severity & Diagnostics
    // -------------------------------------------------------------------------
    enum class Severity : uint8_t
    {
        Info = 0,
        Warning = 1,
        Error = 2
    };

    inline const char* SeverityToString(Severity s)
    {
        switch (s)
        {
        case Severity::Info:    return "info";
        case Severity::Warning: return "warning";
        case Severity::Error:   return "error";
        }
        return "unknown";
    }

    struct Diagnostic
    {
        Severity    severity = Severity::Info;
        std::string domain;   // geometry, texture, material, manifest, budget, format, pipeline
        std::string code;     // stable machine-readable code e.g. TEX_GLOSS_AS_ROUGHNESS
        std::string asset;    // asset label or file stem (empty for global)
        std::string path;     // relevant path (optional)
        std::string message;  // human-readable explanation
    };

    // -------------------------------------------------------------------------
    //  Engine 12-Category Support Matrix (no fake importers)
    // -------------------------------------------------------------------------
    enum class CategorySupport : uint8_t
    {
        SupportedViaObj,
        PartialViaObj,
        SourceOnly,
        PlannedUnsupported
    };

    inline const char* CategorySupportToString(CategorySupport s)
    {
        switch (s)
        {
        case CategorySupport::SupportedViaObj:    return "supported_via_obj";
        case CategorySupport::PartialViaObj:      return "partial_via_obj";
        case CategorySupport::SourceOnly:         return "source_only";
        case CategorySupport::PlannedUnsupported: return "planned_unsupported";
        }
        return "unknown";
    }

    struct CategorySpec
    {
        const char*     name;
        CategorySupport support;
        const char*     formats;
        const char*     notes;
        uint32_t        recommendedMaxTrisFull;
        uint32_t        recommendedMaxTrisProxy;
        uint32_t        recommendedMaxTexDim;
    };

    inline const std::array<CategorySpec, 12>& GetAssetCategoryRegistry()
    {
        static const std::array<CategorySpec, 12> kRegistry = {{
            { "Trees and vegetation",        CategorySupport::PartialViaObj,      "OBJ (+MTL metadata), GLB source only", "Single-material OBJ path; foliage MASK/BLEND + shadow alpha cutout not fully wired in depth-only shadow pass.", 250000, 35000, 4096 },
            { "Grass and bushes",            CategorySupport::PartialViaObj,      "OBJ (+MTL metadata), GLB source only", "High instance counts require proxy meshes + instancing; double-sided/cutout shadows pending.",                     25000,  5000,  2048 },
            { "Rocks, mountains and cliffs", CategorySupport::SupportedViaObj,    "OBJ (+MTL metadata), GLB source only", "Static opaque meshes fit OBJ + CLOD + instancing best; normal/roughness/metal maps still pending full shader PBR.", 100000, 15000, 4096 },
            { "Terrain and landscape assets",CategorySupport::PartialViaObj,      "Procedural heightfield (engine), OBJ rocks/props", "Terrain uses dedicated heightfield path (not OBJ); vertex-color terrain shader lacks full PBR splat.",   500000, 64000, 4096 },
            { "Architecture and interiors",  CategorySupport::PartialViaObj,      "OBJ (static only)",                    "Multi-material OBJ submeshes and UV2 lightmaps are not imported by OblivionObjImporter.h.",                        300000, 40000, 4096 },
            { "Furniture and props",         CategorySupport::SupportedViaObj,    "OBJ (+MTL metadata)",                  "Static single-material props supported via OBJ; multi-material props must be pre-split.",                           50000, 10000, 2048 },
            { "Weapons and equipment",       CategorySupport::PartialViaObj,      "OBJ (static mesh only)",               "No skeletal attachments, sockets, or PBR metallic/roughness shader parity yet.",                                    40000,  8000, 2048 },
            { "Vehicles",                    CategorySupport::PartialViaObj,      "OBJ (static hull only)",               "No wheel rig, physics collider import, or multi-material OBJ support yet.",                                        150000, 25000, 4096 },
            { "Characters and creatures",    CategorySupport::PlannedUnsupported, "None (skinning/rigging unimplemented)","Requires glTF/FBX importer, bone weights, skinning matrices, and skeleton validation.",                              100000, 20000, 4096 },
            { "Animated meshes",             CategorySupport::PlannedUnsupported, "None (animation unimplemented)",       "Requires keyframe/clip importer and skeletal/morph evaluation.",                                                   100000, 20000, 4096 },
            { "Water-related assets",        CategorySupport::PlannedUnsupported, "None (water shader unimplemented)",    "No refraction/reflection/flow-map material path or water mesh importer yet.",                                       50000, 10000, 2048 },
            { "Particle and environmental effects", CategorySupport::PlannedUnsupported, "None (VFX system unimplemented)", "No flipbook/particle asset importer or GPU particle renderer yet.",                                                 10000,  2000, 1024 }
        }};
        return kRegistry;
    }

    inline std::string NormalizeLower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    inline std::string ToUtf8(const std::filesystem::path& p)
    {
        auto u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }

    inline std::filesystem::path FromUtf8(std::string_view s)
    {
        if (s.empty()) return {};
        int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (needed <= 0) return std::filesystem::path(std::string(s));
        std::wstring ws(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), ws.data(), needed);
        return std::filesystem::path(std::move(ws));
    }

    inline std::string NormalizePathKey(const std::filesystem::path& p)
    {
        std::error_code ec;
        // Compare paths in one coordinate space. Manifests may store absolute
        // paths while directory scans receive a relative root (or vice versa).
        // Both paths are interpreted against the process working directory by
        // the file readers, so absolute + lexical normalization preserves that
        // behavior while making deduplication and orphan detection consistent.
        auto normalized = std::filesystem::absolute(p, ec);
        if (ec)
        {
            ec.clear();
            normalized = p;
        }
        auto lex = normalized.lexically_normal();
        std::string s = ToUtf8(lex);
        std::replace(s.begin(), s.end(), '/', '\\');
        return NormalizeLower(std::move(s));
    }

    // FNV-1a 64-bit hash (deterministic across runs/platforms)
    inline uint64_t Fnv1aUpdate(uint64_t hash, const void* data, size_t len)
    {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i)
        {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        return hash;
    }

    inline std::string HexU64(uint64_t v)
    {
        char buf[17];
        std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
        return std::string(buf);
    }

    inline bool HashFileContents(const std::filesystem::path& path, uint64_t& outHash, uint64_t& outSize)
    {
        outHash = 14695981039346656037ull;
        outSize = 0;
        std::FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
            return false;
        std::vector<uint8_t> buf(1u << 18); // 256 KiB
        while (true)
        {
            size_t n = std::fread(buf.data(), 1, buf.size(), f);
            if (n > 0)
            {
                outHash = Fnv1aUpdate(outHash, buf.data(), n);
                outSize += n;
            }
            if (n < buf.size())
            {
                bool ok = (std::ferror(f) == 0);
                std::fclose(f);
                return ok;
            }
        }
    }

    inline bool ReadFileBinary(const std::filesystem::path& path, std::vector<uint8_t>& out, uint64_t maxBytes = 64ull * 1024ull * 1024ull)
    {
        out.clear();
        std::error_code ec;
        auto sz = std::filesystem::file_size(path, ec);
        if (ec || sz > maxBytes)
            return false;
        std::FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
            return false;
        out.resize(static_cast<size_t>(sz));
        bool ok = true;
        if (sz > 0)
        {
            size_t read = std::fread(out.data(), 1, static_cast<size_t>(sz), f);
            ok = (read == static_cast<size_t>(sz));
        }
        std::fclose(f);
        if (!ok) out.clear();
        return ok;
    }

    inline std::string FileExtensionLower(const std::filesystem::path& p)
    {
        return NormalizeLower(ToUtf8(p.extension()));
    }

    inline std::string FormatBytes(uint64_t b)
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2);
        if (b >= (1ull << 30)) oss << (static_cast<double>(b) / (1ull << 30)) << " GiB";
        else if (b >= (1ull << 20)) oss << (static_cast<double>(b) / (1ull << 20)) << " MiB";
        else if (b >= (1ull << 10)) oss << (static_cast<double>(b) / (1ull << 10)) << " KiB";
        else oss << b << " B";
        return oss.str();
    }

    // -------------------------------------------------------------------------
    //  Validation Budgets (RTX 3050 Laptop 4 GiB VRAM default)
    // -------------------------------------------------------------------------
    struct ValidationBudgets
    {
        std::string profileName              = "rtx3050_laptop_4gb";
        uint64_t    gpuTextureBudgetBytes    = 1536ull * 1024ull * 1024ull; // 1.5 GiB estimated GPU texture pool
        uint64_t    cpuDecodedBudgetBytes    = 512ull  * 1024ull * 1024ull; // 512 MiB CPU decoded mip cache
        uint64_t    singleTextureMaxBytes    = 128ull  * 1024ull * 1024ull; // 128 MiB per texture (full mip chain est.)
        uint64_t    totalGeometryBudgetBytes = 512ull  * 1024ull * 1024ull; // 512 MiB estimated GPU VB+IB total
        uint32_t    maxTextureDimension      = 4096;
        uint32_t    maxSingleAssetTriangles  = 350000;
        uint32_t    maxSingleProxyTriangles  = 50000;
        uint32_t    maxMaterialSections      = 8;
        uint64_t    maxObjFileBytes          = 100ull  * 1024ull * 1024ull; // warn above 100 MiB text OBJ
        // Validator safety caps (keeps peak RAM bounded on huge meshes)
        uint32_t    maxDetailedAnalysisVerts = 500000;
        uint32_t    maxDetailedAnalysisTris  = 500000;
        uint32_t    maxPositionCacheVerts    = 2500000;
        uint32_t    maxSampledTextureDim     = 512; // downsample/stride-sample above this for pixel stats

        static ValidationBudgets MakePreset(std::string_view preset)
        {
            ValidationBudgets b;
            std::string p = NormalizeLower(std::string(preset));
            if (p == "integrated" || p == "low")
            {
                b.profileName              = "integrated_low";
                b.gpuTextureBudgetBytes    = 512ull * 1024ull * 1024ull;
                b.cpuDecodedBudgetBytes    = 256ull * 1024ull * 1024ull;
                b.singleTextureMaxBytes    = 64ull  * 1024ull * 1024ull;
                b.totalGeometryBudgetBytes = 256ull * 1024ull * 1024ull;
                b.maxTextureDimension      = 2048;
                b.maxSingleAssetTriangles  = 100000;
                b.maxSingleProxyTriangles  = 15000;
            }
            else if (p == "high" || p == "desktop")
            {
                b.profileName              = "desktop_high_8gb";
                b.gpuTextureBudgetBytes    = 3072ull * 1024ull * 1024ull;
                b.cpuDecodedBudgetBytes    = 1024ull * 1024ull * 1024ull;
                b.singleTextureMaxBytes    = 256ull  * 1024ull * 1024ull;
                b.totalGeometryBudgetBytes = 1024ull * 1024ull * 1024ull;
                b.maxTextureDimension      = 4096;
                b.maxSingleAssetTriangles  = 750000;
                b.maxSingleProxyTriangles  = 100000;
            }
            return b;
        }
    };

    // -------------------------------------------------------------------------
    //  DXGI Texture Memory Estimation (FIXED: includes BC4, R8, R8G8, R32x4)
    //  All outputs are strictly ESTIMATES of uncompressed/BC subresource bytes.
    // -------------------------------------------------------------------------
    inline uint32_t ComputeFullMipCount(uint32_t w, uint32_t h)
    {
        uint32_t mips = 1;
        uint32_t mx = (std::max)(w, h);
        while (mx > 1) { mx >>= 1; ++mips; }
        return mips;
    }

    inline uint64_t EstimateDxgiMipBytes(DXGI_FORMAT fmt, uint32_t w, uint32_t h)
    {
        if (w == 0 || h == 0) return 0;
        const uint64_t bw = (static_cast<uint64_t>(w) + 3ull) / 4ull;
        const uint64_t bh = (static_cast<uint64_t>(h) + 3ull) / 4ull;
        switch (fmt)
        {
        // 8 bytes per 4x4 block (0.5 BPP)
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
            return bw * bh * 8ull;
        // 16 bytes per 4x4 block (1.0 BPP)
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_TYPELESS:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return bw * bh * 16ull;
        // Uncompressed formats
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SNORM:
        case DXGI_FORMAT_R8_SINT:
        case DXGI_FORMAT_A8_UNORM:
            return static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 1ull;
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R8G8_UNORM:
        case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SNORM:
        case DXGI_FORMAT_R8G8_SINT:
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SNORM:
        case DXGI_FORMAT_R16_SINT:
            return static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 2ull;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            return static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 8ull;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_UINT:
            return static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 16ull;
        default:
            // R8G8B8A8 / B8G8R8A8 / R10G10B10A2 / R11G11B10 / etc.
            return static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ull;
        }
    }

    inline uint64_t EstimateDxgiTextureBytes(DXGI_FORMAT fmt, uint32_t w, uint32_t h, uint32_t mipLevels)
    {
        if (w == 0 || h == 0) return 0;
        if (mipLevels == 0) mipLevels = 1;
        uint64_t total = 0;
        uint32_t mw = w, mh = h;
        for (uint32_t m = 0; m < mipLevels; ++m)
        {
            uint64_t add = EstimateDxgiMipBytes(fmt, mw, mh);
            if (add > (std::numeric_limits<uint64_t>::max)() - total)
                return (std::numeric_limits<uint64_t>::max)();
            total += add;
            if (mw == 1 && mh == 1) break;
            mw = (std::max)(1u, mw >> 1);
            mh = (std::max)(1u, mh >> 1);
        }
        return total;
    }

    inline bool IsBlockCompressedFormat(DXGI_FORMAT fmt)
    {
        switch (fmt)
        {
        case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
        case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
        }
    }

    inline bool IsSrgbDxgiFormat(DXGI_FORMAT fmt)
    {
        return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
               fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
               fmt == DXGI_FORMAT_BC1_UNORM_SRGB ||
               fmt == DXGI_FORMAT_BC2_UNORM_SRGB ||
               fmt == DXGI_FORMAT_BC3_UNORM_SRGB ||
               fmt == DXGI_FORMAT_BC7_UNORM_SRGB;
    }

    inline bool IsTypelessDxgiFormat(DXGI_FORMAT fmt)
    {
        switch (fmt)
        {
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC7_TYPELESS:
            return true;
        default:
            return false;
        }
    }

    inline const char* DxgiFormatName(DXGI_FORMAT fmt)
    {
        switch (fmt)
        {
        case DXGI_FORMAT_UNKNOWN:               return "UNKNOWN";
        case DXGI_FORMAT_R8_UNORM:              return "R8_UNORM";
        case DXGI_FORMAT_R8G8_UNORM:            return "R8G8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM:        return "R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return "R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_UNORM:        return "B8G8R8A8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:   return "B8G8R8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return "B8G8R8A8_TYPELESS";
        case DXGI_FORMAT_R16G16B16A16_FLOAT:    return "R16G16B16A16_FLOAT";
        case DXGI_FORMAT_R32G32B32A32_FLOAT:    return "R32G32B32A32_FLOAT";
        case DXGI_FORMAT_BC1_UNORM:             return "BC1_UNORM";
        case DXGI_FORMAT_BC1_UNORM_SRGB:        return "BC1_UNORM_SRGB";
        case DXGI_FORMAT_BC2_UNORM:             return "BC2_UNORM";
        case DXGI_FORMAT_BC2_UNORM_SRGB:        return "BC2_UNORM_SRGB";
        case DXGI_FORMAT_BC3_UNORM:             return "BC3_UNORM";
        case DXGI_FORMAT_BC3_UNORM_SRGB:        return "BC3_UNORM_SRGB";
        case DXGI_FORMAT_BC4_TYPELESS:          return "BC4_TYPELESS";
        case DXGI_FORMAT_BC4_UNORM:             return "BC4_UNORM";
        case DXGI_FORMAT_BC4_SNORM:             return "BC4_SNORM";
        case DXGI_FORMAT_BC5_TYPELESS:          return "BC5_TYPELESS";
        case DXGI_FORMAT_BC5_UNORM:             return "BC5_UNORM";
        case DXGI_FORMAT_BC5_SNORM:             return "BC5_SNORM";
        case DXGI_FORMAT_BC6H_UF16:             return "BC6H_UF16";
        case DXGI_FORMAT_BC6H_SF16:             return "BC6H_SF16";
        case DXGI_FORMAT_BC7_UNORM:             return "BC7_UNORM";
        case DXGI_FORMAT_BC7_UNORM_SRGB:        return "BC7_UNORM_SRGB";
        default:                                return "OTHER_DXGI";
        }
    }

    inline const char* ClassifyTextureResolution(uint32_t w, uint32_t h)
    {
        uint32_t mx = (std::max)(w, h);
        if (mx == 0)     return "invalid";
        if (mx > 4096)   return "oversized(>4K)";
        if (mx >= 3840)  return "4K";
        if (mx >= 2048)  return "2K";
        if (mx >= 1024)  return "1K";
        return "<1K";
    }

    inline bool IsPowerOfTwo(uint32_t v)
    {
        return v > 0 && (v & (v - 1)) == 0;
    }

    // -------------------------------------------------------------------------
    //  Minimal, Tolerant JSON DOM (with line/column error reporting)
    // -------------------------------------------------------------------------
    struct JsonValue
    {
        enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };
        Type type = Type::Null;
        bool boolVal = false;
        double numVal = 0.0;
        std::string strVal;
        std::vector<JsonValue> arrVal;
        std::map<std::string, JsonValue> objVal; // std::map for deterministic iteration

        bool IsNull()   const { return type == Type::Null; }
        bool IsBool()   const { return type == Type::Bool; }
        bool IsNumber() const { return type == Type::Number; }
        bool IsString() const { return type == Type::String; }
        bool IsArray()  const { return type == Type::Array; }
        bool IsObject() const { return type == Type::Object; }

        const JsonValue* Get(const std::string& key) const
        {
            if (type != Type::Object) return nullptr;
            auto it = objVal.find(key);
            return (it == objVal.end()) ? nullptr : &it->second;
        }
        std::string GetString(const std::string& key, const std::string& def = "") const
        {
            const auto* v = Get(key);
            return (v && v->IsString()) ? v->strVal : def;
        }
        double GetNumber(const std::string& key, double def = 0.0) const
        {
            const auto* v = Get(key);
            return (v && v->IsNumber()) ? v->numVal : def;
        }
        bool GetBool(const std::string& key, bool def = false) const
        {
            const auto* v = Get(key);
            return (v && v->IsBool()) ? v->boolVal : def;
        }
        bool HasKey(const std::string& key) const
        {
            return Get(key) != nullptr;
        }
        bool IsNonNullString(const std::string& key) const
        {
            const auto* v = Get(key);
            return v && v->IsString() && !v->strVal.empty();
        }
    };

    class JsonParser
    {
    public:
        bool Parse(std::string_view input, JsonValue& out, std::string& err, int& errLine, int& errCol)
        {
            s_ = input;
            pos_ = 0;
            line_ = 1;
            col_ = 1;
            depth_ = 0;
            err.clear();
            // Skip UTF-8 BOM if present
            if (s_.size() >= 3 &&
                static_cast<uint8_t>(s_[0]) == 0xEF &&
                static_cast<uint8_t>(s_[1]) == 0xBB &&
                static_cast<uint8_t>(s_[2]) == 0xBF)
            {
                pos_ = 3;
            }
            SkipWs();
            if (pos_ >= s_.size())
                return Fail("Empty JSON document", err, errLine, errCol);
            if (!ParseValue(out, err, errLine, errCol))
                return false;
            SkipWs();
            if (pos_ != s_.size())
                return Fail("Trailing characters after JSON root value", err, errLine, errCol);
            return true;
        }

    private:
        std::string_view s_;
        size_t pos_ = 0;
        int line_ = 1;
        int col_ = 1;
        int depth_ = 0;
        static constexpr int kMaxDepth = 128;

        char Peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
        char Next()
        {
            if (pos_ >= s_.size()) return '\0';
            char c = s_[pos_++];
            if (c == '\n') { ++line_; col_ = 1; } else { ++col_; }
            return c;
        }
        void SkipWs()
        {
            while (pos_ < s_.size())
            {
                char c = s_[pos_];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') Next();
                else break;
            }
        }
        bool Fail(const std::string& msg, std::string& err, int& errLine, int& errCol)
        {
            err = msg;
            errLine = line_;
            errCol = col_;
            return false;
        }
        bool ParseHex4(uint32_t& out)
        {
            out = 0;
            for (int i = 0; i < 4; ++i)
            {
                char c = Next();
                out <<= 4;
                if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
                else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(10 + c - 'a');
                else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(10 + c - 'A');
                else return false;
            }
            return true;
        }
        static void AppendUtf8(std::string& dst, uint32_t cp)
        {
            if (cp <= 0x7F) dst.push_back(static_cast<char>(cp));
            else if (cp <= 0x7FF)
            {
                dst.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            else if (cp <= 0xFFFF)
            {
                dst.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                dst.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            else if (cp <= 0x10FFFF)
            {
                dst.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                dst.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                dst.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                dst.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }
        bool ParseString(std::string& out, std::string& err, int& errLine, int& errCol)
        {
            out.clear();
            if (Next() != '"') return Fail("Expected '\"'", err, errLine, errCol);
            while (pos_ < s_.size())
            {
                char c = Next();
                if (c == '"') return true;
                if (static_cast<unsigned char>(c) < 0x20)
                    return Fail("Unescaped control character in JSON string", err, errLine, errCol);
                if (c == '\\')
                {
                    if (pos_ >= s_.size()) return Fail("Unterminated escape sequence", err, errLine, errCol);
                    char e = Next();
                    switch (e)
                    {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u':
                    {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) return Fail("Invalid \\u escape", err, errLine, errCol);
                        if (cp >= 0xD800 && cp <= 0xDBFF)
                        {
                            if (Peek() == '\\' && pos_ + 1 < s_.size() && s_[pos_ + 1] == 'u')
                            {
                                Next(); Next();
                                uint32_t lo = 0;
                                if (!ParseHex4(lo) || lo < 0xDC00 || lo > 0xDFFF)
                                    return Fail("Invalid UTF-16 low surrogate", err, errLine, errCol);
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                            }
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default: return Fail("Invalid escape character in JSON string", err, errLine, errCol);
                    }
                }
                else
                {
                    out.push_back(c);
                }
            }
            return Fail("Unterminated JSON string", err, errLine, errCol);
        }
        bool ParseNumber(double& out, std::string& err, int& errLine, int& errCol)
        {
            size_t start = pos_;
            if (Peek() == '-') Next();
            if (Peek() == '0') Next();
            else if (Peek() >= '1' && Peek() <= '9') { while (Peek() >= '0' && Peek() <= '9') Next(); }
            else return Fail("Invalid JSON number", err, errLine, errCol);
            if (Peek() == '.')
            {
                Next();
                if (!(Peek() >= '0' && Peek() <= '9')) return Fail("Invalid fraction in JSON number", err, errLine, errCol);
                while (Peek() >= '0' && Peek() <= '9') Next();
            }
            if (Peek() == 'e' || Peek() == 'E')
            {
                Next();
                if (Peek() == '+' || Peek() == '-') Next();
                if (!(Peek() >= '0' && Peek() <= '9')) return Fail("Invalid exponent in JSON number", err, errLine, errCol);
                while (Peek() >= '0' && Peek() <= '9') Next();
            }
            std::string numStr(s_.substr(start, pos_ - start));
            char* endp = nullptr;
            out = std::strtod(numStr.c_str(), &endp);
            if (!std::isfinite(out)) return Fail("Non-finite JSON number", err, errLine, errCol);
            return true;
        }
        bool ParseLiteral(const char* lit)
        {
            size_t len = std::strlen(lit);
            if (s_.substr(pos_, len) != lit) return false;
            for (size_t i = 0; i < len; ++i) Next();
            return true;
        }
        bool ParseValue(JsonValue& out, std::string& err, int& errLine, int& errCol)
        {
            if (++depth_ > kMaxDepth) return Fail("JSON nesting too deep", err, errLine, errCol);
            SkipWs();
            bool ok = false;
            char c = Peek();
            if (c == '{')
            {
                out.type = JsonValue::Type::Object;
                Next(); SkipWs();
                if (Peek() == '}') { Next(); ok = true; }
                else
                {
                    while (true)
                    {
                        SkipWs();
                        std::string key;
                        if (!ParseString(key, err, errLine, errCol)) { --depth_; return false; }
                        SkipWs();
                        if (Next() != ':') { --depth_; return Fail("Expected ':' after object key", err, errLine, errCol); }
                        JsonValue val;
                        if (!ParseValue(val, err, errLine, errCol)) { --depth_; return false; }
                        out.objVal[std::move(key)] = std::move(val);
                        SkipWs();
                        char sep = Next();
                        if (sep == '}') { ok = true; break; }
                        if (sep != ',') { --depth_; return Fail("Expected ',' or '}' in JSON object", err, errLine, errCol); }
                    }
                }
            }
            else if (c == '[')
            {
                out.type = JsonValue::Type::Array;
                Next(); SkipWs();
                if (Peek() == ']') { Next(); ok = true; }
                else
                {
                    while (true)
                    {
                        JsonValue val;
                        if (!ParseValue(val, err, errLine, errCol)) { --depth_; return false; }
                        out.arrVal.push_back(std::move(val));
                        SkipWs();
                        char sep = Next();
                        if (sep == ']') { ok = true; break; }
                        if (sep != ',') { --depth_; return Fail("Expected ',' or ']' in JSON array", err, errLine, errCol); }
                    }
                }
            }
            else if (c == '"')
            {
                out.type = JsonValue::Type::String;
                ok = ParseString(out.strVal, err, errLine, errCol);
            }
            else if (c == '-' || (c >= '0' && c <= '9'))
            {
                out.type = JsonValue::Type::Number;
                ok = ParseNumber(out.numVal, err, errLine, errCol);
            }
            else if (c == 't') { out.type = JsonValue::Type::Bool; out.boolVal = true;  ok = ParseLiteral("true");  if (!ok) Fail("Invalid literal", err, errLine, errCol); }
            else if (c == 'f') { out.type = JsonValue::Type::Bool; out.boolVal = false; ok = ParseLiteral("false"); if (!ok) Fail("Invalid literal", err, errLine, errCol); }
            else if (c == 'n') { out.type = JsonValue::Type::Null;                      ok = ParseLiteral("null");  if (!ok) Fail("Invalid literal", err, errLine, errCol); }
            else Fail("Unexpected token in JSON", err, errLine, errCol);
            --depth_;
            return ok;
        }
    };

    inline std::string JsonEscape(std::string_view s)
    {
        std::string out;
        out.reserve(s.size() + 4);
        for (unsigned char c : s)
        {
            switch (c)
            {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20)
                {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                }
                else out.push_back(static_cast<char>(c));
                break;
            }
        }
        return out;
    }

    inline std::string JsonStr(std::string_view s) { return "\"" + JsonEscape(s) + "\""; }

    inline std::string JsonFloat(double v)
    {
        if (!std::isfinite(v)) return "null";
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6g", v);
        return std::string(buf);
    }

    // -------------------------------------------------------------------------
    //  Math helpers
    // -------------------------------------------------------------------------
    struct Vec3f
    {
        float x = 0, y = 0, z = 0;
    };

    struct Vec2f
    {
        float u = 0, v = 0;
    };

    struct Aabb3f
    {
        Vec3f min{  std::numeric_limits<float>::max(),  std::numeric_limits<float>::max(),  std::numeric_limits<float>::max() };
        Vec3f max{ -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max() };
        bool  valid = false;

        void Expand(const Vec3f& p)
        {
            if (!valid) { min = max = p; valid = true; return; }
            min.x = (std::min)(min.x, p.x); min.y = (std::min)(min.y, p.y); min.z = (std::min)(min.z, p.z);
            max.x = (std::max)(max.x, p.x); max.y = (std::max)(max.y, p.y); max.z = (std::max)(max.z, p.z);
        }
        Vec3f Size() const
        {
            if (!valid) return {};
            return { max.x - min.x, max.y - min.y, max.z - min.z };
        }
        Vec3f Center() const
        {
            if (!valid) return {};
            return { 0.5f * (min.x + max.x), 0.5f * (min.y + max.y), 0.5f * (min.z + max.z) };
        }
    };

    // -------------------------------------------------------------------------
    //  Texture Validation
    // -------------------------------------------------------------------------
    enum class TextureRole : uint8_t
    {
        Unknown,
        Albedo,
        Normal,
        Roughness,
        Metallic,
        AO,
        Emissive,
        Opacity,
        PackedORM
    };

    inline const char* TextureRoleToString(TextureRole r)
    {
        switch (r)
        {
        case TextureRole::Albedo:    return "albedo";
        case TextureRole::Normal:    return "normal";
        case TextureRole::Roughness: return "roughness";
        case TextureRole::Metallic:  return "metallic";
        case TextureRole::AO:        return "ao";
        case TextureRole::Emissive:  return "emissive";
        case TextureRole::Opacity:   return "opacity";
        case TextureRole::PackedORM: return "packed_orm";
        default:                     return "unknown";
        }
    }

    inline bool IsLinearRole(TextureRole r)
    {
        return r == TextureRole::Normal || r == TextureRole::Roughness ||
               r == TextureRole::Metallic || r == TextureRole::AO ||
               r == TextureRole::Opacity || r == TextureRole::PackedORM;
    }

    inline TextureRole ParseTextureRole(std::string_view s)
    {
        std::string l = NormalizeLower(std::string(s));
        if (l == "albedo" || l == "color" || l == "basecolor" || l == "diffuse") return TextureRole::Albedo;
        if (l == "normal" || l == "nrm") return TextureRole::Normal;
        if (l == "roughness" || l == "rough") return TextureRole::Roughness;
        if (l == "metallic" || l == "metal") return TextureRole::Metallic;
        if (l == "ao" || l == "occlusion") return TextureRole::AO;
        if (l == "emissive" || l == "emission") return TextureRole::Emissive;
        if (l == "opacity" || l == "alpha") return TextureRole::Opacity;
        if (l == "orm" || l == "packed_orm" || l == "data") return TextureRole::PackedORM;
        return TextureRole::Unknown;
    }

    struct TextureReport
    {
        std::string path;
        std::string role;
        std::string containerFormat;      // PNG, JPEG, DDS, WEBP, BMP, TGA, etc.
        std::string dxgiFormat = "UNKNOWN";
        std::string pixelFormatDesc;
        std::string resolutionClass = "invalid";
        std::string declaredColorSpace;   // srgb / linear
        std::string actualColorSpace;     // srgb / linear / typeless / unspecified
        std::string contentHash;          // FNV-1a 64-bit hex
        uint64_t    diskBytes = 0;
        uint32_t    width = 0;
        uint32_t    height = 0;
        uint32_t    channels = 0;
        uint32_t    bitsPerPixel = 0;
        uint32_t    mipCount = 0;
        uint32_t    expectedFullMips = 0;
        bool        exists = false;
        bool        valid = false;
        bool        isDDS = false;
        bool        isPowerOfTwo = false;
        bool        isBlockCompressed = false;
        bool        hasAlphaChannel = false;
        bool        hasMeaningfulAlpha = false;
        bool        hasMipChain = false;
        bool        isConstantOrFlat = false;
        bool        normalMapLikelyValid = false;
        bool        normalMapLikelyOpenGL = false;
        float       avgNormalBlue = 0.0f;
        float       avgNormalLength = 0.0f;
        // Memory estimates (EXPLICITLY labeled as estimates)
        uint64_t    estGpuBytesFullMipChain = 0;     // full mip chain in native/decoded DXGI format
        uint64_t    estGpuBytesCurrentFormat = 0;    // actual mipCount present in file (or full if WIC)
        uint64_t    estCpuDecodedBytes = 0;          // OblivionTexture WIC BGRA8 + generated mips, or DDS buffer
        uint64_t    estGpuBytesIfBCCompressed = 0;   // advisory comparison: BC7 (color) / BC5 (normal) / BC4 (gray)
        std::string estRecommendedFormat;
        std::vector<Diagnostic> diagnostics;
    };

    namespace dds_internal
    {
        struct DDSPixelFormat
        {
            uint32_t size, flags, fourCC, rgbBitCount, rMask, gMask, bMask, aMask;
        };
        struct DDSHeader
        {
            uint32_t size, flags, height, width, pitchOrLinearSize, depth, mipMapCount;
            uint32_t reserved1[11];
            DDSPixelFormat ddspf;
            uint32_t caps, caps2, caps3, caps4, reserved2;
        };
        struct DDSHeaderDXT10
        {
            uint32_t dxgiFormat, resourceDimension, miscFlag, arraySize, miscFlags2;
        };
        inline constexpr uint32_t MakeFourCC(char a, char b, char c, char d)
        {
            return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
                   (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
        }
    }

    // Helper: check filename claims like "4K", "2K", "1K" vs real dimensions
    inline uint32_t DetectClaimedResolutionFromName(const std::string& filename)
    {
        std::string l = NormalizeLower(filename);
        auto hasToken = [&](const char* tok) -> bool {
            size_t len = std::strlen(tok);
            size_t pos = 0;
            while ((pos = l.find(tok, pos)) != std::string::npos)
            {
                bool leftOk  = (pos == 0) || !std::isalnum(static_cast<unsigned char>(l[pos - 1]));
                bool rightOk = (pos + len == l.size()) || !std::isalnum(static_cast<unsigned char>(l[pos + len]));
                if (leftOk && rightOk) return true;
                pos += len;
            }
            return false;
        };
        if (hasToken("8k")) return 8192;
        if (hasToken("4k")) return 4096;
        if (hasToken("2k")) return 2048;
        if (hasToken("1k")) return 1024;
        return 0;
    }

    class WicFactoryScope
    {
    public:
        WicFactoryScope()
        {
            HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            needUninit_ = SUCCEEDED(hrCom);
            HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&factory_));
            if (FAILED(hr)) factory_ = nullptr;
        }
        ~WicFactoryScope()
        {
            if (factory_) { factory_->Release(); factory_ = nullptr; }
            if (needUninit_) CoUninitialize();
        }
        IWICImagingFactory* Get() const { return factory_; }
    private:
        IWICImagingFactory* factory_ = nullptr;
        bool needUninit_ = false;
    };

    inline void CheckFilenameSemanticHints(const std::string& pathStr, const std::string& asset, TextureRole role, TextureReport& rep)
    {
        std::string stem = NormalizeLower(ToUtf8(FromUtf8(pathStr).filename()));
        if (role == TextureRole::Roughness &&
            (stem.find("gloss") != std::string::npos || stem.find("smoothness") != std::string::npos))
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_GLOSS_AS_ROUGHNESS", asset, pathStr,
                "Texture assigned to roughness slot appears to be a Gloss/Smoothness map (must be inverted: roughness = 1 - gloss)."
            });
        }
        if (role == TextureRole::Albedo && stem.find("normal") != std::string::npos)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "texture", "TEX_ROLE_NAME_MISMATCH", asset, pathStr,
                "Texture assigned to albedo slot has 'normal' in filename."
            });
        }
        if (role == TextureRole::Normal &&
            (stem.find("normalgl") != std::string::npos || stem.find("_gl") != std::string::npos))
        {
            rep.normalMapLikelyOpenGL = true;
            rep.diagnostics.push_back({
                Severity::Warning, "texture", "TEX_NORMAL_OPENGL_HINT", asset, pathStr,
                "Normal map filename suggests OpenGL (+Y green) convention; D3D11 expects DirectX (-Y green) unless shader flips G."
            });
        }
        if (stem.find(".png.png") != std::string::npos || stem.find(".jpg.png") != std::string::npos)
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_DOUBLE_EXTENSION", asset, pathStr,
                "Texture filename has a double image extension (common Blender/export artifact)."
            });
        }
        uint32_t claimed = DetectClaimedResolutionFromName(stem);
        if (claimed > 0 && rep.width > 0 && rep.height > 0)
        {
            uint32_t actualMax = (std::max)(rep.width, rep.height);
            // Allow minor tolerance (e.g., 3840 vs 4096)
            if (actualMax + 256 < claimed || actualMax > claimed + 2048)
            {
                std::ostringstream oss;
                oss << "Filename implies " << claimed << "px class, but actual decoded size is "
                    << rep.width << "x" << rep.height << ".";
                rep.diagnostics.push_back({
                    Severity::Warning, "texture", "TEX_CLAIMED_DIM_MISMATCH", asset, pathStr, oss.str()
                });
            }
        }
    }

    inline void InspectWicFormat(const WICPixelFormatGUID& pf, uint32_t& channels, uint32_t& bpp, bool& hasAlpha, std::string& desc)
    {
        if (IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA)) { channels = 4; bpp = 32; hasAlpha = true;  desc = "32bppBGRA"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat32bppRGBA)) { channels = 4; bpp = 32; hasAlpha = true;  desc = "32bppRGBA"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat32bppPBGRA)) { channels = 4; bpp = 32; hasAlpha = true; desc = "32bppPBGRA"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat32bppPRGBA)) { channels = 4; bpp = 32; hasAlpha = true; desc = "32bppPRGBA"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat32bppBGR))  { channels = 3; bpp = 32; hasAlpha = false; desc = "32bppBGR"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat24bppBGR))  { channels = 3; bpp = 24; hasAlpha = false; desc = "24bppBGR"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat24bppRGB))  { channels = 3; bpp = 24; hasAlpha = false; desc = "24bppRGB"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat8bppGray))   { channels = 1; bpp = 8;  hasAlpha = false; desc = "8bppGray"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat16bppGray))  { channels = 1; bpp = 16; hasAlpha = false; desc = "16bppGray"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat16bppGrayHalf)) { channels = 1; bpp = 16; hasAlpha = false; desc = "16bppGrayHalf"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat48bppRGB))  { channels = 3; bpp = 48; hasAlpha = false; desc = "48bppRGB"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat64bppRGBA)) { channels = 4; bpp = 64; hasAlpha = true;  desc = "64bppRGBA"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat128bppRGBAFloat)) { channels = 4; bpp = 128; hasAlpha = true; desc = "128bppRGBAFloat"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat8bppIndexed)) { channels = 3; bpp = 8; hasAlpha = false; desc = "8bppIndexed"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormat4bppIndexed)) { channels = 3; bpp = 4; hasAlpha = false; desc = "4bppIndexed"; }
        else if (IsEqualGUID(pf, GUID_WICPixelFormatBlackWhite)) { channels = 1; bpp = 1; hasAlpha = false; desc = "1bppBW"; }
        else { channels = 4; bpp = 32; hasAlpha = false; desc = "OtherWICFormat"; }
    }

    inline std::string ContainerFromExt(const std::string& ext)
    {
        if (ext == ".png") return "PNG";
        if (ext == ".jpg" || ext == ".jpeg") return "JPEG";
        if (ext == ".dds") return "DDS";
        if (ext == ".webp") return "WEBP";
        if (ext == ".bmp") return "BMP";
        if (ext == ".tga") return "TGA";
        if (ext == ".tif" || ext == ".tiff") return "TIFF";
        if (ext == ".hdr") return "HDR";
        if (ext == ".exr") return "EXR";
        return ext.empty() ? "UNKNOWN" : NormalizeLower(ext);
    }

    inline std::string RecommendBcFormat(TextureRole role, bool meaningfulAlpha)
    {
        switch (role)
        {
        case TextureRole::Albedo:    return meaningfulAlpha ? "BC7_UNORM_SRGB (or BC3_UNORM_SRGB)" : "BC7_UNORM_SRGB (or BC1_UNORM_SRGB)";
        case TextureRole::Emissive:  return "BC7_UNORM_SRGB (or BC1_UNORM_SRGB)";
        case TextureRole::Normal:    return "BC5_UNORM (2-channel tangent-space)";
        case TextureRole::Roughness:
        case TextureRole::Metallic:
        case TextureRole::AO:
        case TextureRole::Opacity:   return "BC4_UNORM (1-channel linear)";
        case TextureRole::PackedORM: return "BC7_UNORM (or BC1_UNORM)";
        default:                     return meaningfulAlpha ? "BC7_UNORM" : "BC1_UNORM";
        }
    }

    inline DXGI_FORMAT RecommendedBcDxgi(TextureRole role, bool meaningfulAlpha)
    {
        switch (role)
        {
        case TextureRole::Albedo:    return meaningfulAlpha ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM_SRGB;
        case TextureRole::Emissive:  return DXGI_FORMAT_BC1_UNORM_SRGB;
        case TextureRole::Normal:    return DXGI_FORMAT_BC5_UNORM;
        case TextureRole::Roughness:
        case TextureRole::Metallic:
        case TextureRole::AO:
        case TextureRole::Opacity:   return DXGI_FORMAT_BC4_UNORM;
        default:                     return meaningfulAlpha ? DXGI_FORMAT_BC7_UNORM : DXGI_FORMAT_BC1_UNORM;
        }
    }

    inline bool ValidateDDSFile(const std::filesystem::path& path, const std::string& asset,
        TextureRole role, const ValidationBudgets& budgets, TextureReport& rep)
    {
        rep.isDDS = true;
        rep.containerFormat = "DDS";
        std::vector<uint8_t> bytes;
        if (!ReadFileBinary(path, bytes, 512ull * 1024ull * 1024ull))
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_READ_FAILED", asset, rep.path,
                "Could not read DDS file (missing, locked, or exceeds 512 MiB limit)."
            });
            return false;
        }
        rep.diskBytes = bytes.size();
        if (bytes.size() < 4 + sizeof(dds_internal::DDSHeader))
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_TRUNCATED_HEADER", asset, rep.path,
                "DDS file is smaller than the required 128-byte header."
            });
            return false;
        }
        uint32_t magic = 0;
        std::memcpy(&magic, bytes.data(), 4);
        if (magic != dds_internal::MakeFourCC('D', 'D', 'S', ' '))
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_BAD_MAGIC", asset, rep.path,
                "DDS file missing 'DDS ' magic signature."
            });
            return false;
        }
        dds_internal::DDSHeader hdr{};
        std::memcpy(&hdr, bytes.data() + 4, sizeof(hdr));
        if (hdr.size != 124 || hdr.ddspf.size != 32)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_INVALID_HEADER", asset, rep.path,
                "DDS header struct sizes are invalid (expected dwSize=124, ddspf.dwSize=32)."
            });
            return false;
        }
        size_t offset = 4 + sizeof(hdr);
        bool isDX10 = (hdr.ddspf.flags & 0x4u) && hdr.ddspf.fourCC == dds_internal::MakeFourCC('D', 'X', '1', '0');
        dds_internal::DDSHeaderDXT10 dx10{};
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        if (isDX10)
        {
            if (bytes.size() < offset + sizeof(dx10))
            {
                rep.diagnostics.push_back({
                    Severity::Error, "texture", "TEX_DDS_TRUNCATED_DX10", asset, rep.path,
                    "DDS DX10 extended header is truncated."
                });
                return false;
            }
            std::memcpy(&dx10, bytes.data() + offset, sizeof(dx10));
            offset += sizeof(dx10);
            if (dx10.resourceDimension != 3 /*TEXTURE2D*/)
            {
                rep.diagnostics.push_back({
                    Severity::Error, "texture", "TEX_DDS_UNSUPPORTED_DIM", asset, rep.path,
                    "DDS resourceDimension is not 2D; OblivionTexture.h only supports Texture2D."
                });
                return false;
            }
            if (dx10.arraySize != 1 || (dx10.miscFlag & 0x4u) != 0)
            {
                rep.diagnostics.push_back({
                    Severity::Error, "texture", "TEX_DDS_UNSUPPORTED_ARRAY_CUBE", asset, rep.path,
                    "DDS texture arrays and cubemaps are not supported by OblivionTexture.h."
                });
                return false;
            }
            fmt = static_cast<DXGI_FORMAT>(dx10.dxgiFormat);
        }
        else
        {
            if ((hdr.caps2 & 0x200u) != 0) // DDSCAPS2_CUBEMAP
            {
                rep.diagnostics.push_back({
                    Severity::Error, "texture", "TEX_DDS_UNSUPPORTED_ARRAY_CUBE", asset, rep.path,
                    "DDS cubemap is not supported by OblivionTexture.h."
                });
                return false;
            }
            if (hdr.ddspf.flags & 0x4u)
            {
                uint32_t cc = hdr.ddspf.fourCC;
                if (cc == dds_internal::MakeFourCC('D','X','T','1')) fmt = IsLinearRole(role) ? DXGI_FORMAT_BC1_UNORM : DXGI_FORMAT_BC1_UNORM_SRGB;
                else if (cc == dds_internal::MakeFourCC('D','X','T','3')) fmt = IsLinearRole(role) ? DXGI_FORMAT_BC2_UNORM : DXGI_FORMAT_BC2_UNORM_SRGB;
                else if (cc == dds_internal::MakeFourCC('D','X','T','5')) fmt = IsLinearRole(role) ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_BC3_UNORM_SRGB;
                else if (cc == dds_internal::MakeFourCC('A','T','I','1') || cc == dds_internal::MakeFourCC('B','C','4','U'))
                {
                    fmt = DXGI_FORMAT_BC4_UNORM;
                    rep.diagnostics.push_back({
                        Severity::Warning, "texture", "TEX_DDS_LEGACY_FOURCC", asset, rep.path,
                        "Legacy ATI1/BC4U FourCC is not handled by OblivionTexture.h DecodeDDS_CPU (re-export with DX10 header)."
                    });
                }
                else if (cc == dds_internal::MakeFourCC('A','T','I','2') || cc == dds_internal::MakeFourCC('B','C','5','U'))
                {
                    fmt = DXGI_FORMAT_BC5_UNORM;
                    rep.diagnostics.push_back({
                        Severity::Warning, "texture", "TEX_DDS_LEGACY_FOURCC", asset, rep.path,
                        "Legacy ATI2/BC5U FourCC is not handled by OblivionTexture.h DecodeDDS_CPU (re-export with DX10 header)."
                    });
                }
                else
                {
                    rep.diagnostics.push_back({
                        Severity::Error, "texture", "TEX_DDS_UNSUPPORTED_FOURCC", asset, rep.path,
                        "Unsupported DDS FourCC format."
                    });
                    return false;
                }
            }
            else if ((hdr.ddspf.flags & 0x40u) && hdr.ddspf.rgbBitCount == 32)
            {
                if (hdr.ddspf.rMask == 0x00FF0000u && hdr.ddspf.gMask == 0x0000FF00u && hdr.ddspf.bMask == 0x000000FFu)
                    fmt = IsLinearRole(role) ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
                else if (hdr.ddspf.rMask == 0x000000FFu && hdr.ddspf.gMask == 0x0000FF00u && hdr.ddspf.bMask == 0x00FF0000u)
                    fmt = IsLinearRole(role) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
                else
                {
                    rep.diagnostics.push_back({
                        Severity::Error, "texture", "TEX_DDS_UNSUPPORTED_MASKS", asset, rep.path,
                        "Unsupported 32-bit DDS channel masks."
                    });
                    return false;
                }
            }
            else
            {
                rep.diagnostics.push_back({
                    Severity::Error, "texture", "TEX_DDS_UNSUPPORTED_PF", asset, rep.path,
                    "Unsupported DDS pixel format."
                });
                return false;
            }
        }

        rep.width = hdr.width;
        rep.height = hdr.height;
        rep.mipCount = (hdr.mipMapCount > 0) ? hdr.mipMapCount : 1;
        rep.expectedFullMips = (hdr.width > 0 && hdr.height > 0) ? ComputeFullMipCount(hdr.width, hdr.height) : 0;
        rep.hasMipChain = (rep.mipCount >= rep.expectedFullMips && rep.expectedFullMips > 1);
        rep.dxgiFormat = DxgiFormatName(fmt);
        rep.pixelFormatDesc = rep.dxgiFormat;
        rep.isBlockCompressed = IsBlockCompressedFormat(fmt);
        rep.isPowerOfTwo = IsPowerOfTwo(rep.width) && IsPowerOfTwo(rep.height);
        rep.resolutionClass = ClassifyTextureResolution(rep.width, rep.height);
        rep.actualColorSpace = IsTypelessDxgiFormat(fmt) ? "typeless" : (IsSrgbDxgiFormat(fmt) ? "srgb" : "linear");

        if (rep.width == 0 || rep.height == 0 || rep.width > kD3D11MaxTex2DDim || rep.height > kD3D11MaxTex2DDim)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_INVALID_DIMENSIONS", asset, rep.path,
                "DDS dimensions are zero or exceed D3D11 FL11 maximum (16384)."
            });
            return false;
        }
        if (rep.isBlockCompressed && ((rep.width % 4) != 0 || (rep.height % 4) != 0))
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_BC_NOT_MULT4", asset, rep.path,
                "Block-compressed DDS dimensions are not multiples of 4 (invalid for D3D11 BC creation)."
            });
        }
        if (fmt == DXGI_FORMAT_BC4_TYPELESS)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_BC4_TYPELESS", asset, rep.path,
                "DDS uses BC4_TYPELESS; OblivionTexture.h leaves BC4_TYPELESS as resource format which can fail D3D11 SRV creation."
            });
        }
        if (fmt == DXGI_FORMAT_BC5_SNORM || fmt == DXGI_FORMAT_BC5_TYPELESS)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "texture", "TEX_DDS_BC5_SIGNED_REMAP", asset, rep.path,
                "DDS uses BC5_SNORM/TYPELESS; current OblivionTexture.h DecodeDDS_CPU silently remaps it to BC5_UNORM, corrupting signed normals."
            });
        }
        if (IsTypelessDxgiFormat(fmt) && fmt != DXGI_FORMAT_BC4_TYPELESS && fmt != DXGI_FORMAT_BC5_TYPELESS)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "texture", "TEX_DDS_TYPELESS_FORMAT", asset, rep.path,
                "DDS uses a typeless DXGI format; explicit typed UNORM/SRGB format is recommended."
            });
        }
        if (rep.mipCount > rep.expectedFullMips)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_BAD_MIP_COUNT", asset, rep.path,
                "DDS mipMapCount exceeds mathematically possible mip count for its dimensions."
            });
        }
        else if (!rep.hasMipChain && (std::max)(rep.width, rep.height) >= 64)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "texture", "TEX_MISSING_MIPS", asset, rep.path,
                "DDS is missing a full mip chain (reduces filtering quality and prevents progressive mip residency)."
            });
        }

        // Verify payload bytes cover all declared mips
        uint64_t requiredBytes = EstimateDxgiTextureBytes(fmt, rep.width, rep.height, (std::min)(rep.mipCount, rep.expectedFullMips));
        uint64_t payloadAvail = bytes.size() - offset;
        if (payloadAvail < requiredBytes)
        {
            std::ostringstream oss;
            oss << "DDS payload is truncated: available " << payloadAvail << " bytes, required " << requiredBytes << " bytes for declared mip chain.";
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DDS_TRUNCATED_PAYLOAD", asset, rep.path, oss.str()
            });
            rep.valid = false;
        }
        else
        {
            rep.valid = true;
        }

        if (role != TextureRole::Unknown)
        {
            bool expectLinear = IsLinearRole(role);
            if (expectLinear && IsSrgbDxgiFormat(fmt))
            {
                rep.diagnostics.push_back({
                    Severity::Error, "texture", "TEX_COLORSPACE_MISMATCH", asset, rep.path,
                    "Linear data texture (normal/roughness/metallic/AO/opacity) is encoded as sRGB DXGI format."
                });
            }
            else if (!expectLinear && !IsSrgbDxgiFormat(fmt) && !IsTypelessDxgiFormat(fmt) && isDX10)
            {
                rep.diagnostics.push_back({
                    Severity::Warning, "texture", "TEX_COLORSPACE_MISMATCH", asset, rep.path,
                    "Color texture (albedo/emissive) is encoded in a non-sRGB DX10 DDS format."
                });
            }
        }

        rep.estGpuBytesCurrentFormat = requiredBytes;
        rep.estGpuBytesFullMipChain = EstimateDxgiTextureBytes(fmt, rep.width, rep.height, rep.expectedFullMips);
        rep.estCpuDecodedBytes = bytes.size() + requiredBytes; // OblivionTexture DecodeDDS_CPU copies each mip out of file buffer (~2x)
        rep.estRecommendedFormat = rep.isBlockCompressed ? DxgiFormatName(fmt) : RecommendBcFormat(role, rep.hasAlphaChannel);
        rep.estGpuBytesIfBCCompressed = EstimateDxgiTextureBytes(
            RecommendedBcDxgi(role, rep.hasAlphaChannel), rep.width, rep.height, rep.expectedFullMips);

        if ((std::max)(rep.width, rep.height) > budgets.maxTextureDimension)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "budget", "TEX_OVER_MAX_DIM", asset, rep.path,
                "Texture exceeds configured max dimension budget."
            });
        }
        if (rep.estGpuBytesFullMipChain > budgets.singleTextureMaxBytes)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "budget", "TEX_OVER_SINGLE_BUDGET", asset, rep.path,
                "Estimated full mip-chain GPU memory exceeds single-texture budget."
            });
        }
        return rep.valid;
    }

    inline bool ValidateTextureFile(const std::filesystem::path& path, const std::string& asset,
        TextureRole role, const ValidationBudgets& budgets, TextureReport& rep,
        IWICImagingFactory* wicFactory,
        std::unordered_map<std::string, TextureReport>* cache = nullptr)
    {
        rep = TextureReport{};
        rep.path = ToUtf8(path);
        rep.role = TextureRoleToString(role);
        rep.declaredColorSpace = (role == TextureRole::Unknown) ? "unspecified" : (IsLinearRole(role) ? "linear" : "srgb");

        std::string cacheKey = NormalizePathKey(path) + "|" + rep.role;
        if (cache)
        {
            auto it = cache->find(cacheKey);
            if (it != cache->end())
            {
                rep = it->second;
                // Rewrite asset name on copied diagnostics so each referencing asset reports accurately
                for (auto& d : rep.diagnostics) d.asset = asset;
                return rep.valid;
            }
        }

        std::error_code ec;
        if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec))
        {
            rep.exists = false;
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_MISSING", asset, rep.path,
                "Referenced texture file does not exist on disk."
            });
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }
        rep.exists = true;
        rep.diskBytes = std::filesystem::file_size(path, ec);
        if (rep.diskBytes == 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_EMPTY_FILE", asset, rep.path,
                "Texture file is 0 bytes."
            });
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }

        uint64_t h = 0, sz = 0;
        if (HashFileContents(path, h, sz))
            rep.contentHash = HexU64(h);

        std::string ext = FileExtensionLower(path);
        rep.containerFormat = ContainerFromExt(ext);

        if (ext == ".dds")
        {
            bool ok = ValidateDDSFile(path, asset, role, budgets, rep);
            CheckFilenameSemanticHints(rep.path, asset, role, rep);
            if (cache) (*cache)[cacheKey] = rep;
            return ok;
        }

        // Check unsupported raw formats explicitly
        if (ext == ".exr" || ext == ".psd" || ext == ".ktx" || ext == ".ktx2" || ext == ".basis" || ext == ".bin")
        {
            rep.diagnostics.push_back({
                Severity::Error, "format", "TEX_UNSUPPORTED_FORMAT", asset, rep.path,
                "Texture format '" + ext + "' is not supported by OBLIVION (supported: WIC PNG/JPG/BMP/TIFF/etc. and DDS)."
            });
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }

        if (!wicFactory)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_WIC_UNAVAILABLE", asset, rep.path,
                "Windows Imaging Component factory unavailable; cannot decode texture metadata."
            });
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }

        IWICBitmapDecoder* decoder = nullptr;
        HRESULT hr = wicFactory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
            WICDecodeMetadataCacheOnDemand, &decoder);
        if (FAILED(hr) || !decoder)
        {
            std::ostringstream oss;
            oss << "WIC failed to decode texture (HRESULT=0x" << std::hex << static_cast<uint32_t>(hr) << ").";
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_DECODE_FAILED", asset, rep.path, oss.str()
            });
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }

        IWICBitmapFrameDecode* frame = nullptr;
        hr = decoder->GetFrame(0, &frame);
        if (FAILED(hr) || !frame)
        {
            decoder->Release();
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_FRAME_FAILED", asset, rep.path,
                "WIC decoder could not read frame 0."
            });
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }

        UINT w = 0, hgt = 0;
        hr = frame->GetSize(&w, &hgt);
        WICPixelFormatGUID pf{};
        if (SUCCEEDED(frame->GetPixelFormat(&pf)))
            InspectWicFormat(pf, rep.channels, rep.bitsPerPixel, rep.hasAlphaChannel, rep.pixelFormatDesc);

        rep.width = w;
        rep.height = hgt;
        rep.mipCount = 1; // WIC containers store single level; OblivionTexture generates mips on CPU
        rep.expectedFullMips = (w > 0 && hgt > 0) ? ComputeFullMipCount(w, hgt) : 0;
        rep.hasMipChain = false;
        rep.isPowerOfTwo = IsPowerOfTwo(w) && IsPowerOfTwo(hgt);
        rep.resolutionClass = ClassifyTextureResolution(w, hgt);
        rep.dxgiFormat = (role != TextureRole::Unknown && IsLinearRole(role)) ? "B8G8R8A8_UNORM" : "B8G8R8A8_UNORM_SRGB";
        rep.actualColorSpace = "container_unspecified";

        if (FAILED(hr) || w == 0 || hgt == 0 || w > kD3D11MaxTex2DDim || hgt > kD3D11MaxTex2DDim)
        {
            rep.diagnostics.push_back({
                Severity::Error, "texture", "TEX_INVALID_DIMENSIONS", asset, rep.path,
                "Decoded texture dimensions are zero or exceed D3D11 FL11 maximum (16384)."
            });
            frame->Release();
            decoder->Release();
            if (cache) (*cache)[cacheKey] = rep;
            return false;
        }

        // Sample image pixels (scaled down to <= maxSampledTextureDim for speed & bounded RAM)
        uint32_t sw = w, sh = hgt;
        if ((std::max)(sw, sh) > budgets.maxSampledTextureDim)
        {
            double scale = static_cast<double>(budgets.maxSampledTextureDim) / static_cast<double>((std::max)(sw, sh));
            sw = (std::max)(1u, static_cast<uint32_t>(std::round(w * scale)));
            sh = (std::max)(1u, static_cast<uint32_t>(std::round(hgt * scale)));
        }

        IWICBitmapScaler* scaler = nullptr;
        IWICFormatConverter* conv = nullptr;
        IWICBitmapSource* sampleSrc = frame;
        if (sw != w || sh != hgt)
        {
            if (SUCCEEDED(wicFactory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame, sw, sh, WICBitmapInterpolationModeNearestNeighbor)))
            {
                sampleSrc = scaler;
            }
        }
        if (SUCCEEDED(wicFactory->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(sampleSrc, GUID_WICPixelFormat32bppBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        {
            std::vector<uint8_t> pixels(static_cast<size_t>(sw) * static_cast<size_t>(sh) * 4u);
            if (SUCCEEDED(conv->CopyPixels(nullptr, sw * 4u, static_cast<UINT>(pixels.size()), pixels.data())))
            {
                uint32_t minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0, minA = 255, maxA = 0;
                double sumNz = 0.0, sumLen = 0.0;
                size_t validNormals = 0;
                size_t totalPx = static_cast<size_t>(sw) * static_cast<size_t>(sh);
                for (size_t i = 0; i < totalPx; ++i)
                {
                    uint8_t b = pixels[i * 4 + 0];
                    uint8_t g = pixels[i * 4 + 1];
                    uint8_t r = pixels[i * 4 + 2];
                    uint8_t a = pixels[i * 4 + 3];
                    minR = (std::min)(minR, (uint32_t)r); maxR = (std::max)(maxR, (uint32_t)r);
                    minG = (std::min)(minG, (uint32_t)g); maxG = (std::max)(maxG, (uint32_t)g);
                    minB = (std::min)(minB, (uint32_t)b); maxB = (std::max)(maxB, (uint32_t)b);
                    minA = (std::min)(minA, (uint32_t)a); maxA = (std::max)(maxA, (uint32_t)a);
                    if (role == TextureRole::Normal)
                    {
                        float nx = (static_cast<float>(r) / 255.0f) * 2.0f - 1.0f;
                        float ny = (static_cast<float>(g) / 255.0f) * 2.0f - 1.0f;
                        float nz = (static_cast<float>(b) / 255.0f) * 2.0f - 1.0f;
                        float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                        sumNz += nz;
                        sumLen += len;
                        if (len >= 0.7f && len <= 1.3f && nz > 0.0f) ++validNormals;
                    }
                }
                rep.hasMeaningfulAlpha = rep.hasAlphaChannel && (minA < 250);
                rep.isConstantOrFlat = (maxR - minR <= 2 && maxG - minG <= 2 && maxB - minB <= 2 && maxA - minA <= 2);
                if (role == TextureRole::Normal && totalPx > 0)
                {
                    rep.avgNormalBlue = static_cast<float>(sumNz / static_cast<double>(totalPx));
                    rep.avgNormalLength = static_cast<float>(sumLen / static_cast<double>(totalPx));
                    double ratio = static_cast<double>(validNormals) / static_cast<double>(totalPx);
                    rep.normalMapLikelyValid = (ratio >= 0.80 && rep.avgNormalBlue > 0.35f);
                    if (!rep.normalMapLikelyValid)
                    {
                        std::ostringstream oss;
                        oss << "Normal map sanity check suspicious: avgNz=" << std::fixed << std::setprecision(2)
                            << rep.avgNormalBlue << ", avgLen=" << rep.avgNormalLength
                            << ", validUnitRatio=" << (ratio * 100.0) << "%.";
                        rep.diagnostics.push_back({
                            Severity::Warning, "texture", "TEX_NORMAL_SANITY_WARN", asset, rep.path, oss.str()
                        });
                    }
                }
                if (rep.isConstantOrFlat && role != TextureRole::Unknown)
                {
                    rep.diagnostics.push_back({
                        Severity::Info, "texture", "TEX_CONSTANT_FLAT", asset, rep.path,
                        "Texture appears nearly uniform/constant; could be replaced by a scalar material factor to save VRAM."
                    });
                }
            }
        }
        if (conv) conv->Release();
        if (scaler) scaler->Release();
        frame->Release();
        decoder->Release();

        // Memory estimates matching OblivionTexture.h DecodeWIC_CPU (BGRA8 + CPU-generated full mip chain)
        DXGI_FORMAT runtimeFmt = (role != TextureRole::Unknown && IsLinearRole(role))
            ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        rep.estGpuBytesFullMipChain = EstimateDxgiTextureBytes(runtimeFmt, w, hgt, rep.expectedFullMips);
        rep.estGpuBytesCurrentFormat = EstimateDxgiMipBytes(runtimeFmt, w, hgt); // single level on disk
        rep.estCpuDecodedBytes = rep.estGpuBytesFullMipChain; // DecodeWIC_CPU allocates full BGRA8 mip chain
        rep.estRecommendedFormat = RecommendBcFormat(role, rep.hasMeaningfulAlpha);
        rep.estGpuBytesIfBCCompressed = EstimateDxgiTextureBytes(
            RecommendedBcDxgi(role, rep.hasMeaningfulAlpha), w, hgt, rep.expectedFullMips);

        rep.valid = true;

        if (!rep.isPowerOfTwo)
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_NPOT_DIMENSIONS", asset, rep.path,
                "Texture dimensions are non-power-of-two; BC block compression and mip generation work best with POT (e.g. 1024/2048/4096)."
            });
        }
        if ((std::max)(w, hgt) > budgets.maxTextureDimension)
        {
            std::ostringstream oss;
            oss << "Texture (" << w << "x" << hgt << ") exceeds max dimension cap (" << budgets.maxTextureDimension
                << "). Engine must clamp to a coarser mip.";
            rep.diagnostics.push_back({
                Severity::Warning, "budget", "TEX_OVER_MAX_DIM", asset, rep.path, oss.str()
            });
        }
        if (rep.estGpuBytesFullMipChain > budgets.singleTextureMaxBytes)
        {
            std::ostringstream oss;
            oss << "Estimated full BGRA8 mip-chain (" << FormatBytes(rep.estGpuBytesFullMipChain)
                << ") exceeds single-texture budget (" << FormatBytes(budgets.singleTextureMaxBytes) << ").";
            rep.diagnostics.push_back({
                Severity::Warning, "budget", "TEX_OVER_SINGLE_BUDGET", asset, rep.path, oss.str()
            });
        }
        if (ext == ".webp")
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_WEBP_CONTAINER", asset, rep.path,
                "WEBP source relies on installed Windows WIC WebP codec; PNG or pre-compressed DDS is more portable."
            });
        }
        if (role != TextureRole::Unknown && rep.hasMipChain == false)
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_NO_DISK_MIPS", asset, rep.path,
                "Container has no stored mip chain; OblivionTexture.h generates BGRA8 mips on CPU (uncompressed 4 BPP, gamma-space box filter)."
            });
        }
        if (role == TextureRole::Roughness && rep.channels >= 3 && !rep.isConstantOrFlat)
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_SCALAR_MAP_RGB", asset, rep.path,
                "Scalar roughness map stored as multi-channel image (4x larger as BGRA8 vs BC4_UNORM)."
            });
        }
        if (role == TextureRole::Metallic && rep.channels >= 3 && !rep.isConstantOrFlat)
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_SCALAR_MAP_RGB", asset, rep.path,
                "Scalar metallic map stored as multi-channel image (4x larger as BGRA8 vs BC4_UNORM)."
            });
        }
        if (role == TextureRole::Opacity && !rep.hasAlphaChannel && rep.channels >= 3)
        {
            rep.diagnostics.push_back({
                Severity::Info, "texture", "TEX_OPACITY_GRAY_AS_RGB", asset, rep.path,
                "Opacity map stored as RGB image; BC4_UNORM or packed albedo alpha avoids separate texture slot."
            });
        }

        CheckFilenameSemanticHints(rep.path, asset, role, rep);
        if (cache) (*cache)[cacheKey] = rep;
        return true;
    }

    // -------------------------------------------------------------------------
    //  MTL Parser (checks texture map references & material properties)
    // -------------------------------------------------------------------------
    struct MtlMaterial
    {
        std::string name;
        bool hasKd = false;
        std::string mapKd;
        std::string mapBump;
        std::string mapPr;
        std::string mapPm;
        std::string mapKe;
        std::string mapD;
        bool hasAlphaFactor = false;
        float alphaFactor = 1.0f;
    };

    struct MtlReport
    {
        std::string path;
        bool exists = false;
        std::vector<MtlMaterial> materials;
        bool hasAnyTextureMap = false;
    };

    inline bool ParseMtlFile(const std::filesystem::path& path, MtlReport& out)
    {
        out = MtlReport{};
        out.path = ToUtf8(path);
        std::FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
            return false;
        out.exists = true;
        MtlMaterial cur;
        bool inMat = false;
        char line[2048];
        while (std::fgets(line, sizeof(line), f))
        {
            std::string_view sv(line);
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
            while (!sv.empty() && (sv.back() == '\r' || sv.back() == '\n' || sv.back() == ' ')) sv.remove_suffix(1);
            if (sv.empty() || sv.front() == '#') continue;
            size_t sp = sv.find_first_of(" \t");
            std::string_view key = (sp == std::string_view::npos) ? sv : sv.substr(0, sp);
            std::string_view val = (sp == std::string_view::npos) ? std::string_view{} : sv.substr(sp + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);

            std::string kl = NormalizeLower(std::string(key));
            if (kl == "newmtl")
            {
                if (inMat) out.materials.push_back(cur);
                cur = MtlMaterial{};
                cur.name = std::string(val);
                inMat = true;
            }
            else if (inMat)
            {
                if (kl == "kd") cur.hasKd = true;
                else if (kl == "d") { cur.hasAlphaFactor = true; cur.alphaFactor = std::strtof(std::string(val).c_str(), nullptr); }
                else if (kl == "map_kd") { cur.mapKd = std::string(val); out.hasAnyTextureMap = true; }
                else if (kl == "map_bump" || kl == "bump" || kl == "norm") { cur.mapBump = std::string(val); out.hasAnyTextureMap = true; }
                else if (kl == "map_pr" || kl == "map_ns") { cur.mapPr = std::string(val); out.hasAnyTextureMap = true; }
                else if (kl == "map_pm") { cur.mapPm = std::string(val); out.hasAnyTextureMap = true; }
                else if (kl == "map_ke") { cur.mapKe = std::string(val); out.hasAnyTextureMap = true; }
                else if (kl == "map_d")  { cur.mapD  = std::string(val); out.hasAnyTextureMap = true; }
            }
        }
        if (inMat) out.materials.push_back(cur);
        std::fclose(f);
        return true;
    }

    // -------------------------------------------------------------------------
    //  Streaming OBJ Geometry Validator
    // -------------------------------------------------------------------------
    struct GeometryReport
    {
        std::string path;
        std::string format = "OBJ";
        uint64_t    diskBytes = 0;
        bool        exists = false;
        bool        valid = false;
        uint64_t    posCount = 0;
        uint64_t    normalCount = 0;
        uint64_t    uvCount = 0;
        uint64_t    faceCount = 0;
        uint64_t    triangleCount = 0;
        uint64_t    polygonCountOver3 = 0;
        uint64_t    malformedLines = 0;
        uint64_t    nonFinitePositions = 0;
        uint64_t    nonFiniteNormals = 0;
        uint64_t    nonFiniteUvs = 0;
        uint64_t    zeroLengthNormals = 0;
        uint64_t    unnormalizedNormals = 0;
        uint64_t    outOfRangeUvs = 0;
        uint64_t    invalidIndices = 0;
        uint64_t    negativeIndices = 0;
        uint64_t    missingNormalRefs = 0;
        uint64_t    missingUvRefs = 0;
        uint64_t    degenerateIndexTris = 0;
        uint64_t    zeroAreaTris = 0;
        uint64_t    duplicateFaces = 0;
        uint64_t    duplicatePositions = 0;
        uint64_t    inconsistentWindingEdges = 0;
        uint64_t    uniqueCornerVertices = 0;
        uint64_t    objectGroups = 0;
        uint64_t    materialSections = 0;
        bool        hasNormals = false;
        bool        hasUvs = false;
        bool        hasTangents = false; // OBJ format does not carry tangents
        bool        detailedAnalysisTruncated = false;
        Aabb3f      bounds;
        Vec3f       sphereCenter{};
        float       sphereRadius = 0.0f;
        std::string mtllibRef;
        std::vector<std::string> usemtlList;
        MtlReport   mtl;
        // Memory estimates matching Renderer.h 44B vertex + 4B index layout
        uint64_t    estGpuVertexBytes = 0;
        uint64_t    estGpuIndexBytes = 0;
        uint64_t    estGpuTotalBytes = 0;
        uint64_t    estUnsharedVertexBytes = 0; // worst-case 3*tris*44B if OBJ corners unindexed
        std::vector<Diagnostic> diagnostics;
    };

    namespace obj_internal
    {
        inline const char* SkipSpaces(const char* p)
        {
            while (*p == ' ' || *p == '\t') ++p;
            return p;
        }
        inline bool ParseFloat(const char*& p, float& out)
        {
            p = SkipSpaces(p);
            if (*p == '\0' || *p == '\r' || *p == '\n') return false;
            char* end = nullptr;
            out = std::strtof(p, &end);
            if (end == p) return false;
            p = end;
            return true;
        }
        inline bool ParseInt(const char*& p, int64_t& out)
        {
            p = SkipSpaces(p);
            if (*p == '\0' || *p == '\r' || *p == '\n') return false;
            char* end = nullptr;
            out = std::strtoll(p, &end, 10);
            if (end == p) return false;
            p = end;
            return true;
        }
        struct FaceVertexRef { int64_t v = 0, vt = 0, vn = 0; bool hasVt = false, hasVn = false; };
        inline bool ParseFaceToken(const char*& p, FaceVertexRef& out)
        {
            out = {};
            p = SkipSpaces(p);
            if (*p == '\0' || *p == '\r' || *p == '\n' || *p == '#') return false;
            char* end = nullptr;
            out.v = std::strtoll(p, &end, 10);
            if (end == p) return false;
            p = end;
            if (*p == '/')
            {
                ++p;
                if (*p != '/' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '\0')
                {
                    out.vt = std::strtoll(p, &end, 10);
                    if (end == p) return false;
                    out.hasVt = true;
                    p = end;
                }
                if (*p == '/')
                {
                    ++p;
                    if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '\0')
                    {
                        out.vn = std::strtoll(p, &end, 10);
                        if (end == p) return false;
                        out.hasVn = true;
                        p = end;
                    }
                }
            }
            return true;
        }
        struct TriKey
        {
            uint32_t a, b, c;
            bool operator==(const TriKey& o) const { return a == o.a && b == o.b && c == o.c; }
        };
        struct TriKeyHash
        {
            size_t operator()(const TriKey& k) const
            {
                uint64_t h = 14695981039346656037ull;
                h = Fnv1aUpdate(h, &k.a, 4);
                h = Fnv1aUpdate(h, &k.b, 4);
                h = Fnv1aUpdate(h, &k.c, 4);
                return static_cast<size_t>(h);
            }
        };
        struct EdgeKey
        {
            uint32_t lo, hi;
            bool operator==(const EdgeKey& o) const { return lo == o.lo && hi == o.hi; }
        };
        struct EdgeKeyHash
        {
            size_t operator()(const EdgeKey& k) const
            {
                return static_cast<size_t>((static_cast<uint64_t>(k.lo) << 32) ^ static_cast<uint64_t>(k.hi));
            }
        };
        struct EdgeCounts { uint32_t fwd = 0; uint32_t rev = 0; };
        struct CornerKey
        {
            uint32_t v, vt, vn;
            bool operator==(const CornerKey& o) const { return v == o.v && vt == o.vt && vn == o.vn; }
        };
        struct CornerKeyHash
        {
            size_t operator()(const CornerKey& k) const
            {
                uint64_t h = 14695981039346656037ull;
                h = Fnv1aUpdate(h, &k.v, 4);
                h = Fnv1aUpdate(h, &k.vt, 4);
                h = Fnv1aUpdate(h, &k.vn, 4);
                return static_cast<size_t>(h);
            }
        };
        struct QuantizedPos
        {
            int64_t x, y, z;
            bool operator==(const QuantizedPos& o) const { return x == o.x && y == o.y && z == o.z; }
        };
        struct QuantizedPosHash
        {
            size_t operator()(const QuantizedPos& k) const
            {
                uint64_t h = 14695981039346656037ull;
                h = Fnv1aUpdate(h, &k.x, 8);
                h = Fnv1aUpdate(h, &k.y, 8);
                h = Fnv1aUpdate(h, &k.z, 8);
                return static_cast<size_t>(h);
            }
        };
    }

    inline bool ValidateObjFile(const std::filesystem::path& path, const std::string& asset,
        bool isProxy, bool expectsNormalMap, const ValidationBudgets& budgets, GeometryReport& rep)
    {
        rep = GeometryReport{};
        rep.path = ToUtf8(path);
        rep.format = "OBJ";

        std::error_code ec;
        if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec))
        {
            rep.exists = false;
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_MISSING", asset, rep.path,
                "OBJ mesh file does not exist on disk."
            });
            return false;
        }
        rep.exists = true;
        rep.diskBytes = std::filesystem::file_size(path, ec);
        if (rep.diskBytes == 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_EMPTY_FILE", asset, rep.path,
                "OBJ mesh file is 0 bytes."
            });
            return false;
        }
        if (rep.diskBytes > budgets.maxObjFileBytes)
        {
            std::ostringstream oss;
            oss << "OBJ text file is very large (" << FormatBytes(rep.diskBytes)
                << ", threshold " << FormatBytes(budgets.maxObjFileBytes)
                << "); consider binary mesh cache or decimated LOD.";
            rep.diagnostics.push_back({
                Severity::Warning, "budget", "GEO_OBJ_FILE_LARGE", asset, rep.path, oss.str()
            });
        }

        std::FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_OPEN_FAILED", asset, rep.path,
                "Could not open OBJ file for reading."
            });
            return false;
        }
        std::vector<char> ioBuf(1u << 20); // 1 MiB read buffer for fast streaming
        std::setvbuf(f, ioBuf.data(), _IOFBF, ioBuf.size());

        std::vector<Vec3f> positions;
        bool cachePositions = true;
        std::unordered_set<obj_internal::QuantizedPos, obj_internal::QuantizedPosHash> posHash;
        std::unordered_set<obj_internal::TriKey, obj_internal::TriKeyHash> triHash;
        std::unordered_map<obj_internal::EdgeKey, obj_internal::EdgeCounts, obj_internal::EdgeKeyHash> edgeMap;
        std::unordered_set<obj_internal::CornerKey, obj_internal::CornerKeyHash> cornerSet;
        std::unordered_set<std::string> usemtlSet;
        std::vector<obj_internal::FaceVertexRef> faceRefs;
        faceRefs.reserve(16);

        bool detailedEnabled = true;
        double sumX = 0.0, sumY = 0.0, sumZ = 0.0;

        std::string line;
        line.reserve(256);
        char chunk[4096];

        auto processLine = [&](std::string_view sv)
        {
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
            while (!sv.empty() && (sv.back() == '\r' || sv.back() == '\n' || sv.back() == ' ')) sv.remove_suffix(1);
            if (sv.empty() || sv.front() == '#') return;

            if (sv.size() >= 2 && sv[0] == 'v' && (sv[1] == ' ' || sv[1] == '\t'))
            {
                const char* p = sv.data() + 2;
                float x = 0, y = 0, z = 0;
                if (!obj_internal::ParseFloat(p, x) || !obj_internal::ParseFloat(p, y) || !obj_internal::ParseFloat(p, z))
                {
                    ++rep.malformedLines;
                    return;
                }
                ++rep.posCount;
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
                {
                    ++rep.nonFinitePositions;
                    return;
                }
                Vec3f pt{ x, y, z };
                rep.bounds.Expand(pt);
                sumX += x; sumY += y; sumZ += z;
                if (cachePositions)
                {
                    if (positions.size() < budgets.maxPositionCacheVerts)
                        positions.push_back(pt);
                    else
                        cachePositions = false;
                }
                if (detailedEnabled)
                {
                    if (rep.posCount <= budgets.maxDetailedAnalysisVerts)
                    {
                        obj_internal::QuantizedPos qp{
                            static_cast<int64_t>(std::llround(static_cast<double>(x) * 100000.0)),
                            static_cast<int64_t>(std::llround(static_cast<double>(y) * 100000.0)),
                            static_cast<int64_t>(std::llround(static_cast<double>(z) * 100000.0))
                        };
                        if (!posHash.insert(qp).second) ++rep.duplicatePositions;
                    }
                    else
                    {
                        posHash.clear();
                        detailedEnabled = false;
                        rep.detailedAnalysisTruncated = true;
                    }
                }
            }
            else if (sv.size() >= 3 && sv[0] == 'v' && sv[1] == 'n' && (sv[2] == ' ' || sv[2] == '\t'))
            {
                const char* p = sv.data() + 3;
                float x = 0, y = 0, z = 0;
                if (!obj_internal::ParseFloat(p, x) || !obj_internal::ParseFloat(p, y) || !obj_internal::ParseFloat(p, z))
                {
                    ++rep.malformedLines;
                    return;
                }
                ++rep.normalCount;
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
                {
                    ++rep.nonFiniteNormals;
                    return;
                }
                float len2 = x * x + y * y + z * z;
                if (len2 < 1e-8f) ++rep.zeroLengthNormals;
                else if (std::fabs(std::sqrt(len2) - 1.0f) > 0.05f) ++rep.unnormalizedNormals;
            }
            else if (sv.size() >= 3 && sv[0] == 'v' && sv[1] == 't' && (sv[2] == ' ' || sv[2] == '\t'))
            {
                const char* p = sv.data() + 3;
                float u = 0, v = 0;
                if (!obj_internal::ParseFloat(p, u) || !obj_internal::ParseFloat(p, v))
                {
                    ++rep.malformedLines;
                    return;
                }
                ++rep.uvCount;
                if (!std::isfinite(u) || !std::isfinite(v))
                {
                    ++rep.nonFiniteUvs;
                    return;
                }
                if (std::fabs(u) > 100.0f || std::fabs(v) > 100.0f) ++rep.outOfRangeUvs;
            }
            else if (sv.size() >= 2 && sv[0] == 'f' && (sv[1] == ' ' || sv[1] == '\t'))
            {
                ++rep.faceCount;
                faceRefs.clear();
                const char* p = sv.data() + 2;
                obj_internal::FaceVertexRef ref;
                while (obj_internal::ParseFaceToken(p, ref))
                    faceRefs.push_back(ref);
                if (faceRefs.size() < 3)
                {
                    ++rep.malformedLines;
                    return;
                }
                if (faceRefs.size() > 3) ++rep.polygonCountOver3;

                auto resolveIdx = [](int64_t raw, uint64_t count, bool& wasNeg, uint64_t& outIdx) -> bool {
                    if (raw == 0) return false;
                    if (raw < 0)
                    {
                        wasNeg = true;
                        int64_t r = static_cast<int64_t>(count) + raw;
                        if (r < 0 || static_cast<uint64_t>(r) >= count) return false;
                        outIdx = static_cast<uint64_t>(r);
                        return true;
                    }
                    uint64_t r = static_cast<uint64_t>(raw - 1);
                    if (r >= count) return false;
                    outIdx = r;
                    return true;
                };

                std::vector<uint32_t> resolvedV(faceRefs.size(), 0);
                std::vector<uint32_t> resolvedVt(faceRefs.size(), 0);
                std::vector<uint32_t> resolvedVn(faceRefs.size(), 0);
                bool faceValid = true;
                for (size_t i = 0; i < faceRefs.size(); ++i)
                {
                    bool neg = false;
                    uint64_t idx = 0;
                    if (!resolveIdx(faceRefs[i].v, rep.posCount, neg, idx))
                    {
                        ++rep.invalidIndices;
                        faceValid = false;
                    }
                    else
                    {
                        if (neg) ++rep.negativeIndices;
                        resolvedV[i] = static_cast<uint32_t>(idx);
                    }
                    if (faceRefs[i].hasVt)
                    {
                        uint64_t ti = 0; bool tn = false;
                        if (!resolveIdx(faceRefs[i].vt, rep.uvCount, tn, ti)) ++rep.invalidIndices;
                        else resolvedVt[i] = static_cast<uint32_t>(ti + 1);
                    }
                    else ++rep.missingUvRefs;
                    if (faceRefs[i].hasVn)
                    {
                        uint64_t ni = 0; bool nn = false;
                        if (!resolveIdx(faceRefs[i].vn, rep.normalCount, nn, ni)) ++rep.invalidIndices;
                        else resolvedVn[i] = static_cast<uint32_t>(ni + 1);
                    }
                    else ++rep.missingNormalRefs;
                }
                if (!faceValid) return;

                if (detailedEnabled)
                {
                    for (size_t i = 0; i < faceRefs.size(); ++i)
                        cornerSet.insert({ resolvedV[i], resolvedVt[i], resolvedVn[i] });
                }

                // Fan triangulation matching OblivionObjImporter.h
                for (size_t i = 1; i + 1 < faceRefs.size(); ++i)
                {
                    uint32_t a = resolvedV[0], b = resolvedV[i], c = resolvedV[i + 1];
                    ++rep.triangleCount;
                    if (a == b || b == c || c == a)
                    {
                        ++rep.degenerateIndexTris;
                        continue;
                    }
                    if (cachePositions && a < positions.size() && b < positions.size() && c < positions.size())
                    {
                        const Vec3f& pa = positions[a];
                        const Vec3f& pb = positions[b];
                        const Vec3f& pc = positions[c];
                        double ux = pb.x - pa.x, uy = pb.y - pa.y, uz = pb.z - pa.z;
                        double vx = pc.x - pa.x, vy = pc.y - pa.y, vz = pc.z - pa.z;
                        double cx = uy * vz - uz * vy;
                        double cy = uz * vx - ux * vz;
                        double cz = ux * vy - uy * vx;
                        double area2 = cx * cx + cy * cy + cz * cz;
                        if (area2 < 1e-18) ++rep.zeroAreaTris;
                    }
                    if (detailedEnabled)
                    {
                        if (rep.triangleCount <= budgets.maxDetailedAnalysisTris)
                        {
                            uint32_t s[3] = { a, b, c };
                            std::sort(s, s + 3);
                            if (!triHash.insert({ s[0], s[1], s[2] }).second)
                                ++rep.duplicateFaces;
                            auto addEdge = [&](uint32_t u, uint32_t w) {
                                uint32_t lo = (std::min)(u, w), hi = (std::max)(u, w);
                                auto& ecnt = edgeMap[{ lo, hi }];
                                if (u < w) ++ecnt.fwd; else ++ecnt.rev;
                            };
                            addEdge(a, b);
                            addEdge(b, c);
                            addEdge(c, a);
                        }
                        else
                        {
                            triHash.clear();
                            edgeMap.clear();
                            detailedEnabled = false;
                            rep.detailedAnalysisTruncated = true;
                        }
                    }
                }
            }
            else if (sv.size() >= 2 && (sv[0] == 'o' || sv[0] == 'g') && (sv[1] == ' ' || sv[1] == '\t'))
            {
                ++rep.objectGroups;
            }
            else if (sv.rfind("usemtl", 0) == 0 && sv.size() > 6 && (sv[6] == ' ' || sv[6] == '\t'))
            {
                std::string_view m = sv.substr(7);
                while (!m.empty() && (m.front() == ' ' || m.front() == '\t')) m.remove_prefix(1);
                std::string ms(m);
                if (!ms.empty() && usemtlSet.insert(ms).second)
                    rep.usemtlList.push_back(ms);
            }
            else if (sv.rfind("mtllib", 0) == 0 && sv.size() > 6 && (sv[6] == ' ' || sv[6] == '\t'))
            {
                std::string_view m = sv.substr(7);
                while (!m.empty() && (m.front() == ' ' || m.front() == '\t')) m.remove_prefix(1);
                if (rep.mtllibRef.empty()) rep.mtllibRef = std::string(m);
            }
        };

        while (true)
        {
            size_t n = std::fread(chunk, 1, sizeof(chunk), f);
            if (n == 0) break;
            const char* start = chunk;
            const char* end = chunk + n;
            while (start < end)
            {
                const char* nl = static_cast<const char*>(std::memchr(start, '\n', static_cast<size_t>(end - start)));
                if (nl)
                {
                    line.append(start, static_cast<size_t>(nl - start));
                    processLine(line);
                    line.clear();
                    start = nl + 1;
                }
                else
                {
                    line.append(start, static_cast<size_t>(end - start));
                    break;
                }
            }
        }
        if (!line.empty()) processLine(line);
        std::fclose(f);

        rep.hasNormals = (rep.normalCount > 0);
        rep.hasUvs = (rep.uvCount > 0);
        rep.materialSections = rep.usemtlList.size();
        rep.uniqueCornerVertices = detailedEnabled ? static_cast<uint64_t>(cornerSet.size()) : rep.posCount;
        std::sort(rep.usemtlList.begin(), rep.usemtlList.end());

        // Winding consistency across manifold edges (two adjacent triangles sharing an edge in same direction)
        if (detailedEnabled)
        {
            for (const auto& kv : edgeMap)
            {
                if (kv.second.fwd > 1 || kv.second.rev > 1)
                    ++rep.inconsistentWindingEdges;
            }
        }

        // Bounding sphere
        if (rep.bounds.valid)
        {
            rep.sphereCenter = rep.bounds.Center();
            double maxR2 = 0.0;
            if (cachePositions && !positions.empty())
            {
                for (const auto& p : positions)
                {
                    double dx = p.x - rep.sphereCenter.x;
                    double dy = p.y - rep.sphereCenter.y;
                    double dz = p.z - rep.sphereCenter.z;
                    double r2 = dx * dx + dy * dy + dz * dz;
                    if (r2 > maxR2) maxR2 = r2;
                }
                rep.sphereRadius = static_cast<float>(std::sqrt(maxR2));
            }
            else
            {
                Vec3f sz = rep.bounds.Size();
                rep.sphereRadius = 0.5f * std::sqrt(sz.x * sz.x + sz.y * sz.y + sz.z * sz.z);
            }
        }
        (void)sumX; (void)sumY; (void)sumZ;

        // Parse referenced MTL if present
        if (!rep.mtllibRef.empty())
        {
            std::filesystem::path mtlPath = path.parent_path() / FromUtf8(rep.mtllibRef);
            if (!ParseMtlFile(mtlPath, rep.mtl))
            {
                rep.diagnostics.push_back({
                    Severity::Warning, "material", "MAT_MTL_MISSING", asset, ToUtf8(mtlPath),
                    "OBJ references mtllib '" + rep.mtllibRef + "' but file could not be opened."
                });
            }
            else
            {
                if (!rep.mtl.hasAnyTextureMap)
                {
                    rep.diagnostics.push_back({
                        Severity::Info, "material", "MAT_MTL_NO_TEXMAPS", asset, rep.mtl.path,
                        "MTL file contains no texture map lines (map_Kd/map_Bump/etc.); engine must bind textures via manifest."
                    });
                }
                // Check usemtl names against MTL newmtl definitions
                std::unordered_set<std::string> defined;
                for (const auto& m : rep.mtl.materials) defined.insert(m.name);
                for (const auto& u : rep.usemtlList)
                {
                    if (defined.find(u) == defined.end())
                    {
                        rep.diagnostics.push_back({
                            Severity::Warning, "material", "MAT_USEMTL_UNDEFINED", asset, rep.mtl.path,
                            "OBJ references material '" + u + "' which is not defined in '" + rep.mtllibRef + "'."
                        });
                    }
                }
            }
        }

        // Geometry diagnostics
        if (rep.posCount == 0 || rep.triangleCount == 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_EMPTY_MESH", asset, rep.path,
                "Mesh contains zero vertices or zero triangles."
            });
        }
        if (rep.nonFinitePositions > 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_NONFINITE_POS", asset, rep.path,
                "Found " + std::to_string(rep.nonFinitePositions) + " non-finite (NaN/Inf) vertex positions."
            });
        }
        if (rep.nonFiniteNormals > 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_NONFINITE_NORMAL", asset, rep.path,
                "Found " + std::to_string(rep.nonFiniteNormals) + " non-finite (NaN/Inf) vertex normals."
            });
        }
        if (rep.nonFiniteUvs > 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_NONFINITE_UV", asset, rep.path,
                "Found " + std::to_string(rep.nonFiniteUvs) + " non-finite (NaN/Inf) UV coordinates."
            });
        }
        if (rep.invalidIndices > 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_INVALID_INDEX", asset, rep.path,
                "Found " + std::to_string(rep.invalidIndices) + " out-of-range or zero OBJ face indices."
            });
        }
        if (rep.malformedLines > 0)
        {
            rep.diagnostics.push_back({
                Severity::Error, "geometry", "GEO_MALFORMED_LINE", asset, rep.path,
                "Found " + std::to_string(rep.malformedLines) + " malformed OBJ lines (bad vertex/normal/UV/face syntax)."
            });
        }
        if (rep.negativeIndices > 0)
        {
            rep.diagnostics.push_back({
                Severity::Info, "geometry", "GEO_NEGATIVE_INDICES", asset, rep.path,
                "OBJ uses negative relative indices (" + std::to_string(rep.negativeIndices) + " refs)."
            });
        }
        if (rep.posCount > 0 && rep.triangleCount > 0 && !rep.hasNormals)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_MISSING_NORMALS", asset, rep.path,
                "Mesh has no vertex normals; OblivionObjImporter.h will synthesize normals (or default to +Y on degenerate faces)."
            });
        }
        else if (rep.missingNormalRefs > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_PARTIAL_NORMALS", asset, rep.path,
                std::to_string(rep.missingNormalRefs) + " face corners are missing normal indices."
            });
        }
        if (rep.zeroLengthNormals > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_ZERO_NORMAL", asset, rep.path,
                "Found " + std::to_string(rep.zeroLengthNormals) + " zero-length normals."
            });
        }
        if (rep.unnormalizedNormals > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_UNNORMALIZED_NORMAL", asset, rep.path,
                "Found " + std::to_string(rep.unnormalizedNormals) + " non-unit-length normals (|n| deviates >5% from 1)."
            });
        }
        if (rep.posCount > 0 && rep.triangleCount > 0 && !rep.hasUvs)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_MISSING_UVS", asset, rep.path,
                "Mesh has no UV coordinates; textures cannot map properly."
            });
        }
        else if (rep.missingUvRefs > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_PARTIAL_UVS", asset, rep.path,
                std::to_string(rep.missingUvRefs) + " face corners are missing UV indices."
            });
        }
        if (rep.outOfRangeUvs > 0)
        {
            rep.diagnostics.push_back({
                Severity::Info, "geometry", "GEO_LARGE_UV_RANGE", asset, rep.path,
                "Found " + std::to_string(rep.outOfRangeUvs) + " UV coordinates with |u| or |v| > 100 (heavy tiling or corrupted UV)."
            });
        }
        if (expectsNormalMap && !kRendererHasVertexTangents)
        {
            rep.diagnostics.push_back({
                Severity::Info, "geometry", "GEO_NO_TANGENTS", asset, rep.path,
                "Asset references a normal map, but OBJ format and renderer MeshVertex (44 B) do not carry tangent vectors; shader must derive TBN or importer must generate tangents."
            });
        }
        if (rep.degenerateIndexTris > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_DEGENERATE_INDEX_TRI", asset, rep.path,
                "Found " + std::to_string(rep.degenerateIndexTris) + " triangles with duplicate vertex indices."
            });
        }
        if (rep.zeroAreaTris > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_ZERO_AREA_TRI", asset, rep.path,
                "Found " + std::to_string(rep.zeroAreaTris) + " geometric zero-area/collinear triangles."
            });
        }
        if (rep.duplicateFaces > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_DUPLICATE_FACES", asset, rep.path,
                "Found " + std::to_string(rep.duplicateFaces) + " duplicate triangles sharing identical vertex triples."
            });
        }
        if (rep.duplicatePositions > 0 && rep.posCount > 0)
        {
            double pct = (100.0 * static_cast<double>(rep.duplicatePositions)) / static_cast<double>(rep.posCount);
            if (pct > 10.0)
            {
                std::ostringstream oss;
                oss << rep.duplicatePositions << " duplicate vertex positions (" << std::fixed << std::setprecision(1)
                    << pct << "% of vertices); welding may reduce memory.";
                rep.diagnostics.push_back({
                    Severity::Info, "geometry", "GEO_DUPLICATE_POSITIONS", asset, rep.path, oss.str()
                });
            }
        }
        if (rep.inconsistentWindingEdges > 0)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "geometry", "GEO_WINDING_INCONSISTENT", asset, rep.path,
                "Found " + std::to_string(rep.inconsistentWindingEdges) + " shared edges with inconsistent triangle winding (or non-manifold overlap)."
            });
        }
        if (rep.materialSections > 1)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "material", "GEO_MULTI_MATERIAL_OBJ", asset, rep.path,
                "OBJ contains " + std::to_string(rep.materialSections) + " 'usemtl' sections; OblivionObjImporter.h flattens OBJ into a single material."
            });
        }
        if (rep.materialSections > budgets.maxMaterialSections)
        {
            rep.diagnostics.push_back({
                Severity::Warning, "budget", "GEO_MANY_MAT_SECTIONS", asset, rep.path,
                "Material section count exceeds draw-call budget threshold."
            });
        }
        if (rep.detailedAnalysisTruncated)
        {
            rep.diagnostics.push_back({
                Severity::Info, "geometry", "GEO_DETAILED_CHECK_CAPPED", asset, rep.path,
                "Mesh exceeded detailed-analysis cap; duplicate-face/vertex and shared-edge winding checks were skipped to keep memory bounded."
            });
        }
        if (rep.bounds.valid)
        {
            Vec3f sz = rep.bounds.Size();
            float maxDim = (std::max)({ sz.x, sz.y, sz.z });
            if (maxDim > 500.0f)
            {
                rep.diagnostics.push_back({
                    Severity::Warning, "geometry", "GEO_EXTREME_SCALE_LARGE", asset, rep.path,
                    "Mesh bounding dimension exceeds 500 m (possible unit mismatch, e.g. mm/cm exported as meters)."
                });
            }
            if (rep.bounds.min.y > 0.5f)
            {
                std::ostringstream oss;
                oss << "Mesh minimum Y is " << std::fixed << std::setprecision(2) << rep.bounds.min.y
                    << " m above origin (floating pivot offset).";
                rep.diagnostics.push_back({
                    Severity::Warning, "geometry", "GEO_FLOATING_PIVOT", asset, rep.path, oss.str()
                });
            }
        }
        uint32_t triCap = isProxy ? budgets.maxSingleProxyTriangles : budgets.maxSingleAssetTriangles;
        if (rep.triangleCount > triCap)
        {
            std::ostringstream oss;
            oss << "Triangle count (" << rep.triangleCount << ") exceeds recommended "
                << (isProxy ? "proxy" : "full") << " budget (" << triCap << ").";
            rep.diagnostics.push_back({
                Severity::Warning, "budget", isProxy ? "GEO_PROXY_HIGH_POLY" : "GEO_HIGH_POLY", asset, rep.path, oss.str()
            });
        }

        // Memory estimates (explicitly labeled as estimates in reports)
        uint64_t estVerts = rep.uniqueCornerVertices > 0 ? rep.uniqueCornerVertices : rep.posCount;
        rep.estGpuVertexBytes = estVerts * kRendererVertexStrideBytes;
        rep.estGpuIndexBytes  = rep.triangleCount * 3ull * kRendererIndexStrideBytes;
        rep.estGpuTotalBytes  = rep.estGpuVertexBytes + rep.estGpuIndexBytes;
        rep.estUnsharedVertexBytes = rep.triangleCount * 3ull * kRendererVertexStrideBytes;

        rep.valid = (rep.posCount > 0 && rep.triangleCount > 0 &&
                     rep.nonFinitePositions == 0 && rep.nonFiniteNormals == 0 &&
                     rep.nonFiniteUvs == 0 && rep.invalidIndices == 0 &&
                     rep.malformedLines == 0);
        return rep.valid;
    }

    // -------------------------------------------------------------------------
    //  Lightweight GLB Binary Header + JSON Chunk Inspector (no full GLB importer)
    // -------------------------------------------------------------------------
    struct GlbInfo
    {
        bool     exists = false;
        bool     valid = false;
        uint32_t version = 0;
        uint64_t diskBytes = 0;
        uint32_t meshCount = 0;
        uint32_t materialCount = 0;
        uint32_t imageCount = 0;
        bool     hasSkinOrAnimation = false;
        bool     hasTangents = false;
        bool     hasTexcoord1 = false;
        std::vector<std::string> unsupportedMaterialExts;
        std::vector<Diagnostic> diagnostics;
    };

    inline bool InspectGlbHeader(const std::filesystem::path& path, const std::string& asset, GlbInfo& out)
    {
        out = GlbInfo{};
        std::error_code ec;
        if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec))
            return false;
        out.exists = true;
        out.diskBytes = std::filesystem::file_size(path, ec);

        std::FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
            return false;
        uint32_t hdr[3] = {};
        if (std::fread(hdr, 4, 3, f) != 3)
        {
            std::fclose(f);
            out.diagnostics.push_back({ Severity::Error, "format", "GLB_TRUNCATED", asset, ToUtf8(path), "GLB header is truncated." });
            return false;
        }
        if (hdr[0] != 0x46546C67u /* 'glTF' */)
        {
            std::fclose(f);
            out.diagnostics.push_back({ Severity::Error, "format", "GLB_BAD_MAGIC", asset, ToUtf8(path), "GLB missing 'glTF' magic header." });
            return false;
        }
        out.version = hdr[1];
        if (hdr[1] != 2)
        {
            std::fclose(f);
            out.diagnostics.push_back({ Severity::Error, "format", "GLB_BAD_VERSION", asset, ToUtf8(path), "Only glTF 2.0 GLB is supported for inspection." });
            return false;
        }
        uint32_t chunkHdr[2] = {};
        if (std::fread(chunkHdr, 4, 2, f) != 2 || chunkHdr[1] != 0x4E4F534Au /* 'JSON' */ || chunkHdr[0] > 32u * 1024u * 1024u)
        {
            std::fclose(f);
            out.diagnostics.push_back({ Severity::Error, "format", "GLB_BAD_JSON_CHUNK", asset, ToUtf8(path), "GLB first chunk is missing or not valid JSON." });
            return false;
        }
        std::string json(chunkHdr[0], '\0');
        if (std::fread(json.data(), 1, chunkHdr[0], f) != chunkHdr[0])
        {
            std::fclose(f);
            out.diagnostics.push_back({ Severity::Error, "format", "GLB_TRUNCATED_JSON", asset, ToUtf8(path), "GLB JSON chunk is truncated." });
            return false;
        }
        std::fclose(f);

        JsonValue root;
        std::string err; int el = 0, ec2 = 0;
        JsonParser jp;
        if (!jp.Parse(json, root, err, el, ec2))
        {
            out.diagnostics.push_back({ Severity::Error, "format", "GLB_INVALID_JSON", asset, ToUtf8(path), "GLB JSON parse error: " + err });
            return false;
        }
        out.valid = true;
        if (auto* a = root.Get("meshes"); a && a->IsArray())
        {
            out.meshCount = static_cast<uint32_t>(a->arrVal.size());
            for (const auto& m : a->arrVal)
            {
                if (auto* prims = m.Get("primitives"); prims && prims->IsArray())
                {
                    for (const auto& p : prims->arrVal)
                    {
                        if (auto* attrs = p.Get("attributes"); attrs && attrs->IsObject())
                        {
                            if (attrs->HasKey("TANGENT")) out.hasTangents = true;
                            if (attrs->HasKey("TEXCOORD_1")) out.hasTexcoord1 = true;
                        }
                    }
                }
            }
        }
        if (auto* a = root.Get("materials"); a && a->IsArray())
            out.materialCount = static_cast<uint32_t>(a->arrVal.size());
        if (auto* a = root.Get("images"); a && a->IsArray())
            out.imageCount = static_cast<uint32_t>(a->arrVal.size());
        if ((root.HasKey("skins") && root.Get("skins")->IsArray() && !root.Get("skins")->arrVal.empty()) ||
            (root.HasKey("animations") && root.Get("animations")->IsArray() && !root.Get("animations")->arrVal.empty()))
        {
            out.hasSkinOrAnimation = true;
            out.diagnostics.push_back({
                Severity::Warning, "format", "GLB_HAS_ANIM_OR_SKIN", asset, ToUtf8(path),
                "Source GLB contains skins/animations; OBLIVION currently has no skeletal or animation importer/runtime."
            });
        }
        if (auto* exts = root.Get("extensionsUsed"); exts && exts->IsArray())
        {
            for (const auto& e : exts->arrVal)
            {
                if (e.IsString()) out.unsupportedMaterialExts.push_back(e.strVal);
            }
            std::sort(out.unsupportedMaterialExts.begin(), out.unsupportedMaterialExts.end());
        }
        return true;
    }

    // -------------------------------------------------------------------------
    //  Per-Asset Combined Report
    // -------------------------------------------------------------------------
    struct MaterialReport
    {
        std::string name;
        std::string manifestAlphaMode = "OPAQUE";
        std::string materialAlphaMode;
        bool        doubleSided = false;
        bool        hasAlbedo = false;
        bool        hasNormal = false;
        bool        hasRoughness = false;
        bool        hasMetallic = false;
        bool        hasAO = false;
        bool        hasEmissive = false;
        bool        hasOpacity = false;
        bool        hasTexcoordRef = false;
        std::vector<std::string> missingMaps;
        std::vector<std::string> unsupportedFeatures;
        std::vector<Diagnostic>  diagnostics;
    };

    struct AssetReport
    {
        std::string label;
        std::string name;
        std::string category;
        std::string source;
        std::string license;
        std::string fileFormat;
        std::string alphaMode;
        bool        hasProxy = false;
        bool        hasSourceGlb = false;
        uint64_t    manifestTrianglesFull = 0;
        uint64_t    manifestTrianglesProxy = 0;
        bool        manifestHasTrianglesProxy = false;
        GeometryReport fullMesh;
        GeometryReport proxyMesh;
        GlbInfo     sourceGlb;
        std::vector<TextureReport> textures;
        std::vector<MaterialReport> materials;
        // Memory summary (ALL ESTIMATES)
        uint64_t    estGpuTextureBytesFullMips = 0;
        uint64_t    estGpuTextureBytesBC = 0;
        uint64_t    estCpuDecodedTextureBytes = 0;
        uint64_t    estGpuGeometryBytesFull = 0;
        uint64_t    estGpuGeometryBytesProxy = 0;
        std::string lodRecommendation;
        uint32_t    errorCount = 0;
        uint32_t    warningCount = 0;
        uint32_t    infoCount = 0;
        std::vector<Diagnostic> diagnostics;
    };

    struct DuplicateTextureGroup
    {
        std::string contentHash;
        uint64_t    diskBytes = 0;
        std::vector<std::string> paths;
    };

    struct OrphanScanReport
    {
        bool        performed = false;
        std::string rootDir;
        uint64_t    totalFiles = 0;
        uint64_t    totalDiskBytes = 0;
        uint64_t    unreferencedFiles = 0;
        uint64_t    unreferencedBytes = 0;
        uint64_t    duplicateGroups = 0;
        uint64_t    wastedDuplicateBytes = 0;
        std::vector<std::string> unreferencedSample; // sorted, capped for readability
        std::vector<DuplicateTextureGroup> duplicates;
    };

    struct SuiteReport
    {
        std::string suiteSource;
        std::string schema;
        std::string budgetProfile;
        ValidationBudgets budgets;
        std::vector<AssetReport> assets;
        std::vector<Diagnostic>  globalDiagnostics;
        OrphanScanReport         orphanScan;
        std::vector<DuplicateTextureGroup> referencedDuplicates;
        // Totals (ALL memory figures are ESTIMATES)
        uint64_t totalErrors = 0;
        uint64_t totalWarnings = 0;
        uint64_t totalInfos = 0;
        uint64_t totalFullTriangles = 0;
        uint64_t totalProxyTriangles = 0;
        uint64_t totalEstGpuGeomFullBytes = 0;
        uint64_t totalEstGpuGeomProxyBytes = 0;
        uint64_t totalEstGpuTexUniqueFullMipBytes = 0;
        uint64_t totalEstGpuTexUniqueBCBytes = 0;
        uint64_t totalEstCpuDecodedUniqueBytes = 0;
        uint64_t uniqueReferencedTextures = 0;
    };

    inline void RollupDiagnostics(AssetReport& ar)
    {
        // Collect nested diagnostics into asset diagnostics (deduped deterministically by sort)
        for (const auto& d : ar.fullMesh.diagnostics) ar.diagnostics.push_back(d);
        for (const auto& d : ar.proxyMesh.diagnostics) ar.diagnostics.push_back(d);
        for (const auto& d : ar.sourceGlb.diagnostics) ar.diagnostics.push_back(d);
        for (const auto& t : ar.textures)
            for (const auto& d : t.diagnostics) ar.diagnostics.push_back(d);
        for (const auto& m : ar.materials)
            for (const auto& d : m.diagnostics) ar.diagnostics.push_back(d);

        std::sort(ar.diagnostics.begin(), ar.diagnostics.end(), [](const Diagnostic& a, const Diagnostic& b) {
            if (a.severity != b.severity) return static_cast<int>(a.severity) > static_cast<int>(b.severity);
            if (a.domain != b.domain) return a.domain < b.domain;
            if (a.code != b.code) return a.code < b.code;
            if (a.path != b.path) return a.path < b.path;
            return a.message < b.message;
        });

        ar.errorCount = ar.warningCount = ar.infoCount = 0;
        for (const auto& d : ar.diagnostics)
        {
            if (d.severity == Severity::Error) ++ar.errorCount;
            else if (d.severity == Severity::Warning) ++ar.warningCount;
            else ++ar.infoCount;
        }
    }

    inline std::string BuildLodRecommendation(const AssetReport& ar, const ValidationBudgets& b)
    {
        uint64_t fullT = ar.fullMesh.triangleCount;
        uint64_t proxyT = ar.proxyMesh.triangleCount;
        if (fullT == 0) return "invalid_mesh";
        if (fullT > b.maxSingleAssetTriangles)
        {
            if (ar.hasProxy && proxyT > 0 && proxyT <= b.maxSingleProxyTriangles)
                return "use_proxy_for_instances_build_clod_for_hero";
            if (ar.hasProxy && proxyT > b.maxSingleProxyTriangles)
                return "decimate_proxy_further_and_build_multi_tier_lod";
            return "generate_proxy_and_clod_hierarchy_required";
        }
        if (ar.hasProxy && proxyT > 0 && proxyT * 10 < fullT * 9)
            return "ready_full_hero_plus_proxy_instancing";
        if (fullT <= 5000)
            return "lightweight_direct_instancing_suitable";
        return "add_lod1_or_clod_for_open_world_density";
    }

    // Validate a single asset entry from stress_runtime_manifest_v2.json
    inline void ValidateManifestV2Asset(const JsonValue& entry, const ValidationBudgets& budgets,
        IWICImagingFactory* wic, std::unordered_map<std::string, TextureReport>& texCache,
        AssetReport& ar)
    {
        ar = AssetReport{};
        ar.label = entry.GetString("label", "<unnamed>");
        ar.name = entry.GetString("name", ar.label);
        ar.category = entry.GetString("category", "Uncategorized");
        ar.source = entry.GetString("source", "Unknown");
        ar.license = entry.GetString("license", "unspecified");
        ar.alphaMode = entry.GetString("alpha_mode", "OPAQUE");
        ar.fileFormat = "OBJ";

        if (auto* tf = entry.Get("triangles_full"); tf && tf->IsNumber())
            ar.manifestTrianglesFull = static_cast<uint64_t>(std::llround(tf->numVal));
        if (auto* tp = entry.Get("triangles_proxy"); tp && tp->IsNumber())
        {
            ar.manifestHasTrianglesProxy = true;
            ar.manifestTrianglesProxy = static_cast<uint64_t>(std::llround(tp->numVal));
        }
        else
        {
            ar.diagnostics.push_back({
                Severity::Warning, "manifest", "MAN_MISSING_PROXY_TRIS", ar.label, "",
                "Manifest lacks 'triangles_proxy'; OblivionStressAssets.h falls back to 'triangles_full', inflating proxy scene triangle estimates."
            });
        }

        std::string objPath = entry.GetString("imported_obj");
        std::string proxyPath = entry.GetString("proxy_obj");
        std::string glbPath = entry.GetString("source_glb");
        std::string normalTexPath = entry.GetString("normal_texture");
        bool expectsNormal = !normalTexPath.empty();

        // Check GLB source if present
        if (!glbPath.empty())
        {
            ar.hasSourceGlb = InspectGlbHeader(FromUtf8(glbPath), ar.label, ar.sourceGlb);
        }

        // Validate full mesh OBJ
        if (objPath.empty())
        {
            ar.diagnostics.push_back({
                Severity::Error, "manifest", "MAN_MISSING_OBJ_PATH", ar.label, "",
                "Manifest entry has no 'imported_obj' path."
            });
        }
        else
        {
            std::string ext = FileExtensionLower(FromUtf8(objPath));
            if (ext != ".obj")
            {
                ar.fileFormat = NormalizeLower(ext);
                ar.diagnostics.push_back({
                    Severity::Error, "format", "GEO_UNSUPPORTED_FORMAT", ar.label, objPath,
                    "Unsupported mesh format '" + ext + "'; engine only imports Wavefront .obj."
                });
            }
            else
            {
                ValidateObjFile(FromUtf8(objPath), ar.label, false, expectsNormal, budgets, ar.fullMesh);
                ar.estGpuGeometryBytesFull = ar.fullMesh.estGpuTotalBytes;
                if (ar.fullMesh.exists && ar.manifestTrianglesFull > 0 && ar.fullMesh.triangleCount != ar.manifestTrianglesFull)
                {
                    std::ostringstream oss;
                    oss << "Manifest claims triangles_full=" << ar.manifestTrianglesFull
                        << ", actual OBJ triangle count=" << ar.fullMesh.triangleCount << ".";
                    ar.diagnostics.push_back({
                        Severity::Warning, "manifest", "MAN_TRI_COUNT_MISMATCH", ar.label, objPath, oss.str()
                    });
                }
            }
        }

        // Validate proxy OBJ if declared
        if (!proxyPath.empty())
        {
            ar.hasProxy = true;
            std::string ext = FileExtensionLower(FromUtf8(proxyPath));
            if (ext == ".obj")
            {
                ValidateObjFile(FromUtf8(proxyPath), ar.label + " (proxy)", true, expectsNormal, budgets, ar.proxyMesh);
                ar.estGpuGeometryBytesProxy = ar.proxyMesh.estGpuTotalBytes;
                if (ar.proxyMesh.exists && ar.fullMesh.exists && ar.proxyMesh.triangleCount > ar.fullMesh.triangleCount)
                {
                    ar.diagnostics.push_back({
                        Severity::Warning, "geometry", "GEO_PROXY_LARGER_THAN_FULL", ar.label, proxyPath,
                        "Proxy mesh has more triangles than the full mesh."
                    });
                }
                if (ar.proxyMesh.exists && ar.fullMesh.exists && ar.proxyMesh.triangleCount == ar.fullMesh.triangleCount)
                {
                    ar.diagnostics.push_back({
                        Severity::Info, "geometry", "GEO_PROXY_IDENTICAL_TRI_COUNT", ar.label, proxyPath,
                        "Proxy mesh has the exact same triangle count as the full mesh (no decimation applied)."
                    });
                }
            }
        }

        // Check manifest bounds vs actual OBJ bounds
        if (const auto* b = entry.Get("bounds"); b && b->IsObject() && ar.fullMesh.bounds.valid)
        {
            if (const auto* sz = b->Get("size"); sz && sz->IsArray() && sz->arrVal.size() == 3)
            {
                Vec3f actualSz = ar.fullMesh.bounds.Size();
                double msx = sz->arrVal[0].numVal, msy = sz->arrVal[1].numVal, msz = sz->arrVal[2].numVal;
                double dx = std::fabs(msx - actualSz.x);
                double dy = std::fabs(msy - actualSz.y);
                double dz = std::fabs(msz - actualSz.z);
                if (dx > 0.05 || dy > 0.05 || dz > 0.05)
                {
                    std::ostringstream oss;
                    oss << "Manifest bounds.size=[" << std::fixed << std::setprecision(2)
                        << msx << "," << msy << "," << msz << "] differs from actual OBJ bounds.size=["
                        << actualSz.x << "," << actualSz.y << "," << actualSz.z << "] (possible unsplit parent bounds).";
                    ar.diagnostics.push_back({
                        Severity::Warning, "manifest", "MAN_BOUNDS_MISMATCH", ar.label, objPath, oss.str()
                    });
                }
            }
        }

        // Validate textures referenced by manifest
        struct TexSlot { const char* key; TextureRole role; };
        const TexSlot slots[] = {
            { "albedo_texture",    TextureRole::Albedo },
            { "normal_texture",    TextureRole::Normal },
            { "roughness_texture", TextureRole::Roughness },
            { "metallic_texture",  TextureRole::Metallic },
            { "ao_texture",        TextureRole::AO },
            { "emissive_texture",  TextureRole::Emissive },
            { "alpha_texture",     TextureRole::Opacity }
        };
        std::map<std::string, bool> slotPresent;
        for (const auto& sl : slots)
        {
            std::string tp = entry.GetString(sl.key);
            slotPresent[sl.key] = !tp.empty();
            if (!tp.empty())
            {
                TextureReport tr;
                ValidateTextureFile(FromUtf8(tp), ar.label, sl.role, budgets, tr, wic, &texCache);
                ar.estGpuTextureBytesFullMips += tr.estGpuBytesFullMipChain;
                ar.estGpuTextureBytesBC += tr.estGpuBytesIfBCCompressed;
                ar.estCpuDecodedTextureBytes += tr.estCpuDecodedBytes;
                ar.textures.push_back(std::move(tr));
            }
        }

        // Validate material declarations and cross-check manifest top-level vs materials[]
        MaterialReport mr;
        mr.name = ar.label;
        mr.manifestAlphaMode = ar.alphaMode;
        mr.hasAlbedo    = slotPresent["albedo_texture"];
        mr.hasNormal    = slotPresent["normal_texture"];
        mr.hasRoughness = slotPresent["roughness_texture"];
        mr.hasMetallic  = slotPresent["metallic_texture"];
        mr.hasAO        = slotPresent["ao_texture"];
        mr.hasEmissive  = slotPresent["emissive_texture"];
        mr.hasOpacity   = slotPresent["alpha_texture"];
        mr.hasTexcoordRef = ar.fullMesh.hasUvs;

        if (!mr.hasAlbedo)    mr.missingMaps.push_back("albedo");
        if (!mr.hasNormal)    mr.missingMaps.push_back("normal");
        if (!mr.hasRoughness) mr.missingMaps.push_back("roughness");
        if (!mr.hasMetallic)  mr.missingMaps.push_back("metallic");
        if (!mr.hasAO)        mr.missingMaps.push_back("ao");
        if (!mr.hasEmissive)  mr.missingMaps.push_back("emissive");
        if (!mr.hasOpacity && ar.alphaMode != "OPAQUE") mr.missingMaps.push_back("opacity");

        if (!kRendererSupportsFullPBR && (mr.hasNormal || mr.hasRoughness || mr.hasMetallic || mr.hasAO))
        {
            mr.unsupportedFeatures.push_back("full_pbr_shading_not_wired_in_renderer_hlsl");
        }
        if (ar.alphaMode == "MASK" || ar.alphaMode == "BLEND")
        {
            mr.unsupportedFeatures.push_back("alpha_tested_shadow_pass_skipped");
        }
        if (!ar.fullMesh.hasUvs && (mr.hasAlbedo || mr.hasNormal || mr.hasRoughness))
        {
            mr.diagnostics.push_back({
                Severity::Error, "material", "MAT_TEX_NO_UV", ar.label, objPath,
                "Material binds texture maps, but mesh lacks UV coordinates."
            });
        }

        if (const auto* mats = entry.Get("materials"); mats && mats->IsArray() && !mats->arrVal.empty())
        {
            bool anyMatHasNormal = false;
            bool anyMatHasMR = false;
            bool anyMatHasAO = false;
            for (const auto& jm : mats->arrVal)
            {
                if (!jm.IsObject()) continue;
                std::string mname = jm.GetString("name", "unnamed");
                if (mr.materialAlphaMode.empty()) mr.materialAlphaMode = jm.GetString("alphaMode");
                if (jm.GetBool("doubleSided", false)) mr.doubleSided = true;

                auto checkTexIdx = [&](const char* key) -> bool {
                    const auto* v = jm.Get(key);
                    if (!v || v->IsNull()) return false;
                    if (!v->IsNumber() || v->numVal < 0)
                    {
                        mr.diagnostics.push_back({
                            Severity::Error, "material", "MAT_INVALID_TEX_INDEX", ar.label, mname,
                            std::string("Material property '") + key + "' has invalid texture index."
                        });
                        return false;
                    }
                    if (ar.sourceGlb.valid && static_cast<uint32_t>(v->numVal) >= ar.sourceGlb.imageCount)
                    {
                        mr.diagnostics.push_back({
                            Severity::Error, "material", "MAT_TEX_INDEX_OOB", ar.label, mname,
                            std::string("Material property '") + key + "' references image index out of GLB image bounds."
                        });
                    }
                    return true;
                };
                checkTexIdx("baseColorTexture");
                if (checkTexIdx("normalTexture")) anyMatHasNormal = true;
                if (checkTexIdx("metallicRoughnessTexture")) anyMatHasMR = true;
                if (checkTexIdx("occlusionTexture")) anyMatHasAO = true;

                std::string matAlpha = jm.GetString("alphaMode", "");
                if (!matAlpha.empty() && NormalizeLower(matAlpha) != NormalizeLower(ar.alphaMode))
                {
                    mr.diagnostics.push_back({
                        Severity::Warning, "material", "MAT_ALPHA_MODE_MISMATCH", ar.label, mname,
                        "Manifest top-level alpha_mode='" + ar.alphaMode + "' disagrees with material alphaMode='" + matAlpha + "'."
                    });
                }
            }
            if (anyMatHasNormal && !mr.hasNormal)
            {
                mr.diagnostics.push_back({
                    Severity::Warning, "material", "MAT_UNWIRED_NORMAL_MAP", ar.label, "",
                    "Source GLB material declares a normalTexture, but manifest top-level 'normal_texture' is null."
                });
            }
            if (anyMatHasMR && !mr.hasRoughness && !mr.hasMetallic)
            {
                mr.diagnostics.push_back({
                    Severity::Warning, "material", "MAT_UNWIRED_ORM_MAP", ar.label, "",
                    "Source GLB material declares metallicRoughnessTexture, but manifest roughness_texture and metallic_texture are both null."
                });
            }
            if (anyMatHasAO && !mr.hasAO)
            {
                mr.diagnostics.push_back({
                    Severity::Info, "material", "MAT_UNWIRED_AO_MAP", ar.label, "",
                    "Source GLB material declares occlusionTexture, but manifest 'ao_texture' is null."
                });
            }
        }
        ar.materials.push_back(std::move(mr));

        ar.lodRecommendation = BuildLodRecommendation(ar, budgets);
        RollupDiagnostics(ar);
    }

    // -------------------------------------------------------------------------
    //  Cross-manifest license/consistency check
    // -------------------------------------------------------------------------
    inline void CrossCheckManifestLicenses(const std::filesystem::path& otherManifestPath, SuiteReport& suite)
    {
        std::vector<uint8_t> bytes;
        if (!ReadFileBinary(otherManifestPath, bytes))
        {
            suite.globalDiagnostics.push_back({
                Severity::Warning, "manifest", "MAN_CROSS_READ_FAILED", "", ToUtf8(otherManifestPath),
                "Could not read cross-check manifest."
            });
            return;
        }
        JsonValue root;
        std::string err; int el = 0, ec = 0;
        JsonParser jp;
        if (!jp.Parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), root, err, el, ec))
        {
            suite.globalDiagnostics.push_back({
                Severity::Warning, "manifest", "MAN_CROSS_PARSE_FAILED", "", ToUtf8(otherManifestPath),
                "Cross-check manifest JSON parse error at line " + std::to_string(el) + ": " + err
            });
            return;
        }
        const std::vector<JsonValue>* list = nullptr;
        if (root.IsArray()) list = &root.arrVal;
        else if (auto* a = root.Get("assets"); a && a->IsArray()) list = &a->arrVal;
        if (!list) return;

        std::unordered_map<std::string, std::string> otherLicense;
        for (const auto& item : *list)
        {
            std::string lbl = item.GetString("label");
            std::string lic = item.GetString("license");
            if (!lbl.empty() && !lic.empty())
                otherLicense[lbl] = lic;
        }
        for (const auto& ar : suite.assets)
        {
            auto it = otherLicense.find(ar.label);
            if (it == otherLicense.end())
            {
                // Try prefix match for split assets (e.g. pine_tree_a_bark -> pine_tree_a)
                for (const auto& kv : otherLicense)
                {
                    if (ar.label.rfind(kv.first + "_", 0) == 0) { it = otherLicense.find(kv.first); break; }
                }
            }
            if (it != otherLicense.end() && NormalizeLower(it->second) != NormalizeLower(ar.license))
            {
                suite.globalDiagnostics.push_back({
                    Severity::Warning, "manifest", "MAN_LICENSE_MISMATCH", ar.label, ToUtf8(otherManifestPath),
                    "License mismatch: primary manifest='" + ar.license + "', cross-manifest='" + it->second + "'."
                });
            }
        }
    }

    // -------------------------------------------------------------------------
    //  Scan Textures directory for orphaned / duplicate files
    // -------------------------------------------------------------------------
    inline void ScanTexturesDirectory(const std::filesystem::path& dir,
        const std::unordered_set<std::string>& referencedKeys, OrphanScanReport& out)
    {
        out = OrphanScanReport{};
        out.rootDir = ToUtf8(dir);
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec))
            return;
        out.performed = true;

        std::vector<std::filesystem::path> files;
        for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (ec) { ec.clear(); continue; }
            if (it->is_regular_file(ec)) files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());

        std::map<std::string, DuplicateTextureGroup> byHash;
        std::vector<std::string> unref;
        for (const auto& p : files)
        {
            uint64_t fsz = std::filesystem::file_size(p, ec);
            if (ec) { fsz = 0; ec.clear(); }
            ++out.totalFiles;
            out.totalDiskBytes += fsz;
            if (referencedKeys.find(NormalizePathKey(p)) == referencedKeys.end())
            {
                ++out.unreferencedFiles;
                out.unreferencedBytes += fsz;
                unref.push_back(ToUtf8(p));
            }
            if (fsz > 0)
            {
                uint64_t h = 0, hs = 0;
                if (HashFileContents(p, h, hs))
                {
                    std::string key = HexU64(h) + ":" + std::to_string(hs);
                    auto& g = byHash[key];
                    g.contentHash = HexU64(h);
                    g.diskBytes = hs;
                    g.paths.push_back(ToUtf8(p));
                }
            }
        }
        std::sort(unref.begin(), unref.end());
        if (unref.size() > 64) unref.resize(64);
        out.unreferencedSample = std::move(unref);

        for (auto& kv : byHash)
        {
            if (kv.second.paths.size() > 1)
            {
                std::sort(kv.second.paths.begin(), kv.second.paths.end());
                ++out.duplicateGroups;
                out.wastedDuplicateBytes += kv.second.diskBytes * (kv.second.paths.size() - 1);
                out.duplicates.push_back(std::move(kv.second));
            }
        }
    }

    // -------------------------------------------------------------------------
    //  Finalize Suite Totals & Duplicate Detection
    // -------------------------------------------------------------------------
    inline void FinalizeSuiteReport(SuiteReport& suite)
    {
        std::sort(suite.assets.begin(), suite.assets.end(),
            [](const AssetReport& a, const AssetReport& b) { return a.label < b.label; });

        suite.totalErrors = suite.totalWarnings = suite.totalInfos = 0;
        suite.totalFullTriangles = suite.totalProxyTriangles = 0;
        suite.totalEstGpuGeomFullBytes = suite.totalEstGpuGeomProxyBytes = 0;
        suite.totalEstGpuTexUniqueFullMipBytes = suite.totalEstGpuTexUniqueBCBytes = 0;
        suite.totalEstCpuDecodedUniqueBytes = 0;

        std::unordered_set<std::string> seenTexPath;
        std::map<std::string, DuplicateTextureGroup> byHash;

        for (const auto& ar : suite.assets)
        {
            suite.totalErrors += ar.errorCount;
            suite.totalWarnings += ar.warningCount;
            suite.totalInfos += ar.infoCount;
            suite.totalFullTriangles += ar.fullMesh.triangleCount;
            suite.totalProxyTriangles += ar.proxyMesh.exists ? ar.proxyMesh.triangleCount : ar.fullMesh.triangleCount;
            suite.totalEstGpuGeomFullBytes += ar.estGpuGeometryBytesFull;
            suite.totalEstGpuGeomProxyBytes += ar.proxyMesh.exists ? ar.estGpuGeometryBytesProxy : ar.estGpuGeometryBytesFull;

            for (const auto& t : ar.textures)
            {
                std::string pkey = NormalizePathKey(FromUtf8(t.path));
                if (seenTexPath.insert(pkey).second && t.valid)
                {
                    suite.totalEstGpuTexUniqueFullMipBytes += t.estGpuBytesFullMipChain;
                    suite.totalEstGpuTexUniqueBCBytes += t.estGpuBytesIfBCCompressed;
                    suite.totalEstCpuDecodedUniqueBytes += t.estCpuDecodedBytes;
                    if (!t.contentHash.empty())
                    {
                        std::string hk = t.contentHash + ":" + std::to_string(t.diskBytes);
                        auto& g = byHash[hk];
                        g.contentHash = t.contentHash;
                        g.diskBytes = t.diskBytes;
                        g.paths.push_back(t.path);
                    }
                }
            }
        }
        suite.uniqueReferencedTextures = seenTexPath.size();

        suite.referencedDuplicates.clear();
        for (auto& kv : byHash)
        {
            if (kv.second.paths.size() > 1)
            {
                std::sort(kv.second.paths.begin(), kv.second.paths.end());
                suite.referencedDuplicates.push_back(std::move(kv.second));
            }
        }

        // Global budget diagnostics
        if (suite.totalEstGpuTexUniqueFullMipBytes > suite.budgets.gpuTextureBudgetBytes)
        {
            std::ostringstream oss;
            oss << "Unique textures estimated full mip-chain GPU memory ("
                << FormatBytes(suite.totalEstGpuTexUniqueFullMipBytes) << ") exceeds budget ("
                << FormatBytes(suite.budgets.gpuTextureBudgetBytes)
                << "). Progressive mip streaming or BC compression (~"
                << FormatBytes(suite.totalEstGpuTexUniqueBCBytes) << " est.) is required.";
            suite.globalDiagnostics.push_back({
                Severity::Warning, "budget", "BUDGET_GPU_TEX_TOTAL_EXCEEDED", "", "", oss.str()
            });
        }
        if (suite.totalEstGpuGeomFullBytes > suite.budgets.totalGeometryBudgetBytes)
        {
            std::ostringstream oss;
            oss << "Total estimated full-mesh GPU geometry memory ("
                << FormatBytes(suite.totalEstGpuGeomFullBytes) << ") exceeds budget ("
                << FormatBytes(suite.budgets.totalGeometryBudgetBytes) << ").";
            suite.globalDiagnostics.push_back({
                Severity::Warning, "budget", "BUDGET_GPU_GEOM_TOTAL_EXCEEDED", "", "", oss.str()
            });
        }
        if (suite.totalEstCpuDecodedUniqueBytes > suite.budgets.cpuDecodedBudgetBytes)
        {
            std::ostringstream oss;
            oss << "Unique textures estimated CPU decoded mip cache ("
                << FormatBytes(suite.totalEstCpuDecodedUniqueBytes) << ") exceeds CPU budget ("
                << FormatBytes(suite.budgets.cpuDecodedBudgetBytes) << ").";
            suite.globalDiagnostics.push_back({
                Severity::Warning, "budget", "BUDGET_CPU_TEX_CACHE_EXCEEDED", "", "", oss.str()
            });
        }

        std::sort(suite.globalDiagnostics.begin(), suite.globalDiagnostics.end(),
            [](const Diagnostic& a, const Diagnostic& b) {
                if (a.severity != b.severity) return static_cast<int>(a.severity) > static_cast<int>(b.severity);
                if (a.code != b.code) return a.code < b.code;
                if (a.asset != b.asset) return a.asset < b.asset;
                return a.message < b.message;
            });

        for (const auto& d : suite.globalDiagnostics)
        {
            if (d.severity == Severity::Error) ++suite.totalErrors;
            else if (d.severity == Severity::Warning) ++suite.totalWarnings;
            else ++suite.totalInfos;
        }
    }

    // -------------------------------------------------------------------------
    //  Validate an entire manifest JSON file
    // -------------------------------------------------------------------------
    inline bool ValidateManifestFile(const std::filesystem::path& manifestPath,
        const ValidationBudgets& budgets, SuiteReport& suite,
        const std::vector<std::filesystem::path>& crossManifests = {},
        const std::filesystem::path& orphanTexturesDir = {})
    {
        suite = SuiteReport{};
        suite.suiteSource = ToUtf8(manifestPath);
        suite.budgetProfile = budgets.profileName;
        suite.budgets = budgets;

        std::vector<uint8_t> raw;
        if (!ReadFileBinary(manifestPath, raw))
        {
            suite.globalDiagnostics.push_back({
                Severity::Error, "manifest", "MAN_READ_FAILED", "", suite.suiteSource,
                "Manifest file does not exist, cannot be read, or exceeds size limit."
            });
            FinalizeSuiteReport(suite);
            return false;
        }

        JsonValue root;
        std::string err; int el = 0, ec = 0;
        JsonParser jp;
        if (!jp.Parse(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()), root, err, el, ec))
        {
            std::ostringstream oss;
            oss << "Corrupted JSON manifest at line " << el << ", col " << ec << ": " << err;
            suite.globalDiagnostics.push_back({
                Severity::Error, "manifest", "MAN_CORRUPT_JSON", "", suite.suiteSource, oss.str()
            });
            FinalizeSuiteReport(suite);
            return false;
        }

        if (!root.IsObject())
        {
            suite.globalDiagnostics.push_back({
                Severity::Error, "manifest", "MAN_INVALID_ROOT", "", suite.suiteSource,
                "Expected JSON object at manifest root."
            });
            FinalizeSuiteReport(suite);
            return false;
        }

        suite.schema = root.GetString("schema", "unknown");
        const JsonValue* assetsVal = root.Get("assets");
        if (!assetsVal || !assetsVal->IsArray())
        {
            suite.globalDiagnostics.push_back({
                Severity::Error, "manifest", "MAN_MISSING_ASSETS_ARRAY", "", suite.suiteSource,
                "Manifest object is missing 'assets' array."
            });
            FinalizeSuiteReport(suite);
            return false;
        }

        WicFactoryScope wic;
        std::unordered_map<std::string, TextureReport> texCache;
        std::unordered_set<std::string> referencedKeys;

        for (const auto& entry : assetsVal->arrVal)
        {
            if (!entry.IsObject())
            {
                suite.globalDiagnostics.push_back({
                    Severity::Error, "manifest", "MAN_INVALID_ASSET_ENTRY", "", suite.suiteSource,
                    "Manifest 'assets' array contains a non-object entry."
                });
                continue;
            }
            AssetReport ar;
            ValidateManifestV2Asset(entry, budgets, wic.Get(), texCache, ar);
            for (const auto& t : ar.textures)
                referencedKeys.insert(NormalizePathKey(FromUtf8(t.path)));
            suite.assets.push_back(std::move(ar));
        }

        for (const auto& cm : crossManifests)
            CrossCheckManifestLicenses(cm, suite);

        if (!orphanTexturesDir.empty())
            ScanTexturesDirectory(orphanTexturesDir, referencedKeys, suite.orphanScan);

        FinalizeSuiteReport(suite);
        return true;
    }

    // -------------------------------------------------------------------------
    //  Deterministic JSON Report Serialization
    // -------------------------------------------------------------------------
    inline void WriteDiagnosticJson(std::ostream& os, const Diagnostic& d, const char* indent)
    {
        os << indent << "{"
           << "\"severity\":" << JsonStr(SeverityToString(d.severity)) << ","
           << "\"domain\":"   << JsonStr(d.domain) << ","
           << "\"code\":"     << JsonStr(d.code) << ","
           << "\"asset\":"    << JsonStr(d.asset) << ","
           << "\"path\":"     << JsonStr(d.path) << ","
           << "\"message\":"  << JsonStr(d.message)
           << "}";
    }

    inline std::string RenderSuiteReportJson(const SuiteReport& suite)
    {
        std::ostringstream os;
        os << "{\n";
        os << "  \"tool\": \"oblivion-asset-validator\",\n";
        os << "  \"report_version\": \"1.0\",\n";
        os << "  \"deterministic\": true,\n";
        os << "  \"memory_values_are_estimates\": true,\n";
        os << "  \"source\": " << JsonStr(suite.suiteSource) << ",\n";
        os << "  \"schema\": " << JsonStr(suite.schema) << ",\n";
        os << "  \"budget_profile\": " << JsonStr(suite.budgetProfile) << ",\n";
        os << "  \"budgets\": {\n";
        os << "    \"gpu_texture_budget_bytes_est\": " << suite.budgets.gpuTextureBudgetBytes << ",\n";
        os << "    \"cpu_decoded_budget_bytes_est\": " << suite.budgets.cpuDecodedBudgetBytes << ",\n";
        os << "    \"single_texture_max_bytes_est\": " << suite.budgets.singleTextureMaxBytes << ",\n";
        os << "    \"total_geometry_budget_bytes_est\": " << suite.budgets.totalGeometryBudgetBytes << ",\n";
        os << "    \"max_texture_dimension\": " << suite.budgets.maxTextureDimension << ",\n";
        os << "    \"max_single_asset_triangles\": " << suite.budgets.maxSingleAssetTriangles << ",\n";
        os << "    \"max_single_proxy_triangles\": " << suite.budgets.maxSingleProxyTriangles << "\n";
        os << "  },\n";
        os << "  \"summary\": {\n";
        os << "    \"asset_count\": " << suite.assets.size() << ",\n";
        os << "    \"unique_referenced_textures\": " << suite.uniqueReferencedTextures << ",\n";
        os << "    \"total_errors\": " << suite.totalErrors << ",\n";
        os << "    \"total_warnings\": " << suite.totalWarnings << ",\n";
        os << "    \"total_infos\": " << suite.totalInfos << ",\n";
        os << "    \"total_full_triangles\": " << suite.totalFullTriangles << ",\n";
        os << "    \"total_proxy_triangles\": " << suite.totalProxyTriangles << ",\n";
        os << "    \"est_gpu_geometry_full_bytes\": " << suite.totalEstGpuGeomFullBytes << ",\n";
        os << "    \"est_gpu_geometry_proxy_bytes\": " << suite.totalEstGpuGeomProxyBytes << ",\n";
        os << "    \"est_gpu_texture_unique_full_mip_bytes\": " << suite.totalEstGpuTexUniqueFullMipBytes << ",\n";
        os << "    \"est_gpu_texture_unique_bc_bytes\": " << suite.totalEstGpuTexUniqueBCBytes << ",\n";
        os << "    \"est_cpu_decoded_unique_bytes\": " << suite.totalEstCpuDecodedUniqueBytes << ",\n";
        os << "    \"is_estimate\": true\n";
        os << "  },\n";

        // Engine 12-category capability registry
        os << "  \"category_capabilities\": [\n";
        const auto& cats = GetAssetCategoryRegistry();
        for (size_t i = 0; i < cats.size(); ++i)
        {
            os << "    {\"category\":" << JsonStr(cats[i].name)
               << ",\"support\":" << JsonStr(CategorySupportToString(cats[i].support))
               << ",\"formats\":" << JsonStr(cats[i].formats)
               << ",\"notes\":" << JsonStr(cats[i].notes) << "}";
            if (i + 1 < cats.size()) os << ",";
            os << "\n";
        }
        os << "  ],\n";

        // Global diagnostics
        os << "  \"global_diagnostics\": [\n";
        for (size_t i = 0; i < suite.globalDiagnostics.size(); ++i)
        {
            WriteDiagnosticJson(os, suite.globalDiagnostics[i], "    ");
            if (i + 1 < suite.globalDiagnostics.size()) os << ",";
            os << "\n";
        }
        os << "  ],\n";

        // Referenced duplicates
        os << "  \"referenced_duplicate_textures\": [\n";
        for (size_t i = 0; i < suite.referencedDuplicates.size(); ++i)
        {
            const auto& g = suite.referencedDuplicates[i];
            os << "    {\"content_hash\":" << JsonStr(g.contentHash)
               << ",\"disk_bytes\":" << g.diskBytes << ",\"paths\":[";
            for (size_t j = 0; j < g.paths.size(); ++j)
            {
                if (j) os << ",";
                os << JsonStr(g.paths[j]);
            }
            os << "]}";
            if (i + 1 < suite.referencedDuplicates.size()) os << ",";
            os << "\n";
        }
        os << "  ],\n";

        // Orphan scan
        os << "  \"orphan_texture_scan\": {\n";
        os << "    \"performed\": " << (suite.orphanScan.performed ? "true" : "false") << ",\n";
        os << "    \"root_dir\": " << JsonStr(suite.orphanScan.rootDir) << ",\n";
        os << "    \"total_files\": " << suite.orphanScan.totalFiles << ",\n";
        os << "    \"total_disk_bytes\": " << suite.orphanScan.totalDiskBytes << ",\n";
        os << "    \"unreferenced_files\": " << suite.orphanScan.unreferencedFiles << ",\n";
        os << "    \"unreferenced_bytes\": " << suite.orphanScan.unreferencedBytes << ",\n";
        os << "    \"duplicate_groups\": " << suite.orphanScan.duplicateGroups << ",\n";
        os << "    \"wasted_duplicate_bytes\": " << suite.orphanScan.wastedDuplicateBytes << "\n";
        os << "  },\n";

        // Assets
        os << "  \"assets\": [\n";
        for (size_t i = 0; i < suite.assets.size(); ++i)
        {
            const auto& a = suite.assets[i];
            os << "    {\n";
            os << "      \"label\": " << JsonStr(a.label) << ",\n";
            os << "      \"name\": " << JsonStr(a.name) << ",\n";
            os << "      \"category\": " << JsonStr(a.category) << ",\n";
            os << "      \"source\": " << JsonStr(a.source) << ",\n";
            os << "      \"license\": " << JsonStr(a.license) << ",\n";
            os << "      \"format\": " << JsonStr(a.fileFormat) << ",\n";
            os << "      \"alpha_mode\": " << JsonStr(a.alphaMode) << ",\n";
            os << "      \"lod_recommendation\": " << JsonStr(a.lodRecommendation) << ",\n";
            os << "      \"errors\": " << a.errorCount << ",\n";
            os << "      \"warnings\": " << a.warningCount << ",\n";
            os << "      \"infos\": " << a.infoCount << ",\n";
            os << "      \"full_mesh\": {\n";
            os << "        \"path\": " << JsonStr(a.fullMesh.path) << ",\n";
            os << "        \"disk_bytes\": " << a.fullMesh.diskBytes << ",\n";
            os << "        \"valid\": " << (a.fullMesh.valid ? "true" : "false") << ",\n";
            os << "        \"positions\": " << a.fullMesh.posCount << ",\n";
            os << "        \"normals\": " << a.fullMesh.normalCount << ",\n";
            os << "        \"uvs\": " << a.fullMesh.uvCount << ",\n";
            os << "        \"unique_corner_vertices\": " << a.fullMesh.uniqueCornerVertices << ",\n";
            os << "        \"triangles\": " << a.fullMesh.triangleCount << ",\n";
            os << "        \"material_sections\": " << a.fullMesh.materialSections << ",\n";
            os << "        \"has_normals\": " << (a.fullMesh.hasNormals ? "true" : "false") << ",\n";
            os << "        \"has_uvs\": " << (a.fullMesh.hasUvs ? "true" : "false") << ",\n";
            os << "        \"has_tangents\": false,\n";
            os << "        \"degenerate_index_tris\": " << a.fullMesh.degenerateIndexTris << ",\n";
            os << "        \"zero_area_tris\": " << a.fullMesh.zeroAreaTris << ",\n";
            os << "        \"duplicate_faces\": " << a.fullMesh.duplicateFaces << ",\n";
            os << "        \"inconsistent_winding_edges\": " << a.fullMesh.inconsistentWindingEdges << ",\n";
            Vec3f sz = a.fullMesh.bounds.Size();
            os << "        \"bounds_min\": [" << JsonFloat(a.fullMesh.bounds.min.x) << "," << JsonFloat(a.fullMesh.bounds.min.y) << "," << JsonFloat(a.fullMesh.bounds.min.z) << "],\n";
            os << "        \"bounds_max\": [" << JsonFloat(a.fullMesh.bounds.max.x) << "," << JsonFloat(a.fullMesh.bounds.max.y) << "," << JsonFloat(a.fullMesh.bounds.max.z) << "],\n";
            os << "        \"bounds_size\": [" << JsonFloat(sz.x) << "," << JsonFloat(sz.y) << "," << JsonFloat(sz.z) << "],\n";
            os << "        \"bounding_sphere_radius\": " << JsonFloat(a.fullMesh.sphereRadius) << ",\n";
            os << "        \"est_gpu_vertex_bytes\": " << a.fullMesh.estGpuVertexBytes << ",\n";
            os << "        \"est_gpu_index_bytes\": " << a.fullMesh.estGpuIndexBytes << ",\n";
            os << "        \"est_gpu_total_bytes\": " << a.fullMesh.estGpuTotalBytes << ",\n";
            os << "        \"is_estimate\": true\n";
            os << "      },\n";
            os << "      \"proxy_mesh\": {\n";
            os << "        \"present\": " << (a.hasProxy ? "true" : "false") << ",\n";
            os << "        \"path\": " << JsonStr(a.proxyMesh.path) << ",\n";
            os << "        \"triangles\": " << a.proxyMesh.triangleCount << ",\n";
            os << "        \"est_gpu_total_bytes\": " << a.proxyMesh.estGpuTotalBytes << ",\n";
            os << "        \"is_estimate\": true\n";
            os << "      },\n";
            os << "      \"textures\": [\n";
            for (size_t j = 0; j < a.textures.size(); ++j)
            {
                const auto& t = a.textures[j];
                os << "        {\"role\":" << JsonStr(t.role)
                   << ",\"path\":" << JsonStr(t.path)
                   << ",\"exists\":" << (t.exists ? "true" : "false")
                   << ",\"valid\":" << (t.valid ? "true" : "false")
                   << ",\"container\":" << JsonStr(t.containerFormat)
                   << ",\"width\":" << t.width
                   << ",\"height\":" << t.height
                   << ",\"res_class\":" << JsonStr(t.resolutionClass)
                   << ",\"channels\":" << t.channels
                   << ",\"bpp\":" << t.bitsPerPixel
                   << ",\"pixel_format\":" << JsonStr(t.pixelFormatDesc)
                   << ",\"dxgi_format_est\":" << JsonStr(t.dxgiFormat)
                   << ",\"mip_count\":" << t.mipCount
                   << ",\"expected_full_mips\":" << t.expectedFullMips
                   << ",\"declared_colorspace\":" << JsonStr(t.declaredColorSpace)
                   << ",\"content_hash\":" << JsonStr(t.contentHash)
                   << ",\"disk_bytes\":" << t.diskBytes
                   << ",\"est_gpu_full_mip_bytes\":" << t.estGpuBytesFullMipChain
                   << ",\"est_gpu_bc_bytes\":" << t.estGpuBytesIfBCCompressed
                   << ",\"est_cpu_decoded_bytes\":" << t.estCpuDecodedBytes
                   << ",\"recommended_bc\":" << JsonStr(t.estRecommendedFormat)
                   << ",\"is_estimate\":true}";
                if (j + 1 < a.textures.size()) os << ",";
                os << "\n";
            }
            os << "      ],\n";
            os << "      \"materials\": [\n";
            for (size_t j = 0; j < a.materials.size(); ++j)
            {
                const auto& m = a.materials[j];
                os << "        {\"name\":" << JsonStr(m.name)
                   << ",\"alpha_mode\":" << JsonStr(m.manifestAlphaMode)
                   << ",\"double_sided\":" << (m.doubleSided ? "true" : "false")
                   << ",\"has_albedo\":" << (m.hasAlbedo ? "true" : "false")
                   << ",\"has_normal\":" << (m.hasNormal ? "true" : "false")
                   << ",\"has_roughness\":" << (m.hasRoughness ? "true" : "false")
                   << ",\"has_metallic\":" << (m.hasMetallic ? "true" : "false")
                   << ",\"has_ao\":" << (m.hasAO ? "true" : "false")
                   << ",\"has_emissive\":" << (m.hasEmissive ? "true" : "false")
                   << ",\"has_opacity\":" << (m.hasOpacity ? "true" : "false")
                   << ",\"missing_maps\":[";
                for (size_t k = 0; k < m.missingMaps.size(); ++k) { if (k) os << ","; os << JsonStr(m.missingMaps[k]); }
                os << "],\"unsupported_features\":[";
                for (size_t k = 0; k < m.unsupportedFeatures.size(); ++k) { if (k) os << ","; os << JsonStr(m.unsupportedFeatures[k]); }
                os << "]}";
                if (j + 1 < a.materials.size()) os << ",";
                os << "\n";
            }
            os << "      ],\n";
            os << "      \"diagnostics\": [\n";
            for (size_t j = 0; j < a.diagnostics.size(); ++j)
            {
                WriteDiagnosticJson(os, a.diagnostics[j], "        ");
                if (j + 1 < a.diagnostics.size()) os << ",";
                os << "\n";
            }
            os << "      ]\n";
            os << "    }";
            if (i + 1 < suite.assets.size()) os << ",";
            os << "\n";
        }
        os << "  ]\n";
        os << "}\n";
        return os.str();
    }

    // -------------------------------------------------------------------------
    //  Human-Readable Deterministic Markdown Report
    // -------------------------------------------------------------------------
    inline std::string RenderSuiteReportMarkdown(const SuiteReport& suite)
    {
        std::ostringstream os;
        os << "# OBLIVION Asset Quality & Validation Report\n\n";
        os << "> **Note:** All GPU and CPU memory values in this report are **estimates** calculated from decoded dimensions, DXGI format BPP, mip counts, and the renderer's 44-byte vertex + 4-byte index layout. They are **not** live driver VRAM allocations.\n\n";
        os << "- **Source:** `" << suite.suiteSource << "`\n";
        os << "- **Schema:** `" << suite.schema << "`\n";
        os << "- **Budget Profile:** `" << suite.budgetProfile << "`\n";
        os << "- **Assets Validated:** " << suite.assets.size() << "\n";
        os << "- **Unique Referenced Textures:** " << suite.uniqueReferencedTextures << "\n";
        os << "- **Totals:** " << suite.totalErrors << " error(s), " << suite.totalWarnings << " warning(s), " << suite.totalInfos << " info(s)\n";
        os << "- **Triangles:** full=" << suite.totalFullTriangles << ", proxy=" << suite.totalProxyTriangles << "\n";
        os << "- **Estimated GPU Geometry Memory (Full / Proxy):** " << FormatBytes(suite.totalEstGpuGeomFullBytes) << " / " << FormatBytes(suite.totalEstGpuGeomProxyBytes) << " *(est.)*\n";
        os << "- **Estimated GPU Texture Memory (Unique Full Mips, BGRA8/native):** " << FormatBytes(suite.totalEstGpuTexUniqueFullMipBytes) << " *(est.)*\n";
        os << "- **Estimated GPU Texture Memory (If BC-Compressed):** " << FormatBytes(suite.totalEstGpuTexUniqueBCBytes) << " *(est.)*\n";
        os << "- **Estimated CPU Decoded Mip Cache (Unique):** " << FormatBytes(suite.totalEstCpuDecodedUniqueBytes) << " *(est.)*\n\n";

        if (!suite.globalDiagnostics.empty())
        {
            os << "## Global Findings\n\n";
            for (const auto& d : suite.globalDiagnostics)
            {
                os << "- **[" << SeverityToString(d.severity) << "]** `" << d.code << "`"
                   << (d.asset.empty() ? "" : (" (" + d.asset + ")"))
                   << ": " << d.message << "\n";
            }
            os << "\n";
        }

        os << "## Asset Summary\n\n";
        os << "| Asset | Cat | Full Tris | Proxy Tris | Size (m) | Tex (Role: WxH) | Est. GPU Geom | Est. GPU Tex (Full Mips) | E/W | LOD Rec |\n";
        os << "|---|---|---:|---:|---|---|---:|---:|---:|---|\n";
        for (const auto& a : suite.assets)
        {
            Vec3f sz = a.fullMesh.bounds.Size();
            std::ostringstream szStr;
            szStr << std::fixed << std::setprecision(2) << sz.x << "x" << sz.y << "x" << sz.z;
            std::ostringstream texStr;
            for (size_t j = 0; j < a.textures.size(); ++j)
            {
                if (j) texStr << ", ";
                texStr << a.textures[j].role << ":" << a.textures[j].width << "x" << a.textures[j].height;
            }
            os << "| `" << a.label << "` | " << a.category
               << " | " << a.fullMesh.triangleCount
               << " | " << (a.proxyMesh.exists ? std::to_string(a.proxyMesh.triangleCount) : "-")
               << " | " << szStr.str()
               << " | " << (texStr.str().empty() ? "none" : texStr.str())
               << " | " << FormatBytes(a.estGpuGeometryBytesFull)
               << " | " << FormatBytes(a.estGpuTextureBytesFullMips)
               << " | " << a.errorCount << "/" << a.warningCount
               << " | `" << a.lodRecommendation << "` |\n";
        }
        os << "\n";

        if (suite.orphanScan.performed)
        {
            os << "## Texture Directory Audit (Orphans & Duplicates)\n\n";
            os << "- **Root:** `" << suite.orphanScan.rootDir << "`\n";
            os << "- **Total Files:** " << suite.orphanScan.totalFiles << " (" << FormatBytes(suite.orphanScan.totalDiskBytes) << ")\n";
            os << "- **Unreferenced Files:** " << suite.orphanScan.unreferencedFiles << " (" << FormatBytes(suite.orphanScan.unreferencedBytes) << ")\n";
            os << "- **Exact-Content Duplicate Groups:** " << suite.orphanScan.duplicateGroups << " (wasted: " << FormatBytes(suite.orphanScan.wastedDuplicateBytes) << ")\n\n";
        }

        os << "## Key Errors & Warnings by Asset\n\n";
        for (const auto& a : suite.assets)
        {
            if (a.errorCount == 0 && a.warningCount == 0) continue;
            os << "### `" << a.label << "` (" << a.errorCount << "E / " << a.warningCount << "W)\n\n";
            for (const auto& d : a.diagnostics)
            {
                if (d.severity == Severity::Info) continue;
                os << "- **[" << SeverityToString(d.severity) << "]** `" << d.code << "`: " << d.message << "\n";
            }
            os << "\n";
        }

        return os.str();
    }
} // namespace ob::validation
