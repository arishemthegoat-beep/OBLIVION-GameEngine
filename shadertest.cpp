#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>

#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "d3d11.lib")

struct StageSpec { const char* name; const char* entry; const char* profile; };

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: %s <shadersrc>\n", argv[0]); return 2; }

    std::ifstream f(argv[1], std::ios::binary);
    if (!f) { printf("cannot open %s\n", argv[1]); return 2; }
    std::stringstream ss; ss << f.rdbuf();
    std::string src = ss.str();

    StageSpec stages[] = {
        { "VS", "VSObject",   "vs_5_0" },
        { "VS", "VSMeshInst", "vs_5_0" },
        { "PS", "PSMesh",     "ps_5_0" },
        { "CS", "CSInstanceCull",     "cs_5_0" },
        { "CS", "CSWriteDrawArgs",    "cs_5_0" },
        { "CS", "CSTreeCull",         "cs_5_0" },
        { "CS", "CSTreeWriteDrawArgs","cs_5_0" },
        { "CS", "CSTerrainCull",      "cs_5_0" },
    };

    int fails = 0;
    for (auto& s : stages) {
        ID3DBlob* blob = nullptr; ID3DBlob* err = nullptr;
        HRESULT hr = D3DCompile(src.c_str(), src.size(), "shader.hlsl", nullptr, nullptr,
                                s.entry, s.profile, 0, 0, &blob, &err);
        if (FAILED(hr)) {
            printf("=== %s/%s FAILED (0x%08X)\n", s.name, s.entry, (unsigned)hr);
            if (err) {
                printf("%s\n", (char*)err->GetBufferPointer());
                err->Release();
            }
            if (blob) blob->Release();
            fails++;
            continue;
        }
        printf("=== %s/%s OK (%u bytes)\n", s.name, s.entry, blob ? (unsigned)blob->GetBufferSize() : 0);
        if (blob) blob->Release();
    }
    printf("\n%d/%zu stage compiles failed\n", fails, sizeof(stages)/sizeof(stages[0]));
    return fails ? 1 : 0;
}
