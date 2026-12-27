#pragma once
// OblivionBenchmarkMemory.h
// Benchmark-owned, read-only process/DXGI memory sampling helpers.
// No renderer/gameplay dependencies. All failures return "available=false".

#include <cstdint>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <dxgi1_4.h>

#pragma comment(lib, "psapi.lib")

namespace ob::benchmem {

struct ProcessMemorySample {
    bool available = false;
    uint64_t workingSetBytes = 0;
    uint64_t privateBytes = 0;
    uint64_t pagefileBytes = 0;
    std::string note;
};

inline ProcessMemorySample SampleProcessMemory() {
    ProcessMemorySample s;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        s.available = true;
        s.workingSetBytes = static_cast<uint64_t>(pmc.WorkingSetSize);
        s.privateBytes = static_cast<uint64_t>(pmc.PrivateUsage);
        s.pagefileBytes = static_cast<uint64_t>(pmc.PagefileUsage);
    } else {
        s.note = "GetProcessMemoryInfo failed";
    }
    return s;
}

struct DxgiMemorySample {
    bool available = false;
    uint64_t localBudgetBytes = 0;
    uint64_t localCurrentUsageBytes = 0;
    uint64_t localAvailableForReservationBytes = 0;
    uint64_t localCurrentReservationBytes = 0;
    uint64_t nonLocalBudgetBytes = 0;
    uint64_t nonLocalCurrentUsageBytes = 0;
    std::string name;
    std::string note;
};

inline DxgiMemorySample SampleDxgiAdapterLocalMemory() {
    DxgiMemorySample s;
    IDXGIFactory4* factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        s.note = "CreateDXGIFactory1(IDXGIFactory4) unavailable";
        return s;
    }
    // Pick first non-software adapter (same policy as app: prefer hardware). 
    // Caller can refine by adapter luid if needed; benchmark uses primary hardware adapter.
    IDXGIAdapter1* bestAdapter1 = nullptr;
    SIZE_T bestVram = 0;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* a = nullptr;
        if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        if (!a) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(a->GetDesc1(&desc))) {
            const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            if (!software && desc.DedicatedVideoMemory >= bestVram) {
                if (bestAdapter1) bestAdapter1->Release();
                bestAdapter1 = a;
                bestVram = desc.DedicatedVideoMemory;
                // keep a
                continue;
            }
        }
        a->Release();
    }
    factory->Release();
    if (!bestAdapter1) {
        s.note = "No hardware DXGI adapter found";
        return s;
    }
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(bestAdapter1->GetDesc1(&desc))) {
        char narrow[260] = {};
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, narrow, (int)sizeof(narrow), nullptr, nullptr);
        s.name = narrow;
    }
    IDXGIAdapter3* adapter3 = nullptr;
    hr = bestAdapter1->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3));
    bestAdapter1->Release();
    if (FAILED(hr) || !adapter3) {
        s.note = "IDXGIAdapter3::QueryVideoMemoryInfo unavailable";
        return s;
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO localInfo{};
    hr = adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &localInfo);
    if (SUCCEEDED(hr)) {
        s.available = true;
        s.localBudgetBytes = localInfo.Budget;
        s.localCurrentUsageBytes = localInfo.CurrentUsage;
        s.localAvailableForReservationBytes = localInfo.AvailableForReservation;
        s.localCurrentReservationBytes = localInfo.CurrentReservation;
        DXGI_QUERY_VIDEO_MEMORY_INFO nonLocal{};
        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonLocal))) {
            s.nonLocalBudgetBytes = nonLocal.Budget;
            s.nonLocalCurrentUsageBytes = nonLocal.CurrentUsage;
        }
    } else {
        s.note = "QueryVideoMemoryInfo failed";
    }
    adapter3->Release();
    return s;
}

} // namespace ob::benchmem
