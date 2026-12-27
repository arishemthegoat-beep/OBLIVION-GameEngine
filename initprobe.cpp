// ============================================================================
//  initprobe.cpp - Headless driver and world-streaming acceptance probe.
//
//  Purpose: exercise the REAL ob::Renderer::Init against a live D3D11
//  hardware driver, so the driver (not just the compiler) validates every
//  culling-pipeline descriptor that Init creates:
//     - structured buffers + UAVs (m_cullResults, m_culledInstanceBuf,
//       m_gpuInstanceBuf, m_visibleInstancesGPU, m_treeInstanceBuf,
//       m_visibleTrees, m_treeCounters)
//     - the DRAWINDIRECT_ARGS buffers + UAVs (m_drawArgsBuf,
//       m_drawArgsIndirect, m_treeDrawArgs)
//     - the counter UAVs (m_instanceCounters, m_treeCounters)
//     - the five compute cull / write-draw-args shaders
//  The arity of the D3D11 context calls is already proven by the clean
//  app build; only a real driver confirms the descriptors are legal.
//
//  The probe uses an unshown test window to create the same explicit-adapter
//  D3D11 device and swap chain as the editor. Renderer::Init still renders to
//  its own offscreen targets, so no visible window is opened.
//  We run scene frames and a small WORLD-mode scenario to verify cell-centered
//  instance residency, upload stability, asynchronous backing-store reads,
//  CPU/GPU budgets, repeated cell eviction and GPU culling readbacks.
// ============================================================================
#include "Renderer.h"
#include "OblivionProbePixel.h"
#include "OblivionGpuAdapter.h"
#include "OblivionScene.h"
#include "OblivionPhysics.h"
#include "OblivionPhysicsRuntime.h"
#include "OblivionSceneCollision.h"
#include "OblivionStressAssets.h"
#include <d3d11sdklayers.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <vector>

static bool CaptureColorTargetBmp(ob::Renderer& renderer, const char* path,
                                  uint64_t& nonUniformPixels)
{
    nonUniformPixels = 0;
    ID3D11Texture2D* source = renderer.DisplayColorTarget();
    ID3D11Device* device = renderer.Device();
    ID3D11DeviceContext* context = renderer.Context();
    if (!source || !device || !context || !path)
        return false;

    D3D11_TEXTURE2D_DESC desc = {};
    source->GetDesc(&desc);
    if (desc.Width == 0 || desc.Height == 0 || desc.SampleDesc.Count != 1 ||
        !ob::probe::SupportsDisplayFormat(desc.Format))
        return false;

    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.MiscFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    HRESULT hr = device->CreateTexture2D(&stagingDesc, nullptr, &staging);
    if (FAILED(hr) || !staging)
        return false;

    context->CopyResource(staging, source);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    hr = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        staging->Release();
        return false;
    }

    const uint32_t width = desc.Width;
    const uint32_t height = desc.Height;
    const uint64_t imageBytes64 = static_cast<uint64_t>(width) * height * 4u;
    if (imageBytes64 > UINT32_MAX - 54u)
    {
        context->Unmap(staging, 0);
        staging->Release();
        return false;
    }
    const uint32_t imageBytes = static_cast<uint32_t>(imageBytes64);
    std::vector<uint8_t> pixels(imageBytes);
    uint8_t reference[3] = {};
    bool haveReference = false;
    for (uint32_t y = 0; y < height; ++y)
    {
        const uint8_t* srcRow = static_cast<const uint8_t*>(mapped.pData) +
            static_cast<size_t>(height - 1u - y) * mapped.RowPitch;
        uint8_t* dstRow = pixels.data() + static_cast<size_t>(y) * width * 4u;
        for (uint32_t x = 0; x < width; ++x)
        {
            uint8_t rgba[4];
            ob::probe::ReadDisplayPixel(srcRow, x, desc.Format, rgba);
            uint8_t* bgra = dstRow + static_cast<size_t>(x) * 4u;
            bgra[0] = rgba[2];
            bgra[1] = rgba[1];
            bgra[2] = rgba[0];
            bgra[3] = 255;
            if (!haveReference)
            {
                reference[0] = rgba[0];
                reference[1] = rgba[1];
                reference[2] = rgba[2];
                haveReference = true;
            }
            const int delta = std::abs(static_cast<int>(rgba[0]) - reference[0]) +
                std::abs(static_cast<int>(rgba[1]) - reference[1]) +
                std::abs(static_cast<int>(rgba[2]) - reference[2]);
            if (delta > 12)
                ++nonUniformPixels;
        }
    }
    context->Unmap(staging, 0);
    staging->Release();

    std::ofstream out(path, std::ios::binary);
    if (!out)
        return false;
    auto write16 = [&out](uint16_t value)
    {
        const char bytes[2] = { static_cast<char>(value), static_cast<char>(value >> 8) };
        out.write(bytes, sizeof(bytes));
    };
    auto write32 = [&out](uint32_t value)
    {
        const char bytes[4] = { static_cast<char>(value), static_cast<char>(value >> 8),
            static_cast<char>(value >> 16), static_cast<char>(value >> 24) };
        out.write(bytes, sizeof(bytes));
    };
    out.write("BM", 2);
    write32(54u + imageBytes);
    write32(0);
    write32(54);
    write32(40);
    write32(width);
    write32(height);
    write16(1);
    write16(32);
    write32(0);
    write32(imageBytes);
    write32(2835);
    write32(2835);
    write32(0);
    write32(0);
    out.write(reinterpret_cast<const char*>(pixels.data()),
        static_cast<std::streamsize>(pixels.size()));
    return out.good();
}

static bool FilesMatch(const char* leftPath, const char* rightPath)
{
    std::ifstream left(leftPath, std::ios::binary);
    std::ifstream right(rightPath, std::ios::binary);
    if (!left || !right)
        return false;

    char leftBuffer[4096];
    char rightBuffer[4096];
    for (;;)
    {
        left.read(leftBuffer, sizeof(leftBuffer));
        right.read(rightBuffer, sizeof(rightBuffer));
        const std::streamsize leftBytes = left.gcount();
        const std::streamsize rightBytes = right.gcount();
        if (leftBytes != rightBytes ||
            (leftBytes > 0 && std::memcmp(leftBuffer, rightBuffer,
                static_cast<size_t>(leftBytes)) != 0))
            return false;
        if (leftBytes == 0)
            return left.eof() && right.eof();
        if (left.eof() != right.eof())
            return false;
    }
}

static bool HasArg(int argc, char** argv, const char* name) {
    for (int i = 1; i < argc; ++i) if (std::strcmp(argv[i], name) == 0) return true;
    return false;
}
static const char* GetArgValue(int argc, char** argv, const char* name, const char* defVal) {
    for (int i = 1; i + 1 < argc; ++i) if (std::strcmp(argv[i], name) == 0) return argv[i + 1];
    return defVal;
}

static bool RunStressAssetSmoke(ID3D11Device* device, ID3D11DeviceContext* context, int argc, char** argv)
{
    const char* manifestArg = GetArgValue(argc, argv, "--manifest", "Assets/StressTest/Manifests/stress_runtime_manifest_v2.json");
    const char* sceneArg = GetArgValue(argc, argv, "--scene", "A");
    const char* countArg = GetArgValue(argc, argv, "--count", "2");
    const int count = (std::max)(1, std::atoi(countArg));

    std::printf("INFO : stress smoke starting manifest=%s scene=%s count=%d\n", manifestArg, sceneArg, count);

    ob::StressManifest manifest;
    std::string manifestErr;
    std::string manifestPath = manifestArg;
    namespace fs = std::filesystem;
    if (!fs::path(manifestPath).is_absolute()) {
        fs::path cwd = fs::current_path();
        if (fs::exists(cwd / manifestPath)) manifestPath = (cwd / manifestPath).string();
        else if (fs::exists(cwd / "OblivionEngine" / manifestPath)) manifestPath = (cwd / "OblivionEngine" / manifestPath).string();
    }
    std::printf("INFO : stress smoke resolved manifest path=%s\n", manifestPath.c_str());
    if (!ob::LoadStressManifest(manifestPath, manifest, manifestErr)) {
        std::printf("FAIL : stress manifest load (%s)\n", manifestErr.c_str());
        return false;
    }
    std::printf("OK   : stress manifest loaded schema=%s assets=%zu\n", manifest.schema.c_str(), manifest.assets.size());

    ob::Renderer renderer;
    const bool initOk = renderer.Init(device, context);
    std::printf("%s: renderer.Init for stress smoke (%s)\n", initOk ? "OK   " : "FAIL ", renderer.Error().c_str());
    if (!initOk) return false;

    const bool importedInstancing = !HasArg(argc, argv, "--no-instancing");
    renderer.SetImportedInstancingEnabled(importedInstancing);
    std::printf("INFO : imported instancing=%s\n", importedInstancing ? "ON" : "OFF");

    ob::StressSceneConfig cfg;
    cfg.scene = sceneArg[0];
    cfg.count = count;
    cfg.useProxy = !HasArg(argc, argv, "--no-proxy");
    ob::StressSceneBuildResult built = ob::BuildStressScene(manifest, cfg);
    std::printf("INFO : stress smoke scene=%c objects=%u estTriangles=%u proxy=%d\n", cfg.scene, built.totalObjects, built.totalTriangles, cfg.useProxy ? 1 : 0);

    std::vector<ob::SceneObject> objs;
    objs.reserve(built.objects.size());
    int meshOkCount = 0, meshFailCount = 0;
    std::vector<std::string> loadedMeshes;
    for (const auto& o : built.objects) {
        std::string err;
        if (!o.meshAssetPath.empty()) {
            bool already = false;
            for (const auto& pth : loadedMeshes) { if (pth == o.meshAssetPath) { already = true; break; } }
            if (!already) {
                std::printf("INFO : loading mesh %s\n", o.meshAssetPath.c_str());
                bool ok = renderer.LoadMeshAsset(o.meshAssetPath, err);
                loadedMeshes.push_back(o.meshAssetPath);
                if (ok) { ++meshOkCount; std::printf("OK   : mesh loaded (%d unique)\n", (int)loadedMeshes.size()); }
                else { ++meshFailCount; std::printf("FAIL : mesh load %s (%s)\n", o.meshAssetPath.c_str(), err.c_str()); }
            }
        }
        ob::SceneObject so;
        so.world = ob::TRS(o.pos, o.rot, o.scl);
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
        if (so.matId < 0) so.matId = 0;
        so.cast = o.cast;
        so.recv = o.recv;
        objs.push_back(so);
    }
    std::printf("INFO : stress smoke meshOk=%d meshFail=%d renderObjects=%zu\n", meshOkCount, meshFailCount, objs.size());

    ob::SceneLight light;
    light.dirToSun = ob::Normalize(ob::Vec3(0.35f, 1.0f, 0.25f));
    ob::View cam;
    cam.pos = ob::Vec3(-40.0f, 25.0f, -40.0f);
    cam.fwd = ob::Normalize(ob::Vec3(1.0f, -0.25f, 1.0f));
    cam.up = ob::Vec3(0,1,0); cam.fovYDeg = 60.0f; cam.nearZ = 0.1f; cam.farZ = 2000.0f;
    for (int i = 0; i < 5; ++i)
        renderer.Render(cam, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), 0.016f * (float)i);
    // Bounded settle for async texture streaming so smoke can report real residency evidence.
    for (int i = 0; i < 240; ++i) {
        renderer.Render(cam, light, objs.empty() ? nullptr : objs.data(), (int)objs.size(), 0.2f + 0.016f * (float)i);
        const ob::RenderStats s = renderer.Stats();
        const bool idle = (s.pendingTextureLoads == 0 && s.textureDecodeJobsQueued == 0 && s.textureUpgradeQueueDepth == 0 && s.texturePendingUploadBytes == 0);
        if (idle) break;
        ::Sleep(10);
    }
    const ob::RenderStats st = renderer.Stats();
    std::printf("INFO : stress smoke drawCalls=%d triangles=%llu clodRendered=%u clodFallback=%u\n",
        st.drawCalls, (unsigned long long)st.triangles, st.clodObjectsRendered, st.clodObjectsFallback);
    std::printf("INFO : stress smoke importedInst enabled=%d submitted=%u visible=%u rendered=%u batches=%u instDC=%u fallbackDC=%u fallbackObj=%u culledFrustum=%u culledDist=%u culledCap=%u instTris=%llu uploadKB=%.2f\n",
        st.importedInstancingEnabled ? 1 : 0,
        st.importedInstancesSubmitted, st.importedInstancesVisible, st.importedInstancesRendered,
        st.importedBatches, st.importedInstancedDrawCalls, st.importedFallbackDrawCalls, st.importedFallbackObjects,
        st.importedInstancesFrustumCulled, st.importedInstancesDistanceCulled, st.importedCulledByCapacity,
        (unsigned long long)st.importedRenderedTriangles,
        (double)st.importedInstanceUploadBytesThisFrame / 1024.0);
    std::printf("INFO : stress smoke texPBR req=%u dec=%u up=%u miss=%u fallback=%u mats=%u pbrActive=%u resident=%d/%d mem=%.2f/%.2fMiB decodedCPU=%.2f/%.2fMiB pendUp=%.2f/%.2fMiB\n",
        st.texturesRequestedThisFrame, st.texturesDecodedThisFrame, st.texturesUploadedThisFrame,
        st.missingMaterialTextures, st.fallbackMaterialBindings,
        st.materialTableCount, st.pbrMaterialsActive,
        st.residentTextureCount, st.textureCount,
        (double)st.textureMemoryBytes/(1024.0*1024.0), (double)st.textureMemoryBudgetBytes/(1024.0*1024.0),
        (double)st.textureDecodedCpuBytes/(1024.0*1024.0), (double)st.textureDecodedCpuBudgetBytes/(1024.0*1024.0),
        (double)st.texturePendingUploadBytes/(1024.0*1024.0), (double)st.texturePendingUploadBudgetBytesConfig/(1024.0*1024.0));
    std::printf("INFO : stress smoke mip full4K=%u partial=%u fallbackOnly=%u res4K=%u res2K=%u res<=1K=%u up(+%u/-%u total +%llu/-%llu) deferBud=%u deferMem=%u q=%u\n",
        st.fullTexture4KResidentCount, st.partialMipResidentCount, st.texturesFallbackOnly,
        st.textureResident4KCount, st.textureResident2KCount, st.textureResident1KOrLessCount,
        st.textureResidentMipUpgradesThisFrame, st.textureResidentMipDowngradesThisFrame,
        (unsigned long long)st.textureResidentMipUpgradesTotal, (unsigned long long)st.textureResidentMipDowngradesTotal,
        st.textureMipUpgradesDeferredBudget, st.textureMipUpgradesDeferredMemory, st.textureUpgradeQueueDepth);
    std::printf("INFO : stress smoke vis visTex=%u visMat=%u visReq=%.2fMiB visRes=%.2fMiB unsupportedPbrTexDraws=%u\n",
        st.textureVisibleTexturesThisFrame, st.textureUniqueMaterialsVisibleThisFrame,
        (double)st.textureVisibleRequestedBytesThisFrame/(1024.0*1024.0), (double)st.textureVisibleResidentBytesThisFrame/(1024.0*1024.0),
        st.unsupportedPbrTexturePathDraws);
    renderer.Shutdown();
    return meshFailCount == 0 && st.drawCalls > 0;
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const bool requestDebugLayer = HasArg(argc, argv, "--debug-layer");
    const bool stressSmoke = HasArg(argc, argv, "--stress-smoke");
    ob::WorldPosition normalizedPosition;
    const bool negativeAndBoundaryNormalization =
        normalizedPosition.SetRegionOffset(7, -4, 9, ob::Vec3d(65538.25, -0.25, -65537.5)) &&
        normalizedPosition.regionX == 8 && normalizedPosition.local.x == 2.25 &&
        normalizedPosition.regionY == -5 && normalizedPosition.local.y == 65535.75 &&
        normalizedPosition.regionZ == 7 && normalizedPosition.local.z == 65534.5;
    ob::WorldPosition crossingPosition;
    const bool regionBoundaryCrossing =
        crossingPosition.SetRegionOffset(3, 0, 0, ob::Vec3d(65535.0, 0.0, 0.0)) &&
        crossingPosition.AddOffset(ob::Vec3d(2.5, 0.0, 0.0)) &&
        crossingPosition.regionX == 4 && crossingPosition.local.x == 1.5;
    ob::WorldPosition distantOrigin;
    const bool distantOriginCreated = distantOrigin.SetRegionOffset(
        9000000000000LL, -8000000000000LL, 1234567890123LL,
        ob::Vec3d(123.25, 456.5, 789.75));
    ob::WorldPosition distantCamera = distantOrigin;
    const ob::Vec3d expectedDistantDelta(2048.125, 37.5, 4095.75);
    ob::Vec3d recoveredDistantDelta;
    const bool distantRelativePosition = distantOriginCreated &&
        distantCamera.AddOffset(expectedDistantDelta) &&
        distantCamera.TryDeltaFrom(distantOrigin, recoveredDistantDelta) &&
        recoveredDistantDelta.x == expectedDistantDelta.x &&
        recoveredDistantDelta.y == expectedDistantDelta.y &&
        recoveredDistantDelta.z == expectedDistantDelta.z;
    ob::FlyCam regionFlyCamera;
    const bool regionFlyCameraCreated = regionFlyCamera.worldPosition.SetRegionOffset(
        41, -4, 19, ob::Vec3d(65530.0, 123.0, 65530.0));
    regionFlyCamera.hasWorldPosition = regionFlyCameraCreated;
    regionFlyCamera.pos = ob::Vec3(65530.0f, 123.0f, 65530.0f);
    ob::WorldPosition expectedFlyCameraPosition = regionFlyCamera.worldPosition;
    const ob::Vec3d flyStep(12.0, -5.0, 10.0);
    bool regionFlyMovement = regionFlyCameraCreated;
    for (int step = 0; step < 8192 && regionFlyMovement; ++step)
    {
        regionFlyMovement = regionFlyCamera.Translate(flyStep) &&
            expectedFlyCameraPosition.AddOffset(flyStep);
    }
    regionFlyMovement = regionFlyMovement &&
        regionFlyCamera.worldPosition.regionX == expectedFlyCameraPosition.regionX &&
        regionFlyCamera.worldPosition.regionY == expectedFlyCameraPosition.regionY &&
        regionFlyCamera.worldPosition.regionZ == expectedFlyCameraPosition.regionZ &&
        regionFlyCamera.worldPosition.local.x == expectedFlyCameraPosition.local.x &&
        regionFlyCamera.worldPosition.local.y == expectedFlyCameraPosition.local.y &&
        regionFlyCamera.worldPosition.local.z == expectedFlyCameraPosition.local.z;

    ob::FlyCam overflowFlyCamera;
    const bool overflowCameraCreated = overflowFlyCamera.worldPosition.SetRegionOffset(
        (std::numeric_limits<int64_t>::max)(), 0, 0, ob::Vec3d(65535.5, 2.0, 3.0));
    overflowFlyCamera.hasWorldPosition = overflowCameraCreated;
    overflowFlyCamera.pos = ob::Vec3(10.0f, 20.0f, 30.0f);
    const bool failedCameraMoveIsAtomic = overflowCameraCreated &&
        !overflowFlyCamera.Translate(ob::Vec3d(1.0, 0.0, 0.0)) &&
        overflowFlyCamera.pos.x == 10.0f && overflowFlyCamera.pos.y == 20.0f &&
        overflowFlyCamera.pos.z == 30.0f &&
        overflowFlyCamera.worldPosition.regionX == (std::numeric_limits<int64_t>::max)() &&
        overflowFlyCamera.worldPosition.local.x == 65535.5;
    const bool regionCameraMovementPassed = regionFlyMovement && failedCameraMoveIsAtomic;
    std::printf("%s: shared fly-camera movement crosses many signed 64-bit X/Y/Z regions and rejects overflow atomically\n",
        regionCameraMovementPassed ? "OK   " : "FAIL ");
    const bool worldPositionMathPassed = negativeAndBoundaryNormalization &&
        regionBoundaryCrossing && distantRelativePosition && regionCameraMovementPassed;
    std::printf("%s: region coordinates normalize negative offsets, cross boundaries, and retain exact local deltas at distant origins\n",
        worldPositionMathPassed ? "OK   " : "FAIL ");

    std::error_code sceneProbeError;
    std::filesystem::create_directories("build_probe", sceneProbeError);
    ob::SceneDocument regionSceneDocument;
    regionSceneDocument.name = "RegionPersistenceProbe";
    regionSceneDocument.editorCam.hasWorldPosition = distantOriginCreated;
    regionSceneDocument.editorCam.worldPosition = distantOrigin;
    regionSceneDocument.editorCam.pos = ob::Vec3(
        static_cast<float>(distantOrigin.local.x), static_cast<float>(distantOrigin.local.y),
        static_cast<float>(distantOrigin.local.z));
    ob::SceneObjectData regionRoot;
    regionRoot.id = 1;
    regionRoot.name = "Distant Root";
    regionRoot.hasWorldPosition = distantOriginCreated;
    regionRoot.worldPosition = distantOrigin;
    regionRoot.pos[0] = static_cast<float>(distantOrigin.local.x);
    regionRoot.pos[1] = static_cast<float>(distantOrigin.local.y);
    regionRoot.pos[2] = static_cast<float>(distantOrigin.local.z);
    ob::SceneObjectData regionChild;
    regionChild.id = 2;
    regionChild.parentId = regionRoot.id;
    regionChild.name = "Hierarchical Child";
    regionChild.hasMesh = true;
    regionChild.pos[0] = 2.25f;
    regionChild.pos[1] = -0.5f;
    regionChild.pos[2] = 3.125f;
    regionSceneDocument.objs = { regionRoot, regionChild };
    regionSceneDocument.nextId = 3;
    ob::WorldPosition childBeforeSave;
    const bool childPositionBeforeSave = ob::TryGetWorldPosition(
        regionSceneDocument, regionChild.id, childBeforeSave);
    const std::string regionScenePath = "build_probe\\scene_region_roundtrip.scene";
    const bool regionSceneSaved = !sceneProbeError && childPositionBeforeSave &&
        ob::SaveSceneFile(regionSceneDocument, regionScenePath);
    ob::SceneDocument reloadedRegionScene;
    const bool regionSceneLoaded = regionSceneSaved &&
        ob::LoadSceneFile(reloadedRegionScene, regionScenePath);
    ob::WorldPosition childAfterLoad;
    const bool childPositionAfterLoad = regionSceneLoaded && ob::TryGetWorldPosition(
        reloadedRegionScene, regionChild.id, childAfterLoad);
    ob::Vec3d childRoundTripDelta;
    const bool childRoundTripExact = childPositionBeforeSave && childPositionAfterLoad &&
        childAfterLoad.TryDeltaFrom(childBeforeSave, childRoundTripDelta) &&
        childRoundTripDelta.x == 0.0 && childRoundTripDelta.y == 0.0 &&
        childRoundTripDelta.z == 0.0 && reloadedRegionScene.objs.size() == 2 &&
        reloadedRegionScene.objs[0].hasWorldPosition &&
        reloadedRegionScene.objs[0].worldPosition.regionX == distantOrigin.regionX &&
        reloadedRegionScene.objs[0].worldPosition.regionY == distantOrigin.regionY &&
        reloadedRegionScene.objs[0].worldPosition.regionZ == distantOrigin.regionZ &&
        reloadedRegionScene.objs[0].worldPosition.local.x == distantOrigin.local.x &&
        reloadedRegionScene.objs[0].worldPosition.local.y == distantOrigin.local.y &&
        reloadedRegionScene.objs[0].worldPosition.local.z == distantOrigin.local.z;
    const bool cameraRoundTripExact = regionSceneLoaded &&
        reloadedRegionScene.editorCam.hasWorldPosition &&
        reloadedRegionScene.editorCam.worldPosition.regionX == distantOrigin.regionX &&
        reloadedRegionScene.editorCam.worldPosition.regionY == distantOrigin.regionY &&
        reloadedRegionScene.editorCam.worldPosition.regionZ == distantOrigin.regionZ &&
        reloadedRegionScene.editorCam.worldPosition.local.x == distantOrigin.local.x &&
        reloadedRegionScene.editorCam.worldPosition.local.y == distantOrigin.local.y &&
        reloadedRegionScene.editorCam.worldPosition.local.z == distantOrigin.local.z;

    const std::string legacyScenePath = "build_probe\\scene_legacy_v2.scene";
    {
        std::ofstream legacyScene(legacyScenePath, std::ios::out | std::ios::trunc);
        legacyScene << "OBLIVION_SCENE 2\nnextId 2\nselectedId 1\nOBJECT\nid 1\n"
            << "parentId 0\nname \"Legacy Cube\"\npos 1.25 2.5 -3.75\nEND_OBJECT\n";
    }
    ob::SceneDocument legacySceneDocument;
    const bool legacySceneLoaded = ob::LoadSceneFile(legacySceneDocument, legacyScenePath);
    const bool legacySceneCompatibility = legacySceneLoaded &&
        legacySceneDocument.objs.size() == 1 &&
        legacySceneDocument.objs[0].pos[0] == 1.25f &&
        legacySceneDocument.objs[0].pos[1] == 2.5f &&
        legacySceneDocument.objs[0].pos[2] == -3.75f &&
        !legacySceneDocument.objs[0].hasWorldPosition;
    const bool sceneDocumentRegionPassed = childRoundTripExact && cameraRoundTripExact && legacySceneCompatibility;
    std::printf("%s: scene v3 saves exact object and editor-camera regions with hierarchy-relative children; v2 files still load\n",
        sceneDocumentRegionPassed ? "OK   " : "FAIL ");

    // ---- Physics foundation smoke/integration checks (Milestone 4) --------
    ob::PhysicsWorld physicsProbe;
    ob::PhysicsBody staticBody;
    staticBody.id = 1;
    staticBody.type = ob::PhysicsBodyType::Static;
    staticBody.dynamic = false;
    staticBody.position = distantOrigin;
    physicsProbe.AddBody(staticBody);
    ob::PhysicsCollider staticCollider;
    staticCollider.id = 10;
    staticCollider.bodyId = 1;
    staticCollider.position = distantOrigin;
    staticCollider.shape = ob::PhysicsShapeType::Box;
    staticCollider.halfExtents = ob::Vec3d(1.0, 1.0, 1.0);
    physicsProbe.AddCollider(staticCollider);

    ob::PhysicsBody dynamicBody;
    dynamicBody.id = 2;
    dynamicBody.type = ob::PhysicsBodyType::Dynamic;
    dynamicBody.dynamic = true;
    dynamicBody.position = distantOrigin;
    dynamicBody.position.AddOffset(ob::Vec3d(0.0, 3.0, 0.0));
    dynamicBody.velocity = ob::Vec3d(0.0, -1.0, 0.0);
    dynamicBody.mass = 1.0;
    physicsProbe.AddBody(dynamicBody);
    ob::PhysicsCollider dynamicCollider;
    dynamicCollider.id = 20;
    dynamicCollider.bodyId = 2;
    dynamicCollider.position = distantOrigin;
    dynamicCollider.position.AddOffset(ob::Vec3d(0.0, 3.0, 0.0));
    dynamicCollider.shape = ob::PhysicsShapeType::Box;
    dynamicCollider.halfExtents = ob::Vec3d(0.5, 0.5, 0.5);
    physicsProbe.AddCollider(dynamicCollider);

    bool physicsSimulated = true;
    for (int i = 0; i < 240 && physicsSimulated; ++i)
        physicsSimulated = physicsProbe.Step(1.0 / 60.0, ob::Vec3d(0.0, -9.81, 0.0));
    const ob::PhysicsBody* settled = physicsProbe.FindBody(2);
    ob::Vec3d settledDelta;
    const bool physicsSettled = physicsSimulated && settled &&
        settled->position.TryDeltaFrom(distantOrigin, settledDelta) &&
        settledDelta.y > 0.8 && settledDelta.y < 3.5;

    // Region-boundary broadphase/query test across X/Z region boundary.
    ob::PhysicsWorld boundaryPhysics;
    ob::WorldPosition boundaryOrigin;
    const bool boundaryOriginReady = boundaryOrigin.SetRegionOffset(
        9000000000001LL, -2, 7000000000003LL, ob::Vec3d(65535.5, 100.0, 65535.25));
    ob::PhysicsBody boundaryBody;
    boundaryBody.id = 100;
    boundaryBody.type = ob::PhysicsBodyType::Static;
    boundaryBody.dynamic = false;
    boundaryBody.position = boundaryOrigin;
    boundaryPhysics.AddBody(boundaryBody);
    ob::PhysicsCollider boundaryCollider;
    boundaryCollider.id = 1000;
    boundaryCollider.bodyId = 100;
    boundaryCollider.position = boundaryOrigin;
    boundaryCollider.shape = ob::PhysicsShapeType::Sphere;
    boundaryCollider.radius = 2.0;
    boundaryPhysics.AddCollider(boundaryCollider);
    ob::PhysicsBody boundaryDyn;
    boundaryDyn.id = 101;
    boundaryDyn.type = ob::PhysicsBodyType::Dynamic;
    boundaryDyn.dynamic = true;
    boundaryDyn.position = boundaryOrigin;
    boundaryDyn.position.AddOffset(ob::Vec3d(0.5, 0.0, 0.5));
    boundaryPhysics.AddBody(boundaryDyn);
    ob::PhysicsCollider boundaryDynCollider;
    boundaryDynCollider.id = 1001;
    boundaryDynCollider.bodyId = 101;
    boundaryDynCollider.position = boundaryDyn.position;
    boundaryDynCollider.shape = ob::PhysicsShapeType::Sphere;
    boundaryDynCollider.radius = 1.0;
    boundaryPhysics.AddCollider(boundaryDynCollider);
    std::vector<ob::PhysicsOverlapHit> overlapHits;
    const bool boundaryOverlap = boundaryOriginReady &&
        boundaryPhysics.QueryOverlapSphere(boundaryDyn.position, 1.0, overlapHits);
    bool boundaryFoundStatic = false;
    for (const auto& hit : overlapHits)
        if (hit.colliderId == 1000) boundaryFoundStatic = true;
    ob::PhysicsRay ray;
    ray.origin = boundaryDyn.position;
    ray.origin.AddOffset(ob::Vec3d(-10.0, 0.0, 0.0));
    ray.direction = ob::Vec3d(1.0, 0.0, 0.0);
    ray.maxDistance = 100.0;
    ob::PhysicsRaycastHit rayHit;
    const bool boundaryRay = boundaryPhysics.Raycast(ray, rayHit, true);
    const bool boundaryRayHit = boundaryRay && rayHit.hit && (rayHit.colliderId == 1000 || rayHit.colliderId == 1001);
    const bool physicsBoundaryPassed = boundaryOverlap && boundaryFoundStatic && boundaryRayHit;

    // Scene serialization/runtime integration smoke test.
    ob::SceneDocument physicsScene;
    ob::SceneObjectData floorObj;
    floorObj.id = 1;
    floorObj.name = "Floor";
    floorObj.pos[0] = 0.0f; floorObj.pos[1] = 0.0f; floorObj.pos[2] = 0.0f;
    floorObj.hasPhysicsBody = true;
    floorObj.physicsBodyType = 0; // static
    floorObj.hasCollider = true;
    floorObj.colliderShape = 0;
    floorObj.colliderHalfExtents[0] = 10.0f; floorObj.colliderHalfExtents[1] = 0.5f; floorObj.colliderHalfExtents[2] = 10.0f;
    ob::SceneObjectData ballObj;
    ballObj.id = 2;
    ballObj.name = "Ball";
    ballObj.pos[0] = 0.0f; ballObj.pos[1] = 4.0f; ballObj.pos[2] = 0.0f;
    ballObj.hasPhysicsBody = true;
    ballObj.physicsBodyType = 1; // dynamic
    ballObj.physicsMass = 1.0f;
    ballObj.hasCollider = true;
    ballObj.colliderShape = 1;
    ballObj.colliderRadius = 0.5f;
    physicsScene.objs = { floorObj, ballObj };
    physicsScene.nextId = 3;
    physicsScene.selectedId = 2;

    const std::string physicsScenePath = "build_probe\\scene_physics_v4.scene";
    const bool physicsSceneSaved = ob::SaveSceneFile(physicsScene, physicsScenePath);
    ob::SceneDocument loadedPhysicsScene;
    const bool physicsSceneLoaded = physicsSceneSaved && ob::LoadSceneFile(loadedPhysicsScene, physicsScenePath);
    const bool physicsSceneRoundTrip = physicsSceneLoaded && loadedPhysicsScene.objs.size() == 2 &&
        loadedPhysicsScene.objs[1].hasPhysicsBody && loadedPhysicsScene.objs[1].physicsBodyType == 1 &&
        loadedPhysicsScene.objs[1].hasCollider && loadedPhysicsScene.objs[1].colliderShape == 1 &&
        std::abs(loadedPhysicsScene.objs[1].colliderRadius - 0.5f) < 0.0001f;

    ob::ScenePhysicsRuntime runtime;
    bool runtimeBuilt = runtime.BuildFromScene(loadedPhysicsScene);
    bool runtimeStepped = runtimeBuilt;
    for (int i = 0; i < 240 && runtimeStepped; ++i)
        runtimeStepped = runtime.Step(loadedPhysicsScene, 1.0 / 60.0);
    const ob::SceneObjectData* runtimeBall = ob::FindObj(loadedPhysicsScene, 2);
    const bool runtimeBallMoved = runtimeStepped && runtimeBall && runtimeBall->pos[1] < 3.5f && runtimeBall->pos[1] > 0.2f;

    // Scene collision query smoke (editor-side query API).
    std::vector<ob::SceneCollisionQueries::Hit> queryHits;
    ob::WorldPosition queryCenter;
    const bool queryCenterOk = ob::WorldPosition::TryFromAbsolute(ob::Vec3d(0.0, 0.5, 0.0), queryCenter);
    const bool sceneQueryWorked = queryCenterOk && ob::SceneCollisionQueries::OverlapBox(loadedPhysicsScene, queryCenter, ob::Vec3d(2.0, 2.0, 2.0), queryHits, true) && !queryHits.empty();

    const bool physicsFoundationPassed = physicsSettled && physicsBoundaryPassed && physicsSceneRoundTrip && runtimeBallMoved && sceneQueryWorked;
    std::printf("%s: physics foundation simulates bodies/colliders and resolves contacts at a large-world origin\n",
        physicsSettled ? "OK   " : "FAIL ");
    std::printf("%s: physics broadphase/queries work across signed 64-bit region boundaries\n",
        physicsBoundaryPassed ? "OK   " : "FAIL ");
    std::printf("%s: scene v4 round-trips physics components and runtime steps dynamic bodies\n",
        (physicsSceneRoundTrip && runtimeBallMoved) ? "OK   " : "FAIL ");
    std::printf("%s: scene collision query API returns authored collider hits\n",
        sceneQueryWorked ? "OK   " : "FAIL ");

    // ---- 1. Create a hardware D3D11 device (no swap chain) ----------------
    ID3D11Device*        device  = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL    level;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    DXGI_ADAPTER_DESC1 selectedAdapterDesc = {};
    IDXGIAdapter1* selectedAdapter = ob::gpu::PickMainHardwareAdapter(&selectedAdapterDesc);
    if (!selectedAdapter)
    {
        std::printf("FAIL: no hardware GPU adapter found\n");
        return 1;
    }
    HWND probeWindow = CreateWindowExW(0, L"STATIC", L"OBLIVION GPU selection probe",
        WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!probeWindow)
    {
        selectedAdapter->Release();
        std::printf("FAIL: could not create hidden swap-chain test window\n");
        return 1;
    }
    DXGI_SWAP_CHAIN_DESC swapDesc = {};
    swapDesc.BufferCount = 2;
    swapDesc.BufferDesc.Width = 64;
    swapDesc.BufferDesc.Height = 64;
    swapDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapDesc.OutputWindow = probeWindow;
    swapDesc.SampleDesc.Count = 1;
    swapDesc.Windowed = TRUE;
    swapDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swapChain = nullptr;

    UINT deviceFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (requestDebugLayer)
        deviceFlags |= D3D11_CREATE_DEVICE_DEBUG;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        selectedAdapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        deviceFlags,
        levels, 2, D3D11_SDK_VERSION,
        &swapDesc, &swapChain,
        &device, &level, &context);
    selectedAdapter->Release();

    if (FAILED(hr))
    {
        DestroyWindow(probeWindow);
        std::printf("FAIL: D3D11CreateDeviceAndSwapChain%s on %ls returned 0x%08X\n",
                    requestDebugLayer ? " (--debug-layer)" : "",
                    selectedAdapterDesc.Description, (unsigned)hr);
        if (requestDebugLayer && hr == DXGI_ERROR_SDK_COMPONENT_MISSING)
            std::printf("BLOCKED: the 64-bit D3D11 SDK debug layer is not installed.\n");
        return 1;
    }
    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* actualAdapter = nullptr;
    DXGI_ADAPTER_DESC actualAdapterDesc = {};
    const bool actualAdapterAvailable =
        SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice),
            reinterpret_cast<void**>(&dxgiDevice))) && dxgiDevice &&
        SUCCEEDED(dxgiDevice->GetAdapter(&actualAdapter)) && actualAdapter &&
        SUCCEEDED(actualAdapter->GetDesc(&actualAdapterDesc));
    const bool actualAdapterMatches = actualAdapterAvailable &&
        actualAdapterDesc.AdapterLuid.LowPart == selectedAdapterDesc.AdapterLuid.LowPart &&
        actualAdapterDesc.AdapterLuid.HighPart == selectedAdapterDesc.AdapterLuid.HighPart;
    if (actualAdapter)
        actualAdapter->Release();
    if (dxgiDevice)
        dxgiDevice->Release();
    if (!actualAdapterMatches)
    {
        if (context) context->Release();
        if (device) device->Release();
        if (swapChain) swapChain->Release();
        DestroyWindow(probeWindow);
        std::printf("FAIL: created device adapter did not match the selected GPU\n");
        return 1;
    }

    std::printf("OK   : D3D11CreateDeviceAndSwapChain%s on %ls (%.2f GiB dedicated, feature level %u)\n",
                requestDebugLayer ? " with debug layer" : "",
                actualAdapterDesc.Description,
                static_cast<double>(selectedAdapterDesc.DedicatedVideoMemory) / (1024.0 * 1024.0 * 1024.0),
                (unsigned)level);

    ID3D11InfoQueue* infoQueue = nullptr;
    if (requestDebugLayer)
    {
        hr = device->QueryInterface(__uuidof(ID3D11InfoQueue),
                                    reinterpret_cast<void**>(&infoQueue));
        if (FAILED(hr) || !infoQueue)
        {
            std::printf("FAIL: debug device did not expose ID3D11InfoQueue (0x%08X)\n",
                        (unsigned)hr);
            context->Release();
            device->Release();
            swapChain->Release();
            DestroyWindow(probeWindow);
            return 1;
        }
        infoQueue->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_CORRUPTION, FALSE);
        infoQueue->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_ERROR, FALSE);
    }

    if (stressSmoke) {
        const bool smokeOk = RunStressAssetSmoke(device, context, argc, argv);

        bool debugLayerClean = true;
        if (infoQueue) {
            SIZE_T warningCount = 0;
            SIZE_T errorCount = 0;
            const UINT64 messageCount = infoQueue->GetNumStoredMessages();
            for (UINT64 index = 0; index < messageCount; ++index) {
                SIZE_T messageBytes = 0;
                if (FAILED(infoQueue->GetMessage(index, nullptr, &messageBytes)) || messageBytes == 0) continue;
                std::vector<unsigned char> messageStorage(messageBytes);
                auto* message = reinterpret_cast<D3D11_MESSAGE*>(messageStorage.data());
                if (FAILED(infoQueue->GetMessage(index, message, &messageBytes))) continue;
                if (message->Severity == D3D11_MESSAGE_SEVERITY_WARNING) ++warningCount;
                else if (message->Severity == D3D11_MESSAGE_SEVERITY_ERROR ||
                         message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION) ++errorCount;
            }
            debugLayerClean = warningCount == 0 && errorCount == 0;
            std::printf("%s: D3D11 debug layer messages through stress smoke: %llu warning, %llu error/corruption (total %llu)\n",
                        debugLayerClean ? "OK   " : "FAIL ",
                        (unsigned long long)warningCount,
                        (unsigned long long)errorCount,
                        (unsigned long long)messageCount);
            infoQueue->ClearStoredMessages();
        }

        if (infoQueue) infoQueue->Release();
        context->Release();
        device->Release();
        swapChain->Release();
        DestroyWindow(probeWindow);
        const bool finalOk = smokeOk && (!requestDebugLayer || debugLayerClean);
        std::printf("%s : stress asset smoke%s\n", finalOk ? "PASS" : "FAIL", requestDebugLayer ? " with D3D11 debug layer" : "");
        return finalOk ? 0 : 5;
    }

    // ---- 2. Run the real Renderer::Init ------------------------------
    ob::Renderer renderer;
    if (!renderer.Init(device, context))
    {
        std::printf("FAIL: Renderer::Init -> %s\n", renderer.Error().c_str());
        if (infoQueue)
            infoQueue->Release();
        context->Release();
        device->Release();
        swapChain->Release();
        DestroyWindow(probeWindow);
        return 2;
    }
    renderer.Resize(1280, 720);
    std::printf("OK   : Renderer::Init (Ready=%d, %dx%d, errors=%s)\n",
                (int)renderer.Ready(), renderer.Width(), renderer.Height(),
                renderer.Error().empty() ? "none" : renderer.Error().c_str());

    // ---- 3. A couple of SCENE frames, shadows OFF (default) ----------
    ob::View cam;                 // default fly-cam at (5,3.5,-8)
    ob::SceneLight light;         // default sun

    ob::SceneObject objects[3];
    objects[0].meshIndex = ob::PRIM_CUBE;
    objects[1].meshIndex = ob::PRIM_SPHERE;
    objects[2].meshIndex = ob::PRIM_CYLINDER;

    for (int f = 0; f < 2; ++f)
    {
        renderer.Render(cam, light, objects, 3, 0.016f * (float)f);
    }

    // Compare local scene rendering with exact region-based transforms. The
    // camera crosses the x-region boundary while two overlapping transparent
    // objects exercise the same sorting path, and shadows stay enabled for both.
    ob::SceneObject sceneReference[3] = { objects[0], objects[1], objects[2] };
    ob::View sceneLocalCam = cam;
    sceneLocalCam.pos = ob::Vec3(10000.0f, 3.5f, 9992.0f);
    ob::WorldPosition sceneLocalCameraPosition;
    const bool sceneLocalCameraReady = sceneLocalCameraPosition.SetRegionOffset(
        0, 0, 0, ob::Vec3d(sceneLocalCam.pos.x, sceneLocalCam.pos.y, sceneLocalCam.pos.z));
    if (sceneLocalCameraReady)
        sceneLocalCam.SetWorldPosition(sceneLocalCameraPosition);
    sceneReference[0].world.m[3][0] = 10000.0f;
    sceneReference[0].world.m[3][2] = 10000.0f;
    sceneReference[1].world.m[3][0] = 10000.0f;
    sceneReference[1].world.m[3][2] = 10002.0f;
    sceneReference[1].opacity = 0.55f;
    sceneReference[1].color = ob::Vec3(0.2f, 0.45f, 1.0f);
    sceneReference[2].world.m[3][0] = 10000.0f;
    sceneReference[2].world.m[3][2] = 10004.0f;
    sceneReference[2].opacity = 0.55f;
    sceneReference[2].color = ob::Vec3(1.0f, 0.3f, 0.2f);
    bool sceneReferenceReady = sceneLocalCameraReady;
    for (int i = 0; i < 3 && sceneReferenceReady; ++i)
    {
        sceneReference[i].hasWorldPosition = sceneReference[i].worldPosition.SetRegionOffset(
            0, 0, 0, ob::Vec3d(sceneReference[i].world.m[3][0],
                sceneReference[i].world.m[3][1], sceneReference[i].world.m[3][2]));
        sceneReferenceReady = sceneReference[i].hasWorldPosition;
    }

    renderer.SetShadowsEnabled(true);
    const bool sceneShadowsEnabled = renderer.IsShadowsEnabled();
    if (sceneReferenceReady)
        renderer.Render(sceneLocalCam, light, sceneReference, 3, 0.05f);
    const int localSceneDrawCalls = renderer.Stats().drawCalls;
    const uint64_t localSceneTriangles = renderer.Stats().triangles;
    uint64_t localSceneVariedPixels = 0;
    const bool localSceneCapture = CaptureColorTargetBmp(renderer,
        "build_probe\\scene_region_local.bmp", localSceneVariedPixels);

    ob::WorldPosition sceneOrigin;
    const bool sceneOriginReady = sceneOrigin.SetRegionOffset(
        distantOrigin.regionX, 0, distantOrigin.regionZ,
        ob::Vec3d(60000.0, 0.0, 790.0));
    ob::WorldPosition sceneCameraPosition = sceneOrigin;
    const bool sceneCameraReady = sceneOriginReady &&
        sceneCameraPosition.AddOffset(ob::Vec3d(sceneLocalCam.pos.x,
            sceneLocalCam.pos.y, sceneLocalCam.pos.z));
    ob::View regionSceneCam = sceneLocalCam;
    if (sceneCameraReady)
        regionSceneCam.SetWorldPosition(sceneCameraPosition);
    ob::SceneObject regionSceneObjects[3] = {
        sceneReference[0], sceneReference[1], sceneReference[2]
    };
    bool regionSceneObjectsReady = sceneReferenceReady && sceneCameraReady;
    for (int i = 0; i < 3 && regionSceneObjectsReady; ++i)
    {
        regionSceneObjects[i].worldPosition = sceneOrigin;
        regionSceneObjectsReady = regionSceneObjects[i].worldPosition.AddOffset(ob::Vec3d(
            sceneReference[i].world.m[3][0], sceneReference[i].world.m[3][1],
            sceneReference[i].world.m[3][2]));
        regionSceneObjects[i].hasWorldPosition = regionSceneObjectsReady;
    }
    if (regionSceneObjectsReady)
        renderer.Render(regionSceneCam, light, regionSceneObjects, 3, 0.05f);
    const int regionSceneDrawCalls = renderer.Stats().drawCalls;
    const uint64_t regionSceneTriangles = renderer.Stats().triangles;
    uint64_t regionSceneVariedPixels = 0;
    const bool regionSceneCapture = regionSceneObjectsReady && CaptureColorTargetBmp(renderer,
        "build_probe\\scene_region_rebased.bmp", regionSceneVariedPixels);
    const bool regionScenePixelsMatch = localSceneCapture && regionSceneCapture &&
        FilesMatch("build_probe\\scene_region_local.bmp",
            "build_probe\\scene_region_rebased.bmp");
    const bool regionScenePassed = sceneShadowsEnabled && sceneReferenceReady && regionSceneObjectsReady &&
        sceneCameraPosition.regionX == sceneOrigin.regionX + 1 &&
        localSceneDrawCalls == regionSceneDrawCalls &&
        localSceneTriangles == regionSceneTriangles && regionScenePixelsMatch &&
        renderer.Error().empty();
    std::printf("%s: scene region rebase crosses region X, matches draw/triangle counts and color capture (%d/%d draws, %llu/%llu triangles), shadows=%s\n",
        regionScenePassed ? "OK   " : "FAIL ", localSceneDrawCalls,
        regionSceneDrawCalls, (unsigned long long)localSceneTriangles,
        (unsigned long long)regionSceneTriangles,
        sceneShadowsEnabled ? "enabled" : "unavailable");
    renderer.SetShadowsEnabled(false);

    const ob::RenderStats& st = renderer.Stats();
    std::printf("OK   : 2x SCENE frame -> drawCalls=%d, errors=%s, shadows=%d\n",
                st.drawCalls,
                renderer.Error().empty() ? "none" : renderer.Error().c_str(),
                (int)renderer.IsShadowsEnabled());

    // ---- 4. Exercise cell-centered GPU residency and culling ----------
    ob::World world;
    ob::WorldConfig cfg;
    cfg.chunks = 64;
    cfg.quads = 4;
    cfg.cell = 8.0f;             // 32 m cells, 2,048 m test world
    cfg.treeAttemptsPerCell = 12;
    cfg.rockAttemptsPerCell = 5;
    cfg.origin = ob::Vec3d(1000000000000.0, -2000000000000.0, 3000000000000.0);
    world.Build(cfg);
    ob::HeightField heightReference;
    heightReference.Generate(cfg.chunks, cfg.quads, cfg.cell, cfg.heightScale, cfg.seed);
    bool heightSamplesMatch = true;
    for (int pass = 0; pass < 2; ++pass)
        for (int z = 0; z < world.hf.n; z += 19)
            for (int x = 0; x < world.hf.n; x += 17)
                heightSamplesMatch = heightSamplesMatch &&
                    world.hf.Sample(x, z) == heightReference.Sample(x, z);
    const uint64_t expectedHeightBytes = static_cast<uint64_t>(world.hf.n) *
        static_cast<uint64_t>(world.hf.n) * sizeof(uint16_t);
    const uint64_t heightCacheBudget = ob::WorldHeightBackingFile::kCacheTileCount *
        ob::WorldHeightBackingFile::kSamplesPerTile * sizeof(uint16_t);
    const bool heightBackedOnDisk = world.hf.h16.empty() && world.hf.HasSamples() &&
        world.hf.BackingBytes() == expectedHeightBytes && heightSamplesMatch &&
        world.hf.CpuResidentBytes() <= heightCacheBudget;
    const bool asyncHeightRequested = world.hf.backing && world.hf.backing->RequestSampleTile(0, 0);
    const bool asyncHeightLoaded = asyncHeightRequested &&
        world.hf.backing->WaitForSampleTile(0, 0, std::chrono::milliseconds(2000));
    const bool asyncHeightMatches = asyncHeightLoaded &&
        world.hf.Sample(0, 0) == heightReference.Sample(0, 0) &&
        world.hf.CpuResidentBytes() <= heightCacheBudget;
    std::printf("%s: height field uses bounded CPU tile backing (%llu backing bytes, %llu/%llu CPU bytes, samples %s)\n",
        heightBackedOnDisk ? "OK   " : "FAIL ",
        (unsigned long long)world.hf.BackingBytes(),
        (unsigned long long)world.hf.CpuResidentBytes(),
        (unsigned long long)heightCacheBudget,
        heightSamplesMatch ? "match" : "DIFFER");
    std::printf("%s: asynchronous height-tile request completes and preserves samples\n",
        asyncHeightMatches ? "OK   " : "FAIL ");
    const uint64_t fullInstances = world.trees.SourceInstanceCount() + world.rocks.SourceInstanceCount();
    const uint64_t backingBytes = world.trees.BackingBytes() + world.rocks.BackingBytes();
    const bool worldBackedOnDisk = world.trees.inst.empty() && world.rocks.inst.empty() &&
        fullInstances > 0 && backingBytes == fullInstances * sizeof(ob::Instance);
    std::printf("%s: world records use cell backing storage (%llu records, %llu bytes)\n",
        worldBackedOnDisk ? "OK   " : "FAIL ",
        (unsigned long long)fullInstances, (unsigned long long)backingBytes);
    const uint64_t metadataBackingBytes = static_cast<uint64_t>(cfg.chunks) * cfg.chunks *
        sizeof(ob::WorldCellMetadata);
    const bool metadataBackedOnDisk = world.bounds.empty() && world.trees.cells.empty() &&
        world.rocks.cells.empty() && world.cellMetadata &&
        world.cellMetadata->BackingBytes() == metadataBackingBytes &&
        world.cellMetadata->CacheBudgetBytes() >= metadataBackingBytes;
    const size_t metadataCellCount = static_cast<size_t>(cfg.chunks) * cfg.chunks;
    if (world.cellMetadata)
    {
        for (size_t index = 0; index < metadataCellCount; ++index)
            world.cellMetadata->RequestCell(index, static_cast<double>(index));
    }
    const bool metadataSweepLoaded = world.cellMetadata &&
        world.cellMetadata->WaitForCell(metadataCellCount - 1, std::chrono::milliseconds(10000));
    if (metadataSweepLoaded)
    {
        world.cellMetadata->RequestCell(0, -1.0);
        world.cellMetadata->WaitForCell(0, std::chrono::milliseconds(2000));
    }
    ob::WorldCellMetadata firstCellMetadata{};
    const bool firstMetadataReadable = world.cellMetadata &&
        world.cellMetadata->TryGetCell(0, firstCellMetadata);
    float expectedCellMin = FLT_MAX;
    float expectedCellMax = -FLT_MAX;
    for (int z = 0; z <= cfg.quads; ++z)
        for (int x = 0; x <= cfg.quads; ++x)
        {
            const float height = heightReference.Sample(x, z);
            expectedCellMin = std::min(expectedCellMin, height);
            expectedCellMax = std::max(expectedCellMax, height);
        }
    const uint64_t metadataResidentBytes = world.cellMetadata
        ? world.cellMetadata->ResidentBytes() : UINT64_MAX;
    const bool metadataStreamingPassed = metadataBackedOnDisk && metadataSweepLoaded &&
        firstMetadataReadable && firstCellMetadata.terrainBounds.minY == expectedCellMin &&
        firstCellMetadata.terrainBounds.maxY == expectedCellMax &&
        static_cast<uint64_t>(firstCellMetadata.trees.first) + firstCellMetadata.trees.count <=
            world.trees.SourceInstanceCount() &&
        static_cast<uint64_t>(firstCellMetadata.rocks.first) + firstCellMetadata.rocks.count <=
            world.rocks.SourceInstanceCount() &&
        world.cellMetadata->AllResident() &&
        world.cellMetadata->PendingCount() == 0 &&
        world.cellMetadata->ResidentCount() == static_cast<uint32_t>(metadataCellCount) &&
        metadataResidentBytes == metadataBackingBytes &&
        metadataResidentBytes <= world.cellMetadata->CacheBudgetBytes() &&
        world.cellMetadata->EvictionCount() == 0 && world.cellMetadata->Error().empty();
    std::printf("%s: scene metadata backing=%llu bytes, cache=%llu/%llu bytes, resident=%u/%zu, pending=%u, loads=%llu, evictions=%llu, allResident=%s\n",
        metadataStreamingPassed ? "OK   " : "FAIL ",
        (unsigned long long)(world.cellMetadata ? world.cellMetadata->BackingBytes() : 0),
        (unsigned long long)metadataResidentBytes,
        (unsigned long long)(world.cellMetadata ? world.cellMetadata->CacheBudgetBytes() : 0),
        world.cellMetadata ? world.cellMetadata->ResidentCount() : 0,
        metadataCellCount,
        world.cellMetadata ? world.cellMetadata->PendingCount() : 0,
        (unsigned long long)(world.cellMetadata ? world.cellMetadata->LoadCount() : 0),
        (unsigned long long)(world.cellMetadata ? world.cellMetadata->EvictionCount() : 0),
        (world.cellMetadata && world.cellMetadata->AllResident()) ? "yes" : "no");
    ob::TerrainGrid terrain = ob::BuildTerrainGrid(cfg.quads);
    renderer.SetWorld(world);
    renderer.SetHeightField(world.hf);
    renderer.SetTerrainGrid(terrain);
    const bool terrainResourcesReady = renderer.SetWorldEnabled(true);
    std::printf("%s: world activates only with a valid GPU height field and terrain buffers\n",
        terrainResourcesReady ? "OK   " : "FAIL ");

    const std::filesystem::path mountainRockTextureRoot =
        std::filesystem::path("Assets") / "Environment" / "Textures" / "rock_face_04_4k";
    ob::Renderer::MaterialPaths cliffMaterialPaths;
    cliffMaterialPaths.albedo = (mountainRockTextureRoot / "rock_face_04_diff_4k.jpg").string();
    cliffMaterialPaths.normal = (mountainRockTextureRoot / "rock_face_04_nor_dx_4k.png").string();
    cliffMaterialPaths.roughness = (mountainRockTextureRoot / "rock_face_04_rough_4k.png").string();
    cliffMaterialPaths.ao = (mountainRockTextureRoot / "rock_face_04_ao_4k.jpg").string();
    cliffMaterialPaths.metallicFactor = 0.0f;
    const int cliffMaterialId = renderer.ResolvePBRMaterial(cliffMaterialPaths);
    const bool cliffMaterialResolved = cliffMaterialId > 0;
    if (cliffMaterialResolved)
        renderer.SetTerrainMaterial(cliffMaterialId);
    std::printf("%s: real 4K mountain albedo/normal/roughness/AO maps resolve as one non-metal PBR terrain material\n",
        cliffMaterialResolved ? "OK   " : "FAIL ");
    const float mountainWorldSize = world.hf.WorldSize();
    const float mountainCenterHeight = world.hf.HeightAt(mountainWorldSize * 0.5f, mountainWorldSize * 0.5f);
    const float tallestMassifHeight = world.hf.HeightAt(mountainWorldSize * 0.53f, mountainWorldSize * 0.91f);
    const bool mountainReliefPassed = tallestMassifHeight - mountainCenterHeight >= 100.0f;
    std::printf("%s: procedural mountain massif rises %.1f m above the preserved central valley\n",
        mountainReliefPassed ? "OK   " : "FAIL ", tallestMassifHeight - mountainCenterHeight);

    ob::CullParams cull;
    cull.treeLod[0] = 60.0f;
    cull.treeLod[1] = 100.0f;
    cull.treeLod[2] = 144.0f;
    cull.rockLod[0] = 60.0f;
    cull.rockLod[1] = 144.0f;
    renderer.SetCullParams(cull);

    ob::View worldCam;
    const float terrainCenterHeight = world.hf.HeightAt(1024.0f, 1024.0f);
    // Keep the residency/culling camera stable and separate from the visual
    // terrain camera so image checks cannot change the streamed instance set.
    worldCam.pos = ob::Vec3(1024.0f, 120.0f, 1024.0f);
    ob::View terrainCaptureCam = worldCam;
    terrainCaptureCam.pos.y = terrainCenterHeight + 70.0f;
    terrainCaptureCam.fwd = ob::Vec3(0.0f, -0.28f, 0.96f);
    std::printf("INFO : terrain capture camera ground height=%.2f m, camera height=%.2f m\n",
        terrainCenterHeight, terrainCaptureCam.pos.y);
    for (int f = 0; f < 240; ++f)
    {
        renderer.Render(terrainCaptureCam, light, nullptr, 0, 0.016f * (float)f);
        if (renderer.Stats().gpuResidencyRebuilds >= 2 &&
            renderer.Stats().gpuInstanceSourceUploads >= 2)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    const int cameraHeightSampleX = static_cast<int>((std::clamp)(
        terrainCaptureCam.pos.x / world.hf.cell, 0.0f, static_cast<float>(world.hf.n - 1)));
    const int cameraHeightSampleZ = static_cast<int>((std::clamp)(
        terrainCaptureCam.pos.z / world.hf.cell, 0.0f, static_cast<float>(world.hf.n - 1)));
    const bool cameraHeightPrefetchLoaded = world.hf.backing &&
        world.hf.backing->WaitForSampleTile(cameraHeightSampleX, cameraHeightSampleZ,
            std::chrono::milliseconds(2000));
    const bool cameraHeightPrefetchBounded = world.hf.CpuResidentBytes() <= heightCacheBudget;
    const bool cameraHeightPrefetchPassed = cameraHeightPrefetchLoaded && cameraHeightPrefetchBounded;
    std::printf("%s: renderer camera prefetch loads its height tile within the CPU cache budget\n",
        cameraHeightPrefetchPassed ? "OK   " : "FAIL ");

    for (int f = 0; f < 40 && renderer.Stats().heightGpuTileUploads == 0; ++f)
    {
        renderer.Render(terrainCaptureCam, light, nullptr, 0, 0.25f + 0.016f * (float)f);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (int f = 0; f < 1800 && renderer.Stats().fullTexture4KResidentCount < 4; ++f)
    {
        renderer.Render(terrainCaptureCam, light, nullptr, 0, 1.0f + 0.016f * (float)f);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const ob::RenderStats& cliffTextureStats = renderer.Stats();
    const bool cliffTextureStreamingPassed = cliffMaterialResolved &&
        cliffTextureStats.fullTexture4KResidentCount >= 4 &&
        cliffTextureStats.textureMemoryBytes <= cliffTextureStats.textureMemoryBudgetBytes;
    std::printf("%s: mountain PBR mip stream full4K=%u resident4K=%u resident=%u/%u pending=%d upgrades=%llu deferredBudget=%u deferredMemory=%u decodedCPU=%llu textureGPU=%llu/%llu bytes\n",
        cliffTextureStreamingPassed ? "OK   " : "FAIL ",
        cliffTextureStats.fullTexture4KResidentCount,
        cliffTextureStats.textureResident4KCount,
        cliffTextureStats.residentTextureCount,
        cliffTextureStats.textureCount,
        cliffTextureStats.pendingTextureLoads,
        (unsigned long long)cliffTextureStats.textureResidentMipUpgradesTotal,
        cliffTextureStats.textureMipUpgradesDeferredBudget,
        cliffTextureStats.textureMipUpgradesDeferredMemory,
        (unsigned long long)cliffTextureStats.textureDecodedCpuBytes,
        (unsigned long long)cliffTextureStats.textureMemoryBytes,
        (unsigned long long)cliffTextureStats.textureMemoryBudgetBytes);
    const ob::RenderStats& heightGpuStats = renderer.Stats();
    const uint64_t expectedHeightGpuBytes = static_cast<uint64_t>(heightGpuStats.heightGpuMemoryBytes);
    const bool heightGpuResidencyPassed = heightGpuStats.heightGpuTileUploads > 0 &&
        heightGpuStats.heightGpuTileUploadBytes == heightGpuStats.heightGpuTileUploads *
            ob::WorldHeightBackingFile::kSamplesPerTile * sizeof(uint16_t) &&
        heightGpuStats.residentHeightGpuTiles > 0 && heightGpuStats.residentHeightGpuTiles <= 8 &&
        heightGpuStats.requestedVisibleHeightTiles > 0 &&
        heightGpuStats.residentVisibleHeightTiles > 0 &&
        expectedHeightGpuBytes <= heightGpuStats.heightGpuMemoryBudgetBytes &&
        heightGpuStats.heightGpuMemoryBudgetBytes == 1024ull * 1024ull && renderer.Error().empty();
    std::printf("%s: GPU height tiles uploaded=%llu resident=%u visible=%u/%u memory=%llu/%llu bytes (overview fallback active)\n",
        heightGpuResidencyPassed ? "OK   " : "FAIL ",
        (unsigned long long)heightGpuStats.heightGpuTileUploads,
        heightGpuStats.residentHeightGpuTiles,
        heightGpuStats.residentVisibleHeightTiles,
        heightGpuStats.requestedVisibleHeightTiles,
        (unsigned long long)heightGpuStats.heightGpuMemoryBytes,
        (unsigned long long)heightGpuStats.heightGpuMemoryBudgetBytes);
    uint64_t terrainCaptureNonUniformPixels = 0;
    const bool terrainCaptureSaved = CaptureColorTargetBmp(renderer,
        "build_probe\\terrain_world_capture.bmp", terrainCaptureNonUniformPixels);
    const bool terrainCapturePassed = terrainCaptureSaved && terrainCaptureNonUniformPixels > 1000;
    std::printf("%s: offscreen terrain capture %s (%llu varied pixels)\n",
        terrainCapturePassed ? "OK   " : "FAIL ",
        terrainCaptureSaved ? "saved to build_probe\\terrain_world_capture.bmp" : "failed",
        (unsigned long long)terrainCaptureNonUniformPixels);
    uint64_t cliffPbrCaptureNonUniformPixels = 0;
    const bool cliffPbrCaptureSaved = CaptureColorTargetBmp(renderer,
        "build_probe\\terrain_world_rockface_pbr_capture.bmp", cliffPbrCaptureNonUniformPixels);
    const bool cliffPbrCapturePassed = cliffTextureStreamingPassed && cliffPbrCaptureSaved &&
        cliffPbrCaptureNonUniformPixels > 1000;
    std::printf("%s: offscreen 4K mountain rock PBR terrain capture %s (%llu varied pixels)\n",
        cliffPbrCapturePassed ? "OK   " : "FAIL ",
        cliffPbrCaptureSaved ? "saved to build_probe\\terrain_world_rockface_pbr_capture.bmp" : "failed",
        (unsigned long long)cliffPbrCaptureNonUniformPixels);
    const float closePeakX = mountainWorldSize * 0.53f;
    const float closePeakZ = mountainWorldSize * 0.91f;
    const float closeApproachZ = closePeakZ - 120.0f;
    ob::View mountainCloseCam = terrainCaptureCam;
    mountainCloseCam.pos = ob::Vec3(closePeakX,
        world.hf.HeightAt(closePeakX, closeApproachZ) + 35.0f, closeApproachZ);
    mountainCloseCam.fwd = ob::Normalize(ob::Vec3(0.0f, 0.34f, 0.94f));
    for (int f = 0; f < 24; ++f)
        renderer.Render(mountainCloseCam, light, nullptr, 0, 4.0f + 0.016f * (float)f);
    uint64_t mountainClosePixels = 0;
    const bool mountainCloseCaptureSaved = CaptureColorTargetBmp(renderer,
        "build_probe\\mountain_closeup_4k_pbr.bmp", mountainClosePixels);
    const bool mountainCloseCapturePassed = mountainReliefPassed && cliffTextureStreamingPassed &&
        mountainCloseCaptureSaved && mountainClosePixels > 1000;
    std::printf("%s: close mountain approach capture %s (%llu varied pixels)\n",
        mountainCloseCapturePassed ? "OK   " : "FAIL ",
        mountainCloseCaptureSaved ? "saved to build_probe\\mountain_closeup_4k_pbr.bmp" : "failed",
        (unsigned long long)mountainClosePixels);
    ob::View terrainTileEdgeCam = worldCam;
    terrainTileEdgeCam.fwd = ob::Normalize(ob::Vec3(0.0f, -0.24f, 0.9710f));
    constexpr float seamCameraZ[] = { 1000.0f, 1024.0f, 1048.0f };
    constexpr const char* seamCapturePaths[] = {
        "build_probe\\terrain_tile_edge_before.bmp",
        "build_probe\\terrain_tile_edge_capture.bmp",
        "build_probe\\terrain_tile_edge_after.bmp"
    };
    bool terrainTileEdgeCapturePassed = true;
    for (size_t seamView = 0; seamView < std::size(seamCameraZ); ++seamView)
    {
        const float cameraZ = seamCameraZ[seamView];
        const float localGround = world.hf.HeightAt(1024.0f, cameraZ);
        terrainTileEdgeCam.pos = ob::Vec3(1024.0f, localGround + 145.0f, cameraZ);
        for (int f = 0; f < 24; ++f)
        {
            renderer.Render(terrainTileEdgeCam, light, nullptr, 0,
                0.27f + 0.016f * static_cast<float>(f + seamView * 24));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        uint64_t variedPixels = 0;
        const bool captureSaved = CaptureColorTargetBmp(renderer,
            seamCapturePaths[seamView], variedPixels);
        terrainTileEdgeCapturePassed = terrainTileEdgeCapturePassed && captureSaved &&
            variedPixels > 1000;
        std::printf("%s: terrain seam sweep z=%.0f m %s (%llu varied pixels)\n",
            captureSaved && variedPixels > 1000 ? "OK   " : "FAIL ", cameraZ,
            captureSaved ? seamCapturePaths[seamView] : "capture failed",
            (unsigned long long)variedPixels);
    }

    // Let the offscreen camera sweep's last asynchronous cell replacement
    // settle before taking the baseline for the explicit same-cell test.
    int stableWorldResidencyFrames = 0;
    for (int f = 0; f < 1800 && stableWorldResidencyFrames < 8; ++f)
    {
        renderer.Render(worldCam, light, nullptr, 0, 0.75f + 0.016f * static_cast<float>(f));
        if (renderer.Stats().pendingWorldCellLoads == 0)
            ++stableWorldResidencyFrames;
        else
            stableWorldResidencyFrames = 0;
        if (stableWorldResidencyFrames < 8)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    const uint64_t initialRebuilds = renderer.Stats().gpuResidencyRebuilds;
    const uint64_t initialUploads = renderer.Stats().gpuInstanceSourceUploads;
    const uint64_t initialUploadBytes = renderer.Stats().gpuInstanceSourceUploadBytes;
    std::printf("INFO : initial world buffers: rebuilds=%llu uploads=%llu bytes=%llu resident=%llu\n",
                (unsigned long long)initialRebuilds,
                (unsigned long long)initialUploads,
                (unsigned long long)initialUploadBytes,
                (unsigned long long)renderer.Stats().gpuResidentInstances);

    // Move within the same cell: neither packed data nor GPU uploads may change.
    worldCam.pos.x += 4.0f;
    for (int f = 0; f < 4; ++f)
        renderer.Render(worldCam, light, nullptr, 0, 0.2f + 0.016f * (float)f);
    const bool stableCellNoUpload =
        renderer.Stats().gpuResidencyRebuilds == initialRebuilds &&
        renderer.Stats().gpuInstanceSourceUploads == initialUploads &&
        renderer.Stats().gpuInstanceSourceUploadBytes == initialUploadBytes;
    std::printf("%s: same-cell camera move keeps source buffers unchanged\n",
                stableCellNoUpload ? "OK   " : "FAIL ");

    // Cross one 32 m cell. At this world center, the 144 m window must change.
    worldCam.pos.x = 1057.0f;
    // The metadata and instance bytes are now file-backed and each species
    // replacement is prepared off-thread. Give the 32 m boundary transition
    // enough time to finish under a cold filesystem cache; Render stays
    // nonblocking throughout this wait.
    for (int f = 0; f < 1800; ++f)
    {
        renderer.Render(worldCam, light, nullptr, 0, 0.3f + 0.016f * (float)f);
        if (renderer.Stats().gpuResidencyRebuilds >= initialRebuilds + 2 &&
            renderer.Stats().gpuInstanceSourceUploads >= initialUploads + 2 &&
            renderer.Stats().pendingWorldCellLoads == 0)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const uint64_t boundaryRebuilds = renderer.Stats().gpuResidencyRebuilds;
    const uint64_t boundaryUploads = renderer.Stats().gpuInstanceSourceUploads;
    const bool boundaryRebuilt = boundaryRebuilds > initialRebuilds && boundaryUploads > initialUploads;
    std::printf("INFO : boundary residency resident=%u pending=%u loads=%llu evictions=%llu\n",
        renderer.Stats().residentWorldCells, renderer.Stats().pendingWorldCellLoads,
        (unsigned long long)renderer.Stats().worldCellLoads,
        (unsigned long long)renderer.Stats().worldCellEvictions);
    std::printf("%s: cell-window change rebuilds and uploads resident data (rebuilds=%llu uploads=%llu)\n",
                boundaryRebuilt ? "OK   " : "FAIL ",
                (unsigned long long)boundaryRebuilds,
                (unsigned long long)boundaryUploads);

    // Move again within the new cell. This catches needless reuploads after a boundary update.
    worldCam.pos.x = 1058.0f;
    for (int f = 0; f < 4; ++f)
        renderer.Render(worldCam, light, nullptr, 0, 0.4f + 0.016f * (float)f);
    const bool stableAfterBoundary =
        renderer.Stats().gpuResidencyRebuilds == boundaryRebuilds &&
        renderer.Stats().gpuInstanceSourceUploads == boundaryUploads &&
        renderer.Stats().pendingWorldCellLoads == 0;
    std::printf("%s: stable camera after boundary causes no extra residency upload\n",
                stableAfterBoundary ? "OK   " : "FAIL ");

    // Cross several cells, then return to the earlier area. Each replacement
    // must load asynchronously, safely retire distant cells and stay in budget.
    const uint64_t repeatLoadsBefore = renderer.Stats().worldCellLoads;
    const uint64_t repeatEvictionsBefore = renderer.Stats().worldCellEvictions;
    worldCam.pos.x = 1281.0f;
    // Large backing-free replacement sets need CPU packing and then several
    // capped GPU upload frames. Keep polling the nonblocking render path until
    // both species publish their complete replacement or the test times out.
    int farStableFrames = 0;
    for (int f = 0; f < 1800 && farStableFrames < 8; ++f)
    {
        renderer.Render(worldCam, light, nullptr, 0, 0.45f + 0.016f * (float)f);
        if (renderer.Stats().gpuResidencyRebuilds >= boundaryRebuilds + 2 &&
            renderer.Stats().gpuInstanceSourceUploads >= boundaryUploads + 2 &&
            renderer.Stats().pendingWorldCellLoads == 0)
            ++farStableFrames;
        else
            farStableFrames = 0;
        if (farStableFrames < 8)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const uint64_t farRebuilds = renderer.Stats().gpuResidencyRebuilds;
    const uint64_t farUploads = renderer.Stats().gpuInstanceSourceUploads;
    worldCam.pos.x = 1024.0f;
    int returnStableFrames = 0;
    for (int f = 0; f < 1800 && returnStableFrames < 8; ++f)
    {
        renderer.Render(worldCam, light, nullptr, 0, 0.55f + 0.016f * (float)f);
        if (renderer.Stats().gpuResidencyRebuilds >= farRebuilds + 2 &&
            renderer.Stats().gpuInstanceSourceUploads >= farUploads + 2 &&
            renderer.Stats().pendingWorldCellLoads == 0)
            ++returnStableFrames;
        else
            returnStableFrames = 0;
        if (returnStableFrames < 8)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const ob::RenderStats& returnedStats = renderer.Stats();
    const bool repeatedStreamingSafe = returnedStats.worldCellLoads > repeatLoadsBefore &&
        returnedStats.worldCellEvictions > repeatEvictionsBefore &&
        returnedStats.pendingWorldCellLoads == 0 &&
        returnedStats.cpuWorldResidentBytes <= returnedStats.cpuWorldResidentBudgetBytes &&
        returnedStats.worldBackingStoreBytes == backingBytes &&
        returnedStats.gpuResidentInstancesBySpecies[0] > 0 &&
        returnedStats.gpuResidentInstancesBySpecies[1] > 0 && renderer.Error().empty();
    const bool unifiedResidencyWithinBudgets = returnedStats.worldCpuResidentBytes <=
        returnedStats.worldCpuResidentBudgetBytes && returnedStats.worldGpuResidentBytes <=
        returnedStats.worldGpuResidentBudgetBytes && returnedStats.worldCpuBackingStoreBytes ==
        returnedStats.worldBackingStoreBytes + returnedStats.heightFieldBackingStoreBytes +
            returnedStats.sceneMetadataBackingBytes;
    std::printf("%s: repeated distant load/return keeps CPU=%llu/%llu bytes, backing=%llu, cells=%u resident/%u loading, loads=%llu evictions=%llu\n",
        repeatedStreamingSafe ? "OK   " : "FAIL ",
        (unsigned long long)returnedStats.cpuWorldResidentBytes,
        (unsigned long long)returnedStats.cpuWorldResidentBudgetBytes,
        (unsigned long long)returnedStats.worldBackingStoreBytes,
        returnedStats.residentWorldCells, returnedStats.pendingWorldCellLoads,
        (unsigned long long)returnedStats.worldCellLoads,
        (unsigned long long)returnedStats.worldCellEvictions);
    std::printf("%s: unified world residency CPU=%llu/%llu bytes, GPU=%llu/%llu bytes, backing=%llu bytes\n",
        unifiedResidencyWithinBudgets ? "OK   " : "FAIL ",
        (unsigned long long)returnedStats.worldCpuResidentBytes,
        (unsigned long long)returnedStats.worldCpuResidentBudgetBytes,
        (unsigned long long)returnedStats.worldGpuResidentBytes,
        (unsigned long long)returnedStats.worldGpuResidentBudgetBytes,
        (unsigned long long)returnedStats.worldCpuBackingStoreBytes);

    // Allow delayed GPU query results to arrive without blocking renderer readbacks.
    for (int f = 0; f < 20; ++f)
    {
        renderer.Render(worldCam, light, nullptr, 0, 0.5f + 0.016f * (float)f);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const ob::RenderStats& worldStats = renderer.Stats();
    const bool bothSpeciesResident = worldStats.gpuResidentInstancesBySpecies[0] > 0 &&
        worldStats.gpuResidentInstancesBySpecies[1] > 0;
    const bool terrainDrawRan = worldStats.terrainChunksDrawn > 0;
    const bool withinSourceBudget = worldStats.gpuInstanceSourceBufferBytes <=
        worldStats.gpuInstanceSourceBudgetBytes;
    const bool gpuCullingRan = worldStats.gpuCandidateInstances > 0 &&
        worldStats.visibleInstances <= worldStats.gpuCandidateInstances &&
        worldStats.gpuResidentInstances > 0 && worldStats.gpuResidentInstances < fullInstances &&
        bothSpeciesResident && withinSourceBudget && worldBackedOnDisk && renderer.Error().empty();
    std::printf("%s: GPU culling candidate=%u visible=%u resident=%llu (trees=%llu rocks=%llu) full=%llu source GPU bytes=%llu/%llu errors=%s\n",
                gpuCullingRan ? "OK   " : "FAIL ",
                worldStats.gpuCandidateInstances, worldStats.visibleInstances,
                (unsigned long long)worldStats.gpuResidentInstances,
                (unsigned long long)worldStats.gpuResidentInstancesBySpecies[0],
                (unsigned long long)worldStats.gpuResidentInstancesBySpecies[1],
                (unsigned long long)fullInstances,
                (unsigned long long)worldStats.gpuInstanceSourceBufferBytes,
                (unsigned long long)worldStats.gpuInstanceSourceBudgetBytes,
                renderer.Error().empty() ? "none" : renderer.Error().c_str());
    std::printf("%s: terrain height-field SRV drives %u chunk draws\n",
        terrainDrawRan ? "OK   " : "FAIL ", worldStats.terrainChunksDrawn);

    const int localCellsVisible = worldStats.cellsVisible;
    const uint32_t localTerrainDraws = worldStats.terrainChunksDrawn;
    const uint64_t localResidencyRebuilds = worldStats.gpuResidencyRebuilds;
    const uint64_t localSourceUploads = worldStats.gpuInstanceSourceUploads;
    ob::View absoluteWorldCam = worldCam;
    absoluteWorldCam.SetAbsolutePosition(ob::Vec3d(
        cfg.origin.x + static_cast<double>(worldCam.pos.x),
        cfg.origin.y + static_cast<double>(worldCam.pos.y),
        cfg.origin.z + static_cast<double>(worldCam.pos.z)));
    absoluteWorldCam.pos = ob::Vec3(-99999.0f, -99999.0f, -99999.0f);
    renderer.Render(absoluteWorldCam, light, nullptr, 0, 0.9f);
    const ob::RenderStats& absoluteWorldStats = renderer.Stats();
    const bool largeWorldCameraPassed = absoluteWorldStats.cellsVisible == localCellsVisible &&
        absoluteWorldStats.terrainChunksDrawn == localTerrainDraws &&
        absoluteWorldStats.gpuResidencyRebuilds == localResidencyRebuilds &&
        absoluteWorldStats.gpuInstanceSourceUploads == localSourceUploads && renderer.Error().empty();
    std::printf("INFO : local/absolute camera cells=%d/%d, terrain=%u/%u, rebuilds=%llu/%llu, uploads=%llu/%llu\n",
        localCellsVisible, absoluteWorldStats.cellsVisible, localTerrainDraws,
        absoluteWorldStats.terrainChunksDrawn,
        (unsigned long long)localResidencyRebuilds,
        (unsigned long long)absoluteWorldStats.gpuResidencyRebuilds,
        (unsigned long long)localSourceUploads,
        (unsigned long long)absoluteWorldStats.gpuInstanceSourceUploads);
    std::printf("%s: double-precision camera at large world origin matches the region-local view (%d cells, %u terrain draws)\n",
        largeWorldCameraPassed ? "OK   " : "FAIL ",
        absoluteWorldStats.cellsVisible, absoluteWorldStats.terrainChunksDrawn);

    // A region-based camera remains precise even when the implied absolute
    // coordinates are beyond double's sub-metre precision. World geometry and
    // culling still operate in the active world's local coordinate frame.
    world.cfg.regionOrigin = distantOrigin;
    world.cfg.hasRegionOrigin = true;
    ob::View regionWorldCam = worldCam;
    ob::WorldPosition regionCameraPosition = distantOrigin;
    const bool regionCameraPositionReady = regionCameraPosition.AddOffset(
        ob::Vec3d(worldCam.pos.x, worldCam.pos.y, worldCam.pos.z));
    if (regionCameraPositionReady)
        regionWorldCam.SetWorldPosition(regionCameraPosition);
    regionWorldCam.pos = ob::Vec3(-99999.0f, -99999.0f, -99999.0f);
    if (regionCameraPositionReady)
        renderer.Render(regionWorldCam, light, nullptr, 0, 0.92f);
    const ob::RenderStats& regionWorldStats = renderer.Stats();
    const bool regionBasedCameraPassed = regionCameraPositionReady &&
        regionWorldStats.cellsVisible == localCellsVisible &&
        regionWorldStats.terrainChunksDrawn == localTerrainDraws &&
        regionWorldStats.gpuResidencyRebuilds == localResidencyRebuilds &&
        regionWorldStats.gpuInstanceSourceUploads == localSourceUploads && renderer.Error().empty();

    // Anchor this same streamed map just before both horizontal region edges.
    // Terrain and vegetation remain in their compact backing-store coordinates,
    // while the exact cell and camera positions carry into the next regions.
    ob::WorldPosition boundaryWorldOrigin;
    const bool boundaryOriginReadyForWorld = boundaryWorldOrigin.SetRegionOffset(
        distantOrigin.regionX, distantOrigin.regionY, distantOrigin.regionZ,
        ob::Vec3d(ob::WorldPosition::kRegionSize - 536.0,
            distantOrigin.local.y, ob::WorldPosition::kRegionSize - 536.0));
    world.cfg.regionOrigin = boundaryWorldOrigin;
    world.cfg.hasRegionOrigin = boundaryOriginReadyForWorld;
    ob::WorldPosition boundaryCameraPosition;
    const bool boundaryCameraReady = boundaryOriginReadyForWorld && world.TryGetWorldPosition(
        ob::Vec3d(worldCam.pos.x, worldCam.pos.y, worldCam.pos.z), boundaryCameraPosition);
    ob::WorldPosition boundaryCellOrigin;
    const bool boundaryCellReady = world.TryGetWorldCellOrigin(32, 32, boundaryCellOrigin);
    const bool cellRegionMappingPassed = boundaryCellReady &&
        boundaryCellOrigin.regionX == boundaryWorldOrigin.regionX + 1 &&
        boundaryCellOrigin.regionZ == boundaryWorldOrigin.regionZ + 1 &&
        boundaryCellOrigin.local.x == 488.0 && boundaryCellOrigin.local.z == 488.0;

    uint64_t boundaryLocalPixels = 0;
    const bool boundaryLocalCapture = CaptureColorTargetBmp(renderer,
        "build_probe\\world_region_local.bmp", boundaryLocalPixels);
    ob::View boundaryWorldCam = worldCam;
    if (boundaryCameraReady)
        boundaryWorldCam.SetWorldPosition(boundaryCameraPosition);
    boundaryWorldCam.pos = ob::Vec3(-99999.0f, -99999.0f, -99999.0f);
    if (boundaryCameraReady)
        renderer.Render(boundaryWorldCam, light, nullptr, 0, 0.94f);
    const ob::RenderStats boundaryWorldStats = renderer.Stats();
    uint64_t boundaryWorldPixels = 0;
    const bool boundaryWorldCapture = CaptureColorTargetBmp(renderer,
        "build_probe\\world_region_crossing.bmp", boundaryWorldPixels);
    const bool boundaryRegionCrossingPassed = boundaryCameraReady && boundaryLocalCapture &&
        boundaryWorldCapture && FilesMatch("build_probe\\world_region_local.bmp",
            "build_probe\\world_region_crossing.bmp") &&
        boundaryCameraPosition.regionX == boundaryWorldOrigin.regionX + 1 &&
        boundaryCameraPosition.regionZ == boundaryWorldOrigin.regionZ + 1 &&
        boundaryWorldStats.cellsVisible == localCellsVisible &&
        boundaryWorldStats.terrainChunksDrawn == localTerrainDraws &&
        boundaryWorldStats.gpuResidencyRebuilds == localResidencyRebuilds &&
        boundaryWorldStats.gpuInstanceSourceUploads == localSourceUploads && renderer.Error().empty();

    // The absolute-position compatibility path must use the same exact world
    // anchor too; subtracting the legacy cfg.origin would put this camera more
    // than a full map away and incorrectly cull every streamed cell.
    ob::WorldPosition absoluteTestOrigin;
    const bool absoluteTestOriginReady = absoluteTestOrigin.SetRegionOffset(1, 0, 1,
        ob::Vec3d(ob::WorldPosition::kRegionSize - 536.0, 0.0,
            ob::WorldPosition::kRegionSize - 536.0));
    world.cfg.regionOrigin = absoluteTestOrigin;
    world.cfg.hasRegionOrigin = absoluteTestOriginReady;
    ob::WorldPosition absoluteTestCameraPosition;
    const bool absoluteTestCameraReady = absoluteTestOriginReady && world.TryGetWorldPosition(
        ob::Vec3d(worldCam.pos.x, worldCam.pos.y, worldCam.pos.z), absoluteTestCameraPosition);
    ob::View boundaryAbsoluteCam;
    boundaryAbsoluteCam.pos = ob::Vec3(-99999.0f, -99999.0f, -99999.0f);
    boundaryAbsoluteCam.fwd = worldCam.fwd;
    boundaryAbsoluteCam.up = worldCam.up;
    boundaryAbsoluteCam.fovYDeg = worldCam.fovYDeg;
    boundaryAbsoluteCam.nearZ = worldCam.nearZ;
    boundaryAbsoluteCam.farZ = worldCam.farZ;
    if (absoluteTestCameraReady)
    {
        boundaryAbsoluteCam.SetAbsolutePosition(absoluteTestCameraPosition.ToAbsoluteApproximate());
        renderer.Render(boundaryAbsoluteCam, light, nullptr, 0, 0.96f);
    }
    const ob::RenderStats boundaryAbsoluteStats = renderer.Stats();
    const bool structuredOriginAbsoluteCameraPassed = absoluteTestCameraReady &&
        boundaryAbsoluteStats.cellsVisible == localCellsVisible &&
        boundaryAbsoluteStats.terrainChunksDrawn == localTerrainDraws &&
        boundaryAbsoluteStats.gpuResidencyRebuilds == localResidencyRebuilds &&
        boundaryAbsoluteStats.gpuInstanceSourceUploads == localSourceUploads && renderer.Error().empty();

    world.cfg.hasRegionOrigin = false;
    std::printf("%s: region-based camera at a distant world origin matches local rendering (%d cells, %u terrain draws)\n",
        regionBasedCameraPassed ? "OK   " : "FAIL ",
        regionWorldStats.cellsVisible, regionWorldStats.terrainChunksDrawn);
    std::printf("%s: terrain and vegetation cell anchors normalize across X/Z region boundaries\n",
        cellRegionMappingPassed ? "OK   " : "FAIL ");
    std::printf("%s: streamed world render stays pixel-identical while its camera crosses X/Z region boundaries\n",
        boundaryRegionCrossingPassed ? "OK   " : "FAIL ");
    std::printf("%s: absolute camera path honors the exact region-based world origin\n",
        structuredOriginAbsoluteCameraPassed ? "OK   " : "FAIL ");

    // Force replacements larger than the per-species per-frame upload allowance.
    // This verifies that a large generation is staged over multiple frames while
    // the old GPU set remains drawable, and that the combined frame cap is held.
    const ob::Instance treeTemplate = world.trees.inst.empty()
        ? ob::Instance{} : world.trees.inst.front();
    const ob::Instance rockTemplate = world.rocks.inst.empty()
        ? ob::Instance{} : world.rocks.inst.front();
    // MarkWorldInstancesDirty clears delayed culling snapshots. Capture the
    // currently active resident count before invalidating them so the check
    // measures the old GPU generation during its replacement upload.
    const uint64_t oldResidentCount = renderer.Stats().gpuResidentInstances;
    renderer.MarkWorldInstancesDirty();
    const size_t streamCellIndex = static_cast<size_t>(32) * cfg.chunks + 33;
    auto makeLargeSingleCellSet = [&](ob::InstanceSet& set, const ob::Instance& source)
    {
        constexpr uint32_t largeCellCount = 90000;
        set.backing.reset();
        set.inst.assign(largeCellCount, source);
        set.cells.assign(static_cast<size_t>(cfg.chunks) * cfg.chunks, ob::CellRange{});
        set.cells[streamCellIndex] = { 0, largeCellCount };
    };
    makeLargeSingleCellSet(world.trees, treeTemplate);
    makeLargeSingleCellSet(world.rocks, rockTemplate);
    renderer.MarkWorldInstancesDirty();

    const uint64_t largeRebuildsBefore = renderer.Stats().gpuResidencyRebuilds;
    const uint64_t largeUploadsBefore = renderer.Stats().gpuInstanceSourceUploads;
    const uint64_t largeBytesBefore = renderer.Stats().gpuInstanceSourceUploadBytes;
    constexpr uint64_t expectedLargeUploadBytes = 2ull * 90000ull * sizeof(ob::InstanceGPU);
    uint64_t largestFrameUpload = 0;
    uint64_t largestTreeFrameUpload = 0;
    uint64_t largestRockFrameUpload = 0;
    uint64_t peakSourceBufferBytes = 0;
    bool oldSetStayedActiveDuringUpload = false;
    for (int f = 0; f < 1800; ++f)
    {
        renderer.Render(worldCam, light, nullptr, 0, 1.0f + 0.016f * (float)f);
        const ob::RenderStats& streamingStats = renderer.Stats();
        largestFrameUpload = (std::max)(largestFrameUpload,
            streamingStats.gpuInstanceSourceUploadBytesThisFrame);
        largestTreeFrameUpload = (std::max)(largestTreeFrameUpload,
            streamingStats.gpuInstanceSourceUploadBytesBySpeciesThisFrame[0]);
        largestRockFrameUpload = (std::max)(largestRockFrameUpload,
            streamingStats.gpuInstanceSourceUploadBytesBySpeciesThisFrame[1]);
        peakSourceBufferBytes = (std::max)(peakSourceBufferBytes,
            streamingStats.gpuInstanceSourceBufferBytes);
        const uint64_t streamedBytes = streamingStats.gpuInstanceSourceUploadBytes - largeBytesBefore;
        if (streamedBytes > 0 && streamedBytes < expectedLargeUploadBytes &&
            streamingStats.gpuResidentInstances == oldResidentCount && oldResidentCount > 0)
            oldSetStayedActiveDuringUpload = true;
        if (renderer.Stats().gpuResidencyRebuilds >= largeRebuildsBefore + 2 &&
            renderer.Stats().gpuInstanceSourceUploads >= largeUploadsBefore + 2 &&
            renderer.Stats().pendingWorldCellLoads == 0)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const uint64_t largeUploadBytes = renderer.Stats().gpuInstanceSourceUploadBytes - largeBytesBefore;
    const bool largeUploadCompleted =
        renderer.Stats().gpuResidencyRebuilds >= largeRebuildsBefore + 2 &&
        renderer.Stats().gpuInstanceSourceUploads >= largeUploadsBefore + 2 &&
        renderer.Stats().pendingWorldCellLoads == 0 &&
        largeUploadBytes == expectedLargeUploadBytes;
    const bool uploadBudgetHonored = largestFrameUpload <= 4ull * 1024ull * 1024ull &&
        largestTreeFrameUpload <= 2ull * 1024ull * 1024ull &&
        largestRockFrameUpload <= 2ull * 1024ull * 1024ull;
    const bool sourceMemoryBudgetHonored = peakSourceBufferBytes <= renderer.Stats().gpuInstanceSourceBudgetBytes;
    std::printf("%s: large-world streaming bytes=%llu upload peak=%llu (trees=%llu rocks=%llu), source buffer peak=%llu/%llu, old set stayed active=%s\n",
                largeUploadCompleted && uploadBudgetHonored && oldSetStayedActiveDuringUpload && sourceMemoryBudgetHonored ? "OK   " : "FAIL ",
                (unsigned long long)largeUploadBytes,
                (unsigned long long)largestFrameUpload,
                (unsigned long long)largestTreeFrameUpload,
                (unsigned long long)largestRockFrameUpload,
                (unsigned long long)peakSourceBufferBytes,
                (unsigned long long)renderer.Stats().gpuInstanceSourceBudgetBytes,
                oldSetStayedActiveDuringUpload ? "yes" : "no");
    std::printf("INFO : large replacement final resident=%u pending=%u rebuilds=%llu uploads=%llu\n",
        renderer.Stats().residentWorldCells, renderer.Stats().pendingWorldCellLoads,
        (unsigned long long)renderer.Stats().gpuResidencyRebuilds,
        (unsigned long long)renderer.Stats().gpuInstanceSourceUploads);

    // ---- 5. Teardown ---------------------------------------------------
    const bool passed = sceneDocumentRegionPassed && physicsFoundationPassed && regionScenePassed && worldBackedOnDisk && metadataStreamingPassed && heightBackedOnDisk && asyncHeightMatches &&
        cameraHeightPrefetchPassed && heightGpuResidencyPassed && terrainCapturePassed && mountainReliefPassed && cliffPbrCapturePassed && mountainCloseCapturePassed && terrainTileEdgeCapturePassed && terrainResourcesReady && terrainDrawRan && largeWorldCameraPassed && regionBasedCameraPassed && cellRegionMappingPassed && boundaryRegionCrossingPassed && structuredOriginAbsoluteCameraPassed && worldPositionMathPassed && stableCellNoUpload && boundaryRebuilt &&
        stableAfterBoundary && repeatedStreamingSafe && unifiedResidencyWithinBudgets && gpuCullingRan &&
        largeUploadCompleted && uploadBudgetHonored && oldSetStayedActiveDuringUpload && sourceMemoryBudgetHonored;

    renderer.Shutdown();
    if (swapChain)
        swapChain->Release();
    DestroyWindow(probeWindow);

    bool debugLayerClean = true;
    if (infoQueue)
    {
        SIZE_T warningCount = 0;
        SIZE_T errorCount = 0;
        const UINT64 messageCount = infoQueue->GetNumStoredMessages();
        for (UINT64 index = 0; index < messageCount; ++index)
        {
            SIZE_T messageBytes = 0;
            if (FAILED(infoQueue->GetMessage(index, nullptr, &messageBytes)) || messageBytes == 0)
                continue;
            std::vector<unsigned char> messageStorage(messageBytes);
            auto* message = reinterpret_cast<D3D11_MESSAGE*>(messageStorage.data());
            if (FAILED(infoQueue->GetMessage(index, message, &messageBytes)))
                continue;
            if (message->Severity == D3D11_MESSAGE_SEVERITY_WARNING)
                ++warningCount;
            else if (message->Severity == D3D11_MESSAGE_SEVERITY_ERROR ||
                     message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION)
                ++errorCount;
        }
        debugLayerClean = warningCount == 0 && errorCount == 0;
        std::printf("%s: D3D11 debug layer messages through renderer shutdown: %llu warning, %llu error/corruption (total %llu)\n",
                    debugLayerClean ? "OK   " : "FAIL ",
                    (unsigned long long)warningCount,
                    (unsigned long long)errorCount,
                    (unsigned long long)messageCount);
    }
    if (infoQueue)
        infoQueue->Release();
    context->Release();
    device->Release();

    const bool finalPassed = passed && debugLayerClean;
    std::printf("%s : world, height-field, and physics-foundation checks%s\n",
                finalPassed ? "PASS" : "FAIL",
                requestDebugLayer ? " with D3D11 debug layer" : "");
    return finalPassed ? 0 : 3;
}
