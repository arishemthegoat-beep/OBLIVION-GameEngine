#include "OblivionCLOD.h"
#include <cstdio>
#include <cmath>
using namespace ob; using namespace ob::clod;
static ClusterHierarchy MakeSimpleHierarchy()
{
    ClusterHierarchy h;
    h.clusters.resize(3);
    h.clusters[1].bounds.min = {-1,-1,-1}; h.clusters[1].bounds.max = {0,1,1};
    h.clusters[1].geometricError = 0.05f;
    h.clusters[1].parent = 0;
    h.clusters[1].firstIndex = 0; h.clusters[1].indexCount = 12;
    h.clusters[2].bounds.min = {0,-1,-1}; h.clusters[2].bounds.max = {1,1,1};
    h.clusters[2].geometricError = 0.05f;
    h.clusters[2].parent = 0;
    h.clusters[2].firstIndex = 12; h.clusters[2].indexCount = 12;
    h.clusters[0].bounds.min = {-1,-1,-1}; h.clusters[0].bounds.max = {1,1,1};
    h.clusters[0].geometricError = 2.0f;
    h.clusters[0].parent = MeshCluster::InvalidIndex();
    h.clusters[0].firstIndex = 24; h.clusters[0].indexCount = 12;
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
int main(){
    ClusterHierarchy h = MakeSimpleHierarchy();
    printf("hier valid=%d clusters=%zu children=%zu root=%u\n", (int)h.IsValid(), h.clusters.size(), h.children.size(), h.rootIndex);
    for(size_t i=0;i<h.clusters.size();++i){
        auto& c=h.clusters[i];
        printf(" cluster %zu err=%f hasChildren=%d childCount=%u firstChild=%u parent=%u\n", i, c.geometricError,(int)c.HasChildren(), c.childCount, c.firstChild, c.parent);
    }
    LODSelector selector; LODSettings settings; settings.targetPixelError=2.0f; settings.hysteresisRatio=0.0f; settings.transitionFrames=0;
    std::vector<VisibleCluster> out; LODSelectionStats stats;
    Camera cam; cam.position={0,0,-1}; cam.verticalFovRadians=1.04719755f; cam.viewportHeight=1080; cam.nearPlane=0.1f; cam.farPlane=1000;
    float dist = std::sqrt(DistanceSquaredToAABB(cam.position, h.clusters[0].bounds));
    float err = CalculateScreenSpaceError(h.clusters[0].geometricError, dist, cam);
    printf("root dist=%f err=%f\n", dist, err);
    bool ok = selector.Select(h, cam, MakeIdentityFrustumAllInside(), settings, out, nullptr, 0, &stats);
    printf("ok=%d out=%zu visited=%u selected=%u refined=%u culled=%u invalid=%u maxErr=%f\n", (int)ok, out.size(), stats.visitedNodes, stats.selectedClusters, stats.refinedNodes, stats.frustumCulledNodes, stats.invalidMetricNodes, stats.maxScreenSpaceError);
    for(auto& v: out) printf(" vis cluster=%u err=%f fade=%f comp=%d\n", v.clusterIndex, v.screenSpaceError, v.lodFade, (int)v.lodFadeComplement);

    // also test with state
    CLODSelectionState st;
    out.clear(); LODSelectionStats stats2;
    ok = selector.Select(h, cam, MakeIdentityFrustumAllInside(), settings, out, &st, 1, &stats2);
    printf("WITH STATE ok=%d out=%zu\n", (int)ok, out.size());
    for(auto& v: out) printf(" vis cluster=%u err=%f fade=%f comp=%d\n", v.clusterIndex, v.screenSpaceError, v.lodFade, (int)v.lodFadeComplement);

    return 0;
}
