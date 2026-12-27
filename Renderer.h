// ============================================================================
//  OblivionRenderer.h - Direct3D 11 renderer for the OBLIVION editor viewport
//
//  The renderer draws into its own texture (typeless RGBA8 + D32 depth); the editor shows
//  that texture with ImGui::Image.  Header-only: include it once, from main.cpp.
//
//  Two modes:
//   * SCENE mode  (default - a new project): sky, editor grid floor and the scene objects
//                 (e.g. the Cube), lit by the Directional Light, seen from a camera.
//   * WORLD mode  (open-world demo, F4):  heightmap terrain + instanced trees and rocks with
//                 frustum culling, 64 m cell partitioning and distance based LOD
//                 (see OblivionWorld.h).  This is stage 1-8 of the architecture roadmap.
//
//  Conventions: left-handed, reverse-Z (depth 1 = near, 0 = far, cleared to 0, GREATER_EQUAL),
//  linear lighting, sRGB render-target view, row-major matrices (see OblivionMath.h).
//
//  Milestone 2: GPU-driven culling with compute shaders and indirect drawing.
// ============================================================================
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <future>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <type_traits>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>

#include "OblivionMath.h"
#include "OblivionWorld.h"
#include "OblivionTexture.h"
#include "OblivionMeshProcessing.h"
#include "OblivionCLODHierarchyBuilder.h"
#include "OblivionHLOD.h"
#include "OblivionObjImporter.h"

#pragma comment(lib, "d3dcompiler.lib")
namespace ob
{
    using Microsoft::WRL::ComPtr;
    static constexpr uint64_t kGpuInstanceSourceBufferBudgetBytes = 64ull * 1024ull * 1024ull;

    struct RenderStats
    {
        int      cellsTotal = 0, cellsVisible = 0, drawCalls = 0;
        uint32_t terrainChunksDrawn = 0;
        uint64_t instances = 0, triangles = 0;
        bool     worldMode = false;
        int      culledInstances = 0;

        // GPU-driven culling stats
        uint32_t gpuCulledInstances = 0;
        uint32_t gpuCandidateInstances = 0;
        uint32_t visibleInstances = 0;
        uint64_t gpuResidentInstances = 0;
        std::array<uint64_t, 2> gpuResidentInstancesBySpecies = {};
        uint64_t gpuResidencyRebuilds = 0;
        uint64_t gpuInstanceSourceUploads = 0;
        uint64_t gpuInstanceSourceUploadBytes = 0;
        uint64_t gpuInstanceSourceUploadBytesThisFrame = 0;
        std::array<uint64_t, 2> gpuInstanceSourceUploadBytesBySpeciesThisFrame = {};
        uint64_t gpuInstanceSourceBudgetBytes = kGpuInstanceSourceBufferBudgetBytes;
        uint64_t gpuInstanceSourceBufferBytes = 0;
        uint64_t cpuWorldResidentBytes = 0;
        uint64_t cpuWorldResidentBudgetBytes = 64ull * 1024ull * 1024ull;
        uint64_t worldBackingStoreBytes = 0;
        uint64_t worldCpuResidentBytes = 0;
        uint64_t worldCpuResidentBudgetBytes = 0;
        uint64_t worldCpuBackingStoreBytes = 0;
        uint64_t worldGpuResidentBytes = 0;
        uint64_t worldGpuResidentBudgetBytes = 0;
        uint64_t heightFieldCpuResidentBytes = 0;
        uint64_t heightFieldBackingStoreBytes = 0;
        uint32_t pendingHeightTileLoads = 0;
        uint32_t residentHeightGpuTiles = 0;
        uint64_t heightGpuTileUploads = 0;
        uint64_t heightGpuTileUploadBytes = 0;
        uint64_t heightGpuTileEvictions = 0;
        uint64_t heightGpuMemoryBytes = 0;
        uint64_t heightGpuMemoryBudgetBytes = 0;
        uint64_t terrainChunkGpuBufferBytes = 0;
        uint32_t requestedVisibleHeightTiles = 0;
        uint32_t residentVisibleHeightTiles = 0;
        uint64_t worldCellLoads = 0;
        uint64_t worldCellEvictions = 0;
        uint32_t residentWorldCells = 0;
        uint32_t pendingWorldCellLoads = 0;
        uint64_t sceneMetadataBackingBytes = 0;
        uint64_t sceneMetadataResidentBytes = 0;
        uint64_t sceneMetadataCacheBudgetBytes = 0;
        uint64_t sceneMetadataLoads = 0;
        uint64_t sceneMetadataEvictions = 0;
        uint32_t residentSceneMetadataCells = 0;
        uint32_t pendingSceneMetadataCells = 0;
        uint32_t drawCallsIndirect = 0;
        uint32_t gpuStatsAgeFrames = 0;
        // Delayed, nonblocking GPU timestamp for the renderer's viewport passes.
        float    gpuRenderTimeMs = 0.0f;
        float    gpuShadowTimeMs = 0.0f;
        float    gpuSceneTimeMs = 0.0f;
        float    gpuTerrainTimeMs = 0.0f; // terrain draw window inside the scene pass
        float    gpuPostTimeMs = 0.0f;
        uint32_t gpuTimingAgeFrames = 0;
        bool     gpuTimingAvailable = false;
        // Estimated resident texture-cache size, including mip chains.
        int      textureCount = 0;
        int      residentTextureCount = 0;
        uint64_t textureMemoryBytes = 0;
        uint64_t textureMemoryBudgetBytes = 0;
        uint64_t texturePeakMemoryBytes = 0;
        uint64_t renderTargetMemoryBytes = 0;
        uint64_t gpuCullingBufferBytes = 0;
        int      pendingTextureLoads = 0;
        uint64_t totalTextureLoads = 0;
        // Texture/PBR streaming + material stats (per frame / totals as noted).
        uint64_t textureBytesUploadedThisFrame = 0;
        uint64_t textureBytesUploadedTotal = 0;
        uint32_t textureEvictionsThisFrame = 0;
        uint64_t textureEvictionsTotal = 0;
        uint32_t materialsResident = 0;
        uint32_t materialTableCount = 0;
        uint32_t pbrMaterialsActive = 0;
        uint32_t texturesRequestedThisFrame = 0;
        uint32_t texturesDecodedThisFrame = 0;
        uint32_t texturesUploadedThisFrame = 0;
        uint32_t missingMaterialTextures = 0;
        uint32_t fallbackMaterialBindings = 0;
        // Draw-paths rendered without 4K/PBR material-texture residency (world instancing vertex-color, HLOD proxy vertex-color, terrain procedural fallback when no textures bound).
        uint32_t unsupportedPbrTexturePathDraws = 0;
        // Texture streaming / budgets (runtime-configured; defaults set by Renderer).
        uint64_t texturePendingUploadBytes = 0;
        uint64_t textureDecodedCpuBytes = 0;
        uint64_t textureUploadBudgetBytesPerFrame = 0;
        uint64_t textureMaxTextureBytes = 0;
        uint32_t textureUploadsSkippedByBudget = 0;
        uint32_t textureLoadsSkippedBySizeLimit = 0;
        uint32_t textureStreamingDisabled = 0;
        // Progressive mip / 4K residency diagnostics (actual tracked values).
        uint32_t textureResidentMipUpgradesThisFrame = 0;
        uint64_t textureResidentMipUpgradesTotal = 0;
        uint32_t textureResidentMipDowngradesThisFrame = 0;
        uint64_t textureResidentMipDowngradesTotal = 0;
        uint32_t textureMipUpgradeRequestsThisFrame = 0;
        uint32_t textureMipUpgradeRequestsQueued = 0;
        uint32_t textureMipUpgradesDeferredBudget = 0;
        uint32_t textureMipUpgradesDeferredMemory = 0;
        uint32_t textureMipLoadsSkippedByDimension = 0;
        uint32_t texturesFullyResident = 0;
        uint32_t texturesPartiallyResident = 0;
        uint32_t texturesFallbackOnly = 0;
        uint32_t textureResident4KCount = 0;
        uint32_t textureResident2KCount = 0;
        uint32_t textureResident1KOrLessCount = 0;
        uint32_t fullTexture4KResidentCount = 0;
        uint32_t partialMipResidentCount = 0;
        uint32_t textureUpgradeQueueDepth = 0;
        uint64_t textureVisibleRequestedBytesThisFrame = 0;
        uint64_t textureVisibleResidentBytesThisFrame = 0;
        uint32_t textureVisibleTexturesThisFrame = 0;
        uint32_t textureUniqueMaterialsVisibleThisFrame = 0;
        uint32_t textureDecodeJobsQueued = 0;
        uint32_t textureDecodeJobsCompletedThisFrame = 0;
        uint32_t textureMaxCacheEntries = 0;
        uint32_t textureMaxDimension = 0;
        uint64_t textureDecodedCpuBudgetBytes = 0;
        uint64_t texturePendingUploadBudgetBytesConfig = 0;
        uint64_t texturePendingUploadBudgetBytesActual = 0;

        // CPU main-thread pass timings (milliseconds, per rendered frame).
        float    cpuFrameMs = 0.0f;
        float    cpuWorldMs = 0.0f;
        float    cpuTerrainMs = 0.0f;
        float    cpuVegetationMs = 0.0f;
        float    cpuShadowMs = 0.0f;
        float    cpuHeightStreamingMs = 0.0f;
        float    cpuResidencyMs = 0.0f;
        float    cpuSubmitMs = 0.0f;

        // CLOD / screen-space-error LOD selection (CPU-side, current frame).
        uint32_t clodObjectsConsidered = 0;
        uint32_t clodObjectsRendered = 0;
        uint32_t clodObjectsFallback = 0;      // source mesh fallback (no CLOD / invalid transform)
        uint32_t clodVisibleClusters = 0;
        uint32_t clodFrustumCulledClusters = 0;
        uint32_t clodVisitedNodes = 0;
        uint32_t clodRefinedNodes = 0;
        uint32_t clodTransitionNodes = 0;
        uint32_t clodInvalidSelections = 0;    // invalid metric/transform/hierarchy cases
        uint32_t clodSelectedLodLevels = 0;    // distinct LOD levels selected this frame (approx)
        float    clodSelectionCpuMs = 0.0f;
        float    clodMaxScreenSpaceError = 0.0f;
        uint64_t clodSelectionStateObjects = 0;
        uint64_t clodSelectionStateBytes = 0;
        // Proven cluster-render accounting (per frame unless noted).
        uint64_t clodRenderedTriangles = 0;    // triangles actually submitted through cluster draws
        uint64_t clodTrianglesAvoided = 0;     // source triangles avoided for objects rendered via CLOD
        uint32_t clodInstancedObjects = 0;     // objects drawn via instanced root/low-error cluster batches
        bool     clodEnabled = true;
        bool     clodInstancedRootEnabled = true;
        // Lifetime hierarchy/cache counters (never reset per frame).
        uint32_t clodSourceMeshes = 0;
        uint32_t clodHierarchiesFromCache = 0;
        uint32_t clodHierarchiesGenerated = 0;
        uint32_t clodHierarchiesInvalid = 0;

        // Shadow pass (per frame; every cascade measured independently).
        bool     shadowLodEnabled = true;
        uint32_t shadowCasters[3] = {};
        uint32_t shadowDraws[3] = {};
        uint32_t shadowBatches[3] = {}; // instanced caster batches submitted per cascade
        uint32_t shadowCulledFrustum[3] = {};
        uint32_t shadowCulledTiny[3] = {};
        uint64_t shadowTriangles[3] = {};
        uint32_t shadowLodRootDraws = 0; // casters submitted with hierarchy level geometry (non-source)
        float    gpuShadowCascadeMs[3] = {};

        // Imported-mesh instancing (scene/object path). Counts are per rendered frame.
        bool     importedInstancingEnabled = false;
        uint32_t importedInstancesSubmitted = 0;
        uint32_t importedInstancesVisible = 0;
        uint32_t importedInstancesRendered = 0;
        uint32_t importedInstancesFrustumCulled = 0;
        uint32_t importedInstancesDistanceCulled = 0;
        uint32_t importedBatches = 0;
        uint32_t importedInstancedDrawCalls = 0;
        uint32_t importedFallbackDrawCalls = 0;
        uint32_t importedFallbackObjects = 0;
        uint64_t importedRenderedTriangles = 0;
        uint64_t importedInstanceBufferBytes = 0;
        uint64_t importedInstanceBufferBudgetBytes = 0;
        uint64_t importedInstanceUploadBytesThisFrame = 0;
        uint64_t importedInstanceReallocations = 0;
        uint32_t importedCulledByCapacity = 0;
        float    importedBatchCpuMs = 0.0f;
        float    importedCullCpuMs = 0.0f;
        float    importedSubmitCpuMs = 0.0f;
        // Spatial-grid visibility prefilter (M02.W02): candidates surviving the
        // cell test this frame (conservative superset of frustum-visible; the
        // per-object tests still decide). Zeroes when the grid is off/fallback.
        uint32_t sceneGridCandidates = 0;
        uint32_t sceneGridCellsTotal = 0;
        uint32_t sceneGridCellsVisible = 0;
        uint32_t sceneGridRebuilds = 0; // cumulative grid (re)builds since Init
        uint32_t sceneGridOverflow = 0; // objects on the always-test overflow list
        uint32_t sceneGridEntries = 0;  // total cell entries (incl. cross-cell duplicates)
        uint32_t sceneGridOvNoMesh = 0; // overflow reasons at last build (diagnostics)
        uint32_t sceneGridOvNoBounds = 0;
        uint32_t sceneGridOvSpan = 0;
        uint32_t sceneGridOvBadAabb = 0;
        uint32_t sceneGridShadowCandidates[3] = {}; // per-cascade grid candidates (shadow reuse)
        uint32_t rebaseCacheHits = 0;     // cumulative (editor rebasing cache reuse)
        uint32_t rebaseCacheRebuilds = 0; // cumulative (editor rebasing cache rebuilds)
        uint32_t instanceBufferCacheHits = 0;       // cumulative (skipped per-batch uploads)
        uint64_t instanceBufferCacheSavedBytes = 0; // cumulative bytes not re-uploaded
        uint32_t gpuCullFrames = 0; // cumulative frames drawn via GPU culling (phase 3b)

        // World-cell HLOD (Stage 4). CPU-side proxy build is async; GPU uploads are
        // incremental/budgeted. Missing/invalid proxies fall back to existing paths.
        bool     hlodEnabled = false;
        uint32_t hlodVisibleCandidates = 0;
        uint32_t hlodRequests = 0;
        uint32_t hlodPendingBuilds = 0;
        uint32_t hlodReadyProxies = 0;
        uint32_t hlodBuildFailures = 0;
        uint32_t hlodRenderedCells = 0;
        uint32_t hlodRenderedBatches = 0;
        uint32_t hlodRenderedDrawCalls = 0;
        uint64_t hlodRenderedTriangles = 0;
        uint32_t hlodFallbackMissing = 0;      // candidate had no ready proxy yet
        uint32_t hlodFallbackNotReady = 0;     // metadata/source not ready for safe proxy
        uint32_t hlodCoverageRejected = 0;     // proxy would not safely cover source
        uint32_t hlodEmptyCells = 0;
        uint64_t hlodCpuCacheBytes = 0;
        uint64_t hlodCpuCacheBudgetBytes = 0;
        uint64_t hlodCpuCacheEvictions = 0;
        uint64_t hlodCpuCacheBuilds = 0;
        uint64_t hlodGpuBytes = 0;
        uint64_t hlodGpuBudgetBytes = 0;
        uint64_t hlodGpuEvictions = 0;
        uint32_t hlodGpuResident = 0;
        float    hlodSelectCpuMs = 0.0f;
        float    hlodUploadCpuMs = 0.0f;
        uint64_t hlodUploadBytesThisFrame = 0;
        uint64_t hlodUploadBytesTotal = 0;
    };

    struct SceneLight
    {
        Vec3  dirToSun = Normalize(Vec3(0.32f, 0.77f, -0.56f));   // unit vector pointing TOWARDS the sun
        Vec3  color = Vec3(1.0f, 0.96f, 0.88f);
        float intensity = 1.0f;
    };

    enum PrimitiveKind : int
    {
        PRIM_CUBE = 0,
        PRIM_SPHERE = 1,
        PRIM_PLANE = 2,
        PRIM_CAPSULE = 3,
        PRIM_CYLINDER = 4,
        PRIM_COUNT = 5
    };

    struct SceneObject
    {
        Mat4 world = Identity();
        // Optional exact absolute translation for scenes that exceed float
        // world-coordinate precision. When set, this position replaces the
        // translation stored in world; rotation and scale still come from it.
        WorldPosition worldPosition;
        bool hasWorldPosition = false;
        Vec3 color = Vec3(1.0f, 1.0f, 1.0f);
        int  meshIndex = PRIM_CUBE;
        std::string meshAssetPath; // Empty means use the built-in primitive in meshIndex.
        int  matId = 0;          // material record id (0 = default/fallback)
        bool cast = true;        // casts a real-time shadow
        bool recv = true;        // receives real-time shadows
        float opacity = 1.0f;    // alpha blended when below 1
        float alphaCutoff = 0.0f; // >0 enables alpha-test discard in PSMesh
    };

    // GPU instance data for culling (matches Instance struct but GPU-friendly layout)
    struct GpuInstance
    {
        float px, py, pz, scale;
        float yaw;
        uint32_t tint;
        float pad0, pad1;
    };
    static_assert(sizeof(GpuInstance) == 32, "GpuInstance must be 32 bytes");

    // Draw args for indirect drawing
    struct DrawArgs
    {
        UINT IndexCountPerInstance;
        UINT StartIndexLocation;
        UINT BaseVertexLocation;
        UINT StartInstanceLocation;
    };

    // Indirect draw buffer for GPU-driven rendering
    struct IndirectDrawArgs
    {
        UINT indexCount;
        UINT instanceCount;
        UINT startIndex;
        UINT baseVertex;
        UINT startInstance;
    };

    // Culling output structure (matches GPU culling results)
    struct CullOutput
    {
        UINT visible;
        UINT pad[3];
    };
    static_assert(sizeof(CullOutput) == 16, "CullOutput must be 16 bytes");

    // Indirect draw args for GPU-driven rendering
    struct DrawArgsIndirect
    {
        UINT IndexCountPerInstance;
        UINT InstanceCount;
        UINT StartIndexLocation;
        UINT BaseVertexLocation;
        UINT StartInstanceLocation;
    };
    static_assert(sizeof(DrawArgsIndirect) == 20, "DrawArgsIndirect must be 20 bytes for DrawIndexedInstancedIndirect");
    // Offset verification: matches HLSL DrawArgsIndirect layout
    static_assert(offsetof(DrawArgsIndirect, IndexCountPerInstance) == 0, "IndexCountPerInstance offset mismatch");
    static_assert(offsetof(DrawArgsIndirect, InstanceCount) == 4, "InstanceCount offset mismatch");
    static_assert(offsetof(DrawArgsIndirect, StartIndexLocation) == 8, "StartIndexLocation offset mismatch");
    static_assert(offsetof(DrawArgsIndirect, BaseVertexLocation) == 12, "BaseVertexLocation offset mismatch");
    static_assert(offsetof(DrawArgsIndirect, StartInstanceLocation) == 16, "StartInstanceLocation offset mismatch");

    // Instance data for GPU culling - must match HLSL InstanceGPU layout exactly
    struct InstanceGPU
    {
        float px, py, pz, scale, yaw;  // 5 floats = 20 bytes
        uint32_t tint;                   // 4 bytes
        float pad0, pad1;                // pad0 is the scaled species-mesh bound radius
    };
    static_assert(sizeof(InstanceGPU) == 32, "InstanceGPU must be 32 bytes");
    // Offset verification: InstanceGPU memory layout must match CPU Instance exactly
    static_assert(offsetof(InstanceGPU, px)  == 0,  "InstanceGPU.px offset mismatch");
    static_assert(offsetof(InstanceGPU, py)  == 4,  "InstanceGPU.py offset mismatch");
    static_assert(offsetof(InstanceGPU, pz)  == 8,  "InstanceGPU.pz offset mismatch");
    static_assert(offsetof(InstanceGPU, scale) == 12, "InstanceGPU.scale offset mismatch");
    static_assert(offsetof(InstanceGPU, yaw)  == 16, "InstanceGPU.yaw offset mismatch");
    static_assert(offsetof(InstanceGPU, tint)  == 20, "InstanceGPU.tint offset mismatch");
    static_assert(offsetof(InstanceGPU, pad0) == 24, "InstanceGPU.pad0 offset mismatch");
    static_assert(offsetof(InstanceGPU, pad1) == 28, "InstanceGPU.pad1 offset mismatch");

    struct TreeCullParamsCB
    {
        Vec4 frustumPlanes[6];
        Vec3 camPos;
        float maxDist;
        Vec3 pad;
        float lodMinDist;
        float lodMaxDist;
        float lodFadeWidth;
        UINT indexCount;
        UINT instanceCount;
        UINT outputCapacity;
        UINT sourceInstanceCount;
        UINT useCandidateIndices;
        UINT lodIndex;
    };
    static_assert(sizeof(TreeCullParamsCB) == 160, "TreeCullParamsCB must match the HLSL cbuffer layout");

    // CullParams CB for CSInstanceCull/CSWriteDrawArgs (register b4)
    struct CullParamsCB
    {
        Vec4 frustumPlanes[6];  // 96
        Vec3 camPos;            // 12
        float maxInstanceDist;  // 4  = 112
        uint32_t instanceCount; // 4  = 116
        uint32_t outputCapacity;// 4  = 120
        float pad0;             // 4  = 124
        float padEnd;           // 4  = 128
    };
    static_assert(sizeof(CullParamsCB) == 128, "CullParamsCB must be 128 bytes");

    // Frustum planes for compute shader culling
    struct FrustumPlanes
    {
        Vec4 planes[6];  // x,y,z = normal, d = distance
    };

    // ----------------------------------------------------------------------------
    //  Shaders (compiled at run time with D3DCompile)
    // ----------------------------------------------------------------------------
    static const char* const kHlsl = R"HLSL(
cbuffer Frame : register(b0)
{
    row_major float4x4 gViewProj;
    float3 gCamPos;      float gTime;
    float3 gSunDir;      float gSunIntensity;
    float3 gSunColor;    float gFogDensity;
    float3 gSkyZenith;   float gHeightScale;
    float3 gSkyHorizon;  float gCellSize;
    float3 gGroundColor; float gSkirtDepth;
    int    gTexSize;     int gQuads;   int gChunksX; int gChunksY;
    float3 gCamRight;    float gTanHalfX;
    float3 gCamUp;       float gTanHalfY;
    float3 gCamFwd;      float gGridOriginZ;
    row_major float4x4 gShadowVP;
    float  gShadowTexel; float gShadowBias;
    float  gShadowSize;  float gShadowPad;
    int    gShadowsEnabled;
    int    gHeightOverviewSize;
    float  gGridPlaneY;
    float  gGridOriginX;
    float  gGridAxisX; float gGridAxisZ; float2 _pad4;
    // Atmospheric scattering parameters
    float3 gBetaRayleigh;  float gBetaRayleighScale;
    float3 gBetaMie;      float gMieG;  // Mie phase function g parameter
    float  gSunAngularRadius;
    float  gAtmosphereDensity;
    // Water parameters
    float  gWaterLevel;
    float  gWaveAmplitude;
    float  gWaveSpeed;
    float  gWaveFrequency;
    float3 gWaterColor;
    float  gWaterFresnelPower;
    float3 gSceneColor;  // Scene color for reflections
    float  gGradeSaturation; // display grade (1 neutral); packs after sceneColor @428
    float  gGradeContrast;   // display grade (1 neutral) @432
    float  gCloudAmount;     // procedural sky clouds 0..1 (0 = clear gradient) @436
    float  gCoarseDarken;    // 1 = dark-green tint for coarse foliage texels @440
    float  gCutoffScale;     // alpha cutoff multiplier (1 neutral, <1 denser leaves) @444
};

cbuffer ShadowCascades : register(b3)
{
    row_major float4x4 gShadowVPs[3];
    float4 gShadowTexels;
    float4 gShadowBiases;
    float4 gShadowCascadeDists;
    int gShadowCascadeActive;
    int3 _scPad;
};

cbuffer HeightTiles : register(b2)
{
    int4 gHeightTileCoords[8];
};

cbuffer Object : register(b1)
{
    row_major float4x4 gWorld;
    row_major float4x4 gNormalMat;
    float4 gObjColor;
    float u_hasTex;
    float u_recvShadow;
    float u_lodDither;
    float u_lodDitherMode; // 0=normal, 1=complement
    float u_alphaCutoff;
    float u_roughnessFactor;
    float u_metallicFactor;
    float u_aoStrength;
    float u_normalScale;
    float u_emissiveFactor;
    float u_materialFlags; // bit0 normal bit1 roughness bit2 metallic bit3 ao bit4 emissive bit5 opacity
    float u_padMat0;
};

Texture2D<float> gHeight : register(t0);
Texture2D<float4> gAlbedo : register(t1);
Texture2DArray<float> gShadowMap : register(t2);
Texture2D<float4> gPostSource : register(t3);
Texture2DArray<float> gHeightTiles : register(t4);
Texture2D<float4> gNormalMap : register(t5);
Texture2D<float4> gRoughnessMap : register(t6);
Texture2D<float4> gMetallicMap : register(t7);
Texture2D<float4> gAOMap : register(t8);
Texture2D<float4> gEmissiveMap : register(t9);
Texture2D<float4> gOpacityMap : register(t10);
Texture2D<float4> gWaterTexture : register(t11);
Texture2D<float4> gGroundAlbedo : register(t12);
Texture2D<float4> gGroundNormal : register(t13);
Texture2D<float4> gGroundRoughness : register(t14);
Texture2D<float4> gGroundAO : register(t15);
SamplerState gSam : register(s0);
SamplerState gShadowSampler : register(s1);

float3 ToLinear(float3 c) { return pow(max(c, float3(0.0, 0.0, 0.0)), float3(2.2, 2.2, 2.2)); }
float3 Tonemap(float3 c)  { return float3(1.0, 1.0, 1.0) - exp(-c * 1.1); }

static const float PI = 3.14159265359;

// The oak atlas stores four independently repeating PBR surfaces. Mesh UV.x
// carries the surface index in 1024-unit bands. Explicit gradients preserve
// mip selection across the periodic wrap.
struct MaterialUV { float2 uv; float2 dx; float2 dy; };
MaterialUV GetMaterialUV(float2 uv, uint flags)
{
    MaterialUV m;
    m.uv = uv; m.dx = ddx(uv); m.dy = ddy(uv);
    if ((flags & 64u) != 0)
    {
        int part = clamp((int)floor((uv.x + 512.0) / 1024.0), 0, 3);
        float2 local = float2(uv.x - part * 1024.0, uv.y);
        float2 tile = float2(part & 1, part >> 1);
        m.uv = (tile * 2048.0 + 8.0 + frac(local) * 2032.0) / 4096.0;
        m.dx *= 2032.0 / 4096.0;
        m.dy *= 2032.0 / 4096.0;
    }
    return m;
}

float3 PerturbNormalWS(float3 worldPos, float3 geomN, float2 uv, float3 normalSample, float normalScale)
{
    float3 N = normalize(geomN);
    float3 dpdx = ddx(worldPos);
    float3 dpdy = ddy(worldPos);
    float2 duvdx = ddx(uv);
    float2 duvdy = ddy(uv);
    // Solve for tangent/bitangent from screen-space derivatives.
    float det = duvdx.x * duvdy.y - duvdx.y * duvdy.x;
    if (abs(det) < 1e-10) return N;
    float handed = det < 0.0 ? -1.0 : 1.0;
    float3 T = (dpdx * duvdy.y - dpdy * duvdx.y) * handed;
    float3 Braw = (dpdy * duvdx.x - dpdx * duvdy.x) * handed;
    T -= N * dot(N, T);
    if (dot(T, T) < 1e-16) return N;
    T = normalize(T);
    float3 B = normalize(cross(N, T));
    B *= dot(B, Braw) < 0.0 ? -1.0 : 1.0;
    float3 nTS = normalSample * 2.0 - 1.0;
    // Normal-map convention: support common DirectX green-down by using sampled Y as-is in this basis.
    nTS.xy *= max(normalScale, 0.001);
    nTS = normalize(nTS);
    float3 mapped = normalize(T * nTS.x + B * nTS.y + N * saturate(nTS.z));
    if (!all(isfinite(mapped))) mapped = N;
    return mapped;
}

float DistributionGGX(float NdotH, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-5);
}
float GeometrySchlickGGX(float NdotX, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotX / max(NdotX * (1.0 - k) + k, 1e-5);
}
float GeometrySmith(float NdotV, float NdotL, float roughness)
{
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}
float3 FresnelSchlick(float cosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 LightingPBR(float3 albedo, float3 N, float3 V, float shadow,
                   float roughness, float metallic, float ao, float3 emissive)
{
    roughness = clamp(roughness, 0.04, 1.0);
    metallic = saturate(metallic);
    ao = saturate(ao);
    float3 L = normalize(gSunDir);
    float3 H = normalize(V + L);
    float NdotL = saturate(dot(N, L));
    float NdotV = saturate(dot(N, V));
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 F = FresnelSchlick(VdotH, F0);
    float D = DistributionGGX(NdotH, roughness);
    float G = GeometrySmith(NdotV, NdotL, roughness);
    float3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-5);

    float3 kS = F;
    float3 kD = (1.0 - kS) * (1.0 - metallic);
    float3 radiance = gSunColor * gSunIntensity;

    float hemi = N.y * 0.5 + 0.5;
    // Hemispherical diffuse and a low-cost sky reflection approximation.
    // Metallic surfaces receive their color through specular reflection.
    float3 ambientDiffuse = lerp(gGroundColor, gSkyZenith, hemi) * 1.6 *
        ao * albedo * (1.0 - metallic);
    float3 reflected = reflect(-V, N);
    float3 environment = lerp(gGroundColor, gSkyZenith, saturate(reflected.y * 0.5 + 0.5));
    float3 envF = F0 + (max(1.0 - roughness, F0) - F0) * pow(1.0 - NdotV, 5.0);
    float3 ambient = ambientDiffuse + environment * envF * (1.0 - 0.65 * roughness) * ao;

    float3 Lo = (kD * albedo / PI + specular) * radiance * NdotL * shadow;
    return ambient + Lo + emissive;
}

float3 Lighting(float3 albedo, float3 n, float shadow)
{
    float ndl  = saturate(dot(n, gSunDir));
    float hemi = n.y * 0.5 + 0.5;
    float3 amb = lerp(gGroundColor, gSkyZenith, hemi) * 0.9;
    // Energy-conserving: ambient term includes ao-scale, ground/sun balance
    return albedo * (amb + gSunColor * (gSunIntensity * ndl * shadow));
}

float SampleShadowCascade(float3 wpos, int cascadeIdx)
{
    float4 sp = mul(float4(wpos, 1.0), gShadowVPs[cascadeIdx]);
    if (sp.w <= 0.0) return 1.0;
    float3 ndc = sp.xyz / sp.w;
    float2 shadowUV = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (shadowUV.x < 0.0 || shadowUV.x > 1.0 ||
        shadowUV.y < 0.0 || shadowUV.y > 1.0 ||
        ndc.z < 0.0 || ndc.z > 1.0)
        return 1.0;

    float d = ndc.z;
    float texel = gShadowTexels[cascadeIdx];
    float bias = gShadowBiases[cascadeIdx];
    float pcfRadius = gShadowBiases[3]; // CB w slot: PCF tap radius in texels (1.0 = adjacent)
    float sum = 0.0;
    for (int x = -1; x <= 1; x++)
    {
        for (int y = -1; y <= 1; y++)
        {
            float s = gShadowMap.Sample(gShadowSampler, float3(shadowUV + float2(x, y) * texel * pcfRadius, (float)cascadeIdx)).r;
            sum += (s > d + bias) ? 0.0 : 1.0;
        }
    }
    return sum / 9.0;
}

float ShadowFactor(float3 wpos)
{
    if (gShadowsEnabled == 0) return 1.0;
    float d = length(wpos - gCamPos);
    if (d >= gShadowCascadeDists.z) return 1.0;
    int cascade = d > gShadowCascadeDists.y ? 2 : (d > gShadowCascadeDists.x ? 1 : 0);
    float edge = cascade == 0 ? gShadowCascadeDists.x :
                 (cascade == 1 ? gShadowCascadeDists.y : gShadowCascadeDists.z);
    float start = cascade == 0 ? edge * 0.90 :
                  (cascade == 1 ? lerp(gShadowCascadeDists.x, edge, 0.90) :
                                  lerp(gShadowCascadeDists.y, edge, 0.90));
    float shadow = SampleShadowCascade(wpos, cascade);
    if (d > start)
    {
        float next = cascade < 2 ? SampleShadowCascade(wpos, min(cascade + 1, 2)) : 1.0;
        shadow = lerp(shadow, next, smoothstep(start, edge, d));
    }
    return shadow;
}

float3 ApplyFog(float3 c, float3 wpos)
{
    float d = length(wpos - gCamPos);
    return lerp(c, gSkyHorizon, 1.0 - exp(-d * gFogDensity));
}

// ---------------------------------------------------------------- sky
struct SkyOut { float4 pos : SV_Position; float2 ndc : TEXCOORD0; };

SkyOut VSSky(uint id : SV_VertexID)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    SkyOut o;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.ndc = o.pos.xy;
    return o;
}

float SkyHash21(float2 p)
{
    p = frac(p * float2(234.34, 435.345));
    p += dot(p, p + 34.23);
    return frac(p.x * p.y);
}
float SkyValueNoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = SkyHash21(i), b = SkyHash21(i + float2(1.0, 0.0));
    float c = SkyHash21(i + float2(0.0, 1.0)), e = SkyHash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, e, f.x), f.y);
}
float4 PSSky(SkyOut i) : SV_Target
{
    float3 d = normalize(gCamFwd + gCamRight * (i.ndc.x * gTanHalfX) + gCamUp * (i.ndc.y * gTanHalfY));
    float3 sky = lerp(gSkyHorizon, gSkyZenith, saturate(pow(saturate(d.y), 0.45)));
    sky = lerp(sky, gGroundColor * 2.0 + gSkyHorizon * 0.3, saturate(-d.y * 6.0));
    float sd = saturate(dot(d, gSunDir));
    sky += gSunColor * (pow(sd, 400.0) * 8.0 + pow(sd, 12.0) * 0.15);
    // Procedural cumulus layer (gCloudAmount 0 = off): plane-projected FBM
    // drifting slowly with time; fades at the horizon to avoid a hard line.
    if (gCloudAmount > 0.001 && d.y > -0.02)
    {
        float2 cuv = d.xz / max(d.y + 0.08, 0.08) * 1.35 + float2(gTime * 0.006, gTime * 0.0015);
        float fbm = 0.0;
        float amp = 0.55;
        for (int o = 0; o < 4; ++o)
        {
            fbm += amp * SkyValueNoise(cuv);
            cuv = cuv * 2.13 + float2(17.3, 9.1);
            amp *= 0.5;
        }
        float coverage = smoothstep(0.40f, 0.82f, fbm / 1.05f);
        float fade = smoothstep(0.0, 0.14, d.y);
        float3 cloudCol = float3(0.98f, 0.96f, 0.92f) * (0.75 + 0.35 * saturate(dot(d, gSunDir)));
        sky = lerp(sky, cloudCol, coverage * fade * gCloudAmount * 0.9);
    }
    return float4(sky, 1.0);
}

// ---------------------------------------------------------------- far-tree billboard impostors
// Cylindrical (Y-axis) billboards for far oaks: 2 tris/tree sampled from a
// baked canopy sprite (atlas leaves), Chlorophyll-style far-field strategy.
// Instance payload reuses ImportedInstanceGPU: iParams = (cutoff, recv, heightM, widthM).
struct BillboardIn
{
    row_major float4x4 iWorld : IWORLD;
    float4 iColor : ICOLOR;
    float4 iParams : IPARAMS;
};
struct BillboardOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
    float3 wpos : TEXCOORD1;
    float4 col : TEXCOORD2;
};
BillboardOut VSBillboard(BillboardIn i, uint vid : SV_VertexID)
{
    float cx = (vid == 1 || vid == 3 || vid == 4) ? 1.0 : 0.0;
    float cy = (vid >= 2) ? 1.0 : 0.0;
    float3 toCam = gCamPos - i.iWorld[3].xyz;
    toCam.y = 0.0;
    float tl = length(toCam);
    toCam = (tl > 1.0e-4) ? toCam / tl : float3(0.0, 0.0, 1.0);
    float3 right = normalize(cross(float3(0.0, 1.0, 0.0), toCam));
    float3 center = i.iWorld[3].xyz;
    // Per-instance variation (hash of placement): mirror + size jitter breaks
    // sprite repetition across thousands of far trees.
    float hash01 = frac(sin(dot(center.xz, float2(12.9898, 78.233))) * 43758.5453);
    float widthJ = lerp(0.88, 1.12, hash01);
    float heightJ = lerp(0.92, 1.08, frac(hash01 * 7.31));
    float3 wpos = center + right * ((cx - 0.5) * i.iParams.w * widthJ) + float3(0.0, cy * i.iParams.z * heightJ, 0.0);
    BillboardOut o;
    o.pos = mul(float4(wpos, 1.0), gViewProj);
    o.uv = float2(hash01 > 0.5 ? 1.0 - cx : cx, 1.0 - cy);
    o.wpos = wpos;
    o.col = i.iColor;
    return o;
}
float4 PSBillboard(BillboardOut i) : SV_Target
{
    float4 alb = gAlbedo.Sample(gSam, i.uv);
    float cut = max(0.20 - 0.5 * fwidth(alb.a), 0.04);
    if (alb.a < cut) discard;
    float3 V = normalize(gCamPos - i.wpos);
    float3 N = float3(0.0, 1.0, 0.0);
    float sh = ShadowFactor(i.wpos);
    float3 lit = LightingPBR(alb.rgb * max(i.col.rgb, 0.0), N, V, sh, 0.95, 0.0, 1.0, float3(0.0, 0.0, 0.0));
    lit = ApplyFog(lit, i.wpos);
    return float4(lit, 1.0);
}

// ---------------------------------------------------------------- water surface (reflection/refraction with waves)
struct WaterOut { float4 pos : SV_Position; float3 wpos : TEXCOORD0; float2 uv : TEXCOORD1; };

WaterOut VSWater(uint id : SV_VertexID)
{
    static const float2 q[6] = { float2(-1.0, -1.0), float2(-1.0, 1.0), float2(1.0, 1.0),
                                 float2(-1.0, -1.0), float2(1.0, 1.0),  float2(1.0, -1.0) };
    // Create water plane covering the visible world bounds
    float2 xz = q[id] * 4000.0;
    // Add wave displacement based on time and frequency
    float wavePhase = gTime * gWaveSpeed + dot(xz, float2(gWaveFrequency, gWaveFrequency * 1.37));
    float waveDisp = sin(wavePhase) * gWaveAmplitude * 0.5 + sin(wavePhase * 2.3) * gWaveAmplitude * 0.3;
    float3 w = float3(xz.x, gWaterLevel + waveDisp, xz.y);
    WaterOut o;
    o.pos = mul(float4(w, 1.0), gViewProj);
    o.wpos = w;
    o.uv = xz * 0.001 + gTime * 0.02;
    return o;
}

float4 PSWater(WaterOut i) : SV_Target
{
    // Calculate view direction for reflection and Fresnel
    float3 V = normalize(gCamPos - i.wpos);

    // Fresnel reflection - water reflects more at shallow angles
    float fresnel = pow(saturate(1.0 - V.y), gWaterFresnelPower);
    fresnel = saturate(fresnel * 0.95 + 0.05); // Clamp between 5% and 100%

    // Simple water color with depth-based tint
    float3 waterCol = gWaterColor;

    // Screen-space reflection
    // Compute reflected view direction
    float3 R = reflect(-V, float3(0,1,0));

    // Convert water world position to screen space UVs
    float4 clipPos = mul(float4(i.wpos, 1.0), gViewProj);
    float2 screenUV = clipPos.xy / clipPos.w;
    float2 reflUV = float2(screenUV.x * 0.5 + 0.5, screenUV.y * -0.5 + 0.5);

    // Add wave displacement to reflection UV for animated ripples
    float wavePhase = gTime * gWaveSpeed * 0.5;
    float2 waveUV = float2(
        sin(wavePhase) * 0.01 + cos(wavePhase * 1.37) * 0.008,
        cos(wavePhase) * 0.01 + sin(wavePhase * 0.7) * 0.006
    );

    // Sample scene color for reflections (t3 = gPostSource)
    float3 sceneCol = waterCol * 0.2; // dark water base
    if (reflUV.x > 0.02 && reflUV.x < 0.98 && reflUV.y > 0.02 && reflUV.y < 0.98)
    {
        float3 reflected = gPostSource.Sample(gSam, reflUV + waveUV).rgb;
        // Apply fresnel blending
        sceneCol = reflected * 0.7 + waterCol * 0.3;
    }

    // Apply distance-based fog to water
    float dist = length(i.wpos - gCamPos);
    waterCol = lerp(waterCol, gSkyHorizon, saturate(dist * gFogDensity * 0.2));

    // Combine water color and reflection
    float3 finalColor = lerp(waterCol, sceneCol, fresnel * 0.6 + 0.2);

    // Add sun glint (specular highlight on water surface)
    float sunDot = saturate(dot(R, normalize(gSunDir)));
    float glint = pow(sunDot, 8.0);
    finalColor += gSunColor * glint * 0.4 * (1.0 - saturate(V.y));

    // Add wave highlight for foam effect
    float waveHighlight = pow(saturate(-V.y), 3.0) * 0.25;
    finalColor = lerp(finalColor, float3(0.95, 0.98, 1.0), waveHighlight);

    return float4(finalColor, 0.96);
}

// ---------------------------------------------------------------- editor grid floor
struct GridOut { float4 pos : SV_Position; float3 wpos : TEXCOORD0; };

GridOut VSGrid(uint id : SV_VertexID)
{
    static const float2 q[6] = { float2(-1.0, -1.0), float2(-1.0, 1.0), float2(1.0, 1.0),
                                 float2(-1.0, -1.0), float2(1.0, 1.0),  float2(1.0, -1.0) };
    float2 xz = float2(gGridOriginX, gGridOriginZ) + q[id] * 4000.0;
    float3 w = float3(xz.x, gGridPlaneY, xz.y);
    GridOut o;
    o.pos = mul(float4(w, 1.0), gViewProj);
    o.wpos = w;
    return o;
}

float4 PSGrid(GridOut i) : SV_Target
{
    float2 p  = i.wpos.xz;
    float2 fw = max(fwidth(p), float2(0.0001, 0.0001));
    float2 g1 = abs(frac(p + 0.5) - 0.5) / fw;
    float  l1 = 1.0 - saturate(min(g1.x, g1.y));
    float2 g10 = abs(frac(p * 0.1 + 0.5) - 0.5) / (fw * 0.1);
    float  l10 = 1.0 - saturate(min(g10.x, g10.y));
    float dist = length(i.wpos - gCamPos);
    float f1  = saturate(1.0 - dist / 80.0);
    float f10 = saturate(1.0 - dist / 900.0);
    float3 c = float3(0.18, 0.19, 0.21);
    c = lerp(c, float3(0.28, 0.29, 0.32), l1 * f1 * 0.9);
    c = lerp(c, float3(0.40, 0.42, 0.46), l10 * f10);
    float ax = 1.0 - saturate(abs(p.y - gGridAxisZ) / (fw.y * 1.5));
    float az = 1.0 - saturate(abs(p.x - gGridAxisX) / (fw.x * 1.5));
    c = lerp(c, float3(0.80, 0.20, 0.20), ax * f10);
    c = lerp(c, float3(0.20, 0.38, 0.85), az * f10);
    float sh = ShadowFactor(i.wpos);
    float3 lit = Lighting(ToLinear(c), float3(0.0, 1.0, 0.0), sh);
    lit = ApplyFog(lit, i.wpos);
    return float4(lit, 1.0);
}

// ---------------------------------------------------------------- meshes
struct MeshOut { float4 pos : SV_Position; float3 nrm : TEXCOORD0; float3 col : TEXCOORD1; float3 wpos : TEXCOORD2; float2 uv : TEXCOORD3; };

struct ObjIn { float3 pos : POSITION; float3 nrm : NORMAL; float3 col : COLOR; float2 uv : TEXCOORD0; };

MeshOut VSObject(ObjIn i)
{
    float4 w = mul(float4(i.pos, 1.0), gWorld);
    MeshOut o;
    o.pos  = mul(w, gViewProj);
    o.nrm  = mul(float4(i.nrm, 0.0), gNormalMat).xyz;
    o.col  = i.col * gObjColor.rgb;
    o.wpos = w.xyz;
    o.uv   = i.uv;
    return o;
}

struct ObjInstIn
{
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float3 col : COLOR;
    float2 uv  : TEXCOORD0;
    row_major float4x4 iWorld : IWORLD;
    row_major float4x4 iNormalMat : INORMAL;
    float4 iColor : ICOLOR;   // rgb tint, a opacity
    float4 iParams : IPARAMS; // x alphaCutoff y recvShadow z hasTex w pad
};

MeshOut VSObjectInstanced(ObjInstIn i)
{
    float4 w = mul(float4(i.pos, 1.0), i.iWorld);
    MeshOut o;
    o.pos  = mul(w, gViewProj);
    o.nrm  = mul(float4(i.nrm, 0.0), i.iNormalMat).xyz;
    o.col  = i.col * i.iColor.rgb;
    o.wpos = w.xyz;
    o.uv   = i.uv;
    return o;
}

struct InstVtx
{
    float3 pos : POSITION; float3 nrm : NORMAL; float3 col : COLOR;
};
struct InstAttr
{
    float4 ipos : INST_POS; float iyaw : INST_YAW; uint itint : INST_TINT;
};

MeshOut VSMeshInst(InstVtx v, InstAttr a)
{
    float cy = cos(a.iyaw), sy = sin(a.iyaw);
    float3 p = v.pos * a.ipos.w;
    float3 r = float3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy);
    float3 n = float3(v.nrm.x * cy + v.nrm.z * sy, v.nrm.y, -v.nrm.x * sy + v.nrm.z * cy);
    float3 w = r + a.ipos.xyz;
    MeshOut o;
    o.pos  = mul(float4(w, 1.0), gViewProj);
    o.nrm  = n;
    // Linear tint multiplier (no gamma decode, no legacy brightness hack).
    float3 tint = float3(a.itint & 255u, (a.itint >> 8) & 255u, (a.itint >> 16) & 255u) / 255.0;
    o.col  = v.col * tint;
    o.wpos = w;
    o.uv   = float2(0.0, 0.0);
    return o;
}

static const float kCLODBayer4x4[16] = {
    0.0/16.0,  8.0/16.0,  2.0/16.0, 10.0/16.0,
   12.0/16.0,  4.0/16.0, 14.0/16.0,  6.0/16.0,
    3.0/16.0, 11.0/16.0,  1.0/16.0,  9.0/16.0,
   15.0/16.0,  7.0/16.0, 13.0/16.0,  5.0/16.0
};

float4 PSMesh(MeshOut i, bool frontFace : SV_IsFrontFace) : SV_Target
{
    // Deterministic screen-door dither for CLOD transitions (complementary coverage).
    if (u_lodDither < 0.999)
    {
        if (u_lodDither <= 0.001 && u_lodDitherMode < 0.5) discard;
        uint2 p = (uint2)i.pos.xy;
        uint idx = (p.y % 4u) * 4u + (p.x % 4u);
        float threshold = kCLODBayer4x4[idx];
        if (u_lodDitherMode >= 0.5) { if (threshold < u_lodDither) discard; }
        else { if (u_lodDither <= threshold) discard; }
    }

    uint flags = (uint)u_materialFlags;
    MaterialUV matUV = GetMaterialUV(i.uv, flags);
    float3 geomN = normalize(i.nrm) * ((u_alphaCutoff > 0.0 && !frontFace) ? -1.0 : 1.0);
    float3 N = geomN;
    // Vertex/tint color is a linear material multiplier (OBJ importer default 1,1,1;
    // manifest tint authored as linear 0..1 factor). Do not gamma-decode it.
    float3 baseColor = max(i.col, 0.0);
    float alpha = saturate(gObjColor.a);
    float roughness = clamp(u_roughnessFactor, 0.04, 1.0);
    float metallic = saturate(u_metallicFactor);
    float ao = 1.0;
    float3 emissive = float3(0.0, 0.0, 0.0);
    if (u_hasTex != 0.0)
    {
        float4 albedo = gAlbedo.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy);
        if (gCoarseDarken > 0.5 && albedo.a < 0.85)
        {
            const float em = saturate((0.85 - albedo.a) * 2.0) * 0.7;
            const float alum = dot(albedo.rgb, float3(0.2126, 0.7152, 0.0722));
            albedo.rgb = lerp(albedo.rgb, alum * float3(0.75, 0.95, 0.60), em);
        }
        // Albedo uses an sRGB SRV, so D3D11 has already converted it to linear.
        baseColor *= albedo.rgb;

        // Alpha: explicit opacity map (bit5) or alpha-tested material.
        float alphaSample = albedo.a;
        if ((flags & 32u) != 0)
            alphaSample = gOpacityMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r;

        // Foliage/cutout materials: always alpha-test if bit5 is set, or if an explicit cutoff is provided.
        // Mip selection above uses screen-space derivatives (SampleGrad), so distant foliage
        // averages alpha toward the mean and leaves visibly erode. Compensating the cutoff
        // by half the per-pixel alpha range (fwidth) approximately preserves coverage
        // without touching authored textures or material data. Alpha from an sRGB SRV is
        // not gamma-decoded by hardware (only RGB is), so sRGB/linear alpha semantics are
        // preserved here; explicit opacity maps (bit5) are sampled as linear data.
        if ((flags & 32u) != 0 || u_alphaCutoff > 0.0f)
        {
            float cutoff = ((u_alphaCutoff > 0.0f) ? u_alphaCutoff : 0.4f) * gCutoffScale;
            cutoff = max(cutoff - 0.5 * fwidth(alphaSample), 0.0);
            if (alphaSample < cutoff) discard;
        }
        else if (alpha < 0.999f)
        {
            alpha *= saturate(alphaSample);
        }
        // ChloroLook coarse-canopy tint (fallback path twin of PSMeshInstanced).
        if (gCoarseDarken > 0.5 && alphaSample < 0.95)
        {
            const float foliageMask = saturate((0.95 - alphaSample) * 3.0) * smoothstep(0.10, 0.28, alphaSample);
            baseColor *= lerp(float3(1.0, 1.0, 1.0), float3(0.24, 0.38, 0.18), foliageMask);
        }
        else if (gCoarseDarken > 0.5 && u_alphaCutoff > 0.0f)
        {
            baseColor *= float3(0.52, 0.62, 0.40);
        }

        if ((flags & 1u) != 0)
        {
            float3 nrmSample = gNormalMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).xyz;
            N = PerturbNormalWS(i.wpos, geomN, i.uv, nrmSample, u_normalScale);
        }
        if ((flags & 2u) != 0)
        {
            float r = gRoughnessMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r;
            roughness = clamp(r * u_roughnessFactor, 0.04, 1.0);
        }
        if ((flags & 4u) != 0)
        {
            float m = gMetallicMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r;
            metallic = saturate(m * u_metallicFactor);
        }
        if ((flags & 8u) != 0)
        {
            float aoSample = gAOMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r;
            ao = lerp(1.0, aoSample, saturate(u_aoStrength));
        }
        if ((flags & 16u) != 0)
        {
            float3 e = gEmissiveMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).rgb;
            // Emissive also uses an sRGB SRV and is already linear here.
            emissive = e * max(u_emissiveFactor, 0.0);
        }
    }

    float3 V = normalize(gCamPos - i.wpos);
    float sh = (u_recvShadow != 0.0) ? ShadowFactor(i.wpos) : 1.0;
    // ChloroLook: matte for per-object coarse clusters too (sky glint shards).
    if (gCoarseDarken > 0.5) { roughness = 1.0; metallic = 0.0; }
    // Use PBR when we have a textured material or explicit PBR factors; fallback stays stable.
    float3 lit = LightingPBR(baseColor, N, V, sh, roughness, metallic, ao, emissive);
    lit = ApplyFog(lit, i.wpos);
    return float4(lit, alpha);
}

struct ObjInstOut
{
    float4 pos : SV_Position;
    float3 nrm : TEXCOORD0;
    float3 col : TEXCOORD1;
    float3 wpos : TEXCOORD2;
    float2 uv : TEXCOORD3;
    float4 iColor : TEXCOORD4;
    float4 iParams : TEXCOORD5;
};

ObjInstOut VSObjectInstancedOut(ObjInstIn i)
{
    float4 w = mul(float4(i.pos, 1.0), i.iWorld);
    ObjInstOut o;
    o.pos  = mul(w, gViewProj);
    o.nrm  = mul(float4(i.nrm, 0.0), i.iNormalMat).xyz;
    o.col  = i.col * i.iColor.rgb;
    o.wpos = w.xyz;
    o.uv   = i.uv;
    o.iColor = i.iColor;
    o.iParams = i.iParams;
    return o;
}

float4 PSMeshInstanced(ObjInstOut i, bool frontFace : SV_IsFrontFace) : SV_Target
{
    uint flags = (uint)u_materialFlags;
    MaterialUV matUV = GetMaterialUV(i.uv, flags);
    // Coarse-cut mip compensation: level-solid batches carry their derivative
    // scale in iParams.w (0 = none). Huge triangles otherwise sample the
    // highest mip and far canopies wash to faint specks; scaling gradients
    // down keeps leaf-scale detail (like the detailed cuts' small triangles).
    if (i.iParams.w > 0.0 && i.iParams.w < 1.0)
    {
        matUV.dx *= i.iParams.w;
        matUV.dy *= i.iParams.w;
    }
    float alphaCutoff = i.iParams.x * gCutoffScale;
    float3 geomN = normalize(i.nrm) * ((alphaCutoff > 0.0 && !frontFace) ? -1.0 : 1.0);
    float3 N = geomN;
    // Vertex/tint color is a linear material multiplier (OBJ importer default 1,1,1;
    // manifest tint authored as linear 0..1 factor). Do not gamma-decode it.
    float3 baseColor = max(i.col, 0.0);
    float alpha = saturate(i.iColor.a);
    float recvShadow = i.iParams.y;
    float hasTex = i.iParams.z;

    // Instanced imported-mesh path: full PBR material sampling, same UV/atlas
    // rules as PSMesh. Albedo is sRGB-SRV (hardware-decoded to linear).
    float roughness = clamp(u_roughnessFactor, 0.04, 1.0);
    float metallic = saturate(u_metallicFactor);
    float ao = 1.0;
    float3 emissive = float3(0.0,0.0,0.0);

    if (hasTex != 0.0)
    {
        float4 albedo = gAlbedo.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy);
        // ChloroLook edge cleanup: low-alpha atlas edge texels carry grey-purple
        // RGB in transparent padding; at mips they fringe canopies purple under
        // saturation. Pull low-alpha texels toward a green-tinted luma.
        if (gCoarseDarken > 0.5 && albedo.a < 0.85)
        {
            const float em = saturate((0.85 - albedo.a) * 2.0) * 0.7;
            const float alum = dot(albedo.rgb, float3(0.2126, 0.7152, 0.0722));
            albedo.rgb = lerp(albedo.rgb, alum * float3(0.75, 0.95, 0.60), em);
        }
        // Albedo uses an sRGB SRV, so D3D11 has already converted it to linear.
        baseColor *= albedo.rgb;
        float alphaSample = albedo.a;
        if ((flags & 32u) != 0)
            alphaSample = gOpacityMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r;
        if (alphaCutoff > 0.0)
        {
            // Same mip-coverage compensation as PSMesh (see there).
            const float effCutoff = max(alphaCutoff - 0.5 * fwidth(alphaSample), 0.0);
            if (alphaSample < effCutoff) discard;
        }
        else if (alpha < 0.999)
        {
            alpha *= saturate(alphaSample);
        }
        // Coarse-cut impostor shading (level-solid batches, iParams.w=1): huge
        // triangles sample high mips where transparent texels (often black RGB)
        // drag the average toward black, washing far canopies to faint specks.
        // Undo the coverage premultiplication (rgb_mip / alpha_mip, clamped) so
        // solid silhouettes keep canopy color. Opaque textures (alpha~1) unaffected.
        if (i.iParams.w > 0.0 && alphaCutoff <= 0.0)
        {
            const float cov = clamp(albedo.a, 0.25, 1.0);
            baseColor *= (1.0 / cov);
            // ChloroLook: far foliage texels (mip alpha < 0.95) become a solid
            // dark-green canopy mass instead of washed pale specks. Opaque
            // texels (bark/rock, alpha~1) are untouched.
            if (gCoarseDarken > 0.5)
            {
                // Coverage gate: very low-coverage texels are grass blades at
                // distance (tinting them turned meadow dots near-black).
                const float foliageMask = saturate((0.95 - albedo.a) * 3.0) * smoothstep(0.10, 0.28, albedo.a);
                baseColor *= lerp(float3(1.0, 1.0, 1.0), float3(0.24, 0.38, 0.18), foliageMask);
            }
        }
        else if (gCoarseDarken > 0.5 && i.iParams.x > 0.0)
        {
            // Detailed cutout foliage: deepen pale atlas leaves toward the
            // video's dark canopy interior (bark in the same material darkens
            // with it; opaque-cutoff materials are unaffected).
            baseColor *= float3(0.52, 0.62, 0.40);
        }

        if ((flags & 1u) != 0 && i.iParams.w <= 0.0)
            N = PerturbNormalWS(i.wpos, geomN, matUV.uv, gNormalMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).xyz, u_normalScale);
        if ((flags & 2u) != 0)
            roughness = clamp(gRoughnessMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r * u_roughnessFactor, 0.04, 1.0);
        if ((flags & 4u) != 0)
            metallic = saturate(gMetallicMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r * u_metallicFactor);
        if ((flags & 8u) != 0)
            ao = lerp(1.0, gAOMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r, saturate(u_aoStrength));
        if ((flags & 16u) != 0)
            emissive = gEmissiveMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).rgb * max(u_emissiveFactor, 0.0);
    }

    float3 V = normalize(gCamPos - i.wpos);
    float sh = (recvShadow != 0.0) ? ShadowFactor(i.wpos) : 1.0;
    // Coarse level-solid facets have uniform normals: authored roughness lets
    // whole triangles glint sky-specular as bright cyan shards at distance.
    // Force matte + no env reflection on coarse cuts (far silhouettes only).
    if (i.iParams.w > 0.0)
    {
        roughness = 1.0;
        metallic = 0.0;
    }
    float3 lit = LightingPBR(baseColor, N, V, sh, roughness, metallic, ao, emissive);
    lit = ApplyFog(lit, i.wpos);
    return float4(lit, alpha);
}

// ---------------------------------------------------------------- terrain
struct TerrIn  { float3 g : POSITION; uint chunkIndex : TEXCOORD1; }; // grid vertex + per-instance chunk index
struct TerrOut { float4 pos : SV_Position; float3 wpos : TEXCOORD0; float3 nrm : TEXCOORD1; float2 uv : TEXCOORD2; };

float H(int2 t)
{
    t = clamp(t, int2(0, 0), int2(gTexSize - 1, gTexSize - 1));
    int2 tile = t / 64;
    [unroll]
    for (int slot = 0; slot < 8; ++slot)
    {
        if (gHeightTileCoords[slot].z != 0 &&
            all(gHeightTileCoords[slot].xy == tile))
        {
            int2 localSample = t - tile * 64;
            return gHeightTiles.Load(int4(localSample, slot, 0)) * gHeightScale;
        }
    }
    int2 overviewSample = int2(0, 0);
    if (gTexSize > 1 && gHeightOverviewSize > 1)
    {
        float scale = (float)(gHeightOverviewSize - 1) / (float)(gTexSize - 1);
        overviewSample = int2(round((float2)t * scale));
        overviewSample = clamp(overviewSample, int2(0, 0),
            int2(gHeightOverviewSize - 1, gHeightOverviewSize - 1));
    }
    return gHeight.Load(int3(overviewSample, 0)) * gHeightScale;
}

TerrOut VSTerrain(TerrIn i, uint instId : SV_InstanceID)
{
    // instId is the chunk index passed via DrawIndexedInstanced
    // SV_InstanceID is zero-based and does not include StartInstanceLocation
    // in D3D11. The chunk id comes from the per-instance input stream instead.
    int2 chunk = int2(i.chunkIndex % (uint)gChunksX, i.chunkIndex / (uint)gChunksX);
    int2 t = chunk * gQuads + int2(floor(i.g.xy + 0.5));
    float h = H(t);
    float3 w = float3(t.x * gCellSize, h, t.y * gCellSize);
    if (i.g.z > 0.5) w.y -= gSkirtDepth;
    float hl = H(t + int2(-1, 0)), hr = H(t + int2(1, 0));
    float hd = H(t + int2(0, -1)), hu = H(t + int2(0, 1));
    TerrOut o;
    o.pos  = mul(float4(w, 1.0), gViewProj);
    o.wpos = w;
    o.nrm  = normalize(float3(hl - hr, 2.0 * gCellSize, hd - hu));
    // World-space UVs tile the 4K mountain rock surface without world-scale stretch.
    o.uv   = w.xz * (1.0 / 3.0);
    return o;
}

float TerrainHash(int2 p)
{
    uint h = asuint(p.x) * 0x8da6b343u ^ asuint(p.y) * 0xd8163841u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return float(h & 0x00ffffffu) / 16777215.0;
}

float TerrainNoise(float2 p)
{
    int2 cell = int2(floor(p));
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(TerrainHash(cell), TerrainHash(cell + int2(1, 0)), f.x),
                lerp(TerrainHash(cell + int2(0, 1)), TerrainHash(cell + int2(1, 1)), f.x), f.y);
}

float4 PSTerrain(TerrOut i) : SV_Target
{
    float3 n = normalize(i.nrm);
    float3 geomN = n;
    float3 V = normalize(gCamPos - i.wpos);
    float h01 = saturate(i.wpos.y / gHeightScale);
    float slope = saturate((1.0 - n.y) * 2.6);

    // PBR material properties - use global factors from Object cbuffer
    float roughness = clamp(u_roughnessFactor, 0.04, 1.0);
    float metallic = saturate(u_metallicFactor);
    float ao = saturate(u_aoStrength);
    float3 emissive = float3(0.0, 0.0, 0.0);
    uint flags = (uint)u_materialFlags;

    // Grass/soil/rock base with continuous multi-scale variation (no block/checker tiling).
    // Steep slopes and high summits blend to the real 4K rock PBR set with world-space
    // triplanar mapping; flat ground uses natural grass/dirt color variation.
    float2 p = i.wpos.xz;
    float n1 = TerrainNoise(p * 0.18);
    float n2 = TerrainNoise(p * 0.73 + 19.7);
    float n3 = TerrainNoise(p * 2.10 + 7.3);
    float macro = lerp(n1, n2, 0.35);
    float micro = lerp(macro, n3, 0.20);
    float patch = smoothstep(0.35, 0.72, TerrainNoise(p * 0.045 + 3.1));
    float3 grassA = float3(0.28, 0.38, 0.18);
    float3 grassB = float3(0.42, 0.52, 0.24);
    float3 dirtA  = float3(0.34, 0.28, 0.20);
    float3 dirtB  = float3(0.48, 0.40, 0.30);
    float3 grass = lerp(grassA, grassB, micro);
    float3 dirt  = lerp(dirtA, dirtB, n2);
    float slopeSoil = smoothstep(0.12, 0.42, slope);
    float heightDry = smoothstep(0.22, 0.62, h01);
    float3 ground = lerp(grass, dirt, saturate(patch * 0.55 + slopeSoil * 0.35 + heightDry * 0.20));
    ground *= (0.88 + 0.24 * macro);
    float3 proceduralRock = lerp(ground, float3(0.52, 0.46, 0.36), smoothstep(0.18, 0.55, slope));
    float snowWeight = smoothstep(lerp(0.88, 0.99, gCoarseDarken), lerp(1.00, 1.05, gCoarseDarken), h01) * (1.0 - slope * 0.55);
    float3 baseColor = ToLinear(proceduralRock);
    uint groundFlags = (uint)u_padMat0;
    if ((groundFlags & 1u) != 0u)
    {
        // Blend differently oriented samples using a continuous world-space field.
        // All PBR channels share the same mapping and weight.
        float2 uv2 = float2(-i.uv.y, i.uv.x) * 1.137 + float2(17.3, 41.7);
        float mixWeight = smoothstep(0.25, 0.75, TerrainNoise(p * 0.012 + 12.4));
        float3 groundColor = lerp(gGroundAlbedo.Sample(gSam, i.uv).rgb,
                                  gGroundAlbedo.Sample(gSam, uv2).rgb, mixWeight);
        baseColor = groundColor * (0.88 + 0.24 * macro);
        if ((groundFlags & 2u) != 0u)
        {
            float3 n1 = PerturbNormalWS(i.wpos, geomN, i.uv, gGroundNormal.Sample(gSam, i.uv).xyz, 1.0);
            float3 n2 = PerturbNormalWS(i.wpos, geomN, uv2, gGroundNormal.Sample(gSam, uv2).xyz, 1.0);
            n = normalize(lerp(n1, n2, mixWeight));
        }
        if ((groundFlags & 4u) != 0u)
            roughness = clamp(lerp(gGroundRoughness.Sample(gSam, i.uv).r,
                gGroundRoughness.Sample(gSam, uv2).r, mixWeight), 0.04, 1.0);
        if ((groundFlags & 8u) != 0u)
            ao = lerp(gGroundAO.Sample(gSam, i.uv).r, gGroundAO.Sample(gSam, uv2).r, mixWeight);
    }

    if (u_hasTex != 0.0 && (flags & 32u) != 0)
    {
        float alphaSample = gOpacityMap.Sample(gSam, i.uv).r;
        if (alphaSample < 0.5) discard;
    }

    // ChloroLook: hills stay forested (rock only on near-vertical faces,
    // bare summits only at extreme altitude) instead of grey cliff masses.
    float slopeRock = smoothstep(lerp(0.20, 0.62, gCoarseDarken), lerp(0.53, 0.90, gCoarseDarken), slope);
    float summitRock = smoothstep(lerp(0.56, 0.88, gCoarseDarken), lerp(0.78, 0.97, gCoarseDarken), h01);
    float rockBlend = saturate(max(slopeRock, summitRock));
    if (u_hasTex != 0.0 && rockBlend > 0.005)
    {
        float3 triWeights = pow(abs(geomN), 4.0);
        triWeights /= max(dot(triWeights, float3(1.0, 1.0, 1.0)), 1e-5);
        float sx = geomN.x >= 0.0 ? 1.0 : -1.0;
        float sy = geomN.y >= 0.0 ? 1.0 : -1.0;
        float sz = geomN.z >= 0.0 ? 1.0 : -1.0;
        const float texelsPerMeter = 1.0 / 3.0;
        float2 uvX = float2(i.wpos.z * sx, i.wpos.y) * texelsPerMeter;
        float2 uvY = i.uv;
        float2 uvZ = float2(i.wpos.x * sz, i.wpos.y) * texelsPerMeter;
        float3 cliffColor =
            gAlbedo.Sample(gSam, uvX).rgb * triWeights.x +
            gAlbedo.Sample(gSam, uvY).rgb * triWeights.y +
            gAlbedo.Sample(gSam, uvZ).rgb * triWeights.z;
        baseColor = lerp(baseColor, cliffColor, rockBlend);

        float2 dominantUv = triWeights.x > triWeights.y && triWeights.x > triWeights.z
            ? uvX : (triWeights.y > triWeights.z ? uvY : uvZ);
        if ((flags & 1u) != 0)
        {
            float3 cliffNormal = PerturbNormalWS(i.wpos, geomN, dominantUv,
                gNormalMap.Sample(gSam, dominantUv).xyz, u_normalScale);
            n = normalize(lerp(n, cliffNormal, rockBlend));
        }
        if ((flags & 2u) != 0)
        {
            float cliffRoughness = clamp(gRoughnessMap.Sample(gSam, dominantUv).r * u_roughnessFactor, 0.04, 1.0);
            roughness = lerp(roughness, cliffRoughness, rockBlend);
        }
        if ((flags & 4u) != 0)
            metallic = saturate(gMetallicMap.Sample(gSam, dominantUv).r * u_metallicFactor);
        if ((flags & 8u) != 0)
        {
            float cliffAO = gAOMap.Sample(gSam, dominantUv).r;
            ao = lerp(ao, lerp(1.0, cliffAO, saturate(u_aoStrength)), rockBlend);
        }
        if ((flags & 16u) != 0)
            emissive = gEmissiveMap.Sample(gSam, dominantUv).rgb * max(u_emissiveFactor, 0.0);
    }

    // ChloroLook: richer/darker meadow+rock under the saturated grade, plus
    // high-frequency micro variation so near ground is not flat blotches.
    if (gCoarseDarken > 0.5)
    {
        baseColor *= float3(0.70, 0.76, 0.60);
        // Micro detail near only: world-space noise aliases to sparkle flecks
        // at glancing distance (same lesson as texture mip choice).
        const float camDistT = distance(i.wpos, gCamPos);
        const float microAmp = 1.0 - smoothstep(40.0, 140.0, camDistT);
        baseColor *= lerp(1.0, 0.80 + 0.40 * TerrainNoise(i.wpos.xz * 2.10 + 7.3), microAmp);
        // Distance: high-altitude views wash olive (dirt patches dominate the
        // far mip); pull distant ground toward saturated forest green.
        const float distFade = smoothstep(150.0, 700.0, camDistT);
        baseColor = lerp(baseColor, baseColor * float3(0.72, 1.04, 0.60), distFade);
    }
    baseColor = lerp(baseColor, ToLinear(float3(0.94, 0.91, 0.86)), snowWeight);
    n = normalize(lerp(n, geomN, snowWeight));
    roughness = lerp(roughness, 0.85, snowWeight);
    float sh = ShadowFactor(i.wpos);
    float3 lit = LightingPBR(baseColor, n, V, sh, roughness, metallic, ao, emissive);
    lit = ApplyFog(lit, i.wpos);
    return float4(lit, 1.0);
}

// ---------------------------------------------------------------- viewport post-processing
struct PostOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

PostOut VSPost(uint id : SV_VertexID)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    PostOut o;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 PSPost(PostOut i) : SV_Target
{
    uint width, height;
    gPostSource.GetDimensions(width, height);
    int2 maxPixel = int2(width, height) - 1;
    int2 pixel = clamp(int2(i.pos.xy), int2(0, 0), maxPixel);
    float4 centerSample = gPostSource.Load(int3(pixel, 0));
    float3 center = centerSample.rgb;
    float3 north = gPostSource.Load(int3(clamp(pixel + int2(0, -1), int2(0, 0), maxPixel), 0)).rgb;
    float3 south = gPostSource.Load(int3(clamp(pixel + int2(0, 1), int2(0, 0), maxPixel), 0)).rgb;
    float3 east = gPostSource.Load(int3(clamp(pixel + int2(1, 0), int2(0, 0), maxPixel), 0)).rgb;
    float3 west = gPostSource.Load(int3(clamp(pixel + int2(-1, 0), int2(0, 0), maxPixel), 0)).rgb;
    // All scene buffers are linear HDR here (float render target, no per-shader
    // tonemap), so keep the neighborhood sharpen in linear light.
    float3 neighborhood = (north + south + east + west) * 0.25;
    float centerLuma = dot(center, float3(0.2126, 0.7152, 0.0722));
    float neighborhoodLuma = dot(neighborhood, float3(0.2126, 0.7152, 0.0722));
    float edgeStrength = saturate((abs(centerLuma - neighborhoodLuma) - 0.004) * 12.0);
    float3 sharpened = center + (center - neighborhood) * (0.10 * edgeStrength);
    // Composite water over scene (both linear HDR)
    float4 waterSample = gWaterTexture.Load(int3(pixel, 0));
    float waterAlpha = waterSample.a;
    float3 composite = lerp(sharpened, waterSample.rgb, waterAlpha);
    // Single exposure/tonemap + linear->sRGB stage at the display boundary.
    composite = max(composite, float3(0.0, 0.0, 0.0));
    float3 display = Tonemap(composite);
    display = pow(max(display, 0.0), 1.0 / 2.2);
    // Display grade (neutral defaults 1/1): saturation around luma + mild
    // contrast pivot. Applied in display space so sky/canopy/grass all lift.
    if (gGradeSaturation != 1.0 || gGradeContrast != 1.0)
    {
        float dluma = dot(display, float3(0.2126, 0.7152, 0.0722));
        display = lerp(float3(dluma, dluma, dluma), display, gGradeSaturation);
        display = saturate((display - 0.45) * gGradeContrast + 0.45);
    }
    return float4(display, centerSample.a);
}

// ---------------------------------------------------------------- shadow map pass
struct ShadowOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float cutoff : CUTOFF; };
ShadowOut VSShadow(float3 position : POSITION, float2 uv : TEXCOORD0)
{
    ShadowOut o;
    float4 w = mul(float4(position, 1.0), gWorld);
    o.pos = mul(w, gShadowVPs[gShadowCascadeActive]);
    o.uv = uv;
    o.cutoff = u_alphaCutoff;
    return o;
}

// Instanced shadow depth pass for vegetation (no pixel shader needed).
struct InstShadowIn
{
    float3 pos  : POSITION;
    float3 nrm  : NORMAL;
    float3 col  : COLOR;
    float4 ipos : INST_POS;
    float  iyaw : INST_YAW;
    uint   itint : INST_TINT;
    float  pad0 : INST_PAD0;
    float  pad1 : INST_PAD1;
};
float4 VSInstShadow(InstVtx v, InstAttr a) : SV_Position
{
    float sy = sin(a.iyaw);
    float cy = cos(a.iyaw);
    float3 local = v.pos * a.ipos.w;
    float3 rotated = float3(local.x * cy + local.z * sy,
                            local.y,
                           -local.x * sy + local.z * cy);
    float3 worldPos = rotated + a.ipos.xyz;
    return mul(float4(worldPos, 1.0), gShadowVPs[gShadowCascadeActive]);
}

// Instanced scene-object shadow depth pass. Two-struct signature (stream 0 =
// per-vertex mesh data, stream 1 = per-instance world matrix + cutoff), matching
// the VSInstShadow layout convention below. Per-instance cutoff travels as a
// varying so batched foliage keeps exact per-object alpha-test behavior.
struct ShadowVtx
{
    float3 pos : POSITION;
    float2 uv  : TEXCOORD0;
};
struct ShadowInstAttr
{
    float4 iW0 : IWORLD0;
    float4 iW1 : IWORLD1;
    float4 iW2 : IWORLD2;
    float4 iW3 : IWORLD3;
    float  iCutoff : ICUT;
};
ShadowOut VSShadowInst(ShadowVtx v, ShadowInstAttr a)
{
    ShadowOut o;
    float4x4 world = float4x4(a.iW0, a.iW1, a.iW2, a.iW3);
    float4 w = mul(float4(v.pos, 1.0), world);
    o.pos = mul(w, gShadowVPs[gShadowCascadeActive]);
    o.uv = v.uv;
    o.cutoff = a.iCutoff;
    return o;
}

void PSShadow(ShadowOut i)
{
    uint flags = (uint)u_materialFlags;
    MaterialUV matUV = GetMaterialUV(i.uv, flags);
    float alpha = (flags & 32u) != 0
        ? gOpacityMap.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).r
        : gAlbedo.SampleGrad(gSam, matUV.uv, matUV.dx, matUV.dy).a;
    // Match the color-pass mip compensation so foliage shadows erode like foliage.
    // Cutoff arrives per-vertex (object CB) or per-instance (batched casters).
    if (alpha < max(i.cutoff - 0.5 * fwidth(alpha), 0.0)) discard;
}

// ---------------------------------------------------------------- culling structures (HLSL)
struct InstanceGPU
{
    float px, py, pz, scale, yaw;
    uint  tint;
    float pad0, pad1;
};
struct CullOutput
{
    uint visible;
    uint pad[3];
};

struct DrawArgsIndirect
{
    uint IndexCountPerInstance;
    uint InstanceCount;
    uint StartIndexLocation;
    uint BaseVertexLocation;
    uint StartInstanceLocation;
};

// GPU-driven culling and indirect drawing (legacy/debug proxy path).
// Visible-instance output is a raw uint buffer (8 uints per instance) so it can be
// bound as both UAV and vertex buffer on D3D11 FL11.
StructuredBuffer<InstanceGPU> gAllInstancesGPU : register(t5);
RWBuffer<uint> gVisibleInstancesGPU : register(u1);
RWBuffer<uint> gDrawArgsIndirect : register(u2);
RWBuffer<uint> gInstanceCounters : register(u0);

cbuffer CullParams : register(b2)
{
    float4 frustumPlanes[6];
    float3 camPos;
    float maxInstanceDist;
    uint instanceCount;
    uint outputCapacity;
    float pad0;
    float padEnd;
};

// Compute shader for frustum culling of instances
[numthreads(256, 1, 1)]
void CSInstanceCull(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= instanceCount) return;
    InstanceGPU inst = gAllInstancesGPU[idx];
    float3 pos = float3(inst.px, inst.py, inst.pz);
    float boundsRadius = max(abs(inst.pad0), abs(inst.scale) * 0.8660254f);

    // Frustum culling test against 6 planes (bounds-aware).
    bool visible = true;
    [loop] for (int i = 0; i < 6; i++)
    {
        float4 plane = frustumPlanes[i];
        float dist = plane.x * pos.x + plane.y * pos.y + plane.z * pos.z + plane.w;
        if (dist < -boundsRadius)
        {
            visible = false;
            break;
        }
    }

    // Distance culling (bounds-aware).
    float3 toCam = pos - camPos;
    float distToCam = sqrt(max(dot(toCam, toCam), 0.0f));
    if (distToCam - boundsRadius > max(maxInstanceDist, 0.0f))
        visible = false;

    if (visible)
    {
        uint outIdx;
        InterlockedAdd(gInstanceCounters[0], 1, outIdx);
        if (outIdx < outputCapacity)
        {
            uint dst = outIdx * 8;
            gVisibleInstancesGPU[dst + 0] = asuint(inst.px);
            gVisibleInstancesGPU[dst + 1] = asuint(inst.py);
            gVisibleInstancesGPU[dst + 2] = asuint(inst.pz);
            gVisibleInstancesGPU[dst + 3] = asuint(inst.scale);
            gVisibleInstancesGPU[dst + 4] = asuint(inst.yaw);
            gVisibleInstancesGPU[dst + 5] = inst.tint;
            gVisibleInstancesGPU[dst + 6] = asuint(inst.pad0);
            gVisibleInstancesGPU[dst + 7] = asuint(inst.pad1);
        }
    }
}

// Compute shader to write indirect draw args
[numthreads(1, 1, 1)]
void CSWriteDrawArgs(uint3 tid : SV_DispatchThreadID)
{
    uint count = min(gInstanceCounters[0], min(instanceCount, outputCapacity));
    gDrawArgsIndirect[0] = 36;    // IndexCountPerInstance
    gDrawArgsIndirect[1] = count; // InstanceCount
    gDrawArgsIndirect[2] = 0;     // StartIndexLocation
    gDrawArgsIndirect[3] = 0;     // BaseVertexLocation
    gDrawArgsIndirect[4] = 0;     // StartInstanceLocation
}

// ----------------------------------------------------------------------------
// Track D phase 3b: scene-object GPU culling (CPU LOD selection retained).
// Kernel1: per-instance AABB frustum + center-distance test (mirrors the CPU
// BuildImportedInstanceForObject cull predicates) -> visibleFlag + slot counts.
// Kernel2: single-thread prefix sum (counts -> offsets/cursors).
// Kernel3: scatter visible instances into one append buffer partitioned by
// slot (offsets), patching level-solid params and mode-1 rebasing translation.
// Kernel4: per-draw-entry indirect args from slot counts/offsets.
// ----------------------------------------------------------------------------
struct SceneCullBounds { float3 mn; float pad0; float3 mx; float pad1; };
struct SceneSlotInfo { uint levelSolid; uint pad0; uint pad1; uint pad2; };
struct SceneEntryInfo { uint slot; uint indexCount; uint startIndex; uint baseVertex; };

StructuredBuffer<SceneCullBounds> gSceneBounds : register(t6);
StructuredBuffer<uint> gSceneSlotIds : register(t7);
StructuredBuffer<SceneSlotInfo> gSceneSlots : register(t8);
StructuredBuffer<SceneEntryInfo> gSceneEntries : register(t9);
RWBuffer<uint> gSceneVisibleFlag : register(u0);
RWBuffer<uint> gSceneCounts : register(u1);
RWBuffer<uint> gSceneOut : register(u2);
RWBuffer<uint> gSceneArgs : register(u3);
RWBuffer<uint> gSceneSourceRaw : register(u4);

cbuffer SceneCullParams : register(b4)
{
    float4 sceneFrustumPlanes[6];
    float4 sceneCamPosMaxDist;
    float4 sceneCamAbsOff;
    uint sceneInstanceCount;
    uint sceneSlotCount;
    uint sceneEntryCount;
    uint sceneModeRebased;
};

[numthreads(256, 1, 1)]
void CSSceneCullCount(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= sceneInstanceCount) return;
    uint slot = gSceneSlotIds[idx];
    if (slot == 0xffffffffu) { gSceneVisibleFlag[idx] = 0xffffffffu; return; }
    SceneCullBounds b = gSceneBounds[idx];
    float3 off = sceneCamAbsOff.xyz;
    float3 mn = b.mn - off;
    float3 mx = b.mx - off;
    bool vis = true;
    [loop] for (int p = 0; p < 6; p++)
    {
        float4 pl = sceneFrustumPlanes[p];
        float3 pv = float3(pl.x >= 0.0 ? mx.x : mn.x, pl.y >= 0.0 ? mx.y : mn.y, pl.z >= 0.0 ? mx.z : mn.z);
        if (dot(pl.xyz, pv) + pl.w < 0.0) { vis = false; break; }
    }
    if (vis && sceneCamPosMaxDist.w > 0.0)
    {
        float3 c = (mn + mx) * 0.5;
        float3 d = c - sceneCamPosMaxDist.xyz;
        if (dot(d, d) > sceneCamPosMaxDist.w * sceneCamPosMaxDist.w) vis = false;
    }
    if (vis)
    {
        gSceneVisibleFlag[idx] = slot;
        InterlockedAdd(gSceneCounts[slot], 1u);
    }
    else
    {
        gSceneVisibleFlag[idx] = 0xffffffffu;
    }
}

[numthreads(1, 1, 1)]
void CSScenePrefix(uint3 tid : SV_DispatchThreadID)
{
    uint running = 0;
    for (uint s = 0; s < sceneSlotCount; s++)
    {
        gSceneCounts[256u + s] = running;
        gSceneCounts[512u + s] = running;
        running += gSceneCounts[s];
    }
}

[numthreads(256, 1, 1)]
void CSSceneScatter(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= sceneInstanceCount) return;
    uint slot = gSceneVisibleFlag[idx];
    if (slot == 0xffffffffu) return;
    uint dst;
    InterlockedAdd(gSceneCounts[512u + slot], 1u, dst);
    uint s0 = idx * 40u;
    uint d0 = dst * 40u;
    [loop] for (uint k = 0; k < 40u; k++)
        gSceneOut[d0 + k] = gSceneSourceRaw[s0 + k];
    if (sceneModeRebased != 0u)
    {
        float3 off = sceneCamAbsOff.xyz;
        gSceneOut[d0 + 12u] = asuint(asfloat(gSceneOut[d0 + 12u]) - off.x);
        gSceneOut[d0 + 13u] = asuint(asfloat(gSceneOut[d0 + 13u]) - off.y);
        gSceneOut[d0 + 14u] = asuint(asfloat(gSceneOut[d0 + 14u]) - off.z);
    }
    if (gSceneSlots[slot].levelSolid != 0u)
    {
        gSceneOut[d0 + 36u] = asuint(0.0f);
        gSceneOut[d0 + 39u] = asuint(sceneCamAbsOff.w); // level-solid derivative scale (CB)
    }
}

[numthreads(64, 1, 1)]
void CSSceneWriteArgs(uint3 tid : SV_DispatchThreadID)
{
    uint e = tid.x;
    if (e >= sceneEntryCount) return;
    SceneEntryInfo en = gSceneEntries[e];
    gSceneArgs[e * 5u + 0u] = en.indexCount;
    gSceneArgs[e * 5u + 1u] = gSceneCounts[en.slot];
    gSceneArgs[e * 5u + 2u] = en.startIndex;
    gSceneArgs[e * 5u + 3u] = en.baseVertex;
    gSceneArgs[e * 5u + 4u] = gSceneCounts[256u + en.slot];
}

// Track D phase 3c: GPU LOD selection + cull. Mirrors the CPU selection math
// (SSE levels with enter/stay hysteresis + projected root impostor) in float
// precision. Candidates mask (t7 slotIds buffer reused as 0/1 flags) restricts
// state updates to grid candidates, matching CPU-path hysteresis history.
struct SceneSelInput { float4 center; float4 p; uint meshIdx; uint matId; uint pad0; uint pad1; };
struct SceneMeshLod { uint errOffset; uint levelCount; uint valid; uint pad0; };
struct SceneCombo { uint meshIdx; uint levelOpt; uint matId; uint slotId; };
StructuredBuffer<SceneSelInput> gSceneSel : register(t10);
StructuredBuffer<SceneMeshLod> gSceneMeshes : register(t11);
StructuredBuffer<float> gSceneLevelErrors : register(t12);
StructuredBuffer<SceneCombo> gSceneCombos : register(t13);
RWStructuredBuffer<int> gSceneLodState : register(u5);

cbuffer SceneLodParams : register(b5)
{
    float lodTanHalfFov;
    float lodViewportH;
    float lodEnterPx;
    float lodStayPx;
    float lodRootImpostorPx;
    float lodNearZ;
    uint lodClodEnabled;
    uint lodInstancedRootEnabled;
    uint lodComboCount;
    uint lodPad;
};

[numthreads(256, 1, 1)]
void CSSceneCullCount3C(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= sceneInstanceCount) return;
    if (gSceneSlotIds[idx] == 0u) { gSceneVisibleFlag[idx] = 0xffffffffu; return; }
    SceneSelInput si = gSceneSel[idx];
    if (si.meshIdx == 0xffffffffu) { gSceneVisibleFlag[idx] = 0xffffffffu; return; }
    SceneMeshLod mesh = gSceneMeshes[si.meshIdx];
    float3 off = sceneCamAbsOff.xyz;
    float3 centerR = si.center.xyz - off;
    float distCenter = length(centerR - sceneCamPosMaxDist.xyz);
    int chosen = -1;
    int levelCount = (int)mesh.levelCount;
    if (lodClodEnabled != 0u && mesh.valid != 0u && levelCount > 0)
    {
        if (lodInstancedRootEnabled != 0u)
        {
            int prev = gSceneLodState[idx];
            float distClosest = max(distCenter - si.p.x, lodNearZ);
            float errorScale = si.p.z * lodViewportH / (2.0 * distClosest * lodTanHalfFov);
            if (lodRootImpostorPx > 0.0 && levelCount > 1)
            {
                float projPx = si.p.y * lodViewportH / (2.0 * distCenter * lodTanHalfFov);
                float thr = (prev == 0) ? lodRootImpostorPx * 1.4 : lodRootImpostorPx;
                if (projPx < thr) chosen = 0;
            }
            for (int level = 0; chosen < 0 && level < levelCount; level++)
            {
                float le = gSceneLevelErrors[mesh.errOffset + (uint)level];
                if (!(le >= 0.0)) { chosen = -1; break; }
                float thr = (prev == level) ? lodStayPx : lodEnterPx;
                if (le * errorScale < thr) { chosen = level; break; }
            }
            gSceneLodState[idx] = chosen;
        }
    }
    uint levelOpt;
    if (chosen >= 0 && chosen < levelCount - 1) levelOpt = (uint)chosen;
    else if (chosen >= 0) levelOpt = (uint)levelCount; // leaf == plain slot
    else if (lodClodEnabled == 0u || mesh.valid == 0u) levelOpt = (uint)levelCount;
    else { gSceneVisibleFlag[idx] = 0xffffffffu; return; } // CPU-path ClodPerObject equivalent (rare)
    uint slot = 0xffffffffu;
    for (uint c = 0; c < lodComboCount; c++)
    {
        SceneCombo combo = gSceneCombos[c];
        if (combo.meshIdx == si.meshIdx && combo.levelOpt == levelOpt && combo.matId == si.matId) { slot = combo.slotId; break; }
    }
    if (slot == 0xffffffffu) { gSceneVisibleFlag[idx] = 0xffffffffu; return; }
    SceneCullBounds b = gSceneBounds[idx];
    float3 mn = b.mn - off;
    float3 mx = b.mx - off;
    bool vis = true;
    [loop] for (int p = 0; p < 6; p++)
    {
        float4 pl = sceneFrustumPlanes[p];
        float3 pv = float3(pl.x >= 0.0 ? mx.x : mn.x, pl.y >= 0.0 ? mx.y : mn.y, pl.z >= 0.0 ? mx.z : mn.z);
        if (dot(pl.xyz, pv) + pl.w < 0.0) { vis = false; break; }
    }
    if (vis && sceneCamPosMaxDist.w > 0.0)
    {
        float3 ctr = (mn + mx) * 0.5;
        float3 d = ctr - sceneCamPosMaxDist.xyz;
        if (dot(d, d) > sceneCamPosMaxDist.w * sceneCamPosMaxDist.w) vis = false;
    }
    if (vis)
    {
        gSceneVisibleFlag[idx] = slot;
        InterlockedAdd(gSceneCounts[slot], 1u);
    }
    else
    {
        gSceneVisibleFlag[idx] = 0xffffffffu;
    }
}

// Compute shader for tree culling with LOD
StructuredBuffer<InstanceGPU> gTreeInstancesGPU : register(t4);
StructuredBuffer<uint> gTreeCandidateIndices : register(t7);
RWBuffer<uint> gVisibleTrees : register(u3);
RWBuffer<uint> gTreeDrawArgs : register(u4);
RWBuffer<uint> gTreeCounters : register(u5);

cbuffer TreeCullParams : register(b3)
{
    float4 treeFrustumPlanes[6];
    float3 treeCamPos;
    float treeMaxDist;
    float3 treePad;
    float treeLodMinDist;
    float treeLodMaxDist;
    float treeLodFadeWidth;
    uint treeIndexCount;
    uint treeInstanceCount;
    uint treeOutputCapacity;
    uint treeSourceInstanceCount;
    uint treeUseCandidateIndices;
    uint treeLodIndex;
};

[numthreads(256, 1, 1)]
void CSTreeCull(uint3 tid : SV_DispatchThreadID)
{
    uint idx = tid.x;
    if (idx >= treeInstanceCount)
        return;

    uint sourceIdx = idx;
    if (treeUseCandidateIndices != 0)
        sourceIdx = gTreeCandidateIndices[idx];
    if (sourceIdx >= treeSourceInstanceCount)
        return;
    InstanceGPU inst = gTreeInstancesGPU[sourceIdx];
    float3 pos = float3(inst.px, inst.py, inst.pz);
    // pad0 carries the species mesh's conservative scaled bound radius;
    // the scale-derived fallback covers legacy records.
    float boundsRadius = max(abs(inst.pad0), abs(inst.scale) * 0.8660254f);

    // Frustum culling
    bool visible = true;
    for (int i = 0; i < 6; i++)
    {
        float4 plane = treeFrustumPlanes[i];
        float dist = plane.x * pos.x + plane.y * pos.y + plane.z * pos.z + plane.w;
        if (dist < -boundsRadius)
        {
            visible = false;
            break;
        }
    }

    // Distance culling + distance-band LOD selection.
    float3 toCam = pos - treeCamPos;
    float distToCam = sqrt(max(dot(toCam, toCam), 0.0f));
    float maxVisibleDistance = max(treeMaxDist, 0.0f) + boundsRadius;
    if (distToCam > maxVisibleDistance)
        visible = false;
    float lodMin = max(treeLodMinDist, 0.0f);
    float lodMax = max(treeLodMaxDist, lodMin);
    // Bounds-aware band ownership with a small stochastic fade near boundaries.
    // Fade widths are derived from absolute boundary distances so adjacent LOD bands
    // use the same transition width at a shared boundary (prevents holes/double-draw).
    float innerFade = (treeLodIndex == 0 || lodMin <= 0.0f) ? 0.0f : clamp(lodMin * 0.08f, 8.0f, 28.0f);
    float outerFade = clamp(lodMax * 0.08f, 8.0f, 28.0f);
    float minBand = (treeLodIndex == 0 || lodMin <= 0.0f) ? -1000000.0f : (lodMin - innerFade);
    float maxBand = lodMax + outerFade;
    if (distToCam + boundsRadius < minBand || distToCam - boundsRadius > maxBand)
        visible = false;
    else
    {
        // Stable hash (source index) for deterministic dither.
        uint h = sourceIdx * 747796405u + 2891336453u;
        h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
        float dither = (float)(h & 0x00FFFFFFu) / 16777215.0f;
        if (treeLodIndex != 0 && lodMin > 0.0f && innerFade > 0.0f)
        {
            float t = saturate((distToCam - (lodMin - innerFade)) / max(2.0f * innerFade, 0.001f));
            // Near inner boundary: keep some in previous LOD, some in this LOD.
            if (dither > t) visible = false;
        }
        // Fade out near outer boundary for all but the last band (last band extends to max dist).
        if (visible && outerFade > 0.0f && lodMax < treeMaxDist - 0.5f)
        {
            float tOut = saturate((distToCam - (lodMax - outerFade)) / max(2.0f * outerFade, 0.001f));
            // Near outer boundary: keep some in this LOD, some in next LOD.
            if (dither < tOut) visible = false;
        }
    }

    if (visible)
    {
        uint outIdx;
        InterlockedAdd(gTreeCounters[0], 1, outIdx);
        if (outIdx < treeOutputCapacity)
        {
            uint dst = outIdx * 8;
            gVisibleTrees[dst + 0] = asuint(inst.px);
            gVisibleTrees[dst + 1] = asuint(inst.py);
            gVisibleTrees[dst + 2] = asuint(inst.pz);
            gVisibleTrees[dst + 3] = asuint(inst.scale);
            gVisibleTrees[dst + 4] = asuint(inst.yaw);
            gVisibleTrees[dst + 5] = inst.tint;
            gVisibleTrees[dst + 6] = asuint(inst.pad0);
            gVisibleTrees[dst + 7] = asuint(inst.pad1);
        }
    }
}

[numthreads(1, 1, 1)]
void CSTreeWriteDrawArgs(uint3 tid : SV_DispatchThreadID)
{
    uint count = min(gTreeCounters[0], min(treeInstanceCount, treeOutputCapacity));
    gTreeDrawArgs[0] = treeIndexCount;
    gTreeDrawArgs[1] = count;
    gTreeDrawArgs[2] = 0;
    gTreeDrawArgs[3] = 0;
    gTreeDrawArgs[4] = 0;
}

)HLSL";

    // ----------------------------------------------------------------------------
    //  Frame constant buffer (432 bytes, 16-byte aligned)
    // ----------------------------------------------------------------------------
    struct FrameCB
    {
        Mat4 viewProj;           // 64 (4 rows)
        Vec3 camPos;   float time;      // 16
        Vec3 sunDir;   float sunIntensity; // 16
        Vec3 sunColor; float fogDensity;   // 16
        Vec3 skyZenith; float heightScale; // 16
        Vec3 skyHorizon; float cellSize;  // 16
        Vec3 groundColor; float skirtDepth; // 16
        int  texSize;    int quads; int chunksX; int chunksY;  // 16
        Vec3 camRight;  float tanHalfX;    // 16
        Vec3 camUp;     float tanHalfY;    // 16
        Vec3 camFwd;    float gridOriginZ; // 16
        Mat4 shadowVP;                     // 64 (4 rows)
        float shadowTexel; float shadowBias; float shadowSize; float shadowPad;  // 16
        int    shadowsEnabled;              // 4
        int    heightOverviewSize;          // 4
        float gridPlaneY; float gridOriginX; // 8
        float gridAxisX; float gridAxisZ; float _pad5[2]; // 16
        // Atmospheric + water + scene color parameters (must match HLSL cbuffer Frame layout)
        // HLSL offsets computed from cbuffer ByteWidth=432
        Vec3 gBetaRayleigh;  float betaRayleighScale;   // 16 @ offset 336-352
        Vec3 gBetaMie;       float mieG;                 // 16 @ offset 352-368
        float sunAngularRadius;  float atmosphereDensity;  // 8 @ offset 368-376
        float waterLevel;        float waveAmplitude;      // 8 @ offset 376-384
        float waveSpeed;         float waveFrequency;     // 8 @ offset 384-392
        // Vec3 waterColor needs 16-byte alignment, 392%16=8, so 8 bytes padding
        float _padWater0[2];              // 8 bytes @ offset 392-400 (auto-padding before Vec3)
        Vec3 waterColor;  float waterFresnelPower;          // 16 @ offset 400-416 (waterColor at 400, fresnel at 412)
        Vec3 sceneColor;                // 12 @ offset 416-428 (already 16-byte aligned)
        float gradeSaturation;          // @428 (1 = neutral)
        float gradeContrast;            // @432 (1 = neutral)
        float cloudAmount;              // @436 (0 = no clouds)
        float coarseDarken;             // @440 (0/1)
        float cutoffScale;              // @444 (1 neutral)
    };
    static_assert(sizeof(FrameCB) == 448, "FrameCB must be 448 bytes (matches HLSL cbuffer)");

    struct HeightTilesCB
    {
        int tileCoords[8][4];
    };
    static_assert(sizeof(HeightTilesCB) == 128, "Height tile constants must be 128 bytes");

    // ----------------------------------------------------------------------------
    //  Shadow cascades constant buffer (256 bytes, 16-byte aligned)
    //  Matches HLSL cbuffer ShadowCascades : register(b3)
    // ----------------------------------------------------------------------------
    struct ShadowCascadesCB
    {
        Mat4 shadowVPs[3];           // 3 * 64 = 192
        float shadowTexels[4];       // 16 (x,y,z = per-cascade, w = unused)
        float shadowBiases[4];       // 16 (x,y,z = per-cascade, w = unused)
        float cascadeDists[4];       // 16 (x,y,z = cascade end distances, w = unused)
        int cascadeActive;           // 4
        int _scPad[3];               // 12 padding
    };
    static_assert(sizeof(ShadowCascadesCB) == 256, "ShadowCascadesCB must be 256 bytes (matches HLSL cbuffer)");

    // ----------------------------------------------------------------------------
    //  Object constant buffer (192 bytes, 16-byte aligned)
    // ----------------------------------------------------------------------------
    struct ObjectCB
    {
        Mat4 world;           // 64
        Mat4 normalMat;       // 64
        Vec4 objColor;        // 16 (rgb + opacity)
        // Material/PBR controls (kept compact for D3D11 CBuffer packing).
        float hasTex;         // 4
        float recvShadow;     // 4
        float lodDither;      // 4
        float lodDitherMode;  // 4
        float alphaCutoff;    // 4
        float roughnessFactor;// 4
        float metallicFactor; // 4
        float aoStrength;     // 4
        float normalScale;    // 4
        float emissiveFactor; // 4
        float materialFlags;  // 4 (bitmask as float for HLSL simplicity)
        float padMat0;        // 4
    };
    static_assert(sizeof(ObjectCB) == 192, "ObjectCB must be 192 bytes (12 x 16-byte rows)");

    // ----------------------------------------------------------------------------
    //  Imported-mesh instancing (scene/object path)
    //
    //  Per-instance payload is explicit and stable (160 bytes):
    //    world (float4x4, row-vector convention) + normalMat (inverse-transpose 3x3 in 4x4)
    //    + color/opacity + material/alpha/shadow flags.
    //  Mesh vertex/index buffers are SHARED per CLODMesh source (or per built-in primitive).
    //  Batching key groups only compatible draws: same mesh resource identity + material
    //  + alpha/cutout behavior + index range. Transparent blended objects are excluded.
    // ----------------------------------------------------------------------------
    struct ImportedInstanceGPU
    {
        Mat4  world;      // 64
        Mat4  normalMat;  // 64
        Vec4  color;      // rgb = tint, a = opacity
        Vec4  params;     // x=alphaCutoff y=recvShadow z=hasTex w=pad
    };
    static_assert(sizeof(ImportedInstanceGPU) == 160, "ImportedInstanceGPU must be 160 bytes");

    // Per-instance payload for batched shadow casters (VSShadowInst stream 1):
    // world matrix rows + per-instance alpha cutoff. 80 bytes, 16-byte aligned rows.
    struct ShadowInstanceGPU
    {
        Mat4  world;    // 64
        float cutoff;   // 4 (per-instance alpha cutoff; 0 = opaque depth write)
        float pad0 = 0, pad1 = 0, pad2 = 0; // 12
    };
    static_assert(sizeof(ShadowInstanceGPU) == 80, "ShadowInstanceGPU must be 80 bytes");

    struct ImportedMeshBatchKey
    {
        std::string meshPath;
        int meshIndex = -1;           // >=0 for primitive
        bool imported = false;
        int materialId = 0;
        uint32_t indexCount = 0;      // 0 = full mesh (imported source / primitive)
        uint32_t startIndex = 0;
        int32_t  baseVertex = 0;
        int32_t  clodLevel = -1;      // >=0: instanced uniform level cut (see CLODMesh::levelCutClusters)
        bool alphaBlend = false;      // opacity < 0.999

        bool operator==(const ImportedMeshBatchKey& o) const
        {
            return imported == o.imported && meshIndex == o.meshIndex && materialId == o.materialId &&
                indexCount == o.indexCount && startIndex == o.startIndex && baseVertex == o.baseVertex &&
                clodLevel == o.clodLevel &&
                alphaBlend == o.alphaBlend && meshPath == o.meshPath;
        }
    };

    struct ImportedMeshBatchKeyHash
    {
        size_t operator()(const ImportedMeshBatchKey& k) const
        {
            size_t h = std::hash<std::string>{}(k.meshPath);
            auto mix = [&](size_t v) { h ^= v + 0x9e3779b9 + (h << 6) + (h >> 2); };
            mix(std::hash<int>{}(k.meshIndex));
            mix(std::hash<int>{}(k.materialId));
            mix(std::hash<uint32_t>{}(k.indexCount));
            mix(std::hash<uint32_t>{}(k.startIndex));
            mix(std::hash<int32_t>{}(k.baseVertex));
            mix(std::hash<int32_t>{}(k.clodLevel));
            mix(std::hash<bool>{}(k.alphaBlend));
            mix(std::hash<bool>{}(k.imported));
            return h;
        }
    };

    struct ImportedMeshBatch
    {
        ImportedMeshBatchKey key;
        std::vector<ImportedInstanceGPU> instances;
        std::vector<uint32_t> objectIndices; // scene object indices for debug/fallback
        uint64_t totalTriangles = 0;
    };

    enum class ImportedInstanceFallbackReason : uint8_t
    {
        None = 0,
        Disabled,
        NoMesh,
        AlphaBlend,
        Capacity,
        MapFailed,
        NoResource,
        ClodPerObject // mesh has valid CLOD hierarchy; use per-object CLOD selection/rendering instead of full-source instancing
    };

    // ----------------------------------------------------------------------------
    //  Renderer class
    // ----------------------------------------------------------------------------
    class Renderer
    {
    public:
        enum Mode
        {
            MODE_SCENE,   // default - the editor "Scene" view
            MODE_WORLD    // open-world demo
        };

        Renderer() = default;
        ~Renderer() { Shutdown(); }

        // Main interface matching OblivionEngine.cpp expectations
        bool Init(ID3D11Device* device, ID3D11DeviceContext* context);
        void Shutdown();
        void Resize(int w, int h);
        void Render(const View& cam, const SceneLight& light, const SceneObject* objects, int count, float time);
        bool Ready() const { return m_devInit; }
        std::string Error() const { return m_lastError; }
        int Width() const { return m_w; }
        int Height() const { return m_h; }
        bool WorldEnabled() const { return m_worldMode; }
        bool SetWorldEnabled(bool enabled);
        // Benchmark/editor control: keep streamed terrain active while drawing
        // scene-owned imported assets in the same camera-relative world frame.
        void SetWorldVegetationEnabled(bool enabled) { m_worldVegetationEnabled = enabled; }
        bool WorldVegetationEnabled() const { return m_worldVegetationEnabled; }
        void SetSceneObjectsInWorldMode(bool enabled) { m_sceneObjectsInWorldMode = enabled; }
        bool SceneObjectsInWorldMode() const { return m_sceneObjectsInWorldMode; }
        float WorldSize() const { return m_world ? (float)(m_world->cfg.chunks * m_world->cfg.quads * m_world->cfg.cell) : 1024.0f; }
        float GroundHeight(float x, float z) const;
        bool TryGroundHeightCached(float x, float z, float& outHeight) const;
        ID3D11ShaderResourceView* ViewportSRV() const
        {
            return m_postColorSRV ? m_postColorSRV.Get() : m_colorSRV.Get();
        }
        int TextureCount() const { return (int)m_textures.size(); }
        const char* TextureName(int idx) const;
        int LoadTexture(const char* path); // legacy: returns texture cache ID (sRGB)
        int LoadTextureSRGB(const char* path) { return LoadTextureInternal(path, TextureSemantic::ColorSRGB); }
        int LoadTextureLinear(const char* path) { return LoadTextureInternal(path, TextureSemantic::DataLinear); }
        struct MaterialPaths
        {
            std::string albedo;
            std::string normal;
            std::string roughness;
            std::string metallic;
            std::string ao;
            std::string emissive;
            std::string opacity;
            // PBR factors (used when maps are present/missing as appropriate).
            float roughnessFactor = 1.0f;
            float metallicFactor = 0.0f;
            float aoStrength = 1.0f;
            float normalScale = 1.0f;
            float emissiveFactor = 0.0f;
        };
        // Resolves/loads textures and returns a material record ID (NOT a texture cache ID).
        int ResolvePBRMaterial(const MaterialPaths& paths)
        {
            MaterialTextureSet set{};
            if (!paths.albedo.empty())    set.albedo = LoadTextureSRGB(paths.albedo.c_str());
            if (!paths.normal.empty())    set.normal = LoadTextureLinear(paths.normal.c_str());
            if (!paths.roughness.empty()) set.roughness = LoadTextureLinear(paths.roughness.c_str());
            if (!paths.metallic.empty())  set.metallic = LoadTextureLinear(paths.metallic.c_str());
            if (!paths.ao.empty())        set.ao = LoadTextureLinear(paths.ao.c_str());
            if (!paths.emissive.empty())  set.emissive = LoadTextureSRGB(paths.emissive.c_str());
            if (!paths.opacity.empty())   set.opacity = LoadTextureLinear(paths.opacity.c_str());
            // If albedo failed to resolve but a path was provided, keep default white but record miss via stats.
            std::string key;
            const int id = ResolveMaterialId(set, paths.roughnessFactor, paths.metallicFactor, paths.aoStrength,
                paths.normalScale, paths.emissiveFactor, key);
            // This generated atlas uses material-local UVs encoded in the mesh.
            if (id > 0 && paths.albedo.find("oak_atlas_albedo.png") != std::string::npos)
                m_materials[id].flags |= 1u << 6;
            return id;
        }
        // Backward-compatible: albedo-only material record.
        int ResolveLegacyMaterialFromAlbedoPath(const std::string& albedoPath)
        {
            MaterialPaths p; p.albedo = albedoPath;
            return ResolvePBRMaterial(p);
        }
        void SetTerrainMaterial(int materialId);
        void SetTerrainGroundMaterial(int materialId);
        int TerrainMaterialId() const { return m_terrainMaterialId; }

        // Conservative CPU-side decoded staging budget (bytes) for retained CPU mip chains.
        // This is a configured cap; actual tracked usage is measured from retained decoded mips/completions.
        void SetTextureDecodedCpuBudgetBytes(uint64_t bytes)
        {
            m_textureDecodedCpuBudgetBytesConfig = (std::max<uint64_t>)(32ull * 1024ull * 1024ull, bytes);
            // Do not overwrite measured usage with the config cap.
        }
        void SetTexturePendingUploadBudgetBytes(uint64_t bytes)
        {
            m_texturePendingUploadBudgetBytes = (std::max<uint64_t>)(32ull * 1024ull * 1024ull, bytes);
        }

        // Conservative residency/streaming controls for 4K texture benchmark work.
        void SetTextureStreamingEnabled(bool enabled) { m_textureStreamingEnabled = enabled; }
        bool TextureStreamingEnabled() const { return m_textureStreamingEnabled; }
        void SetTextureUploadBudgetBytesPerFrame(uint64_t bytes)
        {
            m_textureUploadBudgetBytesPerFrame = (std::max<uint64_t>)(1ull * 1024ull * 1024ull, bytes);
        }
        void SetTextureMemoryBudgetBytes(uint64_t bytes)
        {
            m_textureBudgetBytes = (std::max<uint64_t>)(64ull * 1024ull * 1024ull, bytes);
            m_stats.textureMemoryBudgetBytes = m_textureBudgetBytes;
        }
        void SetTextureMaxTextureBytes(uint64_t bytes)
        {
            m_textureMaxTextureBytes = (std::max<uint64_t>)(16ull * 1024ull * 1024ull, bytes);
        }
        void SetTextureMaxDimension(uint32_t maxDim)
        {
            m_textureMaxDimensionConfig = std::clamp<uint32_t>(maxDim, 64u, 16384u);
        }
        void SetTextureMaxCacheEntries(uint32_t maxEntries)
        {
            m_textureMaxCacheEntries = std::clamp<uint32_t>(maxEntries, 16u, 65536u);
        }
        void SetTextureCoarseMipMaxDim(uint32_t dim)
        {
            m_textureCoarseResidentMaxDim = std::clamp<uint32_t>(dim, 32u, 4096u);
        }
        void SetTextureMipUpgradeRequestsPerFrame(uint32_t n)
        {
            m_textureMipUpgradeRequestsPerFrame = std::clamp<uint32_t>(n, 0u, 256u);
        }
        void SetProgressiveMipsEnabled(bool enabled) { m_progressiveMipsEnabled = enabled; }
        bool ProgressiveMipsEnabled() const { return m_progressiveMipsEnabled; }
        // Set buildClodHierarchy=false only for already-simplified proxy assets.
        // The source geometry is still validated and uploaded; normal imported
        // assets keep the full CLOD build path by default.
        bool LoadMeshAsset(const std::string& path, std::string& error,
            bool buildClodHierarchy = true);
        bool UploadImportedMeshAsset(const std::string& path,
            ImportedObjMesh&& imported, std::string& error,
            bool buildClodHierarchy = true);
        bool HasMeshAsset(const std::string& path) const;
        uint32_t ImportedMeshSourceTriangleCount(const std::string& path) const;
        bool HasCLODMeshAsset(const std::string& path) const;

        // CPU-prepared imported mesh payload (safe to build on a worker thread; no D3D).
        // Public so preload workers (F4) can prepare off the render thread and hand
        // the payload to UploadPreparedImportedMesh on the render thread.
        struct PreparedImportedMesh
        {
            std::vector<float> sourceVertices;   // 11-float layout
            std::vector<uint32_t> sourceIndices;
            std::vector<float> gpuHierarchyVertices; // 11-float layout: source verts + appended parent verts
            std::vector<uint32_t> gpuHierarchyIndices;
            clod::CLODHierarchyBuildResult hierarchy;
            MeshProcessingStats processingStats{};
            Vec3 localBoundsMin = Vec3(-0.5f, -0.5f, -0.5f);
            Vec3 localBoundsMax = Vec3(0.5f, 0.5f, 0.5f);
            bool hasLocalBounds = false;
            bool hasHierarchy = false;
            bool hierarchyRequested = false;
            bool keepSourceGeometry = false;
            uint64_t sourceContentHash = 0; // FNV hash of raw input vertices/indices (cache identity)
            bool cacheHit = false;
            bool cacheSaved = false;
            std::string cacheStatus;
            std::string buildError;
        };
        // CPU-only prepare (preprocess + persistent cache + hierarchy build).
        // Thread-safe: no device/context/global renderer state; cache files are
        // per-source-path. Must not be called for the same path concurrently.
        static bool BuildPreparedImportedMeshCPU(const std::string& sourcePath,
            const std::vector<float>& vertices, const std::vector<uint32_t>& indices,
            bool keepSourceGeometry, bool buildHierarchy, uint64_t sourceSize, uint64_t sourceWriteTime,
            PreparedImportedMesh& out, std::string& error);
        // Render-thread GPU upload of a prepared payload + registration.
        bool UploadPreparedImportedMesh(const std::string& path, PreparedImportedMesh&& prepared, std::string& error);

        // Preload imported mesh assets outside the render loop (no disk I/O during Render()).
        // Safe to call from editor/tooling code when scene objects change.
        void PreloadSceneMeshes(const SceneObject* objects, int count)
        {
            if (!objects || count <= 0) return;
            for (int i = 0; i < count; ++i)
            {
                const std::string& path = objects[i].meshAssetPath;
                if (path.empty()) continue;
                if (HasMeshAsset(path)) continue;
                if (m_failedMeshAssets.find(path) != m_failedMeshAssets.end()) continue;
                std::string err;
                if (!LoadMeshAsset(path, err))
                    m_failedMeshAssets.insert(path);
            }
        }

        // Legacy interface
        void ToggleWorld() { m_worldMode = !m_worldMode; }
        void SetShadowsEnabled(bool enable) { m_enableShadows = enable && ShadowsAvailable(); }
        bool IsShadowsEnabled() const { return m_enableShadows; }
        bool ShadowsAvailable() const { return m_shadowDSV[0].Get() != nullptr && m_shadowSRV.Get() != nullptr; }
        void SetSunDirection(Vec3 d) { m_sun.dirToSun = Normalize(d); }
        void SetSunColor(Vec3 c) { m_sun.color = c; }
        void SetSunIntensity(float i) { m_sun.intensity = i; }
        void SetObject(const SceneObject& obj) { m_object = obj; }
        void SetWorld(World& w);
        // Call before modifying either instance vector in place, so pending
        // background cell reads finish before the source vectors are changed.
        // Rebinding a World with SetWorld also invalidates persistent GPU uploads.
        void MarkWorldInstancesDirty();
        void SetHeightField(HeightField& hf);
        void SetTerrainGrid(TerrainGrid& tg) { m_tg = &tg; CreateTerrainBuffers(); }
        void SetCullParams(const CullParams& c) { m_cull = c; }

        void SetHLODEnabled(bool enabled) { m_hlodEnabled = enabled; }
        bool HLODEnabled() const { return m_hlodEnabled; }
        void SetHLODStartDistancePadding(float padding) { m_hlodStartDistancePadding = (std::max)(0.0f, padding); }
        float HLODStartDistancePadding() const { return m_hlodStartDistancePadding; }

        void SetImportedInstancingEnabled(bool enabled) { m_importedInstancingEnabled = enabled; }
        bool ImportedInstancingEnabled() const { return m_importedInstancingEnabled; }
        // Controlled-variant toggles (benchmarks A-F). Defaults preserve the optimized path.
        void SetCLODEnabled(bool enabled) { m_clodEnabled = enabled; }
        bool CLODEnabled() const { return m_clodEnabled; }
        void SetCLODInstancedRootEnabled(bool enabled) { m_clodInstancedRootEnabled = enabled; }
        // Explicit LOD quality/performance profile (recorded in benchmark reports):
        // enterPx = coarsest-level acceptance error, stayPx = hysteresis exit error.
        // Defaults preserve the tuned 2.0/3.0px behavior; larger values trade LOD
        // fidelity for fewer triangles (never changed silently between runs).
        void SetCLODLodPixelError(float enterPx, float stayPx)
        {
            m_clodLodEnterPx = std::clamp(enterPx, 0.25f, 32.0f);
            m_clodLodStayPx = (std::max)(m_clodLodEnterPx, std::clamp(stayPx, 0.25f, 48.0f));
        }
        float CLODLodEnterPx() const { return m_clodLodEnterPx; }
        float CLODLodStayPx() const { return m_clodLodStayPx; }
        // Far-field impostor threshold (projected object height in pixels): below it,
        // the root cut is drawn directly regardless of SSE bounds (Chlorophyll-style
        // distance impostors). 0 disables. Recorded in benchmark reports.
        void SetCLODRootImpostorPx(float px) { m_clodRootImpostorPx = std::clamp(px, 0.0f, 512.0f); }
        float CLODRootImpostorPx() const { return m_clodRootImpostorPx; }
        bool CLODInstancedRootEnabled() const { return m_clodInstancedRootEnabled; }
        void SetShadowLODEnabled(bool enabled) { m_shadowLodEnabled = enabled; }
        // Explicit shadow profile (representative vs extreme): cascade split distances
        // (meters, ascending, each >= previous) + cascade-1 LOD world-error bound.
        void SetShadowCascadeDistances(float d0, float d1, float d2)
        {
            m_shadowCascadeDists[0] = std::clamp(d0, 1.0f, 100000.0f);
            m_shadowCascadeDists[1] = (std::max)(m_shadowCascadeDists[0], std::clamp(d1, 1.0f, 100000.0f));
            m_shadowCascadeDists[2] = (std::max)(m_shadowCascadeDists[1], std::clamp(d2, 1.0f, 100000.0f));
        }
        void SetShadowCascade1MaxWorldError(float meters) { m_shadowCascade1MaxWorldError = std::clamp(meters, 0.01f, 100.0f); }
        float ShadowCascadeDist(int i) const { return (i >= 0 && i < 3) ? m_shadowCascadeDists[i] : 0.0f; }
        float ShadowCascade1MaxWorldError() const { return m_shadowCascade1MaxWorldError; }
        // Cascade-1 shadow projected-size root routing (texels): casters whose
        // world height projects below this many cascade-1 texels take the root
        // cut directly (hysteresis x1.4), bypassing the loose world-error bound
        // that never selects oak root. 0 = off (error bound only). Recorded.
        void SetShadowCascade1RootTexels(float texels) { m_shadowCascade1RootTexels = std::clamp(texels, 0.0f, 4096.0f); }
        float ShadowCascade1RootTexels() const { return m_shadowCascade1RootTexels; }
        // Shadow sampling sweep knobs (recorded in reports): depth bias scale
        // (multiplies per-cascade 0.0001*(i+1) NDC biases) and PCF tap radius
        // in texels for the 3x3 kernel (tap count constant). Defaults 1.0.
        void SetShadowBiasScale(float scale) { m_shadowBiasScale = std::clamp(scale, 0.0f, 32.0f); }
        float ShadowBiasScale() const { return m_shadowBiasScale; }
        void SetShadowPcfRadius(float texels) { m_shadowPcfRadius = std::clamp(texels, 0.0f, 8.0f); }
        float ShadowPcfRadius() const { return m_shadowPcfRadius; }
        // Coarse-cut (level-solid) derivative scale: <1 keeps finer mips on huge
        // triangles. 1.0 = unscaled (pre-knob behavior). Recorded in reports.
        void SetLevelSolidMipScale(float scale) { m_levelSolidMipScale = std::clamp(scale, 0.05f, 1.0f); }
        float LevelSolidMipScale() const { return m_levelSolidMipScale; }
        // Display grade + sky clouds (Chlorophyll-look preset; neutral defaults).
        void SetDisplayGrade(float saturation, float contrast, float cloudAmount)
        {
            m_gradeSaturation = std::clamp(saturation, 0.0f, 3.0f);
            m_gradeContrast = std::clamp(contrast, 0.25f, 3.0f);
            m_cloudAmount = std::clamp(cloudAmount, 0.0f, 1.0f);
        }
        float GradeSaturation() const { return m_gradeSaturation; }
        float GradeContrast() const { return m_gradeContrast; }
        float CloudAmount() const { return m_cloudAmount; }
        bool CoarseDarken() const { return m_coarseDarken; }
        float CutoffScale() const { return m_cutoffScale; }
        // Far-tree billboard impostors (0 = off, default). Experimental:
        // measured -17..-36% GPU but sprite silhouettes read artificial.
        void SetImpostorPx(float px) { m_impostorPx = std::clamp(px, 0.0f, 512.0f); }
        float ImpostorPx() const { return m_impostorPx; }
        // Small-prop distance fade: props with world height <6m are culled
        // when they project below this many pixels (kills coarse-cut speckles).
        void SetPropFadePx(float px) { m_propFadePx = std::clamp(px, 0.0f, 64.0f); }
        float PropFadePx() const { return m_propFadePx; }
        // Chlorophyll-look preset (video-reference package): saturated grade,
        // deep sky, procedural clouds, dark coarse-canopy tint, denser leaves.
        void SetChloroLook(bool on)
        {
            if (on)
            {
                SetDisplayGrade(1.22f, 1.04f, 1.0f); // was 1.35/1.08: distant slate props popped cyan against darkened ground
                m_skyZenith = Vec3(0.08f, 0.30f, 0.75f);
                m_skyHorizon = Vec3(0.42f, 0.60f, 0.84f);
                m_coarseDarken = true;
                m_cutoffScale = 0.45f;
                SetCLODRootImpostorPx(64.0f); // root geometry <64px: -78% GPU vs 20px (probe), look preserved; 48px = quality-max escape via env
                SetShadowCascadeDistances(40.0f, 110.0f, 240.0f); // casc2 trim: 0.0% pixel diff A/B, shadow -20-30%
                SetImpostorPx(0.0f); // billboard impostors implemented but OFF: sprite silhouettes read artificial vs root geometry (measured); enable via --impostor-px
                SetGpuCullMode(2); // GPU LOD+cull verdict (idle window): CPU -43%, pixels identical, GPU unchanged
                SetPropFadePx(8.0f); // cull <6m props under 8 projected px (coarse-cut speckle fix)
            }
            else
            {
                SetDisplayGrade(1.0f, 1.0f, 0.0f);
                m_skyZenith = Vec3(0.30f, 0.52f, 0.92f);
                m_skyHorizon = Vec3(0.74f, 0.84f, 0.95f);
                m_coarseDarken = false;
                m_cutoffScale = 1.0f;
                SetCLODRootImpostorPx(32.0f);
                SetShadowCascadeDistances(40.0f, 120.0f, 300.0f);
                SetImpostorPx(0.0f);
                SetGpuCullMode(0);
                SetPropFadePx(0.0f);
            }
        }
        bool ShadowLODEnabled() const { return m_shadowLodEnabled; }
        void SetImportedInstanceMaxDistance(float d) { m_importedInstanceMaxDistance = (std::max)(0.0f, d); }
        float ImportedInstanceMaxDistance() const { return m_importedInstanceMaxDistance; }
        // Spatial-grid prefilter (M02.W02). Default on: candidates are a
        // conservative superset and all per-object culling is unchanged, so
        // disabling is only needed for controlled A/B measurement.
        void SetSceneGridEnabled(bool enabled) { m_sceneGridEnabled = enabled; }
        bool SceneGridEnabled() const { return m_sceneGridEnabled; }
        void SetObjectMeshCacheEnabled(bool enabled) { m_objectMeshCacheEnabled = enabled; }
        bool ObjectMeshCacheEnabled() const { return m_objectMeshCacheEnabled; }
        void SetRebaseCacheEnabled(bool enabled) { m_rebaseCacheEnabled = enabled; }
        bool RebaseCacheEnabled() const { return m_rebaseCacheEnabled; }
        // Track D phase 3b/3c: GPU compute culling for scene instancing (opt-in).
        // Mode 0=off, 1=3b (CPU LOD + GPU cull), 2=3c (GPU LOD + GPU cull).
        void SetGpuCullEnabled(bool enabled) { m_gpuCullMode = enabled ? 1 : 0; }
        void SetGpuCullMode(int mode) { m_gpuCullMode = std::clamp(mode, 0, 2); }
        bool GpuCullEnabled() const { return m_gpuCullMode > 0; }
        int GpuCullMode() const { return m_gpuCullMode; }
        bool GpuCullAvailable() const { return m_gpuCullAvailable; }
        bool GpuCull3CAvailable() const { return m_gpuCull3CAvailable; }

        ID3D11Device* Device() const { return m_dev.Get(); }
        ID3D11DeviceContext* Context() const { return m_ctx.Get(); }
        void SetWaterEnabled(bool enabled) { m_waterDisabled = !enabled; }
        bool IsWaterEnabled() const { return !m_waterDisabled; }
        ID3D11Texture2D* ColorTarget() const { return m_color.Get(); }
        // Matches the texture shown by the editor after tone mapping.
        ID3D11Texture2D* DisplayColorTarget() const
        {
            return m_postColor ? m_postColor.Get() : m_color.Get();
        }
        ID3D11Texture2D* DepthTarget() const { return m_depth.Get(); }

        RenderStats& Stats() { return m_stats; }
        uint32_t ImportedMeshCount() const
        {
            return static_cast<uint32_t>((std::min<size_t>)(m_importedMeshes.size(),
                (std::numeric_limits<uint32_t>::max)()));
        }
        uint64_t ImportedMeshGpuBytes() const
        {
            uint64_t total = 0;
            auto addBufferBytes = [&](const ComPtr<ID3D11Buffer>& buffer)
            {
                if (!buffer) return;
                D3D11_BUFFER_DESC desc{};
                buffer->GetDesc(&desc);
                total += static_cast<uint64_t>(desc.ByteWidth);
            };
            for (const auto& entry : m_importedMeshes)
            {
                const CLODMesh& mesh = entry.second;
                addBufferBytes(mesh.vertexBuffer);
                addBufferBytes(mesh.indexBuffer);
                addBufferBytes(mesh.sourceVertexBuffer);
                addBufferBytes(mesh.sourceIndexBuffer);
            }
            return total;
        }

        // Diagnostics for the GPU instance-culling path (synchronous readbacks).
        bool ReadInstanceCullDrawArgs(DrawArgsIndirect& out) const;
        bool ReadInstanceCullVisibleCount(uint32_t& out) const;

    private:
        struct CLODMesh
        {
            ComPtr<ID3D11Buffer> vertexBuffer;
            ComPtr<ID3D11Buffer> indexBuffer;
            ComPtr<ID3D11Buffer> sourceVertexBuffer;
            ComPtr<ID3D11Buffer> sourceIndexBuffer;
            UINT sourceIndexCount = 0;
            clod::CLODHierarchyBuildResult hierarchy;
            MeshProcessingStats processingStats{};
            std::string sourcePath;
            uint32_t sourceTriangleCount = 0;
            Vec3 localBoundsMin = Vec3(-0.5f, -0.5f, -0.5f);
            Vec3 localBoundsMax = Vec3(0.5f, 0.5f, 0.5f);
            bool hasLocalBounds = false;
            bool clodCacheHit = false;
            bool clodCacheSaved = false;
            std::string clodCacheStatus;
            // Cached IsReady() result (computed once at upload). IsReady() itself walks
            // every cluster/index for validation -- calling it per object per frame
            // measured ~2.4ms per large mesh instance. Hot paths read this flag.
            bool hierarchyReady = false;
            // Uniform-depth level cuts for instanced CLOD: levelCutClusters[L] is the
            // fixed cluster set partitioning the mesh at depth L (level 0 = root alone,
            // last level = all leaves = source detail). Same cut for every object of
            // this mesh, so one (level, material) batch draws each cluster instanced
            // across all objects instead of per-object selection + per-cluster draws.
            std::vector<std::vector<uint32_t>> levelCutClusters;
            std::vector<float> levelCutMaxError;
            std::vector<uint64_t> levelCutTriangles;

            bool IsReady() const
            {
                return vertexBuffer.Get() != nullptr &&
                    indexBuffer.Get() != nullptr &&
                    hierarchy.parentClusterCount > 0 && hierarchy.IsValid();
            }
        };

        struct CLODObjectSelectionState
        {
            clod::CLODSelectionState selectorState;
            std::vector<clod::VisibleCluster> visibleScratch;
            uint64_t lastUsedFrame = 0;
            uint32_t lastHierarchyClusterCount = 0;
            uint32_t lastHierarchyChildrenCount = 0;
            uint32_t lastRootIndex = clod::MeshCluster::InvalidIndex();
            bool instancedRootActive = false; // hysteresis state for instanced root-cluster routing
            int32_t instancedLevel = -1;    // hysteresis state for instanced level-cut routing (-1 = per-object)
            bool shadowCascade1Root = false; // hysteresis for cascade-1 shadow projected root routing
            bool impostorActive = false;    // hysteresis for billboard impostor routing

            void Reset()
            {
                selectorState.Reset();
                visibleScratch.clear();
                lastUsedFrame = 0;
                lastHierarchyClusterCount = 0;
                lastHierarchyChildrenCount = 0;
                lastRootIndex = clod::MeshCluster::InvalidIndex();
                shadowCascade1Root = false;
                impostorActive = false;
            }

            size_t ApproxBytes() const
            {
                size_t bytes = sizeof(*this);
                bytes += selectorState.nodeState.capacity();
                bytes += selectorState.prevNodeState.capacity();
                bytes += selectorState.transitionRemain.capacity();
                bytes += selectorState.transitionDir.capacity();
                bytes += selectorState.transitionTotal.capacity();
                bytes += visibleScratch.capacity() * sizeof(clod::VisibleCluster);
                return bytes;
            }
        };

        struct GpuCullReadback
        {
            ComPtr<ID3D11Buffer> staging;
            ComPtr<ID3D11Query> query;
            UINT sourceCount = 0;
            UINT candidateCount = 0;
            uint64_t frame = 0;
            uint64_t worldEpoch = 0;
            bool pending = false;
        };

        struct GpuCullSnapshot
        {
            UINT sourceCount = 0;
            UINT candidateCount = 0;
            UINT visibleCount = 0;
            uint64_t frame = 0;
            bool valid = false;
        };

        struct GpuTimingReadback
        {
            ComPtr<ID3D11Query> disjoint;
            ComPtr<ID3D11Query> start;
            ComPtr<ID3D11Query> end;
            ComPtr<ID3D11Query> shadowStart;
            ComPtr<ID3D11Query> shadowEnd;
            ComPtr<ID3D11Query> cascadeStart[3];
            ComPtr<ID3D11Query> cascadeEnd[3];
            ComPtr<ID3D11Query> terrainStart;
            ComPtr<ID3D11Query> terrainEnd;
            ComPtr<ID3D11Query> sceneStart;
            ComPtr<ID3D11Query> sceneEnd;
            ComPtr<ID3D11Query> postStart;
            ComPtr<ID3D11Query> postEnd;
            uint64_t frame = 0;
            bool pending = false;
        };

        struct GpuCullInputBuffer
        {
            ComPtr<ID3D11Buffer> buffer;
            ComPtr<ID3D11ShaderResourceView> srv;
            ComPtr<ID3D11Query> lastUseFence;
            UINT capacity = 0;
            const Instance* sourceData = nullptr;
            size_t sourceCount = 0;
            bool uploaded = false;
            bool everUsed = false;
            bool lastUseFenceIssued = false;
        };

        struct GpuCullInput
        {
            std::array<GpuCullInputBuffer, 2> buffers = {};
            UINT activeBuffer = 0;
        };

        struct GpuCullCandidateInput
        {
            ComPtr<ID3D11Buffer> buffer;
            ComPtr<ID3D11ShaderResourceView> srv;
            UINT capacity = 0;
        };

        struct GpuCullResidencyBuild
        {
            InstanceSet data;
            std::vector<uint8_t> residentCellMask;
            std::vector<uint8_t> targetCellMask;
            const Instance* sourceData = nullptr;
            size_t sourceCount = 0;
            uint64_t worldGeneration = 0;
            int64_t centerCellX = 0;
            int64_t centerCellZ = 0;
            double maxDistance = 0.0;
            double cellWidth = 0.0;
            std::string error;
        };

        struct GpuCullResidency
        {
            InstanceSet data;
            std::vector<uint8_t> residentCellMask;
            std::vector<uint8_t> targetCellMask;
            std::future<GpuCullResidencyBuild> pendingBuild;
            GpuCullResidencyBuild uploadBuild;
            uint64_t uploadOffsetBytes = 0;
            bool buildPending = false;
            bool uploadPending = false;
            std::shared_ptr<std::atomic<uint64_t>> inFlightCpuBytes =
                std::make_shared<std::atomic<uint64_t>>(0);
            uint32_t pendingCellCount = 0;
            const Instance* sourceData = nullptr;
            size_t sourceCount = 0;
            uint64_t worldGeneration = 0;
            int64_t centerCellX = 0;
            int64_t centerCellZ = 0;
            double maxDistance = 0.0;
            double cellWidth = 0.0;
            bool valid = false;
        };

        enum class TextureSemantic : uint8_t
        {
            ColorSRGB = 0, // albedo/emissive
            DataLinear = 1 // normal/roughness/metallic/ao/masks/utility
        };

        struct TextureLoadJob
        {
            int textureId = -1;
            std::string path;
            TextureSemantic semantic = TextureSemantic::ColorSRGB;
            uint32_t requestedMipMin = 0; // 0 = finest
            bool upgradeOnly = false;     // upload finer mip(s) into existing texture
        };

        enum class TextureState : uint8_t
        {
            Fallback,
            Pending,
            Resident,
            Evicted,
            Failed
        };

        struct TextureLoadResult
        {
            int textureId = -1;
            ComPtr<ID3D11Texture2D> texture;
            ComPtr<ID3D11ShaderResourceView> srv;
            ComPtr<ID3D11CommandList> uploadCommands;
            uint64_t byteEstimate = 0;       // resident GPU bytes represented by this upload/result
            uint64_t decodedBytes = 0;       // CPU bytes held by decoded mips in this result (for accounting)
            uint32_t width = 0;              // full/source width
            uint32_t height = 0;             // full/source height
            uint32_t mipLevels = 0;          // resident mip levels in uploaded resource
            uint32_t fullMipLevels = 0;      // total source mip levels
            uint32_t residentMipMin = 0;     // 0 finest
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            TextureSemantic semantic = TextureSemantic::ColorSRGB;
            std::string path;
            std::string error;
            bool upgradeOnly = false;
            std::shared_ptr<DecodedTextureCPU> decodedCpu; // optional: kept for progressive upgrades
        };

        struct TextureRecordMeta
        {
            TextureState state = TextureState::Fallback;
            TextureSemantic semantic = TextureSemantic::ColorSRGB;
            uint64_t bytes = 0;
            uint64_t lastUsedFrame = 0;
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t mipLevels = 0;
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            std::string path;
        };

        struct MaterialTextureSet
        {
            int albedo = 0;
            int normal = 0;
            int roughness = 0;
            int metallic = 0;
            int ao = 0;
            int emissive = 0;
            int opacity = 0;

            bool operator==(const MaterialTextureSet& o) const
            {
                return albedo == o.albedo && normal == o.normal && roughness == o.roughness &&
                    metallic == o.metallic && ao == o.ao && emissive == o.emissive && opacity == o.opacity;
            }
        };

        struct MaterialTextureSetHash
        {
            size_t operator()(const MaterialTextureSet& m) const
            {
                size_t h = 1469598103934665603ull;
                auto mix = [&](int v) { h ^= static_cast<size_t>(static_cast<uint32_t>(v)) + 0x9e3779b9ull + (h << 6) + (h >> 2); };
                mix(m.albedo); mix(m.normal); mix(m.roughness); mix(m.metallic); mix(m.ao); mix(m.emissive); mix(m.opacity);
                return h;
            }
        };

        struct PBRMaterialRecord
        {
            std::string key;
            MaterialTextureSet textures{};
            float roughnessFactor = 1.0f;
            float metallicFactor = 0.0f;
            float aoStrength = 1.0f;
            float normalScale = 1.0f;
            float emissiveFactor = 0.0f;
            uint32_t flags = 0; // bit0 normal bit1 roughness bit2 metallic bit3 ao bit4 emissive bit5 opacity
        };

        struct TerrainChunkInstance
        {
            uint32_t chunkIndex = 0;
        };
        static_assert(sizeof(TerrainChunkInstance) == sizeof(uint32_t),
            "Terrain chunk instance stream must remain compact");

        void CreateShadowResources();
        void DestroyShadowResources();
        void CreateTerrainBuffers();
        bool EnsureTerrainChunkInstanceCapacity(size_t requiredCount);
        bool CreateHeightFieldTexture(const HeightField& hf);
        void UpdateHeightGpuResidency();
        void CreateMeshBuffers();
        bool CreateWorldInstanceMeshes();
        bool CreateCLODMesh(int prim, const std::vector<float>& vertices,
            const std::vector<uint32_t>& indices);
        bool BuildSourceMeshWithoutCLOD(CLODMesh& mesh,
            const std::vector<float>& vertices, const std::vector<uint32_t>& indices);
        bool BuildCLODMesh(CLODMesh& mesh, const std::vector<float>& vertices,
            const std::vector<uint32_t>& indices, bool keepSourceGeometry);
        static std::string CLODCachePathForSource(const std::string& sourcePath);
        static uint64_t CLODHashString64(const std::string& s);
        static bool SaveCLODCacheFile(const std::string& cachePath, const std::string& sourcePath,
            uint64_t sourceSize, uint64_t sourceWriteTime, const PreparedImportedMesh& prepared, std::string& reason);
        static bool LoadCLODCacheFile(const std::string& cachePath, const std::string& sourcePath,
            uint64_t sourceSize, uint64_t sourceWriteTime, PreparedImportedMesh& out, std::string& reason);
        bool UploadPreparedToCLODMesh(PreparedImportedMesh&& prepared, const std::string& sourcePath, CLODMesh& destination);
        static void ComputeCLODLevelCuts(const clod::ClusterHierarchy& hierarchy, CLODMesh& mesh);
        bool RenderCLODMesh(CLODMesh& mesh, const View& cam, const Mat4& world,
            const Frustum& worldFrustum, uint64_t selectionKey);
        CLODObjectSelectionState& GetCLODSelectionState(uint64_t key);
        void PruneCLODSelectionStates(uint64_t frameIndex);
        size_t ApproxCLODSelectionStateBytes() const;
        void ResetCLODFrameStats();
        bool EnsureGpuCullInputCapacity(GpuCullInputBuffer& input, UINT requiredCount);
        bool EnsureGpuCullCandidateCapacity(GpuCullCandidateInput& input, UINT requiredCount);
        bool EnsureTreeCullCapacity(UINT requiredCount);
        void StartTextureWorker();
        void StopTextureWorker();
        void TextureWorkerMain();
        void ProcessTextureCompletions();
        void RequestTextureReload(int textureId);
        bool LoadTextureIntoSlot(int textureId, const std::string& path, TextureSemantic semantic);
        void RecordTexturePeakMemory(uint64_t incomingBytes);
        void RefreshRenderTargetMemoryStats();
        bool MakeTextureRoom(uint64_t bytes, int protectedTextureId);
        void EvictTexture(int textureId);
        void RefreshTextureBudgetStats();
        bool CanAdmitTextureUpload(uint64_t bytes) const;
        void TouchTexture(int textureId, float priorityScore);
        void NoteTextureVisible(int textureId, float priorityScore, uint64_t requestedBytesEstimate = 0);
        void NoteMaterialVisible(int materialId, float priorityScore);
        bool DowngradeTextureToMips(int textureId, uint32_t newMipMin);
        uint32_t ChooseResidentMipMinForTexture(int textureId, uint32_t fullMipLevels, uint32_t width, uint32_t height) const;
        uint64_t EstimateResidentMipBytes(int /*textureId*/, const DecodedTextureCPU& decoded, uint32_t mipMin) const;
        bool QueueTextureLoadJob(int textureId, const std::string& path, TextureSemantic semantic, uint32_t requestedMipMin, bool upgradeOnly);
        void MaybeScheduleTextureMipUpgrade(int textureId);
        void ProcessTextureMipUpgradeBudget();
        int LoadTextureInternal(const char* path, TextureSemantic semantic);
        int ResolveMaterialId(const MaterialTextureSet& textures,
            float roughnessFactor, float metallicFactor, float aoStrength,
            float normalScale, float emissiveFactor, std::string& outKey);
        bool CreateGpuCullReadbacks();
        bool CreateGpuTimingQueries();
        void BeginGpuTiming();
        void MarkGpuTimingTimestamp(ID3D11Query* timestamp);
        void EndGpuTiming();
        void PollGpuTimingReadbacks();
        void QueueGpuCullReadback(UINT species, UINT sourceCount, UINT candidateCount);
        void PollGpuCullReadbacks();
        void RefreshGpuCullStats();
        void RefreshGpuCullingBufferMemoryStats();
        void RefreshWorldStreamingStats();
        void UpdateHeightTilePrefetch(const View& camera, const CullResult* visibleTerrain);
        bool SetTreeCullInstanceCount(UINT candidateCount, UINT sourceCount, UINT species, UINT lodIndex,
            float minDistance, float maxDistance, float totalMaxDistance, bool useCandidateIndices);
        bool RenderGpuCulledInstancesLOD(UINT species, UINT lodIndex, float minDistance, float maxDistance,
            float totalMaxDistance, UINT sourceCount, GpuCullInputBuffer& input);
        bool RenderGpuCulledInstancesLODInternal(UINT species, UINT lodIndex, float minDistance, float maxDistance,
            float totalMaxDistance, UINT sourceCount, GpuCullInputBuffer& input,
            GpuCullCandidateInput* candidateInput, UINT candidateCount, bool useCandidateIndices);
        void GetSpeciesLodBand(UINT species, UINT lodIndex, float& minDistance, float& maxDistance) const;
        bool BuildGpuCullResidency(const InstanceSet& instanceSet, UINT species,
            const Vec3& cameraPosition, const Vec3& cameraForward, float maxDistance);
        void WaitForGpuCullResidencyBuilds();
        void RenderGpuCulledInstances(const InstanceSet& instanceSet,
            const std::vector<uint32_t>* visibleCellLods, UINT lodCount, UINT species,
            const Vec3& cameraPosition, const Vec3& cameraForward, float maxDistance);
        void RenderGpuCulledInstancesForCells(const InstanceSet& instanceSet, UINT species,
            const std::vector<uint32_t>& cellIndices, const Vec3& cameraPosition,
            const Vec3& cameraForward, float maxDistance);
        struct HLODGpuProxy;
        void InvalidateHLODProxyState();
        void EnsureHLODCacheInitialized();
        void TouchHLODProxyFrame(HLODGpuProxy& proxy);
        bool UploadHLODProxyToGpu(const HLODCellProxyBuildResult& build, HLODGpuProxy& outProxy, std::string& error);
        void EvictHLODGpuProxies(uint64_t protectedBytes = 0);
        void ProcessHLODCompletedBuilds();
        bool ResolveHLODWorldPosition(const WorldPosition& cellOrigin, const WorldPosition& cameraWorld, Vec3& outLocal) const;
        bool ShouldUseHLODForCell(const CullResult& cullResult, uint32_t cellIndex,
            const WorldCellMetadata& metadata, const HLODCellProxyBuildResult& proxy,
            float distToCell, float hlodStartDistance) const;
        void RenderWorldHLODCells(const CullResult& cullResult,
            const View& cam, const WorldPosition& cameraWorld, const Frustum& frustum,
            const std::vector<uint32_t>& selectedCells);

        // Imported-mesh instancing (scene/object path)
        bool EnsureImportedInstanceCapacity(UINT requiredCount);
        bool EnsureShadowInstanceCapacity(UINT requiredCount);
        void ResetImportedInstancingFrameStats();
        bool BuildImportedInstanceForObject(const SceneObject& object, uint32_t objectIndex,
            const View& cam, const Frustum& sceneFrustum, ImportedInstanceGPU& out,
            ImportedMeshBatchKey& outKey, uint32_t& outIndexCount, ImportedInstanceFallbackReason& reason);
        // Key/level selection half of BuildImportedInstanceForObject (mesh find,
        // bounds derivation, CLOD hysteresis selection). Used by the CPU path
        // above and by GPU-cull slot assignment (which skips the CPU cull).
        struct ImportedInstanceSelection
        {
            ImportedMeshBatchKey key;
            uint32_t indexCount = 0;
            bool levelSolid = false;
            bool impostor = false; // billboard batch (key.clodLevel == -2)
            Vec3 localMin = Vec3(-0.5f, -0.5f, -0.5f), localMax = Vec3(0.5f, 0.5f, 0.5f);
            float opacity = 1.0f;
        };
        bool SelectImportedInstanceForObject(const SceneObject& object, uint32_t objectIndex,
            const View& cam, ImportedInstanceSelection& sel, ImportedInstanceFallbackReason& reason);
        const CLODMesh* ResolveObjectMesh(const SceneObject& object, int objectIndex) const
        {
            // Fast path: grid-built pointer cache, verified by source-path equality
            // (falls through to the map find whenever the cache is stale/absent,
            // so behavior is identical to a direct find in every case).
            if (m_objectMeshCacheEnabled && objectIndex >= 0 && static_cast<size_t>(objectIndex) < m_objectMeshCache.size())
            {
                const CLODMesh* cached = m_objectMeshCache[static_cast<size_t>(objectIndex)];
                if (cached && cached->sourcePath == object.meshAssetPath)
                    return cached;
            }
            if (object.meshAssetPath.empty())
                return nullptr;
            auto it = m_importedMeshes.find(object.meshAssetPath);
            return it == m_importedMeshes.end() ? nullptr : &it->second;
        }
        bool RenderImportedInstanceBatch(const ImportedMeshBatch& batch);
        bool EnsureOakImpostorSprite(const std::string& meshPath); // lazy sprite SRV load (sibling oak_impostor.png)
        static bool IsOakImpostorMesh(const std::string& meshPath) { return meshPath.find("german_oak") != std::string::npos; }
        void BindInstancedBatchMaterial(uint32_t materialId);
        // Track D phase 3b GPU culling
        bool EnsureGpuCullSource(const SceneObject* objects, int count, int mode);
        bool EnsureGpuCullResources(int sourceCount);
        struct GpuCullSlot;
        struct SceneEntryInfoGPU;
        bool SubmitGpuCullDraws(const std::vector<GpuCullSlot>& slots, const std::vector<SceneEntryInfoGPU>& entries,
            const std::vector<uint32_t>& slotIds, const View& cam, const Frustum& frustum, bool rebased, const double camAbsOff[3]);
        void ApplyGpuCullReadback();
        bool SubmitGpuCullDraws3C(const std::vector<uint32_t>& candidateMask, const View& cam,
            const Frustum& frustum, bool rebased, const double camAbsOff[3]);
        // Spatial-grid visibility prefilter (M02.W02). Mode 0: grid space is the
        // objects' baked world space (legacy/camera-local). Mode 1: absolute
        // world space (objects are rebased camera-relative per frame; queries
        // pass the negative camera absolute position as the offset).
        bool EnsureSceneGrid(const SceneObject* objects, int count, int mode);
        std::vector<int> QuerySceneGrid(const Frustum& frustum, const Vec3& camPos,
            double offsetX, double offsetY, double offsetZ,
            float maxDistOverride = -1.0f, bool writeStats = true);
        // Returns 0 on success; on failure a diagnostic code: 1 = mesh not loaded,
        // 2 = no local bounds known, 3 = non-finite/absurd AABB.
        int ComputeSceneGridObjectAABB(const SceneObject& obj, int mode,
            const double absCenter[3], Vec3& outMin, Vec3& outMax, bool applyMargin = true);
        static void SceneGridAbsCenter(const SceneObject& obj, int mode, double outAbs[3]);
        static uint64_t SceneGridWeakPathHash(const std::string& path);
        void UpdateFrameCB(const View& cam, Mode mode);
        void UpdateShadowCascadesCB(const View& cam);
        void SetShadowCascade(int cascade);
        void UpdateObjectCB();
        void RenderSky();
        void RenderGrid();
        void RenderWater();
        void RenderMesh(int prim);
        void RenderSourceMesh(const CLODMesh& mesh);
        void RenderMeshInstanced(int prim, int count);
        ID3D11ShaderResourceView* GetTextureSRV(int textureId) const;
        const PBRMaterialRecord& GetMaterialRecord(int materialId) const;
        static std::string MaterialSetKey(int albedo, int normal, int roughness, int metallic, int ao, int emissive, int opacity,
            float roughnessFactor, float metallicFactor, float aoStrength, float normalScale, float emissiveFactor);
        void BindMaterialForDraw(int materialId);
        void RenderTerrainLOD(const CullResult& cr, int lodIdx, int prim);
        void RenderInstanced(const std::vector<Instance>& instances);
        void RenderShadowPass(const SceneObject* objects, int count,
            const SceneObject* gridSourceObjects, int gridMode,
            double gridOffX, double gridOffY, double gridOffZ);
        void RenderWorldVegetationShadowPass(const View& cam);
        bool RenderWorldVegetationShadowSpecies(UINT species, float maxDistance, UINT sourceCount,
            GpuCullInputBuffer& input, int cascade);
        void CullInstances(const InstanceSet& instanceSet, const Vec4 frustumPlanes[6], const Vec3& camPos, float maxDist);
        void CullTerrainChunks(const World& w);
        void RenderTerrainWorld(const CullResult& cr);

        ComPtr<ID3D11Device>           m_dev;
        ComPtr<ID3D11DeviceContext>      m_ctx;
        ComPtr<IDXGISwapChain1>       m_swap;
        ComPtr<ID3D11Texture2D>        m_color;
        ComPtr<ID3D11Texture2D>        m_depth;
        ComPtr<ID3D11RenderTargetView> m_colorRTV;
        ComPtr<ID3D11DepthStencilView> m_depthDSV;
        ComPtr<ID3D11Texture2D>        m_postColor;
        ComPtr<ID3D11RenderTargetView> m_postColorRTV;
        ComPtr<ID3D11ShaderResourceView> m_postColorSRV;
        ComPtr<ID3D11Texture2D> m_water;
        ComPtr<ID3D11RenderTargetView> m_waterRTV;
        ComPtr<ID3D11ShaderResourceView> m_waterSRV;
        ComPtr<ID3D11DepthStencilState> m_depthReverseZ;
        ComPtr<ID3D11DepthStencilState> m_depthReadOnly;
        ComPtr<ID3D11DepthStencilState> m_depthDisabled;
        ComPtr<ID3D11BlendState>        m_alphaBlend;
        ComPtr<ID3D11ShaderResourceView> m_colorSRV;

        ComPtr<ID3D11VertexShader>    m_vsSky, m_vsGrid, m_vsWater, m_vsObject, m_vsObjectInst, m_vsInst, m_vsTerrain, m_vsShadow, m_vsShadowInst, m_vsInstShadow, m_vsPost;
        ComPtr<ID3D11PixelShader>     m_psSky, m_psGrid, m_psWater, m_psObject, m_psObjectInst, m_psTerrain, m_psShadow, m_psPost;
        ComPtr<ID3D11InputLayout>   m_ilMesh;     // For ObjIn: pos(3) + nrm(3) + col(3) + uv(2) = 44 bytes
        ComPtr<ID3D11InputLayout>   m_ilShadow;   // Shadow depth shader consumes position only
        ComPtr<ID3D11InputLayout>   m_ilShadowInst; // + per-instance world/cutoff stream (batched casters)
        ComPtr<ID3D11InputLayout>   m_ilObjectInst; // ObjIn + ImportedInstanceGPU per-instance stream
        ComPtr<ID3D11VertexShader>  m_vsBillboard;
        ComPtr<ID3D11PixelShader>   m_psBillboard;
        ComPtr<ID3D11InputLayout>   m_ilBillboard;
        ID3D11ShaderResourceView*   m_impostorSRV = nullptr; // borrowed from texture cache
        bool m_impostorSpriteTried = false;
        int m_impostorTexId = -1;
        ComPtr<ID3D11InputLayout>   m_ilInst;     // For InstIn: 36B vertex + 32B instance = 68B total stride
        ComPtr<ID3D11InputLayout>   m_ilTerrain;  // For TerrIn: pos(3) + chunk(2) = 20 bytes
        ComPtr<ID3D11Buffer>          m_frameCB;
        ComPtr<ID3D11Buffer>          m_objectCB;
        ComPtr<ID3D11Buffer>          m_instanceBuf;

        ComPtr<ID3D11Texture2D>       m_shadowMap;
        ComPtr<ID3D11DepthStencilView> m_shadowDSV[3];
        ComPtr<ID3D11ShaderResourceView> m_shadowSRV;
        ComPtr<ID3D11Buffer>          m_shadowCascadeCB;
        ShadowCascadesCB              m_shadowCascadeData = {};
        ComPtr<ID3D11RasterizerState>  m_rsNoCull;
        ComPtr<ID3D11SamplerState>     m_samLinear;
        ComPtr<ID3D11SamplerState>     m_samShadow;

        ComPtr<ID3D11Buffer>          m_gridVB;
        UINT                          m_gridVBSize = 0;

        ComPtr<ID3D11Buffer>          m_terrainVB;
        ComPtr<ID3D11Buffer>          m_terrainIB[4];
        ComPtr<ID3D11Buffer>          m_terrainChunkInstanceVB;
        UINT                          m_terrainChunkInstanceCapacity = 0;
        std::vector<TerrainChunkInstance> m_terrainChunkInstanceScratch;
        ComPtr<ID3D11Texture2D>       m_heightMap;
        ComPtr<ID3D11ShaderResourceView> m_heightSRV;
        ComPtr<ID3D11Texture2D>       m_heightTileMap;
        ComPtr<ID3D11ShaderResourceView> m_heightTileSRV;
        ComPtr<ID3D11Buffer>          m_heightTilesCB;
        struct HeightGpuTile
        {
            int tileX = -1;
            int tileZ = -1;
            uint64_t lastUse = 0;
            bool valid = false;
        };
        std::array<HeightGpuTile, 8>  m_heightGpuTiles = {};
        std::vector<WorldHeightBackingFile::TileRequest> m_heightPrefetchRequests;
        std::vector<uint64_t>         m_heightVisibleTileKeys;
        int                           m_heightOverviewSize = 0;
        uint64_t                      m_heightGpuClock = 0;
        uint64_t                      m_heightGpuTileUploads = 0;
        uint64_t                      m_heightGpuTileUploadBytes = 0;
        uint64_t                      m_heightGpuTileEvictions = 0;
        static constexpr uint64_t     kHeightGpuBudgetBytes = 1024ull * 1024ull;
        static constexpr uint64_t     kTerrainChunkGpuBudgetBytes = 8ull * 1024ull * 1024ull;
        static constexpr uint64_t     kHeightGpuTileUploadBudgetBytesPerFrame = 64ull * 1024ull;
        static constexpr int          kHeightGpuOverviewMaxDimension = 512;
        static constexpr uint64_t     kHeightGpuTileArrayBytes = 8ull *
            WorldHeightBackingFile::kSamplesPerTile * sizeof(uint16_t);
        static_assert(static_cast<uint64_t>(kHeightGpuOverviewMaxDimension) *
            kHeightGpuOverviewMaxDimension * sizeof(uint16_t) + kHeightGpuTileArrayBytes <=
            kHeightGpuBudgetBytes, "GPU height fallback and tile array must fit their budget");

        ComPtr<ID3D11Buffer>          m_meshVB[PRIM_COUNT];
        ComPtr<ID3D11Buffer>          m_meshIB[PRIM_COUNT];
        UINT                          m_meshVtxCount[PRIM_COUNT] = {};
        UINT                          m_meshIdxCount[PRIM_COUNT] = {};
        static constexpr UINT kTreeLodCount = 3;
        static constexpr UINT kRockLodCount = 2;
        struct WorldMeshLod
        {
            ComPtr<ID3D11Buffer> vb;
            ComPtr<ID3D11Buffer> ib;
            UINT indexCount = 0;
        };
        std::array<std::array<WorldMeshLod, 3>, 2> m_worldInstanceLods = {}; // [species][lod]
        std::array<UINT, 2> m_worldInstanceLodCount = { kTreeLodCount, kRockLodCount };
        std::array<CLODMesh, PRIM_COUNT> m_clodMeshes = {};
        std::unordered_map<std::string, CLODMesh> m_importedMeshes;
        std::unordered_map<uint64_t, CLODObjectSelectionState> m_clodSelectionStates;
        std::vector<uint64_t> m_clodSelectionPruneScratch;
        std::vector<uint32_t> m_clodFrameLodLevelsScratch;
        uint64_t m_clodSelectionFrame = 0;
        std::unordered_set<std::string> m_failedMeshAssets;

        ComPtr<ID3D11ComputeShader>   m_csTreeCull;
        ComPtr<ID3D11ComputeShader>   m_csTreeWriteDrawArgs;

        // Tree culling buffers
        ComPtr<ID3D11Buffer>          m_treeCullParamsCB;
        TreeCullParamsCB              m_treeCullParams = {};
        std::array<GpuCullInput, 2>   m_gpuCullInputs = {};
        std::array<GpuCullCandidateInput, 2> m_gpuCullCandidateInputs = {};
        std::array<std::vector<UINT>, 2> m_gpuCullCandidateScratch = {};
        std::array<GpuCullResidency, 2> m_gpuCullResidency = {};
        ComPtr<ID3D11Buffer>          m_visibleTrees;
        ComPtr<ID3D11UnorderedAccessView> m_visibleTreesUAV;
        ComPtr<ID3D11Buffer>          m_treeDrawArgs;
        ComPtr<ID3D11UnorderedAccessView> m_treeDrawArgsUAV;
        ComPtr<ID3D11Buffer>          m_treeCounters;
        ComPtr<ID3D11UnorderedAccessView> m_treeCountersUAV;
        ComPtr<ID3D11ShaderResourceView>  m_treeCountersSRV;
        UINT                          m_treeCullCapacity = 0;

        // Instance culling buffers (CSInstanceCull/CSWriteDrawArgs path)
        ComPtr<ID3D11ComputeShader>   m_csInstanceCull;
        // Track D phase 3b scene GPU culling (optional; see TRACK_D_PHASE3_DESIGN.md)
        ComPtr<ID3D11ComputeShader>   m_csSceneCullCount;
        ComPtr<ID3D11ComputeShader>   m_csScenePrefix;
        ComPtr<ID3D11ComputeShader>   m_csSceneScatter;
        ComPtr<ID3D11ComputeShader>   m_csSceneWriteArgs;
        bool m_gpuCullAvailable = false;
        ComPtr<ID3D11ComputeShader>   m_csWriteDrawArgs;
        ComPtr<ID3D11Buffer>          m_cullParamsCB;
        ComPtr<ID3D11Buffer>          m_allInstancesGPUBuffer;
        ComPtr<ID3D11ShaderResourceView> m_allInstancesGPUSRV;
        ComPtr<ID3D11Buffer>          m_visibleInstancesGPUBuffer;
        ComPtr<ID3D11UnorderedAccessView> m_visibleInstancesGPUUAV;
        UINT                          m_visibleInstanceCount = 0;
        ComPtr<ID3D11Buffer>          m_drawArgsIndirectBuffer;
        ComPtr<ID3D11UnorderedAccessView> m_drawArgsIndirectUAV;
        ComPtr<ID3D11Buffer>          m_instanceCountersBuffer;
        ComPtr<ID3D11UnorderedAccessView> m_instanceCountersUAV;
        ComPtr<ID3D11ShaderResourceView>  m_instanceCountersSRV;
        UINT                          m_instanceCullCapacity = 0;
        static constexpr size_t       kGpuCullReadbackSlots = 3;
        static constexpr uint32_t     kTreeGpuResidentInstanceLimit = 524288;
        static constexpr uint32_t     kRockGpuResidentInstanceLimit = 262144;
        static constexpr uint32_t     kMaxInstances = 65536;
        static constexpr uint64_t     kWorldCpuResidencyBudgetBytes = 64ull * 1024ull * 1024ull;
        static constexpr uint64_t     kFixedWorldCpuCacheBudgetBytes =
            static_cast<uint64_t>(WorldHeightBackingFile::kCacheTileCount) *
                WorldHeightBackingFile::kSamplesPerTile * sizeof(uint16_t) +
            WorldCellMetadataBacking::kDefaultCacheBudgetBytes;
        static constexpr uint64_t     kCpuWorldCellResidentBudgetBytes =
            kWorldCpuResidencyBudgetBytes - kFixedWorldCpuCacheBudgetBytes;
        static constexpr uint64_t     kGpuInstanceUploadBudgetBytesPerFrame = 4ull * 1024ull * 1024ull;
        static constexpr uint64_t     kGpuInstanceUploadBudgetBytesPerSpeciesPerFrame =
            kGpuInstanceUploadBudgetBytesPerFrame / 2;
        // A generation is at most 24 MiB (16 MiB trees + 8 MiB rocks) + 4 MiB instances.
        // The renderer-owned current and replacement buffers therefore fit under
        // 64 MiB while D3D11 retires resources referenced by queued commands.
        static_assert(2ull * (static_cast<uint64_t>(kTreeGpuResidentInstanceLimit) +
            kRockGpuResidentInstanceLimit) * sizeof(InstanceGPU) +
            2 * kMaxInstances * sizeof(InstanceGPU) <=
            kGpuInstanceSourceBufferBudgetBytes,
            "GPU instance residency must fit within its two-generation memory budget");
        static_assert((static_cast<uint64_t>(kTreeGpuResidentInstanceLimit) +
            kRockGpuResidentInstanceLimit + kTreeGpuResidentInstanceLimit) * sizeof(Instance) <=
            kCpuWorldCellResidentBudgetBytes,
            "One CPU replacement cell set must fit beside the active resident set");
        std::array<std::array<GpuCullReadback, kGpuCullReadbackSlots>, 2> m_gpuCullReadbacks = {};
        std::array<GpuCullSnapshot, 2> m_gpuCullSnapshots = {};
        std::array<size_t, 2>         m_nextGpuCullReadback = {};
        static constexpr size_t       kGpuTimingReadbackSlots = 4;
        std::array<GpuTimingReadback, kGpuTimingReadbackSlots> m_gpuTimingReadbacks = {};
        size_t                        m_nextGpuTimingReadback = 0;
        int                           m_activeGpuTimingSlot = -1;
        uint64_t                      m_lastGpuTimingSampleFrame = 0;
        uint64_t                      m_renderFrame = 0;
        uint64_t                      m_worldGeneration = 0;
        uint64_t                      m_worldCellLoads = 0;
        uint64_t                      m_worldCellEvictions = 0;
        uint64_t                      m_gpuSourceUploadBytesThisFrame = 0;
        std::array<uint64_t, 2>       m_gpuSourceUploadBytesBySpeciesThisFrame = {};

        SceneLight                    m_sun;
        SceneObject                   m_object;
        World* m_world = nullptr;
        HeightField* m_hf = nullptr;
        TerrainGrid* m_tg = nullptr;
        CullParams                    m_cull;
        int                           m_heightPrefetchTileX = -1;
        int                           m_heightPrefetchTileZ = -1;
        int                           m_heightPrefetchDirection = -1;

        // --------------------------------------------------------------------
        // Stage 4 HLOD (renderer-side, conservative first integration)
        // --------------------------------------------------------------------
        struct HLODProxyDrawPart
        {
            uint32_t indexOffset = 0;
            uint32_t indexCount = 0;
        };
        struct HLODGpuProxy
        {
            ComPtr<ID3D11Buffer> vb;
            ComPtr<ID3D11Buffer> ib;
            UINT indexCount = 0;
            uint32_t vertexCount = 0;
            uint64_t gpuBytes = 0;
            uint64_t lastUseFrame = 0;
            WorldPosition cellOrigin;
            HLODAABB localBounds{};
            HLODCellProxyStats stats{};
            bool hasOrigin = false;
            bool empty = false;
        };

        static uint64_t ApproxHLODProxyGpuBytes(const HLODGpuProxy& proxy)
        {
            if (proxy.gpuBytes != 0) return proxy.gpuBytes;
            return static_cast<uint64_t>(proxy.vertexCount) * sizeof(MeshVertex)
                + static_cast<uint64_t>(proxy.indexCount) * sizeof(uint32_t);
        }
        struct HLODPendingUpload
        {
            uint32_t cellIndex = (std::numeric_limits<uint32_t>::max)();
            uint64_t builtWorldGeneration = 0;
            HLODCellProxyBuildResult build;
        };
        struct HLODFrameStats
        {
            uint32_t visibleCandidates = 0;
            uint32_t requests = 0;
            uint32_t pendingBuilds = 0;
            uint32_t readyProxies = 0;
            uint32_t buildFailures = 0;
            uint32_t renderedCells = 0;
            uint32_t renderedBatches = 0;
            uint32_t renderedDrawCalls = 0;
            uint64_t renderedTriangles = 0;
            uint32_t fallbackMissing = 0;
            uint32_t fallbackNotReady = 0;
            uint32_t coverageRejected = 0;
            uint32_t emptyCells = 0;
            uint64_t cpuCacheBytes = 0;
            uint64_t cpuCacheBudgetBytes = 0;
            uint64_t cpuCacheEvictions = 0;
            uint64_t cpuCacheBuilds = 0;
            uint64_t gpuBytes = 0;
            uint64_t gpuBudgetBytes = 0;
            uint64_t gpuEvictions = 0;
            uint32_t gpuResident = 0;
            float selectCpuMs = 0.0f;
            float uploadCpuMs = 0.0f;
            uint64_t uploadBytesThisFrame = 0;
        };
        struct HLODSelectionScratch
        {
            std::vector<uint8_t> selectedMask; // by cell index
            std::vector<uint32_t> selectedCells;
            std::vector<uint8_t> treeCoveredMask;
            std::vector<uint8_t> rockCoveredMask;
            std::vector<uint32_t> coveredCells;
            std::vector<uint32_t> srcTreeCells;
            std::vector<uint32_t> srcRockCells;
        };

        WorldHLODProxyCache m_hlodCache;
        std::unordered_map<uint32_t, HLODGpuProxy> m_hlodGpu;
        std::unordered_map<uint32_t, HLODPendingUpload> m_hlodPendingUploads;
        HLODSelectionScratch m_hlodSelection;
        std::vector<HLODProxyDrawPart> m_hlodDrawPartsScratch;
        bool m_hlodEnabled = false;
        bool m_hlodCacheInitialized = false;
        uint64_t m_hlodLastWorldGeneration = 0;
        bool m_hlodHadCoveredCellsLastFrame = false;
        uint64_t m_hlodGpuBytes = 0;
        uint64_t m_hlodGpuBudgetBytes = 96ull * 1024ull * 1024ull;
        uint64_t m_hlodCpuBudgetBytes = 32ull * 1024ull * 1024ull;
        uint64_t m_hlodUploadBytesThisFrame = 0;
        uint64_t m_hlodUploadBytesTotal = 0;
        uint64_t m_hlodGpuEvictions = 0;
        static constexpr uint64_t kHLODUploadBudgetBytesPerFrame = 2ull * 1024ull * 1024ull;
        static constexpr uint32_t kHLODMaxUploadsPerFrame = 2;
        // Conservative first-slice policy: HLOD only far outside existing tree/rock LOD.
        float m_hlodStartDistancePadding = 256.0f;
        uint32_t m_hlodMaxRequestsPerFrame = 8;

        // --------------------------------------------------------------------
        // Imported-mesh instancing (scene/object path)
        // --------------------------------------------------------------------
        bool m_importedInstancingEnabled = true;
        bool m_clodEnabled = true;
        bool m_clodInstancedRootEnabled = true;
        float m_clodLodEnterPx = 2.0f;
        float m_clodLodStayPx = 3.0f;
        float m_clodRootImpostorPx = 32.0f; // projected-height threshold for root-cut impostor routing
        bool m_shadowLodEnabled = true;
        float m_shadowCascadeTexelWorld[3] = {}; // world texel size per cascade (set in UpdateShadowCascadesCB)
        float m_shadowCascadeDists[3] = { 40.0f, 120.0f, 300.0f }; // explicit profile (recorded in reports)
        float m_shadowCascade1MaxWorldError = 1.0f; // meters; cascade-1 shadow LOD bound
        float m_shadowCascade1RootTexels = 256.0f; // texels; cascade-1 projected root routing (0 = off). Default 256: measured zero pixel diff at probe framing, casc1 tris -92%
        float m_shadowBiasScale = 1.0f; // multiplies per-cascade depth biases (sweep knob)
        float m_shadowPcfRadius = 1.0f; // PCF 3x3 tap radius in texels (sweep knob)
        float m_levelSolidMipScale = 1.0f; // derivative scale for level-solid batches (1 = unscaled)
        float m_gradeSaturation = 1.0f; // display grade saturation (1 neutral)
        float m_gradeContrast = 1.0f;   // display grade contrast (1 neutral)
        float m_cloudAmount = 0.0f;     // procedural sky clouds (0 off)
        bool m_coarseDarken = false;    // dark-green tint for coarse foliage texels
        float m_cutoffScale = 1.0f;     // alpha cutoff multiplier (<1 denser leaves)
        float m_impostorPx = 0.0f;      // billboard impostor threshold (0 off)
        float m_propFadePx = 0.0f;      // small-prop projected fade threshold (0 off)
        Vec3 m_skyZenith = Vec3(0.30f, 0.52f, 0.92f);
        Vec3 m_skyHorizon = Vec3(0.74f, 0.84f, 0.95f);
        float m_importedInstanceMaxDistance = 0.0f; // 0 = no distance cull
        // Spatial grid (M02.W02): 64m XZ cells in grid space (see EnsureSceneGrid).
        // Objects whose AABB overlaps a cell are listed in that cell (duplicates
        // across cells deduped by visit stamp at query time); objects with
        // unknown/huge bounds go to the overflow list and are always tested.
        bool m_sceneGridEnabled = true;
        struct SceneGridCell { int32_t cx = 0, cz = 0; uint32_t begin = 0, count = 0; };
        const SceneObject* m_sceneGridSource = nullptr;
        int m_sceneGridCount = -1;
        int m_sceneGridMode = -1;
        std::vector<SceneGridCell> m_sceneGridCells;
        std::vector<uint32_t> m_sceneGridEntries;
        std::vector<uint32_t> m_sceneGridOverflow;
        std::vector<float> m_sceneGridWorldSnap;   // count*16 world matrices at build
        std::vector<double> m_sceneGridAbsSnap;    // count*3 grid-space centers at build
        std::vector<int32_t> m_sceneGridMeshSnap;  // count meshIndex at build
        std::vector<uint64_t> m_sceneGridPathSnap; // count weak mesh-path hashes at build
        std::vector<uint32_t> m_sceneGridVisit;    // dedup stamps, sized count
        std::vector<const CLODMesh*> m_objectMeshCache; // per-object resolved meshes (grid-built; path-verified at use)
        bool m_objectMeshCacheEnabled = true; // A/B knob: false = always map find (probe --mesh-cache)
        uint32_t m_sceneGridVisitFrame = 0;
        double m_sceneGridMinY = 0.0, m_sceneGridMaxY = 0.0; // grid-space global Y range
        uint32_t m_sceneGridRebuildCount = 0;
        uint32_t m_sceneGridOvNoMesh = 0, m_sceneGridOvNoBounds = 0;
        uint32_t m_sceneGridOvSpan = 0, m_sceneGridOvBadAabb = 0; // last-build overflow reasons
        uint64_t m_sceneGridMeshEpoch = 0; // imported-mesh epoch at last grid build
        uint32_t m_sceneGridFpFrame = 0;   // frame of last successful fingerprint (per-frame memo)
        // Rebasing cache (editor mode-1 path): rebased copies are a pure function
        // of (source array, camera WorldPosition, mesh epoch). When all match
        // last frame's fingerprint the copies are reused verbatim instead of
        // 11k SceneObject (incl. heap string) copies per frame.
        bool m_rebaseCacheEnabled = true;
        std::vector<SceneObject> m_rebasedCache;
        const SceneObject* m_rebasedSource = nullptr;
        int m_rebasedCount = -1;
        WorldPosition m_rebasedCamPos;
        uint64_t m_rebasedMeshEpoch = 0;
        std::vector<float> m_rebasedWorldSnap;   // count*16 source worlds at build
        std::vector<double> m_rebasedAbsSnap;    // count*3 source abs centers at build
        std::vector<int32_t> m_rebasedMeshSnap;  // count meshIndex at build
        std::vector<uint64_t> m_rebasedPathSnap; // count weak path hashes at build
        uint32_t m_rebasedCacheHits = 0;
        uint32_t m_rebasedCacheRebuilds = 0;
        uint64_t m_importedMeshEpoch = 0;  // bumped on every mesh insert (grid fingerprint)
        static constexpr uint64_t kImportedInstanceBufferBudgetBytes = 32ull * 1024ull * 1024ull;
        static constexpr uint32_t kImportedInstanceMaxCount = 262144u;
        ComPtr<ID3D11Buffer> m_importedInstanceBuffer;
        // Per-batch persistent instance buffers (Track D phase 3a): each batch
        // key owns a GPU instance buffer; uploads are skipped when the payload
        // is byte-identical to the last upload (world-space mode-0 instances
        // are static across frames; camera-relative mode-1 batches change and
        // simply re-upload). Stepping stone to GPU compute culling, which will
        // write these same buffers.
        struct CachedInstanceBuffer
        {
            ComPtr<ID3D11Buffer> buffer;
            UINT capacity = 0;
            std::vector<ImportedInstanceGPU> uploaded;
        };
        std::unordered_map<ImportedMeshBatchKey, CachedInstanceBuffer, ImportedMeshBatchKeyHash> m_instanceBatchBuffers;
        uint32_t m_instanceBatchCacheHits = 0;
        uint64_t m_instanceBatchCacheSavedBytes = 0;
        // Track D phase 3b GPU culling state (see TRACK_D_PHASE3_DESIGN.md).
        int m_gpuCullMode = 0;
        bool m_gpuCull3CAvailable = false;
        struct SceneLodCB
        {
            float tanHalfFov = 0.0f, viewportH = 0.0f, lodEnterPx = 2.0f, lodStayPx = 3.0f, rootImpostorPx = 32.0f, nearZ = 0.3f;
            uint32_t clodEnabled = 0, instancedRootEnabled = 0, comboCount = 0, pad0 = 0;
        };
        static_assert(sizeof(SceneLodCB) == 40, "SceneLodCB must match HLSL SceneLodParams (40B in 48B CB)");
        struct SceneSelInputGPU { Vec4 center; Vec4 p; uint32_t meshIdx = 0xFFFFFFFFu, matId = 0, pad0 = 0, pad1 = 0; };
        struct SceneMeshLodGPU { uint32_t errOffset = 0, levelCount = 0, valid = 0, pad0 = 0; };
        struct SceneComboGPU { uint32_t meshIdx = 0, levelOpt = 0, matId = 0, slotId = 0; };
        struct GpuCullCombo
        {
            uint32_t meshIdx = 0xFFFFFFFFu, levelOpt = 0, matId = 0;
            bool levelSolid = false, isLevel = false;
            uint32_t trisPerInstance = 0, sourceTrisPerInstance = 0, clusterCountAll = 0;
            uint32_t entryBegin = 0, entryCount = 0;
        };
        ComPtr<ID3D11ComputeShader> m_csSceneCullCount3C;
        ComPtr<ID3D11Buffer> m_gpuCullSelBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullSelSRV;
        ComPtr<ID3D11Buffer> m_gpuCullMeshTableBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullMeshTableSRV;
        ComPtr<ID3D11Buffer> m_gpuCullLevelErrBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullLevelErrSRV;
        ComPtr<ID3D11Buffer> m_gpuCullComboBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullComboSRV;
        ComPtr<ID3D11Buffer> m_gpuCullLodStateBuf;
        ComPtr<ID3D11UnorderedAccessView> m_gpuCullLodStateUAV;
        ComPtr<ID3D11Buffer> m_gpuCullLodCB;
        std::vector<const CLODMesh*> m_gpuCullMeshes3C;
        std::vector<int32_t> m_gpuCullMeshIdx;
        std::vector<GpuCullCombo> m_gpuCullCombos;
        std::vector<uint32_t> m_gpuCullMeshCandCounts; // per-mesh candidate counts (3c draw trim)
        uint32_t m_gpuCullEntryCount3C = 0;
        std::vector<float> m_gpuCullOpacitySnap;
        std::vector<uint64_t> m_gpuCullMiscSnap;
        bool m_gpuCull3CReady = false;
        struct SceneCullBoundsGPU { Vec3 mn; float pad0 = 0.0f; Vec3 mx; float pad1 = 0.0f; };
        struct SceneSlotInfoGPU { uint32_t levelSolid = 0, pad0 = 0, pad1 = 0, pad2 = 0; };
        struct SceneEntryInfoGPU { uint32_t slot = 0, indexCount = 0, startIndex = 0, baseVertex = 0; };
        struct SceneCullCB
        {
            Vec4 frustumPlanes[6];
            Vec4 camPosMaxDist;
            Vec4 camAbsOff;
            uint32_t instanceCount = 0, slotCount = 0, entryCount = 0, modeRebased = 0;
        };
        static_assert(sizeof(SceneCullBoundsGPU) == 32, "SceneCullBoundsGPU must match HLSL SceneCullBounds");
        static_assert(sizeof(SceneCullCB) == 144, "SceneCullCB must match HLSL SceneCullParams");
        struct GpuCullSlot
        {
            ImportedMeshBatchKey key;
            bool levelSolid = false;
            bool isLevel = false;
            uint32_t trisPerInstance = 0;
            uint32_t sourceTrisPerInstance = 0;
            uint32_t clusterCountAll = 0;
            uint32_t assigned = 0;
            uint32_t entryBegin = 0;
            uint32_t entryCount = 0;
        };
        ComPtr<ID3D11Buffer> m_gpuCullSourceBuf, m_gpuCullSourceUAVBuf;
        ComPtr<ID3D11UnorderedAccessView> m_gpuCullSourceUAV;
        ComPtr<ID3D11Buffer> m_gpuCullBoundsBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullBoundsSRV;
        ComPtr<ID3D11Buffer> m_gpuCullSlotIdsBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullSlotIdsSRV;
        ComPtr<ID3D11Buffer> m_gpuCullFlagBuf;
        ComPtr<ID3D11UnorderedAccessView> m_gpuCullFlagUAV;
        UINT m_gpuCullSourceCapacity = 0;
        const SceneObject* m_gpuCullSourcePtr = nullptr;
        int m_gpuCullSourceCount = -1, m_gpuCullSourceMode = -1;
        uint64_t m_gpuCullSourceEpoch = 0;
        std::vector<float> m_gpuCullWorldSnap;
        std::vector<double> m_gpuCullAbsSnap;
        std::vector<int32_t> m_gpuCullMeshSnap, m_gpuCullMatSnap;
        std::vector<uint64_t> m_gpuCullPathSnap;
        ComPtr<ID3D11Buffer> m_gpuCullCountsBuf;
        ComPtr<ID3D11UnorderedAccessView> m_gpuCullCountsUAV;
        ComPtr<ID3D11Buffer> m_gpuCullOutBuf;
        ComPtr<ID3D11UnorderedAccessView> m_gpuCullOutUAV;
        UINT m_gpuCullOutCapacity = 0;
        ComPtr<ID3D11Buffer> m_gpuCullArgsBuf;
        ComPtr<ID3D11UnorderedAccessView> m_gpuCullArgsUAV;
        UINT m_gpuCullArgsCapacity = 0;
        ComPtr<ID3D11Buffer> m_gpuCullSlotTableBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullSlotTableSRV;
        ComPtr<ID3D11Buffer> m_gpuCullEntryTableBuf;
        ComPtr<ID3D11ShaderResourceView> m_gpuCullEntryTableSRV;
        ComPtr<ID3D11Buffer> m_gpuCullCB;
        ComPtr<ID3D11Buffer> m_gpuCullStaging[16];
        int m_gpuCullStagingWrite = 0;
        bool m_gpuCullStagingPending[16] = {};
        struct GpuCullPrevSlotInfo { uint32_t trisPerInstance = 0, sourceTrisPerInstance = 0, clusterCountAll = 0; bool isLevel = false; };
        std::vector<GpuCullPrevSlotInfo> m_gpuCullPrevRing[16];
        uint32_t m_gpuCullFrameCount = 0;
        bool m_gpuCullResourcesReady = false;
        ComPtr<ID3D11Buffer> m_shadowInstanceBuffer;
        UINT m_shadowInstanceCapacity = 0;
        UINT m_importedInstanceCapacity = 0;
        uint64_t m_importedInstanceBufferBytes = 0;
        uint64_t m_importedInstanceReallocations = 0;
        std::vector<ImportedInstanceGPU> m_importedInstanceScratch;
        std::vector<ImportedInstanceGPU> m_importedInstanceUploadScratch;
        uint64_t m_importedInstanceUploadBytesThisFrame = 0;

        // New interface members
        std::string                   m_lastError;
        std::vector<ComPtr<ID3D11ShaderResourceView>> m_textures;
        std::vector<ComPtr<ID3D11Texture2D>>          m_textureResources;
        std::vector<std::string>      m_textureNames;
        std::vector<TextureState>     m_textureStates;
        std::vector<uint64_t>         m_textureBytes;         // resident GPU bytes (actual)
        std::vector<uint64_t>         m_textureSourceBytes;   // full source/decoded bytes (all mips)
        std::vector<uint64_t>         m_textureLastUsedFrame;
        std::vector<TextureSemantic>  m_textureSemantics;
        std::vector<uint32_t>         m_textureWidths;
        std::vector<uint32_t>         m_textureHeights;
        std::vector<uint32_t>         m_textureMipLevels;     // resident mip count
        std::vector<uint32_t>         m_textureFullMipLevels; // full source mip count
        std::vector<uint32_t>         m_textureResidentMipMin;// 0 = finest resident
        std::vector<uint32_t>         m_textureRequestedMipMin;// desired finest mip (0 = full)
        std::vector<uint32_t>         m_textureMaxDim;        // max(width,height)
        std::vector<DXGI_FORMAT>      m_textureFormats;
        std::vector<float>            m_texturePriorityScore; // residency priority (higher = keep longer)
        std::vector<uint8_t>          m_textureUpgradeQueued; // 1 if upgrade job queued/in-flight
        std::vector<std::shared_ptr<DecodedTextureCPU>> m_textureDecodedCpu; // retained for progressive upgrades (budgeted)

        std::unordered_map<std::string, int> m_texturePathIndices; // key = semantic|normalizedPath
        std::unordered_set<std::string> m_failedTexturePaths;      // key = semantic|normalizedPath
        std::mutex m_textureQueueMutex;
        std::condition_variable m_textureQueueCondition;
        std::deque<TextureLoadJob> m_textureJobs;
        std::deque<TextureLoadResult> m_textureCompleted;
        std::thread m_textureWorker;
        ComPtr<ID3D11DeviceContext> m_textureDeferredContext;
        bool m_textureWorkerStop = false;
        bool m_textureWorkerRunning = false;

        // PBR material records (runtime). materialId 0 = default white/fallback material.
        std::vector<PBRMaterialRecord> m_materials;
        std::unordered_map<std::string, int> m_materialLookup; // key -> id
        int m_terrainGroundMaterialId = 0;
        int m_terrainMaterialId = 0; // terrain material override (0 = no custom terrain material)
        uint64_t m_textureUploadBytesThisFrame = 0;
        uint64_t m_textureUploadBudgetBytesPerFrame = 64ull * 1024ull * 1024ull;
        uint64_t m_textureBudgetBytes = kTextureMemoryBudgetBytes;
        uint64_t m_textureDecodedCpuBudgetBytes = 512ull * 1024ull * 1024ull;
        uint64_t m_texturePendingUploadBudgetBytes = 256ull * 1024ull * 1024ull;
        uint64_t m_textureMaxTextureBytes = 128ull * 1024ull * 1024ull; // per-texture decoded/upload-estimate limit
        uint32_t m_textureMaxDimensionConfig = 4096;     // hard max texture dimension
        uint32_t m_textureMaxCacheEntries = 4096;        // hard cap on texture records
        uint32_t m_textureCoarseResidentMaxDim = 256;    // initial resident mip target (long edge)
        uint64_t m_textureDecodedCpuBudgetBytesConfig = 512ull * 1024ull * 1024ull; // retains a complete 4K terrain PBR set for progressive mips
        uint32_t m_textureMipUpgradeRequestsPerFrame = 16;
        bool     m_textureStreamingEnabled = true;
        bool     m_progressiveMipsEnabled = true;
        uint64_t m_textureBytesUploadedTotal = 0;
        uint64_t m_texturePendingUploadBytes = 0;
        uint64_t m_textureDecodedCpuBytes = 0;

        bool                          m_devInit = false;
        bool                          m_initCB = false;
        bool                          m_worldMode = false;
        bool                          m_worldVegetationEnabled = true;
        bool                          m_sceneObjectsInWorldMode = false;
        bool                          m_enableShadows = false;
        bool                          m_enableWater = false;
        bool                          m_waterDisabled = false; // Persistent override for benchmark/scenarios
        int                           m_texSize = 512;
        int                           m_shadowSize = 2048;
        int                           m_w = 0;
        int                           m_h = 0;
        static constexpr uint64_t     kTextureMemoryBudgetBytes = 512ull * 1024ull * 1024ull;
        RenderStats                   m_stats;
    };

    // =============================================================================
    //  Renderer implementation
    // ============================================================================

    // Helper for loading and compiling a shader from the embedded HLSL string
    static std::string g_lastShaderCompileError;
    static ComPtr<ID3DBlob> CompileShader(const char* name, const char* entry, const char* target)
    {
        ComPtr<ID3DBlob> blob, error;
        HRESULT hr = D3DCompile(kHlsl, strlen(kHlsl), "Renderer.h:kHlsl", nullptr, nullptr,
            entry, target, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &error);
        if (FAILED(hr))
        {
            g_lastShaderCompileError.clear();
            if (error)
            {
                const char* msg = static_cast<const char*>(error->GetBufferPointer());
                g_lastShaderCompileError = msg ? std::string(msg, msg + error->GetBufferSize()) : std::string();
                g_lastShaderCompileError = std::string(name) + " (" + entry + ", " + target + "): " + g_lastShaderCompileError;
                OutputDebugStringA(g_lastShaderCompileError.c_str());
            }
            else
            {
                char buf[256];
                sprintf_s(buf, "CompileShader failed: %s (hr=0x%08X)\n", name, static_cast<unsigned>(hr));
                g_lastShaderCompileError = buf;
                OutputDebugStringA(buf);
            }
        }
        return blob;
    }

    static bool CheckShaderCreation(HRESULT hr, const char* shaderName, std::string& lastError)
    {
        if (SUCCEEDED(hr))
            return true;

        char message[256] = {};
        sprintf_s(message, "Failed to create %s shader (HRESULT 0x%08X)", shaderName, static_cast<unsigned int>(hr));
        lastError = message;
        OutputDebugStringA((lastError + "\n").c_str());
        return false;
    }

    bool Renderer::Init(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        if (m_devInit) return true;

        m_dev = device;
        m_ctx = context;

        if (!m_dev || !m_ctx)
        {
            m_lastError = "Invalid device or context";
            OutputDebugStringA("Renderer::Init: Invalid device or context\n");
            return false;
        }

        if (m_dev->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
        {
            char message[160] = {};
            sprintf_s(message, "Renderer requires Direct3D feature level 11.0; device provides 0x%X",
                static_cast<unsigned int>(m_dev->GetFeatureLevel()));
            m_lastError = message;
            OutputDebugStringA((m_lastError + "\n").c_str());
            return false;
        }

        // The editor reports its Scene viewport size after the first UI frame.
        // Keep the renderer's initial target and viewport dimensions valid before
        // that first resize arrives.
        if (m_w <= 0) m_w = 1920;
        if (m_h <= 0) m_h = 1080;

        // Log init start
        OutputDebugStringA("Renderer::Init started\n");

        // Fallback dimensions: the editor owns its swap chain; use defaults when dims are zero.
        // The renderer creates its own off-screen viewport resources below.

        // Create render target view for the viewport texture (not swap chain)
        D3D11_TEXTURE2D_DESC texDesc = {};
        texDesc.Width = m_w > 0 ? m_w : 1920;
        texDesc.Height = m_h > 0 ? m_h : 1080;
        texDesc.MipLevels = 1;
        texDesc.ArraySize = 1;
        texDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        texDesc.SampleDesc.Count = 1;
        texDesc.Usage = D3D11_USAGE_DEFAULT;
        texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = m_dev->CreateTexture2D(&texDesc, nullptr, &m_color);
        if (FAILED(hr)) { m_lastError = "Failed to create color texture: " + std::to_string(hr); OutputDebugStringA(("Renderer::Init: Failed to create color texture: " + std::to_string(hr) + "\n").c_str()); return false; }
        hr = m_dev->CreateRenderTargetView(m_color.Get(), nullptr, &m_colorRTV);
        if (FAILED(hr)) { m_lastError = "Failed to create render target view: " + std::to_string(hr); OutputDebugStringA(("Renderer::Init: Failed to create render target view: " + std::to_string(hr) + "\n").c_str()); return false; }

        // Create SRV for the viewport texture
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0;
        srvDesc.Texture2D.MipLevels = 1;
        hr = m_dev->CreateShaderResourceView(m_color.Get(), &srvDesc, &m_colorSRV);
        if (FAILED(hr)) { m_lastError = "Failed to create shader resource view: " + std::to_string(hr); OutputDebugStringA(("Renderer::Init: Failed to create shader resource view: " + std::to_string(hr) + "\n").c_str()); return false; }

        hr = m_dev->CreateTexture2D(&texDesc, nullptr, &m_postColor);
        if (FAILED(hr)) { m_lastError = "Failed to create post-process color texture: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        hr = m_dev->CreateRenderTargetView(m_postColor.Get(), nullptr, &m_postColorRTV);
        if (FAILED(hr)) { m_lastError = "Failed to create post-process render target: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        hr = m_dev->CreateShaderResourceView(m_postColor.Get(), &srvDesc, &m_postColorSRV);
        if (FAILED(hr)) { m_lastError = "Failed to create post-process shader resource: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }

        // Create water render target for screen-space reflections
        hr = m_dev->CreateTexture2D(&texDesc, nullptr, &m_water);
        if (FAILED(hr)) { m_lastError = "Failed to create water texture: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        hr = m_dev->CreateRenderTargetView(m_water.Get(), nullptr, &m_waterRTV);
        if (FAILED(hr)) { m_lastError = "Failed to create water RTV: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        hr = m_dev->CreateShaderResourceView(m_water.Get(), &srvDesc, &m_waterSRV);
        if (FAILED(hr)) { m_lastError = "Failed to create water SRV: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }

        OutputDebugStringA("Renderer::Init: Render target created\n");

        // Depth buffer (typeless RGBA8 + D32)
        D3D11_TEXTURE2D_DESC dtDesc = {};
        dtDesc.Width = m_w > 0 ? m_w : 1920;
        dtDesc.Height = m_h > 0 ? m_h : 1080;
        dtDesc.MipLevels = 1;
        dtDesc.ArraySize = 1;
        dtDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dtDesc.SampleDesc.Count = 1;
        dtDesc.Usage = D3D11_USAGE_DEFAULT;
        dtDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> depth;
        hr = m_dev->CreateTexture2D(&dtDesc, nullptr, &depth);
        if (FAILED(hr)) { m_lastError = "Failed to create depth texture: " + std::to_string(hr); OutputDebugStringA(("Renderer::Init: Failed to create depth texture: " + std::to_string(hr) + "\n").c_str()); return false; }
        depth.As(&m_depth);
        hr = m_dev->CreateDepthStencilView(depth.Get(), nullptr, &m_depthDSV);
        if (FAILED(hr)) { m_lastError = "Failed to create depth stencil view: " + std::to_string(hr); OutputDebugStringA(("Renderer::Init: Failed to create depth stencil view: " + std::to_string(hr) + "\n").c_str()); return false; }

        // The camera projection and depth clear both use reverse-Z (near=1, far=0).
        // D3D11's default LESS comparison rejects the sky at depth 0 and all
        // ordinary reverse-Z scene fragments, leaving only the clear color.
        D3D11_DEPTH_STENCIL_DESC depthStateDesc = {};
        depthStateDesc.DepthEnable = TRUE;
        depthStateDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        depthStateDesc.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        hr = m_dev->CreateDepthStencilState(&depthStateDesc, &m_depthReverseZ);
        if (FAILED(hr)) { m_lastError = "Failed to create reverse-Z depth state: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        depthStateDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        hr = m_dev->CreateDepthStencilState(&depthStateDesc, &m_depthReadOnly);
        if (FAILED(hr)) { m_lastError = "Failed to create read-only reverse-Z depth state: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        depthStateDesc.DepthEnable = FALSE;
        depthStateDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        depthStateDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
        hr = m_dev->CreateDepthStencilState(&depthStateDesc, &m_depthDisabled);
        if (FAILED(hr)) { m_lastError = "Failed to create depth-disabled state: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }

        D3D11_BLEND_DESC alphaBlendDesc = {};
        alphaBlendDesc.RenderTarget[0].BlendEnable = TRUE;
        alphaBlendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        alphaBlendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        alphaBlendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        alphaBlendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        alphaBlendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        alphaBlendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        alphaBlendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        hr = m_dev->CreateBlendState(&alphaBlendDesc, &m_alphaBlend);
        if (FAILED(hr)) { m_lastError = "Failed to create alpha blend state: " + std::to_string(hr); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        OutputDebugStringA("Renderer::Init: Depth buffer created\n");

        // Compile shaders
        auto vsSkyBlob = CompileShader("VSSky", "VSSky", "vs_5_0");
        auto psSkyBlob = CompileShader("PSSky", "PSSky", "ps_5_0");
        if (!vsSkyBlob || !psSkyBlob) {
            m_lastError = "Failed to compile sky shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600);
            if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600);
            OutputDebugStringA((m_lastError + "\n").c_str());
            return false;
        }
        hr = m_dev->CreateVertexShader(vsSkyBlob->GetBufferPointer(), vsSkyBlob->GetBufferSize(), nullptr, &m_vsSky);
        if (!CheckShaderCreation(hr, "sky vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psSkyBlob->GetBufferPointer(), psSkyBlob->GetBufferSize(), nullptr, &m_psSky);
        if (!CheckShaderCreation(hr, "sky pixel", m_lastError)) return false;

        OutputDebugStringA("Renderer::Init: Sky shaders compiled\n");

        auto vsGridBlob = CompileShader("VSGrid", "VSGrid", "vs_5_0");
        auto psGridBlob = CompileShader("PSGrid", "PSGrid", "ps_5_0");
        if (!vsGridBlob || !psGridBlob) { m_lastError = "Failed to compile grid shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); OutputDebugStringA("Renderer::Init: Failed to compile grid shaders\n"); return false; }
        hr = m_dev->CreateVertexShader(vsGridBlob->GetBufferPointer(), vsGridBlob->GetBufferSize(), nullptr, &m_vsGrid);
        if (!CheckShaderCreation(hr, "grid vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psGridBlob->GetBufferPointer(), psGridBlob->GetBufferSize(), nullptr, &m_psGrid);
        if (!CheckShaderCreation(hr, "grid pixel", m_lastError)) return false;

        OutputDebugStringA("Renderer::Init: Grid shaders compiled\n");

        auto vsWaterBlob = CompileShader("VSWater", "VSWater", "vs_5_0");
        auto psWaterBlob = CompileShader("PSWater", "PSWater", "ps_5_0");
        if (!vsWaterBlob || !psWaterBlob) { m_lastError = "Failed to compile water shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); OutputDebugStringA("Renderer::Init: Failed to compile water shaders\n"); return false; }
        hr = m_dev->CreateVertexShader(vsWaterBlob->GetBufferPointer(), vsWaterBlob->GetBufferSize(), nullptr, &m_vsWater);
        if (!CheckShaderCreation(hr, "water vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psWaterBlob->GetBufferPointer(), psWaterBlob->GetBufferSize(), nullptr, &m_psWater);
        if (!CheckShaderCreation(hr, "water pixel", m_lastError)) return false;

        OutputDebugStringA("Renderer::Init: Water shaders compiled\n");

        auto vsMeshBlob = CompileShader("VSObject", "VSObject", "vs_5_0");
        auto vsObjectInstBlob = CompileShader("VSObjectInstancedOut", "VSObjectInstancedOut", "vs_5_0");
        auto psObjectInstBlob = CompileShader("PSMeshInstanced", "PSMeshInstanced", "ps_5_0");
        auto vsInstBlob = CompileShader("VSMeshInst", "VSMeshInst", "vs_5_0");
        auto psMeshBlob = CompileShader("PSMesh", "PSMesh", "ps_5_0");
        if (!vsMeshBlob || !vsObjectInstBlob || !psObjectInstBlob || !vsInstBlob || !psMeshBlob) { m_lastError = "Failed to compile mesh shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); OutputDebugStringA("Renderer::Init: Failed to compile mesh shaders\n"); return false; }
        hr = m_dev->CreateVertexShader(vsMeshBlob->GetBufferPointer(), vsMeshBlob->GetBufferSize(), nullptr, &m_vsObject);
        if (!CheckShaderCreation(hr, "mesh vertex", m_lastError)) return false;
        hr = m_dev->CreateVertexShader(vsObjectInstBlob->GetBufferPointer(), vsObjectInstBlob->GetBufferSize(), nullptr, &m_vsObjectInst);
        if (!CheckShaderCreation(hr, "imported instanced mesh vertex", m_lastError)) return false;
        hr = m_dev->CreateVertexShader(vsInstBlob->GetBufferPointer(), vsInstBlob->GetBufferSize(), nullptr, &m_vsInst);
        if (!CheckShaderCreation(hr, "instanced mesh vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psMeshBlob->GetBufferPointer(), psMeshBlob->GetBufferSize(), nullptr, &m_psObject);
        if (!CheckShaderCreation(hr, "mesh pixel", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psObjectInstBlob->GetBufferPointer(), psObjectInstBlob->GetBufferSize(), nullptr, &m_psObjectInst);
        if (!CheckShaderCreation(hr, "imported instanced mesh pixel", m_lastError)) return false;

        // Billboard impostor shaders (non-fatal: path falls back to root geometry).
        {
            auto vsBbBlob = CompileShader("VSBillboard", "VSBillboard", "vs_5_0");
            auto psBbBlob = CompileShader("PSBillboard", "PSBillboard", "ps_5_0");
            if (vsBbBlob && psBbBlob)
            {
                if (SUCCEEDED(m_dev->CreateVertexShader(vsBbBlob->GetBufferPointer(), vsBbBlob->GetBufferSize(), nullptr, &m_vsBillboard)) &&
                    SUCCEEDED(m_dev->CreatePixelShader(psBbBlob->GetBufferPointer(), psBbBlob->GetBufferSize(), nullptr, &m_psBillboard)))
                {
                    D3D11_INPUT_ELEMENT_DESC bbLayout[] = {
                        { "IWORLD",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0,   D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                        { "IWORLD",  1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                        { "IWORLD",  2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                        { "IWORLD",  3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                        { "ICOLOR",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 128, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                        { "IPARAMS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 144, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                    };
                    if (FAILED(m_dev->CreateInputLayout(bbLayout, 6, vsBbBlob->GetBufferPointer(), vsBbBlob->GetBufferSize(), &m_ilBillboard)))
                        m_ilBillboard.Reset();
                }
            }
            if (!m_vsBillboard || !m_psBillboard || !m_ilBillboard)
            {
                OutputDebugStringA("Renderer::Init: billboard shaders unavailable (impostors disabled)\n");
                m_vsBillboard.Reset(); m_psBillboard.Reset(); m_ilBillboard.Reset();
            }
        }

        OutputDebugStringA("Renderer::Init: Mesh shaders compiled\n");

        auto vsTerrainBlob = CompileShader("VSTerrain", "VSTerrain", "vs_5_0");
        auto psTerrainBlob = CompileShader("PSTerrain", "PSTerrain", "ps_5_0");
        if (!vsTerrainBlob || !psTerrainBlob) { m_lastError = "Failed to compile terrain shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); OutputDebugStringA("Renderer::Init: Failed to compile terrain shaders\n"); return false; }
        hr = m_dev->CreateVertexShader(vsTerrainBlob->GetBufferPointer(), vsTerrainBlob->GetBufferSize(), nullptr, &m_vsTerrain);
        if (!CheckShaderCreation(hr, "terrain vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psTerrainBlob->GetBufferPointer(), psTerrainBlob->GetBufferSize(), nullptr, &m_psTerrain);
        if (!CheckShaderCreation(hr, "terrain pixel", m_lastError)) return false;

        OutputDebugStringA("Renderer::Init: Terrain shaders compiled\n");

        auto vsPostBlob = CompileShader("VSPost", "VSPost", "vs_5_0");
        auto psPostBlob = CompileShader("PSPost", "PSPost", "ps_5_0");
        if (!vsPostBlob || !psPostBlob) { m_lastError = "Failed to compile viewport post-process shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); OutputDebugStringA((m_lastError + "\n").c_str()); return false; }
        hr = m_dev->CreateVertexShader(vsPostBlob->GetBufferPointer(), vsPostBlob->GetBufferSize(), nullptr, &m_vsPost);
        if (!CheckShaderCreation(hr, "post-process vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psPostBlob->GetBufferPointer(), psPostBlob->GetBufferSize(), nullptr, &m_psPost);
        if (!CheckShaderCreation(hr, "post-process pixel", m_lastError)) return false;

        auto vsShadowBlob = CompileShader("VSShadow", "VSShadow", "vs_5_0");
        auto psShadowBlob = CompileShader("PSShadow", "PSShadow", "ps_5_0");
        auto vsInstShadowBlob = CompileShader("VSInstShadow", "VSInstShadow", "vs_5_0");
        auto vsShadowInstBlob = CompileShader("VSShadowInst", "VSShadowInst", "vs_5_0");
        if (!vsShadowBlob || !psShadowBlob || !vsInstShadowBlob || !vsShadowInstBlob) { m_lastError = "Failed to compile shadow shaders"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); OutputDebugStringA("Renderer::Init: Failed to compile shadow shaders\n"); return false; }
        hr = m_dev->CreateVertexShader(vsShadowBlob->GetBufferPointer(), vsShadowBlob->GetBufferSize(), nullptr, &m_vsShadow);
        if (!CheckShaderCreation(hr, "shadow vertex", m_lastError)) return false;
        hr = m_dev->CreateVertexShader(vsInstShadowBlob->GetBufferPointer(), vsInstShadowBlob->GetBufferSize(), nullptr, &m_vsInstShadow);
        if (!CheckShaderCreation(hr, "instanced shadow vertex", m_lastError)) return false;
        hr = m_dev->CreatePixelShader(psShadowBlob->GetBufferPointer(), psShadowBlob->GetBufferSize(), nullptr, &m_psShadow);
        if (!CheckShaderCreation(hr, "shadow pixel", m_lastError)) return false;
        hr = m_dev->CreateVertexShader(vsShadowInstBlob->GetBufferPointer(), vsShadowInstBlob->GetBufferSize(), nullptr, &m_vsShadowInst);
        if (!CheckShaderCreation(hr, "instanced shadow vertex", m_lastError)) return false;

        OutputDebugStringA("Renderer::Init: Shadow shaders compiled\n");

        // Create input layouts
        // ObjIn: pos(3) + nrm(3) + col(3) + uv(2) = 48 bytes
        D3D11_INPUT_ELEMENT_DESC meshLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        hr = m_dev->CreateInputLayout(meshLayout, 4, vsMeshBlob->GetBufferPointer(), vsMeshBlob->GetBufferSize(), &m_ilMesh);
        if (FAILED(hr)) { m_lastError = "Failed to create mesh input layout: " + std::to_string(hr); return false; }

        // Cutout shadows use the same UVs and alpha test as the color pass.
        D3D11_INPUT_ELEMENT_DESC shadowLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        hr = m_dev->CreateInputLayout(shadowLayout, 2,
            vsShadowBlob->GetBufferPointer(), vsShadowBlob->GetBufferSize(), &m_ilShadow);
        if (FAILED(hr)) { m_lastError = "Failed to create shadow input layout: " + std::to_string(hr); return false; }

        // Batched caster layout: stream 0 = mesh verts, stream 1 = ShadowInstanceGPU.
        D3D11_INPUT_ELEMENT_DESC shadowInstLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,      0, 36, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "IWORLD",   0, DXGI_FORMAT_R32G32B32A32_FLOAT,1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 0 },
            { "IWORLD",   1, DXGI_FORMAT_R32G32B32A32_FLOAT,1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 0 },
            { "IWORLD",   2, DXGI_FORMAT_R32G32B32A32_FLOAT,1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 0 },
            { "IWORLD",   3, DXGI_FORMAT_R32G32B32A32_FLOAT,1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 0 },
            { "ICUT",     0, DXGI_FORMAT_R32_FLOAT,         1, 64, D3D11_INPUT_PER_INSTANCE_DATA, 0 },
        };
        hr = m_dev->CreateInputLayout(shadowInstLayout, 7,
            vsShadowInstBlob->GetBufferPointer(), vsShadowInstBlob->GetBufferSize(), &m_ilShadowInst);
        if (FAILED(hr)) { m_lastError = "Failed to create instanced shadow input layout: " + std::to_string(hr); return false; }

        // Two-struct signature: InstVtx on stream 0 (per-vertex), InstAttr on
        // stream 1 (per-instance). Fxc places each struct param on its own
        // stream; a single 8-field struct flattens entirely to stream 0 and can
        // never match a stream-1 layout. Instance buffer is 32B InstanceGPU;
        // only the 3 fields the shader consumes are declared.
        D3D11_INPUT_ELEMENT_DESC instLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "INST_POS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INST_YAW", 0, DXGI_FORMAT_R32_FLOAT,          1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INST_TINT",0, DXGI_FORMAT_R32_UINT,           1, 20, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        hr = m_dev->CreateInputLayout(instLayout, _countof(instLayout), vsInstBlob->GetBufferPointer(), vsInstBlob->GetBufferSize(), &m_ilInst);
        if (FAILED(hr)) {
            unsigned okElems = 0;
            for (unsigned n = 1; n <= _countof(instLayout); ++n)
            {
                ComPtr<ID3D11InputLayout> tmp;
                if (SUCCEEDED(m_dev->CreateInputLayout(instLayout, n, vsInstBlob->GetBufferPointer(), vsInstBlob->GetBufferSize(), &tmp))) okElems = n;
            }
            m_lastError = "Failed to create instanced input layout: " + std::to_string(hr)
                + " (prefix of " + std::to_string(okElems) + " of " + std::to_string(_countof(instLayout)) + " elements accepted)";
            OutputDebugStringA((m_lastError + "\n").c_str());
            return false;
        }

        // TerrIn: grid position plus one 32-bit chunk id per terrain instance.
        D3D11_INPUT_ELEMENT_DESC terrainLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32_UINT,        1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        hr = m_dev->CreateInputLayout(terrainLayout, 2, vsTerrainBlob->GetBufferPointer(), vsTerrainBlob->GetBufferSize(), &m_ilTerrain);
        if (FAILED(hr)) { m_lastError = "Failed to create terrain input layout: " + std::to_string(hr); return false; }

        // Imported scene-object instancing: ObjIn (slot 0) + ImportedInstanceGPU (slot 1)
        D3D11_INPUT_ELEMENT_DESC objectInstLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 36, D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "IWORLD",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "IWORLD",   1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "IWORLD",   2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "IWORLD",   3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INORMAL",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INORMAL",  1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 80, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INORMAL",  2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 96, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INORMAL",  3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,112, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "ICOLOR",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,128, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "IPARAMS",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,144, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        hr = m_dev->CreateInputLayout(objectInstLayout, (UINT)(sizeof(objectInstLayout) / sizeof(objectInstLayout[0])),
            vsObjectInstBlob->GetBufferPointer(), vsObjectInstBlob->GetBufferSize(), &m_ilObjectInst);
        if (FAILED(hr)) { m_lastError = "Failed to create imported-object instancing input layout: " + std::to_string(hr); return false; }

        OutputDebugStringA("Renderer::Init: Input layouts created\n");

        // Constant buffers
        D3D11_BUFFER_DESC cbDesc = {};
        cbDesc.ByteWidth = sizeof(FrameCB);
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        hr = m_dev->CreateBuffer(&cbDesc, nullptr, &m_frameCB);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create frame constants: " + std::to_string(hr);
            return false;
        }

        cbDesc.ByteWidth = sizeof(ObjectCB);
        hr = m_dev->CreateBuffer(&cbDesc, nullptr, &m_objectCB);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create object constants: " + std::to_string(hr);
            return false;
        }

        cbDesc.ByteWidth = sizeof(HeightTilesCB);
        hr = m_dev->CreateBuffer(&cbDesc, nullptr, &m_heightTilesCB);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create height-tile constants: " + std::to_string(hr);
            return false;
        }

        OutputDebugStringA("Renderer::Init: Constant buffers created\n");

        // Rasterizer and samplers
        D3D11_RASTERIZER_DESC rsDesc = {};
        rsDesc.CullMode = D3D11_CULL_NONE;
        rsDesc.FillMode = D3D11_FILL_SOLID;
        rsDesc.DepthClipEnable = TRUE;
        m_dev->CreateRasterizerState(&rsDesc, &m_rsNoCull);

        D3D11_SAMPLER_DESC samDesc = {};
        // Eight-tap anisotropic filtering keeps 4K material textures sharper
        // at oblique angles while limiting the cost compared with the maximum
        // 16x setting. The same sampler continues to use the full mip chain.
        samDesc.Filter = D3D11_FILTER_ANISOTROPIC;
        samDesc.AddressU = samDesc.AddressV = samDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        samDesc.MaxAnisotropy = 8;
        samDesc.MaxLOD = D3D11_FLOAT32_MAX;
        samDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        m_dev->CreateSamplerState(&samDesc, &m_samLinear);

        D3D11_SAMPLER_DESC shadowSam = {};
        // ShadowFactor performs its 3x3 depth comparison in shader code with
        // Texture2D.Sample, so this must be a regular sampler. A comparison
        // filter here conflicts with the shader declaration and triggers
        // D3D11 validation errors on every object draw.
        shadowSam.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        shadowSam.AddressU = shadowSam.AddressV = shadowSam.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        shadowSam.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        m_dev->CreateSamplerState(&shadowSam, &m_samShadow);

        OutputDebugStringA("Renderer::Init: Rasterizer and samplers created\n");

        CreateShadowResources();
        RefreshRenderTargetMemoryStats();

        OutputDebugStringA("Renderer::Init: Shadow resources created\n");

        // Compile the compute shaders used by the active tree/rock culling path.
        HRESULT gpuCullHr = S_OK;
        auto csTreeCullBlob = CompileShader("CSTreeCull", "CSTreeCull", "cs_5_0");
        if (!csTreeCullBlob) { m_lastError = "Failed to compile tree culling compute shader"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); return false; }
        gpuCullHr = m_dev->CreateComputeShader(csTreeCullBlob->GetBufferPointer(), csTreeCullBlob->GetBufferSize(), nullptr, &m_csTreeCull);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create tree culling compute shader: " + std::to_string(gpuCullHr); return false; }

        auto csTreeWriteArgsBlob = CompileShader("CSTreeWriteDrawArgs", "CSTreeWriteDrawArgs", "cs_5_0");
        if (!csTreeWriteArgsBlob) { m_lastError = "Failed to compile indirect draw-arguments compute shader"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); return false; }
        gpuCullHr = m_dev->CreateComputeShader(csTreeWriteArgsBlob->GetBufferPointer(), csTreeWriteArgsBlob->GetBufferSize(), nullptr, &m_csTreeWriteDrawArgs);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create indirect draw-arguments compute shader: " + std::to_string(gpuCullHr); return false; }

        OutputDebugStringA("Renderer::Init: Compute shaders compiled\n");
        OutputDebugStringA("Renderer::Init: Culling buffers created\n");

        // Compile the compute shaders for instance culling path.
        gpuCullHr = S_OK;
        auto csInstanceCullBlob = CompileShader("CSInstanceCull", "CSInstanceCull", "cs_5_0");
        if (!csInstanceCullBlob) { m_lastError = "Failed to compile instance culling compute shader"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); return false; }
        gpuCullHr = m_dev->CreateComputeShader(csInstanceCullBlob->GetBufferPointer(), csInstanceCullBlob->GetBufferSize(), nullptr, &m_csInstanceCull);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create instance culling compute shader: " + std::to_string(gpuCullHr); return false; }

        auto csWriteDrawArgsBlob = CompileShader("CSWriteDrawArgs", "CSWriteDrawArgs", "cs_5_0");
        if (!csWriteDrawArgsBlob) { m_lastError = "Failed to compile write draw args compute shader"; if (!g_lastShaderCompileError.empty()) m_lastError += ": " + g_lastShaderCompileError.substr(0, 600); return false; }
        gpuCullHr = m_dev->CreateComputeShader(csWriteDrawArgsBlob->GetBufferPointer(), csWriteDrawArgsBlob->GetBufferSize(), nullptr, &m_csWriteDrawArgs);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create write draw args compute shader: " + std::to_string(gpuCullHr); return false; }

        // Track D phase 3b scene GPU culling shaders (OPTIONAL: failure disables
        // only the GPU-cull path; the CPU path remains fully functional).
        m_gpuCullAvailable = false;
        {
            bool sceneCsOk = true;
            auto mkSceneCs = [&](const char* entry, ComPtr<ID3D11ComputeShader>& outShader)
            {
                auto blob = CompileShader(entry, entry, "cs_5_0");
                if (!blob) return false;
                return SUCCEEDED(m_dev->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &outShader));
            };
            sceneCsOk = sceneCsOk && mkSceneCs("CSSceneCullCount", m_csSceneCullCount);
            sceneCsOk = sceneCsOk && mkSceneCs("CSScenePrefix", m_csScenePrefix);
            sceneCsOk = sceneCsOk && mkSceneCs("CSSceneScatter", m_csSceneScatter);
            sceneCsOk = sceneCsOk && mkSceneCs("CSSceneWriteArgs", m_csSceneWriteArgs);
            m_gpuCullAvailable = sceneCsOk;
            m_gpuCull3CAvailable = sceneCsOk && mkSceneCs("CSSceneCullCount3C", m_csSceneCullCount3C);
            if (!sceneCsOk)
                OutputDebugStringA("Renderer::Init: scene GPU culling unavailable (optional path disabled)\n");
        }

        // Create instance culling constant buffer (CullParamsCB).
        D3D11_BUFFER_DESC cullParamsDesc = {};
        cullParamsDesc.ByteWidth = sizeof(CullParamsCB);
        cullParamsDesc.Usage = D3D11_USAGE_DYNAMIC;
        cullParamsDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cullParamsDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        gpuCullHr = m_dev->CreateBuffer(&cullParamsDesc, nullptr, &m_cullParamsCB);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create cull params buffer: " + std::to_string(gpuCullHr); return false; }

        // Create instance culling structured buffers.
        // m_allInstancesGPUBuffer - source instances (SRV to t5)
        // Sizing: 65536 max instances * 32 bytes = 2 MiB (reasonable for imported assets)
        constexpr UINT kInstanceBufferSize = kMaxInstances * sizeof(InstanceGPU);

        D3D11_BUFFER_DESC allInstancesDesc = {};
        allInstancesDesc.ByteWidth = kInstanceBufferSize;
        allInstancesDesc.Usage = D3D11_USAGE_DEFAULT;
        allInstancesDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        allInstancesDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        allInstancesDesc.StructureByteStride = sizeof(InstanceGPU);
        gpuCullHr = m_dev->CreateBuffer(&allInstancesDesc, nullptr, &m_allInstancesGPUBuffer);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create all instances GPU buffer: " + std::to_string(gpuCullHr); return false; }

        D3D11_SHADER_RESOURCE_VIEW_DESC allInstancesSrvDesc = {};
        allInstancesSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
        allInstancesSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        allInstancesSrvDesc.Buffer.FirstElement = 0;
        allInstancesSrvDesc.Buffer.NumElements = kMaxInstances;
        gpuCullHr = m_dev->CreateShaderResourceView(m_allInstancesGPUBuffer.Get(), &allInstancesSrvDesc, &m_allInstancesGPUSRV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create all instances GPU SRV: " + std::to_string(gpuCullHr); return false; }

        // m_visibleInstancesGPUBuffer - legacy cull output (UAV u1). Raw uint buffer
        // (8 uints per instance) so the compute shader can write a typed RWBuffer<uint>.
        D3D11_BUFFER_DESC visibleInstancesDesc = {};
        visibleInstancesDesc.ByteWidth = kInstanceBufferSize;
        visibleInstancesDesc.Usage = D3D11_USAGE_DEFAULT;
        visibleInstancesDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VERTEX_BUFFER;
        visibleInstancesDesc.MiscFlags = 0;
        visibleInstancesDesc.StructureByteStride = 0;
        gpuCullHr = m_dev->CreateBuffer(&visibleInstancesDesc, nullptr, &m_visibleInstancesGPUBuffer);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create visible instances GPU buffer: " + std::to_string(gpuCullHr); return false; }

        D3D11_UNORDERED_ACCESS_VIEW_DESC visibleInstancesUavDesc = {};
        visibleInstancesUavDesc.Format = DXGI_FORMAT_R32_UINT;
        visibleInstancesUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        visibleInstancesUavDesc.Buffer.FirstElement = 0;
        visibleInstancesUavDesc.Buffer.NumElements = kMaxInstances * (sizeof(InstanceGPU) / sizeof(UINT));
        gpuCullHr = m_dev->CreateUnorderedAccessView(m_visibleInstancesGPUBuffer.Get(), &visibleInstancesUavDesc, &m_visibleInstancesGPUUAV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create visible instances GPU UAV: " + std::to_string(gpuCullHr); return false; }

        // m_drawArgsIndirectBuffer - indirect draw args (UAV u2) consumed by DrawIndexedInstancedIndirect.
        D3D11_BUFFER_DESC drawArgsDesc = {};
        drawArgsDesc.ByteWidth = sizeof(DrawArgsIndirect);
        drawArgsDesc.Usage = D3D11_USAGE_DEFAULT;
        drawArgsDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        drawArgsDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        gpuCullHr = m_dev->CreateBuffer(&drawArgsDesc, nullptr, &m_drawArgsIndirectBuffer);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create draw args indirect buffer: " + std::to_string(gpuCullHr); return false; }

        D3D11_UNORDERED_ACCESS_VIEW_DESC drawArgsUavDesc = {};
        drawArgsUavDesc.Format = DXGI_FORMAT_R32_UINT;
        drawArgsUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        drawArgsUavDesc.Buffer.FirstElement = 0;
        drawArgsUavDesc.Buffer.NumElements = sizeof(DrawArgsIndirect) / sizeof(UINT);
        gpuCullHr = m_dev->CreateUnorderedAccessView(m_drawArgsIndirectBuffer.Get(), &drawArgsUavDesc, &m_drawArgsIndirectUAV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create draw args indirect UAV: " + std::to_string(gpuCullHr); return false; }

        // m_instanceCountersBuffer - atomic counter (UAV to u0)
        D3D11_BUFFER_DESC counterDesc = {};
        counterDesc.ByteWidth = sizeof(UINT);
        counterDesc.Usage = D3D11_USAGE_DEFAULT;
        counterDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        gpuCullHr = m_dev->CreateBuffer(&counterDesc, nullptr, &m_instanceCountersBuffer);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create instance counters buffer: " + std::to_string(gpuCullHr); return false; }

        // UAV for ClearUnorderedAccessViewUint (requires typed format R32_UINT)
        D3D11_UNORDERED_ACCESS_VIEW_DESC counterUavDesc = {};
        counterUavDesc.Format = DXGI_FORMAT_R32_UINT;
        counterUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        counterUavDesc.Buffer.FirstElement = 0;
        counterUavDesc.Buffer.NumElements = 1;
        gpuCullHr = m_dev->CreateUnorderedAccessView(m_instanceCountersBuffer.Get(), &counterUavDesc, &m_instanceCountersUAV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create instance counters UAV: " + std::to_string(gpuCullHr); return false; }

        // SRV for reading counter back to CPU if needed
        D3D11_SHADER_RESOURCE_VIEW_DESC counterSrvDesc = {};
        counterSrvDesc.Format = DXGI_FORMAT_R32_UINT;
        counterSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        counterSrvDesc.Buffer.FirstElement = 0;
        counterSrvDesc.Buffer.NumElements = 1;
        gpuCullHr = m_dev->CreateShaderResourceView(m_instanceCountersBuffer.Get(), &counterSrvDesc, &m_instanceCountersSRV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create instance counters SRV: " + std::to_string(gpuCullHr); return false; }

        OutputDebugStringA("Renderer::Init: Instance culling resources created\n");
        m_instanceCullCapacity = kMaxInstances;

        // Tree and rock culling share the same capacity-managed GPU buffers.
        D3D11_BUFFER_DESC treeCullParamsDesc = {};
        treeCullParamsDesc.ByteWidth = sizeof(TreeCullParamsCB);
        treeCullParamsDesc.Usage = D3D11_USAGE_DYNAMIC;
        treeCullParamsDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        treeCullParamsDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        gpuCullHr = m_dev->CreateBuffer(&treeCullParamsDesc, nullptr, &m_treeCullParamsCB);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create tree culling constants: " + std::to_string(gpuCullHr); return false; }

        D3D11_BUFFER_DESC treeDrawArgsDesc = {};
        treeDrawArgsDesc.ByteWidth = sizeof(DrawArgsIndirect);
        treeDrawArgsDesc.Usage = D3D11_USAGE_DEFAULT;
        treeDrawArgsDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        treeDrawArgsDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        gpuCullHr = m_dev->CreateBuffer(&treeDrawArgsDesc, nullptr, &m_treeDrawArgs);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create indirect draw arguments: " + std::to_string(gpuCullHr); return false; }

        D3D11_UNORDERED_ACCESS_VIEW_DESC treeArgsUavDesc = {};
        treeArgsUavDesc.Format = DXGI_FORMAT_R32_UINT;
        treeArgsUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        treeArgsUavDesc.Buffer.FirstElement = 0;
        treeArgsUavDesc.Buffer.NumElements = sizeof(DrawArgsIndirect) / sizeof(UINT);
        gpuCullHr = m_dev->CreateUnorderedAccessView(m_treeDrawArgs.Get(), &treeArgsUavDesc, &m_treeDrawArgsUAV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create indirect arguments UAV: " + std::to_string(gpuCullHr); return false; }

        D3D11_BUFFER_DESC treeCounterDesc = {};
        treeCounterDesc.ByteWidth = sizeof(UINT);
        treeCounterDesc.Usage = D3D11_USAGE_DEFAULT;
        treeCounterDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        gpuCullHr = m_dev->CreateBuffer(&treeCounterDesc, nullptr, &m_treeCounters);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create instance counter: " + std::to_string(gpuCullHr); return false; }
        // Use a typed UAV so ClearUnorderedAccessViewUint can reset the counter safely.
        D3D11_UNORDERED_ACCESS_VIEW_DESC treeCounterUavDesc = {};
        treeCounterUavDesc.Format = DXGI_FORMAT_R32_UINT;
        treeCounterUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        treeCounterUavDesc.Buffer.FirstElement = 0;
        treeCounterUavDesc.Buffer.NumElements = 1;
        gpuCullHr = m_dev->CreateUnorderedAccessView(m_treeCounters.Get(), &treeCounterUavDesc, &m_treeCountersUAV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create instance counter UAV: " + std::to_string(gpuCullHr); return false; }

        // SRV for reading counter back to CPU if needed
        D3D11_SHADER_RESOURCE_VIEW_DESC treeCounterSrvDesc = {};
        treeCounterSrvDesc.Format = DXGI_FORMAT_R32_UINT;
        treeCounterSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        treeCounterSrvDesc.Buffer.FirstElement = 0;
        treeCounterSrvDesc.Buffer.NumElements = 1;
        gpuCullHr = m_dev->CreateShaderResourceView(m_treeCounters.Get(), &treeCounterSrvDesc, &m_treeCountersSRV);
        if (FAILED(gpuCullHr)) { m_lastError = "Failed to create tree counters SRV: " + std::to_string(gpuCullHr); return false; }

        if (!EnsureTreeCullCapacity(1024) || !CreateGpuCullReadbacks())
            return false;

        OutputDebugStringA("Renderer::Init: Tree culling buffers created\n");

        // Create primitive mesh buffers
        CreateMeshBuffers();
        if (!CreateWorldInstanceMeshes())
            return false;

        OutputDebugStringA("Renderer::Init: Mesh buffers created\n");

        // Scene files use material index zero as their default. Reserve it for
        // a real white GPU texture so every later material keeps a stable ID.
        if (m_textureNames.empty())
        {
            const uint32_t whitePixel = 0xffffffffu;
            D3D11_TEXTURE2D_DESC whiteDesc = {};
            whiteDesc.Width = whiteDesc.Height = whiteDesc.MipLevels = whiteDesc.ArraySize = 1;
            whiteDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            whiteDesc.SampleDesc.Count = 1;
            whiteDesc.Usage = D3D11_USAGE_IMMUTABLE;
            whiteDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA whiteData = {};
            whiteData.pSysMem = &whitePixel;
            whiteData.SysMemPitch = sizeof(whitePixel);
            whiteData.SysMemSlicePitch = sizeof(whitePixel);
            ComPtr<ID3D11Texture2D> whiteTexture;
            ComPtr<ID3D11ShaderResourceView> whiteSrv;
            hr = m_dev->CreateTexture2D(&whiteDesc, &whiteData, &whiteTexture);
            if (FAILED(hr))
            {
                m_lastError = "Failed to create the default white material texture: " + std::to_string(hr);
                return false;
            }
            hr = m_dev->CreateShaderResourceView(whiteTexture.Get(), nullptr, &whiteSrv);
            if (FAILED(hr))
            {
                m_lastError = "Failed to create the default white material view: " + std::to_string(hr);
                return false;
            }
                        m_textures.emplace_back(std::move(whiteSrv));
            m_textureResources.emplace_back(std::move(whiteTexture));
            m_textureNames.emplace_back("Default (White)");
            m_textureStates.emplace_back(TextureState::Fallback);
            m_textureBytes.emplace_back(sizeof(whitePixel));
            m_textureSourceBytes.emplace_back(sizeof(whitePixel));
            m_textureLastUsedFrame.emplace_back(0);
            m_textureSemantics.emplace_back(TextureSemantic::ColorSRGB);
            m_textureWidths.emplace_back(1);
            m_textureHeights.emplace_back(1);
            m_textureMipLevels.emplace_back(1);
            m_textureFullMipLevels.emplace_back(1);
            m_textureResidentMipMin.emplace_back(0);
            m_textureRequestedMipMin.emplace_back(0);
            m_textureMaxDim.emplace_back(1);
            m_textureFormats.emplace_back(DXGI_FORMAT_R8G8B8A8_UNORM);
            m_texturePriorityScore.emplace_back(1000000.0f);
            m_textureUpgradeQueued.emplace_back(0);
            m_textureDecodedCpu.emplace_back(nullptr);
            m_stats.textureCount = 1;
            m_stats.residentTextureCount = 1;
            m_stats.textureMemoryBytes = sizeof(whitePixel);
            m_stats.textureMemoryBudgetBytes = m_textureBudgetBytes;
            m_stats.texturePeakMemoryBytes = sizeof(whitePixel);
        }

        // Ensure default material record exists (id 0).
        if (m_materials.empty())
        {
            PBRMaterialRecord def;
            def.key = "default";
            def.textures = MaterialTextureSet{};
            def.roughnessFactor = 1.0f;
            def.metallicFactor = 0.0f;
            def.aoStrength = 1.0f;
            def.normalScale = 1.0f;
            def.emissiveFactor = 0.0f;
            def.flags = 0;
            m_materials.push_back(def);
            m_materialLookup.emplace(def.key, 0);
            m_stats.materialTableCount = 1;
        }

        // Profiling is optional: lack of timestamp-query support must not
        // prevent the editor or renderer from starting.
        CreateGpuTimingQueries();
        m_devInit = true;

        // Image file reads and WIC decoding happen off the render thread. GPU
        // upload commands are recorded on a private deferred context and played
        // back by Render on the immediate context.
        StartTextureWorker();

        OutputDebugStringA("Renderer::Init completed successfully\n");

        return true;
    }

    void Renderer::Shutdown()
    {
        WaitForGpuCullResidencyBuilds();
        InvalidateHLODProxyState();
        m_hlodCache.Shutdown();
        m_hlodCacheInitialized = false;
        StopTextureWorker();

        DestroyShadowResources();
        m_frameCB.Reset();
        m_objectCB.Reset();
        m_heightTilesCB.Reset();
        m_colorRTV.Reset();
        m_depthDSV.Reset();
        m_postColorRTV.Reset();
        m_postColorSRV.Reset();
        m_waterRTV.Reset();
        m_waterSRV.Reset();
        m_water.Reset();
        m_depthReverseZ.Reset();
        m_depthReadOnly.Reset();
        m_depthDisabled.Reset();
        m_alphaBlend.Reset();
        m_color.Reset();
        m_postColor.Reset();
        m_depth.Reset();
        m_terrainVB.Reset();
        m_terrainChunkInstanceVB.Reset();
        m_terrainChunkInstanceCapacity = 0;
        m_terrainChunkInstanceScratch.clear();
        m_stats.terrainChunkGpuBufferBytes = 0;
        for (auto& terrainIndexBuffer : m_terrainIB) terrainIndexBuffer.Reset();
        m_heightSRV.Reset();
        m_heightMap.Reset();
        m_heightTileSRV.Reset();
        m_heightTileMap.Reset();
        m_heightOverviewSize = 0;
        m_heightPrefetchRequests.clear();
        m_heightVisibleTileKeys.clear();
        m_heightGpuTiles = {};
        m_hf = nullptr;
        m_tg = nullptr;
        m_world = nullptr;
        m_swap.Reset();
        m_vsSky.Reset(); m_psSky.Reset();
        m_vsGrid.Reset(); m_psGrid.Reset();
        m_vsWater.Reset(); m_psWater.Reset();
        m_vsObject.Reset(); m_psObject.Reset();
        m_vsObjectInst.Reset(); m_psObjectInst.Reset();
        m_vsInst.Reset();
        m_vsTerrain.Reset(); m_psTerrain.Reset();
        m_vsShadow.Reset(); m_vsShadowInst.Reset(); m_psShadow.Reset();
        m_vsPost.Reset(); m_psPost.Reset();
        m_csTreeCull.Reset();
        m_csTreeWriteDrawArgs.Reset();
        m_ilMesh.Reset();
        m_ilShadow.Reset();
        m_ilShadowInst.Reset();
        m_shadowInstanceBuffer.Reset(); m_shadowInstanceCapacity = 0;
        m_ilObjectInst.Reset();
        m_vsBillboard.Reset();
        m_psBillboard.Reset();
        m_ilBillboard.Reset();
        m_impostorSRV = nullptr;
        m_impostorSpriteTried = false;
        m_impostorTexId = -1;
        m_ilInst.Reset();
        m_ilTerrain.Reset();

        // Release tree culling buffers
        m_treeCullParamsCB.Reset();
        m_gpuCullInputs = {};
        for (GpuCullCandidateInput& input : m_gpuCullCandidateInputs)
        {
            input.buffer.Reset();
            input.srv.Reset();
            input.capacity = 0;
        }
        m_gpuCullCandidateScratch = {};
        m_gpuCullResidency = {};
        m_visibleTrees.Reset();
        m_visibleTreesUAV.Reset();
        m_treeDrawArgs.Reset();
        m_treeDrawArgsUAV.Reset();
        m_treeCounters.Reset();
        m_treeCountersUAV.Reset();
        m_treeCountersSRV.Reset();
        m_treeCullCapacity = 0;

        // Release instance culling buffers
        m_csInstanceCull.Reset();
        m_csWriteDrawArgs.Reset();
        m_cullParamsCB.Reset();
        m_allInstancesGPUBuffer.Reset();
        m_allInstancesGPUSRV.Reset();
        m_visibleInstancesGPUBuffer.Reset();
        m_visibleInstancesGPUUAV.Reset();
        m_drawArgsIndirectBuffer.Reset();
        m_drawArgsIndirectUAV.Reset();
        m_instanceCountersBuffer.Reset();
        m_instanceCountersUAV.Reset();
        m_instanceCountersSRV.Reset();
        m_instanceCullCapacity = 0;

        m_renderFrame = 0;
        m_nextGpuCullReadback = {};
        m_gpuCullSnapshots = {};
        m_nextGpuTimingReadback = 0;
        m_activeGpuTimingSlot = -1;
        m_lastGpuTimingSampleFrame = 0;
        for (GpuTimingReadback& slot : m_gpuTimingReadbacks)
        {
            slot.disjoint.Reset();
            slot.start.Reset();
            slot.end.Reset();
            slot.shadowStart.Reset();
            slot.shadowEnd.Reset();
            for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
            {
                slot.cascadeStart[cascadeIndex].Reset();
                slot.cascadeEnd[cascadeIndex].Reset();
            }
            slot.terrainStart.Reset();
            slot.terrainEnd.Reset();
            slot.sceneStart.Reset();
            slot.sceneEnd.Reset();
            slot.postStart.Reset();
            slot.postEnd.Reset();
            slot.frame = 0;
            slot.pending = false;
        }
        m_stats.gpuRenderTimeMs = 0.0f;
        m_stats.gpuShadowTimeMs = 0.0f;
        m_stats.gpuSceneTimeMs = 0.0f;
        m_stats.gpuPostTimeMs = 0.0f;
        m_stats.gpuTimingAgeFrames = 0;
        m_stats.gpuTimingAvailable = false;
        for (auto& speciesSlots : m_gpuCullReadbacks)
        {
            for (GpuCullReadback& slot : speciesSlots)
            {
                slot.staging.Reset();
                slot.query.Reset();
                slot.sourceCount = 0;
                slot.candidateCount = 0;
                slot.frame = 0;
                slot.worldEpoch = 0;
                slot.pending = false;
            }
        }
        m_worldGeneration = 0;
        m_importedMeshes.clear();
        m_failedMeshAssets.clear();
        m_importedInstanceBuffer.Reset();
        m_instanceBatchBuffers.clear();
        m_objectMeshCache.clear();
        m_importedInstanceCapacity = 0;
        m_importedInstanceBufferBytes = 0;
        m_importedInstanceReallocations = 0;
        m_importedInstanceScratch.clear();
        m_importedInstanceUploadScratch.clear();
        m_importedInstanceUploadBytesThisFrame = 0;
        m_clodMeshes = {};
        m_texturePathIndices.clear();
        m_failedTexturePaths.clear();
        m_textures.clear();
        m_textureNames.clear();
        m_textureStates.clear();
        m_textureBytes.clear();
        m_textureLastUsedFrame.clear();
        m_stats.textureCount = 0;
        m_stats.residentTextureCount = 0;
        m_stats.textureMemoryBytes = 0;
        m_stats.textureMemoryBudgetBytes = 0;
        m_stats.texturePeakMemoryBytes = 0;
        m_stats.renderTargetMemoryBytes = 0;
        m_stats.gpuCullingBufferBytes = 0;
        m_stats.pendingTextureLoads = 0;

        m_devInit = false;
        m_dev.Reset();
        m_ctx.Reset();
    }

    bool Renderer::CreateGpuTimingQueries()
    {
        D3D11_QUERY_DESC desc = {};
        desc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        for (GpuTimingReadback& slot : m_gpuTimingReadbacks)
        {
            HRESULT hr = m_dev->CreateQuery(&desc, &slot.disjoint);
            if (FAILED(hr) || !slot.disjoint)
                goto failed;
            desc.Query = D3D11_QUERY_TIMESTAMP;
            hr = m_dev->CreateQuery(&desc, &slot.start);
            if (FAILED(hr) || !slot.start)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.end);
            if (FAILED(hr) || !slot.end)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.shadowStart);
            if (FAILED(hr) || !slot.shadowStart)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.shadowEnd);
            if (FAILED(hr) || !slot.shadowEnd)
                goto failed;
            for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
            {
                hr = m_dev->CreateQuery(&desc, &slot.cascadeStart[cascadeIndex]);
                if (FAILED(hr) || !slot.cascadeStart[cascadeIndex])
                    goto failed;
                hr = m_dev->CreateQuery(&desc, &slot.cascadeEnd[cascadeIndex]);
                if (FAILED(hr) || !slot.cascadeEnd[cascadeIndex])
                    goto failed;
            }
            hr = m_dev->CreateQuery(&desc, &slot.sceneStart);
            if (FAILED(hr) || !slot.sceneStart)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.sceneEnd);
            if (FAILED(hr) || !slot.sceneEnd)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.postStart);
            if (FAILED(hr) || !slot.postStart)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.postEnd);
            if (FAILED(hr) || !slot.postEnd)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.terrainStart);
            if (FAILED(hr) || !slot.terrainStart)
                goto failed;
            hr = m_dev->CreateQuery(&desc, &slot.terrainEnd);
            if (FAILED(hr) || !slot.terrainEnd)
                goto failed;
            desc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        }
        m_nextGpuTimingReadback = 0;
        m_activeGpuTimingSlot = -1;
        m_lastGpuTimingSampleFrame = 0;
        return true;

    failed:
        for (GpuTimingReadback& slot : m_gpuTimingReadbacks)
        {
            slot.disjoint.Reset();
            slot.start.Reset();
            slot.end.Reset();
            slot.shadowStart.Reset();
            slot.shadowEnd.Reset();
            for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
            {
                slot.cascadeStart[cascadeIndex].Reset();
                slot.cascadeEnd[cascadeIndex].Reset();
            }
            slot.terrainStart.Reset();
            slot.terrainEnd.Reset();
            slot.sceneStart.Reset();
            slot.sceneEnd.Reset();
            slot.postStart.Reset();
            slot.postEnd.Reset();
            slot.frame = 0;
            slot.pending = false;
        }
        m_stats.gpuTimingAvailable = false;
        return false;
    }

    void Renderer::BeginGpuTiming()
    {
        m_activeGpuTimingSlot = -1;
        for (size_t offset = 0; offset < m_gpuTimingReadbacks.size(); ++offset)
        {
            const size_t index = (m_nextGpuTimingReadback + offset) % m_gpuTimingReadbacks.size();
            GpuTimingReadback& slot = m_gpuTimingReadbacks[index];
            if (slot.pending || !slot.disjoint || !slot.start || !slot.end ||
                !slot.shadowStart || !slot.shadowEnd || !slot.sceneStart || !slot.sceneEnd ||
                !slot.postStart || !slot.postEnd ||
                !slot.cascadeStart[0] || !slot.cascadeStart[1] || !slot.cascadeStart[2] ||
                !slot.cascadeEnd[0] || !slot.cascadeEnd[1] || !slot.cascadeEnd[2] ||
                !slot.terrainStart || !slot.terrainEnd)
                continue;

            m_ctx->Begin(slot.disjoint.Get());
            m_ctx->End(slot.start.Get());
            m_activeGpuTimingSlot = static_cast<int>(index);
            m_nextGpuTimingReadback = (index + 1) % m_gpuTimingReadbacks.size();
            return;
        }
        // A full ring drops this sample instead of waiting for the GPU.
    }

    void Renderer::MarkGpuTimingTimestamp(ID3D11Query* timestamp)
    {
        if (m_activeGpuTimingSlot < 0 || !timestamp || !m_ctx)
            return;
        m_ctx->End(timestamp);
    }

    void Renderer::EndGpuTiming()
    {
        if (m_activeGpuTimingSlot < 0)
            return;

        GpuTimingReadback& slot = m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)];
        m_ctx->End(slot.end.Get());
        m_ctx->End(slot.disjoint.Get());
        slot.frame = m_renderFrame;
        slot.pending = true;
        m_activeGpuTimingSlot = -1;
    }

    void Renderer::PollGpuTimingReadbacks()
    {
        for (GpuTimingReadback& slot : m_gpuTimingReadbacks)
        {
            if (!slot.pending)
                continue;

            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
            HRESULT hr = m_ctx->GetData(slot.disjoint.Get(), &disjoint, sizeof(disjoint),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (hr == S_FALSE)
                continue;
            if (FAILED(hr))
            {
                slot.pending = false;
                continue;
            }

            UINT64 start = 0;
            UINT64 end = 0;
            UINT64 shadowStart = 0;
            UINT64 shadowEnd = 0;
            UINT64 sceneStart = 0;
            UINT64 sceneEnd = 0;
            UINT64 postStart = 0;
            UINT64 postEnd = 0;
            const HRESULT startHr = m_ctx->GetData(slot.start.Get(), &start, sizeof(start),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT endHr = m_ctx->GetData(slot.end.Get(), &end, sizeof(end),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT shadowStartHr = m_ctx->GetData(slot.shadowStart.Get(), &shadowStart, sizeof(shadowStart),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT shadowEndHr = m_ctx->GetData(slot.shadowEnd.Get(), &shadowEnd, sizeof(shadowEnd),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT sceneStartHr = m_ctx->GetData(slot.sceneStart.Get(), &sceneStart, sizeof(sceneStart),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT sceneEndHr = m_ctx->GetData(slot.sceneEnd.Get(), &sceneEnd, sizeof(sceneEnd),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT postStartHr = m_ctx->GetData(slot.postStart.Get(), &postStart, sizeof(postStart),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT postEndHr = m_ctx->GetData(slot.postEnd.Get(), &postEnd, sizeof(postEnd),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            UINT64 terrainStartTick = 0;
            UINT64 terrainEndTick = 0;
            const HRESULT terrainStartHr = m_ctx->GetData(slot.terrainStart.Get(), &terrainStartTick, sizeof(UINT64),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            const HRESULT terrainEndHr = m_ctx->GetData(slot.terrainEnd.Get(), &terrainEndTick, sizeof(UINT64),
                D3D11_ASYNC_GETDATA_DONOTFLUSH);
            UINT64 cascadeStartTicks[3] = {};
            UINT64 cascadeEndTicks[3] = {};
            HRESULT cascadeStartHrs[3] = {};
            HRESULT cascadeEndHrs[3] = {};
            bool cascadeReady = true;
            for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
            {
                cascadeStartHrs[cascadeIndex] = m_ctx->GetData(slot.cascadeStart[cascadeIndex].Get(),
                    &cascadeStartTicks[cascadeIndex], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH);
                cascadeEndHrs[cascadeIndex] = m_ctx->GetData(slot.cascadeEnd[cascadeIndex].Get(),
                    &cascadeEndTicks[cascadeIndex], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (cascadeStartHrs[cascadeIndex] == S_FALSE || cascadeEndHrs[cascadeIndex] == S_FALSE ||
                    FAILED(cascadeStartHrs[cascadeIndex]) || FAILED(cascadeEndHrs[cascadeIndex]))
                    cascadeReady = false;
            }
            if (startHr == S_FALSE || endHr == S_FALSE ||
                shadowStartHr == S_FALSE || shadowEndHr == S_FALSE ||
                sceneStartHr == S_FALSE || sceneEndHr == S_FALSE ||
                postStartHr == S_FALSE || postEndHr == S_FALSE || !cascadeReady ||
                terrainStartHr == S_FALSE || terrainEndHr == S_FALSE ||
                FAILED(terrainStartHr) || FAILED(terrainEndHr))
                continue;
            slot.pending = false;
            if (FAILED(startHr) || FAILED(endHr) || disjoint.Disjoint ||
                FAILED(shadowStartHr) || FAILED(shadowEndHr) ||
                FAILED(sceneStartHr) || FAILED(sceneEndHr) ||
                FAILED(postStartHr) || FAILED(postEndHr) ||
                disjoint.Frequency == 0 || end < start ||
                slot.frame < m_lastGpuTimingSampleFrame)
                continue;

            const double frequency = static_cast<double>(disjoint.Frequency);
            const double elapsedMs = static_cast<double>(end - start) * 1000.0 / frequency;
            const auto passTimeMs = [frequency](UINT64 passStart, UINT64 passEnd) -> float
            {
                if (passEnd < passStart)
                    return 0.0f;
                const double value = static_cast<double>(passEnd - passStart) * 1000.0 / frequency;
                return std::isfinite(value) && value >= 0.0 && value <= 60000.0
                    ? static_cast<float>(value) : 0.0f;
            };
            if (!std::isfinite(elapsedMs) || elapsedMs < 0.0 || elapsedMs > 60000.0)
                continue;
            m_stats.gpuRenderTimeMs = static_cast<float>(elapsedMs);
            m_stats.gpuShadowTimeMs = passTimeMs(shadowStart, shadowEnd);
            for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
                m_stats.gpuShadowCascadeMs[cascadeIndex] = passTimeMs(cascadeStartTicks[cascadeIndex], cascadeEndTicks[cascadeIndex]);
            m_stats.gpuSceneTimeMs = passTimeMs(sceneStart, sceneEnd);
            m_stats.gpuTerrainTimeMs = passTimeMs(terrainStartTick, terrainEndTick);
            m_stats.gpuPostTimeMs = passTimeMs(postStart, postEnd);
            m_stats.gpuTimingAvailable = true;
            m_lastGpuTimingSampleFrame = slot.frame;
        }

        if (m_stats.gpuTimingAvailable && m_renderFrame >= m_lastGpuTimingSampleFrame)
            m_stats.gpuTimingAgeFrames = static_cast<uint32_t>(std::min<uint64_t>(
                m_renderFrame - m_lastGpuTimingSampleFrame, (std::numeric_limits<uint32_t>::max)()));
    }

    bool Renderer::EnsureGpuCullInputCapacity(GpuCullInputBuffer& input, UINT requiredCount)
    {
        if (!input.lastUseFence)
        {
            D3D11_QUERY_DESC queryDesc = {};
            queryDesc.Query = D3D11_QUERY_EVENT;
            const HRESULT queryHr = m_dev->CreateQuery(&queryDesc, &input.lastUseFence);
            if (FAILED(queryHr))
            {
                m_lastError = "Failed to create GPU source-buffer retirement query: " + std::to_string(queryHr);
                return false;
            }
        }
        if (requiredCount <= input.capacity && input.buffer && input.srv)
            return true;

        const UINT maxDispatchCount = 65535u * 256u;
        const UINT maxBufferCount = (std::numeric_limits<UINT>::max)() / sizeof(InstanceGPU);
        const UINT maxCount = std::min(maxDispatchCount, maxBufferCount);
        if (requiredCount > maxCount)
        {
            m_lastError = "Tree/rock instance count exceeds the Direct3D 11 culling limit";
            return false;
        }

        UINT newCapacity = std::max(1u, input.capacity);
        while (newCapacity < requiredCount)
        {
            if (newCapacity > maxCount / 2)
            {
                newCapacity = maxCount;
                break;
            }
            newCapacity *= 2;
        }

        D3D11_BUFFER_DESC instanceDesc = {};
        instanceDesc.ByteWidth = newCapacity * sizeof(InstanceGPU);
        instanceDesc.Usage = D3D11_USAGE_DEFAULT;
        instanceDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        instanceDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        instanceDesc.StructureByteStride = sizeof(InstanceGPU);

        ComPtr<ID3D11Buffer> instanceBuffer;
        HRESULT hr = m_dev->CreateBuffer(&instanceDesc, nullptr, &instanceBuffer);
        if (FAILED(hr))
        {
            m_lastError = "Failed to allocate GPU culling input buffer: " + std::to_string(hr);
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_UNKNOWN;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srvDesc.Buffer.FirstElement = 0;
        srvDesc.Buffer.NumElements = newCapacity;

        ComPtr<ID3D11ShaderResourceView> instanceSrv;
        hr = m_dev->CreateShaderResourceView(instanceBuffer.Get(), &srvDesc, &instanceSrv);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create GPU culling input view: " + std::to_string(hr);
            return false;
        }

        input.buffer = std::move(instanceBuffer);
        input.srv = std::move(instanceSrv);
        input.capacity = newCapacity;
        input.sourceData = nullptr;
        input.sourceCount = 0;
        input.uploaded = false;
        return true;
    }

    bool Renderer::EnsureGpuCullCandidateCapacity(GpuCullCandidateInput& input, UINT requiredCount)
    {
        if (requiredCount <= input.capacity && input.buffer && input.srv)
            return true;

        const UINT maxDispatchCount = 65535u * 256u;
        const UINT maxBufferCount = (std::numeric_limits<UINT>::max)() / sizeof(UINT);
        const UINT maxCount = std::min(maxDispatchCount, maxBufferCount);
        if (requiredCount > maxCount)
        {
            m_lastError = "Visible cell instance list exceeds the Direct3D 11 culling limit";
            return false;
        }

        UINT newCapacity = std::max(1u, input.capacity);
        while (newCapacity < requiredCount)
        {
            if (newCapacity > maxCount / 2)
            {
                newCapacity = maxCount;
                break;
            }
            newCapacity *= 2;
        }

        D3D11_BUFFER_DESC candidateDesc = {};
        candidateDesc.ByteWidth = newCapacity * sizeof(UINT);
        candidateDesc.Usage = D3D11_USAGE_DEFAULT;
        candidateDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        candidateDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        candidateDesc.StructureByteStride = sizeof(UINT);

        ComPtr<ID3D11Buffer> candidateBuffer;
        HRESULT hr = m_dev->CreateBuffer(&candidateDesc, nullptr, &candidateBuffer);
        if (FAILED(hr))
        {
            m_lastError = "Failed to allocate GPU culling candidate buffer: " + std::to_string(hr);
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_UNKNOWN;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srvDesc.Buffer.FirstElement = 0;
        srvDesc.Buffer.NumElements = newCapacity;

        ComPtr<ID3D11ShaderResourceView> candidateSrv;
        hr = m_dev->CreateShaderResourceView(candidateBuffer.Get(), &srvDesc, &candidateSrv);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create GPU culling candidate view: " + std::to_string(hr);
            return false;
        }

        input.buffer = std::move(candidateBuffer);
        input.srv = std::move(candidateSrv);
        input.capacity = newCapacity;
        return true;
    }

    bool Renderer::EnsureTreeCullCapacity(UINT requiredCount)
    {
        if (requiredCount <= m_treeCullCapacity)
            return true;

        const UINT maxDispatchCount = 65535u * 256u;
        const UINT maxBufferCount = (std::numeric_limits<UINT>::max)() / sizeof(InstanceGPU);
        const UINT maxCount = std::min(maxDispatchCount, maxBufferCount);
        if (requiredCount > maxCount)
        {
            m_lastError = "Tree/rock instance count exceeds the Direct3D 11 culling limit";
            return false;
        }

        UINT newCapacity = std::max(1u, m_treeCullCapacity);
        while (newCapacity < requiredCount)
        {
            if (newCapacity > maxCount / 2)
            {
                newCapacity = maxCount;
                break;
            }
            newCapacity *= 2;
        }

        ComPtr<ID3D11Buffer> visibleBuffer;
        ComPtr<ID3D11UnorderedAccessView> visibleUav;

        D3D11_BUFFER_DESC visibleDesc = {};
        visibleDesc.ByteWidth = newCapacity * sizeof(InstanceGPU);
        visibleDesc.Usage = D3D11_USAGE_DEFAULT;
        visibleDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = m_dev->CreateBuffer(&visibleDesc, nullptr, &visibleBuffer);
        if (FAILED(hr))
        {
            m_lastError = "Failed to allocate GPU visible-instance buffer: " + std::to_string(hr);
            return false;
        }

        D3D11_UNORDERED_ACCESS_VIEW_DESC visibleUavDesc = {};
        visibleUavDesc.Format = DXGI_FORMAT_R32_UINT;
        visibleUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        visibleUavDesc.Buffer.FirstElement = 0;
        visibleUavDesc.Buffer.NumElements = newCapacity * (sizeof(InstanceGPU) / sizeof(UINT));
        hr = m_dev->CreateUnorderedAccessView(visibleBuffer.Get(), &visibleUavDesc, &visibleUav);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create GPU visible-instance UAV: " + std::to_string(hr);
            return false;
        }

        m_visibleTrees = std::move(visibleBuffer);
        m_visibleTreesUAV = std::move(visibleUav);
        m_treeCullCapacity = newCapacity;
        return true;
    }

    bool Renderer::CreateGpuCullReadbacks()
    {
        D3D11_BUFFER_DESC stagingDesc = {};
        stagingDesc.ByteWidth = sizeof(DrawArgsIndirect);
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        D3D11_QUERY_DESC queryDesc = {};
        queryDesc.Query = D3D11_QUERY_EVENT;

        for (auto& speciesSlots : m_gpuCullReadbacks)
        {
            for (GpuCullReadback& slot : speciesSlots)
            {
                HRESULT hr = m_dev->CreateBuffer(&stagingDesc, nullptr, &slot.staging);
                if (FAILED(hr))
                {
                    m_lastError = "Failed to create asynchronous culling readback buffer: " + std::to_string(hr);
                    return false;
                }
                hr = m_dev->CreateQuery(&queryDesc, &slot.query);
                if (FAILED(hr))
                {
                    m_lastError = "Failed to create asynchronous culling query: " + std::to_string(hr);
                    return false;
                }
            }
        }
        return true;
    }

    void Renderer::QueueGpuCullReadback(UINT species, UINT sourceCount, UINT candidateCount)
    {
        if (species >= m_gpuCullReadbacks.size())
            return;

        auto& slots = m_gpuCullReadbacks[species];
        for (size_t offset = 0; offset < slots.size(); ++offset)
        {
            const size_t slotIndex = (m_nextGpuCullReadback[species] + offset) % slots.size();
            GpuCullReadback& slot = slots[slotIndex];
            if (slot.pending)
                continue;

            m_ctx->CopyResource(slot.staging.Get(), m_treeDrawArgs.Get());
            m_ctx->End(slot.query.Get());
            slot.sourceCount = sourceCount;
            slot.candidateCount = candidateCount;
            slot.frame = m_renderFrame;
            slot.worldEpoch = m_worldGeneration;
            slot.pending = true;
            m_nextGpuCullReadback[species] = (slotIndex + 1) % slots.size();
            return;
        }
        // A full ring only drops a diagnostic sample; rendering remains GPU-only.
    }

    void Renderer::PollGpuCullReadbacks()
    {
        for (UINT species = 0; species < m_gpuCullReadbacks.size(); ++species)
        {
            for (GpuCullReadback& slot : m_gpuCullReadbacks[species])
            {
                if (!slot.pending)
                    continue;

                BOOL complete = FALSE;
                const HRESULT queryHr = m_ctx->GetData(slot.query.Get(), &complete, sizeof(complete), D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (FAILED(queryHr))
                {
                    slot.pending = false;
                    continue;
                }
                if (queryHr == S_FALSE || !complete)
                    continue;

                D3D11_MAPPED_SUBRESOURCE mapped = {};
                const HRESULT mapHr = m_ctx->Map(slot.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
                if (SUCCEEDED(mapHr))
                {
                    const UINT* args = static_cast<const UINT*>(mapped.pData);
                    const UINT visibleCount = std::min(args[1], slot.candidateCount);
                    GpuCullSnapshot& snapshot = m_gpuCullSnapshots[species];
                    if (slot.worldEpoch == m_worldGeneration && (!snapshot.valid || slot.frame >= snapshot.frame))
                    {
                        snapshot.sourceCount = slot.sourceCount;
                        snapshot.candidateCount = slot.candidateCount;
                        snapshot.visibleCount = visibleCount;
                        snapshot.frame = slot.frame;
                        snapshot.valid = true;
                    }
                    m_ctx->Unmap(slot.staging.Get(), 0);
                }
                slot.pending = false;
            }
        }
        RefreshGpuCullStats();
    }

    void Renderer::RefreshGpuCullStats()
    {
        uint64_t culled = 0;
        uint64_t visible = 0;
        uint64_t candidates = 0;
        uint64_t indirect = 0;
        uint64_t oldestFrame = m_renderFrame;
        bool hasSamples = false;

        for (const GpuCullSnapshot& snapshot : m_gpuCullSnapshots)
        {
            if (!snapshot.valid)
                continue;
            hasSamples = true;
            const UINT visibleCount = std::min(snapshot.visibleCount,
                std::min(snapshot.candidateCount, snapshot.sourceCount));
            visible += visibleCount;
            candidates += std::min(snapshot.candidateCount, snapshot.sourceCount);
            culled += snapshot.sourceCount - visibleCount;
            indirect += snapshot.candidateCount > 0 ? 1 : 0;
            oldestFrame = std::min(oldestFrame, snapshot.frame);
        }

        m_stats.gpuCulledInstances = static_cast<uint32_t>(std::min<uint64_t>(culled, (std::numeric_limits<uint32_t>::max)()));
        m_stats.gpuCandidateInstances = static_cast<uint32_t>(std::min<uint64_t>(candidates, (std::numeric_limits<uint32_t>::max)()));
        m_stats.visibleInstances = static_cast<uint32_t>(std::min<uint64_t>(visible, (std::numeric_limits<uint32_t>::max)()));
        m_stats.drawCallsIndirect = static_cast<uint32_t>(indirect);
        m_stats.gpuStatsAgeFrames = hasSamples ? static_cast<uint32_t>(std::min<uint64_t>(m_renderFrame - oldestFrame, (std::numeric_limits<uint32_t>::max)())) : 0;
    }

    void Renderer::RefreshGpuCullingBufferMemoryStats()
    {
        uint64_t totalBytes = 0;
        uint64_t sourceBytes = 0;
        const auto addBufferSize = [&totalBytes](ID3D11Buffer* buffer, uint64_t* categoryBytes = nullptr)
        {
            if (!buffer)
                return;
            D3D11_BUFFER_DESC desc = {};
            buffer->GetDesc(&desc);
            totalBytes += desc.ByteWidth;
            if (categoryBytes)
                *categoryBytes += desc.ByteWidth;
        };

        for (const GpuCullInput& input : m_gpuCullInputs)
            for (const GpuCullInputBuffer& buffer : input.buffers)
                addBufferSize(buffer.buffer.Get(), &sourceBytes);
        for (const GpuCullCandidateInput& input : m_gpuCullCandidateInputs)
            addBufferSize(input.buffer.Get());
        addBufferSize(m_visibleTrees.Get());
        addBufferSize(m_treeCullParamsCB.Get());
        addBufferSize(m_treeDrawArgs.Get());
        addBufferSize(m_treeCounters.Get());
        for (const auto& speciesSlots : m_gpuCullReadbacks)
            for (const GpuCullReadback& slot : speciesSlots)
                addBufferSize(slot.staging.Get());

        m_stats.gpuCullingBufferBytes = totalBytes;
        m_stats.gpuInstanceSourceBufferBytes = sourceBytes;
    }

    void Renderer::RefreshWorldStreamingStats()
    {
        uint64_t residentBytes = 0;
        uint64_t backingBytes = 0;
        uint64_t totalBackingBytes = 0;
        uint64_t heightResidentBytes = 0;
        uint64_t metadataResidentBytes = 0;
        uint64_t residentCells = 0;
        uint64_t pendingCells = 0;

        if (m_world)
        {
            backingBytes = m_world->trees.BackingBytes() + m_world->rocks.BackingBytes();
            m_stats.heightFieldCpuResidentBytes = m_world->hf.CpuResidentBytes();
            m_stats.heightFieldBackingStoreBytes = m_world->hf.BackingBytes();
            heightResidentBytes = m_stats.heightFieldCpuResidentBytes;
            m_stats.pendingHeightTileLoads = m_world->hf.backing
                ? static_cast<uint32_t>((std::min<uint64_t>)(m_world->hf.backing->PendingTileCount(),
                    (std::numeric_limits<uint32_t>::max)())) : 0;
            const std::shared_ptr<WorldCellMetadataBacking>& metadata = m_world->cellMetadata;
            m_stats.sceneMetadataBackingBytes = metadata ? metadata->BackingBytes() : 0;
            m_stats.sceneMetadataResidentBytes = metadata ? metadata->ResidentBytes() : 0;
            metadataResidentBytes = m_stats.sceneMetadataResidentBytes;
            m_stats.sceneMetadataCacheBudgetBytes = metadata ? metadata->CacheBudgetBytes() : 0;
            m_stats.sceneMetadataLoads = metadata ? metadata->LoadCount() : 0;
            m_stats.sceneMetadataEvictions = metadata ? metadata->EvictionCount() : 0;
            m_stats.residentSceneMetadataCells = metadata ? metadata->ResidentCount() : 0;
            m_stats.pendingSceneMetadataCells = metadata ? metadata->PendingCount() : 0;
        }
        else
        {
            m_stats.heightFieldCpuResidentBytes = 0;
            m_stats.heightFieldBackingStoreBytes = 0;
            m_stats.pendingHeightTileLoads = 0;
            m_stats.sceneMetadataBackingBytes = 0;
            m_stats.sceneMetadataResidentBytes = 0;
            m_stats.sceneMetadataCacheBudgetBytes = 0;
            m_stats.sceneMetadataLoads = 0;
            m_stats.sceneMetadataEvictions = 0;
            m_stats.residentSceneMetadataCells = 0;
            m_stats.pendingSceneMetadataCells = 0;
        }

        for (const GpuCullResidency& residency : m_gpuCullResidency)
        {
            residentBytes += static_cast<uint64_t>(residency.data.inst.capacity()) * sizeof(Instance);
            residentBytes += static_cast<uint64_t>(residency.uploadBuild.data.inst.capacity()) * sizeof(Instance);
            residentBytes += residency.inFlightCpuBytes
                ? residency.inFlightCpuBytes->load(std::memory_order_relaxed) : 0;
            residentCells += static_cast<uint64_t>(std::count_if(
                residency.residentCellMask.begin(), residency.residentCellMask.end(),
                [](uint8_t resident) { return resident != 0; }));
            pendingCells += residency.pendingCellCount;
        }

        m_stats.cpuWorldResidentBytes = residentBytes;
        m_stats.cpuWorldResidentBudgetBytes = kCpuWorldCellResidentBudgetBytes;
        m_stats.worldBackingStoreBytes = backingBytes;
        totalBackingBytes = backingBytes + m_stats.heightFieldBackingStoreBytes +
            m_stats.sceneMetadataBackingBytes;
        m_stats.worldCpuResidentBytes = residentBytes + heightResidentBytes + metadataResidentBytes;
        m_stats.worldCpuResidentBudgetBytes = kWorldCpuResidencyBudgetBytes;
        m_stats.worldCpuBackingStoreBytes = totalBackingBytes;
        m_stats.worldGpuResidentBytes = m_stats.gpuInstanceSourceBufferBytes +
            m_stats.heightGpuMemoryBytes + m_stats.terrainChunkGpuBufferBytes;
        m_stats.worldGpuResidentBudgetBytes = kGpuInstanceSourceBufferBudgetBytes +
            kHeightGpuBudgetBytes + kTerrainChunkGpuBudgetBytes;
        m_stats.residentWorldCells = static_cast<uint32_t>(std::min<uint64_t>(
            residentCells, (std::numeric_limits<uint32_t>::max)()));
        m_stats.pendingWorldCellLoads = static_cast<uint32_t>(std::min<uint64_t>(
            pendingCells, (std::numeric_limits<uint32_t>::max)()));
        m_stats.worldCellLoads = m_worldCellLoads;
        m_stats.worldCellEvictions = m_worldCellEvictions;
    }

    void Renderer::UpdateHeightTilePrefetch(const View& camera, const CullResult* visibleTerrain)
    {
        if (!m_hf || m_hf->n <= 0 ||
            !(m_hf->cell > 0.0f) || !std::isfinite(m_hf->cell) ||
            !std::isfinite(camera.pos.x) || !std::isfinite(camera.pos.z))
            return;

        const double maxSample = static_cast<double>(m_hf->n - 1);
        const double sampleX = std::clamp(static_cast<double>(camera.pos.x) / m_hf->cell,
            0.0, maxSample);
        const double sampleZ = std::clamp(static_cast<double>(camera.pos.z) / m_hf->cell,
            0.0, maxSample);
        const int centerTileX = static_cast<int>(sampleX) / WorldHeightBackingFile::kTileSize;
        const int centerTileZ = static_cast<int>(sampleZ) / WorldHeightBackingFile::kTileSize;
        const int tileCount = (m_hf->n - 1) / WorldHeightBackingFile::kTileSize + 1;

        // Terrain culling is the authoritative source for tiles that can
        // contribute to the current image. Include every height tile touched
        // by a visible chunk, including the far edge sample shared with its
        // neighbour. The small camera window below still supplies predictive
        // coverage when the camera is moving toward terrain not visible yet.
        std::vector<uint64_t> visibleTileKeys;
        if (visibleTerrain && m_hf->chunks > 0 && m_hf->quads > 0)
        {
            const uint64_t chunkCount = static_cast<uint64_t>(m_hf->chunks) *
                static_cast<uint64_t>(m_hf->chunks);
            for (const std::vector<uint32_t>& lodChunks : visibleTerrain->terrain)
            {
                for (uint32_t chunkIndex : lodChunks)
                {
                    if (static_cast<uint64_t>(chunkIndex) >= chunkCount)
                        continue;
                    const int chunkX = static_cast<int>(chunkIndex %
                        static_cast<uint32_t>(m_hf->chunks));
                    const int chunkZ = static_cast<int>(chunkIndex /
                        static_cast<uint32_t>(m_hf->chunks));
                    const int sampleX0 = static_cast<int>(static_cast<int64_t>(chunkX) * m_hf->quads);
                    const int sampleZ0 = static_cast<int>(static_cast<int64_t>(chunkZ) * m_hf->quads);
                    const int sampleX1 = static_cast<int>((std::min)(static_cast<int64_t>(m_hf->n - 1),
                        static_cast<int64_t>(sampleX0) + m_hf->quads));
                    const int sampleZ1 = static_cast<int>((std::min)(static_cast<int64_t>(m_hf->n - 1),
                        static_cast<int64_t>(sampleZ0) + m_hf->quads));
                    const int tileX0 = sampleX0 / WorldHeightBackingFile::kTileSize;
                    const int tileZ0 = sampleZ0 / WorldHeightBackingFile::kTileSize;
                    const int tileX1 = sampleX1 / WorldHeightBackingFile::kTileSize;
                    const int tileZ1 = sampleZ1 / WorldHeightBackingFile::kTileSize;
                    for (int tileZ = tileZ0; tileZ <= tileZ1; ++tileZ)
                        for (int tileX = tileX0; tileX <= tileX1; ++tileX)
                            visibleTileKeys.push_back(static_cast<uint64_t>(tileZ) *
                                static_cast<uint64_t>(tileCount) + static_cast<uint64_t>(tileX));
                }
            }
            std::sort(visibleTileKeys.begin(), visibleTileKeys.end());
            visibleTileKeys.erase(std::unique(visibleTileKeys.begin(), visibleTileKeys.end()),
                visibleTileKeys.end());
        }

        // Direction is quantized so camera rotation can change queue priority
        // without rebuilding the request window for every small mouse movement.
        int direction = 8;
        const double forwardX = static_cast<double>(camera.fwd.x);
        const double forwardZ = static_cast<double>(camera.fwd.z);
        const double forwardLength = std::sqrt(forwardX * forwardX + forwardZ * forwardZ);
        if (std::isfinite(forwardLength) && forwardLength > 1.0e-4)
        {
            constexpr double kPi = 3.14159265358979323846;
            const double angle = std::atan2(forwardZ, forwardX);
            direction = static_cast<int>(std::llround(angle / (kPi / 4.0))) % 8;
            if (direction < 0) direction += 8;
        }

        if (centerTileX == m_heightPrefetchTileX && centerTileZ == m_heightPrefetchTileZ &&
            direction == m_heightPrefetchDirection && visibleTileKeys == m_heightVisibleTileKeys)
            return;

        static constexpr float kDiagonal = 0.70710678118f;
        static constexpr float kDirections[8][2] = {
            { 1.0f, 0.0f }, { kDiagonal, kDiagonal }, { 0.0f, 1.0f },
            { -kDiagonal, kDiagonal }, { -1.0f, 0.0f }, { -kDiagonal, -kDiagonal },
            { 0.0f, -1.0f }, { kDiagonal, -kDiagonal }
        };
        const float dirX = direction < 8 ? kDirections[direction][0] : 0.0f;
        const float dirZ = direction < 8 ? kDirections[direction][1] : 0.0f;

        struct Candidate
        {
            int tileX;
            int tileZ;
            float priority;
            bool visible;
        };
        std::vector<Candidate> candidates;
        candidates.reserve(25 + visibleTileKeys.size());
        for (int dz = -2; dz <= 2; ++dz)
        {
            for (int dx = -2; dx <= 2; ++dx)
            {
                const int tileX = centerTileX + dx;
                const int tileZ = centerTileZ + dz;
                if (tileX < 0 || tileZ < 0 || tileX >= tileCount || tileZ >= tileCount)
                    continue;

                const float distance = std::sqrt(static_cast<float>(dx * dx + dz * dz));
                const float forward = static_cast<float>(dx) * dirX + static_cast<float>(dz) * dirZ;
                candidates.push_back({ tileX, tileZ, distance - 0.85f * forward, false });
            }
        }
        for (uint64_t key : visibleTileKeys)
        {
            const int tileX = static_cast<int>(key % static_cast<uint64_t>(tileCount));
            const int tileZ = static_cast<int>(key / static_cast<uint64_t>(tileCount));
            const double dx = static_cast<double>(tileX) - centerTileX;
            const double dz = static_cast<double>(tileZ) - centerTileZ;
            const float distance = static_cast<float>(std::sqrt(dx * dx + dz * dz));
            const float forward = static_cast<float>(dx * dirX + dz * dirZ);
            candidates.push_back({ tileX, tileZ, distance - 0.85f * forward, true });
        }

        // Merge overlapping visible and predictive requests before sorting so
        // one popular tile cannot crowd the eight-entry CPU/GPU request window
        // with duplicate chunk references.
        std::stable_sort(candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b)
            {
                if (a.tileZ != b.tileZ) return a.tileZ < b.tileZ;
                return a.tileX < b.tileX;
            });
        std::vector<Candidate> uniqueCandidates;
        uniqueCandidates.reserve(candidates.size());
        for (const Candidate& candidate : candidates)
        {
            if (!uniqueCandidates.empty() &&
                uniqueCandidates.back().tileX == candidate.tileX &&
                uniqueCandidates.back().tileZ == candidate.tileZ)
            {
                Candidate& existing = uniqueCandidates.back();
                existing.visible = existing.visible || candidate.visible;
                existing.priority = (std::min)(existing.priority, candidate.priority);
            }
            else
            {
                uniqueCandidates.push_back(candidate);
            }
        }
        std::stable_sort(uniqueCandidates.begin(), uniqueCandidates.end(),
            [](const Candidate& a, const Candidate& b)
            {
                if (a.visible != b.visible) return a.visible > b.visible;
                if (a.priority != b.priority) return a.priority < b.priority;
                if (a.tileZ != b.tileZ) return a.tileZ < b.tileZ;
                return a.tileX < b.tileX;
            });

        // Visible terrain takes precedence; remaining slots preserve nearby
        // forward prefetch. Keep requests within the bounded CPU tile cache.
        const size_t requestCount = (std::min)(uniqueCandidates.size(),
            WorldHeightBackingFile::kCacheTileCount);
        std::vector<WorldHeightBackingFile::TileRequest> requests;
        requests.reserve(requestCount);
        uint32_t visibleRequestCount = 0;
        for (size_t i = 0; i < requestCount; ++i)
        {
            const Candidate& candidate = uniqueCandidates[i];
            requests.push_back({ candidate.tileX, candidate.tileZ, candidate.priority });
            visibleRequestCount += candidate.visible ? 1u : 0u;
        }
        m_heightPrefetchRequests = requests;
        m_heightVisibleTileKeys = std::move(visibleTileKeys);
        m_stats.requestedVisibleHeightTiles = visibleRequestCount;
        if (m_hf->backing)
            m_hf->backing->ReplacePendingTileRequests(requests);

        m_heightPrefetchTileX = centerTileX;
        m_heightPrefetchTileZ = centerTileZ;
        m_heightPrefetchDirection = direction;
    }

    void Renderer::UpdateHeightGpuResidency()
    {
        if (!m_ctx || !m_heightTileMap || !m_heightTileSRV || !m_heightTilesCB || !m_hf)
        {
            m_stats.residentHeightGpuTiles = 0;
            m_stats.residentVisibleHeightTiles = 0;
            m_stats.heightGpuMemoryBytes = 0;
            m_stats.heightGpuMemoryBudgetBytes = kHeightGpuBudgetBytes;
            return;
        }

        auto isRequested = [this](int tileX, int tileZ)
        {
            return std::any_of(m_heightPrefetchRequests.begin(), m_heightPrefetchRequests.end(),
                [tileX, tileZ](const WorldHeightBackingFile::TileRequest& request)
                {
                    return request.tileX == tileX && request.tileZ == tileZ;
                });
        };
        const uint64_t heightTileCount = m_hf->n > 0
            ? static_cast<uint64_t>((m_hf->n - 1) / WorldHeightBackingFile::kTileSize + 1)
            : 0;
        auto isVisible = [this, heightTileCount](int tileX, int tileZ)
        {
            if (tileX < 0 || tileZ < 0 || heightTileCount == 0)
                return false;
            const uint64_t key = static_cast<uint64_t>(tileZ) * heightTileCount +
                static_cast<uint64_t>(tileX);
            return std::binary_search(m_heightVisibleTileKeys.begin(),
                m_heightVisibleTileKeys.end(), key);
        };

        uint64_t uploadedThisFrame = 0;
        for (const WorldHeightBackingFile::TileRequest& request : m_heightPrefetchRequests)
        {
            HeightGpuTile* resident = nullptr;
            for (HeightGpuTile& tile : m_heightGpuTiles)
            {
                if (tile.valid && tile.tileX == request.tileX && tile.tileZ == request.tileZ)
                {
                    resident = &tile;
                    break;
                }
            }
            if (resident)
            {
                resident->lastUse = ++m_heightGpuClock;
                continue;
            }

            constexpr uint64_t tileBytes =
                WorldHeightBackingFile::kSamplesPerTile * sizeof(uint16_t);
            if (uploadedThisFrame + tileBytes > kHeightGpuTileUploadBudgetBytesPerFrame)
                break;

            std::array<uint16_t, WorldHeightBackingFile::kSamplesPerTile> samples = {};
            if (!m_hf->CopyTileTo(request.tileX, request.tileZ, samples))
                continue; // The backing worker has not made this CPU tile resident yet.

            size_t slotIndex = m_heightGpuTiles.size();
            for (size_t i = 0; i < m_heightGpuTiles.size(); ++i)
            {
                if (!m_heightGpuTiles[i].valid)
                {
                    slotIndex = i;
                    break;
                }
            }
            if (slotIndex == m_heightGpuTiles.size())
            {
                uint64_t oldestUse = (std::numeric_limits<uint64_t>::max)();
                for (size_t i = 0; i < m_heightGpuTiles.size(); ++i)
                {
                    const HeightGpuTile& tile = m_heightGpuTiles[i];
                    if (!isRequested(tile.tileX, tile.tileZ) && tile.lastUse < oldestUse)
                    {
                        oldestUse = tile.lastUse;
                        slotIndex = i;
                    }
                }
            }
            if (slotIndex == m_heightGpuTiles.size())
                break; // All physical slices are still part of this camera window.

            HeightGpuTile& slot = m_heightGpuTiles[slotIndex];
            if (slot.valid)
                ++m_heightGpuTileEvictions;

            D3D11_BOX tileBox = {};
            tileBox.left = 0;
            tileBox.right = WorldHeightBackingFile::kTileSize;
            tileBox.top = 0;
            tileBox.bottom = WorldHeightBackingFile::kTileSize;
            tileBox.front = 0;
            tileBox.back = 1;
            const UINT subresource = D3D11CalcSubresource(0, static_cast<UINT>(slotIndex), 1);
            m_ctx->UpdateSubresource(m_heightTileMap.Get(), subresource, &tileBox,
                samples.data(), WorldHeightBackingFile::kTileSize * sizeof(uint16_t), 0);

            slot.tileX = request.tileX;
            slot.tileZ = request.tileZ;
            slot.lastUse = ++m_heightGpuClock;
            slot.valid = true;
            ++m_heightGpuTileUploads;
            m_heightGpuTileUploadBytes += tileBytes;
            uploadedThisFrame += tileBytes;
        }

        HeightTilesCB tileConstants = {};
        uint32_t residentCount = 0;
        uint32_t residentVisibleCount = 0;
        for (size_t i = 0; i < m_heightGpuTiles.size(); ++i)
        {
            const HeightGpuTile& tile = m_heightGpuTiles[i];
            tileConstants.tileCoords[i][0] = tile.valid ? tile.tileX : -1;
            tileConstants.tileCoords[i][1] = tile.valid ? tile.tileZ : -1;
            tileConstants.tileCoords[i][2] = tile.valid ? 1 : 0;
            tileConstants.tileCoords[i][3] = 0;
            residentCount += tile.valid ? 1u : 0u;
            residentVisibleCount += tile.valid && isVisible(tile.tileX, tile.tileZ) ? 1u : 0u;
        }

        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const HRESULT mapHr = m_ctx->Map(m_heightTilesCB.Get(), 0,
            D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (SUCCEEDED(mapHr))
        {
            std::memcpy(mapped.pData, &tileConstants, sizeof(tileConstants));
            m_ctx->Unmap(m_heightTilesCB.Get(), 0);
        }
        else
        {
            m_lastError = "Could not update GPU height-tile constants: " + std::to_string(mapHr);
        }

        m_stats.residentHeightGpuTiles = residentCount;
        m_stats.residentVisibleHeightTiles = residentVisibleCount;
        m_stats.heightGpuTileUploads = m_heightGpuTileUploads;
        m_stats.heightGpuTileUploadBytes = m_heightGpuTileUploadBytes;
        m_stats.heightGpuTileEvictions = m_heightGpuTileEvictions;
        m_stats.heightGpuMemoryBytes = static_cast<uint64_t>(m_heightOverviewSize) *
            m_heightOverviewSize * sizeof(uint16_t) + kHeightGpuTileArrayBytes;
        m_stats.heightGpuMemoryBudgetBytes = kHeightGpuBudgetBytes;
    }

    void Renderer::SetWorld(World& world)
    {
        WaitForGpuCullResidencyBuilds();
        m_world = &world;
        m_hf = &world.hf;
        m_heightPrefetchTileX = -1;
        m_heightPrefetchTileZ = -1;
        m_heightPrefetchDirection = -1;
        m_heightPrefetchRequests.clear();
        m_heightVisibleTileKeys.clear();
        CreateHeightFieldTexture(world.hf);
        MarkWorldInstancesDirty();
    }

    void Renderer::SetHeightField(HeightField& hf)
    {
        if (m_hf == &hf)
            return;
        m_hf = &hf;
        m_heightPrefetchTileX = -1;
        m_heightPrefetchTileZ = -1;
        m_heightPrefetchDirection = -1;
        m_heightPrefetchRequests.clear();
        m_heightVisibleTileKeys.clear();
        CreateHeightFieldTexture(hf);
    }

    void Renderer::WaitForGpuCullResidencyBuilds()
    {
        for (GpuCullResidency& residency : m_gpuCullResidency)
        {
            if (!residency.buildPending)
                continue;
            try
            {
                residency.pendingBuild.wait();
                (void)residency.pendingBuild.get();
            }
            catch (...)
            {
                // Teardown and world replacement only need the worker to stop;
                // the next render will report any new build failure.
            }
            residency.buildPending = false;
            residency.pendingCellCount = 0;
            if (residency.inFlightCpuBytes)
                residency.inFlightCpuBytes->store(0, std::memory_order_relaxed);
        }
    }

    void Renderer::MarkWorldInstancesDirty()
    {
        WaitForGpuCullResidencyBuilds();
        ++m_worldGeneration;
        if (m_worldGeneration == 0)
            ++m_worldGeneration;
        // World instance source changed: invalidate HLOD CPU/GPU proxies tied to old data.
        m_hlodCache.Shutdown();
        m_hlodCacheInitialized = false;
        InvalidateHLODProxyState();

        for (GpuCullResidency& residency : m_gpuCullResidency)
        {
            residency.valid = false;
            residency.uploadBuild = GpuCullResidencyBuild{};
            residency.uploadOffsetBytes = 0;
            residency.uploadPending = false;
            residency.pendingCellCount = 0;
        }

        m_gpuCullSnapshots = {};
        RefreshGpuCullStats();
    }

    bool Renderer::SetTreeCullInstanceCount(UINT candidateCount, UINT sourceCount,
        UINT species, UINT lodIndex, float minDistance, float maxDistance, float totalMaxDistance, bool useCandidateIndices)
    {
        if (species >= m_worldInstanceLods.size() || lodIndex >= m_worldInstanceLods[species].size())
        {
            m_lastError = "World vegetation LOD is unavailable";
            return false;
        }
        const WorldMeshLod& meshLod = m_worldInstanceLods[species][lodIndex];
        if (meshLod.indexCount == 0 || !meshLod.vb || !meshLod.ib)
        {
            m_lastError = "World vegetation mesh is unavailable";
            return false;
        }
        m_treeCullParams.instanceCount = candidateCount;
        m_treeCullParams.indexCount = meshLod.indexCount;
        m_treeCullParams.outputCapacity = m_treeCullCapacity;
        m_treeCullParams.sourceInstanceCount = sourceCount;
        m_treeCullParams.useCandidateIndices = useCandidateIndices ? 1u : 0u;
        m_treeCullParams.lodIndex = lodIndex;
        m_treeCullParams.lodMinDist = (std::max)(minDistance, 0.0f);
        m_treeCullParams.lodMaxDist = (std::max)(maxDistance, m_treeCullParams.lodMinDist);
        // Fade width is interpreted by the shader as a boundary hint; shader computes
        // per-boundary widths so adjacent bands match (prevents holes/double-draw).
        m_treeCullParams.lodFadeWidth = (lodIndex == 0) ? 0.0f : std::clamp(m_treeCullParams.lodMinDist * 0.08f, 8.0f, 28.0f);
        m_treeCullParams.maxDist = (std::max)(totalMaxDistance, m_treeCullParams.lodMaxDist);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const HRESULT hr = m_ctx->Map(m_treeCullParamsCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr))
        {
            m_lastError = "Failed to update tree culling constants: " + std::to_string(hr);
            return false;
        }
        memcpy(mapped.pData, &m_treeCullParams, sizeof(m_treeCullParams));
        m_ctx->Unmap(m_treeCullParamsCB.Get(), 0);
        return true;
    }

    bool Renderer::BuildGpuCullResidency(const InstanceSet& instanceSet, UINT species,
        const Vec3& cameraPosition, const Vec3& cameraForward, float maxDistance)
    {
        if (species >= m_gpuCullResidency.size() || !m_world)
            return false;

        const int chunks = m_world->hf.chunks;
        const double cellWidth = static_cast<double>(m_world->hf.quads) * m_world->hf.cell;
        const size_t sourceInstanceCount = static_cast<size_t>(instanceSet.SourceInstanceCount());
        const size_t expectedCells = chunks > 0 ? static_cast<size_t>(chunks) * chunks : 0;
        if (chunks <= 0 || !(cellWidth > 0.0) || !std::isfinite(cellWidth) ||
            (instanceSet.cells.size() != expectedCells &&
                (!m_world->cellMetadata || m_world->cellMetadata->BackingBytes() !=
                    static_cast<uint64_t>(expectedCells) * sizeof(WorldCellMetadata))))
        {
            m_lastError = "World instance cells do not match the active height field";
            return false;
        }

        const bool finiteCamera = std::isfinite(cameraPosition.x) && std::isfinite(cameraPosition.z);
        const double distance = std::isfinite(maxDistance)
            ? std::max(static_cast<double>(maxDistance), 0.0)
            : std::numeric_limits<double>::infinity();
        const auto cellCoordinate = [cellWidth](float position)
        {
            const double value = std::floor(static_cast<double>(position) / cellWidth);
            const double limit = static_cast<double>((std::numeric_limits<int64_t>::max)() / 4);
            return static_cast<int64_t>(std::max(-limit, std::min(value, limit)));
        };
        const int64_t centerCellX = finiteCamera ? cellCoordinate(cameraPosition.x) : 0;
        const int64_t centerCellZ = finiteCamera ? cellCoordinate(cameraPosition.z) : 0;

        GpuCullResidency& residency = m_gpuCullResidency[species];

        int x0 = 0;
        int z0 = 0;
        int x1 = chunks - 1;
        int z1 = chunks - 1;
        if (finiteCamera && std::isfinite(distance))
        {
            // Small predictive margin: preload one extra cell ring so zoom/camera motion
            // doesn't expose unloaded cells before residency swap completes.
            const double radiusValue = std::ceil(distance / cellWidth) + 2.0;
            const int64_t radiusCells = static_cast<int64_t>(std::min(radiusValue,
                static_cast<double>((std::numeric_limits<int64_t>::max)() / 4)));
            const int64_t minX = std::max<int64_t>(0, centerCellX - radiusCells);
            const int64_t minZ = std::max<int64_t>(0, centerCellZ - radiusCells);
            const int64_t maxX = std::min<int64_t>(chunks - 1, centerCellX + radiusCells);
            const int64_t maxZ = std::min<int64_t>(chunks - 1, centerCellZ + radiusCells);
            if (minX > maxX || minZ > maxZ)
            {
                x0 = 1; x1 = 0;
                z0 = 1; z1 = 0;
            }
            else
            {
                x0 = static_cast<int>(minX); x1 = static_cast<int>(maxX);
                z0 = static_cast<int>(minZ); z1 = static_cast<int>(maxZ);
            }
        }

        const bool sourceUnchanged = residency.valid &&
            residency.worldGeneration == m_worldGeneration &&
            residency.sourceData == instanceSet.inst.data() &&
            residency.sourceCount == sourceInstanceCount &&
            residency.maxDistance == distance && residency.cellWidth == cellWidth;

        // The requested cell window depends on the camera's cell, not its
        // sub-cell motion. Avoid rebuilding/comparing a world-sized cell mask
        // every frame while the camera remains in the same cell.
        if (sourceUnchanged && !residency.uploadPending &&
            centerCellX == residency.centerCellX && centerCellZ == residency.centerCellZ)
            return true;

        const double cameraCellMinX = static_cast<double>(centerCellX) * cellWidth;
        const double cameraCellMinZ = static_cast<double>(centerCellZ) * cellWidth;
        const double cameraCellMaxX = cameraCellMinX + cellWidth;
        const double cameraCellMaxZ = cameraCellMinZ + cellWidth;
        const double maxDistanceSquared = distance * distance;
        const auto cellIsResident = [&](int x, int z)
        {
            if (!finiteCamera || !std::isfinite(distance))
                return true;

            const double cellMinX = static_cast<double>(x) * cellWidth;
            const double cellMinZ = static_cast<double>(z) * cellWidth;
            const double cellMaxX = cellMinX + cellWidth;
            const double cellMaxZ = cellMinZ + cellWidth;
            const double dx = cellMaxX < cameraCellMinX ? cameraCellMinX - cellMaxX
                : (cellMinX > cameraCellMaxX ? cellMinX - cameraCellMaxX : 0.0);
            const double dz = cellMaxZ < cameraCellMinZ ? cameraCellMinZ - cellMaxZ
                : (cellMinZ > cameraCellMaxZ ? cellMinZ - cameraCellMaxZ : 0.0);
            return dx * dx + dz * dz <= maxDistanceSquared;
        };

        std::vector<uint8_t> targetCellMask(expectedCells, 0);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x)
                if (cellIsResident(x, z))
                    targetCellMask[static_cast<size_t>(z) * chunks + x] = 1;

        // CPU packing completes independently. Keep the currently drawable
        // generation until a replacement has been uploaded in full.
        if (residency.buildPending &&
            residency.pendingBuild.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            GpuCullResidencyBuild completed;
            try
            {
                completed = residency.pendingBuild.get();
            }
            catch (const std::exception& error)
            {
                m_lastError = std::string("Background world-cell build failed: ") + error.what();
            }
            catch (...)
            {
                m_lastError = "Background world-cell build failed";
            }
            residency.buildPending = false;
            residency.inFlightCpuBytes->store(0, std::memory_order_relaxed);
            residency.pendingCellCount = 0;

            if (completed.error.empty() &&
                completed.worldGeneration == m_worldGeneration &&
                completed.sourceData == instanceSet.inst.data() &&
                completed.sourceCount == sourceInstanceCount &&
                completed.maxDistance == distance && completed.cellWidth == cellWidth &&
                completed.centerCellX == centerCellX && completed.centerCellZ == centerCellZ &&
                completed.targetCellMask == targetCellMask)
            {
                residency.uploadBuild = std::move(completed);
                residency.uploadOffsetBytes = 0;
                residency.uploadPending = true;
                residency.pendingCellCount = static_cast<uint32_t>(std::count(
                    residency.uploadBuild.residentCellMask.begin(),
                    residency.uploadBuild.residentCellMask.end(), uint8_t(1)));
            }
            else if (!completed.error.empty())
            {
                m_lastError = completed.error;
            }
        }

        if (sourceUnchanged && residency.targetCellMask == targetCellMask)
        {
            // A camera can return to the old window before its replacement is
            // ready. Drop that obsolete replacement and keep the active set.
            if (residency.uploadPending)
            {
                residency.uploadBuild = GpuCullResidencyBuild{};
                residency.uploadOffsetBytes = 0;
                residency.uploadPending = false;
                residency.pendingCellCount = 0;
            }
            // Cell-boundary crossings that preserve the selected cells do no
            // new packing or upload work.
            residency.centerCellX = centerCellX;
            residency.centerCellZ = centerCellZ;
            return true;
        }

        if (residency.uploadPending)
        {
            const GpuCullResidencyBuild& build = residency.uploadBuild;
            const bool uploadStillCurrent =
                build.worldGeneration == m_worldGeneration &&
                build.sourceData == instanceSet.inst.data() &&
                build.sourceCount == sourceInstanceCount &&
                build.maxDistance == distance && build.cellWidth == cellWidth &&
                build.centerCellX == centerCellX && build.centerCellZ == centerCellZ &&
                build.targetCellMask == targetCellMask;
            if (!uploadStillCurrent)
            {
                residency.uploadBuild = GpuCullResidencyBuild{};
                residency.uploadOffsetBytes = 0;
                residency.uploadPending = false;
                residency.pendingCellCount = 0;
            }
            else
            {
                GpuCullInput& inputOwner = m_gpuCullInputs[species];
                const UINT stagingIndex = 1u - inputOwner.activeBuffer;
                GpuCullInputBuffer& staging = inputOwner.buffers[stagingIndex];
                const size_t stagedCount = residency.uploadBuild.data.inst.size();

                // The inactive buffer may still be read by queued GPU work
                // from its previous turn as the active buffer. Poll its event
                // query without flushing or waiting on the render thread.
                if (stagedCount > 0 && !staging.lastUseFence)
                {
                    D3D11_QUERY_DESC queryDesc = {};
                    queryDesc.Query = D3D11_QUERY_EVENT;
                    const HRESULT queryHr = m_dev->CreateQuery(&queryDesc, &staging.lastUseFence);
                    if (FAILED(queryHr))
                    {
                        m_lastError = "Failed to create GPU source-buffer retirement query: " +
                            std::to_string(queryHr);
                        return true;
                    }
                }

                if (stagedCount > 0 && staging.everUsed && !staging.lastUseFenceIssued)
                {
                    m_ctx->End(staging.lastUseFence.Get());
                    staging.lastUseFenceIssued = true;
                }

                if (stagedCount > 0 && staging.lastUseFenceIssued)
                {
                    BOOL retired = FALSE;
                    const HRESULT fenceHr = m_ctx->GetData(staging.lastUseFence.Get(),
                        &retired, sizeof(retired), D3D11_ASYNC_GETDATA_DONOTFLUSH);
                    if (FAILED(fenceHr))
                    {
                        m_lastError = "Failed to poll GPU source-buffer retirement: " + std::to_string(fenceHr);
                        return true;
                    }
                    if (fenceHr == S_FALSE || !retired)
                        return true;
                    staging.lastUseFenceIssued = false;
                    staging.everUsed = false;
                }

                if (stagedCount > (std::numeric_limits<UINT>::max)())
                {
                    m_lastError = "Staged tree/rock instance count exceeds the renderer limit";
                    residency.uploadBuild = GpuCullResidencyBuild{};
                    residency.uploadOffsetBytes = 0;
                    residency.uploadPending = false;
                    residency.pendingCellCount = 0;
                    return true;
                }

                if (stagedCount > 0 &&
                    !EnsureGpuCullInputCapacity(staging, static_cast<UINT>(stagedCount)))
                    return true;

                const uint64_t totalBytes = static_cast<uint64_t>(stagedCount) * sizeof(InstanceGPU);
                const uint64_t remainingFrameBudget = std::min(
                    kGpuInstanceUploadBudgetBytesPerFrame - m_gpuSourceUploadBytesThisFrame,
                    kGpuInstanceUploadBudgetBytesPerSpeciesPerFrame -
                        m_gpuSourceUploadBytesBySpeciesThisFrame[species]);
                const uint64_t remainingBuildBytes = totalBytes - residency.uploadOffsetBytes;
                uint64_t uploadBytes = std::min(remainingFrameBudget, remainingBuildBytes);
                uploadBytes -= uploadBytes % sizeof(InstanceGPU);
                if (uploadBytes > 0)
                {
                    D3D11_BOX uploadBox = {};
                    uploadBox.left = static_cast<UINT>(residency.uploadOffsetBytes);
                    uploadBox.right = static_cast<UINT>(residency.uploadOffsetBytes + uploadBytes);
                    uploadBox.top = 0;
                    uploadBox.bottom = 1;
                    uploadBox.front = 0;
                    uploadBox.back = 1;
                    const auto* source = residency.uploadBuild.data.inst.data() +
                        residency.uploadOffsetBytes / sizeof(InstanceGPU);
                    m_ctx->UpdateSubresource(staging.buffer.Get(), 0, &uploadBox,
                        source, 0, 0);
                    residency.uploadOffsetBytes += uploadBytes;
                    m_gpuSourceUploadBytesThisFrame += uploadBytes;
                    m_gpuSourceUploadBytesBySpeciesThisFrame[species] += uploadBytes;
                    m_stats.gpuInstanceSourceUploadBytes += uploadBytes;
                    m_stats.gpuInstanceSourceUploadBytesThisFrame += uploadBytes;
                    m_stats.gpuInstanceSourceUploadBytesBySpeciesThisFrame[species] += uploadBytes;
                }

                if (residency.uploadOffsetBytes < totalBytes)
                    return true;

                // Publish CPU metadata and the completely uploaded GPU buffer
                // together. Until this point rendering continues from the old
                // active buffer and its matching cell ranges.
                const std::vector<uint8_t>& oldMask = residency.residentCellMask;
                const std::vector<uint8_t>& newMask = residency.uploadBuild.residentCellMask;
                const size_t maskCount = (std::max)(oldMask.size(), newMask.size());
                for (size_t cell = 0; cell < maskCount; ++cell)
                {
                    const bool wasResident = cell < oldMask.size() && oldMask[cell] != 0;
                    const bool nowResident = cell < newMask.size() && newMask[cell] != 0;
                    if (nowResident && !wasResident) ++m_worldCellLoads;
                    if (wasResident && !nowResident) ++m_worldCellEvictions;
                }
                residency.data = std::move(residency.uploadBuild.data);
                residency.residentCellMask = std::move(residency.uploadBuild.residentCellMask);
                residency.targetCellMask = std::move(residency.uploadBuild.targetCellMask);
                residency.sourceData = residency.uploadBuild.sourceData;
                residency.sourceCount = residency.uploadBuild.sourceCount;
                residency.worldGeneration = residency.uploadBuild.worldGeneration;
                residency.centerCellX = residency.uploadBuild.centerCellX;
                residency.centerCellZ = residency.uploadBuild.centerCellZ;
                residency.maxDistance = residency.uploadBuild.maxDistance;
                residency.cellWidth = residency.uploadBuild.cellWidth;
                residency.valid = true;

                inputOwner.activeBuffer = stagingIndex;
                staging.sourceData = residency.data.inst.data();
                staging.sourceCount = residency.data.inst.size();
                staging.uploaded = true;
                if (totalBytes > 0)
                    ++m_stats.gpuInstanceSourceUploads;
                ++m_stats.gpuResidencyRebuilds;
                residency.uploadBuild = GpuCullResidencyBuild{};
                residency.uploadOffsetBytes = 0;
                residency.uploadPending = false;
                residency.pendingCellCount = 0;
                return true;
            }
        }

        if (residency.buildPending)
            return true;

        // Keep one CPU replacement set in flight at a time. This bounds the
        // retained records to the active species sets plus one replacement,
        // while each backing-file read still runs off the render thread.
        for (size_t otherSpecies = 0; otherSpecies < m_gpuCullResidency.size(); ++otherSpecies)
        {
            if (otherSpecies == species)
                continue;
            const GpuCullResidency& other = m_gpuCullResidency[otherSpecies];
            if (other.buildPending || other.uploadPending)
                return true;
        }

        const InstanceSet* sourceSet = &instanceSet;
        const std::shared_ptr<WorldInstanceBackingFile> sourceBacking = instanceSet.backing;
        const std::shared_ptr<WorldCellMetadataBacking> sourceMetadata = m_world->cellMetadata;
        const uint64_t worldGeneration = m_worldGeneration;
        const Vec3 forward = cameraForward;
        const Vec3 camera = cameraPosition;
        uint64_t activeCpuBytes = 0;
        for (const GpuCullResidency& active : m_gpuCullResidency)
            activeCpuBytes += static_cast<uint64_t>(active.data.inst.capacity()) * sizeof(Instance);
        const uint64_t availableCpuBytes = activeCpuBytes < kCpuWorldCellResidentBudgetBytes
            ? kCpuWorldCellResidentBudgetBytes - activeCpuBytes : 0;
        const uint64_t speciesInstanceLimit = species == 0
            ? kTreeGpuResidentInstanceLimit : kRockGpuResidentInstanceLimit;
        const uint32_t instanceLimit = static_cast<uint32_t>(std::min<uint64_t>(
            speciesInstanceLimit, availableCpuBytes / sizeof(Instance)));
        if (instanceLimit == 0)
            return true;
        const auto inFlightCpuBytes = residency.inFlightCpuBytes;
        residency.pendingCellCount = static_cast<uint32_t>(std::min<size_t>(
            static_cast<size_t>(std::count(targetCellMask.begin(), targetCellMask.end(), uint8_t(1))),
            (std::numeric_limits<uint32_t>::max)()));
        try
        {
            residency.pendingBuild = std::async(std::launch::async,
                [sourceSet, targetCellMask = std::move(targetCellMask), expectedCells, chunks,
                 cellWidth, distance, centerCellX, centerCellZ, worldGeneration,
                 camera, forward, instanceLimit, inFlightCpuBytes, sourceBacking, sourceMetadata,
                 species]() mutable
                {
                    GpuCullResidencyBuild built;
                    built.targetCellMask = targetCellMask;
                    built.sourceData = sourceSet->inst.data();
                    built.sourceCount = static_cast<size_t>(sourceSet->SourceInstanceCount());
                    built.worldGeneration = worldGeneration;
                    built.centerCellX = centerCellX;
                    built.centerCellZ = centerCellZ;
                    built.maxDistance = distance;
                    built.cellWidth = cellWidth;
                    built.data.cells.assign(expectedCells, CellRange{});
                    built.residentCellMask.assign(expectedCells, 0);

                    std::ifstream backingInput;
                    if (sourceBacking)
                    {
                        backingInput.open(sourceBacking->path, std::ios::binary | std::ios::in);
                        if (!backingInput)
                        {
                            built.error = "Could not open the world-cell backing file for streaming";
                            return built;
                        }
                    }
                    std::ifstream metadataInput;
                    const bool metadataFromVector = sourceSet->cells.size() == expectedCells;
                    if (!metadataFromVector)
                    {
                        if (!sourceMetadata)
                        {
                            built.error = "Scene-metadata backing is unavailable for world-cell loading";
                            return built;
                        }
                        metadataInput.open(sourceMetadata->Path(), std::ios::binary | std::ios::in);
                        if (!metadataInput)
                        {
                            built.error = "Could not open scene metadata for world-cell loading";
                            return built;
                        }
                    }

                    struct CellPriority { size_t index; CellRange range; double score; };
                    std::vector<CellPriority> cells;
                    cells.reserve(expectedCells);
                    double forwardX = forward.x;
                    double forwardZ = forward.z;
                    const double forwardLength = std::sqrt(forwardX * forwardX + forwardZ * forwardZ);
                    if (std::isfinite(forwardLength) && forwardLength > 1.0e-6)
                    {
                        forwardX /= forwardLength;
                        forwardZ /= forwardLength;
                    }
                    else
                    {
                        forwardX = 0.0;
                        forwardZ = 0.0;
                    }

                    for (size_t index = 0; index < expectedCells; ++index)
                    {
                        if (!targetCellMask[index])
                            continue;
                        CellRange range{};
                        if (metadataFromVector)
                        {
                            range = sourceSet->cells[index];
                        }
                        else
                        {
                            WorldCellMetadata metadata{};
                            if (!sourceMetadata->ReadCellAt(metadataInput, index, metadata))
                            {
                                built.error = "Could not read a world cell's scene metadata";
                                return built;
                            }
                            range = species == 0 ? metadata.trees : metadata.rocks;
                        }
                        if (range.first > built.sourceCount ||
                            range.count > built.sourceCount - range.first)
                        {
                            built.error = "World instance cell range exceeds its source data";
                            return built;
                        }
                        if (range.count == 0)
                            continue;
                        const int x = static_cast<int>(index % static_cast<size_t>(chunks));
                        const int z = static_cast<int>(index / static_cast<size_t>(chunks));
                        const double dx = (static_cast<double>(x) + 0.5) * cellWidth - camera.x;
                        const double dz = (static_cast<double>(z) + 0.5) * cellWidth - camera.z;
                        const double distanceToCell = std::sqrt(dx * dx + dz * dz);
                        const double forwardDistance = dx * forwardX + dz * forwardZ;
                        const double behindPenalty = forwardDistance < -cellWidth * 0.25 ? cellWidth : 0.0;
                        const double frontCredit = std::min((std::max)(forwardDistance, 0.0), cellWidth * 2.0) * 0.15;
                        cells.push_back({ index, range,
                            distanceToCell + behindPenalty - frontCredit });
                    }
                    std::stable_sort(cells.begin(), cells.end(),
                        [](const CellPriority& a, const CellPriority& b)
                        {
                            if (a.score != b.score) return a.score < b.score;
                            return a.index < b.index;
                        });

                    uint64_t residentCount = 0;
                    for (const CellPriority& cell : cells)
                    {
                        if (cell.range.count <= instanceLimit - residentCount)
                            residentCount += cell.range.count;
                    }
                    built.data.inst.reserve(static_cast<size_t>(residentCount));
                    inFlightCpuBytes->store(
                        static_cast<uint64_t>(built.data.inst.capacity()) * sizeof(Instance),
                        std::memory_order_relaxed);
                    residentCount = 0;
                    for (const CellPriority& cell : cells)
                    {
                        if (cell.range.count > instanceLimit - residentCount) continue;
                        const CellRange& sourceRange = cell.range;
                        CellRange residentRange;
                        residentRange.first = static_cast<uint32_t>(built.data.inst.size());
                        residentRange.count = sourceRange.count;
                        if (sourceBacking)
                        {
                            const uint64_t byteOffset = static_cast<uint64_t>(sourceRange.first) * sizeof(Instance);
                            const uint64_t byteCount = static_cast<uint64_t>(sourceRange.count) * sizeof(Instance);
                            if (byteOffset > static_cast<uint64_t>((std::numeric_limits<std::streamoff>::max)()) ||
                                byteCount > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
                            {
                                built.error = "World-cell backing range exceeds the file reader limit";
                                return built;
                            }
                            backingInput.clear();
                            backingInput.seekg(static_cast<std::streamoff>(byteOffset), std::ios::beg);
                            if (!backingInput)
                            {
                                built.error = "Could not seek to a world-cell backing record";
                                return built;
                            }
                            const size_t oldSize = built.data.inst.size();
                            built.data.inst.resize(oldSize + sourceRange.count);
                            backingInput.read(reinterpret_cast<char*>(built.data.inst.data() + oldSize),
                                static_cast<std::streamsize>(byteCount));
                            if (!backingInput)
                            {
                                built.error = "Could not read a complete world-cell backing record";
                                return built;
                            }
                        }
                        else
                        {
                            const auto first = sourceSet->inst.begin() + sourceRange.first;
                            built.data.inst.insert(built.data.inst.end(), first, first + sourceRange.count);
                        }
                        built.data.cells[cell.index] = residentRange;
                        built.residentCellMask[cell.index] = 1;
                        residentCount += sourceRange.count;
                        inFlightCpuBytes->store(
                            static_cast<uint64_t>(built.data.inst.capacity()) * sizeof(Instance),
                            std::memory_order_relaxed);
                    }
                    return built;
                });
            residency.buildPending = true;
        }
        catch (const std::exception& error)
        {
            residency.pendingCellCount = 0;
            m_lastError = std::string("Could not start background world-cell loading: ") + error.what();
            return false;
        }
        catch (...)
        {
            residency.pendingCellCount = 0;
            m_lastError = "Could not start background world-cell loading";
            return false;
        }
        return true;
    }

    void Renderer::GetSpeciesLodBand(UINT species, UINT lodIndex, float& minDistance, float& maxDistance) const
    {
        minDistance = 0.0f;
        maxDistance = 0.0f;
        if (species == 0)
        {
            const float d0 = (std::max)(m_cull.treeLod[0], 0.0f);
            const float d1 = (std::max)(m_cull.treeLod[1], d0);
            const float d2 = (std::max)(m_cull.treeLod[2], d1);
            if (lodIndex == 0) { minDistance = 0.0f; maxDistance = d0; }
            else if (lodIndex == 1) { minDistance = d0; maxDistance = d1; }
            else { minDistance = d1; maxDistance = d2; }
            return;
        }

        const float d0 = (std::max)(m_cull.rockLod[0], 0.0f);
        const float d1 = (std::max)(m_cull.rockLod[1], d0);
        if (lodIndex == 0) { minDistance = 0.0f; maxDistance = d0; }
        else { minDistance = d0; maxDistance = d1; }
    }

    // ------------------------------------------------------------------------
    // Stage 4 HLOD (renderer-side integration, conservative)
    // ------------------------------------------------------------------------
    void Renderer::InvalidateHLODProxyState()
    {
        m_hlodPendingUploads.clear();
        m_hlodGpu.clear();
        m_hlodSelection.selectedMask.clear();
        m_hlodSelection.selectedCells.clear();
        m_hlodSelection.treeCoveredMask.clear();
        m_hlodSelection.rockCoveredMask.clear();
        m_hlodSelection.coveredCells.clear();
        m_hlodSelection.srcTreeCells.clear();
        m_hlodSelection.srcRockCells.clear();
        m_hlodDrawPartsScratch.clear();
        m_hlodGpuBytes = 0;
        m_hlodUploadBytesThisFrame = 0;
        m_hlodGpuEvictions = 0;
        m_stats.hlodUploadBytesThisFrame = 0;
        m_stats.hlodGpuBytes = 0;
        m_stats.hlodGpuResident = 0;
        m_stats.hlodGpuEvictions = 0;
    }

    void Renderer::EnsureHLODCacheInitialized()
    {
        if (!m_world)
            return;
        if (!m_hlodCacheInitialized || m_hlodLastWorldGeneration != m_worldGeneration)
        {
            // Worker results from the previous world/generation must never be installed.
            m_hlodCache.Shutdown();
            InvalidateHLODProxyState();
            HLODProxyBuildSettings settings;
            settings.maxTreeInstances = 96;
            settings.maxRockInstances = 48;
            settings.includeTrees = true;
            settings.includeRocks = true;
            settings.applyYaw = true;
            m_hlodCache.Initialize(m_world, m_hlodCpuBudgetBytes, settings);
            m_hlodCacheInitialized = true;
            m_hlodLastWorldGeneration = m_worldGeneration;
        }
    }

    void Renderer::TouchHLODProxyFrame(HLODGpuProxy& proxy)
    {
        proxy.lastUseFrame = m_renderFrame;
    }

    bool Renderer::UploadHLODProxyToGpu(const HLODCellProxyBuildResult& build, HLODGpuProxy& outProxy, std::string& error)
    {
        outProxy = HLODGpuProxy{};
        if (!m_dev)
        {
            error = "HLOD upload device is unavailable";
            return false;
        }
        if (!build.ok)
        {
            error = "HLOD build was not successful";
            return false;
        }
        outProxy.cellOrigin = build.cellOrigin;
        outProxy.localBounds = build.localBounds;
        outProxy.stats = build.stats;
        outProxy.hasOrigin = build.hasCellOrigin;
        outProxy.lastUseFrame = m_renderFrame;
        if (!build.HasGeometry())
        {
            outProxy.empty = true;
            outProxy.gpuBytes = 0;
            return true;
        }

        if (build.vertices.empty() || build.indices.empty() ||
            build.vertices.size() > static_cast<size_t>((std::numeric_limits<UINT>::max)()) ||
            build.indices.size() > static_cast<size_t>((std::numeric_limits<UINT>::max)()))
        {
            error = "HLOD proxy vertex/index count exceeds D3D11 limits";
            return false;
        }

        D3D11_BUFFER_DESC vbDesc = {};
        vbDesc.ByteWidth = static_cast<UINT>(build.vertices.size() * sizeof(MeshVertex));
        vbDesc.Usage = D3D11_USAGE_DEFAULT;
        vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vbData = {};
        vbData.pSysMem = build.vertices.data();
        HRESULT hr = m_dev->CreateBuffer(&vbDesc, &vbData, &outProxy.vb);
        if (FAILED(hr))
        {
            error = "Failed to create HLOD vertex buffer: " + std::to_string(hr);
            outProxy = HLODGpuProxy{};
            return false;
        }

        D3D11_BUFFER_DESC ibDesc = {};
        ibDesc.ByteWidth = static_cast<UINT>(build.indices.size() * sizeof(uint32_t));
        ibDesc.Usage = D3D11_USAGE_DEFAULT;
        ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA ibData = {};
        ibData.pSysMem = build.indices.data();
        hr = m_dev->CreateBuffer(&ibDesc, &ibData, &outProxy.ib);
        if (FAILED(hr))
        {
            error = "Failed to create HLOD index buffer: " + std::to_string(hr);
            outProxy = HLODGpuProxy{};
            return false;
        }

        outProxy.vertexCount = static_cast<uint32_t>(build.vertices.size());
        outProxy.indexCount = static_cast<UINT>(build.indices.size());
        outProxy.gpuBytes = static_cast<uint64_t>(vbDesc.ByteWidth) + static_cast<uint64_t>(ibDesc.ByteWidth);
        outProxy.empty = false;
        return true;
    }

    void Renderer::EvictHLODGpuProxies(uint64_t protectedBytes)
    {
        const uint64_t budget = m_hlodGpuBudgetBytes;
        if (m_hlodGpuBytes + protectedBytes <= budget)
            return;

        // Conservative LRU eviction: do not evict proxies touched this frame.
        while (!m_hlodGpu.empty() && (m_hlodGpuBytes + protectedBytes > budget))
        {
            auto victim = m_hlodGpu.end();
            for (auto it = m_hlodGpu.begin(); it != m_hlodGpu.end(); ++it)
            {
                if (it->second.lastUseFrame == m_renderFrame)
                    continue;
                if (victim == m_hlodGpu.end() || it->second.lastUseFrame < victim->second.lastUseFrame)
                    victim = it;
            }
            if (victim == m_hlodGpu.end())
                break; // all resident proxies were used this frame; avoid thrashing

            m_hlodGpuBytes -= (std::min)(m_hlodGpuBytes, ApproxHLODProxyGpuBytes(victim->second));
            ++m_hlodGpuEvictions;
            m_hlodGpu.erase(victim);
        }
    }


    void Renderer::ProcessHLODCompletedBuilds()
    {
        if (!m_hlodEnabled || !m_world || !m_hlodCacheInitialized)
            return;
        if (m_hlodPendingUploads.empty())
            return;

        const auto t0 = std::chrono::high_resolution_clock::now();
        uint32_t uploads = 0;
        // Only install proxies from the current world generation.
        for (auto it = m_hlodPendingUploads.begin(); it != m_hlodPendingUploads.end(); )
        {
            if (it->second.builtWorldGeneration != m_worldGeneration)
            {
                it = m_hlodPendingUploads.erase(it);
                continue;
            }
            ++it;
        }

        // Upload a small number of proxies per frame under byte budget.
        while (uploads < kHLODMaxUploadsPerFrame && m_hlodUploadBytesThisFrame < kHLODUploadBudgetBytesPerFrame)
        {
            // Pick the smallest pending upload first (cheap proxies become visible sooner).
            auto best = m_hlodPendingUploads.end();
            size_t bestBytes = (std::numeric_limits<size_t>::max)();
            for (auto it = m_hlodPendingUploads.begin(); it != m_hlodPendingUploads.end(); ++it)
            {
                if (it->second.builtWorldGeneration != m_worldGeneration)
                    continue;
                const size_t bytes = it->second.build.vertices.size() * sizeof(MeshVertex) +
                    it->second.build.indices.size() * sizeof(uint32_t);
                if (bytes < bestBytes)
                {
                    bestBytes = bytes;
                    best = it;
                }
            }
            if (best == m_hlodPendingUploads.end())
                break;

            // Respect per-frame upload budget (allow one small overage if nothing uploaded yet).
            const uint64_t bytes = static_cast<uint64_t>(bestBytes);
            if (m_hlodUploadBytesThisFrame != 0 &&
                m_hlodUploadBytesThisFrame + bytes > kHLODUploadBudgetBytesPerFrame)
                break;

            // Budget eviction before creating new GPU resources. Protected bytes are the
            // incoming proxy's estimated size (actual GPU bytes are similar).
            EvictHLODGpuProxies(bytes);
            // If still over budget and we would evict used/current-frame proxies, keep the old one.
            if (!m_hlodGpu.empty() && (m_hlodGpuBytes + bytes > m_hlodGpuBudgetBytes))
            {
                // Try to evict one non-current-frame proxy; if impossible, skip for now.
                bool evictedOne = false;
                for (auto it = m_hlodGpu.begin(); it != m_hlodGpu.end(); ++it)
                {
                    if (it->second.lastUseFrame == m_renderFrame) continue;
                    m_hlodGpuBytes -= (std::min)(m_hlodGpuBytes, ApproxHLODProxyGpuBytes(it->second));
                    ++m_hlodGpuEvictions;
                    m_hlodGpu.erase(it);
                    evictedOne = true;
                    break;
                }
                if (!evictedOne && m_hlodUploadBytesThisFrame != 0)
                    break;
            }

            HLODGpuProxy gpuProxy;
            std::string uploadError;
            const uint32_t cellIndex = best->first;
            const HLODCellProxyBuildResult build = std::move(best->second.build);
            m_hlodPendingUploads.erase(best);
            if (!UploadHLODProxyToGpu(build, gpuProxy, uploadError))
            {
                // Keep old GPU proxy (if any) as fallback; record failure via lastError but do not spam hard-fail.
                m_lastError = uploadError;
                continue;
            }

            // Replace old proxy only after successful upload.
            auto old = m_hlodGpu.find(cellIndex);
            if (old != m_hlodGpu.end())
            {
                m_hlodGpuBytes -= (std::min)(m_hlodGpuBytes, ApproxHLODProxyGpuBytes(old->second));
                old->second = std::move(gpuProxy);
            }
            else
            {
                m_hlodGpu.emplace(cellIndex, std::move(gpuProxy));
            }
            HLODGpuProxy& installed = m_hlodGpu[cellIndex];
            m_hlodGpuBytes += ApproxHLODProxyGpuBytes(installed);
            m_hlodUploadBytesThisFrame += bytes;
            m_hlodUploadBytesTotal += bytes;
            m_stats.hlodUploadBytesThisFrame += bytes;
            m_stats.hlodUploadBytesTotal += bytes;
            ++uploads;
        }

        const auto t1 = std::chrono::high_resolution_clock::now();
        m_stats.hlodUploadCpuMs += std::chrono::duration<float, std::milli>(t1 - t0).count();
    }

    bool Renderer::ResolveHLODWorldPosition(const WorldPosition& cellOrigin, const WorldPosition& cameraWorld, Vec3& outLocal) const
    {
        // World-space in the renderer is camera-relative (camera at origin). Convert the
        // exact 64-bit cell origin into that local space by subtracting the camera world
        // position. If the delta cannot be represented safely in float, keep the existing
        // source path for this cell (conservative fallback).
        return cellOrigin.TryDeltaFromFloat(cameraWorld, outLocal);
    }

    bool Renderer::ShouldUseHLODForCell(const CullResult& /*cullResult*/, uint32_t /*cellIndex*/,
        const WorldCellMetadata& metadata, const HLODCellProxyBuildResult& proxy,
        float distToCell, float /*hlodStartDistance*/) const
    {
        // Conservative whole-cell replacement policy:
        // - proxy must be valid and fully cover the source instances in this cell
        // - each present species must be either in its far source-LOD band (HLOD draws it)
        //   or beyond its own source max range (source would not draw it anyway)
        // - at least one present species must be in far band (otherwise this is not useful)
        //
        // This avoids source+HLOD overlap, avoids partial proxies hiding instances, and
        // avoids extending visibility (parts past max are not drawn by HLOD render path).
        if (!proxy.ok || !proxy.hasCellOrigin)
            return false;
        if (!proxy.localBounds.Valid())
            return false;

        const bool hasTrees = metadata.trees.count > 0;
        const bool hasRocks = metadata.rocks.count > 0;
        if (!hasTrees && !hasRocks)
            return true; // valid empty cell (nothing to draw)

        const float treeStart = m_cull.treeLod[1] + m_hlodStartDistancePadding;
        const float treeMax = m_cull.treeLod[2];
        const float rockStart = m_cull.rockLod[0] + m_hlodStartDistancePadding;
        const float rockMax = m_cull.rockLod[1];

        const bool treeFarBand = hasTrees && distToCell >= treeStart && distToCell <= treeMax;
        const bool treePastMax = hasTrees && distToCell > treeMax;
        const bool rockFarBand = hasRocks && distToCell >= rockStart && distToCell <= rockMax;
        const bool rockPastMax = hasRocks && distToCell > rockMax;

        // At least one present species must be actively replaced in far band.
        if (!(treeFarBand || rockFarBand))
            return false;
        // Every present species must be safely handled (far-band replace OR already past max).
        if (hasTrees && !(treeFarBand || treePastMax))
            return false;
        if (hasRocks && !(rockFarBand || rockPastMax))
            return false;
        // Do not use HLOD as a visibility extension for any species.
        if (treePastMax || rockPastMax)
        {
            // Allowed only when the other present species is in far band; past-max species
            // is handled by "source would not draw it" and HLOD renderer skips that part.
        }

        // Require full source coverage. Partial proxy coverage could omit real instances.
        if (!proxy.stats.completeSourceCoverage)
            return false;
        if (proxy.stats.usedTreeInstances != metadata.trees.count)
            return false;
        if (proxy.stats.usedRockInstances != metadata.rocks.count)
            return false;
        if (!proxy.HasGeometry())
            return false;
        return true;
    }

    bool Renderer::RenderGpuCulledInstancesLOD(UINT species, UINT lodIndex, float minDistance, float maxDistance,
        float totalMaxDistance, UINT sourceCount, GpuCullInputBuffer& input)
    {
        return RenderGpuCulledInstancesLODInternal(species, lodIndex, minDistance, maxDistance,
            totalMaxDistance, sourceCount, input, nullptr, sourceCount, false);
    }

    bool Renderer::RenderGpuCulledInstancesLODInternal(UINT species, UINT lodIndex, float minDistance, float maxDistance,
        float totalMaxDistance, UINT sourceCount, GpuCullInputBuffer& input,
        GpuCullCandidateInput* candidateInput, UINT candidateCount, bool useCandidateIndices)
    {
        const UINT dispatchCount = useCandidateIndices ? candidateCount : sourceCount;
        const UINT outputCapacity = (std::max)(dispatchCount, 1u);
        if (!EnsureTreeCullCapacity(outputCapacity) ||
            !SetTreeCullInstanceCount(dispatchCount, sourceCount, species, lodIndex,
                minDistance, maxDistance, totalMaxDistance, useCandidateIndices))
            return false;

        // The visible output was the previous draw's instance vertex buffer. Unbind it before
        // the compute shader writes to the same resource as a UAV.
        ID3D11Buffer* noInstanceBuffer = nullptr;
        const UINT zero = 0;
        m_ctx->IASetVertexBuffers(1, 1, &noInstanceBuffer, &zero, &zero);

        m_ctx->CSSetConstantBuffers(3, 1, m_treeCullParamsCB.GetAddressOf());
        m_ctx->CSSetShaderResources(4, 1, input.srv.GetAddressOf());
        if (useCandidateIndices && candidateInput && candidateInput->srv)
        {
            m_ctx->CSSetShaderResources(7, 1, candidateInput->srv.GetAddressOf());
        }
        else
        {
            ID3D11ShaderResourceView* nullCandidate = nullptr;
            m_ctx->CSSetShaderResources(7, 1, &nullCandidate);
        }
        m_ctx->CSSetUnorderedAccessViews(3, 1, m_visibleTreesUAV.GetAddressOf(), nullptr);
        m_ctx->CSSetUnorderedAccessViews(4, 1, m_treeDrawArgsUAV.GetAddressOf(), nullptr);
        m_ctx->CSSetUnorderedAccessViews(5, 1, m_treeCountersUAV.GetAddressOf(), nullptr);

        const UINT clearValues[4] = {};
        m_ctx->ClearUnorderedAccessViewUint(m_treeCountersUAV.Get(), clearValues);
        m_ctx->CSSetShader(m_csTreeCull.Get(), nullptr, 0);
        m_ctx->Dispatch((dispatchCount + 255u) / 256u, 1, 1);
        m_ctx->CSSetShader(m_csTreeWriteDrawArgs.Get(), nullptr, 0);
        m_ctx->Dispatch(1, 1, 1);

        ID3D11UnorderedAccessView* nullUavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
        m_ctx->CSSetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, nullUavs, nullptr);
        { ID3D11ShaderResourceView* nullSrvs[16] = {}; m_ctx->CSSetShaderResources(0, 16, nullSrvs); }
        { ID3D11Buffer* nullCbs[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {}; m_ctx->CSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, nullCbs); }
        m_ctx->CSSetShader(nullptr, nullptr, 0);

        const WorldMeshLod& meshLod = m_worldInstanceLods[species][lodIndex];
        const UINT meshStride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
        const UINT instanceStride = sizeof(InstanceGPU);
        ID3D11Buffer* vertexBuffers[2] = { meshLod.vb.Get(), m_visibleTrees.Get() };
        const UINT strides[2] = { meshStride, instanceStride };
        const UINT offsets[2] = { 0, 0 };
        m_ctx->VSSetShader(m_vsInst.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilInst.Get());
        m_ctx->IASetVertexBuffers(0, 2, vertexBuffers, strides, offsets);
        m_ctx->IASetIndexBuffer(meshLod.ib.Get(), DXGI_FORMAT_R32_UINT, 0);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        m_ctx->DrawIndexedInstancedIndirect(m_treeDrawArgs.Get(), 0);
        input.everUsed = true;
        // Candidate count in stats is "instances considered by cull" for this dispatch.
        // (Readback is queued once per species by the caller to avoid per-LOD overwrite.)
        m_stats.drawCalls++;
        m_stats.unsupportedPbrTexturePathDraws++; // world vegetation instancing path is not PBR/material-texture resident
        return true;
    }

    void Renderer::RenderWorldHLODCells(const CullResult& /*cullResult*/,
        const View& cam, const WorldPosition& cameraWorld, const Frustum& frustum,
        const std::vector<uint32_t>& selectedCells)
    {
        if (!m_world || selectedCells.empty())
            return;
        (void)cam;

        // Draw HLOD proxy meshes as non-instanced static world geometry.
        // Unsupported for 4K/PBR texture residency: HLOD proxies use vertex colors and
        // default material (matId 0) only. Keep SRV bindings deterministic.
        m_ctx->VSSetShader(m_vsObject.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilMesh.Get());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        ID3D11ShaderResourceView* noTexture = nullptr;
        m_ctx->PSSetShaderResources(1, 1, &noTexture);
        ID3D11ShaderResourceView* nullPbr[6] = {};
        m_ctx->PSSetShaderResources(5, 6, nullPbr);

        const Frustum& cameraFrustum = frustum;

        auto drawProxyPart = [&](const HLODGpuProxy& proxy, const Mat4& world, const HLODProxyDrawPart& part,
            const Vec3& color, bool& drewCell)
        {
            if (part.indexCount == 0 || !proxy.vb || !proxy.ib)
                return;
            m_object = SceneObject{};
            m_object.world = world;
            m_object.color = color;
            m_object.matId = 0;
            m_object.cast = false;
            m_object.recv = true;
            m_object.opacity = 1.0f;
            UpdateObjectCB();
            m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            const UINT stride = sizeof(MeshVertex);
            const UINT offset = 0;
            ID3D11Buffer* vb = proxy.vb.Get();
            m_ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            m_ctx->IASetIndexBuffer(proxy.ib.Get(), DXGI_FORMAT_R32_UINT, 0);
            m_ctx->DrawIndexed(part.indexCount, part.indexOffset, 0);
            ++m_stats.drawCalls;
            ++m_stats.hlodRenderedDrawCalls;
            m_stats.triangles += static_cast<uint64_t>(part.indexCount) / 3u;
            m_stats.hlodRenderedTriangles += static_cast<uint64_t>(part.indexCount) / 3u;
            drewCell = true;
        };

        for (uint32_t cellIndex : selectedCells)
        {
            auto it = m_hlodGpu.find(cellIndex);
            if (it == m_hlodGpu.end())
            {
                ++m_stats.hlodFallbackMissing;
                continue;
            }
            HLODGpuProxy& proxy = it->second;
            TouchHLODProxyFrame(proxy);
            if (proxy.empty || proxy.indexCount == 0)
            {
                ++m_stats.hlodEmptyCells;
                continue;
            }
            Vec3 localOrigin;
            if (!proxy.hasOrigin || !ResolveHLODWorldPosition(proxy.cellOrigin, cameraWorld, localOrigin))
            {
                ++m_stats.hlodFallbackMissing;
                continue;
            }

            // Proxy vertices are in world-local coordinates; translate by camera-relative cell origin.
            Mat4 world = Identity();
            world.m[3][0] = localOrigin.x;
            world.m[3][1] = localOrigin.y;
            world.m[3][2] = localOrigin.z;

            // Conservative frustum test against proxy bounds in camera-relative space.
            float distToCell = 0.0f;
            if (proxy.localBounds.Valid())
            {
                const Vec3 mn(proxy.localBounds.minX + localOrigin.x, proxy.localBounds.minY + localOrigin.y, proxy.localBounds.minZ + localOrigin.z);
                const Vec3 mx(proxy.localBounds.maxX + localOrigin.x, proxy.localBounds.maxY + localOrigin.y, proxy.localBounds.maxZ + localOrigin.z);
                if (!cameraFrustum.IntersectsAABB(mn, mx))
                    continue;
                const float ddx = (0.0f < mn.x) ? mn.x : (0.0f > mx.x ? -mx.x : 0.0f);
                const float ddz = (0.0f < mn.z) ? mn.z : (0.0f > mx.z ? -mx.z : 0.0f);
                distToCell = std::sqrt(ddx * ddx + ddz * ddz);
            }
            else
            {
                // Fallback distance from camera-relative origin (camera at 0).
                distToCell = std::sqrt(localOrigin.x * localOrigin.x + localOrigin.z * localOrigin.z);
            }

            // Do not extend visibility beyond normal source max ranges.
            const bool drawTreePart = (proxy.stats.treeIndexCount > 0) && (distToCell <= m_cull.treeLod[2]);
            const bool drawRockPart = (proxy.stats.rockIndexCount > 0) && (distToCell <= m_cull.rockLod[1]);

            bool drewCell = false;
            if (drawTreePart)
            {
                HLODProxyDrawPart part{ proxy.stats.treeFirstIndex, proxy.stats.treeIndexCount };
                // Explicit fallback: HLOD tree proxies are non-PBR vertex-color geometry.
                m_stats.fallbackMaterialBindings++;
                m_stats.unsupportedPbrTexturePathDraws++;
                drawProxyPart(proxy, world, part, Vec3(0.34f, 0.50f, 0.28f), drewCell);
            }
            if (drawRockPart)
            {
                HLODProxyDrawPart part{ proxy.stats.rockFirstIndex, proxy.stats.rockIndexCount };
                // Explicit fallback: HLOD rock proxies are non-PBR vertex-color geometry.
                m_stats.fallbackMaterialBindings++;
                m_stats.unsupportedPbrTexturePathDraws++;
                drawProxyPart(proxy, world, part, Vec3(0.46f, 0.45f, 0.43f), drewCell);
            }
            if (drewCell)
            {
                ++m_stats.hlodRenderedCells;
                ++m_stats.hlodRenderedBatches;
            }
        }

        // Restore scene object constant buffer state expected by subsequent draws.
        m_object = SceneObject{};
        UpdateObjectCB();
        m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
        m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
        ID3D11ShaderResourceView* noMaterial = nullptr;
        m_ctx->PSSetShaderResources(1, 1, &noMaterial);
    }

    void Renderer::RenderGpuCulledInstancesForCells(const InstanceSet& instanceSet, UINT species,
        const std::vector<uint32_t>& cellIndices, const Vec3& cameraPosition,
        const Vec3& cameraForward, float maxDistance)
    {
        const auto t0 = std::chrono::high_resolution_clock::now();
        if (cellIndices.empty())
            return;
        if (species >= m_gpuCullSnapshots.size() ||
            !BuildGpuCullResidency(instanceSet, species, cameraPosition, cameraForward, maxDistance))
            return;

        const InstanceSet& residentSet = m_gpuCullResidency[species].data;
        const std::vector<Instance>& instances = residentSet.inst;
        if (instances.size() > (std::numeric_limits<UINT>::max)())
        {
            m_lastError = "Tree/rock instance count exceeds the renderer limit";
            return;
        }

        const UINT sourceCount = static_cast<UINT>(instances.size());
        m_stats.gpuResidentInstances += sourceCount;
        m_stats.gpuResidentInstancesBySpecies[species] += sourceCount;
        if (sourceCount == 0)
        {
            m_gpuCullSnapshots[species] = { 0, 0, 0, m_renderFrame, true };
            RefreshGpuCullStats();
            return;
        }

        const UINT maxDispatchCount = 65535u * 256u;
        if (sourceCount > maxDispatchCount)
        {
            m_lastError = "Resident instance list exceeds the Direct3D 11 dispatch limit";
            return;
        }

        GpuCullInput& inputOwner = m_gpuCullInputs[species];
        GpuCullInputBuffer& input = inputOwner.buffers[inputOwner.activeBuffer];
        if (!input.uploaded || input.sourceData != instances.data() ||
            input.sourceCount != instances.size() || !input.buffer || !input.srv)
        {
            m_lastError = "GPU resident instance buffer is not ready for its active cell set";
            return;
        }

        auto& candidateScratch = m_gpuCullCandidateScratch[species];
        candidateScratch.clear();
        for (uint32_t cellIndex : cellIndices)
        {
            if (cellIndex >= residentSet.cells.size())
                continue;
            const CellRange& range = residentSet.cells[cellIndex];
            if (range.count == 0)
                continue;
            const uint64_t end = static_cast<uint64_t>(range.first) + static_cast<uint64_t>(range.count);
            if (end > static_cast<uint64_t>(sourceCount))
                continue;
            for (uint32_t i = 0; i < range.count; ++i)
                candidateScratch.push_back(range.first + i);
        }
        if (candidateScratch.empty())
        {
            m_stats.cpuResidencyMs += std::chrono::duration<float, std::milli>(
                std::chrono::high_resolution_clock::now() - t0).count();
            return;
        }

        const UINT candidateCount = static_cast<UINT>(candidateScratch.size());
        GpuCullCandidateInput& candidateInput = m_gpuCullCandidateInputs[species];
        if (!EnsureGpuCullCandidateCapacity(candidateInput, candidateCount))
            return;
        // Upload candidate indices (small per-frame upload; no readback).
        D3D11_BOX box = {};
        box.left = 0;
        box.right = static_cast<UINT>(candidateScratch.size() * sizeof(UINT));
        box.top = 0; box.bottom = 1; box.front = 0; box.back = 1;
        m_ctx->UpdateSubresource(candidateInput.buffer.Get(), 0, &box, candidateScratch.data(), 0, 0);

        const UINT speciesLodCount = (species < m_worldInstanceLodCount.size()) ? m_worldInstanceLodCount[species] : 0;
        bool dispatchedAny = false;
        const float totalMaxDistance = (std::max)(maxDistance, 0.0f);
        for (UINT lod = 0; lod < speciesLodCount; ++lod)
        {
            float minDist = 0.0f;
            float maxDist = 0.0f;
            GetSpeciesLodBand(species, lod, minDist, maxDist);
            maxDist = (std::min)(maxDist, totalMaxDistance);
            if (maxDist <= minDist)
                continue;
            if (!RenderGpuCulledInstancesLODInternal(species, lod, minDist, maxDist,
                totalMaxDistance, sourceCount, input, &candidateInput, candidateCount, true))
                return;
            dispatchedAny = true;
        }

        if (dispatchedAny)
        {
            m_stats.instances += candidateCount;
            // Candidate count is the source-subset considered (not the whole resident set).
            QueueGpuCullReadback(species, sourceCount, candidateCount);
        }
        m_stats.cpuResidencyMs += std::chrono::duration<float, std::milli>(
            std::chrono::high_resolution_clock::now() - t0).count();
    }

    void Renderer::RenderGpuCulledInstances(const InstanceSet& instanceSet,
        const std::vector<uint32_t>* visibleCellLods, UINT lodCount, UINT species,
        const Vec3& cameraPosition, const Vec3& cameraForward, float maxDistance)
    {
        const auto t0 = std::chrono::high_resolution_clock::now();
        if (species >= m_gpuCullSnapshots.size() ||
            !BuildGpuCullResidency(instanceSet, species, cameraPosition, cameraForward, maxDistance))
            return;
        const InstanceSet& residentSet = m_gpuCullResidency[species].data;
        const std::vector<Instance>& instances = residentSet.inst;
        if (instances.size() > (std::numeric_limits<UINT>::max)())
        {
            m_lastError = "Tree/rock instance count exceeds the renderer limit";
            return;
        }

        const UINT sourceCount = static_cast<UINT>(instances.size());
        // Residency describes the active source buffer (distance-window streaming).
        m_stats.gpuResidentInstances += sourceCount;
        m_stats.gpuResidentInstancesBySpecies[species] += sourceCount;

        if (sourceCount == 0)
        {
            m_gpuCullSnapshots[species] = { 0, 0, 0, m_renderFrame, true };
            RefreshGpuCullStats();
            return;
        }

        const UINT maxDispatchCount = 65535u * 256u;
        if (sourceCount > maxDispatchCount)
        {
            m_lastError = "Resident instance list exceeds the Direct3D 11 dispatch limit";
            return;
        }

        GpuCullInput& inputOwner = m_gpuCullInputs[species];
        GpuCullInputBuffer& input = inputOwner.buffers[inputOwner.activeBuffer];
        if (!input.uploaded || input.sourceData != instances.data() ||
            input.sourceCount != instances.size() || !input.buffer || !input.srv)
        {
            m_lastError = "GPU resident instance buffer is not ready for its active cell set";
            return;
        }

        // Fast path: GPU frustum+distance culling over the resident distance-window buffer.
        // No per-frame CPU candidate index list and no candidate buffer upload.
        // LOD is distance-banded in the cull pass (one indirect draw per LOD band per species).
        (void)visibleCellLods;
        (void)lodCount;

        const UINT speciesLodCount = (species < m_worldInstanceLodCount.size()) ? m_worldInstanceLodCount[species] : 0;
        bool dispatchedAny = false;
        const float totalMaxDistance = (std::max)(maxDistance, 0.0f);
        for (UINT lod = 0; lod < speciesLodCount; ++lod)
        {
            float minDist = 0.0f;
            float maxDist = 0.0f;
            GetSpeciesLodBand(species, lod, minDist, maxDist);
            maxDist = (std::min)(maxDist, totalMaxDistance);
            if (maxDist <= minDist)
                continue;
            if (!RenderGpuCulledInstancesLOD(species, lod, minDist, maxDist, totalMaxDistance, sourceCount, input))
                return;
            dispatchedAny = true;
        }

        if (dispatchedAny)
        {
            // One stats/readback sample per species per frame.
            // Note: visible count in readback reflects the last LOD dispatch (not summed across
            // LOD bands) to avoid an extra full-range GPU cull pass.
            m_stats.instances += sourceCount;
            QueueGpuCullReadback(species, sourceCount, sourceCount);
        }
        m_stats.cpuResidencyMs += std::chrono::duration<float, std::milli>(
            std::chrono::high_resolution_clock::now() - t0).count();
    }

    void Renderer::Resize(int w, int h)
    {
        if (!m_devInit) return;
        m_w = w;
        m_h = h;

        // Recreate render target and depth buffer
        m_colorRTV.Reset();
        m_color.Reset();
        m_depthDSV.Reset();
        m_depth.Reset();
        m_colorSRV.Reset();
        m_postColorRTV.Reset();
        m_postColor.Reset();
        m_postColorSRV.Reset();

        D3D11_TEXTURE2D_DESC texDesc = {};
        texDesc.Width = m_w > 0 ? m_w : 1920;
        texDesc.Height = m_h > 0 ? m_h : 1080;
        texDesc.MipLevels = 1;
        texDesc.ArraySize = 1;
        texDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        texDesc.SampleDesc.Count = 1;
        texDesc.Usage = D3D11_USAGE_DEFAULT;
        texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        m_dev->CreateTexture2D(&texDesc, nullptr, &m_color);
        m_dev->CreateRenderTargetView(m_color.Get(), nullptr, &m_colorRTV);

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0;
        srvDesc.Texture2D.MipLevels = 1;
        m_dev->CreateShaderResourceView(m_color.Get(), &srvDesc, &m_colorSRV);

        HRESULT postHr = m_dev->CreateTexture2D(&texDesc, nullptr, &m_postColor);
        if (SUCCEEDED(postHr))
            postHr = m_dev->CreateRenderTargetView(m_postColor.Get(), nullptr, &m_postColorRTV);
        if (SUCCEEDED(postHr))
            postHr = m_dev->CreateShaderResourceView(m_postColor.Get(), &srvDesc, &m_postColorSRV);
        if (FAILED(postHr))
        {
            m_postColorSRV.Reset();
            m_postColorRTV.Reset();
            m_postColor.Reset();
            m_lastError = "Failed to recreate post-process viewport target: " + std::to_string(postHr);
            OutputDebugStringA((m_lastError + "\n").c_str());
        }

        // Recreate water render target
        m_water.Reset(); m_waterRTV.Reset(); m_waterSRV.Reset();
        HRESULT hrWater = m_dev->CreateTexture2D(&texDesc, nullptr, &m_water);
        if (SUCCEEDED(hrWater))
        {
            hrWater = m_dev->CreateRenderTargetView(m_water.Get(), nullptr, &m_waterRTV);
            if (SUCCEEDED(hrWater))
                hrWater = m_dev->CreateShaderResourceView(m_water.Get(), &srvDesc, &m_waterSRV);
        }

        D3D11_TEXTURE2D_DESC dtDesc = {};
        dtDesc.Width = m_w > 0 ? m_w : 1920;
        dtDesc.Height = m_h > 0 ? m_h : 1080;
        dtDesc.MipLevels = 1;
        dtDesc.ArraySize = 1;
        dtDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dtDesc.SampleDesc.Count = 1;
        dtDesc.Usage = D3D11_USAGE_DEFAULT;
        dtDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> depth;
        m_dev->CreateTexture2D(&dtDesc, nullptr, &depth);
        depth.As(&m_depth);
        m_dev->CreateDepthStencilView(depth.Get(), nullptr, &m_depthDSV);
        RefreshRenderTargetMemoryStats();
    }


    static inline uint64_t HashCLODSelectionKeyStatic(bool imported, uint32_t objectIndex, const std::string& meshAssetPath)
    {
        // Stable key per scene object slot/asset draw identity. Not a pointer.
        uint64_t h = imported ? 1469598103934665603ull : 1099511628211ull;
        auto mix = [&](uint64_t v)
        {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix(static_cast<uint64_t>(objectIndex));
        mix(imported ? 0x494D504F52544544ull /*IMPORTD*/ : 0x5052494D49544956ull /*PRIMITV*/);
        for (unsigned char c : meshAssetPath)
            mix(static_cast<uint64_t>(c));
        return h;
    }
    static inline float Renderer_MaxScaleFromMatrix(const Mat4& m)
    {
        const float sx = std::sqrt(m.m[0][0]*m.m[0][0] + m.m[0][1]*m.m[0][1] + m.m[0][2]*m.m[0][2]);
        const float sy = std::sqrt(m.m[1][0]*m.m[1][0] + m.m[1][1]*m.m[1][1] + m.m[1][2]*m.m[1][2]);
        const float sz = std::sqrt(m.m[2][0]*m.m[2][0] + m.m[2][1]*m.m[2][1] + m.m[2][2]*m.m[2][2]);
        return (std::max)(sx, (std::max)(sy, sz));
    }

    static inline void Renderer_TransformAABB(const Mat4& world, const Vec3& localMin, const Vec3& localMax, Vec3& outMin, Vec3& outMax)
    {
        const Vec3 corners[8] = {
            {localMin.x, localMin.y, localMin.z}, {localMax.x, localMin.y, localMin.z},
            {localMin.x, localMax.y, localMin.z}, {localMax.x, localMax.y, localMin.z},
            {localMin.x, localMin.y, localMax.z}, {localMax.x, localMin.y, localMax.z},
            {localMin.x, localMax.y, localMax.z}, {localMax.x, localMax.y, localMax.z}
        };
        outMin = Vec3(FLT_MAX, FLT_MAX, FLT_MAX);
        outMax = Vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        for (int i = 0; i < 8; ++i)
        {
            const Vec3 p = TransformPoint(world, corners[i]);
            outMin.x = (std::min)(outMin.x, p.x); outMin.y = (std::min)(outMin.y, p.y); outMin.z = (std::min)(outMin.z, p.z);
            outMax.x = (std::max)(outMax.x, p.x); outMax.y = (std::max)(outMax.y, p.y); outMax.z = (std::max)(outMax.z, p.z);
        }
    }
    void Renderer::Render(const View& cameraInput, const SceneLight& light, const SceneObject* objects, int count, float time)
    {
        if (!m_devInit || !m_ctx || !m_frameCB || !m_objectCB)
            return;
        const auto cpuFrameStart = std::chrono::high_resolution_clock::now();
        auto msSince = [](const std::chrono::high_resolution_clock::time_point& a,
                          const std::chrono::high_resolution_clock::time_point& b) -> float
        {
            return std::chrono::duration<float, std::milli>(b - a).count();
        };
        float cpuHeightStreamingMs = 0.0f;
        float cpuTerrainMs = 0.0f;
        float cpuVegetationMs = 0.0f;
        float cpuShadowMs = 0.0f;
        bool terrainGpuTimed = false; // terrain timestamp window opened this frame

        // World geometry and GPU transforms use region-local floats. Keep the
        // camera in region-plus-local coordinates until the active origin is
        // removed here, without combining large coordinates into one double.
        View cam = cameraInput;
        if (cam.hasWorldPosition && m_worldMode && m_world)
        {
            Vec3d local;
            if (!m_world->TryGetLocalPosition(cam.worldPosition, local))
            {
                m_lastError = "World camera position cannot be represented relative to the active world origin";
                return;
            }
            const double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
            if (std::abs(local.x) > maxFloat || std::abs(local.y) > maxFloat || std::abs(local.z) > maxFloat)
            {
                m_lastError = "World camera position exceeds the renderer's local-coordinate range";
                return;
            }
            cam.pos = Vec3(static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z));
        }
        else if (cam.hasAbsolutePosition && m_worldMode && m_world)
        {
            WorldPosition absoluteCameraPosition;
            Vec3d local;
            if (!WorldPosition::TryFromAbsolute(cam.absolutePosition, absoluteCameraPosition) ||
                !m_world->TryGetLocalPosition(absoluteCameraPosition, local))
            {
                m_lastError = "Absolute camera position cannot be represented relative to the active world origin";
                return;
            }
            const double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
            if (std::abs(local.x) > maxFloat || std::abs(local.y) > maxFloat ||
                std::abs(local.z) > maxFloat)
            {
                m_lastError = "Absolute camera position cannot be represented relative to the active world origin";
                return;
            }
            cam.pos = Vec3(static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z));
        }

        // Scene objects can be rebased around an exact region-based camera.
        // This keeps their GPU transforms, CPU LOD/frustum checks, transparent
        // sorting, and scene shadow pass in the same camera-relative frame.
        // Legacy objects interpret their baked matrix translation as absolute
        // coordinates around region zero; region-aware objects provide the
        // exact absolute translation separately.
        // Spatial grid (M02.W02) operates on the pre-rebase source array: in the
        // rebased editor path the per-frame copy below changes identity and
        // translation every frame, while the source array is stable. Mode 1
        // (rebased) grids live in absolute space and are queried with the
        // negative camera absolute position as offset; mode 0 grids live in the
        // baked world space the culling tests use directly.
        const SceneObject* sceneGridSourceObjects = objects;
        bool sceneGridRebased = false;
        double sceneGridCamAbs[3] = { 0.0, 0.0, 0.0 };
        bool drawSceneGrid = true;
        if (!m_worldMode && cam.hasWorldPosition)
        {
            // The editor grid is part of the scene frame too. Keep it on the
            // absolute y=0 plane and preserve integer world-unit alignment in
            // x/z after rebasing; hide it if that plane is too far away to be
            // represented usefully in the active camera frame.
            WorldPosition gridPlaneOrigin;
            Vec3d gridPlaneFromCamera;
            const double maxFloat = static_cast<double>((std::numeric_limits<float>::max)());
            if (!gridPlaneOrigin.TryDeltaFrom(cam.worldPosition, gridPlaneFromCamera) ||
                !std::isfinite(gridPlaneFromCamera.y) ||
                std::abs(gridPlaneFromCamera.y) > maxFloat ||
                std::abs(gridPlaneFromCamera.y) > static_cast<double>(cam.farZ) + 4000.0)
            {
                drawSceneGrid = false;
            }
            else
            {
                cam.sceneGridAnchor = Vec3(
                    static_cast<float>(std::floor(cam.worldPosition.local.x) - cam.worldPosition.local.x),
                    static_cast<float>(gridPlaneFromCamera.y),
                    static_cast<float>(std::floor(cam.worldPosition.local.z) - cam.worldPosition.local.z));
                // Keep the world-origin axes in the same camera-relative frame
                // as the grid vertices. Values outside the grid patch are
                // clamped well beyond its extent to avoid float overflow and
                // prevent distant axes from crossing the visible grid.
                constexpr double kGridAxisLimit = 5000.0;
                cam.sceneGridAxes = Vec3(
                    static_cast<float>(std::clamp(gridPlaneFromCamera.x,
                        -kGridAxisLimit, kGridAxisLimit)),
                    0.0f,
                    static_cast<float>(std::clamp(gridPlaneFromCamera.z,
                        -kGridAxisLimit, kGridAxisLimit)));
                cam.hasSceneGridAnchor = true;
            }

            cam.pos = Vec3(0.0f, 0.0f, 0.0f);
            sceneGridRebased = true;
            {
                const Vec3d ca = cam.worldPosition.ToAbsoluteApproximate();
                sceneGridCamAbs[0] = ca.x; sceneGridCamAbs[1] = ca.y; sceneGridCamAbs[2] = ca.z;
            }
            if (objects && count > 0)
            {
                // Rebasing cache: reuse last frame's rebased copies when the
                // source array + camera position + mesh epoch are unchanged
                // (fingerprinted like the spatial grid). Camera motion or any
                // source edit rebuilds - identical output either way.
                const size_t rn = static_cast<size_t>(count);
                const SceneObject* const sourceObjects = objects;
                bool cacheOk = m_rebaseCacheEnabled && m_rebasedSource == sourceObjects && m_rebasedCount == count &&
                    m_rebasedMeshEpoch == m_importedMeshEpoch &&
                    m_rebasedCache.size() == rn &&
                    m_rebasedWorldSnap.size() == rn * 16 &&
                    std::memcmp(&m_rebasedCamPos, &cam.worldPosition, sizeof(WorldPosition)) == 0;
                if (cacheOk)
                {
                    for (size_t i = 0; i < rn && cacheOk; ++i)
                    {
                        const SceneObject& o = sourceObjects[i];
                        if (std::memcmp(&o.world, &m_rebasedWorldSnap[i * 16], sizeof(Mat4)) != 0 ||
                            o.meshIndex != m_rebasedMeshSnap[i] ||
                            SceneGridWeakPathHash(o.meshAssetPath) != m_rebasedPathSnap[i])
                        {
                            cacheOk = false;
                        }
                        else
                        {
                            double ac[3];
                            SceneGridAbsCenter(o, 1, ac);
                            if (std::memcmp(ac, &m_rebasedAbsSnap[i * 3], sizeof(ac)) != 0)
                                cacheOk = false;
                        }
                    }
                }
                if (cacheOk)
                {
                    ++m_rebasedCacheHits;
                    objects = m_rebasedCache.data();
                }
                else
                {
                    ++m_rebasedCacheRebuilds;
                    m_rebasedCache.clear();
                    m_rebasedCache.reserve(rn);
                    m_rebasedWorldSnap.resize(rn * 16);
                    m_rebasedAbsSnap.resize(rn * 3);
                    m_rebasedMeshSnap.resize(rn);
                    m_rebasedPathSnap.resize(rn);
                    for (int i = 0; i < count; ++i)
                    {
                        const size_t si = static_cast<size_t>(i);
                        std::memcpy(&m_rebasedWorldSnap[si * 16], &sourceObjects[i].world, sizeof(Mat4));
                        m_rebasedMeshSnap[si] = sourceObjects[i].meshIndex;
                        m_rebasedPathSnap[si] = SceneGridWeakPathHash(sourceObjects[i].meshAssetPath);
                        {
                            double ac[3];
                            SceneGridAbsCenter(sourceObjects[i], 1, ac);
                            std::memcpy(&m_rebasedAbsSnap[si * 3], ac, sizeof(ac));
                        }
                        SceneObject rebased = sourceObjects[i];
                        WorldPosition objectPosition;
                        if (rebased.hasWorldPosition)
                        {
                            objectPosition = rebased.worldPosition;
                        }
                        else if (!WorldPosition::TryFromAbsolute(Vec3d(
                            rebased.world.m[3][0], rebased.world.m[3][1], rebased.world.m[3][2]),
                            objectPosition))
                        {
                            m_lastError = "Scene object translation cannot be represented as a world position";
                            return;
                        }

                        Vec3 relativePosition;
                        if (!objectPosition.TryDeltaFromFloat(cam.worldPosition, relativePosition))
                        {
                            m_lastError = "Scene object position cannot be represented relative to the camera region";
                            return;
                        }
                        rebased.world.m[3][0] = relativePosition.x;
                        rebased.world.m[3][1] = relativePosition.y;
                        rebased.world.m[3][2] = relativePosition.z;
                        m_rebasedCache.push_back(std::move(rebased));
                    }
                    m_rebasedSource = sourceObjects;
                    m_rebasedCount = count;
                    m_rebasedCamPos = cam.worldPosition;
                    m_rebasedMeshEpoch = m_importedMeshEpoch;
                    objects = m_rebasedCache.data();
                }
                m_stats.rebaseCacheHits = m_rebasedCacheHits;
                m_stats.rebaseCacheRebuilds = m_rebasedCacheRebuilds;
            }
        }

        m_sun = light;
        ++m_renderFrame;
        m_clodSelectionFrame = m_renderFrame;
        ResetCLODFrameStats();
        ResetImportedInstancingFrameStats();
        PollGpuTimingReadbacks();
        BeginGpuTiming();

        // Mark this frame's scene materials before applying cache pressure so
        // the residency budget prefers assets that are not currently visible.
        // Priority is a cheap visibility/screen-size proxy: closer/larger objects get higher score.
        // Decay priority scores so unseen textures become eviction candidates quickly.
        for (size_t pi = 1; pi < m_texturePriorityScore.size(); ++pi)
            m_texturePriorityScore[pi] *= 0.25f;
        m_stats.textureVisibleRequestedBytesThisFrame = 0;
        m_stats.textureVisibleResidentBytesThisFrame = 0;
        m_stats.textureVisibleTexturesThisFrame = 0;
        m_stats.textureUniqueMaterialsVisibleThisFrame = 0;
        m_stats.textureMipUpgradeRequestsThisFrame = 0;
        m_stats.textureMipUpgradesDeferredBudget = 0;
        m_stats.textureMipUpgradesDeferredMemory = 0;
        m_stats.textureMipLoadsSkippedByDimension = 0;

        auto textureCategoryFor = [&](int textureId) -> uint32_t
        {
            if (textureId <= 0 || textureId >= static_cast<int>(m_textureSemantics.size())) return 0u;
            const TextureSemantic semantic = m_textureSemantics[textureId];
            switch (semantic)
            {
            case TextureSemantic::ColorSRGB: return 1u << 0;      // albedo/base color
            case TextureSemantic::DataLinear: return 1u << 1;     // normal/roughness/metallic/ao/opacity (generic)
            default: return 0u;
            }
        };
        auto noteMaterialTextures = [&](int matId, float priority)
        {
            NoteMaterialVisible(matId, priority);
        };

        // Spatial-grid candidates (M02.W02), computed once per frame from the
        // same frustum the visibility prepass and the scene color loop use, then
        // shared by both. The set is a conservative superset of frustum-visible
        // objects (cell test only); every per-object test below is unchanged, so
        // behavior is identical when the grid is enabled. Sorted ascending to
        // preserve the original index iteration order exactly. Any grid failure
        // falls back to the full index range.
        std::vector<int> sceneCandidateIndices;
        {
            const bool gridWanted = m_sceneGridEnabled && objects && count > 0 &&
                (!m_worldMode || m_sceneObjectsInWorldMode);
            bool gridOk = false;
            if (gridWanted)
            {
                const int gridMode = sceneGridRebased ? 1 : 0;
                if (EnsureSceneGrid(sceneGridSourceObjects, count, gridMode))
                {
                    const float gAspect = m_h > 0 ? static_cast<float>(m_w) / static_cast<float>(m_h) : 1.0f;
                    const Frustum gridFrustum = Frustum::FromViewProj(Mul(cam.ViewMatrix(), cam.Proj(gAspect)));
                    const double gox = sceneGridRebased ? -sceneGridCamAbs[0] : 0.0;
                    const double goy = sceneGridRebased ? -sceneGridCamAbs[1] : 0.0;
                    const double goz = sceneGridRebased ? -sceneGridCamAbs[2] : 0.0;
                    sceneCandidateIndices = QuerySceneGrid(gridFrustum, cam.pos, gox, goy, goz);
                    gridOk = true;
                }
            }
            if (!gridOk)
            {
                sceneCandidateIndices.reserve(objects && count > 0 ? static_cast<size_t>(count) : 0);
                for (int i = 0; objects && i < count; ++i)
                    sceneCandidateIndices.push_back(i);
            }
        }

        // 1) Scene/object visibility prepass (camera-relative, CPU frustum/AABB only; no GPU readback).
        if ((!m_worldMode || m_sceneObjectsInWorldMode) && objects && count > 0)
        {
            const float sceneAspect = m_h > 0 ? static_cast<float>(m_w) / static_cast<float>(m_h) : 1.0f;
            const Frustum sceneFrustum = Frustum::FromViewProj(Mul(cam.ViewMatrix(), cam.Proj(sceneAspect)));
            for (int candI : sceneCandidateIndices)
            {
                const int i = candI;
                const int matId = objects[i].matId;
                if (matId < 0 || matId >= static_cast<int>(m_materials.size())) continue;

                // Conservative bounds proxy (matches imported-instancing path defaults).
                Vec3 localMin(-0.5f, -0.5f, -0.5f), localMax(0.5f, 0.5f, 0.5f);
                if (!objects[i].meshAssetPath.empty())
                {
                    const CLODMesh* foundMesh = ResolveObjectMesh(objects[i], i);
                    if (foundMesh)
                    {
                        const CLODMesh& importedMesh = *foundMesh;
                        if (importedMesh.hierarchy.hierarchy.rootIndex != clod::MeshCluster::InvalidIndex() &&
                            importedMesh.hierarchy.hierarchy.rootIndex < importedMesh.hierarchy.hierarchy.clusters.size())
                        {
                            const auto& b = importedMesh.hierarchy.hierarchy.clusters[importedMesh.hierarchy.hierarchy.rootIndex].bounds;
                            localMin = Vec3(b.min.x, b.min.y, b.min.z);
                            localMax = Vec3(b.max.x, b.max.y, b.max.z);
                        }
                        else if (importedMesh.hasLocalBounds)
                        {
                            localMin = importedMesh.localBoundsMin;
                            localMax = importedMesh.localBoundsMax;
                        }
                    }
                }
                else
                {
                    switch (objects[i].meshIndex)
                    {
                    case PRIM_SPHERE: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
                    case PRIM_PLANE:  localMin = Vec3(-0.5f,-0.01f,-0.5f); localMax = Vec3(0.5f,0.01f,0.5f); break;
                    case PRIM_CAPSULE: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
                    case PRIM_CYLINDER: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
                    default: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
                    }
                }
                Vec3 worldMin, worldMax;
                Renderer_TransformAABB(objects[i].world, localMin, localMax, worldMin, worldMax);
                bool visible = true;
                for (int p = 0; p < 6; ++p)
                {
                    const Plane& pl = sceneFrustum.p[p];
                    const Vec3 pv(
                        (pl.a >= 0.0f) ? worldMax.x : worldMin.x,
                        (pl.b >= 0.0f) ? worldMax.y : worldMin.y,
                        (pl.c >= 0.0f) ? worldMax.z : worldMin.z);
                    if (pl.a * pv.x + pl.b * pv.y + pl.c * pv.z + pl.d < 0.0f) { visible = false; break; }
                }
                if (!visible) continue; // no invisible-distant over visible-nearby

                // Screen-size proxy from object position/scale distance to camera.
                const float ox = objects[i].world.m[3][0] - cam.pos.x;
                const float oy = objects[i].world.m[3][1] - cam.pos.y;
                const float oz = objects[i].world.m[3][2] - cam.pos.z;
                const float dist = std::sqrt(ox*ox + oy*oy + oz*oz);
                const float sx = std::sqrt(objects[i].world.m[0][0]*objects[i].world.m[0][0] + objects[i].world.m[0][1]*objects[i].world.m[0][1] + objects[i].world.m[0][2]*objects[i].world.m[0][2]);
                const float sy = std::sqrt(objects[i].world.m[1][0]*objects[i].world.m[1][0] + objects[i].world.m[1][1]*objects[i].world.m[1][1] + objects[i].world.m[1][2]*objects[i].world.m[1][2]);
                const float sz = std::sqrt(objects[i].world.m[2][0]*objects[i].world.m[2][0] + objects[i].world.m[2][1]*objects[i].world.m[2][1] + objects[i].world.m[2][2]*objects[i].world.m[2][2]);
                const float maxScale = (std::max)(sx, (std::max)(sy, sz));
                const float sizeProxy = maxScale / (std::max)(1.0f, dist);
                const float priority = std::clamp(sizeProxy * 100.0f, 0.0f, 100000.0f);
                noteMaterialTextures(matId, priority);
            }
        }

        // Terrain is always a first-class visible material in world mode. Keep
        // its complete 4K source mips resident and prioritize close-up cliff
        // inspection over distant object fallback requests.
        if (m_worldMode && m_terrainMaterialId > 0)
            noteMaterialTextures(m_terrainMaterialId, 30.0f);
        if (m_worldMode && m_terrainGroundMaterialId > 0)
            noteMaterialTextures(m_terrainGroundMaterialId, 30.0f);

        // 2) Conservative world fallback (no readback): visible world objects still use material records.
        if (m_worldMode)
        {
            for (int matId = 1; matId < static_cast<int>(m_materials.size()); ++matId)
                noteMaterialTextures(matId, 1.0f);
        }

        // Complete a bounded number of texture uploads per frame. This bounds
        // transient decoded/GPU staging memory and upload bandwidth while keeping
        // the immediate context owned by the render thread.
        // ProcessTextureCompletions() enforces per-frame byte budget and per-texture limits.
        for (int uploadPass = 0; uploadPass < 4; ++uploadPass)
        {
            const uint64_t before = m_textureUploadBytesThisFrame;
            const size_t pendingBefore = m_stats.pendingTextureLoads;
            ProcessTextureCompletions();
            if (m_textureUploadBytesThisFrame == before && m_stats.pendingTextureLoads == pendingBefore)
                break; // nothing uploaded (budget hit / queue empty)
            if (m_textureUploadBytesThisFrame >= m_textureUploadBudgetBytesPerFrame)
                break;
        }

        // Progressive mip upgrades (main-thread, no disk I/O): upgrade visible/important textures
        // one mip step at a time using retained decoded CPU mips. Bounded by per-frame count/bytes.
        if (m_progressiveMipsEnabled)
        {
            uint32_t upgrades = 0;
            const uint32_t maxUpgrades = (std::max)(0u, m_textureMipUpgradeRequestsPerFrame);
            std::vector<std::pair<float,int>> candidates;
            candidates.clear();
            candidates.reserve(64);
            for (int i = 1; i < static_cast<int>(m_textures.size()); ++i)
            {
                if (i >= static_cast<int>(m_textureStates.size()) || m_textureStates[i] != TextureState::Resident) continue;
                if (i >= static_cast<int>(m_textureResidentMipMin.size())) continue;
                const uint32_t mipMin = m_textureResidentMipMin[i];
                if (mipMin == 0 || mipMin == 0xFFFFFFFFu) continue; // already full or unknown
                if (i >= static_cast<int>(m_textureLastUsedFrame.size()) || m_textureLastUsedFrame[i] != m_renderFrame) continue; // visible this frame only
                const float prio = (i < static_cast<int>(m_texturePriorityScore.size())) ? m_texturePriorityScore[i] : 0.0f;
                if (prio <= 0.0f) continue;
                // Require retained CPU mips for no-disk upgrade path.
                if (i >= static_cast<int>(m_textureDecodedCpu.size()) || !m_textureDecodedCpu[i]) continue;
                candidates.push_back({prio, i});
            }
            std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b){ return a.first > b.first; });
            for (const auto& c : candidates)
            {
                if (upgrades >= maxUpgrades) break;
                if (m_textureUploadBytesThisFrame >= m_textureUploadBudgetBytesPerFrame) break;
                const int beforeUp = (int)m_stats.textureResidentMipUpgradesThisFrame;
                MaybeScheduleTextureMipUpgrade(c.second);
                if ((int)m_stats.textureResidentMipUpgradesThisFrame > beforeUp) ++upgrades;
            }
        }

        // Keep the GPU statistics one or more frames delayed so the render thread never waits
        // for a counter readback. Other per-frame counters are reset for this render below.
        m_stats.cellsTotal = 0;
        m_stats.cellsVisible = 0;
        m_stats.drawCalls = 0;
        m_stats.terrainChunksDrawn = 0;
        m_stats.instances = 0;
        m_stats.gpuResidentInstances = 0;
        m_stats.gpuResidentInstancesBySpecies = {};
        m_gpuSourceUploadBytesThisFrame = 0;
        m_gpuSourceUploadBytesBySpeciesThisFrame = {};
        m_stats.gpuInstanceSourceUploadBytesThisFrame = 0;
        m_stats.gpuInstanceSourceUploadBytesBySpeciesThisFrame = {};
        m_stats.cpuResidencyMs = 0.0f;
        m_stats.triangles = 0;
        m_stats.culledInstances = 0;
        m_stats.worldMode = m_worldMode;
        PollGpuCullReadbacks();
        if (!m_worldMode)
        {
            m_gpuCullSnapshots[0] = { 0, 0, 0, m_renderFrame, true };
            m_gpuCullSnapshots[1] = { 0, 0, 0, m_renderFrame, true };
            RefreshGpuCullStats();
        }
        for (size_t species = 0; species < m_gpuCullSnapshots.size(); ++species)
        {
            // Conservative triangle estimate: use the most detailed LOD for this species.
            UINT triangleCount = 0;
            if (species < m_worldInstanceLods.size() && !m_worldInstanceLods[species].empty())
                triangleCount = m_worldInstanceLods[species][0].indexCount / 3;
            m_stats.triangles += static_cast<uint64_t>(m_gpuCullSnapshots[species].visibleCount) *
                triangleCount;
        }

        UpdateFrameCB(cam, m_worldMode ? MODE_WORLD : MODE_SCENE);

        // Clear targets
        float clearColor[4] = { 0.1f, 0.15f, 0.25f, 1.0f };
        m_ctx->ClearRenderTargetView(m_colorRTV.Get(), clearColor);
        m_ctx->ClearDepthStencilView(m_depthDSV.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);

        // Set viewport
        D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)m_w, (float)m_h, 0.0f, 1.0f };
        m_ctx->RSSetViewports(1, &vp);

        // Bind the off-screen color RT and depth DSV as the active render targets so
        // the sky/grid/mesh draws land in the viewport texture shown by ImGui.
        m_ctx->OMSetRenderTargets(1, m_colorRTV.GetAddressOf(), m_depthDSV.Get());

        // Set render states
        m_ctx->RSSetState(m_rsNoCull.Get());
        // The editor draws through the same immediate context after this pass.
        // Rebind the D3D defaults so its previous blend/depth state cannot
        // suppress or alter the scene viewport draws.
        const FLOAT blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_ctx->OMSetBlendState(nullptr, blendFactor, 0xffffffffu);
        m_ctx->OMSetDepthStencilState(m_depthReverseZ.Get(), 0);

        // Configure constant buffers
        m_ctx->VSSetConstantBuffers(0, 1, m_frameCB.GetAddressOf());
        m_ctx->PSSetConstantBuffers(0, 1, m_frameCB.GetAddressOf());

        // Bind samplers
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        m_ctx->PSSetSamplers(1, 1, m_samShadow.GetAddressOf());

        // Render the current scene into the directional shadow map before any
        // color pass samples it.
        if (m_activeGpuTimingSlot >= 0)
            MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].shadowStart.Get());
        if (m_enableShadows && ShadowsAvailable())
        {
            const auto tShadow0 = std::chrono::high_resolution_clock::now();
            if (m_worldMode && m_worldVegetationEnabled)
            {
                // World vegetation shadows use a cheaper distance cap than color LOD.
                RenderWorldVegetationShadowPass(cam);
            }
            if (!m_worldMode || m_sceneObjectsInWorldMode)
            {
                RenderShadowPass(objects, count,
                    sceneGridSourceObjects, sceneGridRebased ? 1 : 0,
                    sceneGridRebased ? -sceneGridCamAbs[0] : 0.0,
                    sceneGridRebased ? -sceneGridCamAbs[1] : 0.0,
                    sceneGridRebased ? -sceneGridCamAbs[2] : 0.0);
            }
            cpuShadowMs += msSince(tShadow0, std::chrono::high_resolution_clock::now());
        }
        if (m_activeGpuTimingSlot >= 0)
            MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].shadowEnd.Get());
        if (m_activeGpuTimingSlot >= 0 &&
            !(m_enableShadows && ShadowsAvailable() && (!m_worldMode || m_sceneObjectsInWorldMode)))
        {
            // Scene shadow pass did not run (shadows off / world-vegetation-only path):
            // close the per-cascade queries so GPU timing stays valid (~0 ms each).
            GpuTimingReadback& slot = m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)];
            for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
            {
                MarkGpuTimingTimestamp(slot.cascadeStart[cascadeIndex].Get());
                MarkGpuTimingTimestamp(slot.cascadeEnd[cascadeIndex].Get());
            }
        }

        // Bind shadow map SRV only after its depth pass has finished writing.
        ID3D11ShaderResourceView* shadowSRV = m_enableShadows ? m_shadowSRV.Get() : nullptr;
        m_ctx->PSSetShaderResources(2, 1, &shadowSRV);
        m_ctx->PSSetConstantBuffers(3, 1, m_shadowCascadeCB.GetAddressOf());

        // Render sky
        if (m_activeGpuTimingSlot >= 0)
            MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].sceneStart.Get());
        RenderSky();

        // Render grid (editor floor)
        UpdateObjectCB();
        m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
        m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
        // The grid is an editor guide for object scenes. Drawing it in world
        // mode places a flat plane through streamed terrain and obscures the
        // terrain's own height and material shading.
        if (!m_worldMode && drawSceneGrid)
            RenderGrid();

        // Render scene objects. F4 can draw imported assets in the same local
        // frame as streamed terrain while suppressing generated demo vegetation.
        if (!m_worldMode || m_sceneObjectsInWorldMode)
        {
            // Render the scene objects
            if (objects != nullptr && count > 0)
            {
                const float sceneAspect = m_h > 0
                    ? static_cast<float>(m_w) / static_cast<float>(m_h)
                    : 1.0f;
                const Frustum sceneFrustum = Frustum::FromViewProj(
                    Mul(cam.ViewMatrix(), cam.Proj(sceneAspect)));

                auto drawSceneObject = [&](const SceneObject& object, uint32_t objectIndex)
                {
                    const int prim = object.meshIndex;
                    const bool usesImportedMesh = !object.meshAssetPath.empty();
                    CLODMesh* importedMesh = nullptr;
                    if (usesImportedMesh)
                    {
                        // Render path must not do disk I/O. Imported meshes must be preloaded
                        // via LoadMeshAsset()/PreloadSceneMeshes() before Render().
                        importedMesh = const_cast<CLODMesh*>(ResolveObjectMesh(object, static_cast<int>(objectIndex)));
                        if (!importedMesh || !importedMesh->sourceVertexBuffer ||
                            !importedMesh->sourceIndexBuffer || importedMesh->sourceIndexCount == 0)
                            return;
                    }
                    else if (prim < 0 || prim >= PRIM_COUNT || m_meshIdxCount[prim] == 0 ||
                        !m_meshVB[prim] || !m_meshIB[prim])
                    {
                        return;
                    }

                    m_object = object;
                    m_object.opacity = std::isfinite(object.opacity)
                        ? std::clamp(object.opacity, 0.0f, 1.0f) : 1.0f;

                    UpdateObjectCB();
                    BindMaterialForDraw(m_object.matId);

                    m_ctx->VSSetConstantBuffers(
                        1, 1, m_objectCB.GetAddressOf());
                    // PSMesh reads opacity, texture, and shadow flags from the
                    // same per-object buffer as VSObject. Bind it to both
                    // stages so the pixel shader never sees a stale/null b1.
                    m_ctx->PSSetConstantBuffers(
                        1, 1, m_objectCB.GetAddressOf());
                    // Restore non-instanced mesh path in case a previous instanced batch was drawn.
                    m_ctx->VSSetShader(m_vsObject.Get(), nullptr, 0);
                    m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
                    m_ctx->IASetInputLayout(m_ilMesh.Get());
                    // Unbind instance stream slot left by instanced batches.
                    { ID3D11Buffer* nullVB = nullptr; UINT s0 = 0; UINT o0 = 0; m_ctx->IASetVertexBuffers(1, 1, &nullVB, &s0, &o0); }

                    if (usesImportedMesh)
                    {
                        const uint64_t clodKey = HashCLODSelectionKeyStatic(true, objectIndex, object.meshAssetPath);
                        if (RenderCLODMesh(*importedMesh, cam, object.world, sceneFrustum, clodKey))
                            return;
                        RenderSourceMesh(*importedMesh);
                        m_ctx->DrawIndexed(importedMesh->sourceIndexCount, 0, 0);
                        ++m_stats.drawCalls;
                        ++m_stats.importedFallbackDrawCalls;
                        m_stats.triangles += importedMesh->sourceIndexCount / 3;
                    }
                    else if (!RenderCLODMesh(m_clodMeshes[prim], cam, object.world, sceneFrustum,
                        HashCLODSelectionKeyStatic(false, objectIndex, std::string())))
                    {
                        RenderMesh(prim);
                        m_ctx->DrawIndexed(m_meshIdxCount[prim], 0, 0);
                        ++m_stats.drawCalls;
                        ++m_stats.importedFallbackDrawCalls;
                        m_stats.triangles += m_meshIdxCount[prim] / 3;
                    }
                };

                struct TransparentDraw
                {
                    int objectIndex;
                    float viewDepth;
                };
                std::vector<TransparentDraw> transparentObjects;
                transparentObjects.reserve(static_cast<size_t>(count));

                // Imported-mesh instancing path (opaque objects only).
                // Transparent objects keep the existing sorted per-object path.
                std::unordered_map<ImportedMeshBatchKey, size_t, ImportedMeshBatchKeyHash> batchLookup;
                std::vector<ImportedMeshBatch> batches;
                batches.reserve(64);
                batchLookup.reserve(64);
                // Track D phase 3b: GPU-cull frame setup (opt-in; CPU path retained).
                const int gpuMode = m_gpuCullMode;
                const bool gpuCullFrame = gpuMode > 0 && m_gpuCullAvailable &&
                    (gpuMode == 1 || m_gpuCull3CAvailable) &&
                    EnsureGpuCullResources(count) &&
                    EnsureGpuCullSource(sceneGridSourceObjects, count, sceneGridRebased ? 1 : 0) &&
                    (gpuMode == 1 || m_gpuCull3CReady);
                std::vector<uint32_t> gpuSlotIds;
                std::vector<GpuCullSlot> gpuSlots;
                std::vector<SceneEntryInfoGPU> gpuEntries;
                std::vector<uint32_t> gpuAssignedIndices;
                std::unordered_map<ImportedMeshBatchKey, uint32_t, ImportedMeshBatchKeyHash> gpuSlotLookup;
                bool gpuCullAborted = false;
                if (gpuCullFrame)
                {
                    // Mode 1: slot ids (UINT_MAX = unassigned). Mode 2: candidate mask (0/1).
                    gpuSlotIds.assign(static_cast<size_t>(count), gpuMode == 2 ? 0u : 0xFFFFFFFFu);
                    if (gpuMode == 2)
                        m_gpuCullMeshCandCounts.assign(m_gpuCullMeshes3C.size(), 0u);
                    gpuSlots.reserve(64);
                    gpuSlotLookup.reserve(64);
                }
                const auto batchBuildStart = std::chrono::high_resolution_clock::now();

                std::vector<uint32_t> fallbackOpaque;
                fallbackOpaque.clear();
                fallbackOpaque.reserve(static_cast<size_t>(count));

                // Transparent (BLEND) objects previously bypassed ALL culling: every
                // such object in the scene was drawn per-object every frame (F4:
                // 1005 fallback draws vs ~300 visible). Apply the same conservative
                // AABB frustum cull as the opaque instanced path (pixel-identical),
                // plus the explicit imported-instance max-distance profile when set
                // (same value as opaque). Unknown bounds => visible (safe fallback).
                auto transparentObjectVisible = [&](const SceneObject& obj, int objectIndex) -> bool
                {
                    Vec3 localMin(-0.5f, -0.5f, -0.5f), localMax(0.5f, 0.5f, 0.5f);
                    if (!obj.meshAssetPath.empty())
                    {
                        const CLODMesh* foundMesh = ResolveObjectMesh(obj, objectIndex);
                        if (!foundMesh)
                            return true; // drawSceneObject no-ops on missing mesh
                        const CLODMesh& mesh = *foundMesh;
                        bool haveBounds = false;
                        if (mesh.hierarchy.hierarchy.rootIndex != clod::MeshCluster::InvalidIndex() &&
                            mesh.hierarchy.hierarchy.rootIndex < mesh.hierarchy.hierarchy.clusters.size())
                        {
                            const auto& b = mesh.hierarchy.hierarchy.clusters[mesh.hierarchy.hierarchy.rootIndex].bounds;
                            localMin = Vec3(b.min.x, b.min.y, b.min.z);
                            localMax = Vec3(b.max.x, b.max.y, b.max.z);
                            haveBounds = true;
                        }
                        else if (mesh.hasLocalBounds)
                        {
                            localMin = mesh.localBoundsMin;
                            localMax = mesh.localBoundsMax;
                            haveBounds = true;
                        }
                        if (!haveBounds)
                            return true;
                    }
                    else
                    {
                        // Primitive bounds mirror BuildImportedInstanceForObject.
                        switch (obj.meshIndex)
                        {
                        case PRIM_SPHERE: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
                        case PRIM_PLANE:  localMin = Vec3(-0.5f,-0.01f,-0.5f); localMax = Vec3(0.5f,0.01f,0.5f); break;
                        case PRIM_CAPSULE: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
                        case PRIM_CYLINDER: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
                        default: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
                        }
                    }
                    Vec3 worldMin, worldMax;
                    Renderer_TransformAABB(obj.world, localMin, localMax, worldMin, worldMax);
                    for (int p = 0; p < 6; ++p)
                    {
                        const Plane& pl = sceneFrustum.p[p];
                        Vec3 pv;
                        pv.x = (pl.a >= 0.0f) ? worldMax.x : worldMin.x;
                        pv.y = (pl.b >= 0.0f) ? worldMax.y : worldMin.y;
                        pv.z = (pl.c >= 0.0f) ? worldMax.z : worldMin.z;
                        if (pl.a * pv.x + pl.b * pv.y + pl.c * pv.z + pl.d < 0.0f)
                        {
                            m_stats.importedInstancesFrustumCulled++;
                            return false;
                        }
                    }
                    if (m_importedInstanceMaxDistance > 0.0f)
                    {
                        const Vec3 center((worldMin.x + worldMax.x) * 0.5f, (worldMin.y + worldMax.y) * 0.5f, (worldMin.z + worldMax.z) * 0.5f);
                        const Vec3 d = center - cam.pos;
                        const float dist2 = d.x*d.x + d.y*d.y + d.z*d.z;
                        const float maxD = m_importedInstanceMaxDistance;
                        if (dist2 > maxD * maxD)
                        {
                            m_stats.importedInstancesDistanceCulled++;
                            return false;
                        }
                    }
                    return true;
                };

                for (int candI : sceneCandidateIndices)
                {
                    const int i = candI;
                    // Small-prop distance fade (grass/fern/bush <2m world height
                    // projecting under the threshold): cull entirely so coarse
                    // cuts cannot speckle distant ground. Trees/rocks unaffected.
                    if (m_propFadePx > 0.0f && !objects[i].meshAssetPath.empty() && m_h > 0)
                    {
                        if (const CLODMesh* pm = ResolveObjectMesh(objects[i], i))
                        {
                            Vec3 bmn(0.0f, 0.0f, 0.0f), bmx(0.0f, 0.0f, 0.0f);
                            bool haveB = false;
                            if (pm->hierarchy.hierarchy.rootIndex != clod::MeshCluster::InvalidIndex() &&
                                pm->hierarchy.hierarchy.rootIndex < pm->hierarchy.hierarchy.clusters.size())
                            {
                                const auto& b = pm->hierarchy.hierarchy.clusters[pm->hierarchy.hierarchy.rootIndex].bounds;
                                bmn = Vec3(b.min.x, b.min.y, b.min.z); bmx = Vec3(b.max.x, b.max.y, b.max.z); haveB = true;
                            }
                            else if (pm->hasLocalBounds)
                            {
                                bmn = pm->localBoundsMin; bmx = pm->localBoundsMax; haveB = true;
                            }
                            if (haveB)
                            {
                                const double sy2 = std::sqrt(static_cast<double>(objects[i].world.m[1][0]) * objects[i].world.m[1][0] +
                                    static_cast<double>(objects[i].world.m[1][1]) * objects[i].world.m[1][1] +
                                    static_cast<double>(objects[i].world.m[1][2]) * objects[i].world.m[1][2]);
                                const double heightWorld = static_cast<double>(bmx.y - bmn.y) * sy2;
                                if (heightWorld > 0.0 && heightWorld < 6.0)
                                {
                                    const float dx = objects[i].world.m[3][0] - cam.pos.x;
                                    const float dy = objects[i].world.m[3][1] - cam.pos.y;
                                    const float dz = objects[i].world.m[3][2] - cam.pos.z;
                                    const float distC = std::sqrt(dx*dx + dy*dy + dz*dz);
                                    const float tanHalf = std::tan(cam.fovYDeg * kDeg2Rad * 0.5f);
                                    if (distC > 0.05f && tanHalf > 1.0e-6f)
                                    {
                                        const double projPx = heightWorld * static_cast<double>(m_h) /
                                            (2.0 * static_cast<double>(distC) * static_cast<double>(tanHalf));
                                        if (projPx < static_cast<double>(m_propFadePx))
                                        {
                                            ++m_stats.importedInstancesDistanceCulled;
                                            continue;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    const float opacity = std::isfinite(objects[i].opacity)
                        ? std::clamp(objects[i].opacity, 0.0f, 1.0f) : 1.0f;
                    if (opacity < 0.999f)
                    {
                        if (opacity > 0.0f && transparentObjectVisible(objects[i], i))
                        {
                            const Vec3 center(objects[i].world.m[3][0],
                                objects[i].world.m[3][1], objects[i].world.m[3][2]);
                            const float depth = Dot(center - cam.pos, cam.fwd);
                            transparentObjects.push_back({ i,
                                std::isfinite(depth) ? depth : (std::numeric_limits<float>::lowest)() });
                        }
                        continue;
                    }

                    if (!m_importedInstancingEnabled)
                    {
                        fallbackOpaque.push_back(static_cast<uint32_t>(i));
                        continue;
                    }

                    // Milestone scope: imported-mesh instancing. Keep primitives on the existing
                    // per-object path (which also preserves primitive CLOD behavior).
                    if (objects[i].meshAssetPath.empty())
                    {
                        fallbackOpaque.push_back(static_cast<uint32_t>(i));
                        continue;
                    }

                    if (gpuCullFrame && gpuMode == 2)
                    {
                        // 3c: no CPU selection - mask this candidate for GPU LOD+cull.
                        // Static-ineligible objects (no mesh / transparent handled
                        // above / prim handled above) keep the CPU fallback path.
                        if (m_gpuCullMeshIdx[static_cast<size_t>(i)] < 0)
                        {
                            fallbackOpaque.push_back(static_cast<uint32_t>(i));
                            continue;
                        }
                        gpuSlotIds[static_cast<size_t>(i)] = 1u;
                        if (static_cast<size_t>(m_gpuCullMeshIdx[static_cast<size_t>(i)]) < m_gpuCullMeshCandCounts.size())
                            m_gpuCullMeshCandCounts[static_cast<size_t>(m_gpuCullMeshIdx[static_cast<size_t>(i)])]++;
                        gpuAssignedIndices.push_back(static_cast<uint32_t>(i));
                        ++m_stats.importedInstancesSubmitted;
                        continue;
                    }

                    if (gpuCullFrame && !gpuCullAborted)
                    {
                        // GPU-cull assignment: CPU level/key selection only (the
                        // frustum/distance cull runs in the compute shader).
                        ImportedInstanceSelection sel;
                        ImportedInstanceFallbackReason reason = ImportedInstanceFallbackReason::None;
                        const auto cullStart = std::chrono::high_resolution_clock::now();
                        const bool okSel = SelectImportedInstanceForObject(objects[i], static_cast<uint32_t>(i), cam, sel, reason);
                        m_stats.importedCullCpuMs += std::chrono::duration<float, std::milli>(std::chrono::high_resolution_clock::now() - cullStart).count();
                        if (!okSel)
                        {
                            fallbackOpaque.push_back(static_cast<uint32_t>(i));
                            continue;
                        }
                        gpuAssignedIndices.push_back(static_cast<uint32_t>(i));
                        ImportedMeshBatchKey key = sel.key;
                        key.materialId = objects[i].matId;
                        key.alphaBlend = false;
                        m_stats.importedInstancesSubmitted++;
                        auto sit = gpuSlotLookup.find(key);
                        uint32_t slotIdx = 0;
                        if (sit == gpuSlotLookup.end())
                        {
                            if (gpuSlots.size() >= 256)
                            {
                                gpuCullAborted = true;
                            }
                            else
                            {
                                auto fit = m_importedMeshes.find(key.meshPath);
                                if (fit == m_importedMeshes.end())
                                {
                                    fallbackOpaque.push_back(static_cast<uint32_t>(i));
                                    continue;
                                }
                                const CLODMesh& mesh = fit->second;
                                GpuCullSlot slot;
                                slot.key = key;
                                slot.levelSolid = sel.levelSolid;
                                slot.isLevel = key.clodLevel >= 0;
                                slot.sourceTrisPerInstance = mesh.sourceIndexCount / 3;
                                slot.entryBegin = static_cast<uint32_t>(gpuEntries.size());
                                slotIdx = static_cast<uint32_t>(gpuSlots.size());
                                if (slot.isLevel)
                                {
                                    const auto& cut = mesh.levelCutClusters[static_cast<size_t>(key.clodLevel)];
                                    slot.clusterCountAll = static_cast<uint32_t>(cut.size());
                                    slot.trisPerInstance = 0;
                                    for (uint32_t ci : cut)
                                    {
                                        if (ci >= mesh.hierarchy.hierarchy.clusters.size())
                                            continue;
                                        const clod::MeshCluster& cl = mesh.hierarchy.hierarchy.clusters[ci];
                                        if (cl.indexCount == 0)
                                            continue;
                                        slot.trisPerInstance += cl.indexCount / 3;
                                        gpuEntries.push_back(SceneEntryInfoGPU{ slotIdx, cl.indexCount, cl.firstIndex, static_cast<uint32_t>(cl.baseVertex) });
                                    }
                                }
                                else
                                {
                                    slot.clusterCountAll = 1;
                                    slot.trisPerInstance = mesh.sourceIndexCount / 3;
                                    gpuEntries.push_back(SceneEntryInfoGPU{ slotIdx, sel.indexCount, 0u, 0u });
                                }
                                slot.entryCount = static_cast<uint32_t>(gpuEntries.size()) - slot.entryBegin;
                                if (gpuEntries.size() > 16384)
                                    gpuCullAborted = true;
                                gpuSlotLookup.emplace(key, slotIdx);
                                gpuSlots.push_back(std::move(slot));
                            }
                        }
                        else
                        {
                            slotIdx = sit->second;
                        }
                        if (gpuCullAborted)
                            continue; // assigned index already recorded for fallback
                        gpuSlots[slotIdx].assigned++;
                        gpuSlotIds[static_cast<size_t>(i)] = slotIdx;
                        continue;
                    }

                    ImportedInstanceGPU inst{};
                    ImportedMeshBatchKey key{};
                    uint32_t indexCount = 0;
                    ImportedInstanceFallbackReason reason = ImportedInstanceFallbackReason::None;
                    const auto cullStart = std::chrono::high_resolution_clock::now();
                    const bool ok = BuildImportedInstanceForObject(objects[i], static_cast<uint32_t>(i), cam, sceneFrustum, inst, key, indexCount, reason);
                    m_stats.importedCullCpuMs += std::chrono::duration<float, std::milli>(std::chrono::high_resolution_clock::now() - cullStart).count();
                    if (!ok)
                    {
                        // Frustum/distance culling already accounted for inside BuildImportedInstanceForObject.
                        // reason==None means "culled / no draw needed" (safe to skip).
                        if (reason == ImportedInstanceFallbackReason::None)
                            continue;
                        // Unsupported/unsafe cases (unloaded mesh, unexpected state): fall back to the
                        // existing per-object path. It will also skip safely if resources are missing.
                        fallbackOpaque.push_back(static_cast<uint32_t>(i));
                        continue;
                    }

                    m_stats.importedInstancesSubmitted++;
                    m_stats.importedInstancesVisible++;

                    auto it = batchLookup.find(key);
                    if (it == batchLookup.end())
                    {
                        ImportedMeshBatch b;
                        b.key = key;
                        b.instances.push_back(inst);
                        b.objectIndices.push_back(static_cast<uint32_t>(i));
                        b.totalTriangles = static_cast<uint64_t>(indexCount / 3);
                        size_t idxBatch = batches.size();
                        batches.push_back(std::move(b));
                        batchLookup.emplace(key, idxBatch);
                    }
                    else
                    {
                        ImportedMeshBatch& b = batches[it->second];
                        b.instances.push_back(inst);
                        b.objectIndices.push_back(static_cast<uint32_t>(i));
                        b.totalTriangles += static_cast<uint64_t>(indexCount / 3);
                    }
                }

                m_stats.importedBatchCpuMs += std::chrono::duration<float, std::milli>(std::chrono::high_resolution_clock::now() - batchBuildStart).count();
                if (gpuCullFrame && gpuCullAborted)
                {
                    for (uint32_t oi : gpuAssignedIndices)
                        fallbackOpaque.push_back(oi);
                }
                m_stats.importedBatches = static_cast<uint32_t>((gpuCullFrame && !gpuCullAborted)
                    ? (gpuMode == 2 ? m_gpuCullCombos.size() : gpuSlots.size()) : batches.size());

                // Draw instanced opaque batches.
                const auto submitStart = std::chrono::high_resolution_clock::now();
                bool gpuSubmitted = false;
                if (gpuCullFrame && !gpuCullAborted)
                {
                    gpuSubmitted = (gpuMode == 2)
                        ? SubmitGpuCullDraws3C(gpuSlotIds, cam, sceneFrustum, sceneGridRebased, sceneGridCamAbs)
                        : SubmitGpuCullDraws(gpuSlots, gpuEntries, gpuSlotIds, cam, sceneFrustum, sceneGridRebased, sceneGridCamAbs);
                    if (!gpuSubmitted)
                    {
                        for (uint32_t oi : gpuAssignedIndices)
                            fallbackOpaque.push_back(oi);
                    }
                }
                if (!gpuSubmitted)
                {
                for (const ImportedMeshBatch& b : batches)
                {
                    if (b.instances.empty()) continue;
                    // If a batch is huge and exceeds capacity/budget, split into chunks.
                    const uint32_t maxCount = (std::min)(kImportedInstanceMaxCount,
                        static_cast<uint32_t>(kImportedInstanceBufferBudgetBytes / sizeof(ImportedInstanceGPU)));
                    if (b.instances.size() > maxCount)
                    {
                        size_t offset = 0;
                        while (offset < b.instances.size())
                        {
                            const size_t take = (std::min)(static_cast<size_t>(maxCount), b.instances.size() - offset);
                            ImportedMeshBatch chunk = b;
                            chunk.instances.assign(b.instances.begin() + offset, b.instances.begin() + offset + take);
                            chunk.objectIndices.assign(b.objectIndices.begin() + offset, b.objectIndices.begin() + offset + take);
                            if (!RenderImportedInstanceBatch(chunk))
                            {
                                // Safe fallback: draw these objects individually (no silent drop).
                                for (uint32_t oi : chunk.objectIndices)
                                    fallbackOpaque.push_back(oi);
                            }
                            offset += take;
                        }
                        continue;
                    }
                    if (!RenderImportedInstanceBatch(b))
                    {
                        // Safe fallback: draw these objects individually (no silent drop).
                        for (uint32_t oi : b.objectIndices)
                            fallbackOpaque.push_back(oi);
                    }
                }
                }
                m_stats.importedSubmitCpuMs += std::chrono::duration<float, std::milli>(
                    std::chrono::high_resolution_clock::now() - submitStart).count();

                // Fallback opaque draws (disabled instancing, unsupported cases, or capacity failures).
                for (uint32_t oi : fallbackOpaque)
                {
                    if (oi >= static_cast<uint32_t>(count)) continue;
                    ++m_stats.importedFallbackObjects;
                    drawSceneObject(objects[oi], oi);
                }

                // Standard alpha blending needs back-to-front order; keeping
                // depth testing while disabling depth writes preserves opaque
                // occlusion without letting one transparent object hide another.
                std::stable_sort(transparentObjects.begin(), transparentObjects.end(),
                    [](const TransparentDraw& a, const TransparentDraw& b)
                    {
                        return a.viewDepth > b.viewDepth;
                    });
                if (!transparentObjects.empty())
                {
                    m_ctx->OMSetBlendState(m_alphaBlend.Get(), blendFactor, 0xffffffffu);
                    m_ctx->OMSetDepthStencilState(m_depthReadOnly.Get(), 0);
                    for (const TransparentDraw& draw : transparentObjects)
                        drawSceneObject(objects[draw.objectIndex], static_cast<uint32_t>(draw.objectIndex));
                    ID3D11ShaderResourceView* noMaterial = nullptr;
                    m_ctx->PSSetShaderResources(1, 1, &noMaterial);
                    m_ctx->OMSetBlendState(nullptr, blendFactor, 0xffffffffu);
                    m_ctx->OMSetDepthStencilState(m_depthReverseZ.Get(), 0);
                }
            }
        }
        if (m_worldMode)
        {
            // The world instancing pass currently uses vertex tint only. Clear
            // any selected scene material before reusing the mesh pixel shader.
            m_object.matId = 0;
            m_object.opacity = 1.0f;
            UpdateObjectCB();
            ID3D11ShaderResourceView* noMaterial = nullptr;
            m_ctx->PSSetShaderResources(1, 1, &noMaterial);

            // WORLD mode: CPU frustum culling for terrain + GPU-driven instance culling
            if (m_world && m_tg && m_devInit)
            {
                // 1. CPU frustum culling for terrain chunks and LOD selection
                const auto tCull0 = std::chrono::high_resolution_clock::now();
                Frustum frustum = Frustum::FromViewProj(Mul(cam.ViewMatrix(), cam.Proj((float)m_w / m_h)));
                CullResult cullResult;
                CullWorld(*m_world, frustum, cam.pos, m_cull, cullResult);
                const auto tCull1 = std::chrono::high_resolution_clock::now();
                UpdateHeightTilePrefetch(cam, &cullResult);
                UpdateHeightGpuResidency();
                const auto tCull2 = std::chrono::high_resolution_clock::now();
                cpuTerrainMs += msSince(tCull0, tCull1);
                cpuHeightStreamingMs += msSince(tCull1, tCull2);

                // Update stats
                m_stats.cellsTotal = cullResult.cellsTotal;
                m_stats.cellsVisible = cullResult.cellsVisible;

                // 1.5 GPU instance culling (alternative path using cube proxy mesh)
                // Extract frustum planes for CullInstances.
                // Clip-space plane extraction for row-vector matrices and D3D's 0..w
                // depth range. Reverse-Z swaps which depth boundary is physically near.
                Mat4 vp = Mul(cam.ViewMatrix(), cam.Proj((float)m_w / m_h));
                Vec4 frustumPlanes[6];
                frustumPlanes[0] = NormalizePlane(Vec4(vp.m[0][3] + vp.m[0][0], vp.m[1][3] + vp.m[1][0], vp.m[2][3] + vp.m[2][0], vp.m[3][3] + vp.m[3][0])); // Left
                frustumPlanes[1] = NormalizePlane(Vec4(vp.m[0][3] - vp.m[0][0], vp.m[1][3] - vp.m[1][0], vp.m[2][3] - vp.m[2][0], vp.m[3][3] - vp.m[3][0])); // Right
                frustumPlanes[2] = NormalizePlane(Vec4(vp.m[0][3] + vp.m[0][1], vp.m[1][3] + vp.m[1][1], vp.m[2][3] + vp.m[2][1], vp.m[3][3] + vp.m[3][1])); // Bottom
                frustumPlanes[3] = NormalizePlane(Vec4(vp.m[0][3] - vp.m[0][1], vp.m[1][3] - vp.m[1][1], vp.m[2][3] - vp.m[2][1], vp.m[3][3] - vp.m[3][1])); // Top
                frustumPlanes[4] = NormalizePlane(Vec4(vp.m[0][3] - vp.m[0][2], vp.m[1][3] - vp.m[1][2], vp.m[2][3] - vp.m[2][2], vp.m[3][3] - vp.m[3][2])); // Near (reverse-Z)
                frustumPlanes[5] = NormalizePlane(Vec4(vp.m[0][2], vp.m[1][2], vp.m[2][2], vp.m[3][2])); // Far (reverse-Z)
                // GPU instance culling with cube proxy mesh
                if (m_world && m_worldVegetationEnabled)
                    CullInstances(m_world->trees, frustumPlanes, cam.pos, m_cull.treeLod[2]);

                // 2. Render terrain with LOD based on cull result
                // Terrain uses heightfield + PBR-capable shader with procedural fallback when no textures are bound.
                const bool terrainHasMaterial = m_terrainMaterialId > 0;
                const PBRMaterialRecord& terrainMat = GetMaterialRecord(m_terrainMaterialId);

                {
                    D3D11_MAPPED_SUBRESOURCE ms = {};
                    if (SUCCEEDED(m_ctx->Map(m_objectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                    {
                        ObjectCB* cb = (ObjectCB*)ms.pData;
                        cb->world = ob::Identity();
                        cb->normalMat = ob::Identity();
                        cb->objColor = Vec4(0.85f, 0.85f, 0.85f, 1.0f);
                        cb->hasTex = terrainHasMaterial ? 1.0f : 0.0f;
                        cb->recvShadow = 1.0f;
                        cb->lodDither = 1.0f;
                        cb->lodDitherMode = 0.0f;
                        cb->alphaCutoff = 0.5f;
                        cb->roughnessFactor = terrainHasMaterial ? terrainMat.roughnessFactor : 0.45f;
                        cb->metallicFactor = terrainHasMaterial ? terrainMat.metallicFactor : 0.1f;
                        cb->aoStrength = terrainHasMaterial ? terrainMat.aoStrength : 1.0f;
                        cb->normalScale = terrainHasMaterial ? terrainMat.normalScale : 1.0f;
                        cb->emissiveFactor = terrainHasMaterial ? terrainMat.emissiveFactor : 0.0f;
                        cb->materialFlags = static_cast<float>(terrainMat.flags);
                        cb->padMat0 = 0.0f;
                        if (m_terrainGroundMaterialId > 0)
                        {
                            const auto& ground = GetMaterialRecord(m_terrainGroundMaterialId).textures;
                            unsigned flags = 0;
                            if (GetTextureSRV(ground.albedo)) flags |= 1u;
                            if (GetTextureSRV(ground.normal)) flags |= 2u;
                            if (GetTextureSRV(ground.roughness)) flags |= 4u;
                            if (GetTextureSRV(ground.ao)) flags |= 8u;
                            cb->padMat0 = static_cast<float>(flags);
                        }
                        m_ctx->Unmap(m_objectCB.Get(), 0);
                    }
                    m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                    m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                }
                const auto tTerrain0 = std::chrono::high_resolution_clock::now();
                if (m_activeGpuTimingSlot >= 0)
                {
                    MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].terrainStart.Get());
                    terrainGpuTimed = true;
                }
                m_ctx->VSSetShader(m_vsTerrain.Get(), nullptr, 0);
                m_ctx->PSSetShader(m_psTerrain.Get(), nullptr, 0);
                m_ctx->IASetInputLayout(m_ilTerrain.Get());
                m_ctx->VSSetConstantBuffers(0, 1, m_frameCB.GetAddressOf());
                m_ctx->VSSetConstantBuffers(2, 1, m_heightTilesCB.GetAddressOf());
                m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
                ID3D11ShaderResourceView* heightField = m_heightSRV.Get();
                ID3D11ShaderResourceView* heightTiles = m_heightTileSRV.Get();
                m_ctx->VSSetShaderResources(0, 1, &heightField);
                m_ctx->VSSetShaderResources(4, 1, &heightTiles);
                // Bind PBR texture slots: terrain material if available, otherwise null for procedural fallback
                if (terrainHasMaterial)
                {
                    BindMaterialForDraw(m_terrainMaterialId);
                }
                else
                {
                    ID3D11ShaderResourceView* nullPbRs[7] = {};
                    m_ctx->PSSetShaderResources(1, 1, &nullPbRs[0]);
                    m_ctx->PSSetShaderResources(5, 6, &nullPbRs[1]);
                }

                ID3D11ShaderResourceView* groundViews[4] = {};
                if (m_terrainGroundMaterialId > 0)
                {
                    const auto& ground = GetMaterialRecord(m_terrainGroundMaterialId).textures;
                    groundViews[0] = GetTextureSRV(ground.albedo);
                    groundViews[1] = GetTextureSRV(ground.normal);
                    groundViews[2] = GetTextureSRV(ground.roughness);
                    groundViews[3] = GetTextureSRV(ground.ao);
                }
                m_ctx->PSSetShaderResources(12, 4, groundViews);

                std::array<UINT, 4> terrainStartInstance = {};
                std::array<UINT, 4> terrainInstanceCount = {};
                size_t visibleTerrainCount = 0;
                for (int lod = 0; lod < 4; ++lod)
                    visibleTerrainCount += cullResult.terrain[lod].size();

                m_terrainChunkInstanceScratch.clear();
                bool terrainStreamReady = EnsureTerrainChunkInstanceCapacity(visibleTerrainCount);
                if (terrainStreamReady)
                {
                    for (int lod = 0; lod < 4; ++lod)
                    {
                        terrainStartInstance[lod] = static_cast<UINT>(
                            m_terrainChunkInstanceScratch.size());
                        for (uint32_t chunkIdx : cullResult.terrain[lod])
                            m_terrainChunkInstanceScratch.push_back({ chunkIdx });
                        terrainInstanceCount[lod] = static_cast<UINT>(
                            cullResult.terrain[lod].size());
                    }

                    if (!m_terrainChunkInstanceScratch.empty())
                    {
                        D3D11_MAPPED_SUBRESOURCE mapped = {};
                        const HRESULT mapHr = m_ctx->Map(m_terrainChunkInstanceVB.Get(), 0,
                            D3D11_MAP_WRITE_DISCARD, 0, &mapped);
                        if (FAILED(mapHr))
                        {
                            m_lastError = "Failed to upload visible terrain chunk ids: " +
                                std::to_string(mapHr);
                            terrainStreamReady = false;
                        }
                        else
                        {
                            std::memcpy(mapped.pData, m_terrainChunkInstanceScratch.data(),
                                m_terrainChunkInstanceScratch.size() * sizeof(TerrainChunkInstance));
                            m_ctx->Unmap(m_terrainChunkInstanceVB.Get(), 0);
                        }
                    }
                }

                if (terrainStreamReady)
                {
                    ID3D11Buffer* terrainVertexBuffers[2] = {
                        m_terrainVB.Get(), m_terrainChunkInstanceVB.Get() };
                    const UINT terrainStrides[2] = {
                        static_cast<UINT>(sizeof(float) * 3),
                        static_cast<UINT>(sizeof(TerrainChunkInstance)) };
                    const UINT terrainOffsets[2] = { 0, 0 };
                    m_ctx->IASetVertexBuffers(0, 2, terrainVertexBuffers,
                        terrainStrides, terrainOffsets);

                    for (int lod = 0; lod < 4; ++lod)
                    {
                        if (terrainInstanceCount[lod] == 0 || m_tg->idx[lod].empty())
                            continue;

                        m_ctx->IASetIndexBuffer(m_terrainIB[lod].Get(), DXGI_FORMAT_R32_UINT, 0);
                        const UINT indexCount = static_cast<UINT>(m_tg->idx[lod].size());
                        m_ctx->DrawIndexedInstanced(indexCount, terrainInstanceCount[lod],
                            0, 0, terrainStartInstance[lod]);
                        ++m_stats.drawCalls;
                        // Terrain PBR support enabled: only count as unsupported when no custom material set
                        if (!terrainHasMaterial) ++m_stats.unsupportedPbrTexturePathDraws;
                        m_stats.terrainChunksDrawn += terrainInstanceCount[lod];
                        m_stats.triangles += static_cast<uint64_t>(indexCount / 3) *
                            terrainInstanceCount[lod];
                    }
                }
                ID3D11ShaderResourceView* noHeightField = nullptr;
                m_ctx->VSSetShaderResources(0, 1, &noHeightField);
                m_ctx->VSSetShaderResources(4, 1, &noHeightField);
                ID3D11Buffer* noHeightTilesCB = nullptr;
                m_ctx->VSSetConstantBuffers(2, 1, &noHeightTilesCB);
                cpuTerrainMs += msSince(tTerrain0, std::chrono::high_resolution_clock::now());
                if (m_activeGpuTimingSlot >= 0 && terrainGpuTimed)
                    MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].terrainEnd.Get());

                // 3-4. GPU-driven culling and indirect drawing for trees and rocks.
                // Unsupported for 4K/PBR texture residency/material maps: world instancing uses vertex colors + m_psObject instanced path (no material textures).
                // HLOD proxies (when enabled) also use vertex colors/default material only.
                // Keep GPU distance rejection consistent with the per-species world LOD bands.
                if (m_worldVegetationEnabled)
                {
                const auto tVeg0 = std::chrono::high_resolution_clock::now();
                // HLOD selection/render uses these scratch vectors (cleared below) to avoid
                // per-frame heap churn. They are renderer-owned and frame-scoped.
                std::vector<uint32_t>& hlodCoveredCells = m_hlodSelection.coveredCells;
                std::vector<uint32_t>& srcTreeCells = m_hlodSelection.srcTreeCells;
                std::vector<uint32_t>& srcRockCells = m_hlodSelection.srcRockCells;
                m_stats.hlodEnabled = m_hlodEnabled;
                m_stats.hlodUploadBytesThisFrame = 0;
                m_hlodUploadBytesThisFrame = 0;
                m_stats.hlodVisibleCandidates = 0;
                m_stats.hlodRequests = 0;
                m_stats.hlodRenderedCells = 0;
                m_stats.hlodRenderedBatches = 0;
                m_stats.hlodRenderedDrawCalls = 0;
                m_stats.hlodRenderedTriangles = 0;
                m_stats.hlodFallbackMissing = 0;
                m_stats.hlodFallbackNotReady = 0;
                m_stats.hlodCoverageRejected = 0;
                m_stats.hlodEmptyCells = 0;
                m_stats.hlodSelectCpuMs = 0.0f;
                m_stats.hlodUploadCpuMs = 0.0f;
                if (m_hlodEnabled)
                {
                    EnsureHLODCacheInitialized();
                    const auto tHlod0 = std::chrono::high_resolution_clock::now();
                    const auto hlodCacheStatsPre = m_hlodCache.GetStats();
                    const bool hlodHasProxyState = !m_hlodGpu.empty() || !m_hlodPendingUploads.empty()
                        || hlodCacheStatsPre.resident > 0 || hlodCacheStatsPre.pending > 0;
                    // No-coverage fast path: when HLOD never covered cells and there is no proxy state yet,
                    // skip full selection most frames. Periodic rescans still discover/build proxies so HLOD
                    // activates when the camera enters range. Source rendering remains the fallback (correct).
                    const bool hlodNoCoverageIdle = !m_hlodHadCoveredCellsLastFrame && !hlodHasProxyState;
                    const bool runHlodSelectionThisFrame = !hlodNoCoverageIdle || ((m_renderFrame % 16ull) == 0ull);
                    const int chunks = m_world->hf.chunks;
                    const size_t expectedCells = (chunks > 0) ? static_cast<size_t>(chunks) * static_cast<size_t>(chunks) : 0;
                    const float cellWidth = static_cast<float>(m_world->hf.quads) * m_world->hf.cell;
                    const float treeMax = m_cull.treeLod[2];
                    const float rockMax = m_cull.rockLod[1];
                    // Conservative: consider HLOD only beyond the far source-LOD band floor
                    // (checkpoint decision: max(treeLod[1], rockLod[1]) + padding), and never
                    // beyond normal source max range. Missing/not-ready proxies fall back to source.
                    const float hlodStart = (std::max)(m_cull.treeLod[1], m_cull.rockLod[1]) + m_hlodStartDistancePadding;
                    const float maxSourceDistance = (std::max)(treeMax, rockMax);
                    if (m_hlodSelection.selectedMask.size() != expectedCells) m_hlodSelection.selectedMask.assign(expectedCells, 0);
                    else std::fill(m_hlodSelection.selectedMask.begin(), m_hlodSelection.selectedMask.end(), uint8_t(0));
                    m_hlodSelection.selectedCells.clear();
                    hlodCoveredCells.clear();
                    srcTreeCells.clear();
                    srcRockCells.clear();

                    auto considerCell = [&](uint32_t cellIndex)
                    {
                        if (cellIndex >= expectedCells) return;
                        if (cellIndex < m_hlodSelection.selectedMask.size() && m_hlodSelection.selectedMask[cellIndex] != 0) return;
                        const int cx = static_cast<int>(cellIndex % static_cast<uint32_t>(chunks));
                        const int cz = static_cast<int>(cellIndex / static_cast<uint32_t>(chunks));
                        const float minX = static_cast<float>(cx) * cellWidth;
                        const float minZ = static_cast<float>(cz) * cellWidth;
                        const float maxX = minX + cellWidth;
                        const float maxZ = minZ + cellWidth;
                        const float dx = (cam.pos.x < minX) ? (minX - cam.pos.x) : (cam.pos.x > maxX ? (cam.pos.x - maxX) : 0.0f);
                        const float dz = (cam.pos.z < minZ) ? (minZ - cam.pos.z) : (cam.pos.z > maxZ ? (cam.pos.z - maxZ) : 0.0f);
                        const float distToCell = std::sqrt(dx * dx + dz * dz);
                        // HLOD candidate only in conservative far-source band (no visibility extension).
                        // Range-check before proxy/metadata cache work to avoid per-frame lock/map overhead
                        // for the common near/out-of-range case (small-area views).
                        if (!(distToCell >= hlodStart))
                            return;
                        if (distToCell > maxSourceDistance)
                            return;

                        // Missing proxy => keep source path. Do this before metadata lookup so we don't
                        // pay metadata cache locks for distant candidates when no proxy exists yet.
                        HLODCellProxyBuildResult proxyInfo;
                        const bool haveProxy = m_hlodCache.TryGetProxyInfo(cellIndex, proxyInfo);
                        if (!haveProxy)
                        {
                            if (m_stats.hlodRequests < m_hlodMaxRequestsPerFrame)
                            {
                                m_hlodCache.Request(cellIndex, -static_cast<double>(distToCell));
                                ++m_stats.hlodRequests;
                            }
                            ++m_stats.hlodFallbackMissing;
                            return;
                        }

                        WorldCellMetadata metadata{};
                        const bool metadataReady = m_world->TryGetCellMetadata(cellIndex, metadata, 0.0);
                        if (!metadataReady)
                        {
                            ++m_stats.hlodFallbackNotReady;
                            return; // metadata unavailable; keep source fallback
                        }
                        if (metadata.trees.count == 0 && metadata.rocks.count == 0)
                        {
                            // Nothing to represent and nothing to fall back to.
                            return;
                        }

                        if (cellIndex < m_hlodSelection.selectedMask.size()) m_hlodSelection.selectedMask[cellIndex] = 1;
                        m_hlodSelection.selectedCells.push_back(cellIndex);
                        ++m_stats.hlodVisibleCandidates;

                        if (!ShouldUseHLODForCell(cullResult, cellIndex, metadata, proxyInfo, distToCell, hlodStart))
                        {
                            if (!proxyInfo.stats.completeSourceCoverage)
                                ++m_stats.hlodCoverageRejected;
                            else
                                ++m_stats.hlodFallbackNotReady;
                            return;
                        }

                        // Safe to use: schedule GPU upload / render.
                        if (proxyInfo.stats.indices > 0)
                        {
                            // Ensure GPU proxy exists or is queued for upload.
                            auto gpuIt = m_hlodGpu.find(cellIndex);
                            if (gpuIt == m_hlodGpu.end())
                            {
                                auto pendingIt = m_hlodPendingUploads.find(cellIndex);
                                if (pendingIt == m_hlodPendingUploads.end())
                                {
                                    HLODPendingUpload pending;
                                    pending.cellIndex = cellIndex;
                                    pending.builtWorldGeneration = m_worldGeneration;
                                    // Fetch full geometry only when we actually need to upload.
                                    if (!m_hlodCache.TryGet(cellIndex, pending.build))
                                    {
                                        ++m_stats.hlodFallbackMissing;
                                        return;
                                    }
                                    m_hlodPendingUploads.emplace(cellIndex, std::move(pending));
                                }
                                ++m_stats.hlodFallbackMissing;
                                return;
                            }
                            // Only suppress source when the proxy can actually be drawn safely.
                            Vec3 localOrigin;
                            if (!gpuIt->second.hasOrigin || !ResolveHLODWorldPosition(gpuIt->second.cellOrigin, cam.hasWorldPosition ? cam.worldPosition : WorldPosition{}, localOrigin))
                            {
                                ++m_stats.hlodFallbackMissing;
                                return;
                            }
                            hlodCoveredCells.push_back(cellIndex);
                        }
                        else
                        {
                            // Valid empty proxy (no vegetation) - treat as covered with no draw.
                            ++m_stats.hlodEmptyCells;
                            hlodCoveredCells.push_back(cellIndex);
                        }
                    };

                    if (runHlodSelectionThisFrame)
                    {
                        // Consider visible terrain cells as the authoritative visible-cell set.
                        // Safe bucket skip: terrain LOD buckets are partitioned by 3D AABB distance d.
                        // XZ cell distance <= d, and HLOD requires XZ distance >= hlodStart, so any bucket
                        // whose upper 3D bound <= hlodStart cannot contain qualifying cells.
                        for (int lod = 0; lod < 4; ++lod)
                        {
                            if (lod < 3 && m_cull.terrainLod[lod] <= hlodStart)
                                continue;
                            for (uint32_t cellIndex : cullResult.terrain[lod])
                                considerCell(cellIndex);
                        }
                    }

                    // Render source for nearby/eligible cells in normal cull lists (default behavior),
                    // but exclude any cell that has an HLOD proxy selected for this frame.
                    // (Selection happens above; covered cells are added to hlodCoveredCells only
                    // when a GPU proxy is resident/empty-safe.)

                    // Gather CPU cache stats.
                    const WorldHLODProxyCache::Stats cacheStats = m_hlodCache.GetStats();
                    m_stats.hlodCpuCacheBytes = cacheStats.residentBytes;
                    m_stats.hlodCpuCacheBudgetBytes = cacheStats.budgetBytes;
                    m_stats.hlodCpuCacheEvictions = cacheStats.evictions;
                    m_stats.hlodCpuCacheBuilds = cacheStats.builds;
                    m_stats.hlodPendingBuilds = cacheStats.pending;
                    m_stats.hlodReadyProxies = cacheStats.resident;
                    m_stats.hlodBuildFailures = static_cast<uint32_t>((std::min<uint64_t>)(cacheStats.buildFailures, (std::numeric_limits<uint32_t>::max)()));
                    m_stats.hlodGpuBudgetBytes = m_hlodGpuBudgetBytes;
                    m_stats.hlodGpuEvictions = m_hlodGpuEvictions;

                    // Upload a few ready proxies.
                    ProcessHLODCompletedBuilds();

                    // Render ready HLOD proxies.
                    RenderWorldHLODCells(cullResult, cam, cam.hasWorldPosition ? cam.worldPosition : WorldPosition{}, frustum, hlodCoveredCells);

                    // Build source-cell lists excluding HLOD-covered cells only when HLOD
                    // actually covers something this frame. If no cells are covered, use the
                    // normal full-cull vegetation path to avoid per-frame candidate-index
                    // rebuild/upload overhead (important for near/small-area views where HLOD
                    // is enabled but out of range).
                    const bool hasHlodCoveredCells = !hlodCoveredCells.empty();
                    if (hasHlodCoveredCells && m_hlodSelection.selectedMask.size() == expectedCells)
                    {
                        // Mark covered in selection mask (reuse: 2 = covered)
                        for (uint32_t c : hlodCoveredCells)
                            if (c < m_hlodSelection.selectedMask.size()) m_hlodSelection.selectedMask[c] = 2;
                        for (int lod = 0; lod < 3; ++lod)
                            for (uint32_t cellIndex : cullResult.trees[lod])
                                if (cellIndex >= m_hlodSelection.selectedMask.size() || m_hlodSelection.selectedMask[cellIndex] != 2)
                                    srcTreeCells.push_back(cellIndex);
                        for (int lod = 0; lod < 2; ++lod)
                            for (uint32_t cellIndex : cullResult.rocks[lod])
                                if (cellIndex >= m_hlodSelection.selectedMask.size() || m_hlodSelection.selectedMask[cellIndex] != 2)
                                    srcRockCells.push_back(cellIndex);
                    }

                    // Safety: if any selected HLOD cell had no ready GPU proxy this frame,
                    // keep source rendering for that cell (prevents disappearance when inside source range).
                    m_stats.hlodGpuBytes = m_hlodGpuBytes;
                    m_stats.hlodGpuResident = static_cast<uint32_t>((std::min<size_t>)(m_hlodGpu.size(), (std::numeric_limits<uint32_t>::max)()));
                    m_stats.hlodSelectCpuMs += msSince(tHlod0, std::chrono::high_resolution_clock::now());

                    if (hasHlodCoveredCells && m_hlodSelection.selectedMask.size() == expectedCells)
                    {
                        // Render source vegetation for non-HLOD-covered cells only.
                        RenderGpuCulledInstancesForCells(m_world->trees, 0, srcTreeCells, cam.pos, cam.fwd, m_cull.treeLod[2]);
                        RenderGpuCulledInstancesForCells(m_world->rocks, 1, srcRockCells, cam.pos, cam.fwd, m_cull.rockLod[1]);
                    }
                    else
                    {
                        // No HLOD coverage this frame (or selection-mask mismatch): use normal source path.
                        RenderGpuCulledInstances(m_world->trees, cullResult.trees, 3, 0, cam.pos, cam.fwd, m_cull.treeLod[2]);
                        RenderGpuCulledInstances(m_world->rocks, cullResult.rocks, 2, 1, cam.pos, cam.fwd, m_cull.rockLod[1]);
                    }
                }
                else
                {
                    // HLOD disabled: keep original full path.
                    m_stats.hlodGpuBytes = m_hlodGpuBytes;
                    m_stats.hlodGpuResident = static_cast<uint32_t>((std::min<size_t>)(m_hlodGpu.size(), (std::numeric_limits<uint32_t>::max)()));
                    m_stats.hlodGpuBudgetBytes = m_hlodGpuBudgetBytes;
                    RenderGpuCulledInstances(m_world->trees, cullResult.trees, 3, 0, cam.pos, cam.fwd, m_cull.treeLod[2]);
                    RenderGpuCulledInstances(m_world->rocks, cullResult.rocks, 2, 1, cam.pos, cam.fwd, m_cull.rockLod[1]);
                }
                cpuVegetationMs += msSince(tVeg0, std::chrono::high_resolution_clock::now());
                }

                m_stats.worldMode = true;
            }
        }

        if (m_activeGpuTimingSlot >= 0)
            MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].sceneEnd.Get());
        if (m_activeGpuTimingSlot >= 0 && !terrainGpuTimed)
        {
            // No terrain window this frame (SCENE mode / world unavailable): close the
            // terrain queries at zero duration so poll-side timing stays valid.
            GpuTimingReadback& slot = m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)];
            MarkGpuTimingTimestamp(slot.terrainStart.Get());
            MarkGpuTimingTimestamp(slot.terrainEnd.Get());
        }

        // Render water with screen-space reflections
        RenderWater();

        // Keep the image adjustment in a separate target to avoid an
        // RTV/SRV hazard while preserving the scene target for the next frame.
        if (m_activeGpuTimingSlot >= 0)
            MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].postStart.Get());
        if (m_postColorRTV && m_postColorSRV && m_colorSRV && m_w > 0 && m_h > 0)
        {
            // Bind the depth DSV too (depth test/write disabled) to avoid benign D3D11 debug
            // warnings about a missing DSV during fullscreen post-process draws.
            m_ctx->OMSetRenderTargets(1, m_postColorRTV.GetAddressOf(), m_depthDSV.Get());
            D3D11_VIEWPORT postViewport = { 0.0f, 0.0f,
                static_cast<float>(m_w), static_cast<float>(m_h), 0.0f, 1.0f };
            m_ctx->RSSetViewports(1, &postViewport);
            m_ctx->RSSetState(m_rsNoCull.Get());
            const FLOAT noBlend[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_ctx->OMSetBlendState(nullptr, noBlend, 0xffffffffu);
            m_ctx->OMSetDepthStencilState(m_depthDisabled.Get(), 0);
            m_ctx->IASetInputLayout(nullptr);
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_ctx->VSSetShader(m_vsPost.Get(), nullptr, 0);
            m_ctx->PSSetShader(m_psPost.Get(), nullptr, 0);
            m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
            ID3D11ShaderResourceView* source = m_colorSRV.Get();
            m_ctx->PSSetShaderResources(3, 1, &source);
            // Disabled water must never composite a stale water target.
            ID3D11ShaderResourceView* waterSRV = m_enableWater ? m_waterSRV.Get() : nullptr;
            m_ctx->PSSetShaderResources(11, 1, &waterSRV);
            m_ctx->Draw(3, 0);
            ID3D11ShaderResourceView* noSource = nullptr;
            m_ctx->PSSetShaderResources(3, 1, &noSource);
            m_ctx->PSSetShaderResources(11, 1, &noSource);
            ++m_stats.drawCalls;
        }
        if (m_activeGpuTimingSlot >= 0)
            MarkGpuTimingTimestamp(m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)].postEnd.Get());
        EndGpuTiming();
        RefreshGpuCullingBufferMemoryStats();
        const auto tStats0 = std::chrono::high_resolution_clock::now();
        RefreshWorldStreamingStats();
        RefreshTextureBudgetStats();
        // Refresh pending/decode queue stats for F3/F4 (actual queue snapshot).
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            m_stats.textureDecodeJobsQueued = static_cast<uint32_t>(m_textureJobs.size());
            m_stats.textureDecodeJobsCompletedThisFrame = m_stats.texturesDecodedThisFrame;
            uint64_t pendingBytes = 0;
            uint64_t decodedPendingBytes = 0;
            for (const auto& c : m_textureCompleted)
            {
                pendingBytes += c.byteEstimate;
                decodedPendingBytes += (c.decodedBytes ? c.decodedBytes : c.byteEstimate);
            }
            m_texturePendingUploadBytes = pendingBytes;
            // Snapshot pending upload bytes only; retained decoded CPU mips are tracked by
            // RefreshTextureBudgetStats() and must not be clobbered by a partial recompute.
            m_stats.texturePendingUploadBytes = m_texturePendingUploadBytes;
            m_stats.texturePendingUploadBudgetBytesActual = m_texturePendingUploadBytes;
            (void)decodedPendingBytes;
        }
        const auto cpuFrameEnd = std::chrono::high_resolution_clock::now();
        (void)tStats0;
        m_stats.cpuFrameMs = msSince(cpuFrameStart, cpuFrameEnd);
        m_stats.cpuWorldMs = cpuTerrainMs + cpuVegetationMs + cpuShadowMs + cpuHeightStreamingMs + m_stats.cpuResidencyMs;
        m_stats.cpuTerrainMs = cpuTerrainMs;
        m_stats.cpuVegetationMs = cpuVegetationMs;
        m_stats.cpuShadowMs = cpuShadowMs;
        m_stats.cpuHeightStreamingMs = cpuHeightStreamingMs;
        // cpuResidencyMs is accumulated into m_stats.cpuResidencyMs by RenderGpuCulledInstancesLOD().
        m_stats.cpuSubmitMs = m_stats.cpuFrameMs;

        PruneCLODSelectionStates(m_renderFrame);
        m_stats.clodSelectionStateObjects = static_cast<uint64_t>(m_clodSelectionStates.size());
        m_stats.clodSelectionStateBytes = static_cast<uint64_t>(ApproxCLODSelectionStateBytes());
    }

    bool Renderer::SetWorldEnabled(bool enabled)
    {
        if (enabled)
        {
            if (!m_world || !m_hf || !m_tg || !m_heightSRV || !m_heightTileSRV ||
                !m_heightTilesCB || !m_terrainVB)
            {
                m_lastError =
                    "World not initialized - missing World, height texture, or terrain buffers";
                return false;
            }
        }

        m_worldMode = enabled;
        return true;
    }

    float Renderer::GroundHeight(float x, float z) const
    {
        if (m_hf)
        {
            return m_hf->HeightAt(x, z);
        }
        return 0.0f;
    }

    bool Renderer::TryGroundHeightCached(float x, float z, float& outHeight) const
    {
        outHeight = 0.0f;
        if (!m_hf) return false;
        return m_hf->TryHeightAtCached(x, z, outHeight);
    }

    const char* Renderer::TextureName(int idx) const
    {
        if (idx >= 0 && idx < (int)m_textureNames.size())
            return m_textureNames[idx].c_str();
        return "";
    }

    void Renderer::StartTextureWorker()
    {
        if (!m_dev || m_textureWorkerRunning)
            return;

        HRESULT hr = m_dev->CreateDeferredContext(0, &m_textureDeferredContext);
        if (FAILED(hr) || !m_textureDeferredContext)
        {
            m_textureDeferredContext.Reset();
            OutputDebugStringA("Renderer: deferred texture context unavailable; using synchronous texture loading\n");
            return;
        }

        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            m_textureWorkerStop = false;
        }
        try
        {
            m_textureWorker = std::thread(&Renderer::TextureWorkerMain, this);
            m_textureWorkerRunning = true;
        }
        catch (...)
        {
            m_textureDeferredContext.Reset();
            OutputDebugStringA("Renderer: texture worker could not start; using synchronous texture loading\n");
        }
    }

    void Renderer::StopTextureWorker()
    {
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            m_textureWorkerStop = true;
            m_textureJobs.clear();
        }
        m_textureQueueCondition.notify_all();
        if (m_textureWorker.joinable())
            m_textureWorker.join();
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            m_textureCompleted.clear();
        }
        m_textureDeferredContext.Reset();
        m_textureWorkerRunning = false;
        m_stats.pendingTextureLoads = 0;
    }

    void Renderer::TextureWorkerMain()
    {
        for (;;)
        {
            TextureLoadJob job;
            {
                std::unique_lock<std::mutex> lock(m_textureQueueMutex);
                m_textureQueueCondition.wait(lock, [this]()
                {
                    if (m_textureWorkerStop) return true;
                    if (m_textureJobs.empty()) return false;
                    // Bound CPU-side decoded queue growth (decoded mip chains waiting for upload).
                    uint64_t pendingBytes = 0;
                    for (const auto& c : m_textureCompleted) pendingBytes += c.decodedBytes ? c.decodedBytes : c.byteEstimate;
                    const uint64_t gate = (std::min)(m_texturePendingUploadBudgetBytes, m_textureDecodedCpuBudgetBytesConfig);
                    return pendingBytes < gate;
                });
                if (m_textureWorkerStop)
                    return;
                job = std::move(m_textureJobs.front());
                m_textureJobs.pop_front();
            }

            TextureLoadResult result;
            result.textureId = job.textureId;
            result.path = std::move(job.path);
            result.semantic = job.semantic;
            result.residentMipMin = job.requestedMipMin;
            result.upgradeOnly = job.upgradeOnly;
            try
            {
                std::string extension = std::filesystem::path(result.path).extension().string();
                std::transform(extension.begin(), extension.end(), extension.begin(),
                    [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                const TextureColorSpace cs = (job.semantic == TextureSemantic::DataLinear)
                    ? TextureColorSpace::Linear : TextureColorSpace::SRGB;

                auto decoded = std::make_shared<DecodedTextureCPU>();
                const bool loaded = (extension == ".dds")
                    ? DecodeDDS_CPU(result.path, *decoded, cs)
                    : DecodeWIC_CPU(result.path, *decoded, cs);

                if (!loaded || decoded->mips.empty() || decoded->mipCount == 0)
                {
                    result.error = "Could not decode texture: " + result.path;
                }
                else
                {
                    result.width = decoded->width;
                    result.height = decoded->height;
                    result.fullMipLevels = decoded->mipCount;
                    result.format = decoded->resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded->resourceFormat : decoded->format;
                    result.decodedBytes = decoded->totalBytes;
                    result.decodedCpu = decoded;
                    // byteEstimate is full source bytes for queue accounting/budgeting.
                    result.byteEstimate = EstimateTextureBytes(result.format, result.width, result.height, result.fullMipLevels);
                    if (result.byteEstimate == 0) result.byteEstimate = decoded->totalBytes;
                    result.mipLevels = 0; // finalized on main thread (select mip range based on priority/budgets)
                }
            }
            catch (const std::exception& e)
            {
                result.error = "Texture load failed for " + result.path + ": " + e.what();
            }
            catch (...)
            {
                result.error = "Texture load failed: " + result.path;
            }

            {
                std::lock_guard<std::mutex> lock(m_textureQueueMutex);
                if (m_textureWorkerStop)
                    return;
                m_textureCompleted.emplace_back(std::move(result));
            }
            m_textureQueueCondition.notify_all();
        }
    }

    void Renderer::RecordTexturePeakMemory(uint64_t incomingBytes)
    {
        const uint64_t residentBytes = m_stats.textureMemoryBytes;
        const uint64_t estimatedPeak = incomingBytes >
            std::numeric_limits<uint64_t>::max() - residentBytes
            ? std::numeric_limits<uint64_t>::max()
            : residentBytes + incomingBytes;
        m_stats.texturePeakMemoryBytes =
            std::max(m_stats.texturePeakMemoryBytes, estimatedPeak);
    }

    void Renderer::RefreshRenderTargetMemoryStats()
    {
        uint64_t totalBytes = 0;
        auto addTexture = [&totalBytes](ID3D11Texture2D* texture)
        {
            if (!texture)
                return;

            D3D11_TEXTURE2D_DESC desc = {};
            texture->GetDesc(&desc);
            uint64_t bytes = EstimateTextureBytes(
                desc.Format, desc.Width, desc.Height, desc.MipLevels);
            const uint64_t samples = (std::max)(desc.SampleDesc.Count, 1u);
            const uint64_t arraySize = desc.ArraySize;
            if (bytes > (std::numeric_limits<uint64_t>::max)() / (samples * arraySize))
                bytes = (std::numeric_limits<uint64_t>::max)();
            else
                bytes *= (samples * arraySize);

            totalBytes = bytes > (std::numeric_limits<uint64_t>::max)() - totalBytes
                ? (std::numeric_limits<uint64_t>::max)()
                : totalBytes + bytes;
        };

        addTexture(m_color.Get());
        addTexture(m_postColor.Get());
        addTexture(m_depth.Get());
        addTexture(m_shadowMap.Get());
        m_stats.renderTargetMemoryBytes = totalBytes;
    }

    bool Renderer::DowngradeTextureToMips(int textureId, uint32_t newMipMin)
    {
        // Progressive-mip eviction: reclaim actual GPU memory by recreating a smaller mip-range resource.
        // Prefer CPU-mip rebuild (no disk I/O) when retained decoded CPU is available.
        // Fallback: SRV-only clamp when CPU mips are unavailable (does NOT reclaim GPU memory; used only as last resort).
        if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size())) return false;
        if (m_textureStates[textureId] != TextureState::Resident) return false;
        const uint32_t fullMips = (textureId < static_cast<int>(m_textureFullMipLevels.size())) ? m_textureFullMipLevels[textureId] : 0;
        if (fullMips == 0) return false;
        if (newMipMin >= fullMips) newMipMin = fullMips - 1;
        const uint32_t curMipMin = (textureId < static_cast<int>(m_textureResidentMipMin.size())) ? m_textureResidentMipMin[textureId] : 0xFFFFFFFFu;
        if (curMipMin == 0xFFFFFFFFu || newMipMin <= curMipMin) return false; // not coarser

        // Preferred: rebuild from retained CPU mips (actual memory reclaim, no disk I/O).
        if (textureId < static_cast<int>(m_textureDecodedCpu.size()) && m_textureDecodedCpu[textureId])
        {
            const auto& decoded = *m_textureDecodedCpu[textureId];
            uint64_t actualResidentBytes = 0;
            ID3D11Texture2D* rawTex = nullptr;
            ID3D11ShaderResourceView* rawSrv = nullptr;
            if (CreateTextureFromMipRange(decoded, m_dev.Get(), newMipMin, fullMips, &rawTex, &rawSrv, &actualResidentBytes))
            {
                ID3D11ShaderResourceView* nullSrvs[7] = {};
                m_ctx->PSSetShaderResources(1, 1, &nullSrvs[0]);
                m_ctx->PSSetShaderResources(5, 6, &nullSrvs[1]);
                ComPtr<ID3D11ShaderResourceView> newSrv; newSrv.Attach(rawSrv);
                ComPtr<ID3D11Texture2D> newTex; newTex.Attach(rawTex);
                const uint64_t oldBytes = (textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[textureId] : 0;
                m_textures[textureId] = newSrv;
                if (textureId < static_cast<int>(m_textureResources.size())) m_textureResources[textureId] = newTex;
                m_textureBytes[textureId] = actualResidentBytes;
                m_textureMipLevels[textureId] = (fullMips - newMipMin);
                m_textureResidentMipMin[textureId] = newMipMin;
                m_textureRequestedMipMin[textureId] = newMipMin;
                m_stats.textureMemoryBytes = (m_stats.textureMemoryBytes >= oldBytes ? (m_stats.textureMemoryBytes - oldBytes) : 0) + actualResidentBytes;
                m_stats.texturePeakMemoryBytes = (std::max)(m_stats.texturePeakMemoryBytes, m_stats.textureMemoryBytes);
                m_textureBytesUploadedTotal += actualResidentBytes;
                m_textureUploadBytesThisFrame += actualResidentBytes;
                m_stats.textureBytesUploadedThisFrame = m_textureUploadBytesThisFrame;
                m_stats.textureBytesUploadedTotal = m_textureBytesUploadedTotal;
                m_stats.texturesUploadedThisFrame++;
                ++m_stats.textureResidentMipDowngradesThisFrame;
                ++m_stats.textureResidentMipDowngradesTotal;
                return true;
            }
            if (rawSrv) rawSrv->Release();
            if (rawTex) rawTex->Release();
        }

        // Fallback: SRV-only clamp (no upload). Does not reclaim GPU memory; only changes sampling.
        ID3D11Texture2D* texRes = (textureId < static_cast<int>(m_textureResources.size())) ? m_textureResources[textureId].Get() : nullptr;
        if (texRes)
        {
            D3D11_TEXTURE2D_DESC desc = {};
            texRes->GetDesc(&desc);
            const uint32_t resourceBaseMip = curMipMin;
            const uint32_t resourceMipLevels = desc.MipLevels;
            const uint32_t neededResourceMipIndex = (newMipMin >= resourceBaseMip) ? (newMipMin - resourceBaseMip) : 0xFFFFFFFFu;
            if (neededResourceMipIndex != 0xFFFFFFFFu && neededResourceMipIndex < resourceMipLevels)
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
                srvDesc.Format = (textureId < static_cast<int>(m_textureFormats.size())) ? m_textureFormats[textureId] : desc.Format;
                if (m_textures[textureId])
                {
                    D3D11_SHADER_RESOURCE_VIEW_DESC oldDesc = {};
                    m_textures[textureId]->GetDesc(&oldDesc);
                    if (oldDesc.Format != DXGI_FORMAT_UNKNOWN) srvDesc.Format = oldDesc.Format;
                }
                srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                srvDesc.Texture2D.MostDetailedMip = neededResourceMipIndex;
                srvDesc.Texture2D.MipLevels = resourceMipLevels - neededResourceMipIndex;

                ID3D11ShaderResourceView* rawSrv = nullptr;
                if (SUCCEEDED(m_dev->CreateShaderResourceView(texRes, &srvDesc, &rawSrv)) && rawSrv)
                {
                    ID3D11ShaderResourceView* nullSrvs[7] = {};
                    m_ctx->PSSetShaderResources(1, 1, &nullSrvs[0]);
                    m_ctx->PSSetShaderResources(5, 6, &nullSrvs[1]);
                    ComPtr<ID3D11ShaderResourceView> newSrv; newSrv.Attach(rawSrv);
                    const uint64_t oldBytes = (textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[textureId] : 0;
                    const uint64_t newBytes = EstimateTextureMipRangeBytes(
                        (textureId < static_cast<int>(m_textureFormats.size())) ? m_textureFormats[textureId] : desc.Format,
                        (textureId < static_cast<int>(m_textureWidths.size())) ? m_textureWidths[textureId] : desc.Width,
                        (textureId < static_cast<int>(m_textureHeights.size())) ? m_textureHeights[textureId] : desc.Height,
                        fullMips, newMipMin, fullMips);
                    m_textures[textureId] = newSrv;
                    m_textureBytes[textureId] = newBytes;
                    m_textureMipLevels[textureId] = (fullMips - newMipMin);
                    m_textureResidentMipMin[textureId] = newMipMin;
                    m_textureRequestedMipMin[textureId] = newMipMin;
                    m_stats.textureMemoryBytes = (m_stats.textureMemoryBytes >= oldBytes ? (m_stats.textureMemoryBytes - oldBytes) : 0) + newBytes;
                    m_stats.texturePeakMemoryBytes = (std::max)(m_stats.texturePeakMemoryBytes, m_stats.textureMemoryBytes);
                    ++m_stats.textureResidentMipDowngradesThisFrame;
                    ++m_stats.textureResidentMipDowngradesTotal;
                    return true;
                }
                if (rawSrv) rawSrv->Release();
            }
        }
        return false;
    }

    void Renderer::EvictTexture(int textureId)
    {
        if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size()) ||
            m_textureStates[textureId] != TextureState::Resident)
            return;

        // Prefer progressive mip downgrade (keep low-res fallback) when we have retained CPU mips.
        if (textureId < static_cast<int>(m_textureResidentMipMin.size()) && textureId < static_cast<int>(m_textureDecodedCpu.size()) && m_textureDecodedCpu[textureId])
        {
            const uint32_t curMipMin = m_textureResidentMipMin[textureId];
            const uint32_t fullMips = (textureId < static_cast<int>(m_textureFullMipLevels.size())) ? m_textureFullMipLevels[textureId] : m_textureDecodedCpu[textureId]->mipCount;
            if (fullMips > 0 && curMipMin != 0xFFFFFFFFu && curMipMin + 1 < fullMips)
            {
                // Downgrade to a coarser mip level (half-res step toward coarse). Keep resident.
                uint32_t target = curMipMin + 1;
                const uint32_t coarse = ChooseMipMinForMaxDim(
                    m_textureWidths[textureId], m_textureHeights[textureId], fullMips, m_textureCoarseResidentMaxDim);
                if (target < coarse) target = coarse;
                if (target > curMipMin && target < fullMips)
                {
                    if (DowngradeTextureToMips(textureId, target))
                    {
                        ++m_stats.textureEvictionsThisFrame; // counted as memory-pressure action
                        ++m_stats.textureEvictionsTotal;
                        return;
                    }
                }
            }
        }

        ID3D11ShaderResourceView* noMaterial = nullptr;
        m_ctx->PSSetShaderResources(1, 1, &noMaterial);
        // Keep texture resource/SRV fallback. Release decoded CPU to save memory (can be re-decoded on reload).
        m_textures[textureId] = m_textures[0];
        if (textureId < static_cast<int>(m_textureResources.size()))
            m_textureResources[textureId].Reset();
        m_textureStates[textureId] = TextureState::Evicted;
        const uint64_t bytes = (textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[textureId] : 0;
        if (textureId < static_cast<int>(m_textureBytes.size())) m_textureBytes[textureId] = 0;
        if (textureId < static_cast<int>(m_textureMipLevels.size())) m_textureMipLevels[textureId] = 0;
        if (textureId < static_cast<int>(m_textureResidentMipMin.size())) m_textureResidentMipMin[textureId] = 0xFFFFFFFFu;
        if (textureId < static_cast<int>(m_textureUpgradeQueued.size())) m_textureUpgradeQueued[textureId] = 0;
        // Keep metadata (width/height/full mips/source bytes/max dim/path/format/requested mip) for reload decisions.
        if (textureId < static_cast<int>(m_textureDecodedCpu.size()))
            m_textureDecodedCpu[textureId].reset();
        m_stats.textureMemoryBytes = bytes > m_stats.textureMemoryBytes
            ? 0 : m_stats.textureMemoryBytes - bytes;
        if (m_stats.residentTextureCount > 1)
            --m_stats.residentTextureCount;
        ++m_stats.textureEvictionsThisFrame;
        ++m_stats.textureEvictionsTotal;
        ++m_stats.textureResidentMipDowngradesThisFrame;
        ++m_stats.textureResidentMipDowngradesTotal;
    }

    bool Renderer::MakeTextureRoom(uint64_t bytes, int protectedTextureId)
    {
        const uint64_t budget = m_textureBudgetBytes
            ? m_textureBudgetBytes : (m_stats.textureMemoryBudgetBytes ? m_stats.textureMemoryBudgetBytes : kTextureMemoryBudgetBytes);
        if (bytes > budget)
            return false;

        const uint64_t targetMemory = budget - bytes;
        if (m_stats.textureMemoryBytes <= targetMemory)
            return true;

        uint64_t bytesToFree = m_stats.textureMemoryBytes - targetMemory;
        struct EvictCand { uint64_t age; float priority; uint64_t bytes; int id; };
        std::vector<EvictCand> candidates;
        candidates.reserve(m_textures.size());
        for (int i = 1; i < static_cast<int>(m_textures.size()); ++i)
        {
            if (i == protectedTextureId || m_textureStates[i] != TextureState::Resident)
                continue;
            if (m_renderFrame != 0 && m_textureLastUsedFrame[i] >= m_renderFrame)
                continue; // used this frame
            const uint64_t age = (m_renderFrame >= m_textureLastUsedFrame[i]) ? (m_renderFrame - m_textureLastUsedFrame[i]) : 0;
            const float prio = (i < static_cast<int>(m_texturePriorityScore.size())) ? m_texturePriorityScore[i] : 0.0f;
            candidates.push_back({ age, prio, m_textureBytes[i], i });
        }
        // Evict least-recently-used first; lower priority first when ages tie.
        std::sort(candidates.begin(), candidates.end(), [](const EvictCand& a, const EvictCand& b) {
            if (a.age != b.age) return a.age > b.age; // older age = evict sooner
            if (a.priority != b.priority) return a.priority < b.priority;
            return a.bytes > b.bytes; // free bigger textures first when same priority/age
        });
        size_t victimCount = 0;
        uint64_t availableBytes = 0;
        while (victimCount < candidates.size() && availableBytes < bytesToFree)
        {
            availableBytes += candidates[victimCount].bytes;
            ++victimCount;
        }
        if (availableBytes < bytesToFree)
            return false;
        for (size_t i = 0; i < victimCount; ++i)
            EvictTexture(candidates[i].id);
        return true;
    }

    bool Renderer::LoadTextureIntoSlot(int textureId, const std::string& path, TextureSemantic semantic)
    {
        if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size()))
            return false;

        std::string extension = std::filesystem::path(path).extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const TextureColorSpace cs = (semantic == TextureSemantic::DataLinear)
            ? TextureColorSpace::Linear : TextureColorSpace::SRGB;

        DecodedTextureCPU decoded;
        const bool loaded = (extension == ".dds")
            ? DecodeDDS_CPU(path, decoded, cs)
            : DecodeWIC_CPU(path, decoded, cs);
        if (!loaded || decoded.mips.empty() || decoded.mipCount == 0)
        {
            m_lastError = "Could not decode texture: " + path;
            return false;
        }

        const uint32_t srcMaxDim = (std::max)(decoded.width, decoded.height);
        const uint32_t fullMips = decoded.mipCount;
        uint32_t mipMin = ChooseResidentMipMinForTexture(textureId, fullMips, decoded.width, decoded.height);
        if (mipMin >= fullMips) mipMin = fullMips - 1;
        const uint32_t dimCap = ChooseMipMinForMaxDim(decoded.width, decoded.height, fullMips, m_textureMaxDimensionConfig);
        if (mipMin < dimCap) mipMin = dimCap;
        const uint32_t cappedMaxDim = (std::max)(MipDimension(decoded.width, mipMin), MipDimension(decoded.height, mipMin));
        if (cappedMaxDim > m_textureMaxDimensionConfig)
        {
            m_lastError = "Texture exceeds max dimension (no mip fits cap): " + path;
            m_stats.textureLoadsSkippedBySizeLimit++;
            m_stats.textureMipLoadsSkippedByDimension++;
            return false;
        }
        auto residentBytesFor = [&](uint32_t mm) -> uint64_t {
            return EstimateTextureMipRangeBytes(decoded.resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded.resourceFormat : decoded.format,
                decoded.width, decoded.height, fullMips, mm, fullMips);
        };
        uint64_t textureBytes = residentBytesFor(mipMin);
        while (mipMin + 1 < fullMips && (textureBytes > m_textureMaxTextureBytes))
        {
            ++mipMin;
            textureBytes = residentBytesFor(mipMin);
        }
        if (textureBytes > m_textureMaxTextureBytes)
        {
            m_lastError = "Texture exceeds per-texture size limit: " + path;
            m_stats.textureLoadsSkippedBySizeLimit++;
            return false;
        }
        if (!CanAdmitTextureUpload(textureBytes))
        {
            m_lastError = "Texture upload deferred by per-frame budget: " + path;
            m_stats.textureUploadsSkippedByBudget++;
            return false;
        }
        RecordTexturePeakMemory(textureBytes);
        const uint64_t oldBytes = (textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[textureId] : 0;
        const uint64_t additional = (textureBytes > oldBytes) ? (textureBytes - oldBytes) : 0;
        // MakeTextureRoom expects additional bytes needed beyond current tracked residency.
        if (additional > 0 && !MakeTextureRoom(additional, textureId))
        {
            m_lastError = "Texture memory budget exhausted for: " + path;
            return false;
        }

        ID3D11Texture2D* rawTexture = nullptr;
        ID3D11ShaderResourceView* rawSrv = nullptr;
        uint64_t actualResidentBytes = 0;
        if (!CreateTextureFromMipRange(decoded, m_dev.Get(), mipMin, fullMips, &rawTexture, &rawSrv, &actualResidentBytes))
        {
            if (rawSrv) rawSrv->Release();
            if (rawTexture) rawTexture->Release();
            m_lastError = "Could not create GPU texture: " + path;
            return false;
        }
        if (actualResidentBytes == 0) actualResidentBytes = textureBytes;
        ComPtr<ID3D11Texture2D> texture;
        texture.Attach(rawTexture);
        ComPtr<ID3D11ShaderResourceView> srv;
        srv.Attach(rawSrv);

        const bool wasResident = (textureId < static_cast<int>(m_textureStates.size()) &&
                                  m_textureStates[textureId] == TextureState::Resident);
        m_textures[textureId] = srv;
        if (textureId < static_cast<int>(m_textureResources.size())) m_textureResources[textureId] = texture;
        m_textureNames[textureId] = path;
        m_textureStates[textureId] = TextureState::Resident;
        m_textureBytes[textureId] = actualResidentBytes;
        if (textureId < static_cast<int>(m_textureSourceBytes.size())) m_textureSourceBytes[textureId] = decoded.totalBytes;
        m_textureLastUsedFrame[textureId] = m_renderFrame;
        if (textureId < static_cast<int>(m_textureSemantics.size())) m_textureSemantics[textureId] = semantic;
        if (textureId < static_cast<int>(m_textureWidths.size())) m_textureWidths[textureId] = decoded.width;
        if (textureId < static_cast<int>(m_textureHeights.size())) m_textureHeights[textureId] = decoded.height;
        if (textureId < static_cast<int>(m_textureMipLevels.size())) m_textureMipLevels[textureId] = (fullMips - mipMin);
        if (textureId < static_cast<int>(m_textureFullMipLevels.size())) m_textureFullMipLevels[textureId] = fullMips;
        if (textureId < static_cast<int>(m_textureResidentMipMin.size())) m_textureResidentMipMin[textureId] = mipMin;
        if (textureId < static_cast<int>(m_textureRequestedMipMin.size())) m_textureRequestedMipMin[textureId] = mipMin;
        if (textureId < static_cast<int>(m_textureMaxDim.size())) m_textureMaxDim[textureId] = srcMaxDim;
        if (textureId < static_cast<int>(m_textureFormats.size())) m_textureFormats[textureId] = decoded.resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded.resourceFormat : decoded.format;
        const bool keepDecodedForUpgrade = m_progressiveMipsEnabled && (mipMin > 0) && (srcMaxDim >= 1024);
        if (textureId < static_cast<int>(m_textureDecodedCpu.size()))
            m_textureDecodedCpu[textureId] = keepDecodedForUpgrade ? std::make_shared<DecodedTextureCPU>(std::move(decoded)) : nullptr;
        if (textureId < static_cast<int>(m_textureUpgradeQueued.size())) m_textureUpgradeQueued[textureId] = 0;
        if (!wasResident)
            ++m_stats.residentTextureCount;
        m_stats.textureMemoryBytes = (m_stats.textureMemoryBytes >= oldBytes ? (m_stats.textureMemoryBytes - oldBytes) : 0) + actualResidentBytes;
        m_stats.texturePeakMemoryBytes =
            std::max(m_stats.texturePeakMemoryBytes, m_stats.textureMemoryBytes);
        m_textureBytesUploadedTotal += actualResidentBytes;
        m_textureUploadBytesThisFrame += actualResidentBytes;
        m_stats.textureBytesUploadedThisFrame = m_textureUploadBytesThisFrame;
        m_stats.textureBytesUploadedTotal = m_textureBytesUploadedTotal;
        ++m_stats.texturesUploadedThisFrame;
        ++m_stats.texturesDecodedThisFrame;
        m_lastError.clear();
        RefreshTextureBudgetStats();
        return true;
    }

    bool Renderer::QueueTextureLoadJob(int textureId, const std::string& path, TextureSemantic semantic, uint32_t requestedMipMin, bool upgradeOnly)
    {
        if (!m_textureWorkerRunning || !m_textureStreamingEnabled)
            return false;

        auto makeKey = [&](const std::string& pth) {
            std::string p = pth;
            std::transform(p.begin(), p.end(), p.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return std::string(semantic == TextureSemantic::DataLinear ? "L|" : "S|") + p;
        };

        try
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            // Coalesce duplicate requests for the same texture.
            for (auto& j : m_textureJobs)
            {
                if (j.textureId == textureId)
                {
                    // Keep the finer (smaller mip index) request.
                    if (requestedMipMin < j.requestedMipMin) j.requestedMipMin = requestedMipMin;
                    j.upgradeOnly = j.upgradeOnly && upgradeOnly;
                    if (textureId >= 0 && textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[textureId] == TextureState::Evicted)
                        m_textureStates[textureId] = TextureState::Pending;
                    if (upgradeOnly && textureId >= 0 && textureId < static_cast<int>(m_textureUpgradeQueued.size()))
                        m_textureUpgradeQueued[textureId] = 1;
                    return true;
                }
            }
            for (auto& c : m_textureCompleted)
            {
                if (c.textureId == textureId)
                {
                    if (requestedMipMin < c.residentMipMin) c.residentMipMin = requestedMipMin;
                    c.upgradeOnly = c.upgradeOnly && upgradeOnly;
                    if (textureId >= 0 && textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[textureId] == TextureState::Evicted)
                        m_textureStates[textureId] = TextureState::Pending;
                    if (upgradeOnly && textureId >= 0 && textureId < static_cast<int>(m_textureUpgradeQueued.size()))
                        m_textureUpgradeQueued[textureId] = 1;
                    return true;
                }
            }

            TextureLoadJob job;
            job.textureId = textureId;
            job.path = path;
            job.semantic = semantic;
            job.requestedMipMin = requestedMipMin;
            job.upgradeOnly = upgradeOnly;
            m_textureJobs.push_back(std::move(job));
            if (textureId >= 0 && textureId < static_cast<int>(m_textureStates.size()) &&
                (m_textureStates[textureId] == TextureState::Evicted || m_textureStates[textureId] == TextureState::Fallback))
                m_textureStates[textureId] = TextureState::Pending;
            if (upgradeOnly && textureId >= 0 && textureId < static_cast<int>(m_textureUpgradeQueued.size()))
                m_textureUpgradeQueued[textureId] = 1;
            ++m_stats.pendingTextureLoads;
        }
        catch (...)
        {
            if (textureId >= 0 && textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[textureId] == TextureState::Evicted)
                m_textureStates[textureId] = TextureState::Failed;
            m_lastError = "Could not queue texture load: " + path;
            m_failedTexturePaths.insert(makeKey(path));
            OutputDebugStringA((m_lastError + "\n").c_str());
            return false;
        }
        m_textureQueueCondition.notify_one();
        return true;
    }

    void Renderer::RequestTextureReload(int textureId)
    {
        if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size()) ||
            m_textureStates[textureId] != TextureState::Evicted)
            return;

        const std::string path = m_textureNames[textureId];
        const TextureSemantic semantic = (textureId < static_cast<int>(m_textureSemantics.size()))
            ? m_textureSemantics[textureId] : TextureSemantic::ColorSRGB;
        if (!m_textureWorkerRunning || !m_textureStreamingEnabled)
        {
            // Streaming/worker unavailable: do not do disk I/O in Render(). Keep evicted/fallback.
            // Explicit non-render load paths (ResolvePBRMaterial/LoadTextureInternal) can reload
            // synchronously when called outside the frame render loop.
            RefreshTextureBudgetStats();
            return;
        }

        // Reload evicted textures at a coarse mip first (progressive residency).
        uint32_t requestedMipMin = 0xFFFFFFFFu;
        if (textureId < static_cast<int>(m_textureRequestedMipMin.size()))
            requestedMipMin = m_textureRequestedMipMin[textureId];
        // If no prior request recorded, choose coarse based on dimensions/priority.
        const uint32_t fullMips = (textureId < static_cast<int>(m_textureFullMipLevels.size())) ? m_textureFullMipLevels[textureId] : 0;
        const uint32_t w = (textureId < static_cast<int>(m_textureWidths.size())) ? m_textureWidths[textureId] : 0;
        const uint32_t h = (textureId < static_cast<int>(m_textureHeights.size())) ? m_textureHeights[textureId] : 0;
        uint32_t mipMin = 0;
        if (requestedMipMin != 0xFFFFFFFFu)
            mipMin = requestedMipMin;
        else if (fullMips > 0 && w > 0 && h > 0)
            mipMin = ChooseResidentMipMinForTexture(textureId, fullMips, w, h);
        else
            mipMin = 0; // unknown; worker decode will decide, then main thread will clamp to coarse

        if (!QueueTextureLoadJob(textureId, path, semantic, mipMin, false))
        {
            RefreshTextureBudgetStats();
            return;
        }
        RefreshTextureBudgetStats();
    }

    uint32_t Renderer::ChooseResidentMipMinForTexture(int textureId, uint32_t fullMipLevels, uint32_t width, uint32_t height) const
    {
        if (fullMipLevels == 0) return 0;
        const uint32_t maxDim = m_textureMaxDimensionConfig > 0 ? m_textureMaxDimensionConfig : 4096u;
        const uint32_t dimCap = ChooseMipMinForMaxDim(width, height, fullMipLevels, maxDim); // cap by max texture dim
        if (!m_progressiveMipsEnabled)
            return dimCap;

        uint32_t mipMin = dimCap;

        uint32_t requested = 0xFFFFFFFFu;
        if (textureId >= 0 && textureId < static_cast<int>(m_textureRequestedMipMin.size()))
            requested = m_textureRequestedMipMin[textureId];
        if (requested != 0xFFFFFFFFu)
        {
            if (requested >= fullMipLevels) requested = fullMipLevels - 1;
            mipMin = requested; // explicit request (already clamped by caller)
            // but never finer than max-dim cap
            if (mipMin < dimCap) mipMin = dimCap;
            if (mipMin >= fullMipLevels) mipMin = fullMipLevels - 1;
            return mipMin;
        }

        float prio = 0.0f;
        if (textureId >= 0 && textureId < static_cast<int>(m_texturePriorityScore.size()))
            prio = m_texturePriorityScore[textureId];
        const uint32_t coarseTargetDim = m_textureCoarseResidentMaxDim > 0 ? m_textureCoarseResidentMaxDim : 256u;
        const uint32_t coarseMip = ChooseMipMinForMaxDim(width, height, fullMipLevels, coarseTargetDim);

        // No explicit request: start coarse for progressive residency.
        // Very visible textures are upgraded later by the bounded upgrade pass.
        if (prio >= 3.0f) {
            uint32_t mid = coarseMip;
            if (mid > 0) mid -= 1; // one step finer than coarse for visible textures
            mipMin = (std::max)(dimCap, mid);
        } else {
            mipMin = coarseMip;
        }
        if (mipMin < dimCap) mipMin = dimCap;
        if (mipMin >= fullMipLevels) mipMin = fullMipLevels - 1;
        return mipMin;
    }

    uint64_t Renderer::EstimateResidentMipBytes(int /*textureId*/, const DecodedTextureCPU& decoded, uint32_t mipMin) const
    {
        return EstimateTextureMipRangeBytes(decoded.resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded.resourceFormat : decoded.format,
            decoded.width, decoded.height, decoded.mipCount, mipMin, decoded.mipCount);
    }

    void Renderer::RefreshTextureBudgetStats()
    {
        m_stats.textureMemoryBudgetBytes = m_textureBudgetBytes;
        m_stats.textureUploadBudgetBytesPerFrame = m_textureUploadBudgetBytesPerFrame;
        m_stats.textureMaxTextureBytes = m_textureMaxTextureBytes;
        m_stats.texturePendingUploadBytes = m_texturePendingUploadBytes;
        m_stats.textureStreamingDisabled = m_textureStreamingEnabled ? 0u : 1u;
        m_stats.materialTableCount = static_cast<uint32_t>(m_materials.size());
        m_stats.textureMaxCacheEntries = m_textureMaxCacheEntries;
        m_stats.textureMaxDimension = m_textureMaxDimensionConfig;
        m_stats.textureDecodedCpuBudgetBytes = m_textureDecodedCpuBudgetBytesConfig;
        m_stats.texturePendingUploadBudgetBytesConfig = m_texturePendingUploadBudgetBytes;
        m_stats.texturePendingUploadBudgetBytesActual = m_texturePendingUploadBytes;

        // Recompute actual resident bytes/counts and residency categories.
        uint64_t residentBytes = 0;
        uint32_t residentCount = 0;
        uint32_t fully = 0, partial = 0, fallbackOnly = 0;
        uint32_t res4k = 0, res2k = 0, res1k = 0;
        uint32_t full4k = 0;
        uint32_t upgradeQueueDepth = 0;
        uint64_t decodedCpuBytes = 0;
        for (size_t i = 0; i < m_textures.size(); ++i)
        {
            const TextureState st = (i < m_textureStates.size()) ? m_textureStates[i] : TextureState::Fallback;
            const uint32_t maxDim = (i < m_textureMaxDim.size()) ? m_textureMaxDim[i]
                : (std::max)((i < m_textureWidths.size() ? m_textureWidths[i] : 0u), (i < m_textureHeights.size() ? m_textureHeights[i] : 0u));
            const uint32_t fullMips = (i < m_textureFullMipLevels.size()) ? m_textureFullMipLevels[i] : 0u;
            const uint32_t resMipMin = (i < m_textureResidentMipMin.size()) ? m_textureResidentMipMin[i] : 0xFFFFFFFFu;
            const bool isResident = (st == TextureState::Resident);
            if (isResident)
            {
                residentBytes += (i < m_textureBytes.size()) ? m_textureBytes[i] : 0;
                ++residentCount;
                if (maxDim >= 3840) ++res4k;
                else if (maxDim >= 2048) ++res2k;
                else ++res1k;
                if (fullMips > 0 && resMipMin == 0) { ++fully; if (maxDim >= 3840) ++full4k; }
                else if (fullMips > 0 && resMipMin != 0xFFFFFFFFu && resMipMin > 0) ++partial;
                else ++fully; // unknown legacy -> count as fully
            }
            else if (st == TextureState::Fallback || st == TextureState::Evicted || st == TextureState::Failed)
            {
                if (i > 0) ++fallbackOnly;
            }
            if (i < m_textureUpgradeQueued.size() && m_textureUpgradeQueued[i] != 0) ++upgradeQueueDepth;
            if (i < m_textureDecodedCpu.size() && m_textureDecodedCpu[i]) decodedCpuBytes += m_textureDecodedCpu[i]->totalBytes;
        }
        // include queued-but-not-applied decoded results (CPU-side only; not GPU-resident)
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            for (const auto& c : m_textureCompleted)
                decodedCpuBytes += c.decodedBytes ? c.decodedBytes : 0;
        }
        m_textureDecodedCpuBytes = decodedCpuBytes;

        // Enforce decoded-CPU retention budget by dropping retained CPU mip chains from
        // lowest-priority / least-recently-used textures first. This never touches GPU resources.
        if (m_textureDecodedCpuBudgetBytesConfig > 0 && m_textureDecodedCpuBytes > m_textureDecodedCpuBudgetBytesConfig)
        {
            struct DecodedCand { uint64_t age; float priority; uint64_t bytes; int id; };
            std::vector<DecodedCand> drop;
            drop.clear();
            for (int i = 1; i < static_cast<int>(m_textureDecodedCpu.size()); ++i)
            {
                if (!m_textureDecodedCpu[i]) continue;
                // Do not drop decoded CPU for a texture currently queued for upgrade application.
                if (i < static_cast<int>(m_textureUpgradeQueued.size()) && m_textureUpgradeQueued[i] != 0) continue;
                const uint64_t age = (i < static_cast<int>(m_textureLastUsedFrame.size()) && m_renderFrame >= m_textureLastUsedFrame[i])
                    ? (m_renderFrame - m_textureLastUsedFrame[i]) : 0;
                const float prio = (i < static_cast<int>(m_texturePriorityScore.size())) ? m_texturePriorityScore[i] : 0.0f;
                drop.push_back({ age, prio, m_textureDecodedCpu[i]->totalBytes, i });
            }
            std::sort(drop.begin(), drop.end(), [](const DecodedCand& a, const DecodedCand& b) {
                if (a.priority != b.priority) return a.priority < b.priority; // drop low-priority first
                if (a.age != b.age) return a.age > b.age; // older first
                return a.bytes > b.bytes;
            });
            for (const auto& c : drop)
            {
                if (m_textureDecodedCpuBytes <= m_textureDecodedCpuBudgetBytesConfig) break;
                if (c.id < 0 || c.id >= static_cast<int>(m_textureDecodedCpu.size()) || !m_textureDecodedCpu[c.id]) continue;
                const uint64_t b = m_textureDecodedCpu[c.id]->totalBytes;
                m_textureDecodedCpu[c.id].reset();
                m_textureDecodedCpuBytes = (m_textureDecodedCpuBytes >= b) ? (m_textureDecodedCpuBytes - b) : 0;
            }
        }

        m_stats.textureMemoryBytes = residentBytes;
        m_stats.residentTextureCount = residentCount;
        m_stats.texturePeakMemoryBytes = (std::max)(m_stats.texturePeakMemoryBytes, m_stats.textureMemoryBytes);
        m_stats.textureDecodedCpuBytes = m_textureDecodedCpuBytes;
        m_stats.textureResident4KCount = res4k;
        m_stats.textureResident2KCount = res2k;
        m_stats.textureResident1KOrLessCount = res1k;
        m_stats.fullTexture4KResidentCount = full4k;
        m_stats.partialMipResidentCount = partial;
        m_stats.texturesFullyResident = fully;
        m_stats.texturesPartiallyResident = partial;
        m_stats.texturesFallbackOnly = fallbackOnly;
        m_stats.textureUpgradeQueueDepth = upgradeQueueDepth;
        // Texture count includes slot 0 fallback; cache-entry cap applies to tracked slots.
        m_stats.textureCount = static_cast<int>(m_textures.size());
    }

    bool Renderer::CanAdmitTextureUpload(uint64_t bytes) const
    {
        if (bytes > m_textureMaxTextureBytes)
            return false;
        // Allow one overage when nothing has been uploaded this frame so a single
        // large 4K texture can still make progress under a tight frame budget.
        if (m_textureUploadBytesThisFrame > 0 &&
            m_textureUploadBytesThisFrame + bytes > m_textureUploadBudgetBytesPerFrame)
            return false;
        // CPU decoded/pending-upload backlog is bounded by the worker queue gate.
        // Do not block uploads here when backlog is above budget: uploading drains backlog.
        (void)m_texturePendingUploadBytes;
        (void)m_texturePendingUploadBudgetBytes;
        (void)m_textureDecodedCpuBytes;
        return true;
    }

    void Renderer::ProcessTextureCompletions()
    {
        // Process a small number of completions per frame, respecting upload byte budget.
        const int kMaxCompletionsPerFrame = 2;
        int processed = 0;
        while (processed < kMaxCompletionsPerFrame)
        {
        TextureLoadResult result;
        bool haveResult = false;
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            if (m_textureCompleted.empty())
            {
                m_texturePendingUploadBytes = 0;
                // Do not clobber m_textureDecodedCpuBytes here: it includes retained CPU mip chains.
                break;
            }
            // Find first completion that can be admitted now (budget-aware, but don't starve on errors).
            int pick = -1;
            for (int i = 0; i < static_cast<int>(m_textureCompleted.size()); ++i)
            {
                const auto& c = m_textureCompleted[i];
                if (!c.error.empty() || !c.decodedCpu || c.textureId < 0 || c.textureId >= static_cast<int>(m_textures.size()))
                { pick = i; break; }
                // Estimate resident bytes for requested mip range (coarse-first default).
                uint32_t fullMips = c.fullMipLevels ? c.fullMipLevels : (c.decodedCpu ? c.decodedCpu->mipCount : 0);
                uint32_t mipMin = c.residentMipMin;
                if (c.decodedCpu && fullMips > 0)
                {
                    // If request is unset/default 0 but this is an initial load, prefer coarse for progressive residency.
                    if (mipMin == 0 && !c.upgradeOnly)
                        mipMin = ChooseResidentMipMinForTexture(c.textureId, fullMips, c.width, c.height);
                    if (mipMin >= fullMips) mipMin = fullMips - 1;
                }
                const uint64_t residentBytes = (c.decodedCpu && fullMips > 0)
                    ? EstimateTextureMipRangeBytes(c.decodedCpu->resourceFormat != DXGI_FORMAT_UNKNOWN ? c.decodedCpu->resourceFormat : c.decodedCpu->format,
                        c.width, c.height, fullMips, mipMin, fullMips)
                    : c.byteEstimate;
                if (CanAdmitTextureUpload(residentBytes))
                { pick = i; break; }
                // If it exceeds per-texture limit, pick it to fail loudly.
                if (residentBytes > m_textureMaxTextureBytes || c.byteEstimate > m_textureMaxTextureBytes)
                { pick = i; break; }
                // Otherwise over frame budget; try next (smaller) completion to avoid starvation.
            }
            if (pick < 0)
            {
                m_stats.textureUploadsSkippedByBudget++;
                m_texturePendingUploadBytes = 0;
                for (const auto& c : m_textureCompleted) { m_texturePendingUploadBytes += c.byteEstimate; }
                break;
            }
            result = std::move(m_textureCompleted[pick]);
            m_textureCompleted.erase(m_textureCompleted.begin() + pick);
            haveResult = true;
            m_texturePendingUploadBytes = 0;
            for (const auto& c : m_textureCompleted) { m_texturePendingUploadBytes += c.byteEstimate; }
        }
        m_textureQueueCondition.notify_all();
        if (!haveResult) break;

        if (m_stats.pendingTextureLoads > 0)
            --m_stats.pendingTextureLoads;

        auto makeKey = [&](const std::string& path, TextureSemantic semantic) {
            std::string p = path;
            std::transform(p.begin(), p.end(), p.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return std::string(semantic == TextureSemantic::DataLinear ? "L|" : "S|") + p;
        };

        // Count decoded completion (worker produced a result, even if we reject it below).
        if (result.error.empty())
            m_stats.texturesDecodedThisFrame++;

        if (result.textureId < 0 || result.textureId >= static_cast<int>(m_textures.size()))
        {
            RefreshTextureBudgetStats();
            ++processed;
            continue;
        }

        if (result.upgradeOnly && result.textureId < static_cast<int>(m_textureUpgradeQueued.size()))
            m_textureUpgradeQueued[result.textureId] = 0;

        if (!result.error.empty() || !result.decodedCpu)
        {
            if (result.textureId > 0 && result.textureId < static_cast<int>(m_textureStates.size()) &&
                m_textureStates[result.textureId] != TextureState::Resident)
                m_textureStates[result.textureId] = TextureState::Failed;
            m_failedTexturePaths.insert(makeKey(result.path, result.semantic));
            if (!result.error.empty())
            {
                m_lastError = std::move(result.error);
                OutputDebugStringA((m_lastError + "\n").c_str());
            }
            RefreshTextureBudgetStats();
            ++processed;
            continue;
        }

        // Validate dimension cap (allow oversized sources when a coarser mip fits).
        const uint32_t srcMaxDim = (std::max)(result.width, result.height);
        const uint32_t fullMips = result.fullMipLevels ? result.fullMipLevels : result.decodedCpu->mipCount;
        uint32_t mipMin = result.residentMipMin;
        if (mipMin >= fullMips) mipMin = (fullMips > 0) ? (fullMips - 1) : 0;
        // Initial loads default to coarse mip for progressive residency (unless explicit upgrade request).
        if (!result.upgradeOnly && mipMin == 0)
        {
            mipMin = ChooseResidentMipMinForTexture(result.textureId, fullMips, result.width, result.height);
        }
        // Always clamp to configured max texture dimension (oversized sources can still load at capped mip).
        {
            const uint32_t dimCap = ChooseMipMinForMaxDim(result.width, result.height, fullMips, m_textureMaxDimensionConfig);
            if (mipMin < dimCap) mipMin = dimCap;
        }
        const uint32_t cappedMaxDim = (std::max)(MipDimension(result.width, mipMin), MipDimension(result.height, mipMin));
        if (cappedMaxDim > m_textureMaxDimensionConfig)
        {
            // No mip fits the configured max dimension cap.
            if (result.textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[result.textureId] != TextureState::Resident)
                m_textureStates[result.textureId] = TextureState::Failed;
            m_failedTexturePaths.insert(makeKey(result.path, result.semantic));
            m_stats.textureLoadsSkippedBySizeLimit++;
            m_stats.textureMipLoadsSkippedByDimension++;
            m_lastError = "Texture exceeds max dimension (no mip fits cap): " + result.path;
            OutputDebugStringA((m_lastError + "\n").c_str());
            RefreshTextureBudgetStats();
            ++processed;
            continue;
        }

        // Clamp by memory budget / per-texture limit by walking toward coarser mips.
        auto residentBytesFor = [&](uint32_t mm) -> uint64_t {
            return EstimateTextureMipRangeBytes(result.decodedCpu->resourceFormat != DXGI_FORMAT_UNKNOWN ? result.decodedCpu->resourceFormat : result.decodedCpu->format,
                result.width, result.height, fullMips, mm, fullMips);
        };
        uint64_t residentBytes = residentBytesFor(mipMin);
        while (mipMin + 1 < fullMips && (residentBytes > m_textureMaxTextureBytes || !CanAdmitTextureUpload(residentBytes)))
        {
            ++mipMin;
            residentBytes = residentBytesFor(mipMin);
        }

        if (residentBytes > m_textureMaxTextureBytes)
        {
            if (result.textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[result.textureId] != TextureState::Resident)
                m_textureStates[result.textureId] = TextureState::Failed;
            m_failedTexturePaths.insert(makeKey(result.path, result.semantic));
            m_stats.textureLoadsSkippedBySizeLimit++;
            m_lastError = "Texture exceeds per-texture size limit: " + result.path;
            OutputDebugStringA((m_lastError + "\n").c_str());
            RefreshTextureBudgetStats();
            ++processed;
            continue;
        }

        if (!CanAdmitTextureUpload(residentBytes))
        {
            // Budget exhausted for now; requeue this completion.
            m_stats.textureUploadsSkippedByBudget++;
            {
                std::lock_guard<std::mutex> lock(m_textureQueueMutex);
                m_textureCompleted.push_back(std::move(result));
                m_texturePendingUploadBytes = 0;
                for (const auto& c : m_textureCompleted) { m_texturePendingUploadBytes += c.byteEstimate; }
            }
            m_textureQueueCondition.notify_all();
            break;
        }

        RecordTexturePeakMemory(residentBytes);
        // For upgrades, protect current texture slot from eviction while replacing.
        const int protectedId = result.textureId;
        const bool wasResidentBeforeUpload = (result.textureId < static_cast<int>(m_textureStates.size()) &&
            m_textureStates[result.textureId] == TextureState::Resident);
        uint64_t oldBytes = (wasResidentBeforeUpload && result.textureId < static_cast<int>(m_textureBytes.size()))
            ? m_textureBytes[result.textureId] : 0;
        const uint64_t additional = (residentBytes > oldBytes) ? (residentBytes - oldBytes) : 0;
        // MakeTextureRoom() budgets additional bytes against current tracked residency.
        const uint64_t bytesToMakeRoomFor = wasResidentBeforeUpload ? additional : residentBytes;
        if (bytesToMakeRoomFor > 0 && !MakeTextureRoom(bytesToMakeRoomFor, protectedId))
        {
            if (result.upgradeOnly || wasResidentBeforeUpload)
            {
                // Keep existing resident/lower-res texture; defer upgrade.
                m_stats.textureMipUpgradesDeferredMemory++;
                if (result.textureId < static_cast<int>(m_textureUpgradeQueued.size())) m_textureUpgradeQueued[result.textureId] = 0;
            }
            else
            {
                if (result.textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[result.textureId] != TextureState::Resident)
                    m_textureStates[result.textureId] = TextureState::Failed;
                m_failedTexturePaths.insert(makeKey(result.path, result.semantic));
                m_lastError = "Texture could not fit residency budget: " + result.path;
                OutputDebugStringA((m_lastError + "\n").c_str());
            }
            RefreshTextureBudgetStats();
            ++processed;
            continue;
        }

        // Create GPU texture/SRV for selected mip range.
        ComPtr<ID3D11Texture2D> newTex;
        ComPtr<ID3D11ShaderResourceView> newSrv;
        uint64_t actualResidentBytes = 0;
        ID3D11Texture2D* rawTex = nullptr;
        ID3D11ShaderResourceView* rawSrv = nullptr;
        if (!CreateTextureFromMipRange(*result.decodedCpu, m_dev.Get(), mipMin, fullMips, &rawTex, &rawSrv, &actualResidentBytes))
        {
            if (rawSrv) rawSrv->Release();
            if (rawTex) rawTex->Release();
            if (!result.upgradeOnly && result.textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[result.textureId] != TextureState::Resident)
                m_textureStates[result.textureId] = TextureState::Failed;
            m_lastError = "Failed to create GPU texture for mip range: " + result.path;
            OutputDebugStringA((m_lastError + "\n").c_str());
            RefreshTextureBudgetStats();
            ++processed;
            continue;
        }
        newTex.Attach(rawTex);
        newSrv.Attach(rawSrv);
        if (actualResidentBytes == 0) actualResidentBytes = residentBytes;

        // For upgrade/replace, unbind material slot to avoid binding a resource that is being replaced in a weird state.
        // (D3D11 allows destroying views not bound; safest to unbind PS SRV slot 1+ PBR slots if needed.)
        {
            ID3D11ShaderResourceView* nullSrvs[7] = {};
            m_ctx->PSSetShaderResources(1, 1, &nullSrvs[0]);
            m_ctx->PSSetShaderResources(5, 6, &nullSrvs[1]);
        }

        const bool wasResident = (result.textureId < static_cast<int>(m_textureStates.size()) &&
                                  m_textureStates[result.textureId] == TextureState::Resident);
        oldBytes = (result.textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[result.textureId] : 0;
        const uint32_t oldMipMin = (result.textureId < static_cast<int>(m_textureResidentMipMin.size())) ? m_textureResidentMipMin[result.textureId] : 0xFFFFFFFFu;

        m_textures[result.textureId] = newSrv;
        if (result.textureId < static_cast<int>(m_textureResources.size()))
            m_textureResources[result.textureId] = newTex;
        m_textureStates[result.textureId] = TextureState::Resident;
        m_textureBytes[result.textureId] = actualResidentBytes;
        m_textureSourceBytes[result.textureId] = result.decodedBytes ? result.decodedBytes : result.byteEstimate;
        m_textureLastUsedFrame[result.textureId] = m_renderFrame;
        if (result.textureId < static_cast<int>(m_textureSemantics.size())) m_textureSemantics[result.textureId] = result.semantic;
        if (result.textureId < static_cast<int>(m_textureWidths.size())) m_textureWidths[result.textureId] = result.width;
        if (result.textureId < static_cast<int>(m_textureHeights.size())) m_textureHeights[result.textureId] = result.height;
        if (result.textureId < static_cast<int>(m_textureMipLevels.size())) m_textureMipLevels[result.textureId] = (fullMips - mipMin);
        if (result.textureId < static_cast<int>(m_textureFullMipLevels.size())) m_textureFullMipLevels[result.textureId] = fullMips;
        if (result.textureId < static_cast<int>(m_textureResidentMipMin.size())) m_textureResidentMipMin[result.textureId] = mipMin;
        if (result.textureId < static_cast<int>(m_textureRequestedMipMin.size())) m_textureRequestedMipMin[result.textureId] = mipMin; // current request satisfied at this level
        if (result.textureId < static_cast<int>(m_textureMaxDim.size())) m_textureMaxDim[result.textureId] = srcMaxDim;
        if (result.textureId < static_cast<int>(m_textureFormats.size())) m_textureFormats[result.textureId] = result.decodedCpu->resourceFormat != DXGI_FORMAT_UNKNOWN ? result.decodedCpu->resourceFormat : result.decodedCpu->format;
        // Keep decoded CPU for future upgrades only when full-res/4K-ish or partially resident and budget allows.
        const bool keepDecodedForUpgrade = m_progressiveMipsEnabled && (mipMin > 0) && (srcMaxDim >= 1024);
        if (result.textureId < static_cast<int>(m_textureDecodedCpu.size()))
        {
            if (keepDecodedForUpgrade)
                m_textureDecodedCpu[result.textureId] = result.decodedCpu;
            else
                m_textureDecodedCpu[result.textureId].reset();
        }

        if (!wasResident)
            ++m_stats.residentTextureCount;
        m_stats.textureMemoryBytes = (m_stats.textureMemoryBytes >= oldBytes ? (m_stats.textureMemoryBytes - oldBytes) : 0) + actualResidentBytes;
        m_stats.texturePeakMemoryBytes = (std::max)(m_stats.texturePeakMemoryBytes, m_stats.textureMemoryBytes);
        m_textureBytesUploadedTotal += actualResidentBytes;
        m_textureUploadBytesThisFrame += actualResidentBytes;
        m_stats.textureBytesUploadedThisFrame = m_textureUploadBytesThisFrame;
        m_stats.textureBytesUploadedTotal = m_textureBytesUploadedTotal;
        m_stats.texturesUploadedThisFrame++;
        if (wasResident && oldMipMin != 0xFFFFFFFFu && mipMin < oldMipMin)
        {
            ++m_stats.textureResidentMipUpgradesThisFrame;
            ++m_stats.textureResidentMipUpgradesTotal;
        }
        else if (wasResident && oldMipMin != 0xFFFFFFFFu && mipMin > oldMipMin)
        {
            ++m_stats.textureResidentMipDowngradesThisFrame;
            ++m_stats.textureResidentMipDowngradesTotal;
        }
        m_lastError.clear();
        RefreshTextureBudgetStats();
        ++processed;
        }
    }

    int Renderer::LoadTextureInternal(const char* path, TextureSemantic semantic)
    {
        if (!path || !path[0] || !m_devInit || !m_dev)
        {
            m_lastError = "Renderer is not ready to load a texture.";
            return -1;
        }
        m_stats.texturesRequestedThisFrame++;

        std::error_code ec;
        std::filesystem::path normalized(path);
        const std::filesystem::path absolutePath = std::filesystem::absolute(normalized, ec);
        if (!ec) normalized = absolutePath;
        normalized = normalized.lexically_normal();
        std::string normalizedLower = normalized.string();
        std::transform(normalizedLower.begin(), normalizedLower.end(), normalizedLower.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const std::string cacheKey = std::string(semantic == TextureSemantic::DataLinear ? "L|" : "S|") + normalizedLower;
        const auto existing = m_texturePathIndices.find(cacheKey);
        if (existing != m_texturePathIndices.end())
        {
            const int textureId = existing->second;
            if (textureId > 0 && textureId < static_cast<int>(m_textureStates.size()))
            {
                m_textureLastUsedFrame[textureId] = m_renderFrame;
                if (m_textureStates[textureId] == TextureState::Evicted)
                    RequestTextureReload(textureId);
            }
            return existing->second;
        }
        if (m_failedTexturePaths.find(cacheKey) != m_failedTexturePaths.end())
        {
            m_stats.missingMaterialTextures++;
            return -1;
        }

        std::string extension = normalized.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

        // Async path when worker+streaming are available. Synchronous path is used when
        // streaming is explicitly disabled (comparison/debug) or worker is unavailable.
        if (m_textureWorkerRunning && m_textureStreamingEnabled && !m_textures.empty())
        {
            if (static_cast<uint32_t>(m_textures.size()) >= m_textureMaxCacheEntries)
            {
                m_lastError = "Texture cache entry cap reached: " + normalized.string();
                m_stats.textureLoadsSkippedBySizeLimit++;
                OutputDebugStringA((m_lastError + "\n").c_str());
                return -1;
            }
            const int textureId = static_cast<int>(m_textures.size());
            m_textures.emplace_back(m_textures[0]); // show fallback until upload completes
            m_textureResources.emplace_back(nullptr);
            m_textureNames.push_back(normalized.string());
            m_textureStates.emplace_back(TextureState::Pending);
            m_textureBytes.emplace_back(0);
            m_textureSourceBytes.emplace_back(0);
            m_textureLastUsedFrame.emplace_back(m_renderFrame);
            m_textureSemantics.emplace_back(semantic);
            m_textureWidths.emplace_back(0);
            m_textureHeights.emplace_back(0);
            m_textureMipLevels.emplace_back(0);
            m_textureFullMipLevels.emplace_back(0);
            m_textureResidentMipMin.emplace_back(0xFFFFFFFFu);
            m_textureRequestedMipMin.emplace_back(0xFFFFFFFFu);
            m_textureMaxDim.emplace_back(0);
            m_textureFormats.emplace_back(DXGI_FORMAT_UNKNOWN);
            m_texturePriorityScore.emplace_back(0.0f);
            m_textureUpgradeQueued.emplace_back(0);
            m_textureDecodedCpu.emplace_back(nullptr);
            m_texturePathIndices.emplace(cacheKey, textureId);
            try
            {
                std::lock_guard<std::mutex> lock(m_textureQueueMutex);
                TextureLoadJob job;
                job.textureId = textureId;
                job.path = normalized.string();
                job.semantic = semantic;
                m_textureJobs.push_back(std::move(job));
            }
            catch (...)
            {
                m_texturePathIndices.erase(cacheKey);
                m_textureNames.pop_back();
                m_textures.pop_back();
                if (!m_textureResources.empty()) m_textureResources.pop_back();
                m_textureStates.pop_back();
                m_textureBytes.pop_back();
                if (!m_textureSourceBytes.empty()) m_textureSourceBytes.pop_back();
                m_textureLastUsedFrame.pop_back();
                m_textureSemantics.pop_back();
                m_textureWidths.pop_back();
                m_textureHeights.pop_back();
                m_textureMipLevels.pop_back();
                if (!m_textureFullMipLevels.empty()) m_textureFullMipLevels.pop_back();
                if (!m_textureResidentMipMin.empty()) m_textureResidentMipMin.pop_back();
                if (!m_textureRequestedMipMin.empty()) m_textureRequestedMipMin.pop_back();
                if (!m_textureMaxDim.empty()) m_textureMaxDim.pop_back();
                m_textureFormats.pop_back();
                if (!m_texturePriorityScore.empty()) m_texturePriorityScore.pop_back();
                if (!m_textureUpgradeQueued.empty()) m_textureUpgradeQueued.pop_back();
                if (!m_textureDecodedCpu.empty()) m_textureDecodedCpu.pop_back();
                m_lastError = "Could not queue texture load: " + normalized.string();
                m_failedTexturePaths.insert(std::move(cacheKey));
                return -1;
            }
            m_stats.textureCount = static_cast<int>(m_textures.size());
            ++m_stats.pendingTextureLoads;
            ++m_stats.totalTextureLoads;
            m_lastError.clear();
            m_textureQueueCondition.notify_one();
            return textureId;
        }

        // Synchronous fallback (no worker / streaming disabled): decode+upload now.
        // Progressive-mip: decode CPU mips, upload only coarse mip range first.
        if (static_cast<uint32_t>(m_textures.size()) >= m_textureMaxCacheEntries)
        {
            m_lastError = "Texture cache entry cap reached: " + normalized.string();
            m_stats.textureLoadsSkippedBySizeLimit++;
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }
        if (m_textureMaxTextureBytes == 0) m_textureMaxTextureBytes = 128ull * 1024ull * 1024ull;
        DecodedTextureCPU decoded;
        const TextureColorSpace cs = (semantic == TextureSemantic::DataLinear)
            ? TextureColorSpace::Linear : TextureColorSpace::SRGB;
        bool loaded = (extension == ".dds")
            ? DecodeDDS_CPU(normalized.string(), decoded, cs)
            : DecodeWIC_CPU(normalized.string(), decoded, cs);
        if (!loaded || decoded.mips.empty() || decoded.mipCount == 0)
        {
            m_lastError = "Could not decode texture: " + normalized.string();
            m_failedTexturePaths.insert(std::move(cacheKey));
            m_stats.missingMaterialTextures++;
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }
        const uint32_t srcMaxDim = (std::max)(decoded.width, decoded.height);
        const uint32_t fullMips = decoded.mipCount;
        uint32_t mipMin = ChooseResidentMipMinForTexture(-1, fullMips, decoded.width, decoded.height);
        if (mipMin >= fullMips) mipMin = fullMips - 1;
        const uint32_t dimCap = ChooseMipMinForMaxDim(decoded.width, decoded.height, fullMips, m_textureMaxDimensionConfig);
        if (mipMin < dimCap) mipMin = dimCap;
        const uint32_t cappedMaxDim = (std::max)(MipDimension(decoded.width, mipMin), MipDimension(decoded.height, mipMin));
        if (cappedMaxDim > m_textureMaxDimensionConfig)
        {
            m_lastError = "Texture exceeds max dimension (no mip fits cap): " + normalized.string();
            m_failedTexturePaths.insert(std::move(cacheKey));
            m_stats.textureLoadsSkippedBySizeLimit++;
            m_stats.textureMipLoadsSkippedByDimension++;
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }
        uint64_t byteEstimate = EstimateTextureMipRangeBytes(decoded.resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded.resourceFormat : decoded.format,
            decoded.width, decoded.height, fullMips, mipMin, fullMips);
        if (byteEstimate == 0) byteEstimate = decoded.totalBytes;
        m_stats.texturesDecodedThisFrame++;
        if (byteEstimate > m_textureMaxTextureBytes)
        {
            m_lastError = "Texture exceeds per-texture size limit: " + normalized.string();
            m_failedTexturePaths.insert(std::move(cacheKey));
            m_stats.textureLoadsSkippedBySizeLimit++;
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }
        if (!CanAdmitTextureUpload(byteEstimate) && m_textureUploadBytesThisFrame > 0)
        {
            m_lastError = "Texture upload deferred by per-frame budget: " + normalized.string();
            m_stats.textureUploadsSkippedByBudget++;
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }
        RecordTexturePeakMemory(byteEstimate);
        if (!MakeTextureRoom(byteEstimate, -1))
        {
            m_lastError = "Texture exceeds residency budget or no safe cache entry can be evicted: " + normalized.string();
            m_failedTexturePaths.insert(std::move(cacheKey));
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }

        ID3D11Texture2D* rawTexture = nullptr;
        ID3D11ShaderResourceView* rawSrv = nullptr;
        uint64_t actualResidentBytes = 0;
        if (!CreateTextureFromMipRange(decoded, m_dev.Get(), mipMin, fullMips, &rawTexture, &rawSrv, &actualResidentBytes))
        {
            m_lastError = "Could not create GPU texture: " + normalized.string();
            m_failedTexturePaths.insert(std::move(cacheKey));
            OutputDebugStringA((m_lastError + "\n").c_str());
            return -1;
        }
        if (actualResidentBytes == 0) actualResidentBytes = byteEstimate;
        ComPtr<ID3D11Texture2D> texture; texture.Attach(rawTexture);
        ComPtr<ID3D11ShaderResourceView> srv; srv.Attach(rawSrv);

        const int textureId = static_cast<int>(m_textures.size());
        m_textures.emplace_back(std::move(srv));
        m_textureResources.emplace_back(std::move(texture));
        m_textureNames.push_back(normalized.string());
        m_textureStates.emplace_back(TextureState::Resident);
        m_textureBytes.emplace_back(actualResidentBytes);
        m_textureSourceBytes.emplace_back(decoded.totalBytes);
        m_textureLastUsedFrame.emplace_back(m_renderFrame);
        m_textureSemantics.emplace_back(semantic);
        m_textureWidths.emplace_back(decoded.width);
        m_textureHeights.emplace_back(decoded.height);
        m_textureMipLevels.emplace_back(fullMips - mipMin);
        m_textureFullMipLevels.emplace_back(fullMips);
        m_textureResidentMipMin.emplace_back(mipMin);
        m_textureRequestedMipMin.emplace_back(mipMin);
        m_textureMaxDim.emplace_back(srcMaxDim);
        m_textureFormats.emplace_back(decoded.resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded.resourceFormat : decoded.format);
        m_texturePriorityScore.emplace_back(0.0f);
        m_textureUpgradeQueued.emplace_back(0);
        const bool keepDecodedForUpgrade = m_progressiveMipsEnabled && (mipMin > 0) && (srcMaxDim >= 1024);
        m_textureDecodedCpu.emplace_back(keepDecodedForUpgrade ? std::make_shared<DecodedTextureCPU>(std::move(decoded)) : nullptr);
        m_texturePathIndices.emplace(std::move(cacheKey), textureId);
        m_stats.textureCount = static_cast<int>(m_textures.size());
        m_stats.textureMemoryBytes += actualResidentBytes;
        ++m_stats.residentTextureCount;
        ++m_stats.totalTextureLoads;
        ++m_stats.texturesUploadedThisFrame;
        m_textureBytesUploadedTotal += actualResidentBytes;
        m_textureUploadBytesThisFrame += actualResidentBytes;
        m_stats.textureBytesUploadedThisFrame = m_textureUploadBytesThisFrame;
        m_stats.textureBytesUploadedTotal = m_textureBytesUploadedTotal;
        m_lastError.clear();
        RefreshTextureBudgetStats();
        return textureId;
    }

    int Renderer::LoadTexture(const char* path)
    {
        return LoadTextureInternal(path, TextureSemantic::ColorSRGB);
    }

    ID3D11ShaderResourceView* Renderer::GetTextureSRV(int textureId) const
    {
        if (textureId > 0 && textureId < static_cast<int>(m_textures.size()) && m_textures[textureId])
            return m_textures[textureId].Get();
        if (!m_textures.empty() && m_textures[0])
            return m_textures[0].Get();
        return nullptr;
    }

    std::string Renderer::MaterialSetKey(int albedo, int normal, int roughness, int metallic, int ao, int emissive, int opacity,
        float roughnessFactor, float metallicFactor, float aoStrength, float normalScale, float emissiveFactor)
    {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "a=%d|n=%d|r=%d|m=%d|o=%d|e=%d|op=%d|rf=%.3f|mf=%.3f|ao=%.3f|ns=%.3f|ef=%.3f",
            albedo, normal, roughness, metallic, ao, emissive, opacity,
            roughnessFactor, metallicFactor, aoStrength, normalScale, emissiveFactor);
        return std::string(buf);
    }

    int Renderer::ResolveMaterialId(const MaterialTextureSet& textures,
        float roughnessFactor, float metallicFactor, float aoStrength,
        float normalScale, float emissiveFactor, std::string& outKey)
    {
        // Ensure material 0 exists as default/fallback.
        if (m_materials.empty())
        {
            PBRMaterialRecord def;
            def.key = "default";
            def.textures = MaterialTextureSet{};
            def.roughnessFactor = 1.0f;
            def.metallicFactor = 0.0f;
            def.aoStrength = 1.0f;
            def.normalScale = 1.0f;
            def.emissiveFactor = 0.0f;
            def.flags = 0;
            m_materials.push_back(def);
            m_materialLookup.emplace(def.key, 0);
        }

        // All-zero textures means default material.
        const bool isDefault = (textures.albedo == 0 && textures.normal == 0 && textures.roughness == 0 &&
            textures.metallic == 0 && textures.ao == 0 && textures.emissive == 0 && textures.opacity == 0);
        if (isDefault)
        {
            outKey = m_materials[0].key;
            return 0;
        }

        // Defaults by convention (tuned for realistic imported assets), but honor explicit factors.
        const float rf = std::clamp(roughnessFactor, 0.0f, 2.0f);
        const float mf = std::clamp((textures.metallic > 0 && metallicFactor <= 0.0f) ? 1.0f : metallicFactor, 0.0f, 2.0f);
        const float ao = std::clamp(aoStrength <= 0.0f ? 1.0f : aoStrength, 0.0f, 2.0f);
        const float ns = std::clamp((textures.normal > 0 && normalScale <= 0.0f) ? 1.0f : normalScale, 0.0f, 4.0f);
        const float ef = std::clamp((textures.emissive > 0 && emissiveFactor <= 0.0f) ? 1.0f : emissiveFactor, 0.0f, 16.0f);
        outKey = MaterialSetKey(textures.albedo, textures.normal, textures.roughness, textures.metallic, textures.ao, textures.emissive, textures.opacity,
            rf, mf, ao, ns, ef);
        auto it = m_materialLookup.find(outKey);
        if (it != m_materialLookup.end())
            return it->second;

        PBRMaterialRecord rec;
        rec.key = outKey;
        rec.textures = textures;
        rec.roughnessFactor = rf;
        rec.metallicFactor = mf;
        rec.aoStrength = ao;
        rec.normalScale = ns;
        rec.emissiveFactor = ef;
        uint32_t flags = 0;
        if (textures.normal > 0) flags |= 1u << 0;
        if (textures.roughness > 0) flags |= 1u << 1;
        if (textures.metallic > 0) flags |= 1u << 2;
        if (textures.ao > 0) flags |= 1u << 3;
        if (textures.emissive > 0) flags |= 1u << 4;
        if (textures.opacity > 0) flags |= 1u << 5;
        rec.flags = flags;
        const int id = static_cast<int>(m_materials.size());
        m_materials.push_back(rec);
        m_materialLookup.emplace(rec.key, id);
        return id;
    }

    void Renderer::SetTerrainGroundMaterial(int materialId)
    {
        if (materialId >= 0 && materialId < static_cast<int>(m_materials.size()))
            m_terrainGroundMaterialId = materialId;
    }

    void Renderer::SetTerrainMaterial(int materialId)
    {
        if (materialId >= 0 && materialId < static_cast<int>(m_materials.size()))
            m_terrainMaterialId = materialId;
    }

    const Renderer::PBRMaterialRecord& Renderer::GetMaterialRecord(int materialId) const
    {
        static PBRMaterialRecord s_default{};
        if (materialId >= 0 && materialId < static_cast<int>(m_materials.size()))
            return m_materials[materialId];
        if (!m_materials.empty()) return m_materials[0];
        return s_default;
    }

    void Renderer::NoteTextureVisible(int textureId, float priorityScore, uint64_t requestedBytesEstimate)
    {
        if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size())) return;
        const bool firstVisibleThisFrame = (textureId >= static_cast<int>(m_textureLastUsedFrame.size())) || (m_textureLastUsedFrame[textureId] != m_renderFrame);
        m_textureLastUsedFrame[textureId] = m_renderFrame;
        if (textureId < static_cast<int>(m_texturePriorityScore.size()))
            m_texturePriorityScore[textureId] = (std::max)(m_texturePriorityScore[textureId], priorityScore);

        // Per-frame visibility accounting (deduped by texture id).
        if (firstVisibleThisFrame)
        {
            if (requestedBytesEstimate > 0)
                m_stats.textureVisibleRequestedBytesThisFrame += requestedBytesEstimate;
            const bool isResident = (textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[textureId] == TextureState::Resident);
            if (isResident && textureId < static_cast<int>(m_textureBytes.size()))
                m_stats.textureVisibleResidentBytesThisFrame += m_textureBytes[textureId];
            m_stats.textureVisibleTexturesThisFrame++;
        }

        // Request reload only once per frame/state transition path; QueueTextureLoadJob coalesces.
        if (textureId < static_cast<int>(m_textureStates.size()) && m_textureStates[textureId] == TextureState::Evicted)
        {
            if (m_textureStreamingEnabled && m_textureWorkerRunning)
                RequestTextureReload(textureId);
        }
    }

    void Renderer::NoteMaterialVisible(int materialId, float priorityScore)
    {
        if (materialId < 0 || materialId >= static_cast<int>(m_materials.size())) return;
        const PBRMaterialRecord& mat = m_materials[materialId];
        struct TexRef { int id; uint32_t categoryBit; float importance; };
        const TexRef texRefs[] = {
            { mat.textures.albedo,    1u << 0, 1.00f },
            { mat.textures.normal,    1u << 1, 0.95f },
            { mat.textures.roughness, 1u << 2, 0.90f },
            { mat.textures.metallic,  1u << 3, 0.85f },
            { mat.textures.ao,        1u << 4, 0.80f },
            { mat.textures.opacity,   1u << 5, 1.00f },
            { mat.textures.emissive,  1u << 6, 0.70f },
        };
        bool any = false;
        for (const TexRef& ref : texRefs)
        {
            const int textureId = ref.id;
            if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size())) continue;
            any = true;
            uint64_t requestedBytes = 0;
            if (textureId < static_cast<int>(m_textureSourceBytes.size())) requestedBytes = m_textureSourceBytes[textureId];
            if (requestedBytes == 0 && textureId < static_cast<int>(m_textureBytes.size())) requestedBytes = m_textureBytes[textureId];
            float resBoost = 1.0f;
            if (textureId < static_cast<int>(m_textureMaxDim.size()))
            {
                const uint32_t d = m_textureMaxDim[textureId];
                if (d >= 3840) resBoost = 1.35f;
                else if (d >= 2048) resBoost = 1.15f;
            }
            const float scoredPriority = std::clamp(priorityScore * ref.importance * resBoost, 0.0f, 100000.0f);
            (void)ref.categoryBit;
            NoteTextureVisible(textureId, scoredPriority, requestedBytes);
        }
        if (any) m_stats.textureUniqueMaterialsVisibleThisFrame++;
    }

    void Renderer::TouchTexture(int textureId, float priorityScore)
    {
        if (textureId <= 0 || textureId >= static_cast<int>(m_textures.size())) return;
        m_textureLastUsedFrame[textureId] = m_renderFrame;
        if (textureId < static_cast<int>(m_texturePriorityScore.size()))
            m_texturePriorityScore[textureId] = (std::max)(m_texturePriorityScore[textureId], priorityScore);
        if (m_textureStates[textureId] == TextureState::Evicted)
        {
            if (m_textureStreamingEnabled && m_textureWorkerRunning)
                RequestTextureReload(textureId);
            // If streaming/worker is unavailable, do not block render with disk I/O.
            // The fallback white texture remains bound; explicit load paths can recover.
        }
    }

    void Renderer::MaybeScheduleTextureMipUpgrade(int textureId)
    {
        if (textureId <= 0 || textureId >= static_cast<int>(m_textureStates.size())) return;
        if (!m_progressiveMipsEnabled) return;
        if (m_textureStates[textureId] != TextureState::Resident) return;
        if (textureId >= static_cast<int>(m_textureResidentMipMin.size())) return;
        const uint32_t residentMipMin = m_textureResidentMipMin[textureId];
        if (residentMipMin == 0 || residentMipMin == 0xFFFFFFFFu) return; // already full or unknown
        const uint32_t fullMips = (textureId < static_cast<int>(m_textureFullMipLevels.size())) ? m_textureFullMipLevels[textureId] : 0;
        if (fullMips == 0 || residentMipMin >= fullMips) return;

        // Only upgrade textures that were visible recently this frame and have enough priority.
        const float prio = (textureId < static_cast<int>(m_texturePriorityScore.size())) ? m_texturePriorityScore[textureId] : 0.0f;
        if (prio < 2.0f) return; // not important/visible enough
        if (m_textureLastUsedFrame[textureId] != m_renderFrame) return;

        // Need decoded CPU mips to rebuild resource without re-decoding from disk.
        if (textureId >= static_cast<int>(m_textureDecodedCpu.size()) || !m_textureDecodedCpu[textureId])
        {
            // No retained CPU copy; skip (would require disk re-decode/rebuild). Budget-safe choice.
            return;
        }

        // Respect global per-frame request cap.
        if (m_stats.textureMipUpgradeRequestsThisFrame >= m_textureMipUpgradeRequestsPerFrame)
        {
            m_stats.textureMipUpgradesDeferredBudget++;
            return;
        }
        if (textureId < static_cast<int>(m_textureUpgradeQueued.size()) && m_textureUpgradeQueued[textureId] != 0)
            return;
        // Ensure no duplicate pending completion exists for this texture.
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            for (const auto& c : m_textureCompleted)
            {
                if (c.textureId == textureId)
                    return;
            }
        }

        // Target next finer level (step by 1 mip) to keep uploads bounded.
        uint32_t targetMipMin = (residentMipMin > 0) ? (residentMipMin - 1) : 0;
        // If extremely high priority, allow jumping to finest mip allowed by max-dimension cap.
        const uint32_t dimCap = ChooseMipMinForMaxDim(m_textureWidths[textureId], m_textureHeights[textureId], fullMips, m_textureMaxDimensionConfig);
        if (prio >= 20.0f) targetMipMin = dimCap;
        if (targetMipMin < dimCap) targetMipMin = dimCap;

        // Skip if target would not actually increase residency.
        if (targetMipMin >= residentMipMin) return;

        // Budget/memory precheck for the mip-range bytes.
        const auto& decoded = *m_textureDecodedCpu[textureId];
        const uint64_t targetBytes = EstimateResidentMipBytes(textureId, decoded, targetMipMin);
        if (targetBytes > m_textureMaxTextureBytes)
        {
            m_stats.textureMipUpgradesDeferredMemory++;
            return;
        }
        // Check if we can admit now (upload bandwidth) and/or have room (memory). If not, defer.
        if (!CanAdmitTextureUpload(targetBytes))
        {
            m_stats.textureMipUpgradesDeferredBudget++;
            return;
        }
        const uint64_t oldBytes = (textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[textureId] : 0;
        const uint64_t additional = (targetBytes > oldBytes) ? (targetBytes - oldBytes) : 0;
        if (additional > 0 && (m_stats.textureMemoryBytes + additional > m_textureBudgetBytes))
        {
            // Try a dry-run eviction check by simulating: if not enough evictable bytes, defer.
            // (MakeTextureRoom will do real eviction at apply time; this is a conservative guard.)
            // We'll still allow attempt when some evictable candidates exist.
            // Conservative: defer if obvious.
        }

        // Queue an upgrade job that reuses decoded CPU data by re-decoding? No: worker currently decodes from disk.
        // To avoid disk I/O / decode stalls, we apply upgrade directly on main thread by creating a new texture from retained CPU mips.
        // This keeps change localized and avoids re-decoding; upload is a single CreateTexture2D + SRV creation.
        // Still bounded by per-frame request cap and upload budget.
        // (We only do this for textures with retained CPU mips.)
        if (m_textureUpgradeQueued.size() > (size_t)textureId) m_textureUpgradeQueued[textureId] = 1;
        m_stats.textureMipUpgradeRequestsThisFrame++;
        m_stats.textureMipUpgradeRequestsQueued++;

        // Apply immediately (main-thread, no disk I/O): create texture from retained mip range.
        ID3D11Texture2D* rawTex = nullptr;
        ID3D11ShaderResourceView* rawSrv = nullptr;
        uint64_t actualResidentBytes = 0;
        // Ensure room (may evict other textures, but not this one).
        // MakeTextureRoom expects additional bytes needed beyond current tracked residency.
        if (additional > 0 && !MakeTextureRoom(additional, textureId))
        {
            m_stats.textureMipUpgradesDeferredMemory++;
            m_textureUpgradeQueued[textureId] = 0;
            return;
        }
        if (!CreateTextureFromMipRange(decoded, m_dev.Get(), targetMipMin, fullMips, &rawTex, &rawSrv, &actualResidentBytes))
        {
            if (rawSrv) rawSrv->Release();
            if (rawTex) rawTex->Release();
            m_textureUpgradeQueued[textureId] = 0;
            return;
        }
        if (actualResidentBytes == 0) actualResidentBytes = targetBytes;

        {
            ID3D11ShaderResourceView* nullSrvs[7] = {};
            m_ctx->PSSetShaderResources(1, 1, &nullSrvs[0]);
            m_ctx->PSSetShaderResources(5, 6, &nullSrvs[1]);
        }

        ComPtr<ID3D11ShaderResourceView> newSrv;
        newSrv.Attach(rawSrv);
        ComPtr<ID3D11Texture2D> newTex;
        newTex.Attach(rawTex);

        const uint64_t oldBytes2 = (textureId < static_cast<int>(m_textureBytes.size())) ? m_textureBytes[textureId] : 0;
        const uint32_t oldMipMin = residentMipMin;
        m_textures[textureId] = newSrv;
        if (textureId < static_cast<int>(m_textureResources.size())) m_textureResources[textureId] = newTex;
        m_textureBytes[textureId] = actualResidentBytes;
        m_textureMipLevels[textureId] = (fullMips - targetMipMin);
        m_textureResidentMipMin[textureId] = targetMipMin;
        m_textureRequestedMipMin[textureId] = targetMipMin;
        m_textureLastUsedFrame[textureId] = m_renderFrame;
        if (targetMipMin == 0 && textureId < static_cast<int>(m_textureDecodedCpu.size()))
            m_textureDecodedCpu[textureId].reset(); // full resident, no need to keep CPU copy
        m_stats.textureMemoryBytes = (m_stats.textureMemoryBytes >= oldBytes2 ? (m_stats.textureMemoryBytes - oldBytes2) : 0) + actualResidentBytes;
        m_stats.texturePeakMemoryBytes = (std::max)(m_stats.texturePeakMemoryBytes, m_stats.textureMemoryBytes);
        m_textureBytesUploadedTotal += actualResidentBytes;
        m_textureUploadBytesThisFrame += actualResidentBytes;
        m_stats.textureBytesUploadedThisFrame = m_textureUploadBytesThisFrame;
        m_stats.textureBytesUploadedTotal = m_textureBytesUploadedTotal;
        m_stats.texturesUploadedThisFrame++;
        if (targetMipMin < oldMipMin) { m_stats.textureResidentMipUpgradesThisFrame++; m_stats.textureResidentMipUpgradesTotal++; }
        m_textureUpgradeQueued[textureId] = 0;
        RefreshTextureBudgetStats();
    }

    void Renderer::ProcessTextureMipUpgradeBudget()
    {
        // Upgrades are applied opportunistically in MaybeScheduleTextureMipUpgrade() when safe.
        // This hook exists for future batching; keep it cheap.
        m_stats.textureMipUpgradeRequestsQueued = m_stats.textureUpgradeQueueDepth;
    }
    void Renderer::BindMaterialForDraw(int materialId)
    {
        // Bind PBR texture slots. Always bind something (default white) to keep state deterministic.
        const PBRMaterialRecord& mat = GetMaterialRecord(materialId);
        // Touch textures used for drawing (residency/eviction accounting). Priority is neutral here;
        // scene prepass sets visibility/screen-size priority.
        TouchTexture(mat.textures.albedo, 0.0f);
        TouchTexture(mat.textures.normal, 0.0f);
        TouchTexture(mat.textures.roughness, 0.0f);
        TouchTexture(mat.textures.metallic, 0.0f);
        TouchTexture(mat.textures.ao, 0.0f);
        TouchTexture(mat.textures.emissive, 0.0f);
        TouchTexture(mat.textures.opacity, 0.0f);

        ID3D11ShaderResourceView* srvs[6] = {};
        srvs[0] = GetTextureSRV(mat.textures.normal);     // t5
        srvs[1] = GetTextureSRV(mat.textures.roughness);  // t6
        srvs[2] = GetTextureSRV(mat.textures.metallic);   // t7
        srvs[3] = GetTextureSRV(mat.textures.ao);         // t8
        srvs[4] = GetTextureSRV(mat.textures.emissive);   // t9
        srvs[5] = GetTextureSRV(mat.textures.opacity);    // t10
        // slot t1 is albedo (bound separately by existing code paths in some places) but bind here too for safety.
        ID3D11ShaderResourceView* albedo = GetTextureSRV(mat.textures.albedo);
        m_ctx->PSSetShaderResources(1, 1, &albedo);
        m_ctx->PSSetShaderResources(5, 6, srvs);

        // Track basic material stats (per draw; cheap counters).
        if (materialId > 0) m_stats.pbrMaterialsActive++;
        // Missing texture diagnostics (only when a path was requested but resolved to 0/default unexpectedly is tracked at load time).
        // Fallback bindings are counted when a nonzero material expects a map but slot is absent.
        const auto missing = [&](int texId, uint32_t bit) {
            return ((mat.flags & bit) != 0) && (texId <= 0);
        };
        if (missing(mat.textures.normal, 1u<<0) || missing(mat.textures.roughness,1u<<1) || missing(mat.textures.metallic,1u<<2) ||
            missing(mat.textures.ao,1u<<3) || missing(mat.textures.emissive,1u<<4) || missing(mat.textures.opacity,1u<<5))
            m_stats.fallbackMaterialBindings++;
    }

    bool Renderer::HasMeshAsset(const std::string& path) const
    {
        const auto found = m_importedMeshes.find(path);
        return found != m_importedMeshes.end() &&
            found->second.sourceVertexBuffer.Get() != nullptr &&
            found->second.sourceIndexBuffer.Get() != nullptr;
    }

    uint32_t Renderer::ImportedMeshSourceTriangleCount(const std::string& path) const
    {
        const auto found = m_importedMeshes.find(path);
        return found != m_importedMeshes.end() ? found->second.sourceIndexCount / 3u : 0u;
    }

    bool Renderer::HasCLODMeshAsset(const std::string& path) const
    {
        const auto found = m_importedMeshes.find(path);
        return found != m_importedMeshes.end() && found->second.IsReady();
    }

    bool Renderer::LoadMeshAsset(const std::string& path, std::string& error,
        bool buildClodHierarchy)
    {
        m_failedMeshAssets.erase(path);
        if (path.empty())
        {
            error = "No mesh file was selected.";
            return false;
        }
        if (HasMeshAsset(path))
        {
            error.clear();
            return true;
        }

        std::error_code ec;
        const std::string extension = std::filesystem::path(path).extension().string();
        std::string lowerExtension = extension;
        std::transform(lowerExtension.begin(), lowerExtension.end(), lowerExtension.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (lowerExtension != ".obj")
        {
            error = "Only Wavefront OBJ meshes are supported currently.";
            return false;
        }
        if (!m_devInit || !m_dev)
        {
            error = "Renderer is not ready to upload a mesh.";
            return false;
        }
        if (!std::filesystem::is_regular_file(path, ec) || ec)
        {
            error = "Mesh file could not be found.";
            return false;
        }

        ImportedObjMesh imported;
        if (!LoadWavefrontObj(path, imported, error))
            return false;

        return UploadImportedMeshAsset(path, std::move(imported), error,
            buildClodHierarchy);
    }

    bool Renderer::UploadImportedMeshAsset(const std::string& path,
        ImportedObjMesh&& imported, std::string& error, bool buildClodHierarchy)
    {
        m_failedMeshAssets.erase(path);
        if (path.empty())
        {
            error = "No mesh file was selected.";
            return false;
        }
        if (HasMeshAsset(path))
        {
            error.clear();
            return true;
        }
        if (!m_devInit || !m_dev)
        {
            error = "Renderer is not ready to upload a mesh.";
            return false;
        }

        const size_t triCount = imported.indices.size() / 3;
        const bool buildClod = buildClodHierarchy && m_clodEnabled && triCount >= 10000; // skip tiny meshes; keep instancing/draw simplicity
        uint64_t sourceSize = 0;
        uint64_t sourceWriteTime = 0;
        {
            std::error_code ec;
            sourceSize = static_cast<uint64_t>(std::filesystem::file_size(path, ec));
            if (ec)
                sourceSize = 0;
            const auto writeTime = std::filesystem::last_write_time(path, ec);
            sourceWriteTime = ec ? 0 : static_cast<uint64_t>(writeTime.time_since_epoch().count());
        }
        // CPU prepare (persistent cache when buildClod) then GPU upload. Source
        // geometry is always retained; hierarchy failure degrades to source.
        PreparedImportedMesh prepared;
        std::string prepError;
        if (!BuildPreparedImportedMeshCPU(path, imported.vertices, imported.indices,
                true, buildClod, sourceSize, sourceWriteTime, prepared, prepError))
        {
            error = prepError.empty() ? "The OBJ mesh could not be uploaded to the GPU." : prepError;
            return false;
        }
        if (!UploadPreparedImportedMesh(path, std::move(prepared), error))
            return false;

        const bool hasCLOD = HasCLODMeshAsset(path);
        if (!buildClodHierarchy || !m_clodEnabled || hasCLOD)
            error.clear();
        else
            error = "Imported successfully, but this mesh could not form a CLOD hierarchy; it will render at full detail.";
        return true;
    }

    void Renderer::CreateShadowResources()
    {
        const UINT cascadeCount = 3;
        D3D11_TEXTURE2D_DESC smDesc = {};
        smDesc.Width = static_cast<UINT>(m_shadowSize);
        smDesc.Height = static_cast<UINT>(m_shadowSize);
        smDesc.MipLevels = 1;
        smDesc.ArraySize = cascadeCount;
        smDesc.Format = DXGI_FORMAT_R32_TYPELESS;
        smDesc.SampleDesc.Count = 1;
        smDesc.Usage = D3D11_USAGE_DEFAULT;
        smDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        smDesc.MiscFlags = 0;
        HRESULT hr = m_dev->CreateTexture2D(&smDesc, nullptr, &m_shadowMap);
        if (FAILED(hr) || !m_shadowMap)
        {
            m_lastError = "Failed to create the directional shadow map array.";
            DestroyShadowResources();
            return;
        }

        for (UINT i = 0; i < cascadeCount; ++i)
        {
            D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
            dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
            dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            dsvDesc.Texture2DArray.FirstArraySlice = i;
            dsvDesc.Texture2DArray.MipSlice = 0;
            dsvDesc.Texture2DArray.ArraySize = 1;

            hr = m_dev->CreateDepthStencilView(
                m_shadowMap.Get(),
                &dsvDesc,
                &m_shadowDSV[i]);

            if (FAILED(hr))
            {
                m_lastError = "Failed to create shadow depth view.";
                DestroyShadowResources();
                return;
            }
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Texture2DArray.FirstArraySlice = 0;
        srvDesc.Texture2DArray.MipLevels = 1;
        srvDesc.Texture2DArray.ArraySize = cascadeCount;
        hr = m_dev->CreateShaderResourceView(m_shadowMap.Get(), &srvDesc, &m_shadowSRV);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create the directional shadow shader view.";
            DestroyShadowResources();
            return;
        }

        D3D11_BUFFER_DESC cascadeDesc = {};
        cascadeDesc.ByteWidth = sizeof(ShadowCascadesCB);
        cascadeDesc.Usage = D3D11_USAGE_DEFAULT;
        cascadeDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        hr = m_dev->CreateBuffer(&cascadeDesc, nullptr, &m_shadowCascadeCB);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create shadow cascades constant buffer.";
            DestroyShadowResources();
        }
    }

    void Renderer::DestroyShadowResources()
    {
        m_shadowCascadeCB.Reset();
        m_shadowSRV.Reset();
        for (int i = 0; i < 3; ++i) m_shadowDSV[i].Reset();
        m_shadowMap.Reset();
    }

    bool Renderer::CreateHeightFieldTexture(const HeightField& hf)
    {
        m_heightSRV.Reset();
        m_heightMap.Reset();
        m_heightTileSRV.Reset();
        m_heightTileMap.Reset();
        m_texSize = 0;
        m_heightOverviewSize = 0;
        m_heightGpuTiles = {};
        m_stats.residentHeightGpuTiles = 0;

        const uint64_t expectedSamples = hf.chunks > 0 && hf.quads > 0
            ? static_cast<uint64_t>(hf.chunks) * static_cast<uint64_t>(hf.quads) + 1ull
            : 0ull;
        if (!m_dev || expectedSamples == 0 ||
            expectedSamples > static_cast<uint64_t>((std::numeric_limits<int>::max)()) ||
            hf.n != static_cast<int>(expectedSamples) || !std::isfinite(hf.cell) || hf.cell <= 0.0f ||
            !std::isfinite(hf.heightScale) || hf.heightScale <= 0.0f || !hf.HasSamples())
        {
            m_lastError = "Height field dimensions or sample data are invalid for a D3D11 texture";
            return false;
        }

        std::vector<uint16_t> heightSamples;
        std::string heightLoadError;
        int overviewSize = 0;
        if (!hf.CopyOverviewTo(kHeightGpuOverviewMaxDimension, overviewSize,
                heightSamples, &heightLoadError) || overviewSize <= 0 ||
            heightSamples.size() != static_cast<size_t>(overviewSize) * overviewSize)
        {
            m_lastError = "Could not load height-field fallback overview: " +
                (heightLoadError.empty() ? std::string("sample count does not match dimensions") : heightLoadError);
            return false;
        }

        D3D11_TEXTURE2D_DESC textureDesc = {};
        textureDesc.Width = static_cast<UINT>(overviewSize);
        textureDesc.Height = static_cast<UINT>(overviewSize);
        textureDesc.MipLevels = 1;
        textureDesc.ArraySize = 1;
        textureDesc.Format = DXGI_FORMAT_R16_UNORM;
        textureDesc.SampleDesc.Count = 1;
        textureDesc.Usage = D3D11_USAGE_DEFAULT;
        textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initialData = {};
        initialData.pSysMem = heightSamples.data();
        initialData.SysMemPitch = static_cast<UINT>(overviewSize * sizeof(uint16_t));

        ComPtr<ID3D11Texture2D> heightMap;
        HRESULT hr = m_dev->CreateTexture2D(&textureDesc, &initialData, &heightMap);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create height-field fallback overview: " + std::to_string(hr);
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc = {};
        viewDesc.Format = textureDesc.Format;
        viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        viewDesc.Texture2D.MostDetailedMip = 0;
        viewDesc.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> heightSrv;
        hr = m_dev->CreateShaderResourceView(heightMap.Get(), &viewDesc, &heightSrv);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create height-field fallback shader view: " + std::to_string(hr);
            return false;
        }

        D3D11_TEXTURE2D_DESC tileDesc = {};
        tileDesc.Width = WorldHeightBackingFile::kTileSize;
        tileDesc.Height = WorldHeightBackingFile::kTileSize;
        tileDesc.MipLevels = 1;
        tileDesc.ArraySize = static_cast<UINT>(m_heightGpuTiles.size());
        tileDesc.Format = DXGI_FORMAT_R16_UNORM;
        tileDesc.SampleDesc.Count = 1;
        tileDesc.Usage = D3D11_USAGE_DEFAULT;
        tileDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> heightTileMap;
        hr = m_dev->CreateTexture2D(&tileDesc, nullptr, &heightTileMap);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create GPU height-tile array: " + std::to_string(hr);
            return false;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC tileViewDesc = {};
        tileViewDesc.Format = tileDesc.Format;
        tileViewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        tileViewDesc.Texture2DArray.MostDetailedMip = 0;
        tileViewDesc.Texture2DArray.MipLevels = 1;
        tileViewDesc.Texture2DArray.FirstArraySlice = 0;
        tileViewDesc.Texture2DArray.ArraySize = tileDesc.ArraySize;
        ComPtr<ID3D11ShaderResourceView> heightTileSrv;
        hr = m_dev->CreateShaderResourceView(heightTileMap.Get(), &tileViewDesc, &heightTileSrv);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create GPU height-tile array view: " + std::to_string(hr);
            return false;
        }

        m_heightMap = std::move(heightMap);
        m_heightSRV = std::move(heightSrv);
        m_heightTileMap = std::move(heightTileMap);
        m_heightTileSRV = std::move(heightTileSrv);
        m_heightOverviewSize = overviewSize;
        m_texSize = static_cast<int>(expectedSamples);
        m_stats.heightGpuMemoryBytes = static_cast<uint64_t>(overviewSize) * overviewSize *
            sizeof(uint16_t) + kHeightGpuTileArrayBytes;
        m_stats.heightGpuMemoryBudgetBytes = kHeightGpuBudgetBytes;
        return true;
    }

    void Renderer::CreateTerrainBuffers()
    {
        if (!m_tg || !m_dev) return;

        // Create vertex buffer for terrain
        for (int lod = 0; lod < 4; ++lod)
        {
            if (m_tg->idx[lod].empty()) continue;

        }

        // Create a single vertex buffer for all LODs from m_tg->verts
        if (!m_tg->verts.empty())
        {
            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = (UINT)(m_tg->verts.size() * sizeof(float));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vbDesc.CPUAccessFlags = 0;
            vbDesc.MiscFlags = 0;
            vbDesc.StructureByteStride = 0;

            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = m_tg->verts.data();
            HRESULT hr = m_dev->CreateBuffer(&vbDesc, &initData, &m_terrainVB);
            if (FAILED(hr)) { m_lastError = "Failed to create terrain vertex buffer: " + std::to_string(hr); return; }
        }

        for (int lod = 0; lod < 4; ++lod)
        {
            if (m_tg->idx[lod].empty()) continue;

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(m_tg->idx[lod].size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibDesc.CPUAccessFlags = 0;
            ibDesc.MiscFlags = 0;
            ibDesc.StructureByteStride = 0;

            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = m_tg->idx[lod].data();
            HRESULT hr = m_dev->CreateBuffer(&ibDesc, &initData, &m_terrainIB[lod]);
            if (FAILED(hr)) { m_lastError = "Failed to create terrain index buffer for LOD " + std::to_string(lod) + ": " + std::to_string(hr); return; }
        }
    }

    bool Renderer::EnsureTerrainChunkInstanceCapacity(size_t requiredCount)
    {
        const uint64_t maxInstances = kTerrainChunkGpuBudgetBytes / sizeof(TerrainChunkInstance);
        if (!m_dev || requiredCount > maxInstances ||
            requiredCount > static_cast<size_t>((std::numeric_limits<UINT>::max)()) /
                sizeof(TerrainChunkInstance))
        {
            m_lastError = "Visible terrain chunk stream exceeds its 8 MiB GPU budget";
            return false;
        }
        if (requiredCount <= m_terrainChunkInstanceCapacity && m_terrainChunkInstanceVB)
            return true;

        size_t capacity = (std::max<size_t>)(256, m_terrainChunkInstanceCapacity);
        while (capacity < requiredCount)
        {
            if (capacity > static_cast<size_t>(maxInstances) / 2)
            {
                capacity = static_cast<size_t>(maxInstances);
                break;
            }
            capacity *= 2;
        }
        if (capacity > maxInstances || capacity == 0)
        {
            m_lastError = "Could not size the terrain chunk instance stream within budget";
            return false;
        }

        try
        {
            m_terrainChunkInstanceScratch.reserve(capacity);
        }
        catch (const std::bad_alloc&)
        {
            m_lastError = "Could not reserve CPU staging memory for visible terrain chunks";
            return false;
        }

        D3D11_BUFFER_DESC desc = {};
        desc.ByteWidth = static_cast<UINT>(capacity * sizeof(TerrainChunkInstance));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Buffer> buffer;
        const HRESULT hr = m_dev->CreateBuffer(&desc, nullptr, &buffer);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create terrain chunk instance stream: " + std::to_string(hr);
            return false;
        }
        m_terrainChunkInstanceVB = std::move(buffer);
        m_terrainChunkInstanceCapacity = static_cast<UINT>(capacity);
        m_stats.terrainChunkGpuBufferBytes = desc.ByteWidth;
        return true;
    }

    bool Renderer::CreateCLODMesh(
        int prim,
        const std::vector<float>& vertices,
        const std::vector<uint32_t>& indices)
    {
        if (prim < 0 || prim >= PRIM_COUNT)
            return false;
        return BuildCLODMesh(m_clodMeshes[prim], vertices, indices, false);
    }


    bool Renderer::BuildSourceMeshWithoutCLOD(CLODMesh& destination,
        const std::vector<float>& vertices,
        const std::vector<uint32_t>& indices)
    {
        destination = CLODMesh{};
        constexpr size_t kFloatsPerVertex = 11;
        if (!m_dev || vertices.empty() || vertices.size() % kFloatsPerVertex != 0 ||
            indices.empty() || indices.size() % 3 != 0 ||
            vertices.size() > (std::numeric_limits<UINT>::max)() / sizeof(float) ||
            indices.size() > (std::numeric_limits<UINT>::max)() / sizeof(uint32_t))
            return false;

        const size_t vertexCount = vertices.size() / kFloatsPerVertex;
        Vec3 boundsMin{}, boundsMax{};
        for (size_t i = 0; i < vertices.size(); ++i)
            if (!std::isfinite(vertices[i])) return false;
        for (size_t i = 0; i < indices.size(); ++i)
            if (static_cast<size_t>(indices[i]) >= vertexCount) return false;

        boundsMin = boundsMax = Vec3(vertices[0], vertices[1], vertices[2]);
        for (size_t i = 1; i < vertexCount; ++i)
        {
            const size_t base = i * kFloatsPerVertex;
            boundsMin.x = (std::min)(boundsMin.x, vertices[base + 0]);
            boundsMin.y = (std::min)(boundsMin.y, vertices[base + 1]);
            boundsMin.z = (std::min)(boundsMin.z, vertices[base + 2]);
            boundsMax.x = (std::max)(boundsMax.x, vertices[base + 0]);
            boundsMax.y = (std::max)(boundsMax.y, vertices[base + 1]);
            boundsMax.z = (std::max)(boundsMax.z, vertices[base + 2]);
        }

        CLODMesh sourceMesh;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(float));
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = vertices.data();
        if (FAILED(m_dev->CreateBuffer(&desc, &data, &sourceMesh.sourceVertexBuffer)))
            return false;

        desc = {};
        desc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint32_t));
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        data = {};
        data.pSysMem = indices.data();
        if (FAILED(m_dev->CreateBuffer(&desc, &data, &sourceMesh.sourceIndexBuffer)))
            return false;

        sourceMesh.sourceIndexCount = static_cast<UINT>(indices.size());
        sourceMesh.sourceTriangleCount = static_cast<uint32_t>(indices.size() / 3);
        sourceMesh.localBoundsMin = boundsMin;
        sourceMesh.localBoundsMax = boundsMax;
        sourceMesh.hasLocalBounds = true;
        destination = std::move(sourceMesh);
        return true;
    }

    // ========================================================================
    // Persistent CLOD hierarchy cache + prepared imported-mesh build.
    //
    // Cache identity: source path + file size + write time + FNV-1a content
    // hash of the raw input vertices/indices. Missing, corrupt, wrong-version,
    // changed-source, or structurally invalid caches (bad bounds, indices out
    // of range, non-finite geometric error -- all re-checked by
    // CLODHierarchyBuildResult::IsValid on load) are rejected and the hierarchy
    // is rebuilt safely. Unchanged meshes never rebuild their hierarchy.
    // The build is CPU-only; callers invoke it during preload, never per frame.
    // ========================================================================

    namespace
    {
        struct CLODCacheHeader
        {
            char magic[8] = {};        // "OBCLD001"
            uint32_t version = 1;
            uint32_t flags = 0;        // bit0: hasHierarchy
            uint64_t contentHash = 0;
            uint64_t sourceSize = 0;
            uint64_t sourceWriteTime = 0;
            uint64_t sourceFloatCount = 0;
            uint64_t sourceIndexCount = 0;
            uint64_t gpuFloatCount = 0;
            uint64_t gpuIndexCount = 0;
            uint64_t clusterCount = 0;
            uint64_t childCount = 0;
            uint32_t rootIndex = 0xFFFFFFFFu;
            uint32_t sourceTriangleCount = 0;
            uint32_t parentClusterCount = 0;
            float boundsMin[3] = {};
            float boundsMax[3] = {};
            uint32_t hasLocalBounds = 0;
            uint32_t reserved[3] = {};
        };
        static_assert(sizeof(CLODCacheHeader) % 8 == 0, "cache header alignment");
        static_assert(std::is_trivially_copyable_v<clod::MeshCluster>, "cluster POD blob");
        static_assert(std::is_trivially_copyable_v<CLODCacheHeader>, "cache header POD");

        inline uint64_t HashBytes64(uint64_t hash, const void* data, size_t bytes)
        {
            const uint8_t* p = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < bytes; ++i)
            {
                hash ^= p[i];
                hash *= 1099511628211ull;
            }
            return hash;
        }
    }

    uint64_t Renderer::CLODHashString64(const std::string& s)
    {
        uint64_t hash = 1469598103934665603ull;
        hash = HashBytes64(hash, s.data(), s.size());
        hash ^= static_cast<uint64_t>(s.size()) + 0x9e3779b97f4a7c15ull;
        hash *= 1099511628211ull;
        return hash;
    }

    std::string Renderer::CLODCachePathForSource(const std::string& sourcePath)
    {
        if (sourcePath.empty())
            return {};
        const std::filesystem::path src(sourcePath);
        std::ostringstream stream;
        stream << std::hex << std::setfill('0') << std::setw(16) << CLODHashString64(sourcePath);
        const std::string stem = src.stem().string();
        return (src.parent_path() / "CLODCache" / (stem + "." + stream.str() + ".clodbin")).string();
    }

    bool Renderer::SaveCLODCacheFile(const std::string& cachePath, const std::string& sourcePath,
        uint64_t sourceSize, uint64_t sourceWriteTime, const PreparedImportedMesh& prepared, std::string& reason)
    {
        (void)sourcePath;
        reason.clear();
        if (cachePath.empty() || !prepared.hasHierarchy || !prepared.hierarchy.IsValid())
        {
            reason = "nothing valid to cache";
            return false;
        }
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(cachePath).parent_path();
        if (!dir.empty())
            std::filesystem::create_directories(dir, ec);
        if (ec)
        {
            reason = "cache directory create failed";
            return false;
        }
        CLODCacheHeader header;
        std::memcpy(header.magic, "OBCLD001", 8);
        header.version = 1;
        header.flags = 1u;
        header.contentHash = prepared.sourceContentHash;
        header.sourceSize = sourceSize;
        header.sourceWriteTime = sourceWriteTime;
        header.sourceFloatCount = static_cast<uint64_t>(prepared.sourceVertices.size());
        header.sourceIndexCount = static_cast<uint64_t>(prepared.sourceIndices.size());
        header.gpuFloatCount = static_cast<uint64_t>(prepared.gpuHierarchyVertices.size());
        header.gpuIndexCount = static_cast<uint64_t>(prepared.gpuHierarchyIndices.size());
        header.clusterCount = static_cast<uint64_t>(prepared.hierarchy.hierarchy.clusters.size());
        header.childCount = static_cast<uint64_t>(prepared.hierarchy.hierarchy.children.size());
        header.rootIndex = prepared.hierarchy.hierarchy.rootIndex;
        header.sourceTriangleCount = prepared.hierarchy.sourceTriangleCount;
        header.parentClusterCount = prepared.hierarchy.parentClusterCount;
        header.boundsMin[0] = prepared.localBoundsMin.x;
        header.boundsMin[1] = prepared.localBoundsMin.y;
        header.boundsMin[2] = prepared.localBoundsMin.z;
        header.boundsMax[0] = prepared.localBoundsMax.x;
        header.boundsMax[1] = prepared.localBoundsMax.y;
        header.boundsMax[2] = prepared.localBoundsMax.z;
        header.hasLocalBounds = prepared.hasLocalBounds ? 1u : 0u;

        std::ofstream out(cachePath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            reason = "cache open failed";
            return false;
        }
        auto writePod = [&](const void* data, size_t bytes)
        {
            if (bytes > 0 && data)
                out.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
        };
        writePod(&header, sizeof(header));
        writePod(prepared.sourceVertices.data(), prepared.sourceVertices.size() * sizeof(float));
        writePod(prepared.sourceIndices.data(), prepared.sourceIndices.size() * sizeof(uint32_t));
        writePod(prepared.gpuHierarchyVertices.data(), prepared.gpuHierarchyVertices.size() * sizeof(float));
        writePod(prepared.gpuHierarchyIndices.data(), prepared.gpuHierarchyIndices.size() * sizeof(uint32_t));
        writePod(prepared.hierarchy.hierarchy.clusters.data(),
            prepared.hierarchy.hierarchy.clusters.size() * sizeof(clod::MeshCluster));
        writePod(prepared.hierarchy.hierarchy.children.data(),
            prepared.hierarchy.hierarchy.children.size() * sizeof(uint32_t));
        out.flush();
        if (!out)
        {
            reason = "cache write failed";
            return false;
        }
        return true;
    }

    bool Renderer::LoadCLODCacheFile(const std::string& cachePath, const std::string& sourcePath,
        uint64_t sourceSize, uint64_t sourceWriteTime, PreparedImportedMesh& out, std::string& reason)
    {
        (void)sourcePath;
        out = PreparedImportedMesh{};
        reason.clear();
        std::ifstream in(cachePath, std::ios::binary);
        if (!in)
        {
            reason = "cache missing";
            return false;
        }
        CLODCacheHeader header{};
        in.read(reinterpret_cast<char*>(&header), sizeof(header));
        if (!in)
        {
            reason = "cache header truncated";
            return false;
        }
        if (std::memcmp(header.magic, "OBCLD001", 8) != 0 || header.version != 1u)
        {
            reason = "cache version mismatch";
            return false;
        }
        if (sourceSize != 0 && header.sourceSize != sourceSize)
        {
            reason = "cache source size mismatch";
            return false;
        }
        if (sourceWriteTime != 0 && header.sourceWriteTime != sourceWriteTime)
        {
            reason = "cache source time mismatch";
            return false;
        }
        if ((header.flags & 1u) == 0u)
        {
            reason = "cache has no hierarchy";
            return false;
        }
        const uint64_t kMaxFloats = 1ull << 31;
        const uint64_t kMaxIndices = 1ull << 31;
        const uint64_t kMaxClusters = 1ull << 24;
        const uint64_t kMaxChildren = 1ull << 26;
        if (header.sourceFloatCount == 0 || header.gpuFloatCount == 0 ||
            header.sourceFloatCount > kMaxFloats || header.gpuFloatCount > kMaxFloats ||
            header.sourceIndexCount > kMaxIndices || header.gpuIndexCount > kMaxIndices ||
            header.clusterCount == 0 || header.clusterCount > kMaxClusters ||
            header.childCount > kMaxChildren ||
            header.sourceFloatCount % 11 != 0 || header.gpuFloatCount % 11 != 0 ||
            header.sourceIndexCount % 3 != 0 || header.gpuIndexCount % 3 != 0)
        {
            reason = "cache counts invalid";
            return false;
        }
        const uint64_t expectedBytes = sizeof(header) +
            header.sourceFloatCount * sizeof(float) + header.sourceIndexCount * sizeof(uint32_t) +
            header.gpuFloatCount * sizeof(float) + header.gpuIndexCount * sizeof(uint32_t) +
            header.clusterCount * sizeof(clod::MeshCluster) + header.childCount * sizeof(uint32_t);
        std::error_code ec;
        const uint64_t fileSize = std::filesystem::file_size(cachePath, ec);
        if (ec || fileSize != expectedBytes)
        {
            reason = "cache size mismatch";
            return false;
        }
        for (int axis = 0; axis < 3; ++axis)
        {
            if (!std::isfinite(header.boundsMin[axis]) || !std::isfinite(header.boundsMax[axis]))
            {
                reason = "cache bounds invalid";
                return false;
            }
        }

        PreparedImportedMesh result;
        result.hierarchyRequested = true;
        result.keepSourceGeometry = true;
        result.sourceContentHash = header.contentHash;
        result.sourceVertices.resize(static_cast<size_t>(header.sourceFloatCount));
        result.sourceIndices.resize(static_cast<size_t>(header.sourceIndexCount));
        result.gpuHierarchyVertices.resize(static_cast<size_t>(header.gpuFloatCount));
        result.gpuHierarchyIndices.resize(static_cast<size_t>(header.gpuIndexCount));
        std::vector<clod::MeshCluster> clusters(static_cast<size_t>(header.clusterCount));
        std::vector<uint32_t> children(static_cast<size_t>(header.childCount));
        auto readPod = [&](void* data, size_t bytes)
        {
            if (bytes > 0 && data)
                in.read(static_cast<char*>(data), static_cast<std::streamsize>(bytes));
        };
        readPod(result.sourceVertices.data(), result.sourceVertices.size() * sizeof(float));
        readPod(result.sourceIndices.data(), result.sourceIndices.size() * sizeof(uint32_t));
        readPod(result.gpuHierarchyVertices.data(), result.gpuHierarchyVertices.size() * sizeof(float));
        readPod(result.gpuHierarchyIndices.data(), result.gpuHierarchyIndices.size() * sizeof(uint32_t));
        readPod(clusters.data(), clusters.size() * sizeof(clod::MeshCluster));
        readPod(children.data(), children.size() * sizeof(uint32_t));
        if (!in)
        {
            reason = "cache body truncated";
            return false;
        }
        for (float f : result.sourceVertices)
        {
            if (!std::isfinite(f))
            {
                reason = "cache vertex data invalid";
                return false;
            }
        }
        for (float f : result.gpuHierarchyVertices)
        {
            if (!std::isfinite(f))
            {
                reason = "cache vertex data invalid";
                return false;
            }
        }

        const size_t sourceVertexCount = result.sourceVertices.size() / 11;
        const size_t gpuVertexCount = result.gpuHierarchyVertices.size() / 11;
        if (gpuVertexCount < sourceVertexCount)
        {
            reason = "cache vertex counts invalid";
            return false;
        }
        result.hierarchy.hierarchy.clusters = std::move(clusters);
        result.hierarchy.hierarchy.children = std::move(children);
        result.hierarchy.hierarchy.rootIndex = header.rootIndex;
        result.hierarchy.sourceTriangleCount = header.sourceTriangleCount;
        result.hierarchy.parentClusterCount = header.parentClusterCount;
        result.hierarchy.positions.resize(gpuVertexCount);
        for (size_t i = 0; i < sourceVertexCount; ++i)
        {
            result.hierarchy.positions[i] = {
                result.sourceVertices[i * 11 + 0], result.sourceVertices[i * 11 + 1], result.sourceVertices[i * 11 + 2] };
        }
        for (size_t i = sourceVertexCount; i < gpuVertexCount; ++i)
        {
            result.hierarchy.positions[i] = {
                result.gpuHierarchyVertices[i * 11 + 0], result.gpuHierarchyVertices[i * 11 + 1], result.gpuHierarchyVertices[i * 11 + 2] };
        }
        result.hierarchy.indices = result.gpuHierarchyIndices;
        if (!result.hierarchy.IsValid())
        {
            reason = "cache hierarchy invalid";
            return false;
        }
        result.hasHierarchy = true;
        result.hasLocalBounds = header.hasLocalBounds != 0;
        result.localBoundsMin = Vec3(header.boundsMin[0], header.boundsMin[1], header.boundsMin[2]);
        result.localBoundsMax = Vec3(header.boundsMax[0], header.boundsMax[1], header.boundsMax[2]);
        result.cacheHit = true;
        out = std::move(result);
        return true;
    }

    bool Renderer::BuildPreparedImportedMeshCPU(const std::string& sourcePath,
        const std::vector<float>& vertices, const std::vector<uint32_t>& indices,
        bool keepSourceGeometry, bool buildHierarchy, uint64_t sourceSize, uint64_t sourceWriteTime,
        PreparedImportedMesh& out, std::string& error)
    {
        out = PreparedImportedMesh{};
        out.hierarchyRequested = buildHierarchy;
        out.keepSourceGeometry = keepSourceGeometry;
        error.clear();
        if (vertices.empty() || vertices.size() % 11 != 0 ||
            indices.empty() || indices.size() % 3 != 0)
        {
            error = "invalid mesh arrays";
            return false;
        }
        uint64_t contentHash = 1469598103934665603ull;
        contentHash = HashBytes64(contentHash, vertices.data(), vertices.size() * sizeof(float));
        contentHash = HashBytes64(contentHash, indices.data(), indices.size() * sizeof(uint32_t));
        out.sourceContentHash = contentHash;

        const bool canCache = buildHierarchy && !sourcePath.empty() && sourceSize != 0;
        if (canCache)
        {
            const std::string cachePath = CLODCachePathForSource(sourcePath);
            std::string reason;
            PreparedImportedMesh cached;
            if (LoadCLODCacheFile(cachePath, sourcePath, sourceSize, sourceWriteTime, cached, reason) &&
                cached.sourceContentHash == contentHash &&
                !cached.sourceVertices.empty() && !cached.gpuHierarchyVertices.empty())
            {
                cached.cacheHit = true;
                cached.cacheStatus = "hit";
                out = std::move(cached);
                return true;
            }
            // Missing/corrupt/changed cache: rebuild below (safe fallback).
        }

        if (!buildHierarchy)
        {
            const size_t vertexCount = vertices.size() / 11;
            for (float f : vertices)
            {
                if (!std::isfinite(f))
                {
                    error = "non-finite vertex data";
                    return false;
                }
            }
            for (uint32_t index : indices)
            {
                if (static_cast<size_t>(index) >= vertexCount)
                {
                    error = "index out of range";
                    return false;
                }
            }
            out.sourceVertices = vertices;
            out.sourceIndices = indices;
            Vec3 bmin(vertices[0], vertices[1], vertices[2]);
            Vec3 bmax = bmin;
            for (size_t i = 1; i < vertexCount; ++i)
            {
                const size_t base = i * 11;
                bmin.x = (std::min)(bmin.x, vertices[base + 0]);
                bmin.y = (std::min)(bmin.y, vertices[base + 1]);
                bmin.z = (std::min)(bmin.z, vertices[base + 2]);
                bmax.x = (std::max)(bmax.x, vertices[base + 0]);
                bmax.y = (std::max)(bmax.y, vertices[base + 1]);
                bmax.z = (std::max)(bmax.z, vertices[base + 2]);
            }
            out.localBoundsMin = bmin;
            out.localBoundsMax = bmax;
            out.hasLocalBounds = true;
            return true;
        }

        // Fresh hierarchy build. Preprocessing mirrors BuildCLODMesh exactly.
        MeshProcessingSettings procSettings;
        procSettings.validate = true;
        procSettings.removeDegenerateTriangles = true;
        procSettings.deduplicateVertices = true;
        procSettings.optimizeVertexCache = true;
        procSettings.optimizeVertexFetch = true;
        procSettings.generateMissingNormals = true;
        procSettings.normalizeNormals = true;
        const MeshProcessingResult processed = PreprocessMesh(vertices, indices, procSettings);
        if (!processed.ok || processed.vertices.empty() || processed.indices.empty())
        {
            error = "mesh preprocessing failed";
            return false;
        }
        out.sourceVertices = processed.vertices;
        out.sourceIndices = processed.indices;
        out.processingStats = processed.stats;
        const size_t sourceVertexCount = processed.vertices.size() / 11;
        {
            Vec3 bmin(processed.vertices[0], processed.vertices[1], processed.vertices[2]);
            Vec3 bmax = bmin;
            for (size_t i = 1; i < sourceVertexCount; ++i)
            {
                const size_t base = i * 11;
                bmin.x = (std::min)(bmin.x, processed.vertices[base + 0]);
                bmin.y = (std::min)(bmin.y, processed.vertices[base + 1]);
                bmin.z = (std::min)(bmin.z, processed.vertices[base + 2]);
                bmax.x = (std::max)(bmax.x, processed.vertices[base + 0]);
                bmax.y = (std::max)(bmax.y, processed.vertices[base + 1]);
                bmax.z = (std::max)(bmax.z, processed.vertices[base + 2]);
            }
            out.localBoundsMin = bmin;
            out.localBoundsMax = bmax;
            out.hasLocalBounds = true;
        }

        std::vector<clod::Vec3> sourcePositions;
        sourcePositions.reserve(sourceVertexCount);
        for (size_t i = 0; i < sourceVertexCount; ++i)
        {
            sourcePositions.push_back({
                processed.vertices[i * 11 + 0], processed.vertices[i * 11 + 1], processed.vertices[i * 11 + 2] });
        }
        clod::CLODHierarchyBuildSettings settings;
        const uint32_t triCount = static_cast<uint32_t>(processed.indices.size() / 3);
        if (triCount <= 512) { settings.leaves.maxTrianglesPerCluster = 128; settings.leaves.minTrianglesPerCluster = 32; }
        else if (triCount <= 4096) { settings.leaves.maxTrianglesPerCluster = 96; settings.leaves.minTrianglesPerCluster = 24; }
        else { settings.leaves.maxTrianglesPerCluster = 64; settings.leaves.minTrianglesPerCluster = 16; }
        clod::CLODHierarchyBuildResult hierarchy;
        const clod::CLODHierarchyBuilder builder;
        if (!builder.Build(sourcePositions, processed.indices, settings, hierarchy) ||
            !hierarchy.IsValid() || hierarchy.parentClusterCount == 0 ||
            hierarchy.positions.size() < sourceVertexCount)
        {
            out.cacheStatus = "hierarchy build failed; source fallback";
            return true;
        }

        const uint64_t vertexFloatCount = static_cast<uint64_t>(hierarchy.positions.size()) * 11;
        if (vertexFloatCount > (std::numeric_limits<size_t>::max)() ||
            vertexFloatCount * sizeof(float) > (std::numeric_limits<UINT>::max)() ||
            static_cast<uint64_t>(hierarchy.indices.size()) * sizeof(uint32_t) > (std::numeric_limits<UINT>::max)())
        {
            out.cacheStatus = "hierarchy too large; source fallback";
            return true;
        }
        std::vector<float> gpuVertices(static_cast<size_t>(vertexFloatCount), 0.0f);
        for (size_t i = 0; i < sourceVertexCount; ++i)
            std::copy_n(processed.vertices.data() + i * 11, 11, gpuVertices.data() + i * 11);
        for (size_t i = sourceVertexCount; i < hierarchy.positions.size(); ++i)
        {
            const clod::Vec3& position = hierarchy.positions[i];
            const size_t vertexOffset = i * 11;
            gpuVertices[vertexOffset + 0] = position.x;
            gpuVertices[vertexOffset + 1] = position.y;
            gpuVertices[vertexOffset + 2] = position.z;
            gpuVertices[vertexOffset + 6] = 1.0f;
            gpuVertices[vertexOffset + 7] = 1.0f;
            gpuVertices[vertexOffset + 8] = 1.0f;
        }
        std::vector<clod::Vec3> parentNormals(hierarchy.positions.size());
        bool normalsOk = true;
        for (const clod::MeshCluster& cluster : hierarchy.hierarchy.clusters)
        {
            if (!cluster.HasChildren())
                continue;
            for (uint32_t i = 0; i < cluster.indexCount; i += 3)
            {
                const uint64_t ia = static_cast<uint64_t>(cluster.baseVertex) + hierarchy.indices[cluster.firstIndex + i + 0];
                const uint64_t ib = static_cast<uint64_t>(cluster.baseVertex) + hierarchy.indices[cluster.firstIndex + i + 1];
                const uint64_t ic = static_cast<uint64_t>(cluster.baseVertex) + hierarchy.indices[cluster.firstIndex + i + 2];
                if (ia >= hierarchy.positions.size() || ib >= hierarchy.positions.size() || ic >= hierarchy.positions.size())
                {
                    normalsOk = false;
                    break;
                }
                const clod::Vec3& a = hierarchy.positions[static_cast<size_t>(ia)];
                const clod::Vec3& b = hierarchy.positions[static_cast<size_t>(ib)];
                const clod::Vec3& c = hierarchy.positions[static_cast<size_t>(ic)];
                const clod::Vec3 ab = clod::Sub(b, a);
                const clod::Vec3 ac = clod::Sub(c, a);
                const clod::Vec3 normal = {
                    ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z, ab.x * ac.y - ab.y * ac.x };
                parentNormals[static_cast<size_t>(ia)] = clod::Add(parentNormals[static_cast<size_t>(ia)], normal);
                parentNormals[static_cast<size_t>(ib)] = clod::Add(parentNormals[static_cast<size_t>(ib)], normal);
                parentNormals[static_cast<size_t>(ic)] = clod::Add(parentNormals[static_cast<size_t>(ic)], normal);
            }
            if (!normalsOk)
                break;
        }
        if (!normalsOk)
        {
            out.cacheStatus = "parent normal build failed; source fallback";
            return true;
        }
        for (size_t i = sourceVertexCount; i < hierarchy.positions.size(); ++i)
        {
            const clod::Vec3& accumulated = parentNormals[i];
            const float length = clod::Length(accumulated);
            const clod::Vec3 normal = length > 1.0e-12f
                ? clod::Mul(accumulated, 1.0f / length) : clod::Vec3{ 0.0f, 1.0f, 0.0f };
            const size_t vertexOffset = i * 11;
            gpuVertices[vertexOffset + 3] = normal.x;
            gpuVertices[vertexOffset + 4] = normal.y;
            gpuVertices[vertexOffset + 5] = normal.z;
        }
        out.gpuHierarchyVertices = std::move(gpuVertices);
        out.gpuHierarchyIndices = hierarchy.indices;
        out.hierarchy = std::move(hierarchy);
        out.hasHierarchy = true;
        if (canCache)
        {
            std::string reason;
            out.cacheSaved = SaveCLODCacheFile(CLODCachePathForSource(sourcePath), sourcePath,
                sourceSize, sourceWriteTime, out, reason);
            if (!out.cacheSaved)
                out.cacheStatus = "cache save failed: " + reason;
        }
        return true;
    }

    void Renderer::ComputeCLODLevelCuts(const clod::ClusterHierarchy& hierarchy, CLODMesh& mesh)
    {
        mesh.levelCutClusters.clear();
        mesh.levelCutMaxError.clear();
        mesh.levelCutTriangles.clear();
        const uint32_t rootIndex = hierarchy.rootIndex;
        if (rootIndex == clod::MeshCluster::InvalidIndex() || rootIndex >= hierarchy.clusters.size())
            return;
        // Depth of every cluster (root = 0), iterative to avoid recursion limits.
        std::vector<uint32_t> depth(hierarchy.clusters.size(), 0);
        std::vector<uint32_t> stack;
        stack.push_back(rootIndex);
        uint32_t maxDepth = 0;
        while (!stack.empty())
        {
            const uint32_t node = stack.back();
            stack.pop_back();
            const clod::MeshCluster& cluster = hierarchy.clusters[node];
            maxDepth = (std::max)(maxDepth, depth[node]);
            if (!cluster.HasChildren())
                continue;
            for (uint32_t i = 0; i < cluster.childCount; ++i)
            {
                const uint32_t child = hierarchy.children[cluster.firstChild + i];
                if (child >= hierarchy.clusters.size())
                    return; // invalid hierarchy: leave cuts empty (per-object fallback)
                depth[child] = depth[node] + 1;
                stack.push_back(child);
            }
        }
        // Cut at depth L: internal nodes above L expand; nodes at L or leafless nodes
        // above L are included. Every cut partitions the full source triangle set.
        for (uint32_t level = 0; level <= maxDepth; ++level)
        {
            std::vector<uint32_t> cut;
            float maxError = 0.0f;
            uint64_t triangles = 0;
            std::vector<uint32_t> walk;
            walk.push_back(rootIndex);
            while (!walk.empty())
            {
                const uint32_t node = walk.back();
                walk.pop_back();
                const clod::MeshCluster& cluster = hierarchy.clusters[node];
                if (depth[node] == level || !cluster.HasChildren())
                {
                    cut.push_back(node);
                    maxError = (std::max)(maxError, cluster.geometricError);
                    triangles += cluster.indexCount / 3;
                }
                else
                {
                    for (uint32_t i = 0; i < cluster.childCount; ++i)
                        walk.push_back(hierarchy.children[cluster.firstChild + i]);
                }
            }
            if (cut.empty())
                return;
            mesh.levelCutClusters.push_back(std::move(cut));
            mesh.levelCutMaxError.push_back(maxError);
            mesh.levelCutTriangles.push_back(triangles);
        }
    }

    bool Renderer::UploadPreparedToCLODMesh(PreparedImportedMesh&& prepared,
        const std::string& sourcePath, CLODMesh& destination)
    {
        destination = CLODMesh{};
        if (!m_dev)
            return false;
        CLODMesh mesh;
        mesh.processingStats = prepared.processingStats;
        mesh.sourcePath = sourcePath;
        mesh.clodCacheHit = prepared.cacheHit;
        mesh.clodCacheSaved = prepared.cacheSaved;
        mesh.clodCacheStatus = prepared.cacheStatus;
        mesh.localBoundsMin = prepared.localBoundsMin;
        mesh.localBoundsMax = prepared.localBoundsMax;
        mesh.hasLocalBounds = prepared.hasLocalBounds;
        if (prepared.keepSourceGeometry &&
            !prepared.sourceVertices.empty() && !prepared.sourceIndices.empty())
        {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = static_cast<UINT>(prepared.sourceVertices.size() * sizeof(float));
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA data = {};
            data.pSysMem = prepared.sourceVertices.data();
            if (FAILED(m_dev->CreateBuffer(&desc, &data, &mesh.sourceVertexBuffer)))
                return false;
            desc = {};
            desc.ByteWidth = static_cast<UINT>(prepared.sourceIndices.size() * sizeof(uint32_t));
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            data = {};
            data.pSysMem = prepared.sourceIndices.data();
            if (FAILED(m_dev->CreateBuffer(&desc, &data, &mesh.sourceIndexBuffer)))
                return false;
            mesh.sourceIndexCount = static_cast<UINT>(prepared.sourceIndices.size());
            mesh.sourceTriangleCount = static_cast<uint32_t>(prepared.sourceIndices.size() / 3);
        }
        if (prepared.hasHierarchy &&
            !prepared.gpuHierarchyVertices.empty() && !prepared.gpuHierarchyIndices.empty())
        {
            // Parent-vertex UV repair: hierarchy parent vertices (index >= source
            // count) were built with uv=(0,0). At coarse cuts their large triangles
            // sample texel (0,0) - near-black on foliage atlases - so far trees
            // rendered as black specks. Assign each parent vertex the UV of a
            // nearby source vertex (coarse spatial hash, one representative per
            // cell; fallback = source-mean UV). Applied at upload so existing
            // on-disk CLOD caches benefit without invalidation.
            if (!prepared.sourceVertices.empty() && prepared.sourceVertices.size() % 11 == 0 &&
                prepared.gpuHierarchyVertices.size() % 11 == 0)
            {
                const size_t srcCount = prepared.sourceVertices.size() / 11;
                const size_t gpuCount = prepared.gpuHierarchyVertices.size() / 11;
                if (gpuCount > srcCount && srcCount > 0)
                {
                    double meanU = 0.0, meanV = 0.0;
                    Vec3 bmin(0.0f, 0.0f, 0.0f), bmax(0.0f, 0.0f, 0.0f);
                    for (size_t i = 0; i < srcCount; ++i)
                    {
                        const float* v = &prepared.sourceVertices[i * 11];
                        if (i == 0) { bmin = Vec3(v[0], v[1], v[2]); bmax = bmin; }
                        else
                        {
                            bmin.x = (std::min)(bmin.x, v[0]); bmin.y = (std::min)(bmin.y, v[1]); bmin.z = (std::min)(bmin.z, v[2]);
                            bmax.x = (std::max)(bmax.x, v[0]); bmax.y = (std::max)(bmax.y, v[1]); bmax.z = (std::max)(bmax.z, v[2]);
                        }
                        meanU += static_cast<double>(v[9]);
                        meanV += static_cast<double>(v[10]);
                    }
                    meanU /= static_cast<double>(srcCount);
                    meanV /= static_cast<double>(srcCount);
                    const double extent = (std::max)({ static_cast<double>(bmax.x - bmin.x),
                        static_cast<double>(bmax.y - bmin.y), static_cast<double>(bmax.z - bmin.z) });
                    const double cellSize = extent > 1.0e-9 ? std::clamp(extent / 64.0, 0.05, 2.0) : 1.0;
                    auto cellIndex = [&](double rel) -> int64_t
                    {
                        return static_cast<int64_t>(std::floor(rel / cellSize));
                    };
                    auto packKey = [](int64_t cx, int64_t cy, int64_t cz) -> int64_t
                    {
                        return ((cx & 0xFFFFFll) << 42) | ((cy & 0xFFFFFll) << 21) | (cz & 0xFFFFFll);
                    };
                    std::unordered_map<int64_t, uint32_t> repByCell;
                    repByCell.reserve(srcCount / 4 + 64);
                    for (size_t i = 0; i < srcCount; ++i)
                    {
                        const float* v = &prepared.sourceVertices[i * 11];
                        const int64_t key = packKey(
                            cellIndex(static_cast<double>(v[0]) - bmin.x),
                            cellIndex(static_cast<double>(v[1]) - bmin.y),
                            cellIndex(static_cast<double>(v[2]) - bmin.z));
                        repByCell.try_emplace(key, static_cast<uint32_t>(i));
                    }
                    for (size_t p = srcCount; p < gpuCount; ++p)
                    {
                        float* pv = &prepared.gpuHierarchyVertices[p * 11];
                        if (pv[9] != 0.0f || pv[10] != 0.0f)
                            continue; // builder already assigned a real UV
                        const double px = static_cast<double>(pv[0]) - bmin.x;
                        const double py = static_cast<double>(pv[1]) - bmin.y;
                        const double pz = static_cast<double>(pv[2]) - bmin.z;
                        const int64_t cx = cellIndex(px), cy = cellIndex(py), cz = cellIndex(pz);
                        double bestDist2 = (std::numeric_limits<double>::max)();
                        uint32_t bestIdx = 0;
                        bool found = false;
                        for (int64_t dz = -1; dz <= 1; ++dz)
                        for (int64_t dy = -1; dy <= 1; ++dy)
                        for (int64_t dx = -1; dx <= 1; ++dx)
                        {
                            const auto it = repByCell.find(packKey(cx + dx, cy + dy, cz + dz));
                            if (it == repByCell.end())
                                continue;
                            const float* sv = &prepared.sourceVertices[static_cast<size_t>(it->second) * 11];
                            const double ddx = static_cast<double>(sv[0]) - static_cast<double>(pv[0]);
                            const double ddy = static_cast<double>(sv[1]) - static_cast<double>(pv[1]);
                            const double ddz = static_cast<double>(sv[2]) - static_cast<double>(pv[2]);
                            const double dist2 = ddx * ddx + ddy * ddy + ddz * ddz;
                            if (dist2 < bestDist2)
                            {
                                bestDist2 = dist2;
                                bestIdx = it->second;
                                found = true;
                            }
                        }
                        if (found)
                        {
                            const float* sv = &prepared.sourceVertices[static_cast<size_t>(bestIdx) * 11];
                            pv[9] = sv[9];
                            pv[10] = sv[10];
                        }
                        else
                        {
                            pv[9] = static_cast<float>(meanU);
                            pv[10] = static_cast<float>(meanV);
                        }
                    }
                }
            }
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = static_cast<UINT>(prepared.gpuHierarchyVertices.size() * sizeof(float));
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA data = {};
            data.pSysMem = prepared.gpuHierarchyVertices.data();
            ComPtr<ID3D11Buffer> hierarchyVertexBuffer;
            ComPtr<ID3D11Buffer> hierarchyIndexBuffer;
            bool hierarchyOk = SUCCEEDED(m_dev->CreateBuffer(&desc, &data, &hierarchyVertexBuffer));
            if (hierarchyOk)
            {
                desc = {};
                desc.ByteWidth = static_cast<UINT>(prepared.gpuHierarchyIndices.size() * sizeof(uint32_t));
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
                data = {};
                data.pSysMem = prepared.gpuHierarchyIndices.data();
                hierarchyOk = SUCCEEDED(m_dev->CreateBuffer(&desc, &data, &hierarchyIndexBuffer));
            }
            if (hierarchyOk)
            {
                mesh.vertexBuffer = std::move(hierarchyVertexBuffer);
                mesh.indexBuffer = std::move(hierarchyIndexBuffer);
                mesh.hierarchy = std::move(prepared.hierarchy);
                ComputeCLODLevelCuts(mesh.hierarchy.hierarchy, mesh);
                mesh.hierarchyReady = mesh.IsReady();
                if (mesh.sourceTriangleCount == 0)
                    mesh.sourceTriangleCount = mesh.hierarchy.sourceTriangleCount;
            }
            // On hierarchy upload failure the source buffers (if any) remain the fallback.
        }
        const bool ok = mesh.IsReady() ||
            (prepared.keepSourceGeometry && mesh.sourceVertexBuffer && mesh.sourceIndexBuffer);
        destination = std::move(mesh);
        return ok;
    }

    bool Renderer::UploadPreparedImportedMesh(const std::string& path,
        PreparedImportedMesh&& prepared, std::string& error)
    {
        error.clear();
        if (path.empty())
        {
            error = "No mesh file was selected.";
            return false;
        }
        if (!m_devInit || !m_dev)
        {
            error = "Renderer is not ready to upload a mesh.";
            return false;
        }
        const bool cacheHit = prepared.cacheHit;
        const bool hasHierarchy = prepared.hasHierarchy;
        const bool hierarchyRequested = prepared.hierarchyRequested;
        CLODMesh mesh;
        if (!UploadPreparedToCLODMesh(std::move(prepared), path, mesh) ||
            !mesh.sourceVertexBuffer || !mesh.sourceIndexBuffer)
        {
            error = "The OBJ mesh could not be uploaded to the GPU.";
            return false;
        }
        ++m_stats.clodSourceMeshes;
        if (cacheHit)
            ++m_stats.clodHierarchiesFromCache;
        else if (hasHierarchy)
            ++m_stats.clodHierarchiesGenerated;
        else if (hierarchyRequested)
            ++m_stats.clodHierarchiesInvalid;
        m_importedMeshes.emplace(path, std::move(mesh));
        ++m_importedMeshEpoch; // invalidate spatial-grid fingerprints (new mesh bounds)
        return true;
    }

    bool Renderer::BuildCLODMesh(CLODMesh& destination,
        const std::vector<float>& vertices,
        const std::vector<uint32_t>& indices,
        bool keepSourceGeometry)
    {
        destination = CLODMesh{};
        if (!m_dev || vertices.empty() || vertices.size() % 11 != 0 ||
            indices.empty() || indices.size() % 3 != 0)
            return false;

        // Stage A (mesh processing): validate, sanitize, remove degenerate/invalid
        // triangles, deduplicate full-attribute vertices, optimize vertex cache and
        // fetch order, generate missing normals, and compute bounds/stats.
        // This runs before GPU upload and before CLOD hierarchy construction.
        MeshProcessingSettings procSettings;
        procSettings.validate = true;
        procSettings.removeDegenerateTriangles = true;
        procSettings.deduplicateVertices = true;
        procSettings.optimizeVertexCache = true;
        procSettings.optimizeVertexFetch = true;
        procSettings.generateMissingNormals = true;
        procSettings.normalizeNormals = true;
        const MeshProcessingResult processed = PreprocessMesh(vertices, indices, procSettings);
        if (!processed.ok || processed.vertices.empty() || processed.indices.empty())
            return false;
        if (processed.vertices.size() > (std::numeric_limits<UINT>::max)() / sizeof(float) ||
            processed.indices.size() > (std::numeric_limits<UINT>::max)() / sizeof(uint32_t))
            return false;

        const std::vector<float>& srcVertices = processed.vertices;
        const std::vector<uint32_t>& srcIndices = processed.indices;
        const size_t sourceVertexCount = srcVertices.size() / 11;

        CLODMesh gpuMesh;
        gpuMesh.processingStats = processed.stats;
        {
            bool hasB = false;
            Vec3 bmin(0,0,0), bmax(0,0,0);
            for (size_t vi = 0; vi < sourceVertexCount; ++vi)
            {
                const Vec3 p(srcVertices[vi * 11 + 0], srcVertices[vi * 11 + 1], srcVertices[vi * 11 + 2]);
                if (!hasB) { bmin = bmax = p; hasB = true; }
                else {
                    bmin.x = (std::min)(bmin.x, p.x); bmin.y = (std::min)(bmin.y, p.y); bmin.z = (std::min)(bmin.z, p.z);
                    bmax.x = (std::max)(bmax.x, p.x); bmax.y = (std::max)(bmax.y, p.y); bmax.z = (std::max)(bmax.z, p.z);
                }
            }
            if (hasB) { gpuMesh.localBoundsMin = bmin; gpuMesh.localBoundsMax = bmax; gpuMesh.hasLocalBounds = true; }
        }
        if (keepSourceGeometry)
        {
            D3D11_BUFFER_DESC sourceDesc = {};
            sourceDesc.ByteWidth = static_cast<UINT>(srcVertices.size() * sizeof(float));
            sourceDesc.Usage = D3D11_USAGE_DEFAULT;
            sourceDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA sourceData = {};
            sourceData.pSysMem = srcVertices.data();
            if (FAILED(m_dev->CreateBuffer(&sourceDesc, &sourceData,
                &gpuMesh.sourceVertexBuffer)))
                return false;

            sourceDesc = {};
            sourceDesc.ByteWidth = static_cast<UINT>(srcIndices.size() * sizeof(uint32_t));
            sourceDesc.Usage = D3D11_USAGE_DEFAULT;
            sourceDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            sourceData = {};
            sourceData.pSysMem = srcIndices.data();
            if (FAILED(m_dev->CreateBuffer(&sourceDesc, &sourceData,
                &gpuMesh.sourceIndexBuffer)))
                return false;
            gpuMesh.sourceIndexCount = static_cast<UINT>(srcIndices.size());
        }

        auto keepSourceFallback = [&]()
        {
            if (keepSourceGeometry)
                destination = std::move(gpuMesh);
            destination.hierarchyReady = destination.IsReady();
            return keepSourceGeometry && destination.sourceVertexBuffer &&
                destination.sourceIndexBuffer;
        };

        std::vector<clod::Vec3> sourcePositions;
        sourcePositions.reserve(sourceVertexCount);
        for (size_t i = 0; i < sourceVertexCount; ++i)
        {
            sourcePositions.push_back({
                srcVertices[i * 11 + 0],
                srcVertices[i * 11 + 1],
                srcVertices[i * 11 + 2] });
        }

        // Cluster size is measured by source triangle count (not a blind fixed choice):
        // keep clusters cull-friendly but avoid too many tiny draws for small meshes.
        clod::CLODHierarchyBuildSettings settings;
        const uint32_t triCount = static_cast<uint32_t>(srcIndices.size() / 3);
        if (triCount <= 512) { settings.leaves.maxTrianglesPerCluster = 128; settings.leaves.minTrianglesPerCluster = 32; }
        else if (triCount <= 4096) { settings.leaves.maxTrianglesPerCluster = 96; settings.leaves.minTrianglesPerCluster = 24; }
        else { settings.leaves.maxTrianglesPerCluster = 64; settings.leaves.minTrianglesPerCluster = 16; }
        clod::CLODHierarchyBuildResult hierarchy;
        const clod::CLODHierarchyBuilder builder;
        if (!builder.Build(sourcePositions, srcIndices, settings, hierarchy) ||
            !hierarchy.IsValid() || hierarchy.parentClusterCount == 0 ||
            hierarchy.positions.size() < sourceVertexCount)
        {
            return keepSourceFallback();
        }

        const uint64_t vertexFloatCount =
            static_cast<uint64_t>(hierarchy.positions.size()) * 11;
        const uint64_t vertexByteCount = vertexFloatCount * sizeof(float);
        const uint64_t indexByteCount =
            static_cast<uint64_t>(hierarchy.indices.size()) * sizeof(uint32_t);
        if (vertexFloatCount > (std::numeric_limits<size_t>::max)() ||
            vertexByteCount > (std::numeric_limits<UINT>::max)() ||
            indexByteCount > (std::numeric_limits<UINT>::max)())
        {
            return keepSourceFallback();
        }

        std::vector<float> gpuVertices(
            static_cast<size_t>(vertexFloatCount), 0.0f);
        for (size_t i = 0; i < sourceVertexCount; ++i)
        {
            std::copy_n(srcVertices.data() + i * 11, 11,
                gpuVertices.data() + i * 11);
        }
        for (size_t i = sourceVertexCount; i < hierarchy.positions.size(); ++i)
        {
            const clod::Vec3& position = hierarchy.positions[i];
            const size_t vertexOffset = i * 11;
            gpuVertices[vertexOffset + 0] = position.x;
            gpuVertices[vertexOffset + 1] = position.y;
            gpuVertices[vertexOffset + 2] = position.z;
            gpuVertices[vertexOffset + 6] = 1.0f;
            gpuVertices[vertexOffset + 7] = 1.0f;
            gpuVertices[vertexOffset + 8] = 1.0f;
        }

        std::vector<clod::Vec3> parentNormals(hierarchy.positions.size());
        for (const clod::MeshCluster& cluster : hierarchy.hierarchy.clusters)
        {
            if (!cluster.HasChildren())
                continue;

            for (uint32_t i = 0; i < cluster.indexCount; i += 3)
            {
                const uint64_t ia = static_cast<uint64_t>(cluster.baseVertex) +
                    hierarchy.indices[cluster.firstIndex + i + 0];
                const uint64_t ib = static_cast<uint64_t>(cluster.baseVertex) +
                    hierarchy.indices[cluster.firstIndex + i + 1];
                const uint64_t ic = static_cast<uint64_t>(cluster.baseVertex) +
                    hierarchy.indices[cluster.firstIndex + i + 2];
                if (ia >= hierarchy.positions.size() ||
                    ib >= hierarchy.positions.size() ||
                    ic >= hierarchy.positions.size())
                {
                    return keepSourceFallback();
                }

                const clod::Vec3& a = hierarchy.positions[static_cast<size_t>(ia)];
                const clod::Vec3& b = hierarchy.positions[static_cast<size_t>(ib)];
                const clod::Vec3& c = hierarchy.positions[static_cast<size_t>(ic)];
                const clod::Vec3 ab = clod::Sub(b, a);
                const clod::Vec3 ac = clod::Sub(c, a);
                const clod::Vec3 normal = {
                    ab.y * ac.z - ab.z * ac.y,
                    ab.z * ac.x - ab.x * ac.z,
                    ab.x * ac.y - ab.y * ac.x };

                parentNormals[static_cast<size_t>(ia)] = clod::Add(
                    parentNormals[static_cast<size_t>(ia)], normal);
                parentNormals[static_cast<size_t>(ib)] = clod::Add(
                    parentNormals[static_cast<size_t>(ib)], normal);
                parentNormals[static_cast<size_t>(ic)] = clod::Add(
                    parentNormals[static_cast<size_t>(ic)], normal);
            }
        }

        for (size_t i = sourceVertexCount; i < hierarchy.positions.size(); ++i)
        {
            const clod::Vec3& accumulated = parentNormals[i];
            const float length = clod::Length(accumulated);
            const clod::Vec3 normal = length > 1.0e-12f
                ? clod::Mul(accumulated, 1.0f / length)
                : clod::Vec3{ 0.0f, 1.0f, 0.0f };
            const size_t vertexOffset = i * 11;
            gpuVertices[vertexOffset + 3] = normal.x;
            gpuVertices[vertexOffset + 4] = normal.y;
            gpuVertices[vertexOffset + 5] = normal.z;
        }

        D3D11_BUFFER_DESC bufferDesc = {};
        bufferDesc.ByteWidth = static_cast<UINT>(vertexByteCount);
        bufferDesc.Usage = D3D11_USAGE_DEFAULT;
        bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA initialData = {};
        initialData.pSysMem = gpuVertices.data();
        if (FAILED(m_dev->CreateBuffer(&bufferDesc, &initialData,
            &gpuMesh.vertexBuffer)))
        {
            return keepSourceFallback();
        }

        bufferDesc = {};
        bufferDesc.ByteWidth = static_cast<UINT>(indexByteCount);
        bufferDesc.Usage = D3D11_USAGE_DEFAULT;
        bufferDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        initialData = {};
        initialData.pSysMem = hierarchy.indices.data();
        if (FAILED(m_dev->CreateBuffer(&bufferDesc, &initialData,
            &gpuMesh.indexBuffer)))
        {
            return keepSourceFallback();
        }

        gpuMesh.hierarchy = std::move(hierarchy);
        destination = std::move(gpuMesh);
        destination.hierarchyReady = destination.IsReady();
        return destination.hierarchyReady;
    }

    Renderer::CLODObjectSelectionState& Renderer::GetCLODSelectionState(uint64_t key)
    {
        auto& state = m_clodSelectionStates[key];
        state.lastUsedFrame = m_renderFrame;
        return state;
    }

    void Renderer::PruneCLODSelectionStates(uint64_t frameIndex)
    {
        // Bound memory: drop states not used for a while (object deleted/replaced).
        // Keep a generous window so transient culling does not thrash state.
        constexpr uint64_t kMaxAgeFrames = 240;
        if (m_clodSelectionStates.empty()) return;
        m_clodSelectionPruneScratch.clear();
        m_clodSelectionPruneScratch.reserve(m_clodSelectionStates.size());
        for (const auto& kv : m_clodSelectionStates)
        {
            const uint64_t age = (frameIndex >= kv.second.lastUsedFrame)
                ? (frameIndex - kv.second.lastUsedFrame) : 0;
            if (age > kMaxAgeFrames)
                m_clodSelectionPruneScratch.push_back(kv.first);
        }
        for (uint64_t key : m_clodSelectionPruneScratch)
            m_clodSelectionStates.erase(key);
    }

    size_t Renderer::ApproxCLODSelectionStateBytes() const
    {
        size_t bytes = 0;
        bytes += m_clodSelectionStates.size() * (sizeof(uint64_t) + sizeof(CLODObjectSelectionState) + 32);
        for (const auto& kv : m_clodSelectionStates)
            bytes += kv.second.ApproxBytes();
        return bytes;
    }

    void Renderer::ResetCLODFrameStats()
    {
        m_stats.clodObjectsConsidered = 0;
        m_stats.clodObjectsRendered = 0;
        m_stats.clodObjectsFallback = 0;
        m_stats.clodVisibleClusters = 0;
        m_stats.clodFrustumCulledClusters = 0;
        m_stats.clodVisitedNodes = 0;
        m_stats.clodRefinedNodes = 0;
        m_stats.clodTransitionNodes = 0;
        m_stats.clodInvalidSelections = 0;
        m_stats.clodSelectedLodLevels = 0;
        m_stats.clodSelectionCpuMs = 0.0f;
        m_stats.clodMaxScreenSpaceError = 0.0f;
        m_stats.clodRenderedTriangles = 0;
        m_stats.clodTrianglesAvoided = 0;
        m_stats.clodInstancedObjects = 0;
        m_stats.clodEnabled = m_clodEnabled;
        m_stats.clodInstancedRootEnabled = m_clodInstancedRootEnabled;
        m_stats.shadowLodEnabled = m_shadowLodEnabled;
        for (int cascadeIndex = 0; cascadeIndex < 3; ++cascadeIndex)
        {
            m_stats.shadowCasters[cascadeIndex] = 0;
            m_stats.shadowDraws[cascadeIndex] = 0;
            m_stats.shadowBatches[cascadeIndex] = 0;
            m_stats.shadowCulledFrustum[cascadeIndex] = 0;
            m_stats.shadowCulledTiny[cascadeIndex] = 0;
            m_stats.shadowTriangles[cascadeIndex] = 0;
        }
        m_stats.shadowLodRootDraws = 0;
        m_clodFrameLodLevelsScratch.clear();
        // Per-frame texture/material counters (rolling per rendered frame).
        m_stats.textureBytesUploadedThisFrame = 0;
        m_stats.textureEvictionsThisFrame = 0;
        m_stats.texturesRequestedThisFrame = 0;
        m_stats.texturesDecodedThisFrame = 0;
        m_stats.texturesUploadedThisFrame = 0;
        m_stats.textureUploadsSkippedByBudget = 0;
        m_stats.textureLoadsSkippedBySizeLimit = 0;
        m_stats.textureMipLoadsSkippedByDimension = 0;
        m_stats.pbrMaterialsActive = 0;
        m_stats.fallbackMaterialBindings = 0;
        m_stats.unsupportedPbrTexturePathDraws = 0;
        m_stats.textureVisibleRequestedBytesThisFrame = 0;
        m_stats.textureVisibleResidentBytesThisFrame = 0;
        m_stats.textureVisibleTexturesThisFrame = 0;
        m_stats.textureUniqueMaterialsVisibleThisFrame = 0;
        m_stats.textureMipUpgradeRequestsThisFrame = 0;
        m_stats.textureMipUpgradesDeferredBudget = 0;
        m_stats.textureMipUpgradesDeferredMemory = 0;
        m_stats.textureResidentMipUpgradesThisFrame = 0;
        m_stats.textureResidentMipDowngradesThisFrame = 0;
        // missingMaterialTextures accumulates per frame as a signal; reset here.
        m_stats.missingMaterialTextures = 0;
        m_stats.materialTableCount = static_cast<uint32_t>(m_materials.size());
        m_textureUploadBytesThisFrame = 0;
        // Refresh decoded/pending bytes snapshot (worker may have queued results since last frame).
        {
            std::lock_guard<std::mutex> lock(m_textureQueueMutex);
            m_texturePendingUploadBytes = 0;
            uint64_t decodedPendingBytes = 0;
            for (const auto& c : m_textureCompleted)
            {
                m_texturePendingUploadBytes += c.byteEstimate;
                decodedPendingBytes += c.decodedBytes ? c.decodedBytes : c.byteEstimate;
            }
            // Keep a live snapshot of pending decoded bytes; RefreshTextureBudgetStats() recomputes
            // retained+pending actual decoded CPU bytes.
            m_textureDecodedCpuBytes = decodedPendingBytes;
        }
        RefreshTextureBudgetStats();
    }

    void Renderer::SceneGridAbsCenter(const SceneObject& obj, int mode, double outAbs[3])
    {
        if (mode == 1 && obj.hasWorldPosition)
        {
            const Vec3d a = obj.worldPosition.ToAbsoluteApproximate();
            outAbs[0] = a.x; outAbs[1] = a.y; outAbs[2] = a.z;
        }
        else
        {
            // Legacy baked translation (also the TryFromAbsolute input the
            // rebasing path uses for objects without hasWorldPosition).
            outAbs[0] = static_cast<double>(obj.world.m[3][0]);
            outAbs[1] = static_cast<double>(obj.world.m[3][1]);
            outAbs[2] = static_cast<double>(obj.world.m[3][2]);
        }
    }

    uint64_t Renderer::SceneGridWeakPathHash(const std::string& path)
    {
        // Cheap fingerprint sample (length + a few positions), not a hash-table
        // key: only used to detect mesh reassignments between frames. Any doubt
        // rebuilds the grid; objects are never dropped on a hash match alone
        // beyond the conservative cell superset test.
        uint64_t h = 1469598103934665603ull ^ (static_cast<uint64_t>(path.size()) + 0x9e3779b97f4a7c15ull);
        const size_t n = path.size();
        auto mix = [&](size_t idx)
        {
            h ^= static_cast<uint64_t>(static_cast<unsigned char>(path[idx]));
            h *= 1099511628211ull;
        };
        if (n > 0)
        {
            mix(0);
            if (n > 1) mix(1);
            mix(n / 2);
            mix(n - 1);
            if (n > 2) mix(n - 2);
        }
        return h;
    }

    int Renderer::ComputeSceneGridObjectAABB(const SceneObject& obj, int mode,
        const double absCenter[3], Vec3& outMin, Vec3& outMax, bool applyMargin)
    {
        if (!std::isfinite(absCenter[0]) || !std::isfinite(absCenter[1]) || !std::isfinite(absCenter[2]))
            return 3;
        Vec3 localMin(-0.5f, -0.5f, -0.5f), localMax(0.5f, 0.5f, 0.5f);
        if (!obj.meshAssetPath.empty())
        {
            auto found = m_importedMeshes.find(obj.meshAssetPath);
            if (found == m_importedMeshes.end())
                return 1; // caller puts the object on the always-test overflow list
            const CLODMesh& mesh = found->second;
            if (mesh.hierarchy.hierarchy.rootIndex != clod::MeshCluster::InvalidIndex() &&
                mesh.hierarchy.hierarchy.rootIndex < mesh.hierarchy.hierarchy.clusters.size())
            {
                const auto& b = mesh.hierarchy.hierarchy.clusters[mesh.hierarchy.hierarchy.rootIndex].bounds;
                localMin = Vec3(b.min.x, b.min.y, b.min.z);
                localMax = Vec3(b.max.x, b.max.y, b.max.z);
            }
            else if (mesh.hasLocalBounds)
            {
                localMin = mesh.localBoundsMin;
                localMax = mesh.localBoundsMax;
            }
            else
            {
                return 2; // unknown bounds: overflow (always tested), never culled by grid
            }
        }
        else
        {
            // Primitive bounds mirror BuildImportedInstanceForObject.
            switch (obj.meshIndex)
            {
            case PRIM_SPHERE: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
            case PRIM_PLANE:  localMin = Vec3(-0.5f,-0.01f,-0.5f); localMax = Vec3(0.5f,0.01f,0.5f); break;
            case PRIM_CAPSULE: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
            case PRIM_CYLINDER: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
            default: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
            }
        }
        Mat4 m = obj.world;
        if (mode == 1)
        {
            m.m[3][0] = static_cast<float>(absCenter[0]);
            m.m[3][1] = static_cast<float>(absCenter[1]);
            m.m[3][2] = static_cast<float>(absCenter[2]);
        }
        Renderer_TransformAABB(m, localMin, localMax, outMin, outMax);
        if (applyMargin)
        {
            // Pad so the grid AABB is a strict superset of every per-path cull
            // AABB for this object: mode 1 must cover float(absCenter) vs
            // float(absCenter - camAbs) ulp differences; mode 0 must cover
            // root-bounds vs local-bounds float differences between the
            // instancing and shadow cull paths. (GPU-cull bounds pass false:
            // they must replicate the CPU cull AABB exactly.)
            const double aMax = (std::max)({ std::fabs(absCenter[0]), std::fabs(absCenter[1]), std::fabs(absCenter[2]) });
            const float margin = static_cast<float>((mode == 1 ? 1.0 : 0.01) + aMax * 1e-6);
            outMin.x -= margin; outMin.y -= margin; outMin.z -= margin;
            outMax.x += margin; outMax.y += margin; outMax.z += margin;
        }
        // Absurd coordinates fall back to always-test rather than overflowing cell indices.
        const bool sane = std::isfinite(outMin.x) && std::isfinite(outMin.y) && std::isfinite(outMin.z) &&
            std::isfinite(outMax.x) && std::isfinite(outMax.y) && std::isfinite(outMax.z) &&
            std::fabs(outMin.x) < 1.0e9 && std::fabs(outMax.x) < 1.0e9 &&
            std::fabs(outMin.z) < 1.0e9 && std::fabs(outMax.z) < 1.0e9;
        return sane ? 0 : 3;
    }

    bool Renderer::EnsureSceneGrid(const SceneObject* objects, int count, int mode)
    {
        if (!objects || count <= 0 || (mode != 0 && mode != 1))
            return false;
        // Per-frame memo: prepass + shadow pass both ensure the grid in the same
        // Render call with the same source data; the O(n) fingerprint runs once.
        // NOTE: the source pointer may differ between frames (editor rebuilds its
        // objs[] vector each frame, so objs.data() changes). Do NOT reject on
        // pointer identity alone — compare actual object data instead.
        if (m_sceneGridFpFrame == m_renderFrame && m_sceneGridCount == count &&
            m_sceneGridMode == mode && m_sceneGridMeshEpoch == m_importedMeshEpoch &&
            m_sceneGridWorldSnap.size() == static_cast<size_t>(count) * 16)
            return true;
        const size_t n = static_cast<size_t>(count);
        auto fingerprintOk = [&]() -> bool
        {
            if (m_sceneGridCount != count || m_sceneGridMode != mode)
                return false;
            if (m_sceneGridMeshEpoch != m_importedMeshEpoch)
                return false; // meshes loaded since build (async preload): bounds now known
            if (m_sceneGridWorldSnap.size() != n * 16 || m_sceneGridAbsSnap.size() != n * 3 ||
                m_sceneGridMeshSnap.size() != n || m_sceneGridPathSnap.size() != n)
                return false;
            for (size_t i = 0; i < n; ++i)
            {
                const SceneObject& o = objects[i];
                if (std::memcmp(&o.world, &m_sceneGridWorldSnap[i * 16], sizeof(Mat4)) != 0)
                    return false;
                if (o.meshIndex != m_sceneGridMeshSnap[i])
                    return false;
                if (SceneGridWeakPathHash(o.meshAssetPath) != m_sceneGridPathSnap[i])
                    return false;
                double ac[3];
                SceneGridAbsCenter(o, mode, ac);
                if (!std::isfinite(ac[0]) || !std::isfinite(ac[1]) || !std::isfinite(ac[2]))
                    return false;
                if (std::memcmp(ac, &m_sceneGridAbsSnap[i * 3], sizeof(ac)) != 0)
                    return false;
            }
            return true;
        };
        if (fingerprintOk())
        {
            m_sceneGridSource = objects; // track the (possibly new) source pointer
            m_sceneGridFpFrame = m_renderFrame;
            return true;
        }

        // (Re)build: bucket object indices into overlapped 64m XZ cells.
        m_sceneGridOvNoMesh = m_sceneGridOvNoBounds = m_sceneGridOvSpan = m_sceneGridOvBadAabb = 0;
        m_sceneGridCells.clear();
        m_sceneGridEntries.clear();
        m_sceneGridOverflow.clear();
        m_sceneGridWorldSnap.resize(n * 16);
        m_sceneGridAbsSnap.resize(n * 3);
        m_sceneGridMeshSnap.resize(n);
        m_sceneGridPathSnap.resize(n);
        m_objectMeshCache.assign(n, nullptr);
        std::unordered_map<int64_t, std::vector<uint32_t>> buckets;
        buckets.reserve(n * 2 + 64);
        double minY = (std::numeric_limits<double>::max)();
        double maxY = (std::numeric_limits<double>::lowest)();
        constexpr double kCell = 64.0;
        for (size_t i = 0; i < n; ++i)
        {
            const SceneObject& o = objects[i];
            std::memcpy(&m_sceneGridWorldSnap[i * 16], &o.world, sizeof(Mat4));
            m_sceneGridMeshSnap[i] = o.meshIndex;
            m_sceneGridPathSnap[i] = SceneGridWeakPathHash(o.meshAssetPath);
            double ac[3];
            SceneGridAbsCenter(o, mode, ac);
            std::memcpy(&m_sceneGridAbsSnap[i * 3], ac, sizeof(ac));
            if (!o.meshAssetPath.empty())
            {
                auto mit = m_importedMeshes.find(o.meshAssetPath);
                if (mit != m_importedMeshes.end())
                    m_objectMeshCache[i] = &mit->second;
            }
            Vec3 mn, mx;
            const int aabbCode = ComputeSceneGridObjectAABB(o, mode, ac, mn, mx);
            if (aabbCode != 0)
            {
                if (aabbCode == 1) ++m_sceneGridOvNoMesh;
                else if (aabbCode == 2) ++m_sceneGridOvNoBounds;
                else ++m_sceneGridOvBadAabb;
                m_sceneGridOverflow.push_back(static_cast<uint32_t>(i));
                continue;
            }
            minY = (std::min)(minY, static_cast<double>(mn.y));
            maxY = (std::max)(maxY, static_cast<double>(mx.y));
            const int64_t cx0 = static_cast<int64_t>(std::floor(static_cast<double>(mn.x) / kCell));
            const int64_t cx1 = static_cast<int64_t>(std::floor(static_cast<double>(mx.x) / kCell));
            const int64_t cz0 = static_cast<int64_t>(std::floor(static_cast<double>(mn.z) / kCell));
            const int64_t cz1 = static_cast<int64_t>(std::floor(static_cast<double>(mx.z) / kCell));
            const int64_t spanX = cx1 - cx0 + 1;
            const int64_t spanZ = cz1 - cz0 + 1;
            if (spanX <= 0 || spanZ <= 0 || spanX * spanZ > 64)
            {
                ++m_sceneGridOvSpan;
                m_sceneGridOverflow.push_back(static_cast<uint32_t>(i));
                continue;
            }
            for (int64_t cz = cz0; cz <= cz1; ++cz)
                for (int64_t cx = cx0; cx <= cx1; ++cx)
                {
                    const int64_t key = (static_cast<int64_t>(static_cast<uint32_t>(cx)) << 32) |
                        static_cast<int64_t>(static_cast<uint32_t>(cz));
                    buckets[key].push_back(static_cast<uint32_t>(i));
                }
        }
        if (minY > maxY) { minY = 0.0; maxY = 0.0; }
        m_sceneGridMinY = minY;
        m_sceneGridMaxY = maxY;
        m_sceneGridCells.reserve(buckets.size());
        size_t totalEntries = 0;
        for (const auto& kv : buckets)
            totalEntries += kv.second.size();
        m_sceneGridEntries.reserve(totalEntries);
        for (auto& kv : buckets)
        {
            SceneGridCell cell;
            cell.cx = static_cast<int32_t>(static_cast<uint32_t>(kv.first >> 32));
            cell.cz = static_cast<int32_t>(static_cast<uint32_t>(kv.first & 0xffffffffll));
            cell.begin = static_cast<uint32_t>(m_sceneGridEntries.size());
            cell.count = static_cast<uint32_t>(kv.second.size());
            m_sceneGridEntries.insert(m_sceneGridEntries.end(), kv.second.begin(), kv.second.end());
            m_sceneGridCells.push_back(cell);
        }
        m_sceneGridVisit.assign(n, 0);
        m_sceneGridVisitFrame = 0;
        m_sceneGridSource = objects;
        m_sceneGridCount = count;
        m_sceneGridMode = mode;
        m_sceneGridMeshEpoch = m_importedMeshEpoch;
        m_sceneGridFpFrame = m_renderFrame;
        ++m_sceneGridRebuildCount;
        return true;
    }

    std::vector<int> Renderer::QuerySceneGrid(const Frustum& frustum, const Vec3& camPos,
        double offsetX, double offsetY, double offsetZ, float maxDistOverride, bool writeStats)
    {
        std::vector<int> out;
        out.reserve(1024);
        uint32_t cellsVisible = 0;
        if (m_sceneGridCount <= 0)
            return out;
        if (m_sceneGridVisit.size() != static_cast<size_t>(m_sceneGridCount))
            m_sceneGridVisit.assign(static_cast<size_t>(m_sceneGridCount), 0);
        ++m_sceneGridVisitFrame;
        if (m_sceneGridVisitFrame == 0)
        {
            std::fill(m_sceneGridVisit.begin(), m_sceneGridVisit.end(), 0u);
            m_sceneGridVisitFrame = 1;
        }
        const uint32_t stamp = m_sceneGridVisitFrame;
        constexpr double kCell = 64.0;
        const float cellY0 = static_cast<float>(m_sceneGridMinY + offsetY);
        const float cellY1 = static_cast<float>(m_sceneGridMaxY + offsetY);
        const float maxD = maxDistOverride >= 0.0f ? maxDistOverride : m_importedInstanceMaxDistance;
        for (const SceneGridCell& cell : m_sceneGridCells)
        {
            const Vec3 mn(static_cast<float>(static_cast<double>(cell.cx) * kCell + offsetX), cellY0,
                static_cast<float>(static_cast<double>(cell.cz) * kCell + offsetZ));
            const Vec3 mx(static_cast<float>(static_cast<double>(cell.cx + 1) * kCell + offsetX), cellY1,
                static_cast<float>(static_cast<double>(cell.cz + 1) * kCell + offsetZ));
            bool vis = true;
            for (int p = 0; p < 6; ++p)
            {
                const Plane& pl = frustum.p[p];
                const Vec3 pv(
                    (pl.a >= 0.0f) ? mx.x : mn.x,
                    (pl.b >= 0.0f) ? mx.y : mn.y,
                    (pl.c >= 0.0f) ? mx.z : mn.z);
                if (pl.a * pv.x + pl.b * pv.y + pl.c * pv.z + pl.d < 0.0f) { vis = false; break; }
            }
            if (!vis)
                continue;
            ++cellsVisible;
            if (maxD > 0.0f)
            {
                // Closest point of the cell AABB to the camera: beyond maxD means
                // every point of the cell (incl. any object center) is distance-
                // culled by the existing per-object test anyway.
                const float qx = (std::clamp)(camPos.x, mn.x, mx.x);
                const float qy = (std::clamp)(camPos.y, mn.y, mx.y);
                const float qz = (std::clamp)(camPos.z, mn.z, mx.z);
                const float dx = qx - camPos.x, dy = qy - camPos.y, dz = qz - camPos.z;
                if (dx * dx + dy * dy + dz * dz > maxD * maxD)
                    continue;
            }
            for (uint32_t e = 0; e < cell.count; ++e)
            {
                const uint32_t idx = m_sceneGridEntries[cell.begin + e];
                if (idx < m_sceneGridVisit.size() && m_sceneGridVisit[idx] != stamp)
                {
                    m_sceneGridVisit[idx] = stamp;
                    out.push_back(static_cast<int>(idx));
                }
            }
        }
        for (const uint32_t idx : m_sceneGridOverflow)
        {
            if (idx < m_sceneGridVisit.size() && m_sceneGridVisit[idx] != stamp)
            {
                m_sceneGridVisit[idx] = stamp;
                out.push_back(static_cast<int>(idx));
            }
        }
        std::sort(out.begin(), out.end());
        if (writeStats)
        {
            m_stats.sceneGridCellsTotal = static_cast<uint32_t>(m_sceneGridCells.size());
            m_stats.sceneGridCellsVisible = cellsVisible;
            m_stats.sceneGridCandidates = static_cast<uint32_t>(out.size());
            m_stats.sceneGridRebuilds = m_sceneGridRebuildCount;
            m_stats.sceneGridOverflow = static_cast<uint32_t>(m_sceneGridOverflow.size());
            m_stats.sceneGridEntries = static_cast<uint32_t>(m_sceneGridEntries.size());
            m_stats.sceneGridOvNoMesh = m_sceneGridOvNoMesh;
            m_stats.sceneGridOvNoBounds = m_sceneGridOvNoBounds;
            m_stats.sceneGridOvSpan = m_sceneGridOvSpan;
            m_stats.sceneGridOvBadAabb = m_sceneGridOvBadAabb;
        }
        return out;
    }

    bool Renderer::EnsureGpuCullResources(int sourceCount)
    {
        if (m_gpuCullResourcesReady)
            return true;
        auto makeRawUav = [&](UINT byteWidth, UINT numElements, UINT bindFlags, UINT miscFlags,
            ComPtr<ID3D11Buffer>& outBuf, ComPtr<ID3D11UnorderedAccessView>& outUav) -> bool
        {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = byteWidth;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = bindFlags;
            desc.MiscFlags = miscFlags;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &outBuf)))
                return false;
            D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
            uavDesc.Format = DXGI_FORMAT_R32_UINT;
            uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uavDesc.Buffer.FirstElement = 0;
            uavDesc.Buffer.NumElements = numElements;
            return SUCCEEDED(m_dev->CreateUnorderedAccessView(outBuf.Get(), &uavDesc, &outUav));
        };
        // Slot counters/offsets/cursors: 1024 uints (256 slots x 3 views).
        if (!makeRawUav(1024 * sizeof(uint32_t), 1024, D3D11_BIND_UNORDERED_ACCESS, 0,
                m_gpuCullCountsBuf, m_gpuCullCountsUAV))
            return false;
        // Append output (raw uints, later bound as instance vertex buffer).
        m_gpuCullOutCapacity = 16384;
        if (!makeRawUav(m_gpuCullOutCapacity * sizeof(ImportedInstanceGPU),
                m_gpuCullOutCapacity * (sizeof(ImportedInstanceGPU) / sizeof(uint32_t)),
                D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VERTEX_BUFFER, 0,
                m_gpuCullOutBuf, m_gpuCullOutUAV))
            return false;
        // Indirect args (8192 entries x 20B).
        m_gpuCullArgsCapacity = 8192;
        if (!makeRawUav(m_gpuCullArgsCapacity * 20, m_gpuCullArgsCapacity * 5,
                D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,
                m_gpuCullArgsBuf, m_gpuCullArgsUAV))
            return false;
        // Slot table (t8) + entry table (t9): dynamic structured SRVs.
        auto makeDynamicStructuredSrv = [&](UINT byteWidth, UINT stride,
            ComPtr<ID3D11Buffer>& outBuf, ComPtr<ID3D11ShaderResourceView>& outSrv) -> bool
        {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = byteWidth;
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = stride;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &outBuf)))
                return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
            srvDesc.Format = DXGI_FORMAT_UNKNOWN;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            srvDesc.Buffer.FirstElement = 0;
            srvDesc.Buffer.NumElements = byteWidth / stride;
            return SUCCEEDED(m_dev->CreateShaderResourceView(outBuf.Get(), &srvDesc, &outSrv));
        };
        if (!makeDynamicStructuredSrv(256 * sizeof(SceneSlotInfoGPU), sizeof(SceneSlotInfoGPU),
                m_gpuCullSlotTableBuf, m_gpuCullSlotTableSRV))
            return false;
        if (!makeDynamicStructuredSrv(16384 * sizeof(SceneEntryInfoGPU), sizeof(SceneEntryInfoGPU),
                m_gpuCullEntryTableBuf, m_gpuCullEntryTableSRV))
            return false;
        (void)sourceCount;
        // LOD constant buffer (b5, 48B allocation for 40B payload).
        {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = 48;
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &m_gpuCullLodCB)))
                return false;
        }
        // Cull constant buffer (b4).
        {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = sizeof(SceneCullCB);
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &m_gpuCullCB)))
                return false;
        }
        // Delayed readback staging (16-deep ring, DO_NOT_WAIT; editor queues run
        // several frames deep - a 2-deep ring starved and undercounted stats).
        for (int i = 0; i < 16; ++i)
        {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = 1024 * sizeof(uint32_t);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &m_gpuCullStaging[i])))
                return false;
        }
        m_gpuCullResourcesReady = true;
        return true;
    }

    bool Renderer::EnsureGpuCullSource(const SceneObject* objects, int count, int mode)
    {
        if (!objects || count <= 0 || (mode != 0 && mode != 1) || !m_dev || !m_ctx)
            return false;
        const size_t n = static_cast<size_t>(count);
        auto miscHash = [](const SceneObject& o) -> uint64_t
        {
            uint64_t h = 1469598103934665603ull;
            auto mixBits = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            uint32_t ob = 0, ab = 0;
            std::memcpy(&ob, &o.opacity, sizeof(ob));
            std::memcpy(&ab, &o.alphaCutoff, sizeof(ab));
            mixBits(ob);
            mixBits(ab);
            mixBits(o.recv ? 1u : 0u);
            return h;
        };
        auto fingerprintOk = [&]() -> bool
        {
            // Don't reject on pointer change alone - the source vector may be
            // reallocated each frame (editor builds a fresh objs[] per frame).
            // Compare actual data instead.
            if (m_gpuCullSourceCount != count || m_gpuCullSourceMode != mode)
                return false;
            if (m_gpuCullSourceEpoch != m_importedMeshEpoch)
                return false;
            if (m_gpuCullWorldSnap.size() != n * 16 || m_gpuCullAbsSnap.size() != n * 3 ||
                m_gpuCullMeshSnap.size() != n || m_gpuCullMatSnap.size() != n || m_gpuCullPathSnap.size() != n ||
                m_gpuCullOpacitySnap.size() != n || m_gpuCullMiscSnap.size() != n)
                return false;
            for (size_t i = 0; i < n; ++i)
            {
                const SceneObject& o = objects[i];
                if (std::memcmp(&o.world, &m_gpuCullWorldSnap[i * 16], sizeof(Mat4)) != 0)
                    return false;
                if (o.meshIndex != m_gpuCullMeshSnap[i] || o.matId != m_gpuCullMatSnap[i])
                    return false;
                if (SceneGridWeakPathHash(o.meshAssetPath) != m_gpuCullPathSnap[i])
                    return false;
                if (std::memcmp(&o.opacity, &m_gpuCullOpacitySnap[i], sizeof(float)) != 0)
                    return false;
                if (miscHash(o) != m_gpuCullMiscSnap[i])
                    return false;
                double ac[3];
                SceneGridAbsCenter(o, mode, ac);
                if (!std::isfinite(ac[0]) || !std::isfinite(ac[1]) || !std::isfinite(ac[2]))
                    return false;
                if (std::memcmp(ac, &m_gpuCullAbsSnap[i * 3], sizeof(ac)) != 0)
                    return false;
            }
            return true;
        };
        if (fingerprintOk())
        {
            m_gpuCullSourcePtr = objects; // track the (possibly new) source pointer
            return true;
        }

        m_gpuCullWorldSnap.resize(n * 16);
        m_gpuCullAbsSnap.resize(n * 3);
        m_gpuCullMeshSnap.resize(n);
        m_gpuCullMatSnap.resize(n);
        m_gpuCullPathSnap.resize(n);
        m_gpuCullOpacitySnap.resize(n);
        m_gpuCullMiscSnap.resize(n);
        // 3c mesh enumeration (stable until mesh epoch changes; see fingerprint).
        m_gpuCullMeshes3C.clear();
        std::unordered_map<std::string, uint32_t> meshIdxByPath;
        std::vector<SceneMeshLodGPU> meshRows;
        std::vector<float> levelErrFlat;
        if (!m_importedMeshes.empty())
        {
            m_gpuCullMeshes3C.reserve(m_importedMeshes.size());
            meshRows.reserve(m_importedMeshes.size());
            for (const auto& kv : m_importedMeshes)
            {
                const uint32_t midx = static_cast<uint32_t>(m_gpuCullMeshes3C.size());
                meshIdxByPath.emplace(kv.first, midx);
                m_gpuCullMeshes3C.push_back(&kv.second);
                SceneMeshLodGPU row{};
                const CLODMesh& mm = kv.second;
                const bool valid = mm.hierarchyReady && mm.vertexBuffer && mm.indexBuffer &&
                    !mm.levelCutClusters.empty() &&
                    mm.levelCutMaxError.size() == mm.levelCutClusters.size() &&
                    mm.levelCutTriangles.size() == mm.levelCutClusters.size();
                if (valid)
                {
                    row.errOffset = static_cast<uint32_t>(levelErrFlat.size());
                    row.levelCount = static_cast<uint32_t>(mm.levelCutClusters.size());
                    row.valid = 1;
                    for (float e : mm.levelCutMaxError)
                        levelErrFlat.push_back(e);
                }
                meshRows.push_back(row);
            }
        }
        m_gpuCullMeshIdx.assign(n, -1);
        std::vector<SceneSelInputGPU> selInputs(n);
        std::vector<ImportedInstanceGPU> payload(n);
        std::vector<SceneCullBoundsGPU> bounds(n);
        for (size_t i = 0; i < n; ++i)
        {
            const SceneObject& o = objects[i];
            std::memcpy(&m_gpuCullWorldSnap[i * 16], &o.world, sizeof(Mat4));
            m_gpuCullMeshSnap[i] = o.meshIndex;
            m_gpuCullMatSnap[i] = o.matId;
            m_gpuCullPathSnap[i] = SceneGridWeakPathHash(o.meshAssetPath);
            double ac[3];
            SceneGridAbsCenter(o, mode, ac);
            std::memcpy(&m_gpuCullAbsSnap[i * 3], ac, sizeof(ac));
            Mat4 w = o.world;
            if (mode == 1)
            {
                w.m[3][0] = static_cast<float>(ac[0]);
                w.m[3][1] = static_cast<float>(ac[1]);
                w.m[3][2] = static_cast<float>(ac[2]);
            }
            ImportedInstanceGPU& p = payload[i];
            p.world = w;
            p.normalMat = NormalMatrix(w);
            const float op = std::isfinite(o.opacity) ? std::clamp(o.opacity, 0.0f, 1.0f) : 1.0f;
            p.color = Vec4(o.color.x, o.color.y, o.color.z, op);
            // hasTex baked from the material record only (no per-frame SRV check):
            // meshes stream in before their textures, and unslotted objects never
            // reach the scatter kernel, so no black-instance window is possible.
            const PBRMaterialRecord& mat = GetMaterialRecord(o.matId);
            const bool hasTexBaked = mat.textures.albedo > 0;
            p.params = Vec4(std::clamp(o.alphaCutoff, 0.0f, 1.0f), o.recv ? 1.0f : 0.0f, hasTexBaked ? 1.0f : 0.0f, 0.0f);
            Vec3 mn, mx;
            if (ComputeSceneGridObjectAABB(o, mode, ac, mn, mx, false) != 0)
            {
                // Mirror the CPU cull's unit-cube default bounds.
                Renderer_TransformAABB(w, Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f), mn, mx);
            }
            bounds[i].mn = mn;
            bounds[i].mx = mx;
            m_gpuCullOpacitySnap[i] = o.opacity;
            m_gpuCullMiscSnap[i] = miscHash(o);
            {
                SceneSelInputGPU& si = selInputs[i];
                si.meshIdx = 0xFFFFFFFFu;
                si.matId = static_cast<uint32_t>(o.matId);
                if (!o.meshAssetPath.empty() && op >= 0.999f)
                {
                    auto mit = meshIdxByPath.find(o.meshAssetPath);
                    if (mit != meshIdxByPath.end())
                    {
                        const CLODMesh& mesh = *m_gpuCullMeshes3C[mit->second];
                        if (mesh.sourceVertexBuffer && mesh.sourceIndexBuffer && mesh.sourceIndexCount > 0)
                        {
                            si.meshIdx = mit->second;
                            m_gpuCullMeshIdx[i] = static_cast<int32_t>(mit->second);
                            Vec3 cLocal(0.0f, 0.0f, 0.0f);
                            float heightLocal = 0.0f, radius = 0.0f;
                            const clod::ClusterHierarchy& hier = mesh.hierarchy.hierarchy;
                            if (hier.rootIndex != clod::MeshCluster::InvalidIndex() &&
                                hier.rootIndex < hier.clusters.size())
                            {
                                const clod::MeshCluster& root = hier.clusters[hier.rootIndex];
                                cLocal = Vec3((root.bounds.min.x + root.bounds.max.x) * 0.5f,
                                    (root.bounds.min.y + root.bounds.max.y) * 0.5f,
                                    (root.bounds.min.z + root.bounds.max.z) * 0.5f);
                                heightLocal = root.bounds.max.y - root.bounds.min.y;
                                radius = root.boundingSphereRadius;
                                const double syD = std::sqrt(static_cast<double>(w.m[1][0] * w.m[1][0] + w.m[1][1] * w.m[1][1] + w.m[1][2] * w.m[1][2]));
                                const double sxD = std::sqrt(static_cast<double>(w.m[0][0] * w.m[0][0] + w.m[0][1] * w.m[0][1] + w.m[0][2] * w.m[0][2]));
                                const double szD = std::sqrt(static_cast<double>(w.m[2][0] * w.m[2][0] + w.m[2][1] * w.m[2][1] + w.m[2][2] * w.m[2][2]));
                                const double sMaxD = (std::max)({ sxD, syD, szD });
                                const Vec3 cWorld = TransformPoint(w, cLocal);
                                si.center = Vec4(cWorld.x, cWorld.y, cWorld.z, 0.0f);
                                si.p = Vec4(radius * static_cast<float>(sMaxD), static_cast<float>(heightLocal * syD), static_cast<float>(sMaxD), 0.0f);
                            }
                            else if (mesh.hasLocalBounds)
                            {
                                cLocal = Vec3((mesh.localBoundsMin.x + mesh.localBoundsMax.x) * 0.5f,
                                    (mesh.localBoundsMin.y + mesh.localBoundsMax.y) * 0.5f,
                                    (mesh.localBoundsMin.z + mesh.localBoundsMax.z) * 0.5f);
                                heightLocal = mesh.localBoundsMax.y - mesh.localBoundsMin.y;
                                const double syD = std::sqrt(static_cast<double>(w.m[1][0] * w.m[1][0] + w.m[1][1] * w.m[1][1] + w.m[1][2] * w.m[1][2]));
                                const double sxD = std::sqrt(static_cast<double>(w.m[0][0] * w.m[0][0] + w.m[0][1] * w.m[0][1] + w.m[0][2] * w.m[0][2]));
                                const double szD = std::sqrt(static_cast<double>(w.m[2][0] * w.m[2][0] + w.m[2][1] * w.m[2][1] + w.m[2][2] * w.m[2][2]));
                                const double sMaxD = (std::max)({ sxD, syD, szD });
                                const Vec3 cWorld = TransformPoint(w, cLocal);
                                si.center = Vec4(cWorld.x, cWorld.y, cWorld.z, 0.0f);
                                si.p = Vec4(0.0f, static_cast<float>(heightLocal * syD), static_cast<float>(sMaxD), 0.0f);
                            }
                        }
                    }
                }
            }
        }

        if (m_gpuCullSourceCapacity < static_cast<UINT>(n))
        {
            const UINT cap = static_cast<UINT>(n);
            auto makeRaw = [&](UINT byteWidth, UINT numElements, UINT bindFlags, UINT miscFlags, UINT stride,
                ComPtr<ID3D11Buffer>& outBuf) -> bool
            {
                D3D11_BUFFER_DESC desc = {};
                desc.ByteWidth = byteWidth;
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = bindFlags;
                desc.MiscFlags = miscFlags;
                desc.StructureByteStride = stride;
                return SUCCEEDED(m_dev->CreateBuffer(&desc, nullptr, &outBuf));
            };
            // Source instances (raw uint UAV for the scatter kernel).
            m_gpuCullSourceUAV.Reset();
            if (!makeRaw(cap * sizeof(ImportedInstanceGPU), 0, D3D11_BIND_UNORDERED_ACCESS, 0, 0, m_gpuCullSourceBuf))
                return false;
            {
                D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
                uavDesc.Format = DXGI_FORMAT_R32_UINT;
                uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                uavDesc.Buffer.FirstElement = 0;
                uavDesc.Buffer.NumElements = cap * (sizeof(ImportedInstanceGPU) / sizeof(uint32_t));
                if (FAILED(m_dev->CreateUnorderedAccessView(m_gpuCullSourceBuf.Get(), &uavDesc, &m_gpuCullSourceUAV)))
                    return false;
            }
            // Bounds (structured SRV t6).
            m_gpuCullBoundsSRV.Reset();
            if (!makeRaw(cap * sizeof(SceneCullBoundsGPU), 0, D3D11_BIND_SHADER_RESOURCE,
                    D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(SceneCullBoundsGPU), m_gpuCullBoundsBuf))
                return false;
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
                srvDesc.Format = DXGI_FORMAT_UNKNOWN;
                srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                srvDesc.Buffer.FirstElement = 0;
                srvDesc.Buffer.NumElements = cap;
                if (FAILED(m_dev->CreateShaderResourceView(m_gpuCullBoundsBuf.Get(), &srvDesc, &m_gpuCullBoundsSRV)))
                    return false;
            }
            // Slot ids (dynamic structured SRV t7) + visible flags (raw UAV).
            m_gpuCullSlotIdsSRV.Reset();
            {
                D3D11_BUFFER_DESC desc = {};
                desc.ByteWidth = cap * sizeof(uint32_t);
                desc.Usage = D3D11_USAGE_DYNAMIC;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                desc.StructureByteStride = sizeof(uint32_t);
                if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &m_gpuCullSlotIdsBuf)))
                    return false;
                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
                srvDesc.Format = DXGI_FORMAT_UNKNOWN;
                srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                srvDesc.Buffer.FirstElement = 0;
                srvDesc.Buffer.NumElements = cap;
                if (FAILED(m_dev->CreateShaderResourceView(m_gpuCullSlotIdsBuf.Get(), &srvDesc, &m_gpuCullSlotIdsSRV)))
                    return false;
            }
            m_gpuCullFlagUAV.Reset();
            if (!makeRaw(cap * sizeof(uint32_t), 0, D3D11_BIND_UNORDERED_ACCESS, 0, 0, m_gpuCullFlagBuf))
                return false;
            {
                D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
                uavDesc.Format = DXGI_FORMAT_R32_UINT;
                uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                uavDesc.Buffer.FirstElement = 0;
                uavDesc.Buffer.NumElements = cap;
                if (FAILED(m_dev->CreateUnorderedAccessView(m_gpuCullFlagBuf.Get(), &uavDesc, &m_gpuCullFlagUAV)))
                    return false;
            }
            m_gpuCullSourceCapacity = cap;
        }
        m_ctx->UpdateSubresource(m_gpuCullSourceBuf.Get(), 0, nullptr, payload.data(), 0, 0);
        m_ctx->UpdateSubresource(m_gpuCullBoundsBuf.Get(), 0, nullptr, bounds.data(), 0, 0);

        // Track D 3c tables: combos/entries + mesh/level-error/sel/lod-state uploads.
        m_gpuCull3CReady = false;
        m_gpuCullCombos.clear();
        if (m_gpuCull3CAvailable && !meshRows.empty())
        {
            std::vector<SceneEntryInfoGPU> entries3c;
            std::unordered_map<uint64_t, uint32_t> comboByKey;
            bool entriesOk = true;
            for (size_t i = 0; i < n && entriesOk; ++i)
            {
                const int32_t mi = m_gpuCullMeshIdx[i];
                if (mi < 0)
                    continue;
                const SceneMeshLodGPU& row = meshRows[static_cast<size_t>(mi)];
                const CLODMesh& mesh = *m_gpuCullMeshes3C[static_cast<size_t>(mi)];
                const uint32_t matId = static_cast<uint32_t>(objects[i].matId);
                const uint32_t maxOpt = row.valid ? row.levelCount : 0u; // plain opt == levelCount (0 if invalid)
                for (uint32_t opt = 0; opt <= maxOpt && entriesOk; ++opt)
                {
                    const uint64_t ckey = (static_cast<uint64_t>(static_cast<uint32_t>(mi)) << 42) |
                        (static_cast<uint64_t>(opt) << 21) | (matId & 0xFFFFFu);
                    if (comboByKey.find(ckey) != comboByKey.end())
                        continue;
                    GpuCullCombo combo;
                    combo.meshIdx = static_cast<uint32_t>(mi);
                    combo.levelOpt = opt;
                    combo.matId = matId;
                    combo.isLevel = row.valid != 0 && opt < row.levelCount;
                    combo.levelSolid = combo.isLevel;
                    combo.sourceTrisPerInstance = mesh.sourceIndexCount / 3;
                    combo.entryBegin = static_cast<uint32_t>(entries3c.size());
                    const uint32_t slotId = static_cast<uint32_t>(m_gpuCullCombos.size());
                    if (combo.isLevel)
                    {
                        const auto& cut = mesh.levelCutClusters[opt];
                        combo.clusterCountAll = static_cast<uint32_t>(cut.size());
                        combo.trisPerInstance = 0;
                        for (uint32_t ci : cut)
                        {
                            if (ci >= mesh.hierarchy.hierarchy.clusters.size())
                                continue;
                            const clod::MeshCluster& cl = mesh.hierarchy.hierarchy.clusters[ci];
                            if (cl.indexCount == 0)
                                continue;
                            combo.trisPerInstance += cl.indexCount / 3;
                            entries3c.push_back(SceneEntryInfoGPU{ slotId, cl.indexCount, cl.firstIndex, static_cast<uint32_t>(cl.baseVertex) });
                            if (entries3c.size() > 16384)
                            {
                                entriesOk = false;
                                break;
                            }
                        }
                    }
                    else
                    {
                        combo.clusterCountAll = 1;
                        combo.trisPerInstance = mesh.sourceIndexCount / 3;
                        entries3c.push_back(SceneEntryInfoGPU{ slotId, mesh.sourceIndexCount, 0u, 0u });
                    }
                    combo.entryCount = static_cast<uint32_t>(entries3c.size()) - combo.entryBegin;
                    comboByKey.emplace(ckey, slotId);
                    m_gpuCullCombos.push_back(combo);
                    if (m_gpuCullCombos.size() > 256)
                        entriesOk = false; // shared kernels use a fixed 256-slot stride
                }
            }
            if (entriesOk && !m_gpuCullCombos.empty())
            {
                auto makeSrvBuf = [&](UINT byteWidth, UINT stride, UINT bindFlags, UINT usage,
                    ComPtr<ID3D11Buffer>& outBuf, ComPtr<ID3D11ShaderResourceView>& outSrv, UINT numElements) -> bool
                {
                    D3D11_BUFFER_DESC desc = {};
                    desc.ByteWidth = byteWidth;
                    desc.Usage = static_cast<D3D11_USAGE>(usage);
                    desc.BindFlags = bindFlags;
                    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    desc.StructureByteStride = stride;
                    if (usage == D3D11_USAGE_DYNAMIC)
                        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                    if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &outBuf)))
                        return false;
                    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
                    srvDesc.Format = DXGI_FORMAT_UNKNOWN;
                    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                    srvDesc.Buffer.FirstElement = 0;
                    srvDesc.Buffer.NumElements = numElements;
                    return SUCCEEDED(m_dev->CreateShaderResourceView(outBuf.Get(), &srvDesc, &outSrv));
                };
                bool ok3c = true;
                // Sel inputs (t10).
                ok3c = ok3c && makeSrvBuf(static_cast<UINT>(n * sizeof(SceneSelInputGPU)), sizeof(SceneSelInputGPU),
                    D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, m_gpuCullSelBuf, m_gpuCullSelSRV, static_cast<UINT>(n));
                // Mesh table (t11).
                ok3c = ok3c && makeSrvBuf(static_cast<UINT>(meshRows.size() * sizeof(SceneMeshLodGPU)), sizeof(SceneMeshLodGPU),
                    D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, m_gpuCullMeshTableBuf, m_gpuCullMeshTableSRV, static_cast<UINT>(meshRows.size()));
                // Level errors (t12, stride 4 floats; 1 dummy elem if none).
                ok3c = ok3c && makeSrvBuf(static_cast<UINT>((std::max)(levelErrFlat.size(), size_t(1)) * sizeof(float)), sizeof(float),
                    D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, m_gpuCullLevelErrBuf, m_gpuCullLevelErrSRV,
                    static_cast<UINT>((std::max)(levelErrFlat.size(), size_t(1))));
                // Combo table (t13).
                std::vector<SceneComboGPU> comboGpu;
                comboGpu.reserve(m_gpuCullCombos.size());
                for (size_t s = 0; s < m_gpuCullCombos.size(); ++s)
                {
                    const GpuCullCombo& c = m_gpuCullCombos[s];
                    comboGpu.push_back(SceneComboGPU{ c.meshIdx, c.levelOpt, c.matId, static_cast<uint32_t>(s) });
                }
                ok3c = ok3c && makeSrvBuf(static_cast<UINT>(comboGpu.size() * sizeof(SceneComboGPU)), sizeof(SceneComboGPU),
                    D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, m_gpuCullComboBuf, m_gpuCullComboSRV, static_cast<UINT>(comboGpu.size()));
                // LOD state (u5, structured int, init -1).
                if (ok3c)
                {
                    D3D11_BUFFER_DESC desc = {};
                    desc.ByteWidth = static_cast<UINT>(n * sizeof(int32_t));
                    desc.Usage = D3D11_USAGE_DEFAULT;
                    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
                    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    desc.StructureByteStride = sizeof(int32_t);
                    ok3c = SUCCEEDED(m_dev->CreateBuffer(&desc, nullptr, &m_gpuCullLodStateBuf));
                }
                if (ok3c)
                {
                    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
                    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
                    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                    uavDesc.Buffer.FirstElement = 0;
                    uavDesc.Buffer.NumElements = static_cast<UINT>(n);
                    ok3c = SUCCEEDED(m_dev->CreateUnorderedAccessView(m_gpuCullLodStateBuf.Get(), &uavDesc, &m_gpuCullLodStateUAV));
                }
                if (ok3c)
                {
                    m_ctx->UpdateSubresource(m_gpuCullSelBuf.Get(), 0, nullptr, selInputs.data(), 0, 0);
                    m_ctx->UpdateSubresource(m_gpuCullMeshTableBuf.Get(), 0, nullptr, meshRows.data(), 0, 0);
                    if (!levelErrFlat.empty())
                        m_ctx->UpdateSubresource(m_gpuCullLevelErrBuf.Get(), 0, nullptr, levelErrFlat.data(), 0, 0);
                    m_ctx->UpdateSubresource(m_gpuCullComboBuf.Get(), 0, nullptr, comboGpu.data(), 0, 0);
                    const std::vector<int32_t> initState(n, -1);
                    m_ctx->UpdateSubresource(m_gpuCullLodStateBuf.Get(), 0, nullptr, initState.data(), 0, 0);
                    // Persistent entry table into the shared dynamic entry buffer.
                    D3D11_MAPPED_SUBRESOURCE ms = {};
                    if (SUCCEEDED(m_ctx->Map(m_gpuCullEntryTableBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                    {
                        if (!entries3c.empty())
                            std::memcpy(ms.pData, entries3c.data(), entries3c.size() * sizeof(SceneEntryInfoGPU));
                        m_ctx->Unmap(m_gpuCullEntryTableBuf.Get(), 0);
                        m_gpuCull3CReady = true;
                    }
                    // Persistent slot table (levelSolid per combo) for the scatter kernel.
                    if (m_gpuCull3CReady && m_gpuCullSlotTableBuf)
                    {
                        std::vector<SceneSlotInfoGPU> slotTable(m_gpuCullCombos.size());
                        for (size_t s = 0; s < m_gpuCullCombos.size(); ++s)
                            slotTable[s].levelSolid = m_gpuCullCombos[s].levelSolid ? 1u : 0u;
                        D3D11_MAPPED_SUBRESOURCE ms2 = {};
                        if (SUCCEEDED(m_ctx->Map(m_gpuCullSlotTableBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms2)))
                        {
                            if (!slotTable.empty())
                                std::memcpy(ms2.pData, slotTable.data(), slotTable.size() * sizeof(SceneSlotInfoGPU));
                            m_ctx->Unmap(m_gpuCullSlotTableBuf.Get(), 0);
                        }
                        else
                        {
                            m_gpuCull3CReady = false;
                        }
                    }
                    m_gpuCullEntryCount3C = static_cast<uint32_t>(entries3c.size());
                }
            }
            if (!m_gpuCull3CReady)
                m_gpuCullCombos.clear();
        }
        {
        }
        m_gpuCullSourcePtr = objects;
        m_gpuCullSourceCount = count;
        m_gpuCullSourceMode = mode;
        m_gpuCullSourceEpoch = m_importedMeshEpoch;
        for (bool& p : m_gpuCullStagingPending) p = false;
        return true;
    }

    void Renderer::ApplyGpuCullReadback()
    {
        // Consume the oldest ready ring entry (FIFO; one frame of stats per
        // call). Steady-state correct; moving scenes lag a few frames.
        for (int k = 0; k < 16; ++k)
        {
            const int idx = (m_gpuCullStagingWrite + k) % 16;
            if (!m_gpuCullStagingPending[idx])
                continue;
            D3D11_MAPPED_SUBRESOURCE ms = {};
            const HRESULT hr = m_ctx->Map(m_gpuCullStaging[idx].Get(), 0,
                D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &ms);
            if (FAILED(hr))
                return; // oldest not ready -> newer ones are not either
            const uint32_t* counts = static_cast<const uint32_t*>(ms.pData);
            const std::vector<GpuCullPrevSlotInfo>& prev = m_gpuCullPrevRing[idx];
            for (size_t s = 0; s < prev.size() && s < 256; ++s)
            {
                const uint32_t vis = counts[s];
                if (vis == 0)
                    continue;
                const GpuCullPrevSlotInfo& slot = prev[s];
                m_stats.importedInstancesVisible += vis;
                m_stats.importedInstancesRendered += vis;
                const uint64_t tris = static_cast<uint64_t>(vis) * slot.trisPerInstance;
                m_stats.importedRenderedTriangles += tris;
                m_stats.triangles += tris;
                if (slot.isLevel)
                {
                    m_stats.clodInstancedObjects += vis;
                    m_stats.clodVisibleClusters += vis * slot.clusterCountAll;
                    m_stats.clodRenderedTriangles += tris;
                    const uint64_t srcTris = static_cast<uint64_t>(vis) * slot.sourceTrisPerInstance;
                    if (srcTris > tris)
                        m_stats.clodTrianglesAvoided += (srcTris - tris);
                }
            }
            m_ctx->Unmap(m_gpuCullStaging[idx].Get(), 0);
            m_gpuCullStagingPending[idx] = false;
            return;
        }
    }

    bool Renderer::SubmitGpuCullDraws(const std::vector<GpuCullSlot>& slots,
        const std::vector<SceneEntryInfoGPU>& entries, const std::vector<uint32_t>& slotIds,
        const View& cam, const Frustum& frustum, bool rebased, const double camAbsOff[3])
    {
        ApplyGpuCullReadback();
        const uint32_t totalAssigned = [&]() {
            uint32_t t = 0;
            for (const GpuCullSlot& s : slots) t += s.assigned;
            return t;
        }();
        // Grow append/args buffers if needed (failure -> caller CPU fallback).
        auto growRaw = [&](UINT needed, UINT& capacity, UINT maxCapacity,
            ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11UnorderedAccessView>& uav,
            UINT bytesPerElement, UINT uintsPerElement, UINT bindFlags, UINT miscFlags) -> bool
        {
            if (needed <= capacity) return true;
            if (needed > maxCapacity) return false;
            UINT newCap = capacity ? capacity : 1024u;
            while (newCap < needed) newCap = (std::max)(newCap * 2u, newCap + 1u);
            newCap = (std::min)(newCap, maxCapacity);
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = newCap * bytesPerElement;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = bindFlags;
            desc.MiscFlags = miscFlags;
            ComPtr<ID3D11Buffer> newBuf;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &newBuf)))
                return false;
            D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
            uavDesc.Format = DXGI_FORMAT_R32_UINT;
            uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uavDesc.Buffer.FirstElement = 0;
            uavDesc.Buffer.NumElements = static_cast<UINT>(static_cast<uint64_t>(newCap) * uintsPerElement);
            ComPtr<ID3D11UnorderedAccessView> newUav;
            if (FAILED(m_dev->CreateUnorderedAccessView(newBuf.Get(), &uavDesc, &newUav)))
                return false;
            buf = std::move(newBuf);
            uav = std::move(newUav);
            capacity = newCap;
            return true;
        };
        if (!growRaw(totalAssigned, m_gpuCullOutCapacity, 262144u, m_gpuCullOutBuf, m_gpuCullOutUAV,
                static_cast<UINT>(sizeof(ImportedInstanceGPU)), static_cast<UINT>(sizeof(ImportedInstanceGPU) / sizeof(uint32_t)),
                D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VERTEX_BUFFER, 0))
            return false;
        if (!growRaw(static_cast<UINT>(entries.size()), m_gpuCullArgsCapacity, 65536u, m_gpuCullArgsBuf, m_gpuCullArgsUAV,
                20, 5, D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS))
            return false;

        // Upload slot ids (whole source array; UINT_MAX = not GPU-routed).
        {
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullSlotIdsBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            std::memcpy(ms.pData, slotIds.data(), slotIds.size() * sizeof(uint32_t));
            m_ctx->Unmap(m_gpuCullSlotIdsBuf.Get(), 0);
        }
        // Upload slot table (levelSolid flags).
        {
            std::vector<SceneSlotInfoGPU> table(slots.size());
            for (size_t s = 0; s < slots.size(); ++s)
                table[s].levelSolid = slots[s].levelSolid ? 1u : 0u;
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullSlotTableBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            if (!table.empty())
                std::memcpy(ms.pData, table.data(), table.size() * sizeof(SceneSlotInfoGPU));
            m_ctx->Unmap(m_gpuCullSlotTableBuf.Get(), 0);
        }
        // Upload entry table.
        if (!entries.empty())
        {
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullEntryTableBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            std::memcpy(ms.pData, entries.data(), entries.size() * sizeof(SceneEntryInfoGPU));
            m_ctx->Unmap(m_gpuCullEntryTableBuf.Get(), 0);
        }
        // Cull CB.
        {
            SceneCullCB cb = {};
            for (int p = 0; p < 6; ++p)
            {
                const Plane& pl = frustum.p[p];
                cb.frustumPlanes[p] = Vec4(pl.a, pl.b, pl.c, pl.d);
            }
            cb.camPosMaxDist = Vec4(cam.pos.x, cam.pos.y, cam.pos.z, m_importedInstanceMaxDistance);
            cb.camAbsOff = Vec4(rebased ? static_cast<float>(camAbsOff[0]) : 0.0f,
                rebased ? static_cast<float>(camAbsOff[1]) : 0.0f,
                rebased ? static_cast<float>(camAbsOff[2]) : 0.0f, m_levelSolidMipScale);
            cb.instanceCount = static_cast<uint32_t>(slotIds.size());
            cb.slotCount = static_cast<uint32_t>(slots.size());
            cb.entryCount = static_cast<uint32_t>(entries.size());
            cb.modeRebased = rebased ? 1u : 0u;
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            std::memcpy(ms.pData, &cb, sizeof(cb));
            m_ctx->Unmap(m_gpuCullCB.Get(), 0);
        }

        const UINT zeros[4] = {};
        m_ctx->ClearUnorderedAccessViewUint(m_gpuCullCountsUAV.Get(), zeros);
        m_ctx->CSSetConstantBuffers(4, 1, m_gpuCullCB.GetAddressOf());
        const UINT dispatchN = (static_cast<UINT>(slotIds.size()) + 255u) / 256u;
        // K1: cull count. (t6 bounds, t7 slotIds; u0 flag, u1 counts)
        {
            ID3D11ShaderResourceView* srvs[] = { m_gpuCullBoundsSRV.Get(), m_gpuCullSlotIdsSRV.Get() };
            m_ctx->CSSetShaderResources(6, 2, srvs);
            ID3D11UnorderedAccessView* uavs[] = { m_gpuCullFlagUAV.Get(), m_gpuCullCountsUAV.Get(), nullptr, nullptr, nullptr };
            m_ctx->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
            m_ctx->CSSetShader(m_csSceneCullCount.Get(), nullptr, 0);
            m_ctx->Dispatch(dispatchN, 1, 1);
        }
        // K2: prefix sums.
        {
            ID3D11UnorderedAccessView* uavs[] = { nullptr, m_gpuCullCountsUAV.Get(), nullptr, nullptr, nullptr };
            m_ctx->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
            m_ctx->CSSetShader(m_csScenePrefix.Get(), nullptr, 0);
            m_ctx->Dispatch(1, 1, 1);
        }
        // K3: scatter into append buffer. (t8 slot table; u0 flag, u1 counts, u2 out, u4 source raw)
        {
            ID3D11ShaderResourceView* srvs[] = { m_gpuCullSlotTableSRV.Get() };
            m_ctx->CSSetShaderResources(8, 1, srvs);
            ID3D11UnorderedAccessView* uavs[] = { m_gpuCullFlagUAV.Get(), m_gpuCullCountsUAV.Get(),
                m_gpuCullOutUAV.Get(), nullptr, m_gpuCullSourceUAV.Get() };
            m_ctx->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
            m_ctx->CSSetShader(m_csSceneScatter.Get(), nullptr, 0);
            m_ctx->Dispatch(dispatchN, 1, 1);
        }
        // K4: indirect args. (t9 entries; u1 counts, u3 args)
        if (!entries.empty())
        {
            ID3D11ShaderResourceView* srvs[] = { m_gpuCullEntryTableSRV.Get() };
            m_ctx->CSSetShaderResources(9, 1, srvs);
            ID3D11UnorderedAccessView* uavs[] = { nullptr, m_gpuCullCountsUAV.Get(), nullptr, m_gpuCullArgsUAV.Get(), nullptr };
            m_ctx->CSSetUnorderedAccessViews(0, 5, uavs, nullptr);
            m_ctx->CSSetShader(m_csSceneWriteArgs.Get(), nullptr, 0);
            m_ctx->Dispatch((static_cast<UINT>(entries.size()) + 63u) / 64u, 1, 1);
        }
        // Queue delayed counts readback (ring; consumed oldest-first).
        {
            const int wi = m_gpuCullStagingWrite;
            m_ctx->CopyResource(m_gpuCullStaging[wi].Get(), m_gpuCullCountsBuf.Get());
            auto& ring = m_gpuCullPrevRing[wi];
            ring.clear();
            ring.reserve(slots.size());
            for (const GpuCullSlot& s : slots)
                ring.push_back(GpuCullPrevSlotInfo{ s.trisPerInstance, s.sourceTrisPerInstance, s.clusterCountAll, s.isLevel });
            m_gpuCullStagingPending[wi] = true; // overwriting an unconsumed entry drops its stats (documented)
            m_gpuCullStagingWrite = (wi + 1) % 16;
        }
        // Unbind compute state before graphics consumption.
        m_ctx->CSSetShader(nullptr, nullptr, 0);
        {
            ID3D11ShaderResourceView* nullSrvs[16] = {};
            m_ctx->CSSetShaderResources(0, 16, nullSrvs);
            ID3D11UnorderedAccessView* nullUavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
            m_ctx->CSSetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, nullUavs, nullptr);
        }

        // Draw slots via indirect args.
        m_ctx->VSSetShader(m_vsObjectInst.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_psObjectInst.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilObjectInst.Get());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        for (const GpuCullSlot& slot : slots)
        {
            if (slot.assigned == 0)
                continue;
            auto fit = m_importedMeshes.find(slot.key.meshPath);
            if (fit == m_importedMeshes.end())
                continue;
            ID3D11Buffer* vertexBuffer = nullptr;
            ID3D11Buffer* indexBuffer = nullptr;
            if (slot.isLevel)
            {
                if (static_cast<size_t>(slot.key.clodLevel) >= fit->second.levelCutClusters.size())
                    continue;
                vertexBuffer = fit->second.vertexBuffer.Get();
                indexBuffer = fit->second.indexBuffer.Get();
            }
            else
            {
                vertexBuffer = fit->second.sourceVertexBuffer.Get();
                indexBuffer = fit->second.sourceIndexBuffer.Get();
            }
            if (!vertexBuffer || !indexBuffer)
                continue;
            BindInstancedBatchMaterial(slot.key.materialId);
            ID3D11Buffer* vbs[2] = { vertexBuffer, m_gpuCullOutBuf.Get() };
            UINT strides[2] = { sizeof(float) * 11, sizeof(ImportedInstanceGPU) };
            UINT offsets[2] = { 0, 0 };
            m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
            m_ctx->IASetIndexBuffer(indexBuffer, DXGI_FORMAT_R32_UINT, 0);
            for (uint32_t e = slot.entryBegin; e < slot.entryBegin + slot.entryCount; ++e)
            {
                m_ctx->DrawIndexedInstancedIndirect(m_gpuCullArgsBuf.Get(), e * 20u);
                ++m_stats.drawCalls;
                ++m_stats.importedInstancedDrawCalls;
            }
        }
        ++m_gpuCullFrameCount;
        return true;
    }

    bool Renderer::SubmitGpuCullDraws3C(const std::vector<uint32_t>& candidateMask, const View& cam,
        const Frustum& frustum, bool rebased, const double camAbsOff[3])
    {
        ApplyGpuCullReadback();
        const uint32_t totalAssigned = [&]() {
            uint32_t t = 0;
            for (uint32_t v : candidateMask) t += v ? 1u : 0u;
            return t;
        }();
        auto growRaw = [&](UINT needed, UINT& capacity, UINT maxCapacity,
            ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11UnorderedAccessView>& uav,
            UINT bytesPerElement, UINT uintsPerElement, UINT bindFlags, UINT miscFlags) -> bool
        {
            if (needed <= capacity) return true;
            if (needed > maxCapacity) return false;
            UINT newCap = capacity ? capacity : 1024u;
            while (newCap < needed) newCap = (std::max)(newCap * 2u, newCap + 1u);
            newCap = (std::min)(newCap, maxCapacity);
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = newCap * bytesPerElement;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = bindFlags;
            desc.MiscFlags = miscFlags;
            ComPtr<ID3D11Buffer> newBuf;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &newBuf)))
                return false;
            D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
            uavDesc.Format = DXGI_FORMAT_R32_UINT;
            uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uavDesc.Buffer.FirstElement = 0;
            uavDesc.Buffer.NumElements = static_cast<UINT>(static_cast<uint64_t>(newCap) * uintsPerElement);
            ComPtr<ID3D11UnorderedAccessView> newUav;
            if (FAILED(m_dev->CreateUnorderedAccessView(newBuf.Get(), &uavDesc, &newUav)))
                return false;
            buf = std::move(newBuf);
            uav = std::move(newUav);
            capacity = newCap;
            return true;
        };
        if (!growRaw(totalAssigned, m_gpuCullOutCapacity, 262144u, m_gpuCullOutBuf, m_gpuCullOutUAV,
                static_cast<UINT>(sizeof(ImportedInstanceGPU)), static_cast<UINT>(sizeof(ImportedInstanceGPU) / sizeof(uint32_t)),
                D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VERTEX_BUFFER, 0))
            return false;
        if (!growRaw(m_gpuCullEntryCount3C, m_gpuCullArgsCapacity, 65536u, m_gpuCullArgsBuf, m_gpuCullArgsUAV,
                20, 5, D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS))
            return false;

        // Candidate mask upload (slotIds buffer reused as 0/1 flags in 3c mode).
        {
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullSlotIdsBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            std::memcpy(ms.pData, candidateMask.data(), candidateMask.size() * sizeof(uint32_t));
            m_ctx->Unmap(m_gpuCullSlotIdsBuf.Get(), 0);
        }
        // Cull CB (b4).
        {
            SceneCullCB cb = {};
            for (int p = 0; p < 6; ++p)
            {
                const Plane& pl = frustum.p[p];
                cb.frustumPlanes[p] = Vec4(pl.a, pl.b, pl.c, pl.d);
            }
            cb.camPosMaxDist = Vec4(cam.pos.x, cam.pos.y, cam.pos.z, m_importedInstanceMaxDistance);
            cb.camAbsOff = Vec4(rebased ? static_cast<float>(camAbsOff[0]) : 0.0f,
                rebased ? static_cast<float>(camAbsOff[1]) : 0.0f,
                rebased ? static_cast<float>(camAbsOff[2]) : 0.0f, m_levelSolidMipScale);
            cb.instanceCount = static_cast<uint32_t>(candidateMask.size());
            cb.slotCount = static_cast<uint32_t>(m_gpuCullCombos.size());
            cb.entryCount = m_gpuCullEntryCount3C;
            cb.modeRebased = rebased ? 1u : 0u;
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            std::memcpy(ms.pData, &cb, sizeof(cb));
            m_ctx->Unmap(m_gpuCullCB.Get(), 0);
        }
        // LOD CB (b5).
        {
            SceneLodCB lcb = {};
            lcb.tanHalfFov = static_cast<float>(std::tan(cam.fovYDeg * kDeg2Rad * 0.5f));
            lcb.viewportH = static_cast<float>(m_h);
            lcb.lodEnterPx = m_clodLodEnterPx;
            lcb.lodStayPx = m_clodLodStayPx;
            lcb.rootImpostorPx = m_clodRootImpostorPx;
            lcb.nearZ = cam.nearZ;
            lcb.clodEnabled = m_clodEnabled ? 1u : 0u;
            lcb.instancedRootEnabled = m_clodInstancedRootEnabled ? 1u : 0u;
            lcb.comboCount = static_cast<uint32_t>(m_gpuCullCombos.size());
            D3D11_MAPPED_SUBRESOURCE ms = {};
            if (FAILED(m_ctx->Map(m_gpuCullLodCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
                return false;
            std::memcpy(ms.pData, &lcb, sizeof(lcb));
            m_ctx->Unmap(m_gpuCullLodCB.Get(), 0);
        }

        const UINT zeros[4] = {};
        m_ctx->ClearUnorderedAccessViewUint(m_gpuCullCountsUAV.Get(), zeros);
        m_ctx->CSSetConstantBuffers(4, 1, m_gpuCullCB.GetAddressOf());
        m_ctx->CSSetConstantBuffers(5, 1, m_gpuCullLodCB.GetAddressOf());
        const UINT dispatchN = (static_cast<UINT>(candidateMask.size()) + 255u) / 256u;
        // K1-3C: LOD select + cull count. (t6 bounds, t7 mask, t10 sel, t11 meshes, t12 errors, t13 combos; u0 flag, u1 counts, u5 state)
        {
            ID3D11ShaderResourceView* srvs6[] = { m_gpuCullBoundsSRV.Get() };
            m_ctx->CSSetShaderResources(6, 1, srvs6);
            ID3D11ShaderResourceView* srvs7[] = { m_gpuCullSlotIdsSRV.Get() };
            m_ctx->CSSetShaderResources(7, 1, srvs7);
            ID3D11ShaderResourceView* srvs10[] = { m_gpuCullSelSRV.Get(), m_gpuCullMeshTableSRV.Get(), m_gpuCullLevelErrSRV.Get(), m_gpuCullComboSRV.Get() };
            m_ctx->CSSetShaderResources(10, 4, srvs10);
            ID3D11UnorderedAccessView* uavs[] = { m_gpuCullFlagUAV.Get(), m_gpuCullCountsUAV.Get(), nullptr, nullptr, nullptr, m_gpuCullLodStateUAV.Get() };
            m_ctx->CSSetUnorderedAccessViews(0, 6, uavs, nullptr);
            m_ctx->CSSetShader(m_csSceneCullCount3C.Get(), nullptr, 0);
            m_ctx->Dispatch(dispatchN, 1, 1);
        }
        // K2: prefix sums.
        {
            ID3D11UnorderedAccessView* uavs[] = { nullptr, m_gpuCullCountsUAV.Get(), nullptr, nullptr, nullptr, nullptr };
            m_ctx->CSSetUnorderedAccessViews(0, 6, uavs, nullptr);
            m_ctx->CSSetShader(m_csScenePrefix.Get(), nullptr, 0);
            m_ctx->Dispatch(1, 1, 1);
        }
        // K3: scatter. (t8 slot table; u0 flag, u1 counts, u2 out, u4 source raw)
        {
            ID3D11ShaderResourceView* srvs[] = { m_gpuCullSlotTableSRV.Get() };
            m_ctx->CSSetShaderResources(8, 1, srvs);
            ID3D11UnorderedAccessView* uavs[] = { m_gpuCullFlagUAV.Get(), m_gpuCullCountsUAV.Get(),
                m_gpuCullOutUAV.Get(), nullptr, m_gpuCullSourceUAV.Get(), nullptr };
            m_ctx->CSSetUnorderedAccessViews(0, 6, uavs, nullptr);
            m_ctx->CSSetShader(m_csSceneScatter.Get(), nullptr, 0);
            m_ctx->Dispatch(dispatchN, 1, 1);
        }
        // K4: indirect args. (t9 entries; u1 counts, u3 args)
        if (m_gpuCullEntryCount3C > 0)
        {
            ID3D11ShaderResourceView* srvs[] = { m_gpuCullEntryTableSRV.Get() };
            m_ctx->CSSetShaderResources(9, 1, srvs);
            ID3D11UnorderedAccessView* uavs[] = { nullptr, m_gpuCullCountsUAV.Get(), nullptr, m_gpuCullArgsUAV.Get(), nullptr, nullptr };
            m_ctx->CSSetUnorderedAccessViews(0, 6, uavs, nullptr);
            m_ctx->CSSetShader(m_csSceneWriteArgs.Get(), nullptr, 0);
            m_ctx->Dispatch((m_gpuCullEntryCount3C + 63u) / 64u, 1, 1);
        }
        // Queue delayed counts readback (ring; combo infos are build-stable).
        {
            const int wi = m_gpuCullStagingWrite;
            m_ctx->CopyResource(m_gpuCullStaging[wi].Get(), m_gpuCullCountsBuf.Get());
            auto& ring = m_gpuCullPrevRing[wi];
            ring.clear();
            ring.reserve(m_gpuCullCombos.size());
            for (const GpuCullCombo& c : m_gpuCullCombos)
                ring.push_back(GpuCullPrevSlotInfo{ c.trisPerInstance, c.sourceTrisPerInstance, c.clusterCountAll, c.isLevel });
            m_gpuCullStagingPending[wi] = true;
            m_gpuCullStagingWrite = (wi + 1) % 16;
        }
        // Unbind compute state before graphics consumption.
        m_ctx->CSSetShader(nullptr, nullptr, 0);
        {
            ID3D11ShaderResourceView* nullSrvs[16] = {};
            m_ctx->CSSetShaderResources(0, 16, nullSrvs);
            ID3D11UnorderedAccessView* nullUavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
            m_ctx->CSSetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, nullUavs, nullptr);
            ID3D11Buffer* nullCbs[2] = {};
            m_ctx->CSSetConstantBuffers(4, 2, nullCbs);
        }

        // Draw combos via indirect args.
        m_ctx->VSSetShader(m_vsObjectInst.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_psObjectInst.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilObjectInst.Get());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        for (const GpuCullCombo& combo : m_gpuCullCombos)
        {
            if (combo.meshIdx >= m_gpuCullMeshes3C.size())
                continue;
            // Trim: no candidate of this mesh this frame -> every entry would
            // draw zero instances (exact upper bound, output unchanged).
            if (combo.meshIdx < m_gpuCullMeshCandCounts.size() && m_gpuCullMeshCandCounts[combo.meshIdx] == 0)
                continue;
            const CLODMesh& mesh = *m_gpuCullMeshes3C[combo.meshIdx];
            ID3D11Buffer* vertexBuffer = combo.isLevel ? mesh.vertexBuffer.Get() : mesh.sourceVertexBuffer.Get();
            ID3D11Buffer* indexBuffer = combo.isLevel ? mesh.indexBuffer.Get() : mesh.sourceIndexBuffer.Get();
            if (!vertexBuffer || !indexBuffer)
                continue;
            BindInstancedBatchMaterial(combo.matId);
            ID3D11Buffer* vbs[2] = { vertexBuffer, m_gpuCullOutBuf.Get() };
            UINT strides[2] = { sizeof(float) * 11, sizeof(ImportedInstanceGPU) };
            UINT offsets[2] = { 0, 0 };
            m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
            m_ctx->IASetIndexBuffer(indexBuffer, DXGI_FORMAT_R32_UINT, 0);
            for (uint32_t e = combo.entryBegin; e < combo.entryBegin + combo.entryCount; ++e)
            {
                m_ctx->DrawIndexedInstancedIndirect(m_gpuCullArgsBuf.Get(), e * 20u);
                ++m_stats.drawCalls;
                ++m_stats.importedInstancedDrawCalls;
            }
        }
        ++m_gpuCullFrameCount;
        return true;
    }

    void Renderer::ResetImportedInstancingFrameStats()
    {
        m_stats.importedInstancingEnabled = m_importedInstancingEnabled;
        m_stats.importedInstancesSubmitted = 0;
        m_stats.importedInstancesVisible = 0;
        m_stats.importedInstancesRendered = 0;
        m_stats.importedInstancesFrustumCulled = 0;
        m_stats.importedInstancesDistanceCulled = 0;
        m_stats.importedBatches = 0;
        m_stats.importedInstancedDrawCalls = 0;
        m_stats.importedFallbackDrawCalls = 0;
        m_stats.importedFallbackObjects = 0;
        m_stats.importedRenderedTriangles = 0;
        m_stats.importedInstanceBufferBytes = m_importedInstanceBufferBytes;
        m_stats.importedInstanceBufferBudgetBytes = kImportedInstanceBufferBudgetBytes;
        m_stats.importedInstanceUploadBytesThisFrame = 0;
        m_stats.importedInstanceReallocations = m_importedInstanceReallocations;
        m_stats.importedCulledByCapacity = 0;
        m_stats.importedBatchCpuMs = 0.0f;
        m_stats.importedCullCpuMs = 0.0f;
        m_stats.importedSubmitCpuMs = 0.0f;
        m_stats.sceneGridCandidates = 0;
        m_stats.sceneGridCellsTotal = 0;
        m_stats.sceneGridCellsVisible = 0;
        m_stats.sceneGridRebuilds = m_sceneGridRebuildCount;
        m_stats.instanceBufferCacheHits = m_instanceBatchCacheHits;
        m_stats.instanceBufferCacheSavedBytes = m_instanceBatchCacheSavedBytes;
        m_stats.gpuCullFrames = m_gpuCullFrameCount;
        for (uint32_t& v : m_stats.sceneGridShadowCandidates) v = 0;
        m_importedInstanceUploadBytesThisFrame = 0;
    }

    bool Renderer::EnsureImportedInstanceCapacity(UINT requiredCount)
    {
        if (requiredCount == 0) return true;
        if (requiredCount > kImportedInstanceMaxCount)
        {
            m_lastError = "Imported instancing request exceeds max instance count";
            return false;
        }
        const uint64_t neededBytes = static_cast<uint64_t>(requiredCount) * sizeof(ImportedInstanceGPU);
        if (neededBytes > kImportedInstanceBufferBudgetBytes)
        {
            m_lastError = "Imported instancing buffer budget exceeded";
            return false;
        }
        if (m_importedInstanceBuffer && requiredCount <= m_importedInstanceCapacity)
            return true;

        UINT newCap = m_importedInstanceCapacity == 0 ? 256u : m_importedInstanceCapacity;
        while (newCap < requiredCount)
        {
            if (newCap > kImportedInstanceMaxCount / 2u) { newCap = requiredCount; break; }
            newCap *= 2u;
        }
        if (newCap < requiredCount) newCap = requiredCount;
        const uint64_t newBytes = static_cast<uint64_t>(newCap) * sizeof(ImportedInstanceGPU);
        if (newBytes > kImportedInstanceBufferBudgetBytes)
        {
            newCap = static_cast<UINT>(kImportedInstanceBufferBudgetBytes / sizeof(ImportedInstanceGPU));
            if (newCap < requiredCount) return false;
        }

        D3D11_BUFFER_DESC desc = {};
        desc.ByteWidth = static_cast<UINT>(static_cast<uint64_t>(newCap) * sizeof(ImportedInstanceGPU));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Buffer> buf;
        HRESULT hr = m_dev->CreateBuffer(&desc, nullptr, &buf);
        if (FAILED(hr))
        {
            m_lastError = "Failed to create imported instance buffer: " + std::to_string(hr);
            return false;
        }
        m_importedInstanceBuffer = std::move(buf);
        m_importedInstanceCapacity = newCap;
        m_importedInstanceBufferBytes = desc.ByteWidth;
        ++m_importedInstanceReallocations;
        return true;
    }

    bool Renderer::EnsureShadowInstanceCapacity(UINT requiredCount)
    {
        // Casters per cascade are bounded by scene object count; cap generously but
        // finitely. Caller chunks oversized batches, so failure here is recoverable.
        constexpr UINT kMaxShadowInstances = 262144u;
        constexpr uint64_t kShadowInstanceBudgetBytes = 32ull * 1024ull * 1024ull;
        if (requiredCount == 0) return true;
        if (requiredCount > kMaxShadowInstances) return false;
        if (static_cast<uint64_t>(requiredCount) * sizeof(ShadowInstanceGPU) > kShadowInstanceBudgetBytes)
            return false;
        if (m_shadowInstanceBuffer && requiredCount <= m_shadowInstanceCapacity)
            return true;
        UINT newCap = m_shadowInstanceCapacity == 0 ? 256u : m_shadowInstanceCapacity;
        while (newCap < requiredCount)
        {
            if (newCap > kMaxShadowInstances / 2u) { newCap = requiredCount; break; }
            newCap *= 2u;
        }
        if (newCap < requiredCount) newCap = requiredCount;
        D3D11_BUFFER_DESC desc = {};
        desc.ByteWidth = static_cast<UINT>(static_cast<uint64_t>(newCap) * sizeof(ShadowInstanceGPU));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Buffer> buf;
        if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &buf)))
        {
            m_lastError = "Failed to create shadow instance buffer";
            return false;
        }
        m_shadowInstanceBuffer = std::move(buf);
        m_shadowInstanceCapacity = newCap;
        return true;
    }


    bool Renderer::SelectImportedInstanceForObject(const SceneObject& object, uint32_t objectIndex,
        const View& cam, ImportedInstanceSelection& sel, ImportedInstanceFallbackReason& reason)
    {
        reason = ImportedInstanceFallbackReason::None;
        sel = {};
        const float opacity = std::isfinite(object.opacity) ? std::clamp(object.opacity, 0.0f, 1.0f) : 1.0f;
        sel.opacity = opacity;
        if (opacity <= 0.0f) { reason = ImportedInstanceFallbackReason::NoMesh; return false; }
        // Transparent/blended objects keep the existing sorted per-object path.
        // Alpha-tested (MASK) foliage is instancable when opacity is fully opaque.
        if (opacity < 0.999f) { reason = ImportedInstanceFallbackReason::AlphaBlend; return false; }

        Vec3& localMin = sel.localMin;
        Vec3& localMax = sel.localMax;
        const bool imported = !object.meshAssetPath.empty();
        const CLODMesh* importedMesh = nullptr;
        bool useInstancedLevelSolid = false; // level>leaf: force alphaCutoff=0 (parent verts uv=0)
        if (imported)
        {
            // Safety: never load files from inside the render hot path. Missing assets
            // are treated as fallback/no-mesh for this frame; loading happens during
            // explicit scene/setup calls (perfprobe/initprobe/editor asset import path).
            importedMesh = ResolveObjectMesh(object, static_cast<int>(objectIndex));
            if (!importedMesh || !importedMesh->sourceIndexBuffer || !importedMesh->sourceVertexBuffer || importedMesh->sourceIndexCount == 0)
            {
                reason = ImportedInstanceFallbackReason::NoMesh;
                return false;
            }

            // CLOD compatibility note:
            // - Imported meshes with an active CLOD hierarchy can select different cluster LODs per
            //   object (distance/scale dependent). Batching those variable cluster selections into one
            //   instanced draw would require per-object cluster-list indirection.
            // - This instancing path batches SHARED SOURCE MESHES only for compatible opaque imports
            //   that do NOT have a ready CLOD hierarchy. If a hierarchy is ready, we route the object
            //   to the per-object CLOD path so F4 can actually render selected clusters (triangle
            //   reduction) instead of always drawing full-detail source geometry.
            // - The root AABB from the CLOD hierarchy is still used for conservative culling.
            if (importedMesh->hierarchy.hierarchy.rootIndex != clod::MeshCluster::InvalidIndex() &&
                importedMesh->hierarchy.hierarchy.rootIndex < importedMesh->hierarchy.hierarchy.clusters.size())
            {
                const auto& b = importedMesh->hierarchy.hierarchy.clusters[importedMesh->hierarchy.hierarchy.rootIndex].bounds;
                localMin = Vec3(b.min.x, b.min.y, b.min.z);
                localMax = Vec3(b.max.x, b.max.y, b.max.z);
            }
            else if (importedMesh->hasLocalBounds)
            {
                localMin = importedMesh->localBoundsMin;
                localMax = importedMesh->localBoundsMax;
            }
            // Real CLOD routing for hierarchies that are ready. Uniform level cuts
            // (ComputeCLODLevelCuts) let far/mid objects batch instanced by
            // (mesh, level, material): every object sharing a level draws the SAME
            // fixed cluster set, so cost is O(clusters in cut) draws total instead of
            // per-object selection + per-cluster draws (measured 175k draws/frame for
            // naive per-object at F4 density). Near objects whose leaf-cut error still
            // exceeds the budget fall through to per-object selection (RenderCLODMesh).
            //
            // Screen-space error (same metric as LODSelector):
            //   ssePx(L) = levelMaxError[L] * sMax * viewportHeight
            //              / (2 * distClosest * tan(fovY/2))
            // sMax = largest world scale axis (conservative for non-uniform scale);
            // distClosest = closest distance to the root bounding sphere.
            // Choose the COARSEST level inside the budget: enter below 2.0px, stay
            // below 3.0px once selected (per-object target 2.5px) -- hysteresis.
            // Non-leaf cuts contain appended parent vertices (uv=(0,0)); those batches
            // force alphaCutoff=0 (solid coarse silhouette within the error budget)
            // rather than sampling texel (0,0). Leaf cut == source detail and uses
            // the plain source batch with the authored cutoff preserved.
            if (m_clodEnabled && importedMesh->hierarchyReady)
            {
                const clod::ClusterHierarchy& hierarchy = importedMesh->hierarchy.hierarchy;
                const uint32_t rootIndex = hierarchy.rootIndex;
                const bool rootOk = rootIndex != clod::MeshCluster::InvalidIndex() && rootIndex < hierarchy.clusters.size();
                const int levelCount = static_cast<int>(importedMesh->levelCutClusters.size());
                int chosenLevel = -1;
                bool impostorChosen = false; // billboard sprite routing (key.clodLevel == -2)
                if (rootOk && m_clodInstancedRootEnabled && levelCount > 0 &&
                    static_cast<int>(importedMesh->levelCutMaxError.size()) == levelCount)
                {
                    const clod::MeshCluster& root = hierarchy.clusters[rootIndex];
                    const double a = object.world.m[0][0], b = object.world.m[0][1], c = object.world.m[0][2];
                    const double d = object.world.m[1][0], e = object.world.m[1][1], f = object.world.m[1][2];
                    const double g = object.world.m[2][0], h = object.world.m[2][1], i = object.world.m[2][2];
                    const double sMax = (std::max)({ std::sqrt(a*a + b*b + c*c), std::sqrt(d*d + e*e + f*f), std::sqrt(g*g + h*h + i*i) });
                    if (std::isfinite(sMax) && sMax > 1.0e-8)
                    {
                        const clod::Vec3 centerClod = clod::Mul(clod::Add(root.bounds.min, root.bounds.max), 0.5f);
                        const Vec3 centerLocal(centerClod.x, centerClod.y, centerClod.z);
                        const Vec3 centerWorld = TransformPoint(object.world, centerLocal);
                        const Vec3 delta = centerWorld - cam.pos;
                        const float distCenter = Length(delta);
                        const float distClosest = (std::max)(distCenter - root.boundingSphereRadius * static_cast<float>(sMax), cam.nearZ);
                        const float tanHalfFov = std::tan(cam.fovYDeg * kDeg2Rad * 0.5f);
                        if (std::isfinite(distCenter) && distClosest > 0.0f && tanHalfFov > 1.0e-8f && m_h > 0)
                        {
                            const uint64_t clodKey = HashCLODSelectionKeyStatic(true, objectIndex, object.meshAssetPath);
                            CLODObjectSelectionState& state = GetCLODSelectionState(clodKey);
                            // Far-field impostor routing: when the whole object projects
                            // below the impostor threshold, take the root cut directly.
                            // Builder SSE bounds at coarse levels are loose worst cases
                            // (oak root error 15.8m) and would never select root under the
                            // pixel budget; projected size is the honest far-field test.
                            // Hysteresis: enter below threshold, stay below threshold*1.4.
                            if ((m_clodRootImpostorPx > 0.0f || m_impostorPx > 0.0f) && levelCount > 1)
                            {
                                const double sy = std::sqrt(d*d + e*e + f*f);
                                const double heightWorld = static_cast<double>(root.bounds.max.y - root.bounds.min.y) * sy;
                                const double projPx = heightWorld * static_cast<double>(m_h) /
                                    (2.0 * static_cast<double>(distCenter) * static_cast<double>(tanHalfFov));
                                // Billboard impostors first (far oaks, CPU path only;
                                // GPU-cull modes keep root geometry routing).
                                if (m_impostorPx > 0.0f && m_gpuCullMode == 0 && IsOakImpostorMesh(object.meshAssetPath) &&
                                    std::isfinite(projPx))
                                {
                                    const float impStay = m_impostorPx * 1.4f;
                                    const bool impActive = projPx < (state.impostorActive ? impStay : m_impostorPx);
                                    state.impostorActive = impActive;
                                    if (impActive)
                                        impostorChosen = EnsureOakImpostorSprite(object.meshAssetPath);
                                }
                                else
                                {
                                    state.impostorActive = false;
                                }
                                if (!impostorChosen && m_clodRootImpostorPx > 0.0f)
                                {
                                    const float enterPx = m_clodRootImpostorPx;
                                    const float stayPx = enterPx * 1.4f;
                                    if (std::isfinite(projPx) && projPx < ((state.instancedLevel == 0) ? stayPx : enterPx))
                                        chosenLevel = 0;
                                }
                            }
                            const double errorScale = sMax * static_cast<double>(m_h) /
                                (2.0 * static_cast<double>(distClosest) * static_cast<double>(tanHalfFov));
                            for (int level = 0; chosenLevel < 0 && !impostorChosen && level < levelCount; ++level)
                            {
                                const float levelError = importedMesh->levelCutMaxError[static_cast<size_t>(level)];
                                if (!std::isfinite(levelError) || levelError < 0.0f)
                                {
                                    chosenLevel = -1;
                                    break;
                                }
                                const float thresholdPx = (state.instancedLevel == level) ? m_clodLodStayPx : m_clodLodEnterPx;
                                if (static_cast<float>(static_cast<double>(levelError) * errorScale) < thresholdPx)
                                {
                                    chosenLevel = level;
                                    break;
                                }
                            }
                            state.instancedLevel = chosenLevel;
                            state.instancedRootActive = chosenLevel >= 0;
                        }
                    }
                }
                if (impostorChosen)
                {
                    sel.impostor = true;
                    sel.key.meshPath = object.meshAssetPath;
                    sel.key.meshIndex = -1;
                    sel.key.imported = true;
                    sel.key.indexCount = 0;
                    sel.key.startIndex = 0;
                    sel.key.baseVertex = 0;
                    sel.key.clodLevel = -2; // billboard sentinel batch
                    sel.indexCount = 6;
                }
                else if (chosenLevel >= 0 && chosenLevel < levelCount - 1)
                {
                    useInstancedLevelSolid = true;
                    sel.key.meshPath = object.meshAssetPath;
                    sel.key.meshIndex = -1;
                    sel.key.imported = true;
                    sel.key.indexCount = 0;
                    sel.key.startIndex = 0;
                    sel.key.baseVertex = 0;
                    sel.key.clodLevel = chosenLevel;
                    sel.indexCount = static_cast<uint32_t>(importedMesh->levelCutTriangles[static_cast<size_t>(chosenLevel)] * 3);
                }
                else if (chosenLevel >= 0)
                {
                    // Leaf cut == source detail: plain source batch (single draw).
                    sel.key.meshPath = object.meshAssetPath;
                    sel.key.meshIndex = -1;
                    sel.key.imported = true;
                    sel.key.indexCount = 0;
                    sel.key.startIndex = 0;
                    sel.key.baseVertex = 0;
                    sel.key.clodLevel = -1;
                    sel.indexCount = importedMesh->sourceIndexCount;
                }
                else
                {
                    reason = ImportedInstanceFallbackReason::ClodPerObject;
                    return false;
                }
            }
            else
            {
                sel.key.meshPath = object.meshAssetPath;
                sel.key.meshIndex = -1;
                sel.key.imported = true;
                sel.key.indexCount = 0;
                sel.key.startIndex = 0;
                sel.key.baseVertex = 0;
                sel.key.clodLevel = -1;
                sel.indexCount = importedMesh->sourceIndexCount;
            }
        }
        else
        {
            const int prim = object.meshIndex;
            if (prim < 0 || prim >= PRIM_COUNT || !m_meshVB[prim] || !m_meshIB[prim] || m_meshIdxCount[prim] == 0)
            {
                reason = ImportedInstanceFallbackReason::NoMesh;
                return false;
            }
            sel.key.meshPath.clear();
            sel.key.meshIndex = prim;
            sel.key.imported = false;
            sel.key.indexCount = 0;
            sel.key.startIndex = 0;
            sel.key.baseVertex = 0;
            sel.key.clodLevel = -1;
            sel.indexCount = m_meshIdxCount[prim];
            // conservative primitive bounds
            switch (prim)
            {
            case PRIM_SPHERE: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
            case PRIM_PLANE:  localMin = Vec3(-0.5f,-0.01f,-0.5f); localMax = Vec3(0.5f,0.01f,0.5f); break;
            case PRIM_CAPSULE: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
            case PRIM_CYLINDER: localMin = Vec3(-0.5f,-1.0f,-0.5f); localMax = Vec3(0.5f,1.0f,0.5f); break;
            default: localMin = Vec3(-0.5f,-0.5f,-0.5f); localMax = Vec3(0.5f,0.5f,0.5f); break;
            }
        }

        sel.levelSolid = useInstancedLevelSolid;
        return true;
    }

    bool Renderer::BuildImportedInstanceForObject(const SceneObject& object, uint32_t objectIndex,
        const View& cam, const Frustum& sceneFrustum, ImportedInstanceGPU& out,
        ImportedMeshBatchKey& outKey, uint32_t& outIndexCount, ImportedInstanceFallbackReason& reason)
    {
        ImportedInstanceSelection sel;
        if (!SelectImportedInstanceForObject(object, objectIndex, cam, sel, reason))
            return false;
        outKey = sel.key;
        outIndexCount = sel.indexCount;
        const float opacity = sel.opacity;
        Vec3 localMin = sel.localMin;
        Vec3 localMax = sel.localMax;
        const bool useInstancedLevelSolid = sel.levelSolid;

        // World-space AABB for culling
        Vec3 worldMin, worldMax;
        Renderer_TransformAABB(object.world, localMin, localMax, worldMin, worldMax);
        // Frustum cull (conservative AABB-vs-frustum)
        bool visible = true;
        for (int p = 0; p < 6; ++p)
        {
            const Plane& pl = sceneFrustum.p[p];
            Vec3 pv;
            pv.x = (pl.a >= 0.0f) ? worldMax.x : worldMin.x;
            pv.y = (pl.b >= 0.0f) ? worldMax.y : worldMin.y;
            pv.z = (pl.c >= 0.0f) ? worldMax.z : worldMin.z;
            if (pl.a * pv.x + pl.b * pv.y + pl.c * pv.z + pl.d < 0.0f) { visible = false; break; }
        }
        if (!visible)
        {
            m_stats.importedInstancesFrustumCulled++;
            return false;
        }

        // Distance cull (optional)
        if (m_importedInstanceMaxDistance > 0.0f)
        {
            const Vec3 center((worldMin.x + worldMax.x) * 0.5f, (worldMin.y + worldMax.y) * 0.5f, (worldMin.z + worldMax.z) * 0.5f);
            const Vec3 d = center - cam.pos;
            const float dist2 = d.x*d.x + d.y*d.y + d.z*d.z;
            const float maxD = m_importedInstanceMaxDistance;
            if (dist2 > maxD * maxD)
            {
                m_stats.importedInstancesDistanceCulled++;
                return false;
            }
        }

        outKey.materialId = object.matId;
        outKey.alphaBlend = false;

        const PBRMaterialRecord& mat = GetMaterialRecord(object.matId);
        const bool hasTex = (mat.textures.albedo > 0 && GetTextureSRV(mat.textures.albedo) != nullptr);
        out = {};
        out.world = object.world;
        out.normalMat = NormalMatrix(object.world);
        out.color = Vec4(object.color.x, object.color.y, object.color.z, opacity);
        if (sel.impostor)
        {
            // Billboard payload: params = (cutoff, recv, heightM, widthM).
            const double sx = std::sqrt(static_cast<double>(object.world.m[0][0]) * object.world.m[0][0] + static_cast<double>(object.world.m[0][1]) * object.world.m[0][1] + static_cast<double>(object.world.m[0][2]) * object.world.m[0][2]);
            const double sy = std::sqrt(static_cast<double>(object.world.m[1][0]) * object.world.m[1][0] + static_cast<double>(object.world.m[1][1]) * object.world.m[1][1] + static_cast<double>(object.world.m[1][2]) * object.world.m[1][2]);
            const float widthM = static_cast<float>(std::max(0.0, static_cast<double>(localMax.x - localMin.x) * sx));
            const float heightM = static_cast<float>(std::max(0.0, static_cast<double>(localMax.y - localMin.y) * sy));
            out.params = Vec4(0.35f, object.recv ? 1.0f : 0.0f, heightM, widthM);
        }
        else
        {
            out.params = Vec4(useInstancedLevelSolid ? 0.0f : std::clamp(object.alphaCutoff, 0.0f, 1.0f), object.recv ? 1.0f : 0.0f, hasTex ? 1.0f : 0.0f, useInstancedLevelSolid ? m_levelSolidMipScale : 0.0f);
        }
        return true;
    }

    void Renderer::BindInstancedBatchMaterial(uint32_t materialId)
    {
        BindMaterialForDraw(materialId);
        // For instanced draws, also update per-batch material constants (roughness/metallic/flags/normal/ao/emissive).
        // We reuse m_objectCB as a lightweight material/batch CB by writing a default world.
        {
            D3D11_MAPPED_SUBRESOURCE ms;
            if (SUCCEEDED(m_ctx->Map(m_objectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
            {
                ObjectCB* cb = (ObjectCB*)ms.pData;
                cb->world = Identity();
                cb->normalMat = Identity();
                cb->objColor = Vec4(1,1,1,1);
                const PBRMaterialRecord& mat = GetMaterialRecord(materialId);
                cb->hasTex = (mat.textures.albedo > 0) ? 1.0f : 0.0f;
                cb->recvShadow = 1.0f;
                cb->lodDither = 1.0f;
                cb->lodDitherMode = 0.0f;
                // Support alpha-tested instanced batches (e.g. foliage MASK policy). Alpha cutoff is passed
                // per-instance in InstanceGPU.params.x, but shader also reads material/constant state; keep
                // cutoff 0 here and rely on per-instance alphaCutoff in the instanced path.
                cb->alphaCutoff = 0.0f;
                cb->roughnessFactor = mat.roughnessFactor;
                cb->metallicFactor = mat.metallicFactor;
                cb->aoStrength = mat.aoStrength;
                cb->normalScale = mat.normalScale;
                cb->emissiveFactor = mat.emissiveFactor;
                cb->materialFlags = static_cast<float>(mat.flags);
                cb->padMat0 = 0.0f;
                m_ctx->Unmap(m_objectCB.Get(), 0);
                m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            }
        }
    }

    bool Renderer::EnsureOakImpostorSprite(const std::string& meshPath)
    {
        if (!m_vsBillboard || !m_psBillboard || !m_ilBillboard) return false;
        if (!m_impostorSpriteTried)
        {
            m_impostorSpriteTried = true;
            const size_t slash = meshPath.find_last_of("/\\");
            if (slash == std::string::npos) return false;
            const std::string spritePath = meshPath.substr(0, slash + 1) + "oak_impostor.png";
            m_impostorTexId = LoadTextureSRGB(spritePath.c_str());
            if (m_impostorTexId < 0) return false;
        }
        // Only route when resident: GetTextureSRV returns a white placeholder
        // while streaming, which would fill quads pale.
        if (m_impostorTexId < 0 || m_impostorTexId >= static_cast<int>(m_textureStates.size()) ||
            m_textureStates[static_cast<size_t>(m_impostorTexId)] != TextureState::Resident)
            return false;
        m_impostorSRV = GetTextureSRV(m_impostorTexId);
        return m_impostorSRV != nullptr;
    }

    bool Renderer::RenderImportedInstanceBatch(const ImportedMeshBatch& batch)
    {
        if (batch.instances.empty()) return true;
        const UINT instanceCountU = static_cast<UINT>(batch.instances.size());
        if (batch.instances.size() > kImportedInstanceMaxCount ||
            static_cast<uint64_t>(instanceCountU) * sizeof(ImportedInstanceGPU) > kImportedInstanceBufferBudgetBytes)
            return false; // caller chunks oversized batches; preserve the old guard

        // Per-batch persistent buffer with upload skip (Track D phase 3a).
        if (m_instanceBatchBuffers.size() > 4096)
            m_instanceBatchBuffers.clear(); // safety bound on key churn
        CachedInstanceBuffer& cache = m_instanceBatchBuffers[batch.key];
        if (!cache.buffer || cache.capacity < instanceCountU)
        {
            UINT newCapacity = cache.capacity ? cache.capacity : 256u;
            while (newCapacity < instanceCountU)
                newCapacity = (std::max)(newCapacity * 3u / 2u, newCapacity + 1u);
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = static_cast<UINT>(newCapacity * sizeof(ImportedInstanceGPU));
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ComPtr<ID3D11Buffer> newBuffer;
            if (FAILED(m_dev->CreateBuffer(&desc, nullptr, &newBuffer)))
            {
                m_lastError = "Failed to create per-batch instance buffer";
                return false;
            }
            cache.buffer = std::move(newBuffer);
            cache.capacity = newCapacity;
            cache.uploaded.clear();
        }
        const bool unchanged = cache.uploaded.size() == batch.instances.size() &&
            std::memcmp(cache.uploaded.data(), batch.instances.data(),
                batch.instances.size() * sizeof(ImportedInstanceGPU)) == 0;
        if (unchanged)
        {
            ++m_instanceBatchCacheHits;
            m_instanceBatchCacheSavedBytes += static_cast<uint64_t>(batch.instances.size()) * sizeof(ImportedInstanceGPU);
        }
        else
        {
            D3D11_MAPPED_SUBRESOURCE ms = {};
            HRESULT hr = m_ctx->Map(cache.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
            if (FAILED(hr))
            {
                m_lastError = "Failed to map per-batch instance buffer: " + std::to_string(hr);
                return false;
            }
            std::memcpy(ms.pData, batch.instances.data(), batch.instances.size() * sizeof(ImportedInstanceGPU));
            m_ctx->Unmap(cache.buffer.Get(), 0);
            cache.uploaded = batch.instances;
            m_importedInstanceUploadBytesThisFrame += static_cast<uint64_t>(batch.instances.size()) * sizeof(ImportedInstanceGPU);
            m_stats.importedInstanceUploadBytesThisFrame = m_importedInstanceUploadBytesThisFrame;
        }

        if (batch.key.clodLevel == -2)
        {
            // Billboard impostor batch: 2 tris/instance, sprite bound over gAlbedo (t1).
            if (!m_vsBillboard || !m_psBillboard || !m_ilBillboard || !m_impostorSRV) return false;
            BindInstancedBatchMaterial(batch.key.materialId);
            ID3D11ShaderResourceView* srv = m_impostorSRV;
            m_ctx->PSSetShaderResources(1, 1, &srv);
            m_ctx->VSSetShader(m_vsBillboard.Get(), nullptr, 0);
            m_ctx->PSSetShader(m_psBillboard.Get(), nullptr, 0);
            m_ctx->IASetInputLayout(m_ilBillboard.Get());
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11Buffer* nullvb = nullptr; UINT zeroStrides = 0, zeroOff = 0;
            m_ctx->IASetVertexBuffers(0, 1, &nullvb, &zeroStrides, &zeroOff);
            ID3D11Buffer* instBuf = cache.buffer.Get(); UINT instStride = sizeof(ImportedInstanceGPU), instOff = 0;
            m_ctx->IASetVertexBuffers(1, 1, &instBuf, &instStride, &instOff);
            m_ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
            m_ctx->DrawInstanced(6, instanceCountU, 0, 0);
            ++m_stats.drawCalls;
            ++m_stats.importedInstancedDrawCalls;
            m_stats.importedInstancesRendered += instanceCountU;
            m_stats.importedRenderedTriangles += 2ull * instanceCountU;
            m_stats.triangles += 2ull * instanceCountU;
            m_stats.clodInstancedObjects += instanceCountU;
            return true;
        }

        ID3D11Buffer* vertexBuffer = nullptr;
        ID3D11Buffer* indexBuffer = nullptr;
        UINT indexCount = 0;
        const CLODMesh* levelMesh = nullptr;
        const std::vector<uint32_t>* levelCut = nullptr;
        uint64_t sourceTrianglesForBatch = 0;
        if (batch.key.imported)
        {
            auto found = m_importedMeshes.find(batch.key.meshPath);
            if (found == m_importedMeshes.end()) return false;
            sourceTrianglesForBatch = found->second.sourceIndexCount / 3;
            if (batch.key.clodLevel >= 0)
            {
                // Instanced uniform level cut: hierarchy buffers, one instanced draw per
                // cluster in the fixed cut set (shared by every object in this batch).
                levelMesh = &found->second;
                if (static_cast<size_t>(batch.key.clodLevel) >= levelMesh->levelCutClusters.size())
                    return false;
                levelCut = &levelMesh->levelCutClusters[static_cast<size_t>(batch.key.clodLevel)];
                vertexBuffer = levelMesh->vertexBuffer.Get();
                indexBuffer = levelMesh->indexBuffer.Get();
                if (!vertexBuffer || !indexBuffer || levelCut->empty()) return false;
                indexCount = 1; // non-zero sentinel; per-cluster counts come from the cut
            }
            else
            {
                vertexBuffer = found->second.sourceVertexBuffer.Get();
                indexBuffer = found->second.sourceIndexBuffer.Get();
                indexCount = found->second.sourceIndexCount;
            }
        }
        else
        {
            const int prim = batch.key.meshIndex;
            if (prim < 0 || prim >= PRIM_COUNT) return false;
            vertexBuffer = m_meshVB[prim].Get();
            indexBuffer = m_meshIB[prim].Get();
            indexCount = m_meshIdxCount[prim];
        }
        if (!vertexBuffer || !indexBuffer || indexCount == 0) return false;

        BindInstancedBatchMaterial(batch.key.materialId);

        m_ctx->VSSetShader(m_vsObjectInst.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_psObjectInst.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilObjectInst.Get());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        ID3D11Buffer* vbs[2] = { vertexBuffer, cache.buffer.Get() };
        UINT strides[2] = { sizeof(float) * 11, sizeof(ImportedInstanceGPU) };
        UINT offsets[2] = { 0, 0 };
        m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
        m_ctx->IASetIndexBuffer(indexBuffer, DXGI_FORMAT_R32_UINT, 0);

        const uint64_t instanceCount = static_cast<uint64_t>(batch.instances.size());
        if (levelCut)
        {
            // One instanced draw per cluster in the shared cut. Instance buffer and
            // material state are already bound above; only the index range changes.
            uint64_t cutTriangles = 0;
            for (uint32_t clusterIndex : *levelCut)
            {
                if (clusterIndex >= levelMesh->hierarchy.hierarchy.clusters.size())
                    continue;
                const clod::MeshCluster& cluster = levelMesh->hierarchy.hierarchy.clusters[clusterIndex];
                if (cluster.indexCount == 0)
                    continue;
                m_ctx->DrawIndexedInstanced(cluster.indexCount, static_cast<UINT>(instanceCount),
                    cluster.firstIndex, cluster.baseVertex, 0);
                ++m_stats.drawCalls;
                ++m_stats.importedInstancedDrawCalls;
                cutTriangles += cluster.indexCount / 3;
            }
            m_stats.importedInstancesRendered += static_cast<uint32_t>(instanceCount);
            m_stats.importedRenderedTriangles += cutTriangles * instanceCount;
            m_stats.triangles += cutTriangles * instanceCount;
            m_stats.clodInstancedObjects += static_cast<uint32_t>(instanceCount);
            m_stats.clodVisibleClusters += static_cast<uint32_t>(levelCut->size()) * static_cast<uint32_t>(instanceCount);
            m_stats.clodRenderedTriangles += cutTriangles * instanceCount;
            const uint64_t batchSourceTriangles = sourceTrianglesForBatch * instanceCount;
            const uint64_t batchRenderedTriangles = cutTriangles * instanceCount;
            if (batchSourceTriangles > batchRenderedTriangles)
                m_stats.clodTrianglesAvoided += batchSourceTriangles - batchRenderedTriangles;
            return true;
        }

        m_ctx->DrawIndexedInstanced(indexCount, static_cast<UINT>(batch.instances.size()), 0, 0, 0);
        ++m_stats.drawCalls;
        ++m_stats.importedInstancedDrawCalls;
        m_stats.importedInstancesRendered += static_cast<uint32_t>(batch.instances.size());
        m_stats.importedRenderedTriangles += static_cast<uint64_t>(indexCount / 3) * static_cast<uint64_t>(batch.instances.size());
        m_stats.triangles += static_cast<uint64_t>(indexCount / 3) * static_cast<uint64_t>(batch.instances.size());
        return true;
    }

    bool Renderer::RenderCLODMesh(
        CLODMesh& mesh,
        const View& cam,
        const Mat4& world,
        const Frustum& worldFrustum,
        uint64_t selectionKey)
    {
        ++m_stats.clodObjectsConsidered;
        const auto selectStart = std::chrono::high_resolution_clock::now();
        auto endSelect = [&](bool rendered, bool invalid, bool fallback)
        {
            const auto selectEnd = std::chrono::high_resolution_clock::now();
            m_stats.clodSelectionCpuMs += std::chrono::duration<float, std::milli>(selectEnd - selectStart).count();
            if (rendered) ++m_stats.clodObjectsRendered;
            if (fallback) ++m_stats.clodObjectsFallback;
            if (invalid) ++m_stats.clodInvalidSelections;
        };

        if (!mesh.hierarchyReady)
        {
            endSelect(false, false, true);
            return false;
        }
        // Performance: for tiny meshes CLOD selection overhead dominates; draw source mesh.
        // Threshold set to 5000 triangles based on typical vegetation mesh sizes.
        // Trees/bushes/grass/ferns/rocks typically have 1k-10k tris in proxy meshes.
        // The 30k threshold was too high, causing CLOD fallback for most vegetation.
        if (mesh.sourceTriangleCount < 5000u)
        {
            endSelect(false, false, true);
            return false;
        }

        // Transform handling:
        // - Affine inverse is used to transform camera/frustum into mesh-local space
        //   (valid for any invertible affine transform; frustum plane transform uses
        //   n' = n*M3, d' = n*t + d in row-vector convention).
        // - Orthogonal uniform scale: exact error scaling.
        // - Orthogonal non-uniform scale: conservative error scaling.
        //   For local error el and local distance dl: world error <= el*sMax,
        //   world distance >= dl*sMin. We encode this by:
        //     viewportHeight *= sMax/sMin, nearPlane /= sMin, farPlane /= sMin
        //   which preserves the projected ratio exactly in world units.
        // - Non-orthogonal/shear or degenerate/singular: fallback to source mesh
        //   (never select an unsafe/possibly wrong LOD).
        const double a = world.m[0][0], b = world.m[0][1], c = world.m[0][2];
        const double d = world.m[1][0], e = world.m[1][1], f = world.m[1][2];
        const double g = world.m[2][0], h = world.m[2][1], i = world.m[2][2];
        const double sx = std::sqrt(a * a + b * b + c * c);
        const double sy = std::sqrt(d * d + e * e + f * f);
        const double sz = std::sqrt(g * g + h * h + i * i);
        const double sMax = (std::max)(sx, (std::max)(sy, sz));
        const double sMin = (std::min)(sx, (std::min)(sy, sz));
        if (!std::isfinite(sMax) || !std::isfinite(sMin) || sMax <= 1.0e-8 || sMin <= 1.0e-8)
        {
            endSelect(false, true, true);
            return false;
        }
        const double orthoTol = 1.0e-4 * sMax * sMax;
        const bool orthogonal =
            std::fabs(a * d + b * e + c * f) <= orthoTol &&
            std::fabs(a * g + b * h + c * i) <= orthoTol &&
            std::fabs(d * g + e * h + f * i) <= orthoTol;
        if (!orthogonal)
        {
            // Non-orthogonal/shear: cannot conservatively map local error/distance.
            endSelect(false, false, true);
            return false;
        }

        const double determinant = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
        if (!std::isfinite(determinant) || std::fabs(determinant) < 1.0e-12)
        {
            endSelect(false, true, true);
            return false;
        }
        const double inverse[3][3] = {
            { (e * i - f * h) / determinant, (c * h - b * i) / determinant, (b * f - c * e) / determinant },
            { (f * g - d * i) / determinant, (a * i - c * g) / determinant, (c * d - a * f) / determinant },
            { (d * h - e * g) / determinant, (b * g - a * h) / determinant, (a * e - b * d) / determinant }
        };

        const double dx = static_cast<double>(cam.pos.x) - world.m[3][0];
        const double dy = static_cast<double>(cam.pos.y) - world.m[3][1];
        const double dz = static_cast<double>(cam.pos.z) - world.m[3][2];
        clod::Camera lodCamera;
        lodCamera.position = {
            static_cast<float>(dx * inverse[0][0] + dy * inverse[1][0] + dz * inverse[2][0]),
            static_cast<float>(dx * inverse[0][1] + dy * inverse[1][1] + dz * inverse[2][1]),
            static_cast<float>(dx * inverse[0][2] + dy * inverse[1][2] + dz * inverse[2][2]) };
        lodCamera.verticalFovRadians = cam.fovYDeg * kDeg2Rad;
        lodCamera.viewportHeight = static_cast<float>(static_cast<double>((std::max)(m_h, 1)) * (sMax / sMin));
        lodCamera.nearPlane = (std::max)(0.001f, cam.nearZ) / static_cast<float>(sMin);
        lodCamera.farPlane = (std::max)(cam.nearZ + 1.0f, cam.farZ) / static_cast<float>(sMin);
        lodCamera.orthographicHeight = 0.0f; // perspective path (current editor camera)

        if (!std::isfinite(lodCamera.position.x) || !std::isfinite(lodCamera.position.y) || !std::isfinite(lodCamera.position.z))
        {
            endSelect(false, true, true);
            return false;
        }

        clod::Frustum lodFrustum{};
        for (int planeIndex = 0; planeIndex < 6; ++planeIndex)
        {
            const Plane& source = worldFrustum.p[planeIndex];
            clod::Plane& target = lodFrustum.planes[planeIndex];
            // Transform world-space plane (n dot x + d = 0) into mesh-local:
            // n' = n * M3 (row-vector convention), d' = n dot translation + d.
            target.normal = {
                world.m[0][0] * source.a + world.m[0][1] * source.b + world.m[0][2] * source.c,
                world.m[1][0] * source.a + world.m[1][1] * source.b + world.m[1][2] * source.c,
                world.m[2][0] * source.a + world.m[2][1] * source.b + world.m[2][2] * source.c };
            target.distance = world.m[3][0] * source.a +
                world.m[3][1] * source.b + world.m[3][2] * source.c + source.d;
            const float planeLength = clod::Length(target.normal);
            if (!(planeLength > 1.0e-12f) || !std::isfinite(planeLength) || !std::isfinite(target.distance))
            {
                endSelect(false, true, true);
                return false;
            }
            target.normal = clod::Mul(target.normal, 1.0f / planeLength);
            target.distance /= planeLength;
        }

        clod::LODSettings lodSettings;
        // Dense F4 profile: favor performance while preserving shape via screen-space error.
        // 3.5px gives visible LOD reduction on dense 11084-object scenes; hysteresis prevents popping.
        // Dense F4 profile: use conservative screen-space-error LOD.
        // 2.5px reduces far-distance overdraw while preserving close silhouette better than aggressive 3.5px.
        lodSettings.targetPixelError = m_clodLodEnterPx * 1.25f; // 2.5px at the default 2.0px profile
        lodSettings.hysteresisRatio = 0.15f;
        lodSettings.transitionFrames = 6;
        lodSettings.maxTraversalDepth = 32;
        lodSettings.enableFrustumCulling = true;

        // Geometric error is treated as local-space error. For orthogonal transforms
        // with axis scales in [sMin,sMax], conservative projected error uses sMax/sMin
        // scaling already encoded in viewportHeight/near/far above.
        if (!std::isfinite(lodCamera.viewportHeight) || lodCamera.viewportHeight <= 0.0f ||
            !std::isfinite(lodCamera.nearPlane) || !std::isfinite(lodCamera.farPlane))
        {
            endSelect(false, true, true);
            return false;
        }

        CLODObjectSelectionState& selectionState = GetCLODSelectionState(selectionKey);
        selectionState.lastUsedFrame = m_renderFrame;
        // Reset state when hierarchy identity changes (asset rebuild/import replacement).
        const uint32_t clusterCount = static_cast<uint32_t>(mesh.hierarchy.hierarchy.clusters.size());
        const uint32_t childCount = static_cast<uint32_t>(mesh.hierarchy.hierarchy.children.size());
        const uint32_t rootIndex = mesh.hierarchy.hierarchy.rootIndex;
        if (selectionState.lastHierarchyClusterCount != clusterCount ||
            selectionState.lastHierarchyChildrenCount != childCount ||
            selectionState.lastRootIndex != rootIndex)
        {
            selectionState.selectorState.Reset();
            selectionState.visibleScratch.clear();
            selectionState.lastHierarchyClusterCount = clusterCount;
            selectionState.lastHierarchyChildrenCount = childCount;
            selectionState.lastRootIndex = rootIndex;
        }

        clod::LODSelectionStats selectionStats;
        const clod::LODSelector selector;
        if (!selector.Select(mesh.hierarchy.hierarchy, lodCamera,
            lodFrustum, lodSettings, selectionState.visibleScratch,
            &selectionState.selectorState, m_renderFrame, &selectionStats))
        {
            endSelect(false, true, true);
            return false;
        }

        // Conservative fallback: if selection returns nothing but hierarchy exists,
        // avoid rendering holes by falling back to source mesh.
        if (selectionState.visibleScratch.empty())
        {
            // If root was frustum culled, empty is correct.
            if (selectionStats.frustumCulledNodes > 0 && selectionStats.selectedClusters == 0)
            {
                // Fully culled: draw nothing (valid).
                m_stats.clodFrustumCulledClusters += selectionStats.frustumCulledNodes;
                m_stats.clodVisitedNodes += selectionStats.visitedNodes;
                m_stats.clodRefinedNodes += selectionStats.refinedNodes;
                m_stats.clodTransitionNodes += selectionStats.transitionNodes;
                m_stats.clodInvalidSelections += selectionStats.invalidMetricNodes;
                m_stats.clodMaxScreenSpaceError = (std::max)(m_stats.clodMaxScreenSpaceError, selectionStats.maxScreenSpaceError);
                endSelect(true, false, false);
                return true;
            }
            endSelect(false, true, true);
            return false;
        }

        m_stats.clodFrustumCulledClusters += selectionStats.frustumCulledNodes;
        m_stats.clodVisitedNodes += selectionStats.visitedNodes;
        m_stats.clodRefinedNodes += selectionStats.refinedNodes;
        m_stats.clodTransitionNodes += selectionStats.transitionNodes;
        m_stats.clodInvalidSelections += selectionStats.invalidMetricNodes;
        m_stats.clodVisibleClusters += static_cast<uint32_t>(selectionState.visibleScratch.size());
        m_stats.clodMaxScreenSpaceError = (std::max)(m_stats.clodMaxScreenSpaceError, selectionStats.maxScreenSpaceError);

        m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsObject.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilMesh.Get());
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const UINT stride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
        const UINT offset = 0;
        ID3D11Buffer* vertexBuffer = mesh.vertexBuffer.Get();
        m_ctx->IASetVertexBuffers(0, 1, &vertexBuffer, &stride, &offset);
        m_ctx->IASetIndexBuffer(mesh.indexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);

        // Distinct LOD depth levels selected this frame (cheap: walk parent chain).
        {
            uint32_t minDepth = 0xFFFFFFFFu;
            uint32_t maxDepth = 0;
            bool any = false;
            for (const clod::VisibleCluster& visible : selectionState.visibleScratch)
            {
                uint32_t depth = 0;
                uint32_t cur = visible.clusterIndex;
                uint32_t guard = 0;
                const auto& clusters = mesh.hierarchy.hierarchy.clusters;
                while (cur < clusters.size() && guard < 64)
                {
                    const uint32_t p = clusters[cur].parent;
                    if (p == clod::MeshCluster::InvalidIndex() || p >= clusters.size() || p == cur)
                        break;
                    cur = p;
                    ++depth;
                    ++guard;
                }
                minDepth = (std::min)(minDepth, depth);
                maxDepth = (std::max)(maxDepth, depth);
                any = true;
            }
            if (any)
            {
                const uint32_t levels = (maxDepth - minDepth) + 1;
                m_stats.clodSelectedLodLevels = (std::max)(m_stats.clodSelectedLodLevels, levels);
            }
        }

        // We render opaque geometry with deterministic screen-door dithering during
        // transitions. Complementary fades ensure no pixel is double-rendered.
        // Fast path: when no transition fades are active, draw without per-cluster CB remap.
        bool anyDitherFade = false;
        bool anyParentCluster = false;
        for (const clod::VisibleCluster& visible : selectionState.visibleScratch)
        {
            if (visible.lodFade < 0.999f)
                anyDitherFade = true;
            if (visible.clusterIndex < mesh.hierarchy.hierarchy.clusters.size() &&
                mesh.hierarchy.hierarchy.clusters[visible.clusterIndex].HasChildren())
                anyParentCluster = true;
        }

        D3D11_MAPPED_SUBRESOURCE ms;
        const bool canDither = (m_objectCB.Get() != nullptr);

        auto writeObjectCB = [&](float lodDither, float lodDitherMode, float alphaCutoffOverride = -1.0f)
        {
            if (!canDither) return;
            if (SUCCEEDED(m_ctx->Map(m_objectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
            {
                ObjectCB* cb = (ObjectCB*)ms.pData;
                cb->world = m_object.world;
                cb->normalMat = NormalMatrix(m_object.world);
                const float opacity = std::isfinite(m_object.opacity) ? std::clamp(m_object.opacity, 0.0f, 1.0f) : 1.0f;
                cb->objColor = Vec4(m_object.color.x, m_object.color.y, m_object.color.z, opacity);
                const PBRMaterialRecord& mat = GetMaterialRecord(m_object.matId);
                cb->hasTex = (mat.textures.albedo > 0 && GetTextureSRV(mat.textures.albedo) != nullptr) ? 1.0f : 0.0f;
                cb->recvShadow = m_object.recv ? 1.0f : 0.0f;
                cb->lodDither = std::clamp(lodDither, 0.0f, 1.0f);
                cb->lodDitherMode = lodDitherMode;
                // Parent clusters reference appended vertices with uv=(0,0): alpha-testing
                // them samples texel (0,0) and would punch holes or solid-fill foliage.
                // Leaves keep the authored cutoff; parents render uncut (override 0).
                cb->alphaCutoff = alphaCutoffOverride >= 0.0f
                    ? alphaCutoffOverride
                    : std::clamp(m_object.alphaCutoff, 0.0f, 1.0f);
                cb->roughnessFactor = mat.roughnessFactor;
                cb->metallicFactor = mat.metallicFactor;
                cb->aoStrength = mat.aoStrength;
                cb->normalScale = mat.normalScale;
                cb->emissiveFactor = mat.emissiveFactor;
                cb->materialFlags = static_cast<float>(mat.flags);
                cb->padMat0 = 0.0f;
                m_ctx->Unmap(m_objectCB.Get(), 0);
            }
            m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            BindMaterialForDraw(m_object.matId);
        };

        if (!anyDitherFade && !anyParentCluster)
        {
            // Common case: no transition and leaves only. CB was already updated by caller.
            writeObjectCB(1.0f, 0.0f);
        }

        uint64_t selectedTriangles = 0;
        for (const clod::VisibleCluster& visible : selectionState.visibleScratch)
        {
            if (visible.clusterIndex >= mesh.hierarchy.hierarchy.clusters.size())
            {
                ++m_stats.clodInvalidSelections;
                continue;
            }
            const clod::MeshCluster& cluster = mesh.hierarchy.hierarchy.clusters[visible.clusterIndex];
            if (cluster.indexCount == 0)
                continue;

            if (anyDitherFade || anyParentCluster)
            {
                // Per-cluster dither fade and/or parent-cluster alpha policy (see writeObjectCB).
                writeObjectCB(visible.lodFade, visible.lodFadeComplement ? 1.0f : 0.0f,
                    cluster.HasChildren() ? 0.0f : -1.0f);
            }

            m_ctx->DrawIndexed(cluster.indexCount, cluster.firstIndex, cluster.baseVertex);
            ++m_stats.drawCalls;
            m_stats.triangles += cluster.indexCount / 3;
            selectedTriangles += cluster.indexCount / 3;
        }

        // Restore default (no dither) for subsequent draws using same object CB.
        if (anyDitherFade || anyParentCluster)
            writeObjectCB(1.0f, 0.0f);

        if (selectedTriangles > 0)
        {
            m_stats.clodRenderedTriangles += selectedTriangles;
            m_stats.importedRenderedTriangles += selectedTriangles;
            const uint64_t sourceTriangles = mesh.sourceIndexCount / 3;
            if (sourceTriangles > selectedTriangles)
                m_stats.clodTrianglesAvoided += sourceTriangles - selectedTriangles;
        }

        endSelect(true, false, false);
        return true;
    }

    void Renderer::CreateMeshBuffers()
    {
        // Generate primitive meshes (cube, sphere, plane, capsule, cylinder)
        // Each vertex: pos(3) + normal(3) + color(3) + uv(2) = 11 floats = 44 bytes
        // Shader expects: POSITION, NORMAL, COLOR, TEXCOORD0

        // CUBE - 24 vertices, 36 indices (12 triangles)
        {
            std::vector<float> verts;
            std::vector<uint32_t> idx;

            // Cube faces with proper UVs, normals, and color (white = 1,1,1)
            // +X face
            verts.insert(verts.end(), { 0.5f, -0.5f, -0.5f,  1,0,0,  1,1,1,  0,0 });
            verts.insert(verts.end(), { 0.5f,  0.5f, -0.5f,  1,0,0,  1,1,1,  1,0 });
            verts.insert(verts.end(), { 0.5f,  0.5f,  0.5f,  1,0,0,  1,1,1,  1,1 });
            verts.insert(verts.end(), { 0.5f, -0.5f,  0.5f,  1,0,0,  1,1,1,  0,1 });
            // -X face
            verts.insert(verts.end(), { -0.5f, -0.5f,  0.5f, -1,0,0,  1,1,1,  0,0 });
            verts.insert(verts.end(), { -0.5f,  0.5f,  0.5f, -1,0,0,  1,1,1,  1,0 });
            verts.insert(verts.end(), { -0.5f,  0.5f, -0.5f, -1,0,0,  1,1,1,  1,1 });
            verts.insert(verts.end(), { -0.5f, -0.5f, -0.5f, -1,0,0,  1,1,1,  0,1 });
            // +Y face
            verts.insert(verts.end(), { -0.5f,  0.5f, -0.5f,  0,1,0,  1,1,1,  0,0 });
            verts.insert(verts.end(), { 0.5f,  0.5f, -0.5f,  0,1,0,  1,1,1,  1,0 });
            verts.insert(verts.end(), { 0.5f,  0.5f,  0.5f,  0,1,0,  1,1,1,  1,1 });
            verts.insert(verts.end(), { -0.5f,  0.5f,  0.5f,  0,1,0,  1,1,1,  0,1 });
            // -Y face
            verts.insert(verts.end(), { -0.5f, -0.5f,  0.5f,  0,-1,0,  1,1,1,  0,0 });
            verts.insert(verts.end(), { 0.5f, -0.5f,  0.5f,  0,-1,0,  1,1,1,  1,0 });
            verts.insert(verts.end(), { 0.5f, -0.5f, -0.5f,  0,-1,0,  1,1,1,  1,1 });
            verts.insert(verts.end(), { -0.5f, -0.5f, -0.5f,  0,-1,0,  1,1,1,  0,1 });
            // +Z face
            verts.insert(verts.end(), { -0.5f, -0.5f,  0.5f,  0,0,1,  1,1,1,  0,0 });
            verts.insert(verts.end(), { 0.5f, -0.5f,  0.5f,  0,0,1,  1,1,1,  1,0 });
            verts.insert(verts.end(), { 0.5f,  0.5f,  0.5f,  0,0,1,  1,1,1,  1,1 });
            verts.insert(verts.end(), { -0.5f,  0.5f,  0.5f,  0,0,1,  1,1,1,  0,1 });
            // -Z face
            verts.insert(verts.end(), { 0.5f, -0.5f, -0.5f,  0,0,-1,  1,1,1,  0,0 });
            verts.insert(verts.end(), { -0.5f, -0.5f, -0.5f,  0,0,-1,  1,1,1,  1,0 });
            verts.insert(verts.end(), { -0.5f,  0.5f, -0.5f,  0,0,-1,  1,1,1,  1,1 });
            verts.insert(verts.end(), { 0.5f,  0.5f, -0.5f,  0,0,-1,  1,1,1,  0,1 });

            // Indices for 6 faces * 2 triangles * 3 indices = 36
            uint32_t cubeIdx[] = {
                0,1,2,  0,2,3,      // +X
                4,5,6,  4,6,7,      // -X
                8,9,10, 8,10,11,    // +Y
                12,13,14, 12,14,15, // -Y
                16,17,18, 16,18,19, // +Z
                20,21,22, 20,22,23  // -Z
            };
            idx.insert(idx.end(), std::begin(cubeIdx), std::end(cubeIdx));

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = (UINT)(verts.size() * sizeof(float));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vbDesc.CPUAccessFlags = 0;
            vbDesc.MiscFlags = 0;
            vbDesc.StructureByteStride = 0;
            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = verts.data();
            m_dev->CreateBuffer(&vbDesc, &initData, &m_meshVB[PRIM_CUBE]);

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(idx.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibDesc.CPUAccessFlags = 0;
            ibDesc.MiscFlags = 0;
            ibDesc.StructureByteStride = 0;
            initData.pSysMem = idx.data();
            m_dev->CreateBuffer(&ibDesc, &initData, &m_meshIB[PRIM_CUBE]);
            m_meshIdxCount[PRIM_CUBE] = (UINT)idx.size();
            CreateCLODMesh(PRIM_CUBE, verts, idx);
        }

        // SPHERE - 16 rings * 16 sectors = 256 vertices, ~1920 indices
        {
            const int rings = 16;
            const int sectors = 16;
            std::vector<float> verts;
            std::vector<uint32_t> idx;
            verts.reserve((rings + 1) * (sectors + 1) * 11);
            idx.reserve(rings * sectors * 6);

            for (int r = 0; r <= rings; ++r)
            {
                float v = (float)r / rings;
                float phi = v * kPi;
                float sinPhi = sinf(phi);
                float cosPhi = cosf(phi);

                for (int s = 0; s <= sectors; ++s)
                {
                    float u = (float)s / sectors;
                    float theta = u * 2.0f * kPi;
                    float sinTheta = sinf(theta);
                    float cosTheta = cosf(theta);

                    float x = sinPhi * cosTheta;
                    float y = cosPhi;
                    float z = sinPhi * sinTheta;

                    // pos(3) + normal(3) + color(3) + uv(2)
                    verts.push_back(x * 0.5f);
                    verts.push_back(y * 0.5f);
                    verts.push_back(z * 0.5f);
                    verts.push_back(x);
                    verts.push_back(y);
                    verts.push_back(z);
                    verts.push_back(1.0f);  // color R
                    verts.push_back(1.0f);  // color G
                    verts.push_back(1.0f);  // color B
                    verts.push_back(u);
                    verts.push_back(v);
                }
            }

            for (int r = 0; r < rings; ++r)
            {
                for (int s = 0; s < sectors; ++s)
                {
                    uint32_t cur = r * (sectors + 1) + s;
                    uint32_t nxt = (r + 1) * (sectors + 1) + s;

                    idx.push_back(cur);
                    idx.push_back(nxt);
                    idx.push_back(cur + 1);

                    idx.push_back(cur + 1);
                    idx.push_back(nxt);
                    idx.push_back(nxt + 1);
                }
            }

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = (UINT)(verts.size() * sizeof(float));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vbDesc.CPUAccessFlags = 0;
            vbDesc.MiscFlags = 0;
            vbDesc.StructureByteStride = 0;
            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = verts.data();
            m_dev->CreateBuffer(&vbDesc, &initData, &m_meshVB[PRIM_SPHERE]);

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(idx.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibDesc.CPUAccessFlags = 0;
            ibDesc.MiscFlags = 0;
            ibDesc.StructureByteStride = 0;
            initData.pSysMem = idx.data();
            m_dev->CreateBuffer(&ibDesc, &initData, &m_meshIB[PRIM_SPHERE]);
            m_meshIdxCount[PRIM_SPHERE] = (UINT)idx.size();
            CreateCLODMesh(PRIM_SPHERE, verts, idx);
        }

        // PLANE - 4 vertices, 6 indices (2 triangles)
        {
            std::vector<float> verts = {
                // pos(3)           normal(3)         color(3)          uv(2)
                -0.5f, 0, -0.5f,   0, 1, 0,          1,1,1,            0, 0,
                 0.5f, 0, -0.5f,   0, 1, 0,          1,1,1,            1, 0,
                 0.5f, 0,  0.5f,   0, 1, 0,          1,1,1,            1, 1,
                -0.5f, 0,  0.5f,   0, 1, 0,          1,1,1,            0, 1,
            };
            std::vector<uint32_t> idx = { 0, 1, 2,  0, 2, 3 };

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = (UINT)(verts.size() * sizeof(float));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vbDesc.CPUAccessFlags = 0;
            vbDesc.MiscFlags = 0;
            vbDesc.StructureByteStride = 0;
            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = verts.data();
            m_dev->CreateBuffer(&vbDesc, &initData, &m_meshVB[PRIM_PLANE]);

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(idx.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibDesc.CPUAccessFlags = 0;
            ibDesc.MiscFlags = 0;
            ibDesc.StructureByteStride = 0;
            initData.pSysMem = idx.data();
            m_dev->CreateBuffer(&ibDesc, &initData, &m_meshIB[PRIM_PLANE]);
            m_meshIdxCount[PRIM_PLANE] = (UINT)idx.size();
            CreateCLODMesh(PRIM_PLANE, verts, idx);
        }

        // CAPSULE - approximated with cylinder + hemispheres
        {
            const int rings = 8;
            const int sectors = 16;
            const float radius = 0.5f;
            const float halfHeight = 1.0f;
            std::vector<float> verts;
            std::vector<uint32_t> idx;

            // Generate cylinder body (without caps)
            for (int r = 0; r <= rings; ++r)
            {
                float v = (float)r / rings;
                float y = -halfHeight + v * 2.0f * halfHeight;

                for (int s = 0; s <= sectors; ++s)
                {
                    float u = (float)s / sectors;
                    float theta = u * 2.0f * kPi;
                    float sinTheta = sinf(theta);
                    float cosTheta = cosf(theta);

                    float x = radius * cosTheta;
                    float z = radius * sinTheta;

                    // pos(3) + normal(3) + color(3) + uv(2)
                    verts.push_back(x);
                    verts.push_back(y);
                    verts.push_back(z);
                    verts.push_back(cosTheta);
                    verts.push_back(0);
                    verts.push_back(sinTheta);
                    verts.push_back(1.0f);  // color R
                    verts.push_back(1.0f);  // color G
                    verts.push_back(1.0f);  // color B
                    verts.push_back(u);
                    verts.push_back(v);
                }
            }

            // Cylinder side indices
            for (int r = 0; r < rings; ++r)
            {
                for (int s = 0; s < sectors; ++s)
                {
                    uint32_t cur = r * (sectors + 1) + s;
                    uint32_t nxt = (r + 1) * (sectors + 1) + s;

                    idx.push_back(cur);
                    idx.push_back(nxt);
                    idx.push_back(cur + 1);

                    idx.push_back(cur + 1);
                    idx.push_back(nxt);
                    idx.push_back(nxt + 1);
                }
            }

            // Top cap (hemisphere approximation)
            int baseIdx = (int)verts.size() / 11;
            for (int r = 0; r <= rings / 2; ++r)
            {
                float v = (float)r / (rings / 2);
                float phi = v * kPi * 0.5f;
                float sinPhi = sinf(phi);
                float cosPhi = cosf(phi);
                float y = halfHeight - radius * (1.0f - cosPhi);

                for (int s = 0; s <= sectors; ++s)
                {
                    float u = (float)s / sectors;
                    float theta = u * 2.0f * kPi;
                    float sinTheta = sinf(theta);
                    float cosTheta = cosf(theta);

                    float x = radius * sinPhi * cosTheta;
                    float z = radius * sinPhi * sinTheta;

                    verts.push_back(x);
                    verts.push_back(y);
                    verts.push_back(z);
                    verts.push_back(x / radius);
                    verts.push_back((y - halfHeight) / radius + 1.0f);
                    verts.push_back(z / radius);
                    verts.push_back(1.0f);  // color R
                    verts.push_back(1.0f);  // color G
                    verts.push_back(1.0f);  // color B
                    verts.push_back(u);
                    verts.push_back(v);
                }
            }

            for (int r = 0; r < rings / 2; ++r)
            {
                for (int s = 0; s < sectors; ++s)
                {
                    uint32_t cur = baseIdx + r * (sectors + 1) + s;
                    uint32_t nxt = baseIdx + (r + 1) * (sectors + 1) + s;

                    idx.push_back(cur);
                    idx.push_back(nxt);
                    idx.push_back(cur + 1);

                    idx.push_back(cur + 1);
                    idx.push_back(nxt);
                    idx.push_back(nxt + 1);
                }
            }

            // Bottom cap
            baseIdx = (int)verts.size() / 11;
            for (int r = 0; r <= rings / 2; ++r)
            {
                float v = (float)r / (rings / 2);
                float phi = v * kPi * 0.5f;
                float sinPhi = sinf(phi);
                float cosPhi = cosf(phi);
                float y = -halfHeight + radius * (1.0f - cosPhi);

                for (int s = 0; s <= sectors; ++s)
                {
                    float u = (float)s / sectors;
                    float theta = u * 2.0f * kPi;
                    float sinTheta = sinf(theta);
                    float cosTheta = cosf(theta);

                    float x = radius * sinPhi * cosTheta;
                    float z = radius * sinPhi * sinTheta;

                    verts.push_back(x);
                    verts.push_back(y);
                    verts.push_back(z);
                    verts.push_back(x / radius);
                    verts.push_back((y + halfHeight) / radius - 1.0f);
                    verts.push_back(z / radius);
                    verts.push_back(1.0f);  // color R
                    verts.push_back(1.0f);  // color G
                    verts.push_back(1.0f);  // color B
                    verts.push_back(u);
                    verts.push_back(v);
                }
            }

            for (int r = 0; r < rings / 2; ++r)
            {
                for (int s = 0; s < sectors; ++s)
                {
                    uint32_t cur = baseIdx + r * (sectors + 1) + s;
                    uint32_t nxt = baseIdx + (r + 1) * (sectors + 1) + s;

                    idx.push_back(cur);
                    idx.push_back(nxt);
                    idx.push_back(cur + 1);

                    idx.push_back(cur + 1);
                    idx.push_back(nxt);
                    idx.push_back(nxt + 1);
                }
            }

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = (UINT)(verts.size() * sizeof(float));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vbDesc.CPUAccessFlags = 0;
            vbDesc.MiscFlags = 0;
            vbDesc.StructureByteStride = 0;
            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = verts.data();
            m_dev->CreateBuffer(&vbDesc, &initData, &m_meshVB[PRIM_CAPSULE]);

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(idx.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibDesc.CPUAccessFlags = 0;
            ibDesc.MiscFlags = 0;
            ibDesc.StructureByteStride = 0;
            initData.pSysMem = idx.data();
            m_dev->CreateBuffer(&ibDesc, &initData, &m_meshIB[PRIM_CAPSULE]);
            m_meshIdxCount[PRIM_CAPSULE] = (UINT)idx.size();
            CreateCLODMesh(PRIM_CAPSULE, verts, idx);
        }

        // CYLINDER - cylinder with caps
        {
            const int sectors = 16;
            const float radius = 0.5f;
            const float halfHeight = 1.0f;
            std::vector<float> verts;
            std::vector<uint32_t> idx;

            // Side vertices (top and bottom rings)
            for (int s = 0; s <= sectors; ++s)
            {
                float u = (float)s / sectors;
                float theta = u * 2.0f * kPi;
                float sinTheta = sinf(theta);
                float cosTheta = cosf(theta);

                float x = radius * cosTheta;
                float z = radius * sinTheta;

                // Top vertex
                verts.push_back(x);
                verts.push_back(halfHeight);
                verts.push_back(z);
                verts.push_back(cosTheta);
                verts.push_back(0);
                verts.push_back(sinTheta);
                verts.push_back(1.0f);  // color R
                verts.push_back(1.0f);  // color G
                verts.push_back(1.0f);  // color B
                verts.push_back(u);
                verts.push_back(0.0f);

                // Bottom vertex
                verts.push_back(x);
                verts.push_back(-halfHeight);
                verts.push_back(z);
                verts.push_back(cosTheta);
                verts.push_back(0);
                verts.push_back(sinTheta);
                verts.push_back(1.0f);  // color R
                verts.push_back(1.0f);  // color G
                verts.push_back(1.0f);  // color B
                verts.push_back(u);
                verts.push_back(1.0f);
            }

            // Side indices
            for (int s = 0; s < sectors; ++s)
            {
                uint32_t t0 = s * 2;
                uint32_t b0 = s * 2 + 1;
                uint32_t t1 = (s + 1) * 2;
                uint32_t b1 = (s + 1) * 2 + 1;

                idx.push_back(t0);
                idx.push_back(b0);
                idx.push_back(t1);

                idx.push_back(t1);
                idx.push_back(b0);
                idx.push_back(b1);
            }

            // Top cap
            int topCenterIdx = (int)verts.size() / 11;
            verts.push_back(0); verts.push_back(halfHeight); verts.push_back(0);
            verts.push_back(0); verts.push_back(1); verts.push_back(0);
            verts.push_back(1.0f); verts.push_back(1.0f); verts.push_back(1.0f);  // color
            verts.push_back(0.5f); verts.push_back(0.5f);

            for (int s = 0; s <= sectors; ++s)
            {
                float u = (float)s / sectors;
                float theta = u * 2.0f * kPi;
                float sinTheta = sinf(theta);
                float cosTheta = cosf(theta);

                float x = radius * cosTheta;
                float z = radius * sinTheta;

                verts.push_back(x);
                verts.push_back(halfHeight);
                verts.push_back(z);
                verts.push_back(0); verts.push_back(1); verts.push_back(0);
                verts.push_back(1.0f); verts.push_back(1.0f); verts.push_back(1.0f);  // color
                verts.push_back(u); verts.push_back(0.5f);
            }

            for (int s = 0; s < sectors; ++s)
            {
                idx.push_back(topCenterIdx);
                idx.push_back(topCenterIdx + 1 + s + 1);
                idx.push_back(topCenterIdx + 1 + s);
            }

            // Bottom cap
            int bottomCenterIdx = (int)verts.size() / 11;
            verts.push_back(0); verts.push_back(-halfHeight); verts.push_back(0);
            verts.push_back(0); verts.push_back(-1); verts.push_back(0);
            verts.push_back(1.0f); verts.push_back(1.0f); verts.push_back(1.0f);  // color
            verts.push_back(0.5f); verts.push_back(0.5f);

            for (int s = 0; s <= sectors; ++s)
            {
                float u = (float)s / sectors;
                float theta = u * 2.0f * kPi;
                float sinTheta = sinf(theta);
                float cosTheta = cosf(theta);

                float x = radius * cosTheta;
                float z = radius * sinTheta;

                verts.push_back(x);
                verts.push_back(-halfHeight);
                verts.push_back(z);
                verts.push_back(0); verts.push_back(-1); verts.push_back(0);
                verts.push_back(1.0f); verts.push_back(1.0f); verts.push_back(1.0f);  // color
                verts.push_back(u); verts.push_back(0.5f);
            }

            for (int s = 0; s < sectors; ++s)
            {
                idx.push_back(bottomCenterIdx);
                idx.push_back(bottomCenterIdx + 1 + s);
                idx.push_back(bottomCenterIdx + 1 + s + 1);
            }

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = (UINT)(verts.size() * sizeof(float));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            vbDesc.CPUAccessFlags = 0;
            vbDesc.MiscFlags = 0;
            vbDesc.StructureByteStride = 0;
            D3D11_SUBRESOURCE_DATA initData = {};
            initData.pSysMem = verts.data();
            m_dev->CreateBuffer(&vbDesc, &initData, &m_meshVB[PRIM_CYLINDER]);

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(idx.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            ibDesc.CPUAccessFlags = 0;
            ibDesc.MiscFlags = 0;
            ibDesc.StructureByteStride = 0;
            initData.pSysMem = idx.data();
            m_dev->CreateBuffer(&ibDesc, &initData, &m_meshIB[PRIM_CYLINDER]);
            m_meshIdxCount[PRIM_CYLINDER] = (UINT)idx.size();
            CreateCLODMesh(PRIM_CYLINDER, verts, idx);
        }
    }

    bool Renderer::CreateWorldInstanceMeshes()
    {
        auto createMesh = [this](WorldMeshLod& lod, const MeshData& mesh, const char* name)
        {
            lod = {};
            if (mesh.v.empty() || mesh.idx.empty() ||
                mesh.v.size() > static_cast<size_t>((std::numeric_limits<UINT>::max)()) ||
                mesh.idx.size() > static_cast<size_t>((std::numeric_limits<UINT>::max)()))
            {
                m_lastError = std::string("Invalid world instance mesh data for ") + name;
                return false;
            }

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = static_cast<UINT>(mesh.v.size() * sizeof(MeshVertex));
            vbDesc.Usage = D3D11_USAGE_DEFAULT;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA vbData = {};
            vbData.pSysMem = mesh.v.data();
            HRESULT hr = m_dev->CreateBuffer(&vbDesc, &vbData, &lod.vb);
            if (FAILED(hr))
            {
                m_lastError = std::string("Failed to create ") + name + " instance vertex buffer: " + std::to_string(hr);
                return false;
            }

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = static_cast<UINT>(mesh.idx.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_DEFAULT;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            D3D11_SUBRESOURCE_DATA ibData = {};
            ibData.pSysMem = mesh.idx.data();
            hr = m_dev->CreateBuffer(&ibDesc, &ibData, &lod.ib);
            if (FAILED(hr))
            {
                m_lastError = std::string("Failed to create ") + name + " instance index buffer: " + std::to_string(hr);
                lod.vb.Reset();
                return false;
            }

            lod.indexCount = static_cast<UINT>(mesh.idx.size());
            return true;
        };

        // Procedural vegetation LODs (distance-banded, GPU-culled, instanced):
        // - LOD0: near detail
        // - LOD1: medium
        // - LOD2: far (very cheap silhouette). This avoids rendering full tree meshes when the
        //   camera sees the whole landscape.
        bool ok = true;
        ok = ok && createMesh(m_worldInstanceLods[0][0], BuildTree(0), "tree LOD0");
        ok = ok && createMesh(m_worldInstanceLods[0][1], BuildTree(1), "tree LOD1");
        ok = ok && createMesh(m_worldInstanceLods[0][2], BuildTree(2), "tree LOD2");
        ok = ok && createMesh(m_worldInstanceLods[1][0], BuildRock(0), "rock LOD0");
        ok = ok && createMesh(m_worldInstanceLods[1][1], BuildRock(1), "rock LOD1");
        // Rocks only have two authored LODs; mirror LOD1 into slot 2 as a safety fallback.
        if (ok) m_worldInstanceLods[1][2] = m_worldInstanceLods[1][1];
        return ok;
    }

    void Renderer::UpdateShadowCascadesCB(const View& cam)
    {
        if (!m_shadowCascadeCB) return;
        ShadowCascadesCB data = {};
        const float* distances = m_shadowCascadeDists;
        const float aspect = static_cast<float>((std::max)(m_w, 1)) /
            static_cast<float>((std::max)(m_h, 1));
        const float tanY = std::tan(cam.fovYDeg * kDeg2Rad * 0.5f);
        const float tanX = tanY * aspect;
        Vec3 sunTo = Normalize(m_sun.dirToSun);
        if (Dot(sunTo, sunTo) < 0.5f)
            sunTo = Normalize(Vec3(0.32f, 0.77f, -0.56f));
        const Vec3 lightDir = sunTo * -1.0f;
        const Vec3 lightUp = std::fabs(lightDir.y) > 0.98f
            ? Vec3(0.0f, 0.0f, 1.0f) : Vec3(0.0f, 1.0f, 0.0f);
        float sliceNear = (std::max)(cam.nearZ, 0.01f);
        for (int i = 0; i < 3; ++i)
        {
            const float sliceFar = distances[i];
            const float mid = (sliceNear + sliceFar) * 0.5f;
            const Vec3 center = cam.pos + cam.Forward() * mid;
            const float halfDepth = (sliceFar - sliceNear) * 0.5f;
            // A sphere around the frustum slice keeps the projection stable as the view rotates.
            const float radius = std::ceil(std::sqrt(halfDepth * halfDepth +
                sliceFar * sliceFar * (tanX * tanX + tanY * tanY)) + 1.0f);
            const float extent = radius + 1.0f;
            const float texelSize = 2.0f * extent / static_cast<float>((std::max)(m_shadowSize, 1));
            const float lightDistance = extent + 200.0f;
            Mat4 lightView = LookToLH(center - lightDir * lightDistance, lightDir, lightUp);
            const Vec3 originLS = TransformPoint(lightView, Vec3(0.0f, 0.0f, 0.0f));
            lightView.m[3][0] += std::round(originLS.x / texelSize) * texelSize - originLS.x;
            lightView.m[3][1] += std::round(originLS.y / texelSize) * texelSize - originLS.y;
            const Mat4 projection = OrthographicReverseZLH(2.0f * extent, 2.0f * extent,
                0.1f, 2.0f * lightDistance + 200.0f);
            data.shadowVPs[i] = Mul(lightView, projection);
            data.shadowTexels[i] = 1.0f / static_cast<float>((std::max)(m_shadowSize, 1));
            data.shadowBiases[i] = 0.0001f * static_cast<float>(i + 1) * m_shadowBiasScale;
            data.cascadeDists[i] = sliceFar;
            m_shadowCascadeTexelWorld[i] = texelSize;
            sliceNear = sliceFar;
        }
        data.shadowBiases[3] = m_shadowPcfRadius; // PCF tap radius (texels)
        m_shadowCascadeData = data;
        m_ctx->UpdateSubresource(m_shadowCascadeCB.Get(), 0, nullptr, &m_shadowCascadeData, 0, 0);
    }

    void Renderer::SetShadowCascade(int cascade)
    {
        if (!m_shadowCascadeCB || cascade < 0 || cascade >= 3) return;
        m_shadowCascadeData.cascadeActive = cascade;
        // Preserve all matrices and parameters when changing the active slice.
        m_ctx->UpdateSubresource(m_shadowCascadeCB.Get(), 0, nullptr, &m_shadowCascadeData, 0, 0);
    }

    void Renderer::UpdateFrameCB(const View& cam, Mode mode)
    {
        D3D11_MAPPED_SUBRESOURCE ms = {};
        if (FAILED(m_ctx->Map(m_frameCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)) || !ms.pData)
            return;
        FrameCB* cb = (FrameCB*)ms.pData;

        const float safeWidth = static_cast<float>(m_w > 0 ? m_w : 1);
        const float safeHeight = static_cast<float>(m_h > 0 ? m_h : 1);
        const float aspect = safeWidth / safeHeight;

        Mat4 view = cam.ViewMatrix();
        Mat4 proj = cam.Proj(aspect);

        cb->viewProj = Mul(view, proj);

        cb->camPos = cam.pos;
        cb->time = 0.0f;

        cb->sunDir = m_sun.dirToSun;
        cb->sunIntensity = 2.2f;

        cb->sunColor = m_sun.color;
        // Open-world mountain ranges stay clear at all distances. Preserve the
        // editor viewport's existing background fade outside world mode.
        cb->fogDensity = mode == MODE_WORLD ? 0.0f : 0.004f;

        // Tuned for physically-plausible foliage: bright neutral-warm sun, deep-sky zenith,
        // lighter horizon haze, and a greenish ground bounce for ambient up-light.
        cb->skyZenith = m_skyZenith;
        cb->heightScale = m_hf ? m_hf->heightScale : 50.0f;

        cb->skyHorizon = m_skyHorizon;
        cb->cellSize = m_hf ? m_hf->cell : 64.0f;

        cb->groundColor = Vec3(0.20f, 0.24f, 0.14f);
        cb->skirtDepth = 10.0f;

        cb->texSize = m_texSize;
        cb->quads = m_hf ? m_hf->quads : 0;
        cb->chunksX = m_world ? m_world->cfg.chunks : 0;
        cb->chunksY = m_world ? m_world->cfg.chunks : 0;

        cb->camRight = cam.Right();
        cb->tanHalfY = tan(cam.fovYDeg * kDeg2Rad * 0.5f);
        cb->tanHalfX = cb->tanHalfY * aspect;

        cb->camUp = cam.Up();

        cb->camFwd = cam.Forward();
        cb->gridOriginZ = cam.hasSceneGridAnchor
            ? cam.sceneGridAnchor.z : std::floor(cam.pos.z);

        // Extract frustum planes for GPU culling - stored in separate culling CBs
        Mat4 vp = cb->viewProj;
        Vec4 frustumPlanes[6];
        // Clip-space plane extraction for row-vector matrices and D3D's 0..w
        // depth range. Reverse-Z swaps which depth boundary is physically near.
        frustumPlanes[0] = NormalizePlane(Vec4(vp.m[0][3] + vp.m[0][0], vp.m[1][3] + vp.m[1][0], vp.m[2][3] + vp.m[2][0], vp.m[3][3] + vp.m[3][0])); // Left
        frustumPlanes[1] = NormalizePlane(Vec4(vp.m[0][3] - vp.m[0][0], vp.m[1][3] - vp.m[1][0], vp.m[2][3] - vp.m[2][0], vp.m[3][3] - vp.m[3][0])); // Right
        frustumPlanes[2] = NormalizePlane(Vec4(vp.m[0][3] + vp.m[0][1], vp.m[1][3] + vp.m[1][1], vp.m[2][3] + vp.m[2][1], vp.m[3][3] + vp.m[3][1])); // Bottom
        frustumPlanes[3] = NormalizePlane(Vec4(vp.m[0][3] - vp.m[0][1], vp.m[1][3] - vp.m[1][1], vp.m[2][3] - vp.m[2][1], vp.m[3][3] - vp.m[3][1])); // Top
        frustumPlanes[4] = NormalizePlane(Vec4(vp.m[0][3] - vp.m[0][2], vp.m[1][3] - vp.m[1][2], vp.m[2][3] - vp.m[2][2], vp.m[3][3] - vp.m[3][2])); // Near (reverse-Z)
        frustumPlanes[5] = NormalizePlane(Vec4(vp.m[0][2], vp.m[1][2], vp.m[2][2], vp.m[3][2])); // Far (reverse-Z)

        // Initialize the shared constants to the widest species range; each GPU cull pass
        // sets its own matching tree/rock limit immediately before dispatch.
        float maxInstanceDist = (std::max)(m_cull.treeLod[2], m_cull.rockLod[1]);

        if (m_enableShadows && ShadowsAvailable())
        {
            UpdateShadowCascadesCB(cam);
        }
        // Cascaded shadow parameters (legacy FrameCB fields unused in HLSL)
        cb->shadowTexel = 1.0f / static_cast<float>((std::max)(m_shadowSize, 1));
        cb->shadowBias = 0.00025f;
        cb->shadowSize = static_cast<float>(m_shadowSize);
        cb->shadowPad = 0.0f;
        cb->shadowsEnabled = (m_enableShadows && ShadowsAvailable()) ? 1 : 0;
        cb->heightOverviewSize = m_heightOverviewSize;
        cb->gridPlaneY = cam.hasSceneGridAnchor ? cam.sceneGridAnchor.y : 0.0f;
        cb->gridOriginX = cam.hasSceneGridAnchor
            ? cam.sceneGridAnchor.x : std::floor(cam.pos.x);
        cb->gridAxisX = cam.hasSceneGridAnchor
            ? cam.sceneGridAxes.x : 0.0f;
        cb->gridAxisZ = cam.hasSceneGridAnchor
            ? cam.sceneGridAxes.z : 0.0f;

        // Atmospheric scattering parameters (must match HLSL cbuffer Frame layout)
        cb->gBetaRayleigh = Vec3(3.8e-6f, 13.5e-6f, 33.1e-6f);
        cb->betaRayleighScale = 1.0f;
        cb->gBetaMie = Vec3(21e-6f, 21e-6f, 21e-6f);
        cb->mieG = 0.76f;
        cb->sunAngularRadius = 0.00935f;
        cb->atmosphereDensity = 1.0f;

        // Water system parameters (layout matches HLSL float3 boundary packing)
        // Enable water for world mode with terrain if not explicitly disabled.
        m_enableWater = m_worldMode && m_hf != nullptr && !m_waterDisabled;
        cb->waterLevel = (m_worldMode && !m_waterDisabled) ? 90.0f : 1000.0f; // disable water in scene mode or if disabled flag set
        cb->waveAmplitude = 0.3f;
        cb->waveSpeed = 0.8f;
        cb->waveFrequency = 6.0f;
        cb->waterColor = Vec3(0.12f, 0.22f, 0.35f);
        cb->waterFresnelPower = 5.0f;
        cb->sceneColor = Vec3(0.0f, 0.0f, 0.0f);
        cb->gradeSaturation = m_gradeSaturation;
        cb->gradeContrast = m_gradeContrast;
        cb->cloudAmount = m_cloudAmount;
        cb->coarseDarken = m_coarseDarken ? 1.0f : 0.0f;
        cb->cutoffScale = m_cutoffScale;

        // Keep the CPU struct in lockstep with the HLSL TreeCullParams cbuffer.
        for (int i = 0; i < 6; ++i)
            m_treeCullParams.frustumPlanes[i] = frustumPlanes[i];
        m_treeCullParams.camPos = cb->camPos;
        m_treeCullParams.maxDist = maxInstanceDist;
        m_treeCullParams.pad = Vec3(0.0f, 0.0f, 0.0f);
        m_treeCullParams.lodMinDist = 0.0f;
        m_treeCullParams.lodMaxDist = maxInstanceDist;
        m_treeCullParams.lodFadeWidth = 0.0f;
        m_treeCullParams.indexCount = (!m_worldInstanceLods[0].empty() && m_worldInstanceLods[0][0].indexCount > 0)
            ? m_worldInstanceLods[0][0].indexCount : 0;
        m_treeCullParams.instanceCount = 0;
        m_treeCullParams.outputCapacity = m_treeCullCapacity;
        m_treeCullParams.sourceInstanceCount = 0;
        m_treeCullParams.useCandidateIndices = 0;
        m_treeCullParams.lodIndex = 0;

        if (SUCCEEDED(m_ctx->Map(m_treeCullParamsCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
        {
            memcpy(ms.pData, &m_treeCullParams, sizeof(m_treeCullParams));
            m_ctx->Unmap(m_treeCullParamsCB.Get(), 0);
        }

        m_ctx->Unmap(m_frameCB.Get(), 0);
    }

    void Renderer::UpdateObjectCB()
    {
        D3D11_MAPPED_SUBRESOURCE ms = {};
        if (FAILED(m_ctx->Map(m_objectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)) || !ms.pData)
            return;
        ObjectCB* cb = (ObjectCB*)ms.pData;

        const PBRMaterialRecord& mat = GetMaterialRecord(m_object.matId);
        const bool hasAlbedo = (mat.textures.albedo > 0 && GetTextureSRV(mat.textures.albedo) != nullptr);
        // Also allow legacy texture-id-only materials where albedo is stored in slot 0? no, record owns it.

        cb->world = m_object.world;
        cb->normalMat = NormalMatrix(m_object.world);
        const float opacity = std::isfinite(m_object.opacity)
            ? std::clamp(m_object.opacity, 0.0f, 1.0f) : 1.0f;
        cb->objColor = Vec4(m_object.color.x, m_object.color.y, m_object.color.z, opacity);
        cb->hasTex = hasAlbedo ? 1.0f : 0.0f;
        cb->recvShadow = m_object.recv ? 1.0f : 0.0f;
        cb->lodDither = 1.0f;
        cb->lodDitherMode = 0.0f;
        cb->alphaCutoff = std::clamp(m_object.alphaCutoff, 0.0f, 1.0f);
        cb->roughnessFactor = mat.roughnessFactor;
        cb->metallicFactor = mat.metallicFactor;
        cb->aoStrength = mat.aoStrength;
        cb->normalScale = mat.normalScale;
        cb->emissiveFactor = mat.emissiveFactor;
        cb->materialFlags = static_cast<float>(mat.flags);
        cb->padMat0 = 0.0f;

        m_ctx->Unmap(m_objectCB.Get(), 0);
    }

    void Renderer::RenderSky()
    {
        m_ctx->PSSetShader(m_psSky.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsSky.Get(), nullptr, 0);
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->Draw(3, 0);
    }

    void Renderer::RenderGrid()
    {
        m_ctx->PSSetShader(m_psGrid.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsGrid.Get(), nullptr, 0);
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->Draw(6, 0);
    }

    void Renderer::RenderWater()
    {
        // Clear every frame: PSPost always composites gWaterTexture (alpha = blend
        // factor), so a disabled-water frame must see a zero-alpha RT, not the last
        // rendered water content from an earlier enabled frame.
        if (m_waterRTV)
        {
            const float clearWater[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_ctx->ClearRenderTargetView(m_waterRTV.Get(), clearWater);
        }
        // Water pass is opt-in. F4/open-world acceptance currently requires no
        // unintended water plane; keep code path available but default-disabled.
        if (m_waterRTV && m_enableWater)
        {
            m_ctx->OMSetRenderTargets(1, m_waterRTV.GetAddressOf(), m_depthDSV.Get());
            // Read-only depth: terrain already in the scene depth buffer occludes
            // water fragments, but the water pass itself never writes depth.
            m_ctx->OMSetDepthStencilState(m_depthReadOnly.Get(), 0);

            // Bind scene color SRV at t3 for screen-space reflections
            if (m_colorSRV)
            {
                m_ctx->PSSetShaderResources(3, 1, m_colorSRV.GetAddressOf());
            }
            m_ctx->PSSetShader(m_psWater.Get(), nullptr, 0);
            m_ctx->VSSetShader(m_vsWater.Get(), nullptr, 0);
            m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_ctx->Draw(6, 0);
            ID3D11ShaderResourceView* nullSRV = nullptr;
            m_ctx->PSSetShaderResources(3, 1, &nullSRV);

            // Restore depth state for post pass
            m_ctx->OMSetDepthStencilState(m_depthReverseZ.Get(), 0);
        }
    }

    void Renderer::RenderSourceMesh(const CLODMesh& mesh)
    {
        if (!mesh.sourceVertexBuffer || !mesh.sourceIndexBuffer)
            return;
        m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsObject.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilMesh.Get());
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
        const UINT stride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
        const UINT offset = 0;
        ID3D11Buffer* vertexBuffer = mesh.sourceVertexBuffer.Get();
        m_ctx->IASetVertexBuffers(0, 1, &vertexBuffer, &stride, &offset);
        m_ctx->IASetIndexBuffer(mesh.sourceIndexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void Renderer::RenderMesh(int prim)
    {
        if (prim < 0 || prim >= PRIM_COUNT) return;
        if (!m_meshVB[prim] || !m_meshIB[prim]) return;

        m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsObject.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilMesh.Get());
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());

        UINT stride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
        UINT offset = 0;
        m_ctx->IASetVertexBuffers(0, 1, m_meshVB[prim].GetAddressOf(), &stride, &offset);
        m_ctx->IASetIndexBuffer(m_meshIB[prim].Get(), DXGI_FORMAT_R32_UINT, 0);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void Renderer::RenderMeshInstanced(int prim, int count)
    {
        if (prim < 0 || prim >= PRIM_COUNT) return;
        if (!m_meshVB[prim] || !m_meshIB[prim]) return;

        m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsInst.Get(), nullptr, 0);
        m_ctx->IASetInputLayout(m_ilInst.Get());
        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());

        UINT stride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
        UINT offset = 0;
        m_ctx->IASetVertexBuffers(0, 1, m_meshVB[prim].GetAddressOf(), &stride, &offset);
        m_ctx->IASetIndexBuffer(m_meshIB[prim].Get(), DXGI_FORMAT_R32_UINT, 0);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void Renderer::RenderTerrainLOD(const CullResult& cr, int lodIdx, int prim)
    {
        m_ctx->PSSetShader(m_psTerrain.Get(), nullptr, 0);
        m_ctx->VSSetShader(m_vsTerrain.Get(), nullptr, 0);
    }

    void Renderer::RenderInstanced(const std::vector<Instance>& instances)
    {
        // Create/update instance buffer
        if (instances.size() > 0)
        {
            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = (UINT)(instances.size() * sizeof(GpuInstance));
            ibDesc.Usage = D3D11_USAGE_DYNAMIC;
            ibDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ibDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            m_dev->CreateBuffer(&ibDesc, nullptr, &m_instanceBuf);

            D3D11_MAPPED_SUBRESOURCE ms;
            m_ctx->Map(m_instanceBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
            memcpy(ms.pData, instances.data(), ibDesc.ByteWidth);
            m_ctx->Unmap(m_instanceBuf.Get(), 0);

            ID3D11ShaderResourceView* srv = nullptr;
            m_dev->CreateShaderResourceView(m_instanceBuf.Get(), nullptr, &srv);
            m_ctx->VSSetShaderResources(3, 1, &srv);
            m_ctx->DrawInstanced(0, 0, (UINT)instances.size(), 0);
            if (srv) srv->Release();
        }
    }

    bool Renderer::RenderWorldVegetationShadowSpecies(UINT species, float maxDistance, UINT sourceCount,
        GpuCullInputBuffer& input, int cascade)
    {
        if (species >= m_worldInstanceLods.size() || sourceCount == 0)
            return false;
        // Use a single cheap LOD for shadows (far distance + full landscape views).
        const UINT shadowLod = (species == 0) ? 1u : 1u;
        if (shadowLod >= m_worldInstanceLods[species].size())
            return false;
        const WorldMeshLod& meshLod = m_worldInstanceLods[species][shadowLod];
        if (!meshLod.vb || !meshLod.ib || meshLod.indexCount == 0)
            return false;

        if (!EnsureTreeCullCapacity(sourceCount) ||
            !SetTreeCullInstanceCount(sourceCount, sourceCount, species, shadowLod, 0.0f, maxDistance, maxDistance, false))
            return false;

        ID3D11Buffer* noInstanceBuffer = nullptr;
        const UINT zero = 0;
        m_ctx->IASetVertexBuffers(1, 1, &noInstanceBuffer, &zero, &zero);

        m_ctx->CSSetConstantBuffers(3, 1, m_treeCullParamsCB.GetAddressOf());
        m_ctx->CSSetShaderResources(4, 1, input.srv.GetAddressOf());
        {
            ID3D11ShaderResourceView* nullCandidate = nullptr;
            m_ctx->CSSetShaderResources(7, 1, &nullCandidate);
        }
        m_ctx->CSSetUnorderedAccessViews(3, 1, m_visibleTreesUAV.GetAddressOf(), nullptr);
        m_ctx->CSSetUnorderedAccessViews(4, 1, m_treeDrawArgsUAV.GetAddressOf(), nullptr);
        m_ctx->CSSetUnorderedAccessViews(5, 1, m_treeCountersUAV.GetAddressOf(), nullptr);

        const UINT clearValues[4] = {};
        m_ctx->ClearUnorderedAccessViewUint(m_treeCountersUAV.Get(), clearValues);
        m_ctx->CSSetShader(m_csTreeCull.Get(), nullptr, 0);
        m_ctx->Dispatch((sourceCount + 255u) / 256u, 1, 1);
        m_ctx->CSSetShader(m_csTreeWriteDrawArgs.Get(), nullptr, 0);
        m_ctx->Dispatch(1, 1, 1);

        ID3D11UnorderedAccessView* nullUavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
        m_ctx->CSSetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, nullUavs, nullptr);
        { ID3D11ShaderResourceView* nullSrvs[16] = {}; m_ctx->CSSetShaderResources(0, 16, nullSrvs); }
        { ID3D11Buffer* nullCbs[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT] = {}; m_ctx->CSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, nullCbs); }
        m_ctx->CSSetShader(nullptr, nullptr, 0);

        const UINT meshStride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
        const UINT instanceStride = sizeof(InstanceGPU);
        ID3D11Buffer* vertexBuffers[2] = { meshLod.vb.Get(), m_visibleTrees.Get() };
        const UINT strides[2] = { meshStride, instanceStride };
        const UINT offsets[2] = { 0, 0 };
        m_ctx->IASetVertexBuffers(0, 2, vertexBuffers, strides, offsets);
        m_ctx->IASetIndexBuffer(meshLod.ib.Get(), DXGI_FORMAT_R32_UINT, 0);
        m_ctx->IASetInputLayout(m_ilInst.Get());
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        // Set shadow cascade constants for the active cascade layer
        m_ctx->VSSetConstantBuffers(3, 1, m_shadowCascadeCB.GetAddressOf());
        m_ctx->VSSetShader(m_vsInstShadow.Get(), nullptr, 0);
        m_ctx->PSSetShader(nullptr, nullptr, 0);
        m_ctx->DrawIndexedInstancedIndirect(m_treeDrawArgs.Get(), 0);
        input.everUsed = true;
        m_stats.drawCalls++;
        return true;
    }

    void Renderer::RenderWorldVegetationShadowPass(const View& cam)
    {
        if (!m_world || !m_enableShadows || !ShadowsAvailable())
            return;

        // Save state so the depth-only pass doesn't leak into scene rendering.
        ID3D11RenderTargetView* oldRTV = nullptr;
        ID3D11DepthStencilView* oldDSV = nullptr;
        m_ctx->OMGetRenderTargets(1, &oldRTV, &oldDSV);
        ID3D11RasterizerState* oldRasterizer = nullptr;
        m_ctx->RSGetState(&oldRasterizer);
        ID3D11DepthStencilState* oldDepthState = nullptr;
        UINT oldStencilRef = 0;
        m_ctx->OMGetDepthStencilState(&oldDepthState, &oldStencilRef);
        ID3D11BlendState* oldBlendState = nullptr;
        FLOAT oldBlendFactor[4] = {};
        UINT oldSampleMask = 0xffffffffu;
        m_ctx->OMGetBlendState(&oldBlendState, oldBlendFactor, &oldSampleMask);
        UINT oldViewportCount = 1;
        D3D11_VIEWPORT oldViewport = {};
        m_ctx->RSGetViewports(&oldViewportCount, &oldViewport);

        // Unbind shadow SRV before writing it as depth.
        ID3D11ShaderResourceView* noShadowMap = nullptr;
        m_ctx->PSSetShaderResources(2, 1, &noShadowMap);

        // Shadow distance budget (cheaper than color LOD): keeps whole-landscape views stable.
        // Use the color-pass residency window to avoid residency-mask churn, but cull to a
        // smaller shadow distance in the GPU pass.
        const float treeShadowDist = (std::min)(m_cull.treeLod[1], 260.0f);
        const float rockShadowDist = (std::min)(m_cull.rockLod[1], 220.0f);

        auto doSpecies = [&](UINT species, float residencyDist, float shadowCullDist, int cascade)
        {
            const InstanceSet& source = (species == 0) ? m_world->trees : m_world->rocks;
            if (!BuildGpuCullResidency(source, species, cam.pos, cam.fwd, residencyDist))
                return;
            const InstanceSet& residentSet = m_gpuCullResidency[species].data;
            const auto& instances = residentSet.inst;
            if (instances.empty() || instances.size() > (std::numeric_limits<UINT>::max)())
                return;
            GpuCullInput& inputOwner = m_gpuCullInputs[species];
            GpuCullInputBuffer& input = inputOwner.buffers[inputOwner.activeBuffer];
            if (!input.uploaded || input.sourceData != instances.data() ||
                input.sourceCount != instances.size() || !input.buffer || !input.srv)
                return;
            RenderWorldVegetationShadowSpecies(species, shadowCullDist, static_cast<UINT>(instances.size()), input, cascade);
        };

        // Render each cascade layer separately
        D3D11_VIEWPORT shadowViewport = { 0.0f, 0.0f,
            static_cast<float>(m_shadowSize), static_cast<float>(m_shadowSize), 0.0f, 1.0f };

        for (int i = 0; i < 3; ++i)
        {
            // Bind DSV for this cascade layer
            m_ctx->OMSetRenderTargets(0, nullptr, m_shadowDSV[i].Get());
            m_ctx->RSSetViewports(1, &shadowViewport);

            SetShadowCascade(i);

            // Set shader constants for this cascade
            m_ctx->VSSetConstantBuffers(0, 1, m_frameCB.GetAddressOf());
            m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            m_ctx->VSSetConstantBuffers(3, 1, m_shadowCascadeCB.GetAddressOf());

            m_ctx->RSSetState(m_rsNoCull.Get());
            const FLOAT noBlend[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_ctx->OMSetBlendState(nullptr, noBlend, 0xffffffffu);
            m_ctx->OMSetDepthStencilState(m_depthReverseZ.Get(), 0);

            // Clear only this layer (the DSV array layer)
            m_ctx->ClearDepthStencilView(m_shadowDSV[i].Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);

            doSpecies(0, m_cull.treeLod[2], treeShadowDist, i);
            doSpecies(1, m_cull.rockLod[1], rockShadowDist, i);
        }

        // Restore state.
        m_ctx->OMSetRenderTargets(oldRTV ? 1u : 0u, oldRTV ? &oldRTV : nullptr, oldDSV);
        if (oldViewportCount > 0)
            m_ctx->RSSetViewports(oldViewportCount, &oldViewport);
        m_ctx->RSSetState(oldRasterizer);
        m_ctx->OMSetDepthStencilState(oldDepthState, oldStencilRef);
        m_ctx->OMSetBlendState(oldBlendState, oldBlendFactor, oldSampleMask);
        m_ctx->IASetInputLayout(nullptr);
        m_ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
        ID3D11Buffer* noVertexBuffer = nullptr;
        const UINT noStride = 0;
        const UINT noOffset = 0;
        m_ctx->IASetVertexBuffers(0, 1, &noVertexBuffer, &noStride, &noOffset);

        if (oldRTV) oldRTV->Release();
        if (oldDSV) oldDSV->Release();
        if (oldRasterizer) oldRasterizer->Release();
        if (oldDepthState) oldDepthState->Release();
        if (oldBlendState) oldBlendState->Release();
    }

    void Renderer::RenderShadowPass(const SceneObject* objects, int count,
        const SceneObject* gridSourceObjects, int gridMode,
        double gridOffX, double gridOffY, double gridOffZ)
    {
        if (!m_enableShadows || !ShadowsAvailable()) return;

        // Save the active viewport state so this depth-only pass can run before
        // the scene color pass without leaking state into the editor renderer.
        ID3D11RenderTargetView* oldRTV = nullptr;
        ID3D11DepthStencilView* oldDSV = nullptr;
        m_ctx->OMGetRenderTargets(1, &oldRTV, &oldDSV);
        ID3D11RasterizerState* oldRasterizer = nullptr;
        m_ctx->RSGetState(&oldRasterizer);
        ID3D11DepthStencilState* oldDepthState = nullptr;
        UINT oldStencilRef = 0;
        m_ctx->OMGetDepthStencilState(&oldDepthState, &oldStencilRef);
        ID3D11BlendState* oldBlendState = nullptr;
        FLOAT oldBlendFactor[4] = {};
        UINT oldSampleMask = 0xffffffffu;
        m_ctx->OMGetBlendState(&oldBlendState, oldBlendFactor, &oldSampleMask);
        UINT oldViewportCount = 1;
        D3D11_VIEWPORT oldViewport = {};
        m_ctx->RSGetViewports(&oldViewportCount, &oldViewport);

        // The previous frame may have left this map bound for sampling. Remove
        // that binding before attaching the same texture as a depth target.
        ID3D11ShaderResourceView* noShadowMap = nullptr;
        m_ctx->PSSetShaderResources(2, 1, &noShadowMap);

        // Render reverse-Z depth at the map's own resolution, now with cascades.
        D3D11_VIEWPORT shadowViewport = { 0.0f, 0.0f,
            static_cast<float>(m_shadowSize), static_cast<float>(m_shadowSize), 0.0f, 1.0f };

        auto markCascade = [&](int cascade, bool begin)
        {
            if (m_activeGpuTimingSlot < 0)
                return;
            GpuTimingReadback& slot = m_gpuTimingReadbacks[static_cast<size_t>(m_activeGpuTimingSlot)];
            MarkGpuTimingTimestamp(begin ? slot.cascadeStart[cascade].Get() : slot.cascadeEnd[cascade].Get());
        };

        // Spatial-grid reuse (M02.W02 phase 2): per-cascade candidate supersets
        // from the same grid as the color prefilter. Shadow caster tests are
        // stateless per object, so caster sets/tris are identical when active;
        // the color max-distance profile does not apply inside cascades.
        const bool shadowGridActive = m_sceneGridEnabled && objects && count > 0 &&
            gridSourceObjects && EnsureSceneGrid(gridSourceObjects, count, gridMode);

        for (int i = 0; i < 3; ++i)
        {
            markCascade(i, true);
            // Bind DSV for this cascade layer
            m_ctx->OMSetRenderTargets(0, nullptr, m_shadowDSV[i].Get());
            m_ctx->RSSetViewports(1, &shadowViewport);

            SetShadowCascade(i);

            // Set shader constants for this cascade
            m_ctx->VSSetConstantBuffers(0, 1, m_frameCB.GetAddressOf());
            m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
            m_ctx->VSSetConstantBuffers(3, 1, m_shadowCascadeCB.GetAddressOf());

            m_ctx->RSSetState(m_rsNoCull.Get());
            const FLOAT noBlend[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_ctx->OMSetBlendState(nullptr, noBlend, 0xffffffffu);
            m_ctx->OMSetDepthStencilState(m_depthReverseZ.Get(), 0);

            // Clear only this layer (the DSV array layer)
            if (!(m_worldMode && m_worldVegetationEnabled && m_world))
                m_ctx->ClearDepthStencilView(m_shadowDSV[i].Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);

            // Shader/layout binding is deferred to submission below: imported casters
            // batch instanced (VSShadowInst), primitives submit per-object (VSShadow).
            // A pixel shader is unnecessary for opaque depth-only batches.

            if (objects && count > 0)
            {
                const Frustum shadowFrustum = Frustum::FromViewProj(m_shadowCascadeData.shadowVPs[i]);
                std::vector<int> shadowCandidates;
                if (shadowGridActive)
                {
                    shadowCandidates = QuerySceneGrid(shadowFrustum, Vec3(), gridOffX, gridOffY, gridOffZ, 0.0f, false);
                    m_stats.sceneGridShadowCandidates[i] = static_cast<uint32_t>(shadowCandidates.size());
                }
                const UINT stride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
                const UINT offset = 0;

                // --- Batched caster collection (imported meshes) ---
                // Group casters by (mesh, geometry level, material, cutout) and submit
                // one instanced draw per batch instead of per-object CB updates + draws.
                // Primitive casters keep the per-object path (few, and shapes differ).
                struct ShadowCasterEntry
                {
                    ShadowInstanceGPU gpu;
                    uint32_t objectIndex = 0; // fallback submission needs the source object
                };
                struct ShadowCasterBatch
                {
                    const CLODMesh* mesh = nullptr; // stable map-node identity (no string copies)
                    int materialId = 0;
                    int cutLevel = -1; // -1 = source geometry, >=0 = hierarchy level cut
                    bool cutout = false;
                    ID3D11Buffer* vertexBuffer = nullptr;
                    ID3D11Buffer* indexBuffer = nullptr;
                    UINT indexCount = 0;
                    UINT startIndex = 0;
                    INT baseVertex = 0;
                    std::vector<ShadowCasterEntry> entries;
                };
                struct ShadowBatchKey
                {
                    const CLODMesh* mesh = nullptr;
                    int materialId = 0;
                    int cutLevel = -1;
                    bool cutout = false;
                    bool operator==(const ShadowBatchKey& o) const
                    {
                        return mesh == o.mesh && materialId == o.materialId && cutLevel == o.cutLevel &&
                            cutout == o.cutout;
                    }
                };
                struct ShadowBatchKeyHash
                {
                    size_t operator()(const ShadowBatchKey& k) const
                    {
                        size_t h = std::hash<const void*>{}(k.mesh);
                        auto mix = [&](size_t v) { h ^= v + 0x9e3779b9 + (h << 6) + (h >> 2); };
                        mix(std::hash<int>{}(k.materialId));
                        mix(std::hash<int>{}(k.cutLevel));
                        mix(std::hash<bool>{}(k.cutout));
                        return h;
                    }
                };
                std::vector<ShadowCasterBatch> shadowBatches;
                shadowBatches.reserve(64);
                std::unordered_map<ShadowBatchKey, size_t, ShadowBatchKeyHash> shadowBatchLookup;
                shadowBatchLookup.reserve(64);
                const bool shadowInstancingAvailable = m_vsShadowInst && m_ilShadowInst && m_psShadow;

                auto submitShadowPerObject = [&](const SceneObject& object, ID3D11Buffer* vb, ID3D11Buffer* ib,
                    UINT idxCount, UINT startIdx, INT baseVert, bool rootGeom,
                    int cutLevel = -1, const CLODMesh* cutMesh = nullptr)
                {
                    const PBRMaterialRecord& mat = GetMaterialRecord(object.matId);
                    const float cutoffValue = std::isfinite(object.alphaCutoff) ? std::clamp(object.alphaCutoff, 0.0f, 1.0f) : 0.0f;
                    const bool cut = !rootGeom && cutoffValue > 0.0f &&
                        GetTextureSRV(mat.textures.albedo) != nullptr;
                    m_ctx->VSSetShader(m_vsShadow.Get(), nullptr, 0);
                    m_ctx->IASetInputLayout(m_ilShadow.Get());
                    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    m_ctx->PSSetShader(cut ? m_psShadow.Get() : nullptr, nullptr, 0);
                    if (cut)
                    {
                        m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                        m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
                        BindMaterialForDraw(object.matId);
                    }
                    m_object = object;
                    UpdateObjectCB();
                    m_ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
                    m_ctx->IASetIndexBuffer(ib, DXGI_FORMAT_R32_UINT, 0);
                    uint64_t drawnTriangles = 0;
                    if (cutLevel >= 0 && cutMesh &&
                        static_cast<size_t>(cutLevel) < cutMesh->levelCutClusters.size())
                    {
                        for (uint32_t clusterIndex : cutMesh->levelCutClusters[static_cast<size_t>(cutLevel)])
                        {
                            if (clusterIndex >= cutMesh->hierarchy.hierarchy.clusters.size())
                                continue;
                            const clod::MeshCluster& cluster = cutMesh->hierarchy.hierarchy.clusters[clusterIndex];
                            if (cluster.indexCount == 0)
                                continue;
                            m_ctx->DrawIndexed(cluster.indexCount, cluster.firstIndex, cluster.baseVertex);
                            ++m_stats.drawCalls;
                            ++m_stats.shadowDraws[i];
                            drawnTriangles += cluster.indexCount / 3;
                        }
                    }
                    else
                    {
                        m_ctx->DrawIndexed(idxCount, startIdx, baseVert);
                        ++m_stats.drawCalls;
                        ++m_stats.shadowDraws[i];
                        drawnTriangles = idxCount / 3;
                    }
                    ++m_stats.shadowCasters[i];
                    m_stats.shadowTriangles[i] += drawnTriangles;
                    if (rootGeom)
                        ++m_stats.shadowLodRootDraws;
                    m_stats.triangles += drawnTriangles;
                };
                const size_t shadowScanTotal = shadowGridActive
                    ? shadowCandidates.size() : static_cast<size_t>(count);
                for (size_t scanIdx = 0; scanIdx < shadowScanTotal; ++scanIdx)
                {
                    const int j = shadowGridActive ? shadowCandidates[scanIdx] : static_cast<int>(scanIdx);
                    const SceneObject& object = objects[j];
                    const float opacity = std::isfinite(object.opacity)
                        ? std::clamp(object.opacity, 0.0f, 1.0f) : 1.0f;
                    const float alphaCutoff = std::isfinite(object.alphaCutoff)
                        ? std::clamp(object.alphaCutoff, 0.0f, 1.0f) : 0.0f;
                    if (!object.cast || opacity <= 0.0f) continue;
                    // Shadow-specific visibility, independent of the main camera: test
                    // world bounds against THIS cascade's light frustum. Objects outside
                    // the main view can still cast; objects outside the cascade cannot.
                    Vec3 worldMin(0.0f, 0.0f, 0.0f), worldMax(0.0f, 0.0f, 0.0f);
                    bool haveBounds = false;
                    const CLODMesh* shadowMesh = nullptr;
                    if (!object.meshAssetPath.empty())
                    {
                        shadowMesh = ResolveObjectMesh(object, j);
                        if (shadowMesh)
                        {
                            if (shadowMesh->hasLocalBounds)
                            {
                                Renderer_TransformAABB(object.world, shadowMesh->localBoundsMin,
                                    shadowMesh->localBoundsMax, worldMin, worldMax);
                                haveBounds = true;
                            }
                        }
                    }
                    else
                    {
                        Vec3 lmin(-0.5f, -0.5f, -0.5f), lmax(0.5f, 0.5f, 0.5f);
                        if (object.meshIndex == PRIM_PLANE) { lmin.y = -0.01f; lmax.y = 0.01f; }
                        else if (object.meshIndex == PRIM_CAPSULE || object.meshIndex == PRIM_CYLINDER) { lmin.y = -1.0f; lmax.y = 1.0f; }
                        Renderer_TransformAABB(object.world, lmin, lmax, worldMin, worldMax);
                        haveBounds = true;
                    }
                    if (haveBounds)
                    {
                        if (!shadowFrustum.IntersectsAABB(worldMin, worldMax))
                        {
                            ++m_stats.shadowCulledFrustum[i];
                            continue;
                        }
                        // Far-cascade tiny-caster skip: a caster smaller than roughly one
                        // texel of this cascade cannot form a stable shadow feature, so
                        // submitting its full triangles only burns vertex time. Cascade 0
                        // (near, ~4cm texels) never skips; thresholds scale with texel size
                        // (cascade 1 ~15cm, cascade 2 ~36cm at the default 2048 map).
                        if (m_shadowLodEnabled && i >= 1)
                        {
                            const float texelWorld = m_shadowCascadeTexelWorld[i];
                            if (texelWorld > 0.0f && std::isfinite(texelWorld))
                            {
                                const float radiusWorld = 0.5f * Length(worldMax - worldMin);
                                const float threshold = (i == 2 ? 1.0f : 0.6f) * texelWorld;
                                if (radiusWorld < threshold)
                                {
                                    ++m_stats.shadowCulledTiny[i];
                                    continue;
                                }
                            }
                        }
                    }

                    ID3D11Buffer* vertexBuffer = nullptr;
                    ID3D11Buffer* indexBuffer = nullptr;
                    UINT indexCount = 0;
                    UINT startIndex = 0;
                    INT baseVertex = 0;
                    bool useRootGeometry = false; // true iff a hierarchy level cut is selected
                    int shadowCutLevel = -1;      // -1 = source geometry, >=0 = level cut
                    if (!object.meshAssetPath.empty())
                    {
                        if (!shadowMesh || !shadowMesh->sourceVertexBuffer || !shadowMesh->sourceIndexBuffer)
                            continue;
                        vertexBuffer = shadowMesh->sourceVertexBuffer.Get();
                        indexBuffer = shadowMesh->sourceIndexBuffer.Get();
                        indexCount = shadowMesh->sourceIndexCount;
                        // Shadow LOD (cascades 1-2): builder geometric errors are loose
                        // worst-case bounds (oak root = 15.8m), so a strict half-texel
                        // rule never selects and cascade 2 regressed to source. Calibrated
                        // policy measured against captures: cascade 2 always takes the
                        // root cut (texel ~36cm; PCF-softened silhouettes verified
                        // correct in editor captures); cascade 1 takes the coarsest cut
                        // under a 1.0m world-error bound (texel ~15cm). Cascade 0 keeps
                        // full source geometry (near detail + cutout correctness).
                        if (m_shadowLodEnabled && i >= 1 && shadowMesh->hierarchyReady &&
                            shadowMesh->vertexBuffer && shadowMesh->indexBuffer &&
                            !shadowMesh->levelCutClusters.empty() &&
                            shadowMesh->levelCutMaxError.size() == shadowMesh->levelCutClusters.size() &&
                            shadowMesh->levelCutTriangles.size() == shadowMesh->levelCutClusters.size())
                        {
                            const int levelCount = static_cast<int>(shadowMesh->levelCutClusters.size());
                            if (i == 2)
                            {
                                if (levelCount > 1)
                                    shadowCutLevel = 0; // root cut
                            }
                            else
                            {
                                // Projected-size root routing: height in cascade-1
                                // texels below threshold -> root cut directly. The
                                // world-error bound below never selects oak root
                                // (loose 15.8m bound); projected size is the honest
                                // far-field test, as in the color impostor routing.
                                if (m_shadowCascade1RootTexels > 0.0f && levelCount > 1 && haveBounds)
                                {
                                    const float texelWorld1 = m_shadowCascadeTexelWorld[1];
                                    const float heightWorld = worldMax.y - worldMin.y;
                                    if (texelWorld1 > 0.0f && std::isfinite(texelWorld1) &&
                                        std::isfinite(heightWorld) && heightWorld > 0.0f)
                                    {
                                        const float projTexels = heightWorld / texelWorld1;
                                        const uint64_t shKey = HashCLODSelectionKeyStatic(true, static_cast<uint32_t>(j), object.meshAssetPath);
                                        CLODObjectSelectionState& shState = GetCLODSelectionState(shKey);
                                        const float enterTex = m_shadowCascade1RootTexels;
                                        const float stayTex = enterTex * 1.4f;
                                        if (projTexels < (shState.shadowCascade1Root ? stayTex : enterTex))
                                        {
                                            shState.shadowCascade1Root = true;
                                            shadowCutLevel = 0; // root cut (projected-size impostor shadow)
                                        }
                                        else
                                        {
                                            shState.shadowCascade1Root = false;
                                        }
                                    }
                                }
                                const double a = object.world.m[0][0], b = object.world.m[0][1], c = object.world.m[0][2];
                                const double d = object.world.m[1][0], e = object.world.m[1][1], f = object.world.m[1][2];
                                const double g = object.world.m[2][0], h = object.world.m[2][1], ii = object.world.m[2][2];
                                const double sMax = (std::max)({ std::sqrt(a*a + b*b + c*c), std::sqrt(d*d + e*e + f*f), std::sqrt(g*g + h*h + ii*ii) });
                                if (shadowCutLevel < 0 && std::isfinite(sMax) && sMax > 1.0e-8)
                                {
                                    const double kCascade1MaxWorldError = static_cast<double>(m_shadowCascade1MaxWorldError); // meters, calibrated/profiled
                                    for (int level = 0; level < levelCount; ++level)
                                    {
                                        const float levelError = shadowMesh->levelCutMaxError[static_cast<size_t>(level)];
                                        if (!std::isfinite(levelError) || levelError < 0.0f)
                                            break;
                                        if (static_cast<double>(levelError) * sMax < kCascade1MaxWorldError)
                                        {
                                            if (level < levelCount - 1)
                                                shadowCutLevel = level;
                                            break; // leaf level (or no fit): keep source
                                        }
                                    }
                                }
                            }
                        }
                        if (shadowCutLevel >= 0)
                        {
                            vertexBuffer = shadowMesh->vertexBuffer.Get();
                            indexBuffer = shadowMesh->indexBuffer.Get();
                            indexCount = static_cast<UINT>(shadowMesh->levelCutTriangles[static_cast<size_t>(shadowCutLevel)] * 3);
                            useRootGeometry = true;
                        }
                    }
                    else
                    {
                        const int prim = object.meshIndex;
                        if (prim < 0 || prim >= PRIM_COUNT || !m_meshVB[prim] || !m_meshIB[prim])
                            continue;
                        vertexBuffer = m_meshVB[prim].Get();
                        indexBuffer = m_meshIB[prim].Get();
                        indexCount = m_meshIdxCount[prim];
                    }

                    if (!vertexBuffer || !indexBuffer || indexCount == 0)
                        continue;

                    // Alpha cutout only on source geometry: root vertices carry uv=(0,0),
                    // so cutout-testing them would sample texel (0,0) (see RenderCLODMesh).
                    const PBRMaterialRecord& shadowMat = GetMaterialRecord(object.matId);
                    const bool cutout = !useRootGeometry && alphaCutoff > 0.0f &&
                        GetTextureSRV(shadowMat.textures.albedo) != nullptr;

                    if (!object.meshAssetPath.empty() && shadowInstancingAvailable)
                    {
                        // Batch imported casters by (mesh, geometry, material, cutout).
                        ShadowBatchKey key;
                        key.mesh = shadowMesh;
                        key.materialId = object.matId;
                        key.cutLevel = shadowCutLevel;
                        key.cutout = cutout;
                        auto it = shadowBatchLookup.find(key);
                        size_t batchIndex;
                        if (it == shadowBatchLookup.end())
                        {
                            batchIndex = shadowBatches.size();
                            ShadowCasterBatch batch;
                            batch.mesh = shadowMesh;
                            batch.materialId = object.matId;
                            batch.cutLevel = shadowCutLevel;
                            batch.cutout = cutout;
                            batch.vertexBuffer = vertexBuffer;
                            batch.indexBuffer = indexBuffer;
                            batch.indexCount = indexCount;
                            batch.startIndex = startIndex;
                            batch.baseVertex = baseVertex;
                            shadowBatches.push_back(std::move(batch));
                            shadowBatchLookup.emplace(std::move(key), batchIndex);
                        }
                        else
                        {
                            batchIndex = it->second;
                        }
                        ShadowCasterEntry entry;
                        entry.gpu.world = object.world;
                        entry.gpu.cutoff = cutout ? alphaCutoff : 0.0f;
                        entry.gpu.pad0 = entry.gpu.pad1 = entry.gpu.pad2 = 0.0f;
                        entry.objectIndex = static_cast<uint32_t>(j);
                        shadowBatches[batchIndex].entries.push_back(entry);
                        continue;
                    }

                    submitShadowPerObject(object, vertexBuffer, indexBuffer, indexCount, startIndex, baseVertex, useRootGeometry);
                }

                // Submit batched casters: one instanced draw per (mesh, geometry, material).
                for (ShadowCasterBatch& batch : shadowBatches)
                {
                    if (batch.entries.empty() || !batch.vertexBuffer || !batch.indexBuffer || batch.indexCount == 0)
                        continue;
                    ++m_stats.shadowBatches[i];
                    const PBRMaterialRecord& batchMat = GetMaterialRecord(batch.materialId);
                    size_t begin = 0;
                    while (begin < batch.entries.size())
                    {
                        const UINT chunk = static_cast<UINT>(batch.entries.size() - begin);
                        D3D11_MAPPED_SUBRESOURCE mapped = {};
                        const bool uploaded = EnsureShadowInstanceCapacity(chunk) &&
                            SUCCEEDED(m_ctx->Map(m_shadowInstanceBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
                        if (!uploaded)
                        {
                            // Safe fallback: per-object submission for the remainder.
                            for (size_t e = begin; e < batch.entries.size(); ++e)
                                submitShadowPerObject(objects[batch.entries[e].objectIndex], batch.vertexBuffer,
                                    batch.indexBuffer, batch.indexCount, batch.startIndex, batch.baseVertex,
                                    batch.cutLevel >= 0, batch.cutLevel, batch.mesh);
                            break;
                        }
                        auto* dst = static_cast<ShadowInstanceGPU*>(mapped.pData);
                        for (UINT n = 0; n < chunk; ++n)
                            dst[n] = batch.entries[begin + n].gpu;
                        m_ctx->Unmap(m_shadowInstanceBuffer.Get(), 0);

                        // Per-batch material constants (flags/UV state for PSShadow).
                        if (SUCCEEDED(m_ctx->Map(m_objectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                        {
                            ObjectCB* cb = static_cast<ObjectCB*>(mapped.pData);
                            cb->world = Identity();
                            cb->normalMat = Identity();
                            cb->objColor = Vec4(1, 1, 1, 1);
                            cb->hasTex = (batchMat.textures.albedo > 0) ? 1.0f : 0.0f;
                            cb->recvShadow = 1.0f;
                            cb->lodDither = 1.0f;
                            cb->lodDitherMode = 0.0f;
                            cb->alphaCutoff = 0.0f; // per-instance cutoff via INSTCUT varying
                            cb->roughnessFactor = batchMat.roughnessFactor;
                            cb->metallicFactor = batchMat.metallicFactor;
                            cb->aoStrength = batchMat.aoStrength;
                            cb->normalScale = batchMat.normalScale;
                            cb->emissiveFactor = batchMat.emissiveFactor;
                            cb->materialFlags = static_cast<float>(batchMat.flags);
                            cb->padMat0 = 0.0f;
                            m_ctx->Unmap(m_objectCB.Get(), 0);
                        }
                        m_ctx->VSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                        m_ctx->PSSetConstantBuffers(1, 1, m_objectCB.GetAddressOf());
                        if (batch.cutout)
                        {
                            m_ctx->PSSetSamplers(0, 1, m_samLinear.GetAddressOf());
                            BindMaterialForDraw(batch.materialId);
                        }
                        m_ctx->VSSetShader(m_vsShadowInst.Get(), nullptr, 0);
                        m_ctx->PSSetShader(batch.cutout ? m_psShadow.Get() : nullptr, nullptr, 0);
                        m_ctx->IASetInputLayout(m_ilShadowInst.Get());
                        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                        ID3D11Buffer* vbs[2] = { batch.vertexBuffer, m_shadowInstanceBuffer.Get() };
                        const UINT strides[2] = { stride, static_cast<UINT>(sizeof(ShadowInstanceGPU)) };
                        const UINT offsets[2] = { 0, 0 };
                        m_ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
                        m_ctx->IASetIndexBuffer(batch.indexBuffer, DXGI_FORMAT_R32_UINT, 0);
                        uint64_t chunkTriangles = 0;
                        if (batch.cutLevel >= 0 && batch.mesh &&
                            static_cast<size_t>(batch.cutLevel) < batch.mesh->levelCutClusters.size())
                        {
                            // Level cut: one instanced draw per cluster in the shared cut.
                            uint64_t cutTriangles = 0;
                            for (uint32_t clusterIndex : batch.mesh->levelCutClusters[static_cast<size_t>(batch.cutLevel)])
                            {
                                if (clusterIndex >= batch.mesh->hierarchy.hierarchy.clusters.size())
                                    continue;
                                const clod::MeshCluster& cluster = batch.mesh->hierarchy.hierarchy.clusters[clusterIndex];
                                if (cluster.indexCount == 0)
                                    continue;
                                m_ctx->DrawIndexedInstanced(cluster.indexCount, chunk, cluster.firstIndex, cluster.baseVertex, 0);
                                ++m_stats.drawCalls;
                                ++m_stats.shadowDraws[i];
                                cutTriangles += cluster.indexCount / 3;
                            }
                            chunkTriangles = cutTriangles * chunk;
                        }
                        else
                        {
                            m_ctx->DrawIndexedInstanced(batch.indexCount, chunk, batch.startIndex, batch.baseVertex, 0);
                            ++m_stats.drawCalls;
                            ++m_stats.shadowDraws[i];
                            chunkTriangles = static_cast<uint64_t>(batch.indexCount / 3) * chunk;
                        }
                        m_stats.shadowCasters[i] += chunk;
                        m_stats.shadowTriangles[i] += chunkTriangles;
                        m_stats.triangles += chunkTriangles;
                        if (batch.cutLevel >= 0)
                            m_stats.shadowLodRootDraws += chunk;
                        begin += chunk;
                    }
                }
            }
            markCascade(i, false);
        }

        // Restore viewport, attachments, and fixed-function states. Main scene
        // draws set their shaders and input layout explicitly afterward.
        m_ctx->OMSetRenderTargets(oldRTV ? 1u : 0u, oldRTV ? &oldRTV : nullptr, oldDSV);
        if (oldViewportCount > 0)
            m_ctx->RSSetViewports(oldViewportCount, &oldViewport);
        m_ctx->RSSetState(oldRasterizer);
        m_ctx->OMSetDepthStencilState(oldDepthState, oldStencilRef);
        m_ctx->OMSetBlendState(oldBlendState, oldBlendFactor, oldSampleMask);
        m_ctx->IASetInputLayout(nullptr);
        m_ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
        ID3D11Buffer* noVertexBuffer = nullptr;
        const UINT noStride = 0;
        const UINT noOffset = 0;
        m_ctx->IASetVertexBuffers(0, 1, &noVertexBuffer, &noStride, &noOffset);

        if (oldRTV) oldRTV->Release();
        if (oldDSV) oldDSV->Release();
        if (oldRasterizer) oldRasterizer->Release();
        if (oldDepthState) oldDepthState->Release();
        if (oldBlendState) oldBlendState->Release();
    }

    void Renderer::CullInstances(const InstanceSet& instanceSet, const Vec4 frustumPlanes[6], const Vec3& camPos, float maxDist)
    {
        // Pre-initialize draw args buffer to safe state (InstanceCount = 0) in case of early exit.
        // Also clear the visible counter so debug readback never observes stale counts when a dispatch
        // is skipped (empty/oversized/invalid path).
        DrawArgsIndirect initDrawArgs = {};
        initDrawArgs.IndexCountPerInstance = 36;  // Cube has 36 indices per instance
        initDrawArgs.InstanceCount = 0;
        initDrawArgs.StartIndexLocation = 0;
        initDrawArgs.BaseVertexLocation = 0;
        initDrawArgs.StartInstanceLocation = 0;
        m_ctx->UpdateSubresource(m_drawArgsIndirectBuffer.Get(), 0, nullptr, &initDrawArgs, 0, 0);
        if (m_instanceCountersUAV)
        {
            const UINT clearValues[4] = {};
            m_ctx->ClearUnorderedAccessViewUint(m_instanceCountersUAV.Get(), clearValues);
        }

        const auto& instances = instanceSet.inst;
        if (instances.empty() || !m_worldMode) return;
        if (instances.size() > kMaxInstances) return;

        // Prepare instance data for GPU upload
        std::vector<InstanceGPU> gpuInstances;
        gpuInstances.reserve(instances.size());
        for (const auto& inst : instances)
        {
            InstanceGPU gpuInst = {};
            gpuInst.px = inst.px;
            gpuInst.py = inst.py;
            gpuInst.pz = inst.pz;
            gpuInst.scale = inst.scale;
            gpuInst.yaw = inst.yaw;
            gpuInst.tint = inst.tint;
            gpuInst.pad0 = inst.pad0;  // scaled species-mesh bound radius
            gpuInst.pad1 = inst.pad1;
            gpuInstances.push_back(gpuInst);
        }

        // Copy instance data to GPU buffer. D3D11_BOX uses BYTE offsets for buffers.
        if (!gpuInstances.empty())
        {
            const UINT bytes = static_cast<UINT>(gpuInstances.size() * sizeof(InstanceGPU));
            D3D11_BOX copyRect = {};
            copyRect.left = 0;
            copyRect.right = bytes;
            copyRect.top = 0;
            copyRect.bottom = 1;
            copyRect.front = 0;
            copyRect.back = 1;
            m_ctx->UpdateSubresource(m_allInstancesGPUBuffer.Get(), 0, &copyRect, gpuInstances.data(), 0, 0);
        }

        // Update constant buffer with frustum parameters
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const HRESULT hr = m_ctx->Map(m_cullParamsCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr)) return;
        auto* cb = reinterpret_cast<CullParamsCB*>(mapped.pData);
        for (int i = 0; i < 6; i++)
            cb->frustumPlanes[i] = frustumPlanes[i];
        cb->camPos = camPos;
        cb->maxInstanceDist = maxDist;
        cb->instanceCount = static_cast<uint32_t>(gpuInstances.size());
        cb->outputCapacity = static_cast<uint32_t>(gpuInstances.size());
        cb->pad0 = 0.0f;
        cb->padEnd = 0.0f;
        m_ctx->Unmap(m_cullParamsCB.Get(), 0);

        // Clear counter UAV before culling
        const UINT clearValues[4] = {};
        m_ctx->ClearUnorderedAccessViewUint(m_instanceCountersUAV.Get(), clearValues);

        // Bind resources for CSInstanceCull (legacy/debug proxy path):
        // t5 = gAllInstancesGPU (SRV)
        // u0 = gInstanceCounters (counter UAV)
        // u1 = gVisibleInstancesGPU (output UAV, raw uints)
        // u2 = gDrawArgsIndirect (UAV)
        // UAV slots must stay < 8 for D3D11 FL11.0 compute compatibility.
        ID3D11ShaderResourceView* nullSRVs[16] = {};
        ID3D11ShaderResourceView* srvs[] = { m_allInstancesGPUSRV.Get() };
        m_ctx->CSSetShaderResources(5, 1, srvs);

        ID3D11UnorderedAccessView* nullUAVs[8] = {};
        ID3D11UnorderedAccessView* uavs[] = {
            m_instanceCountersUAV.Get(),    // u0
            m_visibleInstancesGPUUAV.Get(), // u1
            m_drawArgsIndirectUAV.Get()     // u2
        };
        m_ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);

        // Set constant buffer and bind compute shader (CullParams is register b2 in HLSL).
        m_ctx->CSSetConstantBuffers(2, 1, m_cullParamsCB.GetAddressOf());
        m_ctx->CSSetShader(m_csInstanceCull.Get(), nullptr, 0);

        // Dispatch CSInstanceCull with thread group size 256
        UINT dispatchCount = static_cast<UINT>((instances.size() + 255) / 256);
        m_ctx->Dispatch(dispatchCount, 1, 1);

        // Dispatch CSWriteDrawArgs to write indirect draw args
        m_ctx->CSSetShader(m_csWriteDrawArgs.Get(), nullptr, 0);
        m_ctx->Dispatch(1, 1, 1);

        // Unbind compute UAV/SRV bindings before the graphics pass consumes them.
        // (D3D11 requires UAVs unbound before the same resources are bound as VB/SRV.)
        m_ctx->CSSetShader(nullptr, nullptr, 0);
        m_ctx->CSSetShaderResources(5, 16, nullSRVs);
        m_ctx->CSSetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, nullUAVs, nullptr);

        // Draw culled instances using cube proxy mesh. The visible-instance buffer is
        // bound as UAV during compute, then as a vertex buffer here (not simultaneously).
        {
            const UINT meshStride = sizeof(MeshVertex);  // 44 bytes: pos(3) + normal(3) + color(3) + uv(2)
            ID3D11Buffer* vertexBuffers[2] = { m_meshVB[PRIM_CUBE].Get(), m_visibleInstancesGPUBuffer.Get() };
            UINT strides[2] = { meshStride, sizeof(InstanceGPU) };  // vertex + instance
            UINT offsets[2] = { 0, 0 };
            m_ctx->VSSetShader(m_vsInst.Get(), nullptr, 0);
            m_ctx->PSSetShader(m_psObject.Get(), nullptr, 0);
            m_ctx->IASetInputLayout(m_ilInst.Get());
            m_ctx->IASetVertexBuffers(0, 2, vertexBuffers, strides, offsets);
            m_ctx->IASetIndexBuffer(m_meshIB[PRIM_CUBE].Get(), DXGI_FORMAT_R32_UINT, 0);
            m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_ctx->DrawIndexedInstancedIndirect(m_drawArgsIndirectBuffer.Get(), 0);
            m_stats.drawCalls++;
        }
    }

    bool Renderer::ReadInstanceCullDrawArgs(DrawArgsIndirect& out) const
    {
        // Debug-only diagnostic readback; not used by normal render paths.
        if (!m_dev || !m_ctx || !m_drawArgsIndirectBuffer) return false;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(DrawArgsIndirect);
        bd.Usage = D3D11_USAGE_STAGING;
        bd.BindFlags = 0;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bd.MiscFlags = 0;
        bd.StructureByteStride = 0;
        ComPtr<ID3D11Buffer> staging;
        if (FAILED(m_dev->CreateBuffer(&bd, nullptr, &staging))) return false;
        m_ctx->CopyResource(staging.Get(), m_drawArgsIndirectBuffer.Get());
        D3D11_MAPPED_SUBRESOURCE mr{};
        if (FAILED(m_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mr))) return false;
        std::memcpy(&out, mr.pData, sizeof(out));
        m_ctx->Unmap(staging.Get(), 0);
        return true;
    }

    bool Renderer::ReadInstanceCullVisibleCount(uint32_t& out) const
    {
        // Debug-only diagnostic readback; not used by normal render paths.
        if (!m_dev || !m_ctx || !m_instanceCountersBuffer) return false;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 4;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.BindFlags = 0;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bd.MiscFlags = 0;
        bd.StructureByteStride = 0;
        ComPtr<ID3D11Buffer> staging;
        if (FAILED(m_dev->CreateBuffer(&bd, nullptr, &staging))) return false;
        m_ctx->CopyResource(staging.Get(), m_instanceCountersBuffer.Get());
        D3D11_MAPPED_SUBRESOURCE mr{};
        if (FAILED(m_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mr))) return false;
        out = *static_cast<const uint32_t*>(mr.pData);
        m_ctx->Unmap(staging.Get(), 0);
        return true;
    }

    void Renderer::CullTerrainChunks(const World& w)
    {
        // CPU terrain chunk culling based on frustum and distance
        // For now, mark all chunks as visible
        if (w.hf.HasSamples())
        {
            // TODO: Implement proper frustum culling for terrain chunks
            // Each chunk is 64m x 64m, mark visible ones in m_cullResult
        }
    }

} // namespace ob








