#pragma once

#include <dxgi.h>

namespace ob::gpu
{
    // Return the strongest real hardware adapter visible to DXGI. The selected
    // adapter is returned with one COM reference; callers must Release it.
    // Comparing dedicated memory keeps hybrid systems on their discrete GPU
    // instead of letting D3D_DRIVER_TYPE_HARDWARE choose the integrated one.
    inline IDXGIAdapter1* PickMainHardwareAdapter(DXGI_ADAPTER_DESC1* selectedDesc = nullptr)
    {
        IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory)
            return nullptr;

        IDXGIAdapter1* best = nullptr;
        DXGI_ADAPTER_DESC1 bestDesc = {};
        for (UINT index = 0;; ++index)
        {
            IDXGIAdapter1* candidate = nullptr;
            const HRESULT hr = factory->EnumAdapters1(index, &candidate);
            if (hr == DXGI_ERROR_NOT_FOUND || FAILED(hr) || !candidate)
                break;

            DXGI_ADAPTER_DESC1 desc = {};
            if (FAILED(candidate->GetDesc1(&desc)) ||
                (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) != 0)
            {
                candidate->Release();
                continue;
            }

            const bool candidateIsNvidia = desc.VendorId == 0x10DE;
            const bool bestIsNvidia = best && bestDesc.VendorId == 0x10DE;
            const bool isBetter = !best ||
                desc.DedicatedVideoMemory > bestDesc.DedicatedVideoMemory ||
                (desc.DedicatedVideoMemory == bestDesc.DedicatedVideoMemory &&
                 candidateIsNvidia && !bestIsNvidia);

            if (isBetter)
            {
                if (best)
                    best->Release();
                best = candidate;
                bestDesc = desc;
            }
            else
            {
                candidate->Release();
            }
        }

        factory->Release();
        if (best && selectedDesc)
            *selectedDesc = bestDesc;
        return best;
    }
}
