#pragma once

#include <dxgiformat.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace ob::probe
{
    inline bool SupportsDisplayFormat(DXGI_FORMAT format)
    {
        return format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
            format == DXGI_FORMAT_R8G8B8A8_UNORM ||
            format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    }

    inline float HalfToFloat(uint16_t value)
    {
        const unsigned exponent = (value >> 10) & 31u;
        const unsigned fraction = value & 1023u;
        float result;
        if (exponent == 0)
            result = std::ldexp(static_cast<float>(fraction), -24);
        else if (exponent == 31)
            result = fraction ? 0.0f : 1.0f;
        else
            result = std::ldexp(1.0f + static_cast<float>(fraction) / 1024.0f,
                static_cast<int>(exponent) - 15);
        return (value & 0x8000u) ? -result : result;
    }

    // The display target already contains tone-mapped, display-encoded RGB.
    inline void ReadDisplayPixel(const uint8_t* row, uint32_t x, DXGI_FORMAT format, uint8_t rgba[4])
    {
        if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
        {
            std::memcpy(rgba, row + static_cast<size_t>(x) * 4, 4);
            return;
        }
        uint16_t half[4];
        std::memcpy(half, row + static_cast<size_t>(x) * 8, sizeof(half));
        for (unsigned channel = 0; channel < 4; ++channel)
        {
            const float value = (std::clamp)(HalfToFloat(half[channel]), 0.0f, 1.0f);
            rgba[channel] = static_cast<uint8_t>(value * 255.0f + 0.5f);
        }
    }
}
