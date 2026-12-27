// ============================================================================
//  OblivionTexture.h - texture loading for the OBLIVION editor viewport
//
//  Header-only. Two loaders, both producing a D3D11 texture + SRV:
//    * LoadWIC - decodes PNG / JPG / BMP / TGA / ... via Windows WIC (COM).
//    * LoadDDS - parses native DDS (DXT1/3/5, 32-bit RGBA/BGRA, and DX10-header
//                BC1/2/3/5/7 and RGBA16F) with no external libraries.
//
//  No image libraries are vendored: WIC ships with Windows 10+, and DDS is parsed
//  by hand.  Both are called from Renderer::LoadTexture (see Renderer.h).
// ============================================================================
#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <objbase.h>
#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>
#pragma comment(lib, "windowscodecs.lib")

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <limits>
#include <string>
#include <vector>
#include <memory>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowsapp.lib")

namespace ob
{
    static std::vector<uint8_t> ReadTextureBytes(const std::string& path)
    {
        HANDLE h = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER sz = {};
        if (!::GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 ||
            static_cast<uint64_t>(sz.QuadPart) > (std::numeric_limits<uint32_t>::max)() ||
            static_cast<uint64_t>(sz.QuadPart) > (std::numeric_limits<size_t>::max)())
        { ::CloseHandle(h); return {}; }
        std::vector<uint8_t> buf((size_t)sz.QuadPart);
        DWORD total = 0;
        const DWORD fileSize = static_cast<DWORD>(sz.QuadPart);
        while (total < fileSize)
        {
            DWORD g = 0;
            if (!::ReadFile(h, buf.data() + total, fileSize - total, &g, nullptr) || g == 0)
                break;
            total += g;
        }
        ::CloseHandle(h);
        if (total != fileSize) return {};
        return buf;
    }

    static inline uint32_t FullMipCount(uint32_t width, uint32_t height)
    {
        uint32_t count = 1;
        uint32_t largest = (std::max)(width, height);
        while (largest > 1)
        {
            largest >>= 1;
            ++count;
        }
        return count;
    }

    static inline uint64_t EstimateTextureBytes(DXGI_FORMAT format,
        uint32_t width, uint32_t height, uint32_t mipLevels)
    {
        uint64_t total = 0;
        for (uint32_t mip = 0; mip < mipLevels; ++mip)
        {
            const uint32_t w = (std::max)(1u, width >> mip);
            const uint32_t h = (std::max)(1u, height >> mip);
            uint64_t levelBytes = 0;
            switch (format)
            {
                case DXGI_FORMAT_BC1_TYPELESS:
                case DXGI_FORMAT_BC1_UNORM:
                case DXGI_FORMAT_BC1_UNORM_SRGB:
                    levelBytes = static_cast<uint64_t>((w + 3) / 4) * ((h + 3) / 4) * 8;
                    break;
                case DXGI_FORMAT_BC2_TYPELESS:
                case DXGI_FORMAT_BC2_UNORM:
                case DXGI_FORMAT_BC2_UNORM_SRGB:
                case DXGI_FORMAT_BC3_TYPELESS:
                case DXGI_FORMAT_BC3_UNORM:
                case DXGI_FORMAT_BC3_UNORM_SRGB:
                case DXGI_FORMAT_BC5_TYPELESS:
                case DXGI_FORMAT_BC5_UNORM:
                case DXGI_FORMAT_BC5_SNORM:
                case DXGI_FORMAT_BC6H_TYPELESS:
                case DXGI_FORMAT_BC6H_UF16:
                case DXGI_FORMAT_BC6H_SF16:
                case DXGI_FORMAT_BC7_TYPELESS:
                case DXGI_FORMAT_BC7_UNORM:
                case DXGI_FORMAT_BC7_UNORM_SRGB:
                    levelBytes = static_cast<uint64_t>((w + 3) / 4) * ((h + 3) / 4) * 16;
                    break;
                case DXGI_FORMAT_R16G16B16A16_FLOAT:
                    levelBytes = static_cast<uint64_t>(w) * h * 8;
                    break;
                default:
                    levelBytes = static_cast<uint64_t>(w) * h * 4;
                    break;
            }
            if (levelBytes > (std::numeric_limits<uint64_t>::max)() - total)
                return (std::numeric_limits<uint64_t>::max)();
            total += levelBytes;
        }
        return total;
    }

    static inline uint64_t EstimateTextureMipRangeBytes(DXGI_FORMAT format,
        uint32_t width, uint32_t height, uint32_t fullMipLevels, uint32_t mipMin, uint32_t mipMaxExclusive)
    {
        if (mipMaxExclusive > fullMipLevels) mipMaxExclusive = fullMipLevels;
        if (mipMin >= mipMaxExclusive) return 0;
        uint64_t total = 0;
        for (uint32_t mip = mipMin; mip < mipMaxExclusive; ++mip)
        {
            const uint32_t w = (std::max)(1u, width >> mip);
            const uint32_t h = (std::max)(1u, height >> mip);
            uint64_t levelBytes = 0;
            switch (format)
            {
                case DXGI_FORMAT_BC1_TYPELESS:
                case DXGI_FORMAT_BC1_UNORM:
                case DXGI_FORMAT_BC1_UNORM_SRGB:
                    levelBytes = static_cast<uint64_t>((w + 3) / 4) * ((h + 3) / 4) * 8;
                    break;
                case DXGI_FORMAT_BC2_TYPELESS:
                case DXGI_FORMAT_BC2_UNORM:
                case DXGI_FORMAT_BC2_UNORM_SRGB:
                case DXGI_FORMAT_BC3_TYPELESS:
                case DXGI_FORMAT_BC3_UNORM:
                case DXGI_FORMAT_BC3_UNORM_SRGB:
                case DXGI_FORMAT_BC5_TYPELESS:
                case DXGI_FORMAT_BC5_UNORM:
                case DXGI_FORMAT_BC5_SNORM:
                case DXGI_FORMAT_BC6H_TYPELESS:
                case DXGI_FORMAT_BC6H_UF16:
                case DXGI_FORMAT_BC6H_SF16:
                case DXGI_FORMAT_BC7_TYPELESS:
                case DXGI_FORMAT_BC7_UNORM:
                case DXGI_FORMAT_BC7_UNORM_SRGB:
                    levelBytes = static_cast<uint64_t>((w + 3) / 4) * ((h + 3) / 4) * 16;
                    break;
                case DXGI_FORMAT_R16G16B16A16_FLOAT:
                    levelBytes = static_cast<uint64_t>(w) * h * 8;
                    break;
                default:
                    levelBytes = static_cast<uint64_t>(w) * h * 4;
                    break;
            }
            if (levelBytes > (std::numeric_limits<uint64_t>::max)() - total)
                return (std::numeric_limits<uint64_t>::max)();
            total += levelBytes;
        }
        return total;
    }

    enum class TextureColorSpace : uint8_t
    {
        SRGB = 0,   // color/albedo/emissive
        Linear = 1  // normal/roughness/metallic/ao/data
    };

    struct CpuMipLevel
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t rowPitch = 0;   // bytes per row (or bytes per row-of-blocks for BC)
        uint32_t slicePitch = 0; // bytes per subresource
        std::vector<uint8_t> pixels;
    };

    struct DecodedTextureCPU
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mipCount = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;         // view/resource "base" format
        DXGI_FORMAT resourceFormat = DXGI_FORMAT_UNKNOWN;  // typeless when SRGB view needed
        DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;
        TextureColorSpace colorSpace = TextureColorSpace::SRGB;
        std::vector<CpuMipLevel> mips; // [0] = most detailed
        uint64_t totalBytes = 0;
    };

    static inline uint32_t MipDimension(uint32_t v, uint32_t mip)
    {
        const uint32_t d = v >> mip;
        return d ? d : 1u;
    }

    static inline uint32_t ChooseMipMinForMaxDim(uint32_t width, uint32_t height, uint32_t fullMipLevels, uint32_t maxDim)
    {
        // Return smallest mip index (finest) whose max dimension <= maxDim. If none, return coarsest.
        if (fullMipLevels == 0) return 0;
        maxDim = (std::max)(1u, maxDim);
        // Iterate coarse->fine to find the coarsest mip that is already <= cap, then continue
        // toward finer while still <= cap. Result is finest mip within cap.
        for (int mip = static_cast<int>(fullMipLevels) - 1; mip >= 0; --mip)
        {
            const uint32_t w = MipDimension(width, static_cast<uint32_t>(mip));
            const uint32_t h = MipDimension(height, static_cast<uint32_t>(mip));
            if ((std::max)(w, h) <= maxDim)
            {
                continue;
            }
            // This mip is too fine; previous (coarser, mip+1) was within cap (or none was).
            const uint32_t r = static_cast<uint32_t>(mip + 1);
            return (r >= fullMipLevels) ? (fullMipLevels - 1) : r;
        }
        // All mips fit within cap.
        return 0;
    }

    static inline uint32_t ChooseCoarseMipMin(uint32_t width, uint32_t height, uint32_t fullMipLevels, uint32_t coarseMaxDim)
    {
        // Return the finest mip (smallest mip index) whose max dimension is <= coarseMaxDim.
        // This is used to select an initial coarse resident mip for progressive streaming.
        return ChooseMipMinForMaxDim(width, height, fullMipLevels, coarseMaxDim);
    }

    static inline bool ComputeTexturePitch(DXGI_FORMAT fmt, uint32_t w, uint32_t h,
        uint32_t& rowPitch, uint32_t& slicePitch)
    {
        rowPitch = 0;
        slicePitch = 0;
        uint64_t rowPitch64 = 0;
        uint64_t rowCount64 = h;
        switch (fmt)
        {
            case DXGI_FORMAT_BC1_TYPELESS:
            case DXGI_FORMAT_BC1_UNORM:
            case DXGI_FORMAT_BC1_UNORM_SRGB:
            case DXGI_FORMAT_BC4_TYPELESS:
            case DXGI_FORMAT_BC4_UNORM:
            case DXGI_FORMAT_BC4_SNORM:
                rowPitch64 = static_cast<uint64_t>((w + 3) / 4) * 8;
                rowCount64 = (std::max)(1u, (h + 3) / 4);
                break;
            case DXGI_FORMAT_BC2_TYPELESS:
            case DXGI_FORMAT_BC2_UNORM:
            case DXGI_FORMAT_BC2_UNORM_SRGB:
            case DXGI_FORMAT_BC3_TYPELESS:
            case DXGI_FORMAT_BC3_UNORM:
            case DXGI_FORMAT_BC3_UNORM_SRGB:
            case DXGI_FORMAT_BC5_TYPELESS:
            case DXGI_FORMAT_BC5_UNORM:
            case DXGI_FORMAT_BC5_SNORM:
            case DXGI_FORMAT_BC6H_TYPELESS:
            case DXGI_FORMAT_BC6H_UF16:
            case DXGI_FORMAT_BC6H_SF16:
            case DXGI_FORMAT_BC7_TYPELESS:
            case DXGI_FORMAT_BC7_UNORM:
            case DXGI_FORMAT_BC7_UNORM_SRGB:
                rowPitch64 = static_cast<uint64_t>((w + 3) / 4) * 16;
                rowCount64 = (std::max)(1u, (h + 3) / 4);
                break;
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
            case DXGI_FORMAT_R16G16B16A16_TYPELESS:
                rowPitch64 = static_cast<uint64_t>(w) * 8;
                rowCount64 = h;
                break;
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            default:
                rowPitch64 = static_cast<uint64_t>(w) * 4;
                rowCount64 = h;
                break;
        }
        const uint64_t slice64 = rowPitch64 * rowCount64;
        if (rowPitch64 == 0 || rowPitch64 > (std::numeric_limits<uint32_t>::max)() ||
            slice64 == 0 || slice64 > (std::numeric_limits<uint32_t>::max)())
            return false;
        rowPitch = static_cast<uint32_t>(rowPitch64);
        slicePitch = static_cast<uint32_t>(slice64);
        return true;
    }

    static inline void DownsampleBGRA8Box(const uint8_t* src, uint32_t srcW, uint32_t srcH,
        std::vector<uint8_t>& dst, uint32_t& dstW, uint32_t& dstH)
    {
        dstW = (std::max)(1u, srcW / 2);
        dstH = (std::max)(1u, srcH / 2);
        dst.assign(static_cast<size_t>(dstW) * dstH * 4, 0);
        for (uint32_t y = 0; y < dstH; ++y)
        {
            for (uint32_t x = 0; x < dstW; ++x)
            {
                const uint32_t sx0 = (std::min)(x * 2, srcW - 1);
                const uint32_t sy0 = (std::min)(y * 2, srcH - 1);
                const uint32_t sx1 = (std::min)(sx0 + 1, srcW - 1);
                const uint32_t sy1 = (std::min)(sy0 + 1, srcH - 1);
                const uint8_t* p00 = src + (static_cast<size_t>(sy0) * srcW + sx0) * 4;
                const uint8_t* p10 = src + (static_cast<size_t>(sy0) * srcW + sx1) * 4;
                const uint8_t* p01 = src + (static_cast<size_t>(sy1) * srcW + sx0) * 4;
                const uint8_t* p11 = src + (static_cast<size_t>(sy1) * srcW + sx1) * 4;
                uint8_t* d = dst.data() + (static_cast<size_t>(y) * dstW + x) * 4;
                for (int c = 0; c < 4; ++c)
                {
                    const uint32_t sum = static_cast<uint32_t>(p00[c]) + static_cast<uint32_t>(p10[c]) +
                        static_cast<uint32_t>(p01[c]) + static_cast<uint32_t>(p11[c]);
                    d[c] = static_cast<uint8_t>((sum + 2u) / 4u);
                }
            }
        }
    }

    static inline bool DecodeWIC_CPU(const std::string& path, DecodedTextureCPU& out,
        TextureColorSpace colorSpace = TextureColorSpace::SRGB)
    {
        out = {};
        std::vector<uint8_t> f = ReadTextureBytes(path);
        if (f.empty() || f.size() > (std::numeric_limits<DWORD>::max)()) return false;

        // Texture decode may run on a dedicated worker thread with no Windows message pump.
        // Use MTA to avoid STA pump/marshaling hangs. If already initialized as STA/MTA, continue.
        HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool didInit = SUCCEEDED(init);
        if (FAILED(init) && init == RPC_E_CHANGED_MODE)
        {
            init = S_OK;
            didInit = false;
        }
        if (FAILED(init))
            return false;
        IWICImagingFactory* imf = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IWICImagingFactory, (void**)&imf)) || !imf)
        {
            if (didInit) CoUninitialize();
            return false;
        }

        bool ok = false;
        do
        {
            IWICStream* st = nullptr;
            if (FAILED(imf->CreateStream(&st)) || !st) break;
            if (FAILED(st->InitializeFromMemory(f.data(), static_cast<DWORD>(f.size()))))
            { st->Release(); break; }

            IWICBitmapDecoder* dec = nullptr;
            if (FAILED(imf->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &dec)))
            { st->Release(); break; }
            st->Release();

            IWICBitmapFrameDecode* frame = nullptr;
            if (FAILED(dec->GetFrame(0, &frame)))
            { dec->Release(); break; }
            dec->Release();

            IWICFormatConverter* conv = nullptr;
            if (FAILED(imf->CreateFormatConverter(&conv)))
            { frame->Release(); break; }
            if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                                        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            { conv->Release(); frame->Release(); break; }

            UINT w = 0, h = 0;
            if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0 ||
                w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
                h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
                static_cast<uint64_t>(w) * h > (std::numeric_limits<size_t>::max)() / 4)
            { conv->Release(); frame->Release(); break; }

            std::vector<uint8_t> buf((size_t)w * h * 4);
            if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)buf.size(), buf.data())))
            { conv->Release(); frame->Release(); break; }
            conv->Release(); frame->Release();

            out.width = w;
            out.height = h;
            out.mipCount = FullMipCount(w, h);
            out.colorSpace = colorSpace;
            out.format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
            out.resourceFormat = DXGI_FORMAT_B8G8R8A8_TYPELESS;
            out.srvFormat = (colorSpace == TextureColorSpace::SRGB)
                ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
                : DXGI_FORMAT_B8G8R8A8_UNORM;
            out.mips.clear();
            out.mips.resize(out.mipCount);

            // mip 0
            out.mips[0].width = w;
            out.mips[0].height = h;
            out.mips[0].rowPitch = w * 4;
            out.mips[0].slicePitch = static_cast<uint32_t>(buf.size());
            out.mips[0].pixels = std::move(buf);
            out.totalBytes += out.mips[0].slicePitch;

            for (uint32_t mip = 1; mip < out.mipCount; ++mip)
            {
                const CpuMipLevel& prev = out.mips[mip - 1];
                CpuMipLevel next;
                std::vector<uint8_t> nextPixels;
                DownsampleBGRA8Box(prev.pixels.data(), prev.width, prev.height, nextPixels, next.width, next.height);
                next.rowPitch = next.width * 4;
                next.slicePitch = static_cast<uint32_t>(nextPixels.size());
                next.pixels = std::move(nextPixels);
                out.totalBytes += next.slicePitch;
                out.mips[mip] = std::move(next);
            }
            ok = true;
        }
        while (0);

        imf->Release();
        if (didInit) CoUninitialize();
        return ok;
    }


    static inline bool CreateTextureFromMipRange(const DecodedTextureCPU& decoded,
        ID3D11Device* dev, uint32_t mipMin, uint32_t mipMaxExclusive,
        ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv,
        uint64_t* outResidentBytes = nullptr)
    {
        if (outTex) *outTex = nullptr;
        if (outSrv) *outSrv = nullptr;
        if (outResidentBytes) *outResidentBytes = 0;
        if (!dev || decoded.mips.empty() || decoded.mipCount == 0) return false;
        if (mipMaxExclusive > decoded.mipCount) mipMaxExclusive = decoded.mipCount;
        if (mipMin >= mipMaxExclusive) return false;

        const uint32_t baseW = decoded.mips[mipMin].width;
        const uint32_t baseH = decoded.mips[mipMin].height;
        const uint32_t mipLevels = mipMaxExclusive - mipMin;
        if (baseW == 0 || baseH == 0 || mipLevels == 0) return false;

        std::vector<D3D11_SUBRESOURCE_DATA> subs;
        subs.resize(mipLevels);
        uint64_t residentBytes = 0;
        for (uint32_t i = 0; i < mipLevels; ++i)
        {
            const CpuMipLevel& m = decoded.mips[mipMin + i];
            subs[i].pSysMem = m.pixels.data();
            subs[i].SysMemPitch = m.rowPitch;
            subs[i].SysMemSlicePitch = m.slicePitch;
            residentBytes += m.slicePitch;
        }

        D3D11_TEXTURE2D_DESC td = {};
        td.Width = baseW;
        td.Height = baseH;
        td.MipLevels = mipLevels;
        td.ArraySize = 1;
        td.Format = decoded.resourceFormat != DXGI_FORMAT_UNKNOWN ? decoded.resourceFormat : decoded.format;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        ID3D11Texture2D* tex = nullptr;
        if (FAILED(dev->CreateTexture2D(&td, subs.data(), &tex))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = decoded.srvFormat != DXGI_FORMAT_UNKNOWN ? decoded.srvFormat : td.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0;
        srvDesc.Texture2D.MipLevels = mipLevels;
        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(dev->CreateShaderResourceView(tex, &srvDesc, &srv)))
        {
            tex->Release();
            return false;
        }

        if (outTex) *outTex = tex; else tex->Release();
        if (outSrv) *outSrv = srv; else srv->Release();
        if (outResidentBytes) *outResidentBytes = residentBytes;
        return true;
    }


    // ---------------------------------------------------------------- WIC decode
    //  PNG / JPG / BMP / TGA / ... -> BGRA8 (sRGB or linear)
    //  Progressive-residency path: decode + generate CPU mips, upload selected mip range.
    static inline bool LoadWIC(ID3D11Device* dev, ID3D11DeviceContext* context,
                               const std::string& path,
                               ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv,
                               TextureColorSpace colorSpace = TextureColorSpace::SRGB)
    {
        (void)context; // uploads happen via immediate/deferred context on the caller side; CPU decode is self-contained.
        DecodedTextureCPU decoded;
        if (!DecodeWIC_CPU(path, decoded, colorSpace)) return false;
        return CreateTextureFromMipRange(decoded, dev, 0, decoded.mipCount, outTex, outSrv, nullptr);
    }

    // ---------------------------------------------------------------- DDS decode
    //  DXT1 / DXT5 / 32-bit RGBA-BGRA / DX10-header BC5-BC7 -> native BC or 32-bit tex
    static inline bool DecodeDDS_CPU(const std::string& path, DecodedTextureCPU& out,
        TextureColorSpace colorSpace = TextureColorSpace::SRGB)
    {
        out = {};
        std::vector<uint8_t> f = ReadTextureBytes(path);
        if (f.size() < 128) return false;
        // magic "DDS "
        if (f[0] != 'D' || f[1] != 'D' || f[2] != 'S' || f[3] != ' ') return false;

        const uint8_t* p = f.data();
        auto rd = [&](size_t off) -> uint32_t
        {
            return p[off] | ((uint32_t)p[off + 1] << 8) | ((uint32_t)p[off + 2] << 16) | ((uint32_t)p[off + 3] << 24);
        };

        const uint32_t headerSize = rd(4);
        const uint32_t dwHeight = rd(12);
        const uint32_t dwWidth  = rd(16);
        const uint32_t declaredMipCount = rd(28);
        const uint32_t mipCount = declaredMipCount == 0 ? 1 : declaredMipCount;
        const uint32_t pfFlags  = rd(80);
        const uint32_t pfFourCC = rd(84);
        const uint32_t pfBits   = rd(88);
        const uint32_t pfRmask  = rd(92);
        const uint32_t pfGmask  = rd(96);
        const uint32_t pfBmask  = rd(100);
        const uint32_t /*pfAmask*/_pfAmask  = rd(104);
        (void)_pfAmask;

        if (headerSize != 124 || dwWidth == 0 || dwHeight == 0 ||
            dwWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            dwHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            mipCount > FullMipCount(dwWidth, dwHeight)) return false;

        const uint32_t DDPF_FOURCC = 0x4, DDPF_RGB = 0x40;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        size_t dataOff = 128;
        bool srgb = (colorSpace == TextureColorSpace::SRGB);

        if (pfFlags & DDPF_FOURCC)
        {
            if (pfFourCC == 0x31545844)            // 'DXT1'
                { fmt = DXGI_FORMAT_BC1_UNORM; }
            else if (pfFourCC == 0x33545844)       // 'DXT3'
                { fmt = DXGI_FORMAT_BC2_UNORM; }
            else if (pfFourCC == 0x35545844)       // 'DXT5'
                { fmt = DXGI_FORMAT_BC3_UNORM; }
            else if (pfFourCC == 0x30315844)       // 'DX10'
            {
                if (f.size() < 148) return false;
                const uint32_t dxgi = rd(128);
                const uint32_t resourceDimension = rd(132);
                const uint32_t miscFlag = rd(136);
                const uint32_t arraySize = rd(140);
                if (resourceDimension != 3 || arraySize != 1 || (miscFlag & 0x4u) != 0)
                    return false;
                dataOff = 148;
                switch (dxgi)
                {
                    case (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM:
                    case (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                    case (uint32_t)DXGI_FORMAT_R8G8B8A8_TYPELESS:
                        fmt = DXGI_FORMAT_R8G8B8A8_UNORM; break;
                    case (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM:
                    case (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                    case (uint32_t)DXGI_FORMAT_B8G8R8A8_TYPELESS:
                        fmt = DXGI_FORMAT_B8G8R8A8_UNORM; break;
                    case (uint32_t)DXGI_FORMAT_R16G16B16A16_FLOAT:
                        fmt = (DXGI_FORMAT)dxgi; break;
                    case (uint32_t)DXGI_FORMAT_BC1_UNORM:
                    case (uint32_t)DXGI_FORMAT_BC1_UNORM_SRGB:
                    case (uint32_t)DXGI_FORMAT_BC1_TYPELESS:
                        fmt = DXGI_FORMAT_BC1_UNORM; break;
                    case (uint32_t)DXGI_FORMAT_BC2_UNORM:
                    case (uint32_t)DXGI_FORMAT_BC2_UNORM_SRGB:
                    case (uint32_t)DXGI_FORMAT_BC2_TYPELESS:
                        fmt = DXGI_FORMAT_BC2_UNORM; break;
                    case (uint32_t)DXGI_FORMAT_BC3_UNORM:
                    case (uint32_t)DXGI_FORMAT_BC3_UNORM_SRGB:
                    case (uint32_t)DXGI_FORMAT_BC3_TYPELESS:
                        fmt = DXGI_FORMAT_BC3_UNORM; break;
                    case (uint32_t)DXGI_FORMAT_BC4_UNORM:
                    case (uint32_t)DXGI_FORMAT_BC4_SNORM:
                    case (uint32_t)DXGI_FORMAT_BC4_TYPELESS:
                        fmt = (DXGI_FORMAT)dxgi; srgb = false; break;
                    case (uint32_t)DXGI_FORMAT_BC5_UNORM:
                    case (uint32_t)DXGI_FORMAT_BC5_SNORM:
                    case (uint32_t)DXGI_FORMAT_BC5_TYPELESS:
                        fmt = DXGI_FORMAT_BC5_UNORM; srgb = false; break;
                    case (uint32_t)DXGI_FORMAT_BC7_UNORM:
                    case (uint32_t)DXGI_FORMAT_BC7_UNORM_SRGB:
                    case (uint32_t)DXGI_FORMAT_BC7_TYPELESS:
                        fmt = DXGI_FORMAT_BC7_UNORM; break;
                    default:
                        return false;
                }
            }
            else
                return false;
        }
        else if (pfFlags & DDPF_RGB)
        {
            if (pfBits == 32)
            {
                if (pfRmask == 0x00FF0000 && pfGmask == 0x0000FF00 && pfBmask == 0x000000FF)
                    { fmt = DXGI_FORMAT_B8G8R8A8_UNORM; }
                else if (pfRmask == 0x000000FF && pfGmask == 0x0000FF00 && pfBmask == 0x00FF0000)
                    { fmt = DXGI_FORMAT_R8G8B8A8_UNORM; }
                else
                    return false;
            }
            else
                return false;
        }
        else
            return false;

        if (fmt == DXGI_FORMAT_UNKNOWN) return false;

        DXGI_FORMAT resourceFormat = fmt;
        DXGI_FORMAT srvFormat = fmt;
        if (srgb)
        {
            switch (fmt)
            {
                case DXGI_FORMAT_R8G8B8A8_UNORM:
                    resourceFormat = DXGI_FORMAT_R8G8B8A8_TYPELESS;
                    srvFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
                    break;
                case DXGI_FORMAT_B8G8R8A8_UNORM:
                    resourceFormat = DXGI_FORMAT_B8G8R8A8_TYPELESS;
                    srvFormat = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
                    break;
                case DXGI_FORMAT_BC1_UNORM:
                    resourceFormat = DXGI_FORMAT_BC1_TYPELESS;
                    srvFormat = DXGI_FORMAT_BC1_UNORM_SRGB;
                    break;
                case DXGI_FORMAT_BC2_UNORM:
                    resourceFormat = DXGI_FORMAT_BC2_TYPELESS;
                    srvFormat = DXGI_FORMAT_BC2_UNORM_SRGB;
                    break;
                case DXGI_FORMAT_BC3_UNORM:
                    resourceFormat = DXGI_FORMAT_BC3_TYPELESS;
                    srvFormat = DXGI_FORMAT_BC3_UNORM_SRGB;
                    break;
                case DXGI_FORMAT_BC7_UNORM:
                    resourceFormat = DXGI_FORMAT_BC7_TYPELESS;
                    srvFormat = DXGI_FORMAT_BC7_UNORM_SRGB;
                    break;
                default:
                    break;
            }
        }

        out.width = dwWidth;
        out.height = dwHeight;
        out.mipCount = mipCount;
        out.format = fmt;
        out.resourceFormat = resourceFormat;
        out.srvFormat = srvFormat;
        out.colorSpace = srgb ? TextureColorSpace::SRGB : TextureColorSpace::Linear;
        out.mips.clear();
        out.mips.resize(mipCount);

        size_t cursor = dataOff;
        for (uint32_t mip = 0; mip < mipCount; ++mip)
        {
            const uint32_t w = (std::max)(1u, dwWidth >> mip);
            const uint32_t h = (std::max)(1u, dwHeight >> mip);
            uint32_t rowPitch = 0, slicePitch = 0;
            if (!ComputeTexturePitch(fmt, w, h, rowPitch, slicePitch))
                return false;
            if (static_cast<uint64_t>(slicePitch) > f.size() - (std::min)(cursor, f.size()))
                return false;
            CpuMipLevel level;
            level.width = w;
            level.height = h;
            level.rowPitch = rowPitch;
            level.slicePitch = slicePitch;
            level.pixels.assign(p + cursor, p + cursor + slicePitch);
            cursor += static_cast<size_t>(slicePitch);
            out.totalBytes += slicePitch;
            out.mips[mip] = std::move(level);
        }

        return true;
    }

    static inline bool LoadDDS(ID3D11Device* dev, const std::string& path,
                               ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv,
                               TextureColorSpace colorSpace = TextureColorSpace::SRGB)
    {
        DecodedTextureCPU decoded;
        if (!DecodeDDS_CPU(path, decoded, colorSpace)) return false;
        return CreateTextureFromMipRange(decoded, dev, 0, decoded.mipCount, outTex, outSrv, nullptr);
    }
} // namespace ob
