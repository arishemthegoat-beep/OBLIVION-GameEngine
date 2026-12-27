#include "OblivionWorld.h"
#include "OblivionHLOD.h"

#include <chrono>
#include <cstdio>
#include <cmath>
#include <thread>

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("FAIL: %s\n", msg); ++g_fail; } else { std::printf("OK  : %s\n", msg); ++g_pass; } } while(0)

int main()
{
    ob::World world;
    ob::WorldConfig cfg;
    cfg.chunks = 8;
    cfg.quads = 8;
    cfg.cell = 2.0f;
    cfg.heightScale = 80.0f;
    cfg.seed = 1337;
    cfg.treeAttemptsPerCell = 24;
    cfg.rockAttemptsPerCell = 6;
    world.Build(cfg);

    const uint32_t cellIndex = 0;
    ob::HLODProxyBuildSettings settings;
    settings.maxTreeInstances = 32;
    settings.maxRockInstances = 16;
    settings.includeTrees = true;
    settings.includeRocks = true;
    settings.applyYaw = true;

    ob::HLODCellProxyBuildResult r = ob::BuildWorldCellHLODProxy(world, cellIndex, settings);
    CHECK(r.ok, "HLOD proxy build succeeds for valid world cell");
    CHECK(r.hasCellOrigin, "HLOD proxy has cell origin");
    CHECK(r.cellX == 0 && r.cellZ == 0, "cell 0 maps to (0,0)");
    CHECK(r.stats.vertices == static_cast<uint32_t>(r.vertices.size()), "stats.vertices matches vertex buffer");
    CHECK(r.stats.indices == static_cast<uint32_t>(r.indices.size()), "stats.indices matches index buffer");
    CHECK(r.stats.indices % 3 == 0, "index buffer is triangle list");
    CHECK(r.localBounds.Valid(), "local bounds valid");
    CHECK(r.stats.usedTreeInstances <= settings.maxTreeInstances, "tree cap respected");
    CHECK(r.stats.usedRockInstances <= settings.maxRockInstances, "rock cap respected");
    CHECK(r.stats.sourceTreeInstances + r.stats.sourceRockInstances > 0, "cell has source instances (test setup)");

    bool indicesOk = true;
    for (uint32_t idx : r.indices)
    {
        if (idx >= r.vertices.size()) { indicesOk = false; break; }
    }
    CHECK(indicesOk, "all indices are in range");

    ob::HLODCellProxyBuildResult r2 = ob::BuildWorldCellHLODProxy(world, cellIndex, settings);
    CHECK(r2.ok, "second HLOD proxy build succeeds");
    CHECK(r2.stats.vertices == r.stats.vertices && r2.stats.indices == r.stats.indices, "deterministic vertex/index counts");
    bool sameFirst = r.vertices.empty() || (r2.vertices.size() == r.vertices.size() &&
        std::fabs(r2.vertices[0].px - r.vertices[0].px) < 0.0001f &&
        std::fabs(r2.vertices[0].py - r.vertices[0].py) < 0.0001f &&
        std::fabs(r2.vertices[0].pz - r.vertices[0].pz) < 0.0001f);
    CHECK(sameFirst, "deterministic first vertex position");

    ob::HLODCellProxyBuildResult bad = ob::BuildWorldCellHLODProxy(world, 999999u, settings);
    CHECK(!bad.ok, "out-of-range cell fails safely");

    ob::WorldHLODProxyCache cache;
    cache.Initialize(&world, 2ull * 1024ull * 1024ull, settings);
    cache.Request(cellIndex, 1.0);
    ob::HLODCellProxyBuildResult cached;
    bool got = false;
    for (int i = 0; i < 4000; ++i)
    {
        if (cache.TryGet(cellIndex, cached)) { got = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(got, "async HLOD cache builds and returns proxy");
    if (got)
    {
        CHECK(cached.ok, "cached proxy ok");
        CHECK(cached.stats.vertices == r.stats.vertices, "cached proxy matches direct build vertices");
        CHECK(cached.stats.indices == r.stats.indices, "cached proxy matches direct build indices");
    }
    auto stats = cache.GetStats();
    CHECK(stats.builds >= 1, "cache reports build");
    CHECK(stats.residentBytes <= stats.budgetBytes, "cache respects byte budget");
    CHECK(stats.buildFailures == 0, "no build failures for resident metadata cell");
    std::printf("INFO: hlod sourceTrees=%u usedTrees=%u sourceRocks=%u usedRocks=%u verts=%u tris=%u buildUs=%llu cacheResident=%u cacheBytes=%llu\n",
        (unsigned)r.stats.sourceTreeInstances, (unsigned)r.stats.usedTreeInstances,
        (unsigned)r.stats.sourceRockInstances, (unsigned)r.stats.usedRockInstances,
        (unsigned)r.stats.vertices, (unsigned)r.stats.triangles,
        (unsigned long long)r.buildMicroseconds,
        (unsigned)stats.resident, (unsigned long long)stats.residentBytes);
    cache.Shutdown();

    const int total = g_pass + g_fail; if (g_fail == 0) std::printf("ALL HLOD TESTS PASSED (%d checks)\n", total); else std::printf("HLOD TESTS FAILED (%d failures, %d passed, %d total)\n", g_fail, g_pass, total);
    return g_fail == 0 ? 0 : 1;
}




