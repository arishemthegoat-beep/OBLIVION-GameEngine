// CullProbe — headless GPU instance-culling verification (Step 2.1).
// Exercises the 8-case matrix from the "Final GPU Instance-Culling Verification"
// checklist: zero instances, one instance, all visible, none visible,
// partially visible, max capacity, changing visibility, empty<->populated.
// Builds: Debug and Release (see build_cullprobe.bat / REL=1).
// Usage: CullProbe.exe [--debug-layer]

#include "Renderer.h"
#include "OblivionGpuAdapter.h"

#include <d3d11sdklayers.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{

struct CaseResult
{
    const char* name;
    bool ok;
    uint32_t expectedVisible;
    uint32_t actualVisible;
    int      expectedDrawCalls;
    int      observedDrawCalls;
};

// Populate world.trees.inst with a synthetic set and mark the renderer dirty.
void SetInstances(ob::World& world, ob::Renderer& renderer, std::vector<ob::Instance> entries)
{
    world.trees.inst.clear();
    world.trees.inst.insert(world.trees.inst.end(), entries.begin(), entries.end());
    renderer.MarkWorldInstancesDirty();
}

ob::Instance MakeInstance(float x, float y, float z, float scale, float yaw, uint32_t tint)
{
    ob::Instance inst;
    inst.px = x; inst.py = y; inst.pz = z;
    inst.scale = scale; inst.yaw = yaw;
    inst.tint = tint;
    inst.pad0 = 0.0f; inst.pad1 = 0.0f;
    return inst;
}

// Lateral frustum half-width at distance d: d * tan(fovY/2) * (width/height)
// tan(30°) ≈ 0.57735, 1280/720 ≈ 1.7778 → factor ≈ 1.0265
// Safe visible placement: |x - 1024| ≤ 0.4 * d  (d ≤ 100)
// Culled placement: d ≥ 145, d < 0, or |x - 1024| ≥ 1.2 * 1.0265 * d + 4
bool VisibleAt(float dForward, float lateral, float scale)
{
    (void)scale;
    const float halfWidth = dForward * 1.0265f;
    return dForward > 0.0f && dForward <= 144.0f && std::fabs(lateral) <= 0.4f * dForward;
}

struct FrameWindow
{
    int before;           // drawCalls before (will be baseline B on first frame of state)
    int after;            // drawCalls after (last frame of state; stable per-frame value)
    uint32_t visibleCount;
    ob::DrawArgsIndirect args;
    int   readbackOk;
};

// Renders 'frames' times and returns the stable per-frame drawCalls value.
// Since drawCalls resets to 0 each frame and early-return states = B, dispatch states = B+1,
// the stable value is the same every frame within a state.
FrameWindow RunFramesAndCapture(ob::Renderer& renderer, ob::View& cam, const ob::SceneLight& light, int frames)
{
    FrameWindow w{};
    // Run first frame to establish baseline
    renderer.Render(cam, light, nullptr, 0, 0.016f);
    w.before = renderer.Stats().drawCalls;

    // Run remaining frames; drawCalls should be identical each frame in same state
    for (int f = 1; f < frames; ++f)
    {
        renderer.Render(cam, light, nullptr, 0, 0.016f * (f + 1));
    }
    w.after = renderer.Stats().drawCalls;

    w.visibleCount = 0;
    w.args = {};
    w.readbackOk = 0;
    if (renderer.ReadInstanceCullDrawArgs(w.args)) ++w.readbackOk;
    if (renderer.ReadInstanceCullVisibleCount(w.visibleCount)) ++w.readbackOk;
    return w;
}

void CheckArgs(const FrameWindow& w, uint32_t expectedIndexCount, uint32_t expectedInstanceCount, bool& ok, const char* label)
{
    ok = ok && w.readbackOk == 2;
    ok = ok && w.args.IndexCountPerInstance == expectedIndexCount;
    ok = ok && w.args.InstanceCount == expectedInstanceCount;
    ok = ok && w.args.StartIndexLocation == 0 && w.args.BaseVertexLocation == 0 && w.args.StartInstanceLocation == 0;
    if (!ok)
        std::printf("    args readback mismatch (%s): idx=%u inst=%u start=%u base=%u startInst=%u readbackOk=%d\n",
                    label, w.args.IndexCountPerInstance, w.args.InstanceCount,
                    w.args.StartIndexLocation, w.args.BaseVertexLocation,
                    w.args.StartInstanceLocation, w.readbackOk);
}

} // namespace

int main(int argc, char** argv)
{
    bool requestDebugLayer = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--debug-layer") == 0)
            requestDebugLayer = true;

    // ---- D3D11 device (no visible window) ------------------------------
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
    HWND probeWindow = CreateWindowExW(0, L"STATIC", L"OBLIVION cull probe",
        WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!probeWindow)
    {
        selectedAdapter->Release();
        std::printf("FAIL: could not create hidden probe window\n");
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
        deviceFlags, levels, 2, D3D11_SDK_VERSION,
        &swapDesc, &swapChain, &device, &level, &context);
    selectedAdapter->Release();
    if (FAILED(hr))
    {
        DestroyWindow(probeWindow);
        std::printf("FAIL: D3D11CreateDeviceAndSwapChain%s returned 0x%08X\n",
                    requestDebugLayer ? " (--debug-layer)" : "", (unsigned)hr);
        return 1;
    }
    std::printf("OK   : D3D11 device created on %ls (%s)\n",
                selectedAdapterDesc.Description,
                requestDebugLayer ? "debug layer" : "no debug layer");

    ID3D11InfoQueue* infoQueue = nullptr;
    if (requestDebugLayer)
    {
        hr = device->QueryInterface(__uuidof(ID3D11InfoQueue),
                                    reinterpret_cast<void**>(&infoQueue));
        if (FAILED(hr) || !infoQueue)
        {
            std::printf("FAIL: debug device did not expose ID3D11InfoQueue (0x%08X)\n", (unsigned)hr);
            return 1;
        }
        infoQueue->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_CORRUPTION, FALSE);
        infoQueue->SetBreakOnSeverity(D3D11_MESSAGE_SEVERITY_ERROR, FALSE);
    }

    // ---- Renderer + world scaffolding (mirrors initprobe.cpp) ---------
    ob::Renderer renderer;
    if (!renderer.Init(device, context))
    {
        std::printf("FAIL: renderer.Init: %s\n", renderer.Error().c_str());
        return 1;
    }
    renderer.Resize(1280, 720);

    ob::World world;
    ob::WorldConfig cfg;
    cfg.chunks = 64;
    cfg.quads = 4;
    cfg.cell = 8.0f;
    cfg.treeAttemptsPerCell = 12;
    cfg.rockAttemptsPerCell = 5;
    cfg.origin = ob::Vec3d(1e12, -2e12, 3e12);
    world.Build(cfg);
    ob::HeightField heightReference;
    heightReference.Generate(cfg.chunks, cfg.quads, cfg.cell, cfg.heightScale, cfg.seed);
    ob::TerrainGrid terrain = ob::BuildTerrainGrid(cfg.quads);
    renderer.SetWorld(world);
    renderer.SetHeightField(world.hf);
    renderer.SetTerrainGrid(terrain);
    if (!renderer.SetWorldEnabled(true))
    {
        std::printf("FAIL: SetWorldEnabled(true): %s\n", renderer.Error().c_str());
        return 1;
    }
    ob::CullParams cull;
    cull.treeLod[0] = 60;
    cull.treeLod[1] = 100;
    cull.treeLod[2] = 144;
    cull.rockLod[0] = 60;
    cull.rockLod[1] = 144;
    renderer.SetCullParams(cull);

    ob::View worldCam;
    worldCam.pos = ob::Vec3(1024.0f, 120.0f, 1024.0f);
    ob::SceneLight light;

    // Burn-in frames so all lazy resources exist.
    for (int f = 0; f < 12; ++f)
        renderer.Render(worldCam, light, nullptr, 0, 0.016f * f);
    if (!renderer.Error().empty())
    {
        std::printf("FAIL: burn-in render error: %s\n", renderer.Error().c_str());
        return 1;
    }

    // Establish baseline B: zero instances → early return, no dispatch/draw
    SetInstances(world, renderer, {});
    FrameWindow baseline = RunFramesAndCapture(renderer, worldCam, light, 4);
    const int B = baseline.after;  // baseline per-frame drawCalls (early-return state)

    std::printf("Baseline drawCalls (zero instances): %d\n", B);

    const int kFrames = 4;
    std::vector<CaseResult> results;
    int failures = 0;
    auto record = [&](const char* name, bool ok, uint32_t expVis, uint32_t actVis, int expDC, int obsDC)
    {
        results.push_back({name, ok, expVis, actVis, expDC, obsDC});
        if (!ok) ++failures;
        std::printf("%s: %s (visible %u/%u, drawCalls %s)\n",
                    ok ? "OK   " : "FAIL ", name, actVis, expVis,
                    obsDC == expDC ? "ok" : "MISMATCH");
    };

    // ---------- Case 1: zero instances ---------------------------------
    {
        SetInstances(world, renderer, {});
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, kFrames);
        bool ok = w.readbackOk == 2 && w.args.InstanceCount == 0 && w.args.IndexCountPerInstance == 36;
        ok = ok && w.visibleCount == 0 && w.after == B;  // early return → B
        record("zero instances (early return, no draw)", ok, 0, w.visibleCount, B, w.after);
        CheckArgs(w, 36, 0, ok, "zero");
    }

    // ---------- Case 2: one visible instance ---------------------------
    {
        // d=60, lateral=0 → well inside frustum
        SetInstances(world, renderer,
            { MakeInstance(1024.0f, 120.0f, 1084.0f, 1.0f, 0.0f, 0x33556688u) });
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, kFrames);
        bool ok = w.readbackOk == 2 && w.visibleCount == 1 && w.after == B + 1;
        CheckArgs(w, 36, 1, ok, "one");
        record("one visible instance", ok, 1, w.visibleCount, B + 1, w.after);
    }

    // ---------- Case 3: all visible (257 instances) ---------------------
    // Grid spanning d=20..38.75, lateral within safe 0.4*d
    {
        std::vector<ob::Instance> all;
        all.reserve(257);
        int idx = 0;
        // 17×16 = 272, but we only push 256 + 1 center = 257
        for (int gx = 0; gx < 16; ++gx)
            for (int gz = 0; gz < 16; ++gz, ++idx)
            {
                float d = 20.0f + gz * 1.25f;     // 20..38.75
                float lat = -37.5f + gx * 5.0f;   // -37.5..37.5, within 0.4*d (at d=20, 0.4*20=8, so reduce range)
                // clamp lateral to safe zone
                float safeLat = std::max(-0.4f * d, std::min(0.4f * d, lat));
                all.push_back(MakeInstance(1024.0f + safeLat, 120.0f, 1024.0f + d, 1.0f, 0.0f, 0x11223344u));
            }
        // Add center instance
        all.push_back(MakeInstance(1024.0f, 120.0f, 1040.0f, 1.0f, 0.0f, 0x55667788u));
        // Trim to exactly 257
        if (all.size() > 257) all.resize(257);

        SetInstances(world, renderer, all);
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, kFrames);
        bool ok = w.readbackOk == 2 && w.visibleCount == 257 && w.after == B + 1;
        CheckArgs(w, 36, 257, ok, "all");
        record("all visible (257 instances)", ok, 257, w.visibleCount, B + 1, w.after);
    }

    // ---------- Case 4: none visible ------------------------------------
    // All beyond maxDist (146+; bounds-aware shader keeps center within
    // maxDist+boundsRadius, so use margin > radius) or behind camera.
    {
        std::vector<ob::Instance> none;
        for (int i = 0; i < 128; ++i)
        {
            const bool farSide = (i % 2) == 0;
            const float d = farSide ? 146.0f + (i / 2) * 0.5f : -(i / 2) * 0.5f - 1.0f;
            none.push_back(MakeInstance(1024.0f, 120.0f, 1024.0f + d, 1.0f, 0.0f, 0x66442200u));
        }
        SetInstances(world, renderer, none);
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, kFrames);
        bool ok = w.readbackOk == 2 && w.visibleCount == 0 && w.after == B + 1;  // dispatch runs, writes 0
        CheckArgs(w, 36, 0, ok, "none");
        record("none visible (0 of 128)", ok, 0, w.visibleCount, B + 1, w.after);
    }

    // ---------- Case 5: partially visible (128 of 256) ------------------
    // In-range: d=10..103, lateral within 0.4*d (safe)
    // Out-of-range: d ≥ 145
    {
        std::vector<ob::Instance> part;
        part.reserve(256);
        for (int i = 0; i < 256; ++i)
        {
            const bool inRange = i < 128;
            const float d = inRange ? 10.0f + (i % 28) * 3.0f : 145.0f + i * 0.25f;
            const float maxLat = inRange ? 0.4f * d : 100.0f;
            float lat = (i % 8) * 5.0f - 17.5f;  // -17.5..17.5
            float safeLat = std::max(-maxLat, std::min(maxLat, lat));
            part.push_back(MakeInstance(
                1024.0f + safeLat,
                120.0f,
                1024.0f + d,
                1.0f, 0.0f, 0x22446688u));
        }
        SetInstances(world, renderer, part);
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, kFrames);
        bool ok = w.readbackOk == 2 && w.visibleCount == 128 && w.after == B + 1;
        CheckArgs(w, 36, 128, ok, "partial");
        record("partially visible (128 of 256)", ok, 128, w.visibleCount, B + 1, w.after);
    }

    // ---------- Case 6: max capacity (65536) ----------------------------
    {
        std::vector<ob::Instance> max;
        max.reserve(65536);
        for (uint32_t i = 0; i < 65536u; ++i)
        {
            const bool inRange = (i % 2 == 0);
            const float d = inRange ? 5.0f + (i / 2 % 28) * 4.0f : 145.0f + (i / 2 % 10) * 2.0f;
            const float maxLat = inRange ? 0.4f * d : 100.0f;
            float lat = (i % 12) * 5.0f - 27.5f;  // -27.5..27.5
            float safeLat = std::max(-maxLat, std::min(maxLat, lat));
            max.push_back(MakeInstance(
                1024.0f + safeLat,
                120.0f,
                1024.0f + d,
                1.0f, 0.0f, 0xAABBCCDDu));
        }
        SetInstances(world, renderer, max);
        // Expected visible: count instances with inRange=true (half = 32768)
        uint32_t expected = 32768;
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, kFrames);
        bool ok = w.readbackOk == 2 && w.visibleCount == expected && w.after == B + 1;
        CheckArgs(w, 36, expected, ok, "max-capacity");
        record("max capacity (65536 instances, 256 dispatch groups)", ok, expected, w.visibleCount, B + 1, w.after);
    }

    // ---------- Case 7: changing visibility across frames ----------------
    {
        bool ok = true;
        FrameWindow prev;
        for (int step = 0; step < 3; ++step)
        {
            std::vector<ob::Instance> set;
            // Step 0: 64 at d=20..51.5 (all visible)
            // Step 1: 44 at d=20..41.5 (visible), 20 at d≥145 (culled)
            // Step 2: 24 at d=20..31.5 (visible), 40 at d≥145 (culled)
            for (int i = 0; i < 64; ++i)
            {
                const float d = (i < 64 - step * 20) ? 20.0f + i * 0.5f : 145.0f + i * 0.5f;
                const float maxLat = (i < 64 - step * 20) ? 0.4f * d : 100.0f;
                float lat = 0.0f;
                float safeLat = std::max(-maxLat, std::min(maxLat, lat));
                set.push_back(MakeInstance(1024.0f + safeLat, 120.0f, 1024.0f + d, 1.0f, 0.0f, 0x00112233u));
            }
            SetInstances(world, renderer, set);
            FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, 2);
            const uint32_t exp = (step == 0) ? 64 : (step == 1) ? 44 : 24;
            ok = ok && w.readbackOk == 2 && w.visibleCount == exp && w.after == B + 1;
            CheckArgs(w, 36, exp, ok, "changing");
            std::printf("    step %d: visible %u (expected %u) %s\n",
                        step, w.visibleCount, exp, w.visibleCount == exp ? "ok" : "MISMATCH");
            prev = w;
        }
        ok = ok && prev.readbackOk == 2;
        record("repeated frames, changing visibility (3 profiles)", ok, 24, prev.visibleCount, B + 1, prev.after);
    }

    // ---------- Case 8: empty <-> populated transitions ------------------
    {
        bool ok = true;
        // Populated: 128 at d=10..73.5, lateral within 0.4*d
        std::vector<ob::Instance> pop;
        pop.reserve(128);
        for (int i = 0; i < 128; ++i)
        {
            const float d = 10.0f + (i % 28) * 2.5f;  // 10..77.5
            const float maxLat = 0.4f * d;
            float lat = (i % 8) * 5.0f - 17.5f;       // -17.5..17.5
            float safeLat = std::max(-maxLat, std::min(maxLat, lat));
            pop.push_back(MakeInstance(1024.0f + safeLat, 120.0f, 1024.0f + d, 1.0f, 0.0f, 0x44556677u));
        }

        SetInstances(world, renderer, pop);
        FrameWindow w1 = RunFramesAndCapture(renderer, worldCam, light, 2);
        ok = ok && w1.readbackOk == 2 && w1.visibleCount == 128 && w1.after == B + 1;
        CheckArgs(w1, 36, 128, ok, "trans-populated-a");
        std::printf("    populated A: visible %u args.inst %u %s\n",
                    w1.visibleCount, w1.args.InstanceCount, w1.visibleCount == 128 ? "ok" : "MISMATCH");

        SetInstances(world, renderer, {});
        FrameWindow w2 = RunFramesAndCapture(renderer, worldCam, light, 2);
        ok = ok && w2.readbackOk == 2 && w2.visibleCount == 0 && w2.args.InstanceCount == 0 && w2.after == B;
        std::printf("    empty transition: visible %u args.inst %u (stale-args check %s)\n",
                    w2.visibleCount, w2.args.InstanceCount, w2.args.InstanceCount == 0 ? "clean" : "STALE");
        CheckArgs(w2, 36, 0, ok, "trans-empty");

        SetInstances(world, renderer, pop);
        FrameWindow w3 = RunFramesAndCapture(renderer, worldCam, light, 2);
        ok = ok && w3.readbackOk == 2 && w3.visibleCount == 128 && w3.after == B + 1;
        CheckArgs(w3, 36, 128, ok, "trans-populated-b");
        std::printf("    populated B: visible %u args.inst %u %s\n",
                    w3.visibleCount, w3.args.InstanceCount, w3.visibleCount == 128 ? "ok" : "MISMATCH");
        record("empty<->populated transitions (args reset, no stale args)", ok, 128, w3.visibleCount, B + 1, w3.after);
    }

    // Oversized set (65537) must early-return: no draw, pre-init args intact.
    {
        std::vector<ob::Instance> over;
        over.reserve(65537);
        for (uint32_t i = 0; i < 65537u; ++i)
            over.push_back(MakeInstance(1024.0f, 120.0f, 1024.0f + 20.0f, 1.0f, 0.0f, 0x01020304u));
        SetInstances(world, renderer, over);
        FrameWindow w = RunFramesAndCapture(renderer, worldCam, light, 2);
        bool ok = w.readbackOk == 2 && w.args.InstanceCount == 0 && w.after == B;  // early return → B
        record("oversized set (65537 > 65536, early return)", ok, 0, 0, B, w.after);
    }

    // ---- Debug-layer message summary ------------------------------------
    if (infoQueue)
    {
        SIZE_T warningCount = 0, errorCount = 0;
        const UINT64 messageCount = infoQueue->GetNumStoredMessages();
        for (UINT64 index = 0; index < messageCount; ++index)
        {
            SIZE_T messageBytes = 0;
            if (FAILED(infoQueue->GetMessage(index, nullptr, &messageBytes)) || messageBytes == 0) continue;
            std::vector<unsigned char> messageStorage(messageBytes);
            auto* message = reinterpret_cast<D3D11_MESSAGE*>(messageStorage.data());
            if (FAILED(infoQueue->GetMessage(index, message, &messageBytes))) continue;
            if (message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION ||
                message->Severity == D3D11_MESSAGE_SEVERITY_ERROR)
                ++errorCount;
            else if (message->Severity == D3D11_MESSAGE_SEVERITY_WARNING)
                ++warningCount;
        }
        std::printf("Debug layer: %zu error/corruption, %zu warning message(s) total\n", errorCount, warningCount);
        if (errorCount != 0)
        {
            std::printf("Listing first 10 error/corruption messages:\n");
            int shownCount = 0;
            for (UINT64 index = 0; index < messageCount && shownCount < 10; ++index)
            {
                SIZE_T messageBytes = 0;
                if (FAILED(infoQueue->GetMessage(index, nullptr, &messageBytes)) || messageBytes == 0) continue;
                std::vector<unsigned char> messageStorage(messageBytes);
                auto* message = reinterpret_cast<D3D11_MESSAGE*>(messageStorage.data());
                if (FAILED(infoQueue->GetMessage(index, message, &messageBytes))) continue;
                if (message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION ||
                    message->Severity == D3D11_MESSAGE_SEVERITY_ERROR)
                {
                    std::printf("  %s\n", message->pDescription ? message->pDescription : "");
                    ++shownCount;
                }
            }
        }
    }

    std::printf("%s: GPU instance-culling matrix (%d failures)\n",
                failures == 0 ? "OK   " : "FAIL ", failures);

    renderer.Shutdown();
    if (swapChain) swapChain->Release();
    if (context) context->Release();
    if (device) device->Release();
    DestroyWindow(probeWindow);

    if (infoQueue)
    {
        // Release the info queue after the device it belongs to is released.
        // (InfoQueue outlives device; releasing it here is safe in either order.)
    }
    return failures == 0 ? 0 : 2;
}