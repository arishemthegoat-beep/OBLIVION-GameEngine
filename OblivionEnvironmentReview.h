#pragma once
// Explicit editor inspection captures. Readback occurs only after an F9 request,
// outside benchmark sampling, and never as part of the normal render loop.
#include "OblivionProbePixel.h"
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <vector>

namespace ob::review
{
inline bool CaptureColorTargetBmp(ob::Renderer& renderer, const char* path,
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

}
