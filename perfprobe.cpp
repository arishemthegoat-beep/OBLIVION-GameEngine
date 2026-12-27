#include "Renderer.h"
#include "OblivionGpuAdapter.h"
#include "OblivionStressAssets.h"
#include "OblivionBenchmarkStats.h"
#include "OblivionBenchmarkMemory.h"
#include <d3d11sdklayers.h>
#include <psapi.h>
#include <cstdio>
#include <cmath>
#include <chrono>
#include <thread>
#include <vector>
#include <algorithm>
#include <string>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

static void PrintStats(const char* label, const ob::RenderStats& st) {
    std::printf("=== %s ===\n", label);
    std::printf("mode=%s res=see_args drawCalls=%d terrainChunks=%u inputInstances=%llu triangles=%llu\n",
        st.worldMode ? "world" : "scene", st.drawCalls, st.terrainChunksDrawn,
        (unsigned long long)st.instances, (unsigned long long)st.triangles);
    std::printf("cellsVisible=%d/%d gpuCandidates=%u gpuCulled=%u gpuVisible=%u gpuStatsAge=%u\n",
        st.cellsVisible, st.cellsTotal, st.gpuCandidateInstances, st.gpuCulledInstances, st.visibleInstances, st.gpuStatsAgeFrames);
    std::printf("residentInstances=%llu drawCallsIndirect=%u gpuTimingAvail=%d gpuTimingAge=%u\n",
        (unsigned long long)st.gpuResidentInstances, st.drawCallsIndirect, st.gpuTimingAvailable ? 1 : 0, st.gpuTimingAgeFrames);
    std::printf("GPUms total=%.3f shadow=%.3f scene=%.3f post=%.3f\n",
        st.gpuRenderTimeMs, st.gpuShadowTimeMs, st.gpuSceneTimeMs, st.gpuPostTimeMs);
    std::printf("CPUms frame=%.3f terrain=%.3f veg=%.3f shadow=%.3f heightStream=%.3f residency=%.3f world=%.3f submit=%.3f\n",
        st.cpuFrameMs, st.cpuTerrainMs, st.cpuVegetationMs, st.cpuShadowMs, st.cpuHeightStreamingMs, st.cpuResidencyMs, st.cpuWorldMs, st.cpuSubmitMs);
    std::printf("VISIBILITY imported(submitted=%u visible=%u rendered=%u frustumCulled=%u distCulled=%u capCulled=%u) world(inputInstances=%llu residentInstances=%llu gpuVisible=%u)\n",
        st.importedInstancesSubmitted, st.importedInstancesVisible, st.importedInstancesRendered,
        st.importedInstancesFrustumCulled, st.importedInstancesDistanceCulled, st.importedCulledByCapacity,
        (unsigned long long)st.instances, (unsigned long long)st.gpuResidentInstances, st.visibleInstances);
    std::printf("GEOMETRY actualTrianglesRendered=%llu importedRenderedTriangles=%llu importedBatches=%u instDC=%u fallbackDC=%u\n",
        (unsigned long long)st.triangles, (unsigned long long)st.importedRenderedTriangles,
        st.importedBatches, st.importedInstancedDrawCalls, st.importedFallbackDrawCalls);
    std::printf("heightTiles resident=%u visible=%u/%u pendingLoads=%u uploads=%llu evictions=%llu gpuMem=%.2f/%.2fMiB\n",
        st.residentHeightGpuTiles, st.residentVisibleHeightTiles, st.requestedVisibleHeightTiles, st.pendingHeightTileLoads,
        (unsigned long long)st.heightGpuTileUploads, (unsigned long long)st.heightGpuTileEvictions,
        (double)st.heightGpuMemoryBytes/(1024.0*1024.0), (double)st.heightGpuMemoryBudgetBytes/(1024.0*1024.0));
    std::printf("worldCells resident=%u pending=%u loads=%llu evictions=%llu cpuWorld=%.2f/%.2fMiB gpuWorld=%.2f/%.2fMiB\n",
        st.residentWorldCells, st.pendingWorldCellLoads,
        (unsigned long long)st.worldCellLoads, (unsigned long long)st.worldCellEvictions,
        (double)st.worldCpuResidentBytes/(1024.0*1024.0), (double)st.worldCpuResidentBudgetBytes/(1024.0*1024.0),
        (double)st.worldGpuResidentBytes/(1024.0*1024.0), (double)st.worldGpuResidentBudgetBytes/(1024.0*1024.0));
    std::printf("uploads bytesThisFrame=%llu total=%llu rebuilds=%llu\n",
        (unsigned long long)st.gpuInstanceSourceUploadBytesThisFrame,
        (unsigned long long)st.gpuInstanceSourceUploadBytes,
        (unsigned long long)st.gpuResidencyRebuilds);
    std::printf("CLOD considered=%u rendered=%u fallback=%u visibleClusters=%u culled=%u visited=%u refined=%u transitions=%u invalid=%u levels=%u selMs=%.3f maxSSE=%.3f\n",
        st.clodObjectsConsidered, st.clodObjectsRendered, st.clodObjectsFallback,
        st.clodVisibleClusters, st.clodFrustumCulledClusters, st.clodVisitedNodes,
        st.clodRefinedNodes, st.clodTransitionNodes, st.clodInvalidSelections,
        st.clodSelectedLodLevels, st.clodSelectionCpuMs, st.clodMaxScreenSpaceError);
    std::printf("HLOD enabled=%d visible=%u requests=%u pending=%u ready=%u failures=%u renderedCells=%u batches=%u drawCalls=%u tris=%llu fallbackMissing=%u fallbackNotReady=%u rejected=%u empty=%u\n",
        st.hlodEnabled ? 1 : 0, st.hlodVisibleCandidates, st.hlodRequests, st.hlodPendingBuilds, st.hlodReadyProxies,
        st.hlodBuildFailures, st.hlodRenderedCells, st.hlodRenderedBatches, st.hlodRenderedDrawCalls,
        (unsigned long long)st.hlodRenderedTriangles, st.hlodFallbackMissing, st.hlodFallbackNotReady,
        st.hlodCoverageRejected, st.hlodEmptyCells);
    std::printf("HLOD cpuCache=%.2f/%.2fMiB gpu=%.2f/%.2fMiB evict=%llu/%llu builds=%llu resident=%u selMs=%.3f uploadMs=%.3f uploadBytes=%llu\n",
        (double)st.hlodCpuCacheBytes/(1024.0*1024.0), (double)st.hlodCpuCacheBudgetBytes/(1024.0*1024.0),
        (double)st.hlodGpuBytes/(1024.0*1024.0), (double)st.hlodGpuBudgetBytes/(1024.0*1024.0),
        (unsigned long long)st.hlodCpuCacheEvictions, (unsigned long long)st.hlodGpuEvictions,
        (unsigned long long)st.hlodCpuCacheBuilds, st.hlodGpuResident, st.hlodSelectCpuMs, st.hlodUploadCpuMs,
        (unsigned long long)st.hlodUploadBytesThisFrame);
    std::printf("ImportedInst enabled=%d submitted=%u visible=%u rendered=%u batches=%u instDC=%u fallbackDC=%u fallbackObj=%u frustumCulled=%u distCulled=%u capCulled=%u tris=%llu\n",
        st.importedInstancingEnabled ? 1 : 0, st.importedInstancesSubmitted, st.importedInstancesVisible, st.importedInstancesRendered,
        st.importedBatches, st.importedInstancedDrawCalls, st.importedFallbackDrawCalls, st.importedFallbackObjects,
        st.importedInstancesFrustumCulled, st.importedInstancesDistanceCulled, st.importedCulledByCapacity,
        (unsigned long long)st.importedRenderedTriangles);
    std::printf("ImportedInst mem/timing buf=%.2f/%.2fMiB uploadFrame=%.2fKB realloc=%llu batchMs=%.3f cullMs=%.3f submitMs=%.3f\n",
        (double)st.importedInstanceBufferBytes/(1024.0*1024.0), (double)st.importedInstanceBufferBudgetBytes/(1024.0*1024.0),
        (double)st.importedInstanceUploadBytesThisFrame/1024.0, (unsigned long long)st.importedInstanceReallocations,
        st.importedBatchCpuMs, st.importedCullCpuMs, st.importedSubmitCpuMs);
    std::printf("Texture/PBR tex=%d resident=%d pending=%d mem=%.2f/%.2fMiB peak=%.2fMiB upFrame=%.2fMiB upTotal=%.2fMiB evictFrame=%u evictTotal=%llu\n",
        st.textureCount, st.residentTextureCount, st.pendingTextureLoads,
        (double)st.textureMemoryBytes/(1024.0*1024.0), (double)st.textureMemoryBudgetBytes/(1024.0*1024.0),
        (double)st.texturePeakMemoryBytes/(1024.0*1024.0),
        (double)st.textureBytesUploadedThisFrame/(1024.0*1024.0), (double)st.textureBytesUploadedTotal/(1024.0*1024.0),
        st.textureEvictionsThisFrame, (unsigned long long)st.textureEvictionsTotal);
    std::printf("Texture/PBR2 req=%u dec=%u up=%u miss=%u fallback=%u skipBudget=%u skipSize=%u mats=%u pbrActive=%u stream=%s decodedCPU=%.2f/%.2fMiB pendingUp=%.2f/%.2fMiB\n",
        st.texturesRequestedThisFrame, st.texturesDecodedThisFrame, st.texturesUploadedThisFrame,
        st.missingMaterialTextures, st.fallbackMaterialBindings,
        st.textureUploadsSkippedByBudget, st.textureLoadsSkippedBySizeLimit,
        st.materialTableCount, st.pbrMaterialsActive, st.textureStreamingDisabled ? "OFF" : "ON",
        (double)st.textureDecodedCpuBytes/(1024.0*1024.0), (double)st.textureDecodedCpuBudgetBytes/(1024.0*1024.0),
        (double)st.texturePendingUploadBytes/(1024.0*1024.0), (double)st.texturePendingUploadBudgetBytesConfig/(1024.0*1024.0));
    std::printf("Texture/PBR3 mip full4K=%u partial=%u fallbackOnly=%u res4K=%u res2K=%u res<=1K=%u upgrades(+%u/-%u total +%llu/-%llu) deferBud=%u deferMem=%u q=%u\n",
        st.fullTexture4KResidentCount, st.partialMipResidentCount, st.texturesFallbackOnly,
        st.textureResident4KCount, st.textureResident2KCount, st.textureResident1KOrLessCount,
        st.textureResidentMipUpgradesThisFrame, st.textureResidentMipDowngradesThisFrame,
        (unsigned long long)st.textureResidentMipUpgradesTotal, (unsigned long long)st.textureResidentMipDowngradesTotal,
        st.textureMipUpgradesDeferredBudget, st.textureMipUpgradesDeferredMemory, st.textureUpgradeQueueDepth);
    std::printf("Texture/PBR4 vis visTex=%u visMat=%u visReq=%.2fMiB visRes=%.2fMiB decodeQ=%u decodeDone=%u maxDim=%u cache=%u/%u actualGPU(est)=%.2fMiB\n",
        st.textureVisibleTexturesThisFrame, st.textureUniqueMaterialsVisibleThisFrame,
        (double)st.textureVisibleRequestedBytesThisFrame/(1024.0*1024.0), (double)st.textureVisibleResidentBytesThisFrame/(1024.0*1024.0),
        st.textureDecodeJobsQueued, st.textureDecodeJobsCompletedThisFrame,
        st.textureMaxDimension, st.textureCount, st.textureMaxCacheEntries,
        (double)st.textureMemoryBytes/(1024.0*1024.0));
    std::printf("Texture/PBR5 unsupportedPbrTexDraws=%u (terrain/world-instancing/HLOD-proxy) fallbackMatBinds=%u missTex=%u\n",
        st.unsupportedPbrTexturePathDraws, st.fallbackMaterialBindings, st.missingMaterialTextures);
}

struct GpuSampleStats {
    ob::benchstats::SampleStats stats;
    ob::benchstats::SampleStats shadow;
    ob::benchstats::SampleStats scene;
    ob::benchstats::SampleStats post;
    ob::benchstats::GpuSampleValidity validity;
    uint32_t maxAcceptedAgeFrames = 8;
};

struct CpuPassStats {
    ob::benchstats::SampleStats world;
    ob::benchstats::SampleStats terrain;
    ob::benchstats::SampleStats vegetation;
    ob::benchstats::SampleStats shadow;
    ob::benchstats::SampleStats heightStreaming;
    ob::benchstats::SampleStats residency;
    ob::benchstats::SampleStats submit;
};

static GpuSampleStats SummarizeGpuSamples(const std::vector<double>& gpuMs,
    const std::vector<double>& shadowMs,
    const std::vector<double>& sceneMs,
    const std::vector<double>& postMs,
    const ob::benchstats::GpuSampleValidity& validity,
    uint32_t maxAcceptedAgeFrames) {
    GpuSampleStats out;
    out.stats = ob::benchstats::ComputeSampleStats(gpuMs);
    out.shadow = ob::benchstats::ComputeSampleStats(shadowMs);
    out.scene = ob::benchstats::ComputeSampleStats(sceneMs);
    out.post = ob::benchstats::ComputeSampleStats(postMs);
    out.validity = validity;
    out.maxAcceptedAgeFrames = maxAcceptedAgeFrames;
    return out;
}

static void PrintSummary(const char* name,
    const ob::benchstats::SampleStats& cpu,
    const GpuSampleStats& gpu,
    int frames) {
    std::printf("SUMMARY %s frames=%d\n", name, frames);
    std::printf("  CPU ms avg=%.3f median=%.3f min=%.3f max=%.3f p95=%.3f p99=%.3f 1%%lowFPS=%.2f samples=%llu\n",
        cpu.avg, cpu.median, cpu.min, cpu.max, cpu.p95, cpu.p99, cpu.onePercentLowFps,
        (unsigned long long)cpu.count);
    std::printf("  GPU ms avg=%.3f median=%.3f min=%.3f max=%.3f p95=%.3f p99=%.3f 1%%lowFPS=%.2f samples=%llu (valid samples only)\n",
        gpu.stats.avg, gpu.stats.median, gpu.stats.min, gpu.stats.max, gpu.stats.p95, gpu.stats.p99, gpu.stats.onePercentLowFps,
        (unsigned long long)gpu.stats.count);
    std::printf("  GPU validity attempted=%llu accepted=%llu rejected=%llu unavailable=%llu stale(age>%u)=%llu zeroOrInvalid=%llu disjoint=%llu readbackError=%llu disjointCounterExposed=%s\n",
        (unsigned long long)gpu.validity.attempted,
        (unsigned long long)gpu.validity.accepted,
        (unsigned long long)gpu.validity.rejected,
        (unsigned long long)gpu.validity.unavailable,
        (unsigned)gpu.maxAcceptedAgeFrames,
        (unsigned long long)gpu.validity.stale,
        (unsigned long long)gpu.validity.zeroOrInvalid,
        (unsigned long long)gpu.validity.disjoint,
        (unsigned long long)gpu.validity.readbackError,
        gpu.validity.disjointCounterExposed ? "true" : "false(renderer RenderStats has no disjoint/readback-error counters)");
}

struct FrameSampleRow {
    int frame = 0;
    double cpuMs = 0.0;
    bool gpuAccepted = false;
    double gpuMs = 0.0;
    bool gpuTimingAvailable = false;
    uint32_t gpuTimingAgeFrames = 0;
    float gpuRenderTimeMsRaw = 0.0f;
    float gpuShadowMs = 0.0f;
    float gpuSceneMs = 0.0f;
    float gpuPostMs = 0.0f;
    // CPU pass timings (renderer-reported, milliseconds)
    float cpuWorldMs = 0.0f;
    float cpuTerrainMs = 0.0f;
    float cpuVegetationMs = 0.0f;
    float cpuShadowMs = 0.0f;
    float cpuHeightStreamingMs = 0.0f;
    float cpuResidencyMs = 0.0f;
    float cpuSubmitMs = 0.0f;
    int drawCalls = 0;
    uint32_t drawCallsIndirect = 0;
    uint64_t triangles = 0;
    uint32_t terrainChunksDrawn = 0;
    uint32_t terrainChunks = 0; // alias for compatibility/readability
    uint32_t importedInstancedDrawCalls = 0;
    uint32_t importedFallbackDrawCalls = 0;
    uint32_t importedBatches = 0;
    uint32_t importedInstancesSubmitted = 0;
    uint32_t importedInstancesVisible = 0;
    uint32_t importedInstancesRendered = 0;
    uint32_t importedInstancesFrustumCulled = 0;
    uint32_t importedInstancesDistanceCulled = 0;
    uint32_t importedInstancesCapacityCulled = 0;
    uint32_t importedFallbackObjects = 0;
    uint64_t importedRenderedTriangles = 0;
    // World/vegetation culling (GPU-driven instance path)
    uint64_t worldInstancesInput = 0;
    uint64_t worldResidentInstances = 0;
    uint32_t worldVisibleInstances = 0;
    uint32_t worldGpuCandidates = 0;
    uint32_t worldGpuCulled = 0;
    // LOD/HLOD/CLOD counters
    uint32_t clodObjectsConsidered = 0;
    uint32_t clodObjectsRendered = 0;
    uint32_t clodObjectsFallback = 0;
    uint32_t clodVisibleClusters = 0;
    uint32_t clodFrustumCulledClusters = 0;
    uint32_t clodSelectedLodLevels = 0;
    uint32_t hlodRenderedCells = 0;
    uint32_t hlodRenderedBatches = 0;
    uint32_t hlodRenderedDrawCalls = 0;
    uint64_t hlodRenderedTriangles = 0;
    uint32_t hlodFallbackMissing = 0;
    uint32_t hlodFallbackNotReady = 0;
    uint32_t hlodReadyProxies = 0;
    uint32_t hlodPendingBuilds = 0;
    // Memory/streaming state at sample
    uint64_t textureMemoryBytes = 0;
    uint64_t texturePendingUploadBytes = 0;
    int residentTextureCount = 0;
    int pendingTextureLoads = 0;
    uint32_t missingMaterialTextures = 0;
};

struct CaseResult {
    std::string name;
    int warmupFrames = 0;
    int sampleFrames = 0;
    ob::benchstats::SampleStats cpu;
    GpuSampleStats gpu;
    std::vector<FrameSampleRow> rows;
    ob::RenderStats lastStats{};
    ob::benchmem::ProcessMemorySample processMemory{};
    ob::benchmem::DxgiMemorySample dxgiMemory{};
    uint32_t importedMeshCount = 0;
    uint64_t importedMeshGpuBytes = 0;
    int meshLoadOk = 0;
    int meshLoadFail = 0;
    int missingTextureBindings = 0;
};

static int g_perfprobeMeshLoadOk = 0;
static int g_perfprobeMeshLoadFail = 0;
static int g_perfprobeMissingTextureBindings = 0;

static std::string JsonPath(const std::string& s) {
    std::string out; out.reserve(s.size());
    for (char c : s) out += (c == '\\') ? '/' : c;
    return out;
}

static void WriteCaseJson(std::ostream& os, const CaseResult& r, bool last) {
    auto jn = [&](double v) -> std::string {
        if (!std::isfinite(v)) return "null";
        std::ostringstream ss; ss << std::setprecision(9) << v; return ss.str();
    };
    os << "    {\n";
    os << "      \"name\": \"" << ob::benchstats::JsonEscape(r.name) << "\",\n";
    os << "      \"warmupFrames\": " << r.warmupFrames << ",\n";
    os << "      \"sampleFrames\": " << r.sampleFrames << ",\n";
    os << "      \"cpu\": {\"avgMs\":" << jn(r.cpu.avg) << ",\"medianMs\":" << jn(r.cpu.median) << ",\"minMs\":" << jn(r.cpu.min) << ",\"maxMs\":" << jn(r.cpu.max) << ",\"p95Ms\":" << jn(r.cpu.p95) << ",\"p99Ms\":" << jn(r.cpu.p99) << ",\"onePercentLowFps\":" << jn(r.cpu.onePercentLowFps) << ",\"samples\":" << r.cpu.count << "},\n";
    os << "      \"gpu\": {\"avgMs\":" << jn(r.gpu.stats.avg) << ",\"medianMs\":" << jn(r.gpu.stats.median) << ",\"minMs\":" << jn(r.gpu.stats.min) << ",\"maxMs\":" << jn(r.gpu.stats.max) << ",\"p95Ms\":" << jn(r.gpu.stats.p95) << ",\"p99Ms\":" << jn(r.gpu.stats.p99) << ",\"onePercentLowFps\":" << jn(r.gpu.stats.onePercentLowFps) << ",\"validSamples\":" << r.gpu.stats.count
       << ",\"attemptedSamples\":" << r.gpu.validity.attempted
       << ",\"acceptedSamples\":" << r.gpu.validity.accepted
       << ",\"rejectedSamples\":" << r.gpu.validity.rejected
       << ",\"unavailableSamples\":" << r.gpu.validity.unavailable
       << ",\"staleSamples\":" << r.gpu.validity.stale
       << ",\"zeroOrInvalidSamples\":" << r.gpu.validity.zeroOrInvalid
       << ",\"disjointSamples\":" << r.gpu.validity.disjoint
       << ",\"readbackErrorSamples\":" << r.gpu.validity.readbackError
       << ",\"disjointCounterExposed\":" << (r.gpu.validity.disjointCounterExposed ? "true" : "false")
       << ",\"maxAcceptedAgeFrames\":" << r.gpu.maxAcceptedAgeFrames << "},\n";
    os << "      \"gpuShadow\": {\"avgMs\":" << jn(r.gpu.shadow.avg) << ",\"medianMs\":" << jn(r.gpu.shadow.median) << ",\"minMs\":" << jn(r.gpu.shadow.min) << ",\"maxMs\":" << jn(r.gpu.shadow.max) << ",\"p95Ms\":" << jn(r.gpu.shadow.p95) << ",\"p99Ms\":" << jn(r.gpu.shadow.p99) << ",\"onePercentLowFps\":" << jn(r.gpu.shadow.onePercentLowFps) << ",\"samples\":" << r.gpu.shadow.count << "},\n";
    os << "      \"gpuScene\": {\"avgMs\":" << jn(r.gpu.scene.avg) << ",\"medianMs\":" << jn(r.gpu.scene.median) << ",\"minMs\":" << jn(r.gpu.scene.min) << ",\"maxMs\":" << jn(r.gpu.scene.max) << ",\"p95Ms\":" << jn(r.gpu.scene.p95) << ",\"p99Ms\":" << jn(r.gpu.scene.p99) << ",\"onePercentLowFps\":" << jn(r.gpu.scene.onePercentLowFps) << ",\"samples\":" << r.gpu.scene.count << "},\n";
    os << "      \"gpuPost\": {\"avgMs\":" << jn(r.gpu.post.avg) << ",\"medianMs\":" << jn(r.gpu.post.median) << ",\"minMs\":" << jn(r.gpu.post.min) << ",\"maxMs\":" << jn(r.gpu.post.max) << ",\"p95Ms\":" << jn(r.gpu.post.p95) << ",\"p99Ms\":" << jn(r.gpu.post.p99) << ",\"onePercentLowFps\":" << jn(r.gpu.post.onePercentLowFps) << ",\"samples\":" << r.gpu.post.count << "},\n";

    os << "      \"gpuSemantics\": {\"timingSource\":\"D3D11 timestamp/disjoint queries polled with DO_NOT_FLUSH\",\"cpuFallbackUsed\":false,\"delayedSamplePolicy\":\"accept valid samples with age<=maxAcceptedAgeFrames\",\"disjointCounterSource\":\"" << (r.gpu.validity.disjointCounterExposed ? "observed" : "not_exposed_by_renderer_RenderStats") << "\"},\n";
    os << "      \"memory\": {\n";
    os << "        \"process\": {\"available\":" << (r.processMemory.available ? "true" : "false") << ",\"workingSetBytes\":" << r.processMemory.workingSetBytes << ",\"privateBytes\":" << r.processMemory.privateBytes << ",\"pagefileBytes\":" << r.processMemory.pagefileBytes << ",\"note\":\"" << ob::benchstats::JsonEscape(r.processMemory.note) << "\"},\n";
    os << "        \"dxgiAdapterLocal\": {\"available\":" << (r.dxgiMemory.available ? "true" : "false") << ",\"name\":\"" << ob::benchstats::JsonEscape(r.dxgiMemory.name) << "\",\"budgetBytes\":" << r.dxgiMemory.localBudgetBytes << ",\"currentUsageBytes\":" << r.dxgiMemory.localCurrentUsageBytes << ",\"availableForReservationBytes\":" << r.dxgiMemory.localAvailableForReservationBytes << ",\"currentReservationBytes\":" << r.dxgiMemory.localCurrentReservationBytes << ",\"nonLocalBudgetBytes\":" << r.dxgiMemory.nonLocalBudgetBytes << ",\"nonLocalCurrentUsageBytes\":" << r.dxgiMemory.nonLocalCurrentUsageBytes << ",\"note\":\"" << ob::benchstats::JsonEscape(r.dxgiMemory.note) << "\"},\n";
    os << "        \"assets\": {\"importedMeshCount\":" << r.importedMeshCount << ",\"importedMeshGpuBytesEstimate\":" << r.importedMeshGpuBytes << ",\"meshLoadOk\":" << r.meshLoadOk << ",\"meshLoadFail\":" << r.meshLoadFail << ",\"missingTextureBindings\":" << r.missingTextureBindings << "},\n";
    const auto& st = r.lastStats;
    os << "        \"engineEstimated\": {"
       << "\"textureMemoryBytesEstimate\":" << st.textureMemoryBytes
       << ",\"textureBudgetBytes\":" << st.textureMemoryBudgetBytes
       << ",\"texturePeakBytesEstimate\":" << st.texturePeakMemoryBytes
       << ",\"renderTargetMemoryBytesEstimate\":" << st.renderTargetMemoryBytes
       << ",\"gpuCullingBufferBytesEstimate\":" << st.gpuCullingBufferBytes
       << ",\"worldGpuResidentBytesEstimate\":" << st.worldGpuResidentBytes
       << ",\"heightGpuMemoryBytesEstimate\":" << st.heightGpuMemoryBytes
       << ",\"texturePendingUploadBytesEstimate\":" << st.texturePendingUploadBytes
       << ",\"textureDecodedCpuBytesEstimate\":" << st.textureDecodedCpuBytes
       << ",\"residentTextureCount\":" << st.residentTextureCount
       << ",\"pendingTextureLoads\":" << st.pendingTextureLoads
       << ",\"missingMaterialTextures\":" << st.missingMaterialTextures
       << ",\"totalTextureLoads\":" << st.totalTextureLoads
       << ",\"hlodCpuCacheBytesEstimate\":" << st.hlodCpuCacheBytes
       << ",\"hlodGpuBytesEstimate\":" << st.hlodGpuBytes
       << ",\"hlodPendingBuilds\":" << st.hlodPendingBuilds
       << "}\n";
    os << "      },\n";
    os << "      \"visibilityGeometry\": {\n";
    os << "        \"drawCalls\":" << st.drawCalls << ",\"drawCallsIndirect\":" << st.drawCallsIndirect << ",\"trianglesActualRendered\":" << st.triangles
       << ",\"terrainChunksDrawn\":" << st.terrainChunksDrawn
       << ",\"importedInstancesSubmitted\":" << st.importedInstancesSubmitted
       << ",\"importedInstancesVisible\":" << st.importedInstancesVisible
       << ",\"importedInstancesRendered\":" << st.importedInstancesRendered
       << ",\"importedInstancesFrustumCulled\":" << st.importedInstancesFrustumCulled
       << ",\"importedInstancesDistanceCulled\":" << st.importedInstancesDistanceCulled
       << ",\"importedInstancesCapacityCulled\":" << st.importedCulledByCapacity
       << ",\"importedBatches\":" << st.importedBatches
       << ",\"importedInstancedDrawCalls\":" << st.importedInstancedDrawCalls
       << ",\"importedFallbackDrawCalls\":" << st.importedFallbackDrawCalls
       << ",\"importedFallbackObjects\":" << st.importedFallbackObjects
       << ",\"importedRenderedTrianglesActual\":" << st.importedRenderedTriangles
       << ",\"worldInstancesInput\":" << st.instances
       << ",\"worldResidentInstances\":" << st.gpuResidentInstances
       << ",\"worldVisibleInstances\":" << st.visibleInstances
       << ",\"worldGpuCandidateInstances\":" << st.gpuCandidateInstances
       << ",\"worldGpuCulledInstances\":" << st.gpuCulledInstances
       << ",\"clodObjectsConsidered\":" << st.clodObjectsConsidered
       << ",\"clodObjectsRendered\":" << st.clodObjectsRendered
       << ",\"clodObjectsFallback\":" << st.clodObjectsFallback
       << ",\"clodVisibleClusters\":" << st.clodVisibleClusters
       << ",\"clodFrustumCulledClusters\":" << st.clodFrustumCulledClusters
       << ",\"clodSelectedLodLevels\":" << st.clodSelectedLodLevels
       << ",\"hlodRenderedCells\":" << st.hlodRenderedCells
       << ",\"hlodRenderedBatches\":" << st.hlodRenderedBatches
       << ",\"hlodRenderedDrawCalls\":" << st.hlodRenderedDrawCalls
       << ",\"hlodRenderedTriangles\":" << st.hlodRenderedTriangles
       << ",\"hlodFallbackMissing\":" << st.hlodFallbackMissing
       << ",\"hlodFallbackNotReady\":" << st.hlodFallbackNotReady
       << ",\"hlodReadyProxies\":" << st.hlodReadyProxies
       << ",\"hlodPendingBuilds\":" << st.hlodPendingBuilds
       << ",\"geometryCountersSemantics\":\"actual rendered counters from renderer stats; imported* are submitted/visible/rendered split; triangles are actual rendered triangle counters; LOD/HLOD counters are renderer-reported actual counters\"\n";
    os << "      },\n";
    os << "      \"rawFrameSamples\": [\n";
    for (size_t i = 0; i < r.rows.size(); ++i) {
        const auto& s = r.rows[i];
        os << "        {\"frame\":" << s.frame << ",\"cpuMs\":" << jn(s.cpuMs)
           << ",\"gpuAccepted\":" << (s.gpuAccepted ? "true" : "false")
           << ",\"gpuMs\":" << (s.gpuAccepted ? jn(s.gpuMs) : "null")
           << ",\"gpuTimingAvailable\":" << (s.gpuTimingAvailable ? "true" : "false")
           << ",\"gpuTimingAgeFrames\":" << s.gpuTimingAgeFrames
           << ",\"gpuRenderTimeMsRaw\":" << jn((double)s.gpuRenderTimeMsRaw)
           << ",\"gpuShadowMs\":" << jn((double)s.gpuShadowMs)
           << ",\"gpuSceneMs\":" << jn((double)s.gpuSceneMs)
           << ",\"gpuPostMs\":" << jn((double)s.gpuPostMs)
           << ",\"cpuWorldMs\":" << jn((double)s.cpuWorldMs)
           << ",\"cpuTerrainMs\":" << jn((double)s.cpuTerrainMs)
           << ",\"cpuVegetationMs\":" << jn((double)s.cpuVegetationMs)
           << ",\"cpuShadowMs\":" << jn((double)s.cpuShadowMs)
           << ",\"cpuHeightStreamingMs\":" << jn((double)s.cpuHeightStreamingMs)
           << ",\"cpuResidencyMs\":" << jn((double)s.cpuResidencyMs)
           << ",\"cpuSubmitMs\":" << jn((double)s.cpuSubmitMs)
           << ",\"drawCalls\":" << s.drawCalls
           << ",\"drawCallsIndirect\":" << s.drawCallsIndirect
           << ",\"triangles\":" << s.triangles
           << ",\"terrainChunksDrawn\":" << s.terrainChunksDrawn
           << ",\"importedInstancedDrawCalls\":" << s.importedInstancedDrawCalls
           << ",\"importedFallbackDrawCalls\":" << s.importedFallbackDrawCalls
           << ",\"importedBatches\":" << s.importedBatches
           << ",\"importedInstancesSubmitted\":" << s.importedInstancesSubmitted
           << ",\"importedInstancesVisible\":" << s.importedInstancesVisible
           << ",\"importedInstancesRendered\":" << s.importedInstancesRendered
           << ",\"importedInstancesFrustumCulled\":" << s.importedInstancesFrustumCulled
           << ",\"importedInstancesDistanceCulled\":" << s.importedInstancesDistanceCulled
           << ",\"importedInstancesCapacityCulled\":" << s.importedInstancesCapacityCulled
           << ",\"importedFallbackObjects\":" << s.importedFallbackObjects
           << ",\"importedRenderedTriangles\":" << s.importedRenderedTriangles
           << ",\"worldInstancesInput\":" << s.worldInstancesInput
           << ",\"worldResidentInstances\":" << s.worldResidentInstances
           << ",\"worldVisibleInstances\":" << s.worldVisibleInstances
           << ",\"worldGpuCandidates\":" << s.worldGpuCandidates
           << ",\"worldGpuCulled\":" << s.worldGpuCulled
           << ",\"clodObjectsConsidered\":" << s.clodObjectsConsidered
           << ",\"clodObjectsRendered\":" << s.clodObjectsRendered
           << ",\"clodObjectsFallback\":" << s.clodObjectsFallback
           << ",\"clodVisibleClusters\":" << s.clodVisibleClusters
           << ",\"clodFrustumCulledClusters\":" << s.clodFrustumCulledClusters
           << ",\"clodSelectedLodLevels\":" << s.clodSelectedLodLevels
           << ",\"hlodRenderedCells\":" << s.hlodRenderedCells
           << ",\"hlodRenderedBatches\":" << s.hlodRenderedBatches
           << ",\"hlodRenderedDrawCalls\":" << s.hlodRenderedDrawCalls
           << ",\"hlodRenderedTriangles\":" << s.hlodRenderedTriangles
           << ",\"hlodFallbackMissing\":" << s.hlodFallbackMissing
           << ",\"hlodFallbackNotReady\":" << s.hlodFallbackNotReady
           << ",\"hlodReadyProxies\":" << s.hlodReadyProxies
           << ",\"hlodPendingBuilds\":" << s.hlodPendingBuilds
           << ",\"textureMemoryBytes\":" << s.textureMemoryBytes
           << ",\"texturePendingUploadBytes\":" << s.texturePendingUploadBytes
           << ",\"residentTextureCount\":" << s.residentTextureCount
           << ",\"pendingTextureLoads\":" << s.pendingTextureLoads
           << ",\"missingMaterialTextures\":" << s.missingMaterialTextures
           << "}" << (i + 1 < r.rows.size() ? "," : "") << "\n";
    }
    os << "      ]\n";
    os << "    }" << (last ? "" : ",") << "\n";
}

static void WritePerfprobeJson(const std::string& path,
    const std::string& mode,
    int width,
    int height,
    const std::vector<CaseResult>& results,
    const ob::benchmem::ProcessMemorySample& processMemory,
    const ob::benchmem::DxgiMemorySample& dxgiMemory) {
    std::ofstream os(path, std::ios::binary);
    if (!os) return;
    os << "{\n";
    os << "  \"schema\": \"oblivion-perfprobe-v2\",\n";
    os << "  \"mode\": \"" << ob::benchstats::JsonEscape(mode) << "\",\n";
    os << "  \"width\": " << width << ",\n";
    os << "  \"height\": " << height << ",\n";
    os << "  \"metricsSemantics\": {\n";
    os << "    \"cpuMs\": \"wall-clock frame CPU ms measured by renderer stats (frame scope as reported by renderer)\",\n";
    os << "    \"gpuMs\": \"D3D11 timestamp-query GPU render ms (async, delayed readback). CPU timing is NOT substituted.\",\n";
    os << "    \"gpuShadowMs_gpuSceneMs_gpuPostMs\": \"D3D11 timestamp-query pass GPU ms over accepted valid GPU samples only (same validity gate as total gpuMs)\",\n";
    os << "    \"gpuValidSamplePolicy\": \"accept when gpuTimingAvailable && gpuTimingAgeFrames <= maxAcceptedAgeFrames && gpuRenderTimeMs > 0\",\n";
    os << "    \"gpuDisjointCounter\": \"not exposed by renderer RenderStats; perfprobe reports 0 with disjointCounterExposed=false\",\n";
    os << "    \"onePercentLowFps\": \"1000 / p99_frame_time_ms (p99 frame time; worst 1% by frame time)\",\n";
    os << "    \"rawFrameSamples\": \"per-frame raw rows in case.rawFrameSamples; stats computed from sampled frames. Includes CPU pass ms, GPU total/pass ms+validity, draw/triangle/terrain/instancing/visibility/world-culling/CLOD/HLOD/texture-residency/missing/pending-upload counters as renderer-reported\",\n";
    os << "    \"schemaStability\": \"schema=oblivion-perfprobe-v2; additive fields may appear but existing field names/meanings remain stable\",\n";
    os << "    \"geometry\": \"triangles/draw calls are actual rendered counters from renderer stats (not estimates)\",\n";
    os << "    \"visibility\": \"submitted/visible/rendered/culling counters are renderer-reported actual counters; world GPU culling counters are renderer-reported actual counters\",\n";
    os << "    \"memory.process\": \"GetProcessMemoryInfo working set/private bytes (actual OS counters)\",\n";
    os << "    \"memory.dxgi\": \"DXGI QueryVideoMemoryInfo local budget/currentUsage (actual adapter local segment counters; availability depends on OS/driver)\",\n";
    os << "    \"memory.engineEstimated\": \"engine-owned/estimated counters from renderer stats (textures/RT/GPU culling/height/HLOD/imported mesh bytes); not a substitute for OS/driver totals\"\n";
    os << "  },\n";
    os << "  \"processMemory\": {\"available\":" << (processMemory.available ? "true":"false") << ",\"workingSetBytes\":" << processMemory.workingSetBytes << ",\"privateBytes\":" << processMemory.privateBytes << ",\"pagefileBytes\":" << processMemory.pagefileBytes << ",\"note\":\"" << ob::benchstats::JsonEscape(processMemory.note) << "\"},\n";
    os << "  \"dxgiMemory\": {\"available\":" << (dxgiMemory.available ? "true":"false") << ",\"name\":\"" << ob::benchstats::JsonEscape(dxgiMemory.name) << "\",\"budgetBytes\":" << dxgiMemory.localBudgetBytes << ",\"currentUsageBytes\":" << dxgiMemory.localCurrentUsageBytes << ",\"availableForReservationBytes\":" << dxgiMemory.localAvailableForReservationBytes << ",\"currentReservationBytes\":" << dxgiMemory.localCurrentReservationBytes << ",\"note\":\"" << ob::benchstats::JsonEscape(dxgiMemory.note) << "\"},\n";
    os << "  \"cases\": [\n";
    for (size_t i = 0; i < results.size(); ++i) WriteCaseJson(os, results[i], i + 1 == results.size());
    os << "  ]\n";
    os << "}\n";
}

static CaseResult Measure(ob::Renderer& renderer, const ob::SceneLight& light, const ob::View& cam,
    const ob::SceneObject* objs, int objCount,
    const char* name, int warmupFrames, int sampleFrames, int sleepMs = 2) {
    for (int i = 0; i < warmupFrames; ++i) {
        renderer.Render(cam, light, objs, objCount, 0.016f * (float)i);
        std::this_thread::sleep_for(std::chrono::milliseconds((std::max)(0, sleepMs)));
    }

    CaseResult result;
    result.name = name ? name : "case";
    result.warmupFrames = warmupFrames;
    result.sampleFrames = sampleFrames;
    result.rows.reserve((size_t)sampleFrames);

    std::vector<double> cpuSamples;
    std::vector<double> gpuSamples;
    std::vector<double> gpuShadowSamples;
    std::vector<double> gpuSceneSamples;
    std::vector<double> gpuPostSamples;
    cpuSamples.reserve(sampleFrames);
    gpuSamples.reserve(sampleFrames);
    gpuShadowSamples.reserve(sampleFrames);
    gpuSceneSamples.reserve(sampleFrames);
    gpuPostSamples.reserve(sampleFrames);
    ob::benchstats::GpuSampleValidity gpuValidity;
    const uint32_t maxGpuAge = 8;

    for (int i = 0; i < sampleFrames; ++i) {
        renderer.Render(cam, light, objs, objCount, 1.0f + 0.016f * (float)i);
        const ob::RenderStats st = renderer.Stats();
        result.lastStats = st;
        cpuSamples.push_back((double)st.cpuFrameMs);

        FrameSampleRow row;
        row.frame = i;
        row.cpuMs = (double)st.cpuFrameMs;
        row.gpuTimingAvailable = st.gpuTimingAvailable;
        row.gpuTimingAgeFrames = st.gpuTimingAgeFrames;
        row.gpuRenderTimeMsRaw = st.gpuRenderTimeMs;
        row.gpuShadowMs = st.gpuShadowTimeMs;
        row.gpuSceneMs = st.gpuSceneTimeMs;
        row.gpuPostMs = st.gpuPostTimeMs;
        row.cpuWorldMs = st.cpuWorldMs;
        row.cpuTerrainMs = st.cpuTerrainMs;
        row.cpuVegetationMs = st.cpuVegetationMs;
        row.cpuShadowMs = st.cpuShadowMs;
        row.cpuHeightStreamingMs = st.cpuHeightStreamingMs;
        row.cpuResidencyMs = st.cpuResidencyMs;
        row.cpuSubmitMs = st.cpuSubmitMs;
        row.drawCalls = st.drawCalls;
        row.drawCallsIndirect = st.drawCallsIndirect;
        row.triangles = st.triangles;
        row.terrainChunksDrawn = st.terrainChunksDrawn;
        row.terrainChunks = st.terrainChunksDrawn;
        row.importedInstancedDrawCalls = st.importedInstancedDrawCalls;
        row.importedFallbackDrawCalls = st.importedFallbackDrawCalls;
        row.importedBatches = st.importedBatches;
        row.importedInstancesSubmitted = st.importedInstancesSubmitted;
        row.importedInstancesVisible = st.importedInstancesVisible;
        row.importedInstancesRendered = st.importedInstancesRendered;
        row.importedInstancesFrustumCulled = st.importedInstancesFrustumCulled;
        row.importedInstancesDistanceCulled = st.importedInstancesDistanceCulled;
        row.importedInstancesCapacityCulled = st.importedCulledByCapacity;
        row.importedFallbackObjects = st.importedFallbackObjects;
        row.importedRenderedTriangles = st.importedRenderedTriangles;
        row.worldInstancesInput = st.instances;
        row.worldResidentInstances = st.gpuResidentInstances;
        row.worldVisibleInstances = st.visibleInstances;
        row.worldGpuCandidates = st.gpuCandidateInstances;
        row.worldGpuCulled = st.gpuCulledInstances;
        row.clodObjectsConsidered = st.clodObjectsConsidered;
        row.clodObjectsRendered = st.clodObjectsRendered;
        row.clodObjectsFallback = st.clodObjectsFallback;
        row.clodVisibleClusters = st.clodVisibleClusters;
        row.clodFrustumCulledClusters = st.clodFrustumCulledClusters;
        row.clodSelectedLodLevels = st.clodSelectedLodLevels;
        row.hlodRenderedCells = st.hlodRenderedCells;
        row.hlodRenderedBatches = st.hlodRenderedBatches;
        row.hlodRenderedDrawCalls = st.hlodRenderedDrawCalls;
        row.hlodRenderedTriangles = st.hlodRenderedTriangles;
        row.hlodFallbackMissing = st.hlodFallbackMissing;
        row.hlodFallbackNotReady = st.hlodFallbackNotReady;
        row.hlodReadyProxies = st.hlodReadyProxies;
        row.hlodPendingBuilds = st.hlodPendingBuilds;
        row.textureMemoryBytes = st.textureMemoryBytes;
        row.texturePendingUploadBytes = st.texturePendingUploadBytes;
        row.residentTextureCount = st.residentTextureCount;
        row.pendingTextureLoads = st.pendingTextureLoads;
        row.missingMaterialTextures = st.missingMaterialTextures;

        ob::benchstats::ClassifyGpuTimingSample(st.gpuTimingAvailable, st.gpuTimingAgeFrames, st.gpuRenderTimeMs, maxGpuAge, gpuValidity);
        if (st.gpuTimingAvailable && st.gpuTimingAgeFrames <= maxGpuAge && st.gpuRenderTimeMs > 0.0f && std::isfinite(st.gpuRenderTimeMs)) {
            row.gpuAccepted = true;
            row.gpuMs = (double)st.gpuRenderTimeMs;
            gpuSamples.push_back(row.gpuMs);
            if (std::isfinite(st.gpuShadowTimeMs) && st.gpuShadowTimeMs >= 0.0f) gpuShadowSamples.push_back((double)st.gpuShadowTimeMs);
            if (std::isfinite(st.gpuSceneTimeMs) && st.gpuSceneTimeMs >= 0.0f) gpuSceneSamples.push_back((double)st.gpuSceneTimeMs);
            if (std::isfinite(st.gpuPostTimeMs) && st.gpuPostTimeMs >= 0.0f) gpuPostSamples.push_back((double)st.gpuPostTimeMs);
        }
        result.rows.push_back(row);
        std::this_thread::sleep_for(std::chrono::milliseconds((std::max)(0, sleepMs)));
    }

    result.cpu = ob::benchstats::ComputeSampleStats(cpuSamples);
    result.gpu = SummarizeGpuSamples(gpuSamples, gpuShadowSamples, gpuSceneSamples, gpuPostSamples, gpuValidity, maxGpuAge);
    result.processMemory = ob::benchmem::SampleProcessMemory();
    result.dxgiMemory = ob::benchmem::SampleDxgiAdapterLocalMemory();
    result.importedMeshCount = renderer.ImportedMeshCount();
    result.importedMeshGpuBytes = renderer.ImportedMeshGpuBytes();
    result.meshLoadOk = g_perfprobeMeshLoadOk;
    result.meshLoadFail = g_perfprobeMeshLoadFail;
    result.missingTextureBindings = g_perfprobeMissingTextureBindings;

    PrintSummary(name, result.cpu, result.gpu, sampleFrames);
    PrintStats(name, result.lastStats);
    std::printf("MEMORY process workingSetMB=%.2f privateMB=%.2f available=%s note=%s\n",
        (double)result.processMemory.workingSetBytes / (1024.0 * 1024.0),
        (double)result.processMemory.privateBytes / (1024.0 * 1024.0),
        result.processMemory.available ? "true" : "false",
        result.processMemory.note.empty() ? "-" : result.processMemory.note.c_str());
    std::printf("MEMORY dxgi localBudgetMB=%.2f localCurrentUsageMB=%.2f available=%s adapter=%s note=%s\n",
        (double)result.dxgiMemory.localBudgetBytes / (1024.0 * 1024.0),
        (double)result.dxgiMemory.localCurrentUsageBytes / (1024.0 * 1024.0),
        result.dxgiMemory.available ? "true" : "false",
        result.dxgiMemory.name.empty() ? "-" : result.dxgiMemory.name.c_str(),
        result.dxgiMemory.note.empty() ? "-" : result.dxgiMemory.note.c_str());
    return result;
}

static bool HasArg(int argc, char** argv, const char* name) {
    for (int i = 1; i < argc; ++i) if (std::strcmp(argv[i], name) == 0) return true;
    return false;
}
static const char* GetArgValue(int argc, char** argv, const char* name, const char* defVal) {
    for (int i = 1; i + 1 < argc; ++i) if (std::strcmp(argv[i], name) == 0) return argv[i + 1];
    return defVal;
}
static int GetArgInt(int argc, char** argv, const char* name, int defVal) {
    const char* v = GetArgValue(argc, argv, name, nullptr);
    if (!v) return defVal;
    return std::atoi(v);
}

struct StressAssetLoadStats {
    std::string label;
    std::string path;
    bool ok = false;
    std::string error;
    double loadMs = 0.0;
    int triangles = 0;
    int clodNodes = 0;
    bool clodReady = false;
};

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const bool debugLayer = HasArg(argc, argv, "--debug-layer");
    const bool stressMode = HasArg(argc, argv, "--stress") || HasArg(argc, argv, "--scene") || HasArg(argc, argv, "--bench4k");
    const char* sceneArg = GetArgValue(argc, argv, "--scene", GetArgValue(argc, argv, "--stress", "A"));
    const int stressCount = GetArgInt(argc, argv, "--count", 100);
    const int warmupFrames = GetArgInt(argc, argv, "--warmup", 120);
    const int sampleFrames = GetArgInt(argc, argv, "--frames", 60);
    const bool useProxy = HasArg(argc, argv, "--proxy");
    const bool forceHlodOn = HasArg(argc, argv, "--hlod");
    const bool forceHlodOff = HasArg(argc, argv, "--no-hlod");
    const bool shadowsOn = !HasArg(argc, argv, "--no-shadows");
    const bool importedInstancing = !HasArg(argc, argv, "--no-instancing");
    const bool texStreaming = !HasArg(argc, argv, "--no-tex-streaming");
    const bool progressiveMips = !HasArg(argc, argv, "--no-progressive-mips");
    const int texBudgetMb = GetArgInt(argc, argv, "--tex-budget-mb", 1536);
    const int uploadBudgetMb = GetArgInt(argc, argv, "--upload-budget-mb", 64);
    const int maxTexMb = GetArgInt(argc, argv, "--max-tex-mb", 256);
    const int maxTexDim = GetArgInt(argc, argv, "--max-tex-dim", 4096);
    const int coarseMaxDim = GetArgInt(argc, argv, "--coarse-max-dim", 256);
    const int mipUpgradePerFrame = GetArgInt(argc, argv, "--mip-upgrades-per-frame", 2);
    const bool bench4k = HasArg(argc, argv, "--bench4k");
    const char* manifestArg = GetArgValue(argc, argv, "--manifest", "Assets/StressTest/Manifests/stress_runtime_manifest_v2.json");
    // Bounded diagnostics: keeps default behavior unchanged; smoke mode skips expensive pressure/sweep passes.
    const bool smokeMode = HasArg(argc, argv, "--smoke");
    const int pressureSweepFrames = smokeMode ? 0 : GetArgInt(argc, argv, "--pressure-sweep-frames", 120);
    const int pressureSettleFrames = smokeMode ? 0 : GetArgInt(argc, argv, "--pressure-settle-frames", 90);

    DXGI_ADAPTER_DESC1 adapterDesc = {};
    IDXGIAdapter1* adapter = ob::gpu::PickMainHardwareAdapter(&adapterDesc);
    std::printf("INFO : adapter=%ls vendor=0x%X dedicatedVRAM=%.2f GiB\n",
        adapterDesc.Description, (unsigned)adapterDesc.VendorId,
        (double)adapterDesc.DedicatedVideoMemory / (1024.0*1024.0*1024.0));

    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"OblivionPerfProbe";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"perfprobe", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 128, 128, nullptr, nullptr, wc.hInstance, nullptr);

    const int width = GetArgInt(argc, argv, "--width", 1280);
    const int height = GetArgInt(argc, argv, "--height", 720);
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = (UINT)(std::max)(64, width);
    sd.BufferDesc.Height = (UINT)(std::max)(64, height);
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT flags = 0;
    if (debugLayer) flags |= D3D11_CREATE_DEVICE_DEBUG;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL got = {};
    IDXGISwapChain* swap = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
        nullptr, flags, &fl, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx);
    if (adapter) adapter->Release();
    std::printf("INFO : D3D11CreateDeviceAndSwapChain hr=0x%08X fl=0x%X debug=%d\n", (unsigned)hr, (unsigned)got, debugLayer ? 1 : 0);
    if (FAILED(hr) && debugLayer) {
        // fallback without debug layer
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE,
            nullptr, flags, &fl, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx);
        std::printf("INFO : fallback without debug layer hr=0x%08X fl=0x%X\n", (unsigned)hr, (unsigned)got);
    }
    if (FAILED(hr)) return 2;

    ID3D11InfoQueue* infoQueue = nullptr;
    if (debugLayer) {
        dev->QueryInterface(__uuidof(ID3D11InfoQueue), (void**)&infoQueue);
        if (infoQueue) {
            infoQueue->PushEmptyStorageFilter();
        }
    }

    ob::Renderer renderer;
    const bool initOk = renderer.Init(dev, ctx);
    std::printf("%s: renderer.Init (%s)\n", initOk ? "OK   " : "FAIL ", renderer.Error().c_str());
    if (!initOk) return 3;
    renderer.Resize((std::max)(64, width), (std::max)(64, height));

    ob::SceneLight light;
    light.dirToSun = ob::Normalize(ob::Vec3(0.35f, 1.0f, 0.25f));
    light.color = ob::Vec3(1.0f, 0.96f, 0.90f);
    light.intensity = 2.6f;

    renderer.SetImportedInstancingEnabled(importedInstancing);
    if (stressMode) {
        std::printf("INFO : imported instancing=%s\n", importedInstancing ? "ON" : "OFF");
        // 4K/PBR stress defaults for perfprobe (safe, explicit budgets; no render-loop disk I/O).
        renderer.SetTextureStreamingEnabled(texStreaming);
        renderer.SetProgressiveMipsEnabled(progressiveMips);
        renderer.SetTextureUploadBudgetBytesPerFrame((uint64_t)(std::max)(4, uploadBudgetMb) * 1024ull * 1024ull);
        renderer.SetTextureMemoryBudgetBytes((uint64_t)(std::max)(64, texBudgetMb) * 1024ull * 1024ull);
        renderer.SetTextureMaxTextureBytes((uint64_t)(std::max)(16, maxTexMb) * 1024ull * 1024ull);
        renderer.SetTextureDecodedCpuBudgetBytes((uint64_t)(std::max)(128, texBudgetMb / 2) * 1024ull * 1024ull);
        renderer.SetTexturePendingUploadBudgetBytes((uint64_t)(std::max)(128, texBudgetMb / 2) * 1024ull * 1024ull);
        renderer.SetTextureMaxDimension((uint32_t)(std::max)(256, maxTexDim));
        renderer.SetTextureCoarseMipMaxDim((uint32_t)(std::max)(64, coarseMaxDim));
        renderer.SetTextureMipUpgradeRequestsPerFrame((uint32_t)(std::max)(0, mipUpgradePerFrame));
        std::printf("INFO : texStreaming=%s progressiveMips=%s texBudget=%dMB uploadBudget=%dMB maxTex=%dMB maxDim=%d coarse=%d upgrades/frame=%d\n",
            texStreaming ? "ON" : "OFF", progressiveMips ? "ON" : "OFF", texBudgetMb, uploadBudgetMb, maxTexMb, maxTexDim, coarseMaxDim, mipUpgradePerFrame);
        std::string manifestPath = manifestArg;
        // resolve relative to current working dir
        if (!std::filesystem::path(manifestPath).is_absolute()) {
            // try cwd
            std::filesystem::path cwd = std::filesystem::current_path();
            std::filesystem::path cand = cwd / manifestPath;
            if (std::filesystem::exists(cand)) manifestPath = cand.string();
            else {
                // try parent of exe-like locations
                std::filesystem::path cand2 = cwd / "OblivionEngine" / manifestPath;
                if (std::filesystem::exists(cand2)) manifestPath = cand2.string();
            }
        }
        ob::StressManifest manifest;
        std::string manifestError;
        if (!ob::LoadStressManifest(manifestPath, manifest, manifestError)) {
            std::printf("FAIL : manifest load (%s)\n", manifestError.c_str());
            return 10;
        }
        std::printf("INFO : manifest loaded schema=%s assets=%zu path=%s\n", manifest.schema.c_str(), manifest.assets.size(), manifestPath.c_str());
        for (const auto& a : manifest.assets) {
            std::printf("INFO : asset label=%s cat=%s tris=%u proxy=%u alpha=%s obj=%s\n",
                a.label.c_str(), a.category.c_str(), a.trianglesFull, a.trianglesProxy, a.alphaMode.c_str(), a.importedObj.c_str());
        }

        ob::StressSceneConfig cfg;
        cfg.scene = sceneArg ? sceneArg[0] : 'A';
        cfg.count = stressCount;
        cfg.useProxy = useProxy;
        ob::StressSceneBuildResult built = ob::BuildStressScene(manifest, cfg);
        std::printf("INFO : stress scene %c count=%d objects=%u estTriangles=%u summary=\"%s\"\n",
            cfg.scene, cfg.count, built.totalObjects, built.totalTriangles, built.summary.c_str());
        if (HasArg(argc, argv, "--dump-scene")) {
            ob::SceneDocument doc;
            doc.name = std::string("Stress_") + cfg.scene;
            doc.objs = built.objects;
            doc.nextId = (ob::ObjID)(built.objects.size() + 1);
            std::string out = GetArgValue(argc, argv, "--dump-scene", "stress_scene.scene");
            if (ob::SaveSceneFile(doc, out)) std::printf("OK   : dumped scene to %s\n", out.c_str());
            else std::printf("FAIL : dump scene to %s\n", out.c_str());
        }
        for (const auto& w : built.warnings) std::printf("WARN : %s\n", w.c_str());

        // Preload textures and meshes (dedup by path)
        std::vector<StressAssetLoadStats> loadStats;
        loadStats.reserve(64);
        auto findOrLoadTexture = [&](const std::string& texPath) -> int {
            if (texPath.empty()) return 0;
            return renderer.LoadTexture(texPath.c_str());
        };
        (void)findOrLoadTexture;
        auto loadMeshOnce = [&](const std::string& meshPath, const std::string& label) {
            for (const auto& ls : loadStats) if (ls.path == meshPath) return;
            StressAssetLoadStats ls;
            ls.label = label;
            ls.path = meshPath;
            std::printf("INFO : loading mesh label=%s path=%s\n", label.c_str(), meshPath.c_str());
            auto t0 = std::chrono::high_resolution_clock::now();
            std::string err;
            ls.ok = renderer.LoadMeshAsset(meshPath, err);
            auto t1 = std::chrono::high_resolution_clock::now();
            ls.loadMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            ls.error = err;
            ls.clodReady = renderer.HasCLODMeshAsset(meshPath);
            loadStats.push_back(ls);
            std::printf("%s: mesh label=%s clod=%d ms=%.2f path=%s%s%s\n",
                ls.ok ? "OK   " : "FAIL ",
                label.c_str(), ls.clodReady ? 1 : 0, ls.loadMs, meshPath.c_str(),
                ls.error.empty() ? "" : " err=", ls.error.empty() ? "" : ls.error.c_str());
        };

        // load unique meshes
        for (const auto& o : built.objects) {
            if (!o.meshAssetPath.empty()) loadMeshOnce(o.meshAssetPath, o.name);
        }

        // Build renderable scene objects (real PBR material paths/factors).
        std::vector<ob::SceneObject> objs;
        objs.reserve(built.objects.size());
        int missingTex = 0;
        for (const auto& o : built.objects) {
            ob::SceneObject so;
            so.world = ob::TRS(o.pos, o.rot, o.scl);
            so.hasWorldPosition = false;
            so.color = ob::Vec3(o.meshColor[0], o.meshColor[1], o.meshColor[2]);
            so.opacity = o.meshOpacity;
            so.alphaCutoff = o.alphaCutoff;
            so.meshIndex = o.meshIdx;
            so.meshAssetPath = o.meshAssetPath;
            ob::Renderer::MaterialPaths mp;
            mp.albedo = o.materialTexturePath;
            mp.normal = o.materialNormalPath;
            mp.roughness = o.materialRoughnessPath;
            mp.metallic = o.materialMetallicPath;
            mp.ao = o.materialAOPath;
            mp.emissive = o.materialEmissivePath;
            mp.opacity = o.materialOpacityPath;
            mp.roughnessFactor = o.materialRoughness;
            mp.metallicFactor = o.materialMetallic;
            mp.aoStrength = o.materialAO;
            mp.normalScale = o.materialNormalScale;
            mp.emissiveFactor = o.materialEmissive;
            so.matId = renderer.ResolvePBRMaterial(mp);
            if (so.matId < 0) { so.matId = 0; missingTex++; }
            so.cast = o.cast;
            so.recv = o.recv;
            objs.push_back(so);
        }
        std::printf("INFO : renderObjects=%zu missingTex=%d uniqueMeshesLoaded=%zu\n", objs.size(), missingTex, loadStats.size());
        int meshOk = 0, meshFail = 0;
        for (auto& ls : loadStats) { if (ls.ok) meshOk++; else meshFail++; }
        std::printf("INFO : meshLoad ok=%d fail=%d\n", meshOk, meshFail);
        g_perfprobeMeshLoadOk = meshOk;
        g_perfprobeMeshLoadFail = meshFail;
        g_perfprobeMissingTextureBindings = missingTex;

        // Camera framing
        ob::Vec3 bbMin(1e9f,1e9f,1e9f), bbMax(-1e9f,-1e9f,-1e9f);
        for (const auto& o : built.objects) {
            bbMin.x = (std::min)(bbMin.x, o.pos[0]); bbMin.y = (std::min)(bbMin.y, o.pos[1]); bbMin.z = (std::min)(bbMin.z, o.pos[2]);
            bbMax.x = (std::max)(bbMax.x, o.pos[0]); bbMax.y = (std::max)(bbMax.y, o.pos[1]); bbMax.z = (std::max)(bbMax.z, o.pos[2]);
        }
        ob::Vec3 center((bbMin.x+bbMax.x)*0.5f, (bbMin.y+bbMax.y)*0.5f, (bbMin.z+bbMax.z)*0.5f);
        ob::Vec3 ext(bbMax.x-bbMin.x, bbMax.y-bbMin.y, bbMax.z-bbMin.z);
        float radius = (std::max)(ext.x, (std::max)(ext.y, ext.z)) * 0.6f + 20.0f;

        auto makeCam = [&](float yawDeg, float pitchDeg, float distMul, float heightMul) {
            ob::View c;
            float yaw = yawDeg * 3.14159265f / 180.0f;
            float pitch = pitchDeg * 3.14159265f / 180.0f;
            ob::Vec3 dir(std::cos(pitch)*std::cos(yaw), -std::sin(pitch), std::cos(pitch)*std::sin(yaw));
            c.pos = ob::Vec3(center.x - dir.x * radius * distMul, center.y + radius * heightMul, center.z - dir.z * radius * distMul);
            c.fwd = ob::Normalize(ob::Vec3(center.x - c.pos.x, center.y - c.pos.y, center.z - c.pos.z));
            c.up = ob::Vec3(0,1,0);
            c.fovYDeg = 60.0f; c.nearZ = 0.1f; c.farZ = (std::max)(2000.0f, radius * 10.0f);
            return c;
        };

        ob::View camA = makeCam(35.0f, 18.0f, 1.2f, 0.35f);
        ob::View camB = makeCam(220.0f, 10.0f, 1.6f, 0.20f); // movement/camera cut
        ob::View camClose = makeCam(35.0f, 8.0f, 0.35f, 0.15f);

        renderer.SetShadowsEnabled(shadowsOn);

        std::vector<CaseResult> results;
        const int sleepMs = GetArgInt(argc, argv, "--sleep-ms", 2);
        auto runCase = [&](const char* name, bool hlod, const ob::View& cam) {
            renderer.SetHLODEnabled(hlod);
            std::string nm = std::string(name) + (hlod ? "_HLOD_ON" : "_HLOD_OFF");
            results.push_back(Measure(renderer, light, cam, objs.empty() ? nullptr : objs.data(), (int)objs.size(), nm.c_str(), warmupFrames, sampleFrames, sleepMs));
        };

        if (bench4k) {
            // 4K/PBR asset-mode before/after style checks (headless evidence).
            renderer.SetImportedInstancingEnabled(importedInstancing);
            renderer.SetHLODEnabled(false);
            renderer.SetProgressiveMipsEnabled(progressiveMips);
            // Texture streaming is async (worker decode + main-thread upload). Give it bounded
            // time to produce real progressive-residency evidence before comparisons.
            const int settleFrames = GetArgInt(argc, argv, "--settle-frames", 480);
            int settledStable = 0;
            for (int i = 0; i < settleFrames; ++i) {
                renderer.Render(camA, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), 2.0f + i * 0.016f);
                const auto& st = renderer.Stats();
                if (i % 60 == 0 || (st.pendingTextureLoads == 0 && st.textureUpgradeQueueDepth == 0)) {
                    std::printf("INFO : 4K_TEX_SETTLE i=%d res=%d/%d pend=%d decQ=%u decDone=%u up=%u upMB=%.3f decodedCPU=%.1f/%.1fMiB qUp=%u upg(+%llu/-%llu) full4K=%u partial=%u\n",
                        i, st.residentTextureCount, st.textureCount, st.pendingTextureLoads,
                        st.textureDecodeJobsQueued, st.textureDecodeJobsCompletedThisFrame, st.texturesUploadedThisFrame,
                        (double)st.textureBytesUploadedThisFrame/(1024.0*1024.0),
                        (double)st.textureDecodedCpuBytes/(1024.0*1024.0), (double)st.textureDecodedCpuBudgetBytes/(1024.0*1024.0),
                        st.textureUpgradeQueueDepth,
                        (unsigned long long)st.textureResidentMipUpgradesTotal,
                        (unsigned long long)st.textureResidentMipDowngradesTotal,
                        st.fullTexture4KResidentCount, st.partialMipResidentCount);
                }
                const bool idle = (st.pendingTextureLoads == 0 && st.textureDecodeJobsQueued == 0 && st.textureUpgradeQueueDepth == 0);
                settledStable = idle ? (settledStable + 1) : 0;
                if (settledStable >= 30) { std::printf("INFO : 4K_TEX_SETTLE stable at i=%d\\n", i); break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            PrintStats("4K_PBR_AFTER_SETTLE", renderer.Stats());
            std::string instTag = importedInstancing ? "INST_ON" : "INST_OFF";
            results.push_back(Measure(renderer, light, camA, objs.empty() ? nullptr : objs.data(), (int)objs.size(), (std::string("4K_PBR_") + instTag + "_HLOD_OFF").c_str(), warmupFrames, sampleFrames, sleepMs));
            results.push_back(Measure(renderer, light, camClose, objs.empty() ? nullptr : objs.data(), (int)objs.size(), (std::string("4K_PBR_") + instTag + "_CLOSE").c_str(), warmupFrames, sampleFrames, sleepMs));

            // Streaming pressure pass: small residency budget to force eviction/reload behavior.
            // Skipped in --smoke mode or when --pressure-sweep-frames 0 is passed (bounded diagnostics).
            if (pressureSweepFrames > 0) {
                renderer.SetTextureMemoryBudgetBytes(256ull * 1024ull * 1024ull);
                renderer.SetTextureUploadBudgetBytesPerFrame(16ull * 1024ull * 1024ull);
                for (int i = 0; i < pressureSweepFrames; ++i) {
                    const float t = (pressureSweepFrames > 1) ? ((float)i / (float)(pressureSweepFrames - 1)) : 0.0f;
                    ob::View sweep = makeCam(35.0f + t * 220.0f, 14.0f, 1.0f + 0.35f * std::sin(t * 6.28f), 0.30f);
                    renderer.Render(sweep, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), 20.0f + i * 0.016f);
                    if (i % 30 == 0) {
                        const auto& st = renderer.Stats();
                        std::printf("INFO : 4K_TEX_SWEEP i=%d/%d texRes=%d/%d pend=%d mem=%.1f/%.1fMiB evict=%llu skipBudget=%u full4K=%u partial=%u fallback=%u up(+%u/-%u)\n",
                            i, pressureSweepFrames, st.residentTextureCount, st.textureCount, st.pendingTextureLoads,
                            (double)st.textureMemoryBytes/(1024.0*1024.0), (double)st.textureMemoryBudgetBytes/(1024.0*1024.0),
                            (unsigned long long)st.textureEvictionsTotal, st.textureUploadsSkippedByBudget,
                            st.fullTexture4KResidentCount, st.partialMipResidentCount, st.texturesFallbackOnly,
                            st.textureResidentMipUpgradesThisFrame, st.textureResidentMipDowngradesThisFrame);
                    }
                }
                // Bounded settle after pressure pass.
                for (int i = 0; i < pressureSettleFrames; ++i) {
                    renderer.Render(camA, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), 30.0f + i * 0.016f);
                    const auto& st = renderer.Stats();
                    if (st.pendingTextureLoads == 0 && st.textureUpgradeQueueDepth == 0) { std::printf("INFO : 4K_TEX_PRESSURE_SETTLED i=%d\n", i); break; }
                    if (i % 30 == 0) std::printf("INFO : 4K_TEX_PRESSURE_SETTLE i=%d pend=%d q=%u\n", i, st.pendingTextureLoads, st.textureUpgradeQueueDepth);
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
                PrintStats("4K_PBR_TEX_PRESSURE_END", renderer.Stats());
            } else {
                std::printf("INFO : 4K_TEX_PRESSURE skipped (smoke/bounded: --smoke or --pressure-sweep-frames 0)\n");
            }

            // Progressive-mips off comparison (same scene/assets; reset to configured budgets).
            // Bounded smoke keeps the primary measured case only.
            if (!smokeMode) {
                renderer.SetTextureMemoryBudgetBytes((uint64_t)(std::max)(64, texBudgetMb) * 1024ull * 1024ull);
                renderer.SetTextureUploadBudgetBytesPerFrame((uint64_t)(std::max)(4, uploadBudgetMb) * 1024ull * 1024ull);
                renderer.SetProgressiveMipsEnabled(false);
                results.push_back(Measure(renderer, light, camA, objs.empty() ? nullptr : objs.data(), (int)objs.size(), "4K_PBR_PROGRESSIVE_OFF", warmupFrames, sampleFrames, sleepMs));
                renderer.SetProgressiveMipsEnabled(progressiveMips);

                // Restore budgets and compare instancing off (same scene/assets).
                renderer.SetImportedInstancingEnabled(false);
                results.push_back(Measure(renderer, light, camA, objs.empty() ? nullptr : objs.data(), (int)objs.size(), "4K_PBR_INST_OFF_HLOD_OFF", warmupFrames, sampleFrames, sleepMs));
                renderer.SetImportedInstancingEnabled(importedInstancing);
            } else {
                std::printf("INFO : smoke mode skipped progressive-off/instancing-off comparison cases\n");
            }
        } else {
            // Baseline: HLOD off
            runCase("STRESS_CAM_A", false, camA);
            runCase("STRESS_CAM_B", false, camB);
            runCase("STRESS_CLOSE", false, camClose);

            // HLOD on (if not explicitly disabled)
            if (!forceHlodOff) {
                runCase("STRESS_CAM_A", true, camA);
                // exercise streaming/camera movement while HLOD on
                for (int i = 0; i < 120; ++i) {
                    float t = (float)i / 119.0f;
                    ob::View sweep = makeCam(35.0f + t * 140.0f, 12.0f + 8.0f * std::sin(t*3.14f), 1.0f + 0.6f*t, 0.25f);
                    renderer.Render(sweep, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), 10.0f + i * 0.016f);
                    if (i % 40 == 0) {
                        const auto& st = renderer.Stats();
                        std::printf("INFO : HLOD_SWEEP i=%d ready=%u pending=%u renderedCells=%u fallbackMissing=%u\n", i, st.hlodReadyProxies, st.hlodPendingBuilds, st.hlodRenderedCells, st.hlodFallbackMissing);
                    }
                }
                PrintStats("STRESS_HLOD_SWEEP_END", renderer.Stats());
                runCase("STRESS_CAM_B", true, camB);
                runCase("STRESS_CLOSE", true, camClose);
            }
        }

        // If forced HLOD on only, also report
        if (forceHlodOn && !bench4k) {
            renderer.SetHLODEnabled(true);
            results.push_back(Measure(renderer, light, camA, objs.empty() ? nullptr : objs.data(), (int)objs.size(), "STRESS_FORCED_HLOD_ON", warmupFrames, sampleFrames));
        }

        const auto pm = ob::benchmem::SampleProcessMemory();
        const auto dm = ob::benchmem::SampleDxgiAdapterLocalMemory();
        const std::string outJson = GetArgValue(argc, argv, "--out-json", "perfprobe_results.json");
        WritePerfprobeJson(outJson, bench4k ? "bench4k" : (std::string("stress_scene_") + (sceneArg ? sceneArg : "?")), (std::max)(64,width), (std::max)(64,height), results, pm, dm);
        std::printf("INFO : wrote JSON report %s cases=%zu\n", outJson.c_str(), results.size());

        renderer.SetWorldEnabled(false);
    } else {
        // Original world benchmark
        ob::WorldConfig cfg; // same defaults as F4
        ob::World world;
        world.Build(cfg);
        ob::TerrainGrid terrain = ob::BuildTerrainGrid(cfg.quads);
        renderer.SetWorld(world);
        renderer.SetHeightField(world.hf);
        renderer.SetTerrainGrid(terrain);
        const bool worldOk = renderer.SetWorldEnabled(true);
        std::printf("%s: world enabled (%s)\n", worldOk ? "OK   " : "FAIL ", renderer.Error().c_str());
        if (!worldOk) return 4;

        const float mid = (float)cfg.chunks * (float)cfg.quads * cfg.cell * 0.5f;
        const float groundMid = world.hf.HeightAt(mid, mid);

        ob::View smallCam;
        smallCam.pos = ob::Vec3(mid, groundMid + 18.0f, mid - 120.0f);
        smallCam.fwd = ob::Normalize(ob::Vec3(0.15f, -0.08f, 1.0f));

        ob::View wholeCam;
        wholeCam.pos = ob::Vec3(mid - 900.0f, groundMid + 850.0f, mid - 900.0f);
        wholeCam.fwd = ob::Normalize(ob::Vec3(0.65f, -0.35f, 0.65f));

        std::printf("INFO : world mid=%.1f groundMid=%.2f\n", mid, groundMid);

        // HLOD off/on before-after with camera movement
        renderer.SetShadowsEnabled(true);
        renderer.SetHLODEnabled(false);
        std::vector<CaseResult> worldResults;
        const int sleepMs = GetArgInt(argc, argv, "--sleep-ms", 2);
        worldResults.push_back(Measure(renderer, light, smallCam, nullptr, 0, "SMALL_AREA_SHADOWS_ON_HLOD_OFF", 240, 40, sleepMs));
        worldResults.push_back(Measure(renderer, light, wholeCam, nullptr, 0, "WHOLE_LANDSCAPE_SHADOWS_ON_HLOD_OFF", 320, 40, sleepMs));

        renderer.SetHLODEnabled(true);
        // warm/stream HLOD
        for (int i = 0; i < 180; ++i) {
            float t = (float)i / 179.0f;
            ob::View sweep = wholeCam;
            sweep.pos = ob::Vec3(mid - 900.0f + t * 1200.0f, groundMid + 850.0f - t * 250.0f, mid - 900.0f + t * 1200.0f);
            sweep.fwd = ob::Normalize(ob::Vec3(mid - sweep.pos.x, groundMid - sweep.pos.y, mid - sweep.pos.z));
            renderer.Render(sweep, light, nullptr, 0, 2.0f + i * 0.016f);
            if (i % 60 == 0) {
                const auto& st = renderer.Stats();
                std::printf("INFO : WORLD_HLOD_SWEEP i=%d ready=%u pending=%u renderedCells=%u fallbackMissing=%u\n", i, st.hlodReadyProxies, st.hlodPendingBuilds, st.hlodRenderedCells, st.hlodFallbackMissing);
            }
        }
        PrintStats("WORLD_HLOD_SWEEP_END", renderer.Stats());
        worldResults.push_back(Measure(renderer, light, smallCam, nullptr, 0, "SMALL_AREA_SHADOWS_ON_HLOD_ON", 120, 40, sleepMs));
        worldResults.push_back(Measure(renderer, light, wholeCam, nullptr, 0, "WHOLE_LANDSCAPE_SHADOWS_ON_HLOD_ON", 120, 40, sleepMs));

        renderer.SetHLODEnabled(false);
        renderer.SetShadowsEnabled(false);
        worldResults.push_back(Measure(renderer, light, wholeCam, nullptr, 0, "WHOLE_LANDSCAPE_SHADOWS_OFF_HLOD_OFF", 120, 40, sleepMs));

        const auto pm = ob::benchmem::SampleProcessMemory();
        const auto dm = ob::benchmem::SampleDxgiAdapterLocalMemory();
        const std::string outJson = GetArgValue(argc, argv, "--out-json", "perfprobe_results.json");
        WritePerfprobeJson(outJson, "world", (std::max)(64,width), (std::max)(64,height), worldResults, pm, dm);
        std::printf("INFO : wrote JSON report %s cases=%zu\n", outJson.c_str(), worldResults.size());
    }

    renderer.Shutdown();

    // Report D3D debug messages if available
    if (infoQueue) {
        UINT64 msgCount = infoQueue->GetNumStoredMessages();
        UINT64 errCount = 0;
        std::printf("INFO : D3D11 debug messages=%llu\n", (unsigned long long)msgCount);
        for (UINT64 i = 0; i < msgCount && i < 200; ++i) {
            SIZE_T len = 0;
            infoQueue->GetMessage(i, nullptr, &len);
            if (len == 0) continue;
            std::vector<char> bytes(len);
            D3D11_MESSAGE* msg = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
            if (SUCCEEDED(infoQueue->GetMessage(i, msg, &len))) {
                if (msg->Severity == D3D11_MESSAGE_SEVERITY_ERROR || msg->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION) errCount++;
                std::printf("D3DMSG[%llu] sev=%d id=%d: %s\n", (unsigned long long)i, (int)msg->Severity, (int)msg->ID, msg->pDescription ? msg->pDescription : "(null)");
            }
        }
        std::printf("INFO : D3D11 error/corruption messages=%llu\n", (unsigned long long)errCount);
        infoQueue->ClearStoredMessages();
        infoQueue->Release();
        infoQueue = nullptr;
    }

    ctx->Release();
    swap->Release();
    dev->Release();
    DestroyWindow(hwnd);
    std::printf("DONE\n");
    return 0;
}
