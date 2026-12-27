#pragma once
// OblivionStressAssets.h - minimal manifest-driven stress asset loader/scene builder.
// Reads stress_runtime_manifest_v2.json (no external JSON dependency) and builds
// deterministic stress scenes (A-J) using real imported BlenderKit assets.

#include "OblivionScene.h"
#include "OblivionTexture.h"
#include "OblivionMath.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <cmath>

namespace ob
{
    struct StressAssetRecord
    {
        std::string label;
        std::string category;
        std::string name;
        std::string importedObj;
        std::string proxyObj;
        std::string albedoTexture;
        std::string normalTexture;
        std::string roughnessTexture;
        std::string metallicTexture;
        std::string aoTexture;
        std::string emissiveTexture;
        std::string alphaTexture;
        std::string opacityTexture;
        std::string alphaMode;   // OPAQUE / MASK / BLEND
        std::string renderRole;
        float tint[3] = { 1.0f, 1.0f, 1.0f };
        float boundsMin[3] = { 0,0,0 };
        float boundsMax[3] = { 0,0,0 };
        uint32_t trianglesFull = 0;
        uint32_t trianglesProxy = 0;
    };

    struct StressManifest
    {
        std::string schema;
        std::string manifestPath;
        std::string rootDir; // Assets/StressTest
        std::vector<StressAssetRecord> assets;
        std::unordered_map<std::string, size_t> byLabel;

        const StressAssetRecord* Find(const std::string& label) const
        {
            auto it = byLabel.find(label);
            if (it == byLabel.end()) return nullptr;
            return &assets[it->second];
        }
    };

    struct StressSceneConfig
    {
        char scene = 'A';
        int count = 200;          // primary instance count
        int seed = 1337;
        float spacing = 8.0f;
        float areaRadius = 120.0f;
        bool useProxy = false;    // force proxy meshes
        bool useFull = false;     // force full meshes
        bool enableAlphaCutout = true;
        // Optional render-policy optimization (OFF by default): convert authored BLEND foliage
        // that already has an alpha texture into alpha-tested MASK for order-independent
        // instancing. This does NOT modify source textures/material assets; it only changes
        // runtime draw policy. Keep disabled until visual acceptance because it changes edges.
        bool optimizeFoliageAlphaToMask = false;
    };

    struct StressCellCoverage
    {
        int trees = 0;
        int vegetation = 0; // bushes/grass/ferns
        int rocks = 0;      // rocks/stones/boulders/logs
        int total = 0;
    };

    struct StressCoverageReport
    {
        int gridCellsX = 0;
        int gridCellsZ = 0;
        float cellSizeM = 0.0f;
        int totalCells = 0;
        int occupiedCells = 0;
        int cellsWithTrees = 0;
        int cellsWithVegetation = 0;
        int cellsWithRocks = 0;
        int largestEmptyRegionCells = 0; // 4-neighborhood connected empty-cell component
        float treeDensityPerCellAvg = 0.0f;
        float vegetationDensityPerCellAvg = 0.0f;
        float rockDensityPerCellAvg = 0.0f;
        float occupiedCellPct = 0.0f;
        float treeCellPct = 0.0f;
        float vegetationCellPct = 0.0f;
        float rockCellPct = 0.0f;
        std::string largestEmptyRect; // debug "x0,z0-x1,z1 (area)"
        std::string summary;
    };

    struct StressSceneBuildResult
    {
        std::vector<SceneObjectData> objects;
        std::vector<std::string> warnings;
        std::string summary;
        uint32_t totalTriangles = 0;
        uint32_t totalObjects = 0;
        StressCoverageReport coverage{};
    };

    namespace stress_detail
    {
        inline std::string ReadFileText(const std::string& path)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f) return {};
            std::ostringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }

        inline void SkipWs(const std::string& s, size_t& i)
        {
            while (i < s.size() && (unsigned char)s[i] <= 32) ++i;
        }

        inline bool ParseString(const std::string& s, size_t& i, std::string& out)
        {
            SkipWs(s, i);
            if (i >= s.size() || s[i] != '"') return false;
            ++i;
            out.clear();
            while (i < s.size())
            {
                char c = s[i++];
                if (c == '"') return true;
                if (c == '\\')
                {
                    if (i >= s.size()) return false;
                    char e = s[i++];
                    switch (e)
                    {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (i + 4 <= s.size()) i += 4;
                        out.push_back('?');
                        break;
                    }
                    default: out.push_back(e); break;
                    }
                }
                else out.push_back(c);
            }
            return false;
        }

        inline bool ParseNumberToken(const std::string& s, size_t& i, std::string& tok)
        {
            SkipWs(s, i);
            size_t start = i;
            if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
            while (i < s.size() && (std::isdigit((unsigned char)s[i]) || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-'))
            {
                if ((s[i] == '+' || s[i] == '-') && i != start)
                {
                    char prev = s[i - 1];
                    if (prev != 'e' && prev != 'E') break;
                }
                ++i;
            }
            if (i == start) return false;
            tok = s.substr(start, i - start);
            return true;
        }

        inline bool ParseDouble(const std::string& s, size_t& i, double& v)
        {
            std::string tok;
            if (!ParseNumberToken(s, i, tok)) return false;
            char* end = nullptr;
            v = std::strtod(tok.c_str(), &end);
            return end && *end == '\0';
        }

        inline bool ParseBool(const std::string& s, size_t& i, bool& v)
        {
            SkipWs(s, i);
            if (s.compare(i, 4, "true") == 0) { i += 4; v = true; return true; }
            if (s.compare(i, 5, "false") == 0) { i += 5; v = false; return true; }
            return false;
        }

        inline bool ParseNull(const std::string& s, size_t& i)
        {
            SkipWs(s, i);
            if (s.compare(i, 4, "null") == 0) { i += 4; return true; }
            return false;
        }

        inline bool SkipValue(const std::string& s, size_t& i);

        inline bool SkipObject(const std::string& s, size_t& i)
        {
            SkipWs(s, i);
            if (i >= s.size() || s[i] != '{') return false;
            ++i;
            SkipWs(s, i);
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            while (i < s.size())
            {
                std::string key;
                if (!ParseString(s, i, key)) return false;
                SkipWs(s, i);
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
                if (!SkipValue(s, i)) return false;
                SkipWs(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return false;
            }
            return false;
        }

        inline bool SkipArray(const std::string& s, size_t& i)
        {
            SkipWs(s, i);
            if (i >= s.size() || s[i] != '[') return false;
            ++i;
            SkipWs(s, i);
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (i < s.size())
            {
                if (!SkipValue(s, i)) return false;
                SkipWs(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return false;
            }
            return false;
        }

        inline bool SkipValue(const std::string& s, size_t& i)
        {
            SkipWs(s, i);
            if (i >= s.size()) return false;
            if (s[i] == '"') { std::string tmp; return ParseString(s, i, tmp); }
            if (s[i] == '{') return SkipObject(s, i);
            if (s[i] == '[') return SkipArray(s, i);
            if (s[i] == 't' || s[i] == 'f') { bool b; return ParseBool(s, i, b); }
            if (s[i] == 'n') return ParseNull(s, i);
            double d; return ParseDouble(s, i, d);
        }

        inline bool ParseDoubleArray(const std::string& s, size_t& i, std::vector<double>& out)
        {
            SkipWs(s, i);
            if (i >= s.size() || s[i] != '[') return false;
            ++i;
            out.clear();
            SkipWs(s, i);
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            while (i < s.size())
            {
                double v = 0;
                if (!ParseDouble(s, i, v)) return false;
                out.push_back(v);
                SkipWs(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return false;
            }
            return false;
        }

        inline bool ParseAssetObject(const std::string& s, size_t& i, StressAssetRecord& a)
        {
            SkipWs(s, i);
            if (i >= s.size() || s[i] != '{') return false;
            ++i;
            while (i < s.size())
            {
                SkipWs(s, i);
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                std::string key;
                if (!ParseString(s, i, key)) return false;
                SkipWs(s, i);
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
                SkipWs(s, i);
                if (key == "label" || key == "category" || key == "name" || key == "imported_obj" || key == "proxy_obj" ||
                    key == "albedo_texture" || key == "normal_texture" || key == "roughness_texture" || key == "metallic_texture" ||
                    key == "ao_texture" || key == "emissive_texture" || key == "opacity_texture" || key == "alpha_texture" ||
                    key == "alpha_mode" || key == "render_role")
                {
                    std::string v;
                    if (i < s.size() && s[i] == '"') { if (!ParseString(s, i, v)) return false; }
                    else if (ParseNull(s, i)) { v.clear(); }
                    else return false;
                    if (key == "label") a.label = v;
                    else if (key == "category") a.category = v;
                    else if (key == "name") a.name = v;
                    else if (key == "imported_obj") a.importedObj = v;
                    else if (key == "proxy_obj") a.proxyObj = v;
                    else if (key == "albedo_texture") a.albedoTexture = v;
                    else if (key == "normal_texture") a.normalTexture = v;
                    else if (key == "roughness_texture") a.roughnessTexture = v;
                    else if (key == "metallic_texture") a.metallicTexture = v;
                    else if (key == "ao_texture") a.aoTexture = v;
                    else if (key == "emissive_texture") a.emissiveTexture = v;
                    else if (key == "opacity_texture") a.opacityTexture = v;
                    else if (key == "alpha_texture") a.alphaTexture = v;
                    else if (key == "alpha_mode") a.alphaMode = v;
                    else if (key == "render_role") a.renderRole = v;
                }
                else if (key == "bounds_min" || key == "bounds_max" || key == "tint")
                {
                    std::vector<double> vals;
                    if (!ParseDoubleArray(s, i, vals)) return false;
                    if (key == "bounds_min") { for (int k = 0; k < 3 && k < (int)vals.size(); ++k) a.boundsMin[k] = (float)vals[k]; }
                    else if (key == "bounds_max") { for (int k = 0; k < 3 && k < (int)vals.size(); ++k) a.boundsMax[k] = (float)vals[k]; }
                    else { for (int k = 0; k < 3 && k < (int)vals.size(); ++k) a.tint[k] = (float)vals[k]; }
                }
                else if (key == "triangles_full" || key == "triangles_proxy")
                {
                    double v = 0;
                    if (!ParseDouble(s, i, v)) return false;
                    if (key == "triangles_full") a.trianglesFull = (uint32_t)(std::max)(0.0, v);
                    else a.trianglesProxy = (uint32_t)(std::max)(0.0, v);
                }
                else
                {
                    if (!SkipValue(s, i)) return false;
                }
                SkipWs(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return false;
            }
            return false;
        }
    }

    inline bool LoadStressManifest(const std::string& manifestPath, StressManifest& out, std::string& error)
    {
        out = {};
        out.manifestPath = manifestPath;
        std::string text = stress_detail::ReadFileText(manifestPath);
        if (text.empty()) { error = "Could not read manifest: " + manifestPath; return false; }
        size_t i = 0;
        stress_detail::SkipWs(text, i);
        if (i >= text.size() || text[i] != '{') { error = "Manifest root is not a JSON object."; return false; }
        ++i;
        bool sawAssets = false;
        while (i < text.size())
        {
            stress_detail::SkipWs(text, i);
            if (i < text.size() && text[i] == '}') { ++i; break; }
            std::string key;
            if (!stress_detail::ParseString(text, i, key)) { error = "Manifest parse error (key)."; return false; }
            stress_detail::SkipWs(text, i);
            if (i >= text.size() || text[i] != ':') { error = "Manifest parse error (colon)."; return false; }
            ++i;
            stress_detail::SkipWs(text, i);
            if (key == "schema")
            {
                std::string v; if (!stress_detail::ParseString(text, i, v)) { error = "Manifest parse error (schema)."; return false; }
                out.schema = v;
            }
            else if (key == "assets")
            {
                if (i >= text.size() || text[i] != '[') { error = "Manifest assets is not an array."; return false; }
                ++i;
                sawAssets = true;
                stress_detail::SkipWs(text, i);
                if (i < text.size() && text[i] == ']') { ++i; }
                else
                {
                    while (i < text.size())
                    {
                        StressAssetRecord rec;
                        if (!stress_detail::ParseAssetObject(text, i, rec)) { error = "Manifest parse error (asset object)."; return false; }
                        if (!rec.label.empty())
                        {
                            out.byLabel[rec.label] = out.assets.size();
                            out.assets.push_back(std::move(rec));
                        }
                        stress_detail::SkipWs(text, i);
                        if (i < text.size() && text[i] == ',') { ++i; continue; }
                        if (i < text.size() && text[i] == ']') { ++i; break; }
                        error = "Manifest parse error (assets array)."; return false;
                    }
                }
            }
            else
            {
                if (!stress_detail::SkipValue(text, i)) { error = "Manifest parse error (value)."; return false; }
            }
            stress_detail::SkipWs(text, i);
            if (i < text.size() && text[i] == ',') { ++i; continue; }
            if (i < text.size() && text[i] == '}') { ++i; break; }
        }
        if (!sawAssets) { error = "Manifest has no assets array."; return false; }
        {
            std::string p = manifestPath;
            for (auto& c : p) if (c == '\\') c = '/';
            size_t pos = p.rfind("/Manifests/");
            if (pos != std::string::npos) out.rootDir = manifestPath.substr(0, pos);
            else {
                size_t slash = p.find_last_of('/');
                out.rootDir = (slash == std::string::npos) ? std::string() : manifestPath.substr(0, slash);
            }
        }
        error.clear();
        return true;
    }

    inline std::string StressResolvePath(const StressManifest& manifest, const std::string& maybeRelative)
    {
        if (maybeRelative.empty()) return {};
        if (maybeRelative.size() > 2 && maybeRelative[1] == ':') return maybeRelative;
        if (!maybeRelative.empty() && (maybeRelative[0] == '/' || maybeRelative[0] == '\\')) return maybeRelative;
        if (manifest.rootDir.empty()) return maybeRelative;
        std::string root = manifest.rootDir;
        char sep = '\\';
        if (!root.empty() && (root.back() == '\\' || root.back() == '/')) root.pop_back();
        return root + sep + maybeRelative;
    }

    inline float StressDeterministic01(uint32_t seed, uint32_t index, uint32_t stream)
    {
        uint32_t x = seed ^ (index * 374761393u) ^ (stream * 668265263u);
        x = (x ^ (x >> 13)) * 1274126177u;
        x ^= (x >> 16);
        return (x & 0x00FFFFFFu) / 16777215.0f;
    }

    inline void StressPickMeshPath(const StressAssetRecord& a, bool useProxy, bool useFull, std::string& outPath, bool& isProxy)
    {
        isProxy = false;
        outPath = a.importedObj;
        if (useProxy && !a.proxyObj.empty()) { outPath = a.proxyObj; isProxy = true; return; }
        if (useFull) { outPath = a.importedObj; isProxy = false; return; }
        outPath = a.importedObj;
    }

    inline float StressAlphaCutoff(const StressAssetRecord& a, bool enableAlphaCutout)
    {
        if (!enableAlphaCutout) return 0.0f;
        if (a.alphaMode == "MASK") return 0.35f;
        return 0.0f;
    }

    inline float StressOpacity(const StressAssetRecord& a)
    {
        if (a.alphaMode == "BLEND") return 0.999f;
        return 1.0f;
    }

    inline SceneObjectData MakeStressObject(const StressAssetRecord& a, ObjID id, const std::string& name,
        const std::string& meshPath,
        const float pos[3], float yawDeg, float uniformScale, bool castShadow, bool recvShadow,
        bool optimizeFoliageAlphaToMask = false)
    {
        SceneObjectData o;
        o.id = id;
        o.name = name;
        o.hasMesh = true;
        o.meshIdx = 0;
        o.meshAssetPath = meshPath;
        o.materialTexturePath = a.albedoTexture;
        o.materialNormalPath = a.normalTexture;
        o.materialRoughnessPath = a.roughnessTexture;
        o.materialMetallicPath = a.metallicTexture;
        o.materialAOPath = a.aoTexture;
        o.materialEmissivePath = a.emissiveTexture;
        o.materialOpacityPath = a.opacityTexture.empty() ? a.alphaTexture : a.opacityTexture;
        // Tuned defaults for realistic imported PBR sets.
        // PBR factors (real-asset defaults). When a map exists, factor scales it; when missing, factor is the fallback value.
        o.materialRoughness = a.roughnessTexture.empty() ? 0.85f : 1.0f;
        // Vegetation/wood/stone must be dielectric (metallic 0). Only use metallic map if explicitly authored.
        o.materialMetallic = a.metallicTexture.empty() ? 0.0f : 1.0f;
        o.materialAO = 1.0f;
        o.materialNormalScale = a.normalTexture.empty() ? 0.0f : 1.0f;
        o.materialEmissive = a.emissiveTexture.empty() ? 0.0f : 1.0f;
        o.meshColor[0] = a.tint[0]; o.meshColor[1] = a.tint[1]; o.meshColor[2] = a.tint[2];
        o.meshOpacity = StressOpacity(a);
        o.alphaCutoff = StressAlphaCutoff(a, true);
        // Pine needles currently have no authored needle albedo/alpha texture in the manifest.
        // Keep them as opaque masked geometry is wrong here; render as conservative opaque dark-green canopy proxies
        // (real bark texture remains on trunk). This avoids fake neon/white cards while preserving silhouette.
        if (a.label == "pine_tree_a_needles")
        {
            o.alphaCutoff = 0.0f;
            o.meshOpacity = 1.0f;
            o.meshColor[0] = 0.18f; o.meshColor[1] = 0.28f; o.meshColor[2] = 0.12f;
            o.materialRoughness = 0.95f;
            o.materialMetallic = 0.0f;
        }
        // Default: preserve authored blend semantics (alpha texture/color-space/mips come from source assets).
        // Optional optimized path: convert authored BLEND foliage with alpha texture to alpha-tested MASK so it
        // can use the order-independent instanced path. OFF by default; changes edge appearance and must be
        // visually accepted before use.
        if (a.alphaMode == "BLEND" && !o.materialTexturePath.empty())
        {
            if (optimizeFoliageAlphaToMask)
            {
                o.meshOpacity = 1.0f;
                o.alphaCutoff = (o.alphaCutoff > 0.0f) ? o.alphaCutoff : 0.35f;
            }
            else
            {
                // Keep authored blend behavior. Use near-opaque meshOpacity to preserve existing scene look,
                // but this remains in the transparent/blended path (not instanced) by renderer policy.
                o.meshOpacity = 0.99f;
            }
        }
        if (a.alphaMode == "MASK") { o.alphaCutoff = (o.alphaCutoff > 0.0f) ? o.alphaCutoff : 0.35f; o.meshOpacity = 1.0f; }
        o.pos[0] = pos[0]; o.pos[1] = pos[1]; o.pos[2] = pos[2];
        o.rot[1] = yawDeg;
        o.scl[0] = uniformScale; o.scl[1] = uniformScale; o.scl[2] = uniformScale;
        o.cast = castShadow;
        o.recv = recvShadow;
        return o;
    }

    inline uint32_t StressAssetTris(const StressAssetRecord& a, bool proxy)
    {
        return (proxy && a.trianglesProxy > 0) ? a.trianglesProxy : a.trianglesFull;
    }

    inline void AddStressGrid(const StressManifest& manifest, StressSceneBuildResult& out,
        const std::string& label, int count, float spacing, float originX, float originY, float originZ,
        uint32_t seed, float scaleMin, float scaleMax, bool useProxy, bool castShadow,
        bool optimizeFoliageAlphaToMask = false)
    {
        const StressAssetRecord* a = manifest.Find(label);
        if (!a) { out.warnings.push_back("Missing asset label: " + label); return; }
        std::string meshPath; bool isProxy = false;
        StressPickMeshPath(*a, useProxy, false, meshPath, isProxy);
        const int cols = (int)std::ceil(std::sqrt((double)(std::max)(1, count)));
        for (int i = 0; i < count; ++i)
        {
            const int x = i % cols;
            const int z = i / cols;
            const float jx = (StressDeterministic01(seed, (uint32_t)i, 1) - 0.5f) * spacing * 0.35f;
            const float jz = (StressDeterministic01(seed, (uint32_t)i, 2) - 0.5f) * spacing * 0.35f;
            const float yaw = StressDeterministic01(seed, (uint32_t)i, 3) * 360.0f;
            const float t = StressDeterministic01(seed, (uint32_t)i, 4);
            const float s = scaleMin + (scaleMax - scaleMin) * t;
            float pos[3] = { originX + x * spacing + jx, originY, originZ + z * spacing + jz };
            ObjID id = (ObjID)(out.objects.size() + 1);
            auto obj = MakeStressObject(*a, id, a->label + "_" + std::to_string(i), meshPath, pos, yaw, s, castShadow, true, optimizeFoliageAlphaToMask);
            out.objects.push_back(std::move(obj));
            out.totalTriangles += StressAssetTris(*a, isProxy);
        }
        out.totalObjects += (uint32_t)count;
    }

    inline void AddStressScatter(const StressManifest& manifest, StressSceneBuildResult& out,
        const std::string& label, int count, float radius, float originX, float originY, float originZ,
        uint32_t seed, float scaleMin, float scaleMax, bool useProxy, bool castShadow,
        bool optimizeFoliageAlphaToMask = false)
    {
        const StressAssetRecord* a = manifest.Find(label);
        if (!a) { out.warnings.push_back("Missing asset label: " + label); return; }
        std::string meshPath; bool isProxy = false;
        StressPickMeshPath(*a, useProxy, false, meshPath, isProxy);
        for (int i = 0; i < count; ++i)
        {
            const float u = StressDeterministic01(seed, (uint32_t)i, 11);
            const float v = StressDeterministic01(seed, (uint32_t)i, 12);
            const float ang = u * 6.28318530718f;
            const float r = std::sqrt(v) * radius;
            const float yaw = StressDeterministic01(seed, (uint32_t)i, 13) * 360.0f;
            const float t = StressDeterministic01(seed, (uint32_t)i, 14);
            const float s = scaleMin + (scaleMax - scaleMin) * t;
            float pos[3] = { originX + std::cos(ang) * r, originY, originZ + std::sin(ang) * r };
            ObjID id = (ObjID)(out.objects.size() + 1);
            auto obj = MakeStressObject(*a, id, a->label + "_" + std::to_string(i), meshPath, pos, yaw, s, castShadow, true, optimizeFoliageAlphaToMask);
            out.objects.push_back(std::move(obj));
            out.totalTriangles += StressAssetTris(*a, isProxy);
        }
        out.totalObjects += (uint32_t)count;
    }

    // Places paired meshes (e.g. pine bark + needles, bush bark + leaves) at the same transform.
    inline void AddStressScatterPair(const StressManifest& manifest, StressSceneBuildResult& out,
        const std::string& labelA, const std::string& labelB,
        int count, float radius, float originX, float originY, float originZ,
        uint32_t seed, float scaleMin, float scaleMax, bool useProxy, bool castShadow,
        bool optimizeFoliageAlphaToMask = false)
    {
        const StressAssetRecord* a = manifest.Find(labelA);
        const StressAssetRecord* b = manifest.Find(labelB);
        if (!a && !b)
        {
            out.warnings.push_back("Missing asset labels: " + labelA + ", " + labelB);
            return;
        }
        for (int i = 0; i < count; ++i)
        {
            const float u = StressDeterministic01(seed, (uint32_t)i, 11);
            const float v = StressDeterministic01(seed, (uint32_t)i, 12);
            const float ang = u * 6.28318530718f;
            const float r = std::sqrt(v) * radius;
            const float yaw = StressDeterministic01(seed, (uint32_t)i, 13) * 360.0f;
            const float t = StressDeterministic01(seed, (uint32_t)i, 14);
            const float s = scaleMin + (scaleMax - scaleMin) * t;
            float pos[3] = { originX + std::cos(ang) * r, originY, originZ + std::sin(ang) * r };
            const StressAssetRecord* pair[2] = { a, b };
            for (int pi = 0; pi < 2; ++pi)
            {
                const StressAssetRecord* rec = pair[pi];
                if (!rec) continue;
                std::string meshPath; bool isProxy = false;
                StressPickMeshPath(*rec, useProxy, false, meshPath, isProxy);
                if (meshPath.empty()) continue;
                ObjID id = (ObjID)(out.objects.size() + 1);
                auto obj = MakeStressObject(*rec, id, rec->label + "_" + std::to_string(i), meshPath, pos, yaw, s, castShadow, true, optimizeFoliageAlphaToMask);
                out.objects.push_back(std::move(obj));
                out.totalTriangles += StressAssetTris(*rec, isProxy);
                out.totalObjects += 1;
            }
        }
    }

    inline void AddStressGridPair(const StressManifest& manifest, StressSceneBuildResult& out,
        const std::string& labelA, const std::string& labelB,
        int count, float spacing, float originX, float originY, float originZ,
        uint32_t seed, float scaleMin, float scaleMax, bool useProxy, bool castShadow,
        bool optimizeFoliageAlphaToMask = false)
    {
        const StressAssetRecord* a = manifest.Find(labelA);
        const StressAssetRecord* b = manifest.Find(labelB);
        if (!a && !b)
        {
            out.warnings.push_back("Missing asset labels: " + labelA + ", " + labelB);
            return;
        }
        const int cols = (int)std::ceil(std::sqrt((double)(std::max)(1, count)));
        for (int i = 0; i < count; ++i)
        {
            const int gx = i % cols;
            const int gz = i / cols;
            const float jitterX = (StressDeterministic01(seed, (uint32_t)i, 1) - 0.5f) * spacing * 0.35f;
            const float jitterZ = (StressDeterministic01(seed, (uint32_t)i, 2) - 0.5f) * spacing * 0.35f;
            const float yaw = StressDeterministic01(seed, (uint32_t)i, 3) * 360.0f;
            const float t = StressDeterministic01(seed, (uint32_t)i, 4);
            const float s = scaleMin + (scaleMax - scaleMin) * t;
            float pos[3] = { originX + gx * spacing + jitterX, originY, originZ + gz * spacing + jitterZ };
            const StressAssetRecord* pair[2] = { a, b };
            for (int pi = 0; pi < 2; ++pi)
            {
                const StressAssetRecord* rec = pair[pi];
                if (!rec) continue;
                std::string meshPath; bool isProxy = false;
                StressPickMeshPath(*rec, useProxy, false, meshPath, isProxy);
                if (meshPath.empty()) continue;
                ObjID id = (ObjID)(out.objects.size() + 1);
                auto obj = MakeStressObject(*rec, id, rec->label + "_" + std::to_string(i), meshPath, pos, yaw, s, castShadow, true, optimizeFoliageAlphaToMask);
                out.objects.push_back(std::move(obj));
                out.totalTriangles += StressAssetTris(*rec, isProxy);
                out.totalObjects += 1;
            }
        }
    }

    // One fixed, persistent landscape population for the interactive F4
    // benchmark. The selected meshes are the derived/imported 3D OBJ proxies from
    // named BlenderKit assets; each object retains its source asset's own PBR maps.
    // Legacy low-resolution stress placeholders are deliberately excluded.
    //
    // Distribution: spatial jittered-grid cells cover the FULL landmass so every
    // suitable cell gets trees/vegetation/rocks (no center-only cluster bias).
    // Deterministic seed; natural variation via per-cell jitter, biome weights,
    // and explicit clearings. Terrain slope/bounds checks are applied later in
    // Benchmark4KBuildCase (footprint-aware grounding + slope rejection/flatten).
    inline StressSceneBuildResult BuildPersistent4KLandscape(
        const StressManifest& manifest, float centerX, float centerZ, bool optimizeFoliageAlphaToMask = false,
        bool denseForest = false)
    {
        StressSceneBuildResult out;
        const uint32_t seed = 20261225u; // deterministic
        const float worldSize = centerX * 2.0f; // reduced F4 world (expected 2048m)
        const float margin = (std::clamp)(worldSize * 0.047f, 6.0f, 96.0f); // keep assets inside bounds / away from edge cliffs
        const float minX = margin;
        const float maxX = worldSize - margin;
        const float minZ = margin;
        const float maxZ = worldSize - margin;

        // The original oak combines bark and leaves in one OBJ without UVs.
        // Use the generated UVs and padded PBR atlas for this landscape only.
        StressManifest landscapeManifest = manifest;
        if (auto it = landscapeManifest.byLabel.find("german_oak"); it != landscapeManifest.byLabel.end())
        {
            auto& oak = landscapeManifest.assets[it->second];
            const auto root = std::filesystem::path(manifest.rootDir).parent_path() /
                "Environment" / "Vegetation" / "Oak";
            oak.importedObj = oak.proxyObj = (root / "german_oak_material_mesh.obj").string();
            oak.albedoTexture = (root / "oak_atlas_albedo.png").string();
            oak.normalTexture = (root / "oak_atlas_normal.png").string();
            oak.roughnessTexture = (root / "oak_atlas_roughness.png").string();
            oak.alphaTexture.clear();
            oak.opacityTexture.clear(); // alpha is in the albedo; bark is fully opaque
            oak.alphaMode = "MASK";
            oak.trianglesFull = oak.trianglesProxy = 215964;
        }

        auto clampToWorld = [&](float v) { return std::clamp(v, minX, maxX); };
        auto inBounds = [&](float x, float z) { return x >= minX && x <= maxX && z >= minZ && z <= maxZ; };

        enum class CatKind { TreeOak, TreePine, Bush, Grass, Fern, Rock, Log };
        struct Placed2D { float x=0,z=0,r=0; CatKind kind=CatKind::Rock; };
        std::vector<Placed2D> placed2D;
        placed2D.reserve(12000);

        auto canPlace = [&](float x, float z, float r, CatKind kind) -> bool {
            // min-distance guard (category-aware). Grass/fern can be dense; trees need space.
            for (const auto& p : placed2D)
            {
                float pad = 0.8f;
                if (kind == CatKind::TreeOak || kind == CatKind::TreePine || p.kind == CatKind::TreeOak || p.kind == CatKind::TreePine)
                    pad = denseForest ? 0.8f : 2.2f; // dense: canopy-width spacing (overlapping crowns)
                if (kind == CatKind::Rock || p.kind == CatKind::Rock || kind == CatKind::Log || p.kind == CatKind::Log)
                    pad = 1.2f;
                const float minD = r + p.r + pad;
                const float dx = x - p.x, dz = z - p.z;
                if (dx*dx + dz*dz < minD*minD) return false;
            }
            return true;
        };
        auto commitPlace = [&](float x, float z, float r, CatKind kind) { placed2D.push_back({x,z,r,kind}); };

        auto placeOne = [&](const StressManifest& m, const char* label, float x, float y, float z, float yaw, float scale,
            bool useProxy, bool castShadow, CatKind kind, float radiusForSpacing) -> bool {
            if (!inBounds(x, z)) return false;
            if (!canPlace(x, z, radiusForSpacing, kind)) return false;
            const StressAssetRecord* a = m.Find(label);
            if (!a) { out.warnings.push_back(std::string("Missing asset label: ") + label); return false; }
            std::string meshPath; bool isProxy = false;
            StressPickMeshPath(*a, useProxy, false, meshPath, isProxy);
            if (meshPath.empty()) { out.warnings.push_back(std::string("No mesh path for: ") + label); return false; }
            ObjID id = (ObjID)(out.objects.size() + 1);
            float pos[3] = {x, y, z};
            auto obj = MakeStressObject(*a, id, a->label + "_" + std::to_string((int)out.objects.size()), meshPath, pos, yaw, scale, castShadow, true, optimizeFoliageAlphaToMask);
            out.objects.push_back(std::move(obj));
            out.totalTriangles += StressAssetTris(*a, isProxy);
            out.totalObjects += 1;
            commitPlace(x, z, radiusForSpacing, kind);
            return true;
        };
        auto placePair = [&](const StressManifest& m, const char* aLabel, const char* bLabel, float x, float y, float z, float yaw, float scale,
            bool useProxy, bool castShadow, CatKind kind, float radiusForSpacing) -> bool {
            if (!inBounds(x, z)) return false;
            if (!canPlace(x, z, radiusForSpacing, kind)) return false;
            const StressAssetRecord* a = m.Find(aLabel);
            const StressAssetRecord* b = m.Find(bLabel);
            if (!a && !b) { out.warnings.push_back(std::string("Missing pair: ") + aLabel + "," + bLabel); return false; }
            bool any = false;
            const StressAssetRecord* pair[2] = {a,b};
            for (int pi=0; pi<2; ++pi) {
                const StressAssetRecord* rec = pair[pi]; if (!rec) continue;
                std::string meshPath; bool isProxy = false;
                StressPickMeshPath(*rec, useProxy, false, meshPath, isProxy);
                if (meshPath.empty()) continue;
                ObjID id = (ObjID)(out.objects.size() + 1);
                float pos[3] = {x,y,z};
                auto obj = MakeStressObject(*rec, id, rec->label + "_" + std::to_string((int)out.objects.size()), meshPath, pos, yaw, scale, castShadow, true, optimizeFoliageAlphaToMask);
                out.objects.push_back(std::move(obj));
                out.totalTriangles += StressAssetTris(*rec, isProxy);
                out.totalObjects += 1;
                any = true;
            }
            if (any) commitPlace(x,z,radiusForSpacing,kind);
            return any;
        };

        // --- spatial grid coverage (full landmass) ---
        // 64m cells over the usable (margin-clamped) landmass. Every usable cell gets content.
        const float cellSize = 64.0f;
        const int cellsX = (std::max)(1, (int)std::ceil((maxX - minX) / cellSize));
        const int cellsZ = (std::max)(1, (int)std::ceil((maxZ - minZ) / cellSize));
        const int cells = (std::max)(cellsX, cellsZ); // for reporting; actual loops use cellsX/cellsZ
        struct CellInfo { float x=0,z=0; bool clearing=false; bool dense=false; bool rocky=false; };
        auto cellOriginX = [&](int cx) { return minX + cx * cellSize; };
        auto cellOriginZ = [&](int cz) { return minZ + cz * cellSize; };
        auto cellInfo = [&](int cx, int cz) -> CellInfo {
            const float x0 = cellOriginX(cx);
            const float z0 = cellOriginZ(cz);
            const float cxm = std::clamp(x0 + cellSize * 0.5f, minX, maxX);
            const float czm = std::clamp(z0 + cellSize * 0.5f, minZ, maxZ);
            CellInfo ci; ci.x=cxm; ci.z=czm;
            const float n1 = StressDeterministic01(seed, (uint32_t)(cx*73856093 ^ cz*19349663), 9001);
            const float n2 = StressDeterministic01(seed, (uint32_t)(cx*83492791 ^ cz*297121), 9002);
            ci.clearing = (n1 < 0.08f); // ~8% small clearings (natural variation, not empty dead zones)
            ci.dense    = (!ci.clearing && n2 > 0.72f);
            ci.rocky    = (StressDeterministic01(seed, (uint32_t)(cx*12345 ^ cz*67891), 9003) > 0.62f);
            const float dx = (cxm - centerX) / (worldSize*0.5f);
            const float dz = (czm - centerZ) / (worldSize*0.5f);
            const float d = std::sqrt(dx*dx + dz*dz);
            if (d < 0.10f && n1 < 0.45f) { ci.clearing = true; ci.dense = false; } // small central vista
            // Never clear edge cells: keeps full-landmass coverage visible.
            if (cx == 0 || cz == 0 || cx == cellsX-1 || cz == cellsZ-1) ci.clearing = false;
            return ci;
        };
        auto clampToCellUsable = [&](int cx, int cz, float jx, float jz, float padFrac) -> std::pair<float,float> {
            const float x0 = cellOriginX(cx);
            const float z0 = cellOriginZ(cz);
            const float loX = (std::max)(minX, x0 + padFrac * cellSize);
            const float hiX = (std::min)(maxX, (std::min)(x0 + cellSize, maxX) - padFrac * cellSize);
            const float loZ = (std::max)(minZ, z0 + padFrac * cellSize);
            const float hiZ = (std::min)(maxZ, (std::min)(z0 + cellSize, maxZ) - padFrac * cellSize);
            const float x = (loX <= hiX) ? (loX + (hiX - loX) * jx) : std::clamp(x0 + cellSize * 0.5f, minX, maxX);
            const float z = (loZ <= hiZ) ? (loZ + (hiZ - loZ) * jz) : std::clamp(z0 + cellSize * 0.5f, minZ, maxZ);
            return {x, z};
        };

        // Pass 1: TREES (oaks/pines) - every non-clearing cell gets at least 1-2 trees; dense cells more.
        for (int cz = 0; cz < cellsZ; ++cz)
        {
            for (int cx = 0; cx < cellsX; ++cx)
            {
                CellInfo ci = cellInfo(cx,cz);
                // denseForest (Chlorophyll-look package): closed canopy -
                // ~8m tree spacing instead of savanna spacing. Explicit
                // opt-in (probe --forest / editor OBLIVION_F4_FOREST).
                int treeTarget = denseForest ? (ci.clearing ? 2 : (ci.dense ? 30 : 22))
                                             : (ci.clearing ? 0 : (ci.dense ? 3 : 2));
                if (cx == 0 || cz == 0 || cx == cellsX-1 || cz == cellsZ-1) treeTarget = (std::max)(treeTarget, 1);
                for (int t = 0; t < treeTarget; ++t)
                {
                    const int maxAttempts = denseForest ? 12 : 1;
                    for (int attempt = 0; attempt < maxAttempts; ++attempt)
                    {
                        const uint32_t s = seed + (uint32_t)(cx * 131 + cz * 977 + t * 17) + (uint32_t)attempt * 104729u;
                        const float jx = StressDeterministic01(s, 1, 11);
                        const float jz = StressDeterministic01(s, 2, 12);
                        auto p = clampToCellUsable(cx, cz, jx, jz, 0.12f);
                        float x = clampToWorld(p.first + (StressDeterministic01(s,3,13)-0.5f)*4.0f);
                        float z = clampToWorld(p.second + (StressDeterministic01(s,4,14)-0.5f)*4.0f);
                        const float yaw = StressDeterministic01(s,5,15) * 360.0f;
                        const float pick = StressDeterministic01(s,6,16);
                        bool placedTree = false;
                        if (pick < 0.60f)
                        {
                            const float sc = denseForest ? (1.25f + StressDeterministic01(s,7,17) * 0.85f)
                                                         : (0.78f + StressDeterministic01(s,7,17) * 0.50f);
                            placedTree = placeOne(landscapeManifest, "german_oak", x, 0.0f, z, yaw, sc, true, true, CatKind::TreeOak, (denseForest ? 2.2f : 3.0f) * sc);
                        }
                        else
                        {
                            const float sc = 1.10f + StressDeterministic01(s,7,18) * 1.25f;
                            placedTree = placePair(manifest, "pine_tree_a_bark", "pine_tree_a_needles", x, 0.0f, z, yaw, sc, true, true, CatKind::TreePine, (denseForest ? 1.6f : 2.0f) * sc);
                        }
                        if (placedTree) break;
                    }
                }
                // occasional extra pine for natural oak/pine mixing (sparse)
                if (!ci.clearing && StressDeterministic01(seed, (uint32_t)(cx*77+cz*33), 9100) > 0.80f)
                {
                    const uint32_t s = seed + (uint32_t)(cx * 191 + cz * 433 + 7000);
                    auto p = clampToCellUsable(cx, cz, StressDeterministic01(s,1,21), StressDeterministic01(s,2,22), 0.18f);
                    const float yaw = StressDeterministic01(s,3,23) * 360.0f;
                    const float sc = 1.00f + StressDeterministic01(s,4,24) * 1.05f;
                    placePair(manifest, "pine_tree_a_bark", "pine_tree_a_needles", p.first, 0.0f, p.second, yaw, sc, true, true, CatKind::TreePine, 2.0f * sc);
                }
            }
        }

        // Pass 2: UNDERSTORY (bushes/ferns) per cell.
        for (int cz = 0; cz < cellsZ; ++cz)
        {
            for (int cx = 0; cx < cellsX; ++cx)
            {
                CellInfo ci = cellInfo(cx,cz);
                const int bushCount = denseForest ? (ci.clearing ? 4 : (ci.dense ? 16 : 12))
                                                  : (ci.clearing ? 1 : (ci.dense ? 4 : 2));
                for (int i = 0; i < bushCount; ++i)
                {
                    const uint32_t s = seed + 20000u + (uint32_t)(cx * 211 + cz * 503 + i * 19);
                    auto p = clampToCellUsable(cx, cz, StressDeterministic01(s,1,31), StressDeterministic01(s,2,32), 0.10f);
                    float x = p.first;
                    float z = p.second;
                    const float yaw = StressDeterministic01(s,3,33) * 360.0f;
                    const float pick = StressDeterministic01(s,4,34);
                    if (pick < 0.45f)
                    {
                        const float sc = 0.90f + StressDeterministic01(s,5,35) * 0.90f;
                        placeOne(manifest, "bush_rose", x, 0.0f, z, yaw, sc, true, true, CatKind::Bush, 1.0f * sc);
                    }
                    else if (pick < 0.75f)
                    {
                        const float sc = 4.8f + StressDeterministic01(s,5,36) * 3.8f;
                        placePair(manifest, "bush_wild_red_bark", "bush_wild_red_leaves", x, 0.0f, z, yaw, sc, true, true, CatKind::Bush, 0.18f * sc);
                    }
                    else
                    {
                        const float sc = 1.1f + StressDeterministic01(s,5,37) * 1.2f;
                        placeOne(manifest, "fern_tall", x, 0.0f, z, yaw, sc, true, false, CatKind::Fern, 0.45f * sc);
                    }
                }
            }
        }

        // Pass 3: GRASS (dense ground cover) per cell.
        for (int cz = 0; cz < cellsZ; ++cz)
        {
            for (int cx = 0; cx < cellsX; ++cx)
            {
                CellInfo ci = cellInfo(cx,cz);
                const int grassCount = denseForest ? (ci.clearing ? 28 : (ci.dense ? 32 : 24))
                                                   : (ci.clearing ? 3 : (ci.dense ? 8 : 5));
                for (int i = 0; i < grassCount; ++i)
                {
                    const uint32_t s = seed + 40000u + (uint32_t)(cx * 307 + cz * 911 + i * 23);
                    auto p = clampToCellUsable(cx, cz, StressDeterministic01(s,1,41), StressDeterministic01(s,2,42), 0.06f);
                    float x = p.first;
                    float z = p.second;
                    const float yaw = StressDeterministic01(s,3,43) * 360.0f;
                    if (StressDeterministic01(s,4,44) < 0.58f)
                    {
                        const float sc = 4.2f + StressDeterministic01(s,5,45) * 5.8f;
                        placeOne(manifest, "grass_clump_high", x, 0.0f, z, yaw, sc, true, false, CatKind::Grass, 0.22f * sc);
                    }
                    else
                    {
                        const float sc = 1.6f + StressDeterministic01(s,5,46) * 1.8f;
                        placeOne(manifest, "grass_clump_realistic", x, 0.0f, z, yaw, sc, true, false, CatKind::Grass, 0.24f * sc);
                    }
                }
            }
        }

        // Pass 4: ROCKS/STONES + FALLEN LOGS distributed across all cells (more in rocky cells).
        for (int cz = 0; cz < cellsZ; ++cz)
        {
            for (int cx = 0; cx < cellsX; ++cx)
            {
                CellInfo ci = cellInfo(cx,cz);
                const int rockCount = denseForest ? (ci.rocky ? 12 : 8) : (ci.rocky ? 4 : 2);
                for (int i = 0; i < rockCount; ++i)
                {
                    const uint32_t s = seed + 70000u + (uint32_t)(cx * 401 + cz * 1213 + i * 29);
                    auto p = clampToCellUsable(cx, cz, StressDeterministic01(s,1,51), StressDeterministic01(s,2,52), 0.08f);
                    float x = p.first;
                    float z = p.second;
                    const float yaw = StressDeterministic01(s,3,53) * 360.0f;
                    const float pick = StressDeterministic01(s,4,54);
                    if (pick < 0.45f)
                    {
                        const float sc = 0.9f + StressDeterministic01(s,5,55) * 1.8f;
                        placeOne(manifest, "rock_forest_stone", x, 0.0f, z, yaw, sc, true, true, CatKind::Rock, 0.55f * sc);
                    }
                    else if (pick < 0.70f)
                    {
                        const float sc = 1.8f + StressDeterministic01(s,5,56) * 2.8f;
                        placeOne(manifest, "rock_boulder", x, 0.0f, z, yaw, sc, true, true, CatKind::Rock, 0.75f * sc);
                    }
                    else
                    {
                        const float sc = 1.6f + StressDeterministic01(s,5,57) * 2.8f;
                        placeOne(manifest, "rock_mossy_boulder", x, 0.0f, z, yaw, sc, true, true, CatKind::Rock, 0.65f * sc);
                    }
                }

                const int logCount = (StressDeterministic01(seed, (uint32_t)(cx*919+cz*313), 9200) > (denseForest ? 0.35f : 0.55f)) ? 1 : 0;
                for (int i = 0; i < logCount; ++i)
                {
                    const uint32_t s = seed + 90000u + (uint32_t)(cx * 557 + cz * 1451 + i * 31);
                    auto p = clampToCellUsable(cx, cz, StressDeterministic01(s,1,61), StressDeterministic01(s,2,62), 0.12f);
                    const float yaw = StressDeterministic01(s,3,63) * 360.0f;
                    const float sc = 0.55f + StressDeterministic01(s,4,64) * 0.55f;
                    placeOne(manifest, "fallen_log", p.first, 0.0f, p.second, yaw, sc, true, true, CatKind::Log, 1.4f * sc);
                }
            }
        }

        // Coverage report (measured on placement grid)
        out.coverage.gridCellsX = cellsX;
        out.coverage.gridCellsZ = cellsZ;
        out.coverage.cellSizeM = cellSize;
        out.coverage.totalCells = cellsX * cellsZ;
        std::vector<uint8_t> occ((size_t)out.coverage.totalCells, 0);
        std::vector<int> treesPer((size_t)out.coverage.totalCells, 0);
        std::vector<int> vegPer((size_t)out.coverage.totalCells, 0);
        std::vector<int> rocksPer((size_t)out.coverage.totalCells, 0);
        auto cellIndex = [&](float x, float z) -> int {
            int cx = (int)std::floor((x - minX) / cellSize);
            int cz = (int)std::floor((z - minZ) / cellSize);
            cx = std::clamp(cx, 0, cellsX-1); cz = std::clamp(cz, 0, cellsZ-1);
            return cz * cellsX + cx;
        };
        auto classifyPlaced = [&](const std::string& name) -> int {
            if (name.find("german_oak") != std::string::npos || name.find("pine_tree_a_") != std::string::npos) return 0;
            if (name.find("bush_") != std::string::npos || name.find("grass_") != std::string::npos || name.find("fern_") != std::string::npos) return 1;
            return 2;
        };
        for (const auto& o : out.objects)
        {
            const int idx = cellIndex(o.pos[0], o.pos[2]);
            occ[(size_t)idx] = 1;
            const int k = classifyPlaced(o.name);
            if (k==0) treesPer[(size_t)idx]++;
            else if (k==1) vegPer[(size_t)idx]++;
            else rocksPer[(size_t)idx]++;
        }
        for (int i=0;i<out.coverage.totalCells;++i) {
            if (occ[(size_t)i]) out.coverage.occupiedCells++;
            if (treesPer[(size_t)i]>0) out.coverage.cellsWithTrees++;
            if (vegPer[(size_t)i]>0) out.coverage.cellsWithVegetation++;
            if (rocksPer[(size_t)i]>0) out.coverage.cellsWithRocks++;
        }
        const float denom = (float)(std::max)(1,out.coverage.totalCells);
        out.coverage.occupiedCellPct = 100.0f * (float)out.coverage.occupiedCells / denom;
        out.coverage.treeCellPct = 100.0f * (float)out.coverage.cellsWithTrees / denom;
        out.coverage.vegetationCellPct = 100.0f * (float)out.coverage.cellsWithVegetation / denom;
        out.coverage.rockCellPct = 100.0f * (float)out.coverage.cellsWithRocks / denom;
        double tSum=0,vSum=0,rSum=0; for(int i=0;i<out.coverage.totalCells;++i){ tSum+=treesPer[i]; vSum+=vegPer[i]; rSum+=rocksPer[i]; }
        out.coverage.treeDensityPerCellAvg = (float)(tSum / denom);
        out.coverage.vegetationDensityPerCellAvg = (float)(vSum / denom);
        out.coverage.rockDensityPerCellAvg = (float)(rSum / denom);
        std::vector<uint8_t> vis((size_t)out.coverage.totalCells, 0);
        int best = 0;
        for (int z=0; z<cellsZ; ++z) for (int x=0; x<cellsX; ++x) {
            int idx = z*cellsX+x; if (occ[(size_t)idx] || vis[(size_t)idx]) continue;
            int sz=0; std::vector<int> stack; stack.push_back(idx); vis[(size_t)idx]=1;
            while(!stack.empty()){ int cur=stack.back(); stack.pop_back(); sz++; int ccx=cur%cellsX, ccz=cur/cellsX;
                const int ddx[4]={1,-1,0,0}; const int ddz[4]={0,0,1,-1};
                for(int k=0;k<4;k++){ int nx=ccx+ddx[k], nz=ccz+ddz[k]; if(nx<0||nz<0||nx>=cellsX||nz>=cellsZ) continue; int ni=nz*cellsX+nx; if(vis[(size_t)ni]||occ[(size_t)ni]) continue; vis[(size_t)ni]=1; stack.push_back(ni);} }
            if (sz > best) best = sz;
        }
        out.coverage.largestEmptyRegionCells = best;
        {
            int bestArea=0,bx0=0,bz0=0,bx1=-1,bz1=-1;
            std::vector<int> height((size_t)cellsX,0);
            for (int z=0; z<cellsZ; ++z) {
                for (int x=0; x<cellsX; ++x) height[(size_t)x] = occ[(size_t)(z*cellsX+x)] ? 0 : (height[(size_t)x]+1);
                std::vector<int> stack2; int i=0;
                while (i <= cellsX) {
                    int curH = (i==cellsX)?0:height[(size_t)i];
                    if (stack2.empty() || curH >= height[(size_t)stack2.back()]) { stack2.push_back(i++); }
                    else { int top=stack2.back(); stack2.pop_back(); int width = stack2.empty()?i:(i-stack2.back()-1); int area = height[(size_t)top]*width; if (area>bestArea){ bestArea=area; int right=i-1; int left=right-width+1; int bottom=z; int topRow=z-height[(size_t)top]+1; bx0=left; bz0=topRow; bx1=right; bz1=bottom; } }
                }
            }
            char buf[128]; std::snprintf(buf,sizeof(buf),"%dx%d cells (%d..%d,%d..%d) area=%d", (bx1>=bx0?bx1-bx0+1:0),(bz1>=bz0?bz1-bz0+1:0),bx0,bx1,bz0,bz1,bestArea);
            out.coverage.largestEmptyRect = buf;
        }

        out.totalObjects = static_cast<uint32_t>(out.objects.size());
        {
            char cov[512];
            std::snprintf(cov, sizeof(cov),
                "Coverage(grid %dx%d @%.0fm): occupied %d/%d (%.1f%%), trees %d/%d (%.1f%%) avg %.2f/cell, veg %d/%d (%.1f%%) avg %.2f/cell, rocks+logs %d/%d (%.1f%%) avg %.2f/cell, largestEmptyRegion=%d cells, largestEmptyRect=%s.",
                out.coverage.gridCellsX, out.coverage.gridCellsZ, out.coverage.cellSizeM,
                out.coverage.occupiedCells, out.coverage.totalCells, out.coverage.occupiedCellPct,
                out.coverage.cellsWithTrees, out.coverage.totalCells, out.coverage.treeCellPct, out.coverage.treeDensityPerCellAvg,
                out.coverage.cellsWithVegetation, out.coverage.totalCells, out.coverage.vegetationCellPct, out.coverage.vegetationDensityPerCellAvg,
                out.coverage.cellsWithRocks, out.coverage.totalCells, out.coverage.rockCellPct, out.coverage.rockDensityPerCellAvg,
                out.coverage.largestEmptyRegionCells, out.coverage.largestEmptyRect.c_str());
            out.coverage.summary = cov;
        }
        out.summary = std::string("Persistent 2048m dense full-landmass forest (real imported 3D assets): ") +
            "spatial jittered-grid distribution across all cells (oaks+pines mixed, bushes/ferns/grass undergrowth, rocks/stones/boulders/logs). " +
            "Deterministic seeded placement, min-distance spacing, explicit natural clearings, bounds-clamped; terrain slope/height grounding applied by F4 build pass. " +
            out.coverage.summary;
        return out;
    }

    inline StressSceneBuildResult BuildStressScene(const StressManifest& manifest, const StressSceneConfig& cfg)
    {
        StressSceneBuildResult out;
        const int N = (std::max)(1, cfg.count);
        const uint32_t seed = (uint32_t)cfg.seed;
        const char sc = (char)std::toupper((unsigned char)cfg.scene);

        auto grid = [&](const char* label, int count, float spacing, float ox, float oy, float oz, uint32_t s, float smin, float smax, bool proxy, bool cast) {
            AddStressGrid(manifest, out, label, count, spacing, ox, oy, oz, s, smin, smax, cfg.useProxy || proxy, cast, cfg.optimizeFoliageAlphaToMask);
        };
        auto scatter = [&](const char* label, int count, float radius, float ox, float oy, float oz, uint32_t s, float smin, float smax, bool proxy, bool cast) {
            AddStressScatter(manifest, out, label, count, radius, ox, oy, oz, s, smin, smax, cfg.useProxy || proxy, cast, cfg.optimizeFoliageAlphaToMask);
        };

        switch (sc)
        {
        case 'A':
            grid("german_oak", (std::min)(N, 5), 10.0f, 0, 0, 0, seed, 0.9f, 1.1f, cfg.useProxy, true);
            grid("forest_tree", (std::min)(N, 5), 10.0f, 60, 0, 0, seed + 1, 0.9f, 1.1f, cfg.useProxy, true);
            grid("pine_tree_a_bark", (std::min)(N, 5), 10.0f, 120, 0, 0, seed + 2, 0.9f, 1.1f, cfg.useProxy, true);
            grid("pine_tree_a_needles", (std::min)(N, 5), 10.0f, 120, 0, 0, seed + 2, 0.9f, 1.1f, cfg.useProxy, true);
            out.summary = "Scene A: hero trees (few, full detail)";
            break;
        case 'B':
            grid("forest_tree", N, 12.0f, 0, 0, 0, seed, 0.85f, 1.25f, cfg.useProxy, true);
            grid("german_oak", (std::max)(1, N / 4), 18.0f, 6, 0, 6, seed + 7, 0.85f, 1.15f, cfg.useProxy, true);
            grid("pine_tree_a_bark", (std::max)(1, N / 5), 20.0f, 10, 0, 2, seed + 9, 0.9f, 1.2f, cfg.useProxy, true);
            grid("pine_tree_a_needles", (std::max)(1, N / 5), 20.0f, 10, 0, 2, seed + 9, 0.9f, 1.2f, cfg.useProxy, true);
            out.summary = "Scene B: forest grid (" + std::to_string(N) + " trees primary)";
            break;
        case 'C':
            scatter("grass_clump_high", N, (std::max)(30.0f, std::sqrt((float)N) * 1.5f), 0, 0, 0, seed, 0.7f, 1.3f, cfg.useProxy, false);
            scatter("grass_clump_realistic", (std::max)(1, N / 2), (std::max)(30.0f, std::sqrt((float)N) * 1.5f), 0, 0, 0, seed + 3, 0.8f, 1.4f, cfg.useProxy, false);
            out.summary = "Scene C: grass field (" + std::to_string(N) + " clumps primary)";
            break;
        case 'D':
            scatter("bush_rose", (std::max)(1, N / 2), (std::max)(25.0f, std::sqrt((float)N) * 2.0f), 0, 0, 0, seed, 0.8f, 1.2f, cfg.useProxy, true);
            scatter("bush_wild_red_bark", (std::max)(1, N / 2), (std::max)(25.0f, std::sqrt((float)N) * 2.0f), 30, 0, 0, seed + 5, 0.9f, 1.3f, cfg.useProxy, true);
            scatter("bush_wild_red_leaves", (std::max)(1, N / 2), (std::max)(25.0f, std::sqrt((float)N) * 2.0f), 30, 0, 0, seed + 5, 0.9f, 1.3f, cfg.useProxy, true);
            out.summary = "Scene D: bushes (" + std::to_string(N) + " primary)";
            break;
        case 'E':
            scatter("rock_mossy_boulder", (std::max)(1, N / 3), (std::max)(25.0f, std::sqrt((float)N) * 2.2f), 0, 0, 0, seed, 0.6f, 1.4f, cfg.useProxy, true);
            scatter("rock_boulder", (std::max)(1, N / 3), (std::max)(25.0f, std::sqrt((float)N) * 2.2f), 40, 0, 0, seed + 1, 0.6f, 1.5f, cfg.useProxy, true);
            scatter("rock_forest_stone", (std::max)(1, N / 3), (std::max)(25.0f, std::sqrt((float)N) * 2.2f), 20, 0, 40, seed + 2, 0.7f, 1.6f, cfg.useProxy, true);
            out.summary = "Scene E: rocks (" + std::to_string(N) + " primary)";
            break;
        case 'F':
            grid("forest_tree", (std::max)(10, N / 2), 14.0f, 0, 0, 0, seed, 0.85f, 1.25f, cfg.useProxy, true);
            grid("german_oak", (std::max)(5, N / 4), 20.0f, 5, 0, 7, seed + 2, 0.85f, 1.15f, cfg.useProxy, true);
            scatter("grass_clump_high", (std::max)(50, N * 2), (std::max)(60.0f, std::sqrt((float)N) * 4.0f), 40, 0, 40, seed + 10, 0.7f, 1.3f, true, false);
            scatter("bush_rose", (std::max)(10, N / 3), 60.0f, 40, 0, 40, seed + 20, 0.8f, 1.2f, true, true);
            scatter("rock_mossy_boulder", (std::max)(10, N / 4), 70.0f, 40, 0, 40, seed + 30, 0.5f, 1.3f, true, true);
            scatter("fallen_log", (std::max)(5, N / 10), 70.0f, 40, 0, 40, seed + 40, 0.8f, 1.4f, cfg.useProxy, true);
            scatter("fern_tall", (std::max)(20, N / 2), 65.0f, 40, 0, 40, seed + 50, 0.8f, 1.4f, cfg.useProxy, false);
            out.summary = "Scene F: mixed forest";
            break;
        case 'G':
            scatter("grass_clump_high", (std::max)(100, N * 5), (std::max)(50.0f, std::sqrt((float)N) * 3.0f), 0, 0, 0, seed, 0.7f, 1.3f, cfg.useProxy, false);
            scatter("fern_tall", (std::max)(50, N * 2), (std::max)(45.0f, std::sqrt((float)N) * 2.5f), 0, 0, 0, seed + 1, 0.8f, 1.5f, cfg.useProxy, false);
            scatter("bush_rose", (std::max)(30, N), (std::max)(45.0f, std::sqrt((float)N) * 2.5f), 0, 0, 0, seed + 2, 0.8f, 1.2f, cfg.useProxy, true);
            scatter("bush_wild_red_leaves", (std::max)(30, N), (std::max)(45.0f, std::sqrt((float)N) * 2.5f), 0, 0, 0, seed + 3, 0.9f, 1.3f, cfg.useProxy, true);
            out.summary = "Scene G: dense foliage (alpha/overdraw stress)";
            break;
        case 'H':
            scatter("rock_mossy_boulder", (std::max)(20, N), (std::max)(40.0f, std::sqrt((float)N) * 2.0f), 0, 0, 0, seed, 0.5f, 1.6f, cfg.useProxy, true);
            scatter("rock_boulder", (std::max)(20, N), (std::max)(40.0f, std::sqrt((float)N) * 2.0f), 10, 0, 10, seed + 1, 0.5f, 1.6f, cfg.useProxy, true);
            scatter("rock_forest_stone", (std::max)(20, N), (std::max)(40.0f, std::sqrt((float)N) * 2.0f), -10, 0, 10, seed + 2, 0.6f, 1.8f, cfg.useProxy, true);
            out.summary = "Scene H: rock field (high-poly geometry stress)";
            break;
        case 'I':
            grid("forest_tree", (std::max)(10, N / 3), 15.0f, 0, 0, 0, seed, 0.85f, 1.25f, cfg.useProxy, true);
            grid("german_oak", (std::max)(5, N / 5), 22.0f, 8, 0, 8, seed + 1, 0.85f, 1.15f, cfg.useProxy, true);
            grid("pine_tree_a_bark", (std::max)(5, N / 6), 24.0f, -10, 0, 5, seed + 2, 0.9f, 1.2f, cfg.useProxy, true);
            grid("pine_tree_a_needles", (std::max)(5, N / 6), 24.0f, -10, 0, 5, seed + 2, 0.9f, 1.2f, cfg.useProxy, true);
            scatter("grass_clump_high", (std::max)(50, N * 2), 90.0f, 40, 0, 40, seed + 10, 0.7f, 1.3f, true, false);
            scatter("grass_clump_realistic", (std::max)(20, N), 90.0f, 40, 0, 40, seed + 11, 0.8f, 1.4f, true, false);
            scatter("bush_rose", (std::max)(10, N / 2), 80.0f, 40, 0, 40, seed + 20, 0.8f, 1.2f, cfg.useProxy, true);
            scatter("bush_wild_red_bark", (std::max)(10, N / 3), 80.0f, 60, 0, 20, seed + 21, 0.9f, 1.3f, cfg.useProxy, true);
            scatter("bush_wild_red_leaves", (std::max)(10, N / 3), 80.0f, 60, 0, 20, seed + 21, 0.9f, 1.3f, cfg.useProxy, true);
            scatter("rock_mossy_boulder", (std::max)(10, N / 3), 90.0f, 30, 0, 60, seed + 30, 0.5f, 1.3f, cfg.useProxy, true);
            scatter("rock_boulder", (std::max)(10, N / 3), 90.0f, 70, 0, 60, seed + 31, 0.5f, 1.4f, cfg.useProxy, true);
            scatter("rock_forest_stone", (std::max)(10, N / 3), 90.0f, 50, 0, 80, seed + 32, 0.7f, 1.6f, cfg.useProxy, true);
            scatter("fallen_log", (std::max)(5, N / 5), 90.0f, 50, 0, 50, seed + 40, 0.8f, 1.4f, cfg.useProxy, true);
            scatter("fern_tall", (std::max)(20, N), 90.0f, 45, 0, 45, seed + 41, 0.8f, 1.5f, cfg.useProxy, false);
            out.summary = "Scene I: full composition (all categories)";
            break;
        case 'J':
        default:
            grid("forest_tree", (std::max)(20, N), 12.0f, 0, 0, 0, seed, 0.85f, 1.25f, cfg.useProxy, true);
            grid("german_oak", (std::max)(10, N / 2), 18.0f, 6, 0, 6, seed + 1, 0.85f, 1.15f, cfg.useProxy, true);
            grid("pine_tree_a_bark", (std::max)(10, N / 2), 20.0f, -6, 0, 10, seed + 2, 0.9f, 1.2f, cfg.useProxy, true);
            grid("pine_tree_a_needles", (std::max)(10, N / 2), 20.0f, -6, 0, 10, seed + 2, 0.9f, 1.2f, cfg.useProxy, true);
            scatter("grass_clump_high", (std::max)(200, N * 5), 120.0f, 60, 0, 60, seed + 10, 0.7f, 1.3f, true, false);
            scatter("grass_clump_realistic", (std::max)(100, N * 2), 120.0f, 60, 0, 60, seed + 11, 0.8f, 1.4f, true, false);
            scatter("bush_rose", (std::max)(30, N), 100.0f, 60, 0, 60, seed + 20, 0.8f, 1.2f, true, true);
            scatter("bush_wild_red_bark", (std::max)(30, N), 100.0f, 80, 0, 30, seed + 21, 0.9f, 1.3f, cfg.useProxy, true);
            scatter("bush_wild_red_leaves", (std::max)(30, N), 100.0f, 80, 0, 30, seed + 21, 0.9f, 1.3f, cfg.useProxy, true);
            scatter("rock_mossy_boulder", (std::max)(30, N), 120.0f, 40, 0, 80, seed + 30, 0.5f, 1.4f, cfg.useProxy, true);
            scatter("rock_boulder", (std::max)(30, N), 120.0f, 90, 0, 90, seed + 31, 0.5f, 1.4f, cfg.useProxy, true);
            scatter("rock_forest_stone", (std::max)(30, N), 120.0f, 70, 0, 110, seed + 32, 0.7f, 1.7f, cfg.useProxy, true);
            scatter("fallen_log", (std::max)(10, N / 2), 120.0f, 60, 0, 60, seed + 40, 0.8f, 1.5f, cfg.useProxy, true);
            scatter("fern_tall", (std::max)(60, N * 2), 120.0f, 60, 0, 60, seed + 41, 0.8f, 1.6f, cfg.useProxy, false);
            out.summary = "Scene J: stress max (mixed heavy)";
            break;
        }
        return out;
    }

    inline std::string StressSceneDefaultManifestPath()
    {
        return "Assets/StressTest/Manifests/stress_runtime_manifest_v2.json";
    }
}





