#include "OblivionCLOD.h"
#include <chrono>
#include <cstdio>
#include <vector>
#include <cmath>
using namespace ob; using namespace ob::clod;

static ClusterHierarchy MakeSimpleHierarchy()
{
    ClusterHierarchy h;
    h.clusters.resize(3);
    h.clusters[1].bounds.min = {-1,-1,-1}; h.clusters[1].bounds.max = {0,1,1};
    h.clusters[1].geometricError = 0.05f;
    h.clusters[1].parent = MeshCluster::InvalidIndex();
    h.clusters[2].bounds.min = {0,-1,-1}; h.clusters[2].bounds.max = {1,1,1};
    h.clusters[2].geometricError = 0.05f;
    h.clusters[2].parent = MeshCluster::InvalidIndex();
    h.clusters[0].bounds.min = {-1,-1,-1}; h.clusters[0].bounds.max = {1,1,1};
    h.clusters[0].geometricError = 2.0f;
    h.clusters[0].parent = MeshCluster::InvalidIndex();
    h.rootIndex = 0;
    uint32_t children[2] = {1,2};
    h.AddChildren(0, children, 2);
    return h;
}
static Frustum MakeIdentityFrustumAllInside()
{
    Frustum f;
    f.planes[0].normal = {1,0,0}; f.planes[0].distance = 1000.0f;
    f.planes[1].normal = {-1,0,0}; f.planes[1].distance = 1000.0f;
    f.planes[2].normal = {0,1,0}; f.planes[2].distance = 1000.0f;
    f.planes[3].normal = {0,-1,0}; f.planes[3].distance = 1000.0f;
    f.planes[4].normal = {0,0,1}; f.planes[4].distance = 1000.0f;
    f.planes[5].normal = {0,0,-1}; f.planes[5].distance = 1000.0f;
    return f;
}

// Build a deeper synthetic hierarchy (binary-ish) for traversal cost.
static ClusterHierarchy MakeDeepHierarchy(int levels)
{
    ClusterHierarchy h;
    const uint32_t nodeCount = (levels <= 0) ? 1u : ((1u << (levels + 1)) - 1u); // full binary
    h.clusters.resize(nodeCount);
    h.rootIndex = 0;
    for (uint32_t i=0;i<nodeCount;++i)
    {
        auto& c = h.clusters[i];
        c.bounds.min = {-1,-1,-1}; c.bounds.max = {1,1,1};
        c.parent = (i==0) ? MeshCluster::InvalidIndex() : ((i-1)/2);
        c.geometricError = (float)(levels - (int)std::floor(std::log2((double)i+1))) * 0.2f;
        c.firstIndex = i*12; c.indexCount = 12;
    }
    // link children
    for (uint32_t i=0;i<nodeCount;++i)
    {
        uint32_t l = 2*i+1, r = 2*i+2;
        if (r < nodeCount)
        {
            uint32_t ch[2] = {l,r};
            h.AddChildren(i, ch, 2);
        }
    }
    return h;
}

int main() {
    const int frames = 20000;
    ClusterHierarchy h = MakeDeepHierarchy(8); // 511 clusters
    LODSelector selector;
    LODSettings settings;
    settings.targetPixelError = 2.0f;
    settings.hysteresisRatio = 0.10f;
    settings.transitionFrames = 6;
    CLODSelectionState state;
    std::vector<VisibleCluster> out;
    out.reserve(256);
    LODSelectionStats stats;
    Frustum fr = MakeIdentityFrustumAllInside();
    Camera cam;
    cam.verticalFovRadians = 1.04719755f;
    cam.viewportHeight = 1080.0f;
    cam.nearPlane = 0.1f; cam.farPlane = 5000.0f;

    // warmup
    for (int i=0;i<1000;++i){ cam.position={0,0,-(float)(10 + (i%200))}; selector.Select(h,cam,fr,settings,out,&state,(uint64_t)i,&stats); }

    auto t0 = std::chrono::high_resolution_clock::now();
    uint64_t sumVisited=0,sumSelected=0,sumTransitions=0;
    for (int i=0;i<frames;++i){
        // oscillate around thresholds to exercise hysteresis+transitions
        float z = - (20.0f + (float)((i%400) - 200) * 0.2f);
        cam.position={0,0,z};
        selector.Select(h,cam,fr,settings,out,&state,(uint64_t)(1000+i),&stats);
        sumVisited += stats.visitedNodes;
        sumSelected += stats.selectedClusters;
        sumTransitions += stats.transitionNodes;
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1-t0).count();
    size_t stateBytes = 0;
    stateBytes += state.nodeState.capacity();
    stateBytes += state.prevNodeState.capacity();
    stateBytes += state.transitionRemain.capacity();
    stateBytes += state.transitionDir.capacity();
    stateBytes += state.transitionTotal.capacity();
    stateBytes += out.capacity() * sizeof(VisibleCluster);
    std::printf("hierarchy clusters=%zu children=%zu\n", h.clusters.size(), h.children.size());
    std::printf("frames=%d total_ms=%.3f ms_per_select=%.6f selects_per_ms=%.2f\n", frames, ms, ms/frames, frames/ms);
    std::printf("avg_visited=%.2f avg_selected=%.2f avg_transitions=%.2f\n", (double)sumVisited/frames, (double)sumSelected/frames, (double)sumTransitions/frames);
    std::printf("selection_state_bytes=%zu visible_scratch_capacity=%zu\n", stateBytes, out.capacity());
    return 0;
}
