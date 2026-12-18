#include <Acheron/RHI/D3D12Texture.h>
#include <Acheron/Core/Logger.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace acheron::rhi
{
    namespace
    {
        u16 computeMipLevels(u32 width, u32 height) noexcept
        {
            u16 levels = 1;
            while (width > 1 || height > 1)
            {
                width  = (std::max)(1u, width >> 1);
                height = (std::max)(1u, height >> 1);
                ++levels;
            }
            return levels;
        }

        std::vector<u8> downsampleBox2x(const u8* src, u32 srcW, u32 srcH, u32 dstW, u32 dstH)
        {
            std::vector<u8> dst(static_cast<usize>(dstW) * dstH * 4);
            for (u32 y = 0; y < dstH; ++y)
            {
                const u32 sy0 = (std::min)(y * 2, srcH - 1);
                const u32 sy1 = (std::min)(y * 2 + 1, srcH - 1);
                for (u32 x = 0; x < dstW; ++x)
                {
                    const u32 sx0 = (std::min)(x * 2, srcW - 1);
                    const u32 sx1 = (std::min)(x * 2 + 1, srcW - 1);

                    const u8* p00 = src + (static_cast<usize>(sy0) * srcW + sx0) * 4;
                    const u8* p10 = src + (static_cast<usize>(sy0) * srcW + sx1) * 4;
                    const u8* p01 = src + (static_cast<usize>(sy1) * srcW + sx0) * 4;
                    const u8* p11 = src + (static_cast<usize>(sy1) * srcW + sx1) * 4;

                    u8* out = dst.data() + (static_cast<usize>(y) * dstW + x) * 4;
                    for (int c = 0; c < 4; ++c)
                    {
                        out[c] = static_cast<u8>((u32(p00[c]) + u32(p10[c]) + u32(p01[c]) + u32(p11[c]) + 2u) >> 2);
                    }
                }
            }
            return dst;
        }

        std::wstring utf8ToWide(const std::string& s)
        {
            if (s.empty()) return {};
            const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring out(static_cast<usize>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
            return out;
        }
    }

    GpuTexture::~GpuTexture()
    {
        reset();
    }

    GpuTexture::GpuTexture(GpuTexture&& other) noexcept
    {
        *this = std::move(other);
    }

    GpuTexture& GpuTexture::operator=(GpuTexture&& other) noexcept
    {
        if (this == &other) return *this;
        reset();
        m_device        = other.m_device;
        m_resource      = std::move(other.m_resource);
        m_state         = other.m_state;
        m_extent        = other.m_extent;
        m_format        = other.m_format;
        m_mipLevels     = other.m_mipLevels;
        m_rtv           = other.m_rtv;
        m_dsv           = other.m_dsv;
        m_srv           = other.m_srv;
        m_uav           = other.m_uav;
        m_bindlessIndex = other.m_bindlessIndex;

        other.m_device        = nullptr;
        other.m_rtv           = {};
        other.m_dsv           = {};
        other.m_srv           = {};
        other.m_uav           = {};
        other.m_bindlessIndex = kInvalidIndex;
        return *this;
    }

    void GpuTexture::reset()
    {
        if (m_device)
        {
            if (m_rtv.isValid()) m_device->rtvHeap().free(m_rtv);
            if (m_dsv.isValid()) m_device->dsvHeap().free(m_dsv);
            if (m_srv.isValid() && m_bindlessIndex == kInvalidIndex) m_device->srvHeap().free(m_srv);
            if (m_uav.isValid()) m_device->srvHeap().free(m_uav);
            if (m_bindlessIndex != kInvalidIndex) m_device->freeBindlessTextureSlot(m_bindlessIndex);
        }
        m_resource.Reset();
        m_device        = nullptr;
        m_rtv           = {};
        m_dsv           = {};
        m_srv           = {};
        m_uav           = {};
        m_bindlessIndex = kInvalidIndex;
        m_state         = D3D12_RESOURCE_STATE_COMMON;
    }

    GpuTexture GpuTexture::createRenderTarget(
        D3D12Device& device,
        u32 width, u32 height,
        DXGI_FORMAT format,
        const std::array<f32, 4>& clearColor,
        bool allowUav,
        std::wstring_view debugName)
    {
        GpuTexture tex;
        tex.m_device    = &device;
        tex.m_extent    = { (std::max)(width, 1u), (std::max)(height, 1u) };
        tex.m_format    = format;
        tex.m_mipLevels = 1;
        tex.m_state     = D3D12_RESOURCE_STATE_RENDER_TARGET;

        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (allowUav) flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        const auto heap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = tex2DResourceDesc(tex.m_extent.width, tex.m_extent.height, format, 1, flags);

        D3D12_CLEAR_VALUE cv{};
        cv.Format = format;
        std::memcpy(cv.Color, clearColor.data(), sizeof(cv.Color));

        checkHr(device.device()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, tex.m_state, &cv, IID_PPV_ARGS(&tex.m_resource)), "CreateRenderTarget");
        setDebugName(tex.m_resource.Get(), debugName);

        tex.m_rtv = device.rtvHeap().allocate();
        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format        = format;
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        device.device()->CreateRenderTargetView(tex.m_resource.Get(), &rtvDesc, tex.m_rtv.cpu);

        tex.m_srv = device.srvHeap().allocate();
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format                  = format;
        srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels     = 1;
        device.device()->CreateShaderResourceView(tex.m_resource.Get(), &srvDesc, tex.m_srv.cpu);

        if (allowUav)
        {
            tex.m_uav = device.srvHeap().allocate();
            D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.Format        = format;
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device.device()->CreateUnorderedAccessView(tex.m_resource.Get(), nullptr, &uavDesc, tex.m_uav.cpu);
        }

        return tex;
    }

    GpuTexture GpuTexture::createStorage2D(
        D3D12Device& device,
        u32 width, u32 height,
        DXGI_FORMAT format,
        std::wstring_view debugName)
    {
        GpuTexture tex;
        tex.m_device    = &device;
        tex.m_extent    = { (std::max)(width, 1u), (std::max)(height, 1u) };
        tex.m_format    = format;
        tex.m_mipLevels = 1;
        tex.m_state     = D3D12_RESOURCE_STATE_COMMON;

        const auto heap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = tex2DResourceDesc(
            tex.m_extent.width, tex.m_extent.height, format, 1, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

        checkHr(device.device()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, tex.m_state, nullptr, IID_PPV_ARGS(&tex.m_resource)), "CreateStorage2D");
        setDebugName(tex.m_resource.Get(), debugName);

        tex.m_srv = device.srvHeap().allocate();
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format                  = format;
        srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels     = 1;
        device.device()->CreateShaderResourceView(tex.m_resource.Get(), &srvDesc, tex.m_srv.cpu);

        tex.m_uav = device.srvHeap().allocate();
        D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
        uavDesc.Format        = format;
        uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device.device()->CreateUnorderedAccessView(tex.m_resource.Get(), nullptr, &uavDesc, tex.m_uav.cpu);

        return tex;
    }

    GpuTexture GpuTexture::createVolume3D(
        D3D12Device& device,
        u32 width, u32 height, u32 depth,
        DXGI_FORMAT format,
        bool allowUav,
        std::wstring_view debugName)
    {
        GpuTexture tex;
        tex.m_device    = &device;
        tex.m_extent    = { (std::max)(width, 1u), (std::max)(height, 1u) };
        tex.m_format    = format;
        tex.m_mipLevels = 1;
        tex.m_state     = D3D12_RESOURCE_STATE_COMMON;

        const u32 safeDepth = (std::max)(depth, 1u);
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        desc.Width              = tex.m_extent.width;
        desc.Height             = tex.m_extent.height;
        desc.DepthOrArraySize   = static_cast<UINT16>(safeDepth);
        desc.MipLevels          = 1;
        desc.Format             = format;
        desc.SampleDesc.Count   = 1;
        desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags              = allowUav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

        const auto heap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
        checkHr(device.device()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, tex.m_state, nullptr, IID_PPV_ARGS(&tex.m_resource)), "CreateVolume3D");
        setDebugName(tex.m_resource.Get(), debugName);

        tex.m_srv = device.srvHeap().allocate();
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format                    = format;
        srvDesc.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE3D;
        srvDesc.Shader4ComponentMapping   = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture3D.MostDetailedMip = 0;
        srvDesc.Texture3D.MipLevels       = 1;
        srvDesc.Texture3D.ResourceMinLODClamp = 0.0f;
        device.device()->CreateShaderResourceView(tex.m_resource.Get(), &srvDesc, tex.m_srv.cpu);

        if (allowUav)
        {
            tex.m_uav = device.srvHeap().allocate();
            D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.Format              = format;
            uavDesc.ViewDimension       = D3D12_UAV_DIMENSION_TEXTURE3D;
            uavDesc.Texture3D.MipSlice  = 0;
            uavDesc.Texture3D.FirstWSlice = 0;
            uavDesc.Texture3D.WSize     = safeDepth;
            device.device()->CreateUnorderedAccessView(tex.m_resource.Get(), nullptr, &uavDesc, tex.m_uav.cpu);
        }

        return tex;
    }

    GpuTexture GpuTexture::createDepthStencil(
        D3D12Device& device,
        u32 width, u32 height,
        DXGI_FORMAT resourceFormat,
        DXGI_FORMAT dsvFormat,
        DXGI_FORMAT srvFormat,
        std::wstring_view debugName)
    {
        GpuTexture tex;
        tex.m_device    = &device;
        tex.m_extent    = { (std::max)(width, 1u), (std::max)(height, 1u) };
        tex.m_format    = dsvFormat;
        tex.m_mipLevels = 1;
        tex.m_state     = D3D12_RESOURCE_STATE_DEPTH_WRITE;

        const auto heap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = tex2DResourceDesc(tex.m_extent.width, tex.m_extent.height, resourceFormat, 1,
            D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);

        D3D12_CLEAR_VALUE cv{};
        cv.Format               = dsvFormat;
        cv.DepthStencil.Depth   = 1.0f;
        cv.DepthStencil.Stencil = 0;

        checkHr(device.device()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, tex.m_state, &cv, IID_PPV_ARGS(&tex.m_resource)), "CreateDepthStencil");
        setDebugName(tex.m_resource.Get(), debugName);

        tex.m_dsv = device.dsvHeap().allocate();
        D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format        = dsvFormat;
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        device.device()->CreateDepthStencilView(tex.m_resource.Get(), &dsvDesc, tex.m_dsv.cpu);

        if (srvFormat != DXGI_FORMAT_UNKNOWN)
        {
            tex.m_srv = device.srvHeap().allocate();
            D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format                  = srvFormat;
            srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srvDesc.Texture2D.MipLevels     = 1;
            device.device()->CreateShaderResourceView(tex.m_resource.Get(), &srvDesc, tex.m_srv.cpu);
        }

        return tex;
    }

    GpuTexture GpuTexture::createTexture2D(
        D3D12Device& device,
        u32 width, u32 height,
        const u8* rgba8Pixels,
        bool srgb,
        bool generateMips,
        std::wstring_view debugName)
    {
        GpuTexture tex;
        tex.m_device    = &device;
        tex.m_extent    = { width, height };
        tex.m_format    = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        tex.m_mipLevels = generateMips ? computeMipLevels(width, height) : 1;
        tex.m_state     = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;

        const auto heap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = tex2DResourceDesc(width, height, tex.m_format, tex.m_mipLevels, D3D12_RESOURCE_FLAG_NONE);

        checkHr(device.device()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&tex.m_resource)), "CreateTexture2D");
        setDebugName(tex.m_resource.Get(), debugName);

        // Build CPU mip chain
        std::vector<std::vector<u8>> mips(tex.m_mipLevels);
        std::vector<u32> mipWidths(tex.m_mipLevels);
        std::vector<u32> mipHeights(tex.m_mipLevels);

        mips[0].assign(rgba8Pixels, rgba8Pixels + static_cast<usize>(width) * height * 4);
        mipWidths[0]  = width;
        mipHeights[0] = height;
        for (u16 m = 1; m < tex.m_mipLevels; ++m)
        {
            mipWidths[m]  = (std::max)(1u, mipWidths[m - 1] >> 1);
            mipHeights[m] = (std::max)(1u, mipHeights[m - 1] >> 1);
            mips[m] = downsampleBox2x(mips[m - 1].data(), mipWidths[m - 1], mipHeights[m - 1], mipWidths[m], mipHeights[m]);
        }

        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(tex.m_mipLevels);
        std::vector<UINT> numRows(tex.m_mipLevels);
        std::vector<UINT64> rowSizes(tex.m_mipLevels);
        UINT64 totalUploadBytes = 0;

        device.device()->GetCopyableFootprints(&desc, 0, tex.m_mipLevels, 0,
            footprints.data(), numRows.data(), rowSizes.data(), &totalUploadBytes);

        ComPtr<ID3D12Resource> staging;
        const auto upHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
        const auto upDesc = bufferResourceDesc(totalUploadBytes);
        checkHr(device.device()->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &upDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)), "CreateTexStaging");

        u8* mapped = nullptr;
        D3D12_RANGE emptyRead{ 0, 0 };
        checkHr(staging->Map(0, &emptyRead, reinterpret_cast<void**>(&mapped)), "MapTexStaging");

        for (u16 m = 0; m < tex.m_mipLevels; ++m)
        {
            const auto& fp = footprints[m];
            const usize srcRowPitch = static_cast<usize>(mipWidths[m]) * 4;
            u8* dstSlice = mapped + fp.Offset;
            const u8* srcSlice = mips[m].data();
            for (UINT r = 0; r < numRows[m]; ++r)
            {
                std::memcpy(dstSlice + static_cast<usize>(r) * fp.Footprint.RowPitch,
                            srcSlice + static_cast<usize>(r) * srcRowPitch,
                            srcRowPitch);
            }
        }
        staging->Unmap(0, nullptr);

        device.executeImmediate([&](ID3D12GraphicsCommandList* cmd) {
            for (u16 m = 0; m < tex.m_mipLevels; ++m)
            {
                D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                dstLoc.pResource        = tex.m_resource.Get();
                dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dstLoc.SubresourceIndex = m;

                D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                srcLoc.pResource       = staging.Get();
                srcLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                srcLoc.PlacedFootprint = footprints[m];

                cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
            }
            const auto barrier = makeTransitionBarrier(tex.m_resource.Get(),
                D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1, &barrier);
        });

        // Register in the contiguous bindless texture SRV table
        tex.m_bindlessIndex = device.allocateBindlessTextureSlot();
        tex.m_srv           = device.srvHeap().handleAt(tex.m_bindlessIndex);

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format                  = tex.m_format;
        srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels     = tex.m_mipLevels;
        device.device()->CreateShaderResourceView(tex.m_resource.Get(), &srvDesc, tex.m_srv.cpu);

        return tex;
    }

    namespace
    {
        Result<std::vector<u8>> decodeWicFromDecoder(
            IWICImagingFactory* wicFactory,
            IWICBitmapDecoder* decoder,
            u32& outWidth,
            u32& outHeight,
            std::string_view context)
        {
            ComPtr<IWICBitmapFrameDecode> frame;
            if (FAILED(decoder->GetFrame(0, &frame)))
                return std::unexpected("Failed to read WIC frame 0: " + std::string(context));

            UINT w = 0, h = 0;
            frame->GetSize(&w, &h);
            if (w == 0 || h == 0)
                return std::unexpected("Invalid image dimensions in: " + std::string(context));

            ComPtr<IWICFormatConverter> converter;
            if (FAILED(wicFactory->CreateFormatConverter(&converter)))
                return std::unexpected("Failed to create WIC format converter.");

            if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                return std::unexpected("Failed to convert image to RGBA8: " + std::string(context));

            std::vector<u8> pixels(static_cast<usize>(w) * h * 4);
            if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size()), pixels.data())))
                return std::unexpected("Failed to copy WIC pixels: " + std::string(context));

            outWidth  = static_cast<u32>(w);
            outHeight = static_cast<u32>(h);
            return pixels;
        }

        Result<ComPtr<IWICImagingFactory>> createWicFactory()
        {
            (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ComPtr<IWICImagingFactory> wicFactory;
            HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
            if (FAILED(hr))
                hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
            if (FAILED(hr)) return std::unexpected("Failed to create WIC Imaging Factory.");
            return wicFactory;
        }
    }

    Result<std::vector<u8>> GpuTexture::decodeFileWIC(const std::string& filePath, u32& outWidth, u32& outHeight)
    {
        auto facRes = createWicFactory();
        if (!facRes) return std::unexpected(facRes.error());
        const std::wstring wPath = utf8ToWide(filePath);
        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED((*facRes)->CreateDecoderFromFilename(wPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)))
            return std::unexpected("Failed to decode image file: " + filePath);
        return decodeWicFromDecoder(facRes->Get(), decoder.Get(), outWidth, outHeight, filePath);
    }

    Result<std::vector<u8>> GpuTexture::decodeMemoryWIC(const u8* imageBytes, usize byteCount, u32& outWidth, u32& outHeight)
    {
        if (!imageBytes || byteCount == 0) return std::unexpected("Empty image memory buffer.");
        auto facRes = createWicFactory();
        if (!facRes) return std::unexpected(facRes.error());
        ComPtr<IWICStream> stream;
        if (FAILED((*facRes)->CreateStream(&stream)))
            return std::unexpected("Failed to create WIC memory stream.");
        if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(imageBytes), static_cast<DWORD>(byteCount))))
            return std::unexpected("Failed to initialize WIC memory stream.");
        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED((*facRes)->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)))
            return std::unexpected("Failed to decode embedded image stream.");
        return decodeWicFromDecoder(facRes->Get(), decoder.Get(), outWidth, outHeight, "EmbeddedTex");
    }

    Result<GpuTexture> GpuTexture::loadFromFileWIC(D3D12Device& device, const std::string& filePath, bool srgb)
    {
        u32 w = 0, h = 0;
        auto pixels = decodeFileWIC(filePath, w, h);
        if (!pixels) return std::unexpected(pixels.error());
        return createTexture2D(device, w, h, pixels->data(), srgb, true, utf8ToWide(filePath));
    }

    Result<GpuTexture> GpuTexture::loadFromMemoryWIC(
        D3D12Device& device,
        const u8* imageBytes,
        usize byteCount,
        bool srgb,
        std::wstring_view debugName)
    {
        u32 w = 0, h = 0;
        auto pixels = decodeMemoryWIC(imageBytes, byteCount, w, h);
        if (!pixels) return std::unexpected(pixels.error());
        return createTexture2D(device, w, h, pixels->data(), srgb, true, debugName);
    }

    bool saveTextureToBmp(
        D3D12Device& device,
        ID3D12Resource* resource,
        D3D12_RESOURCE_STATES currentState,
        u32 width, u32 height,
        const std::string& outBmpPath)
    {
        if (!resource || width == 0 || height == 0) return false;

        const D3D12_RESOURCE_DESC srcDesc = resource->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT numRows = 0;
        UINT64 rowSize = 0, totalBytes = 0;
        device.device()->GetCopyableFootprints(&srcDesc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

        ComPtr<ID3D12Resource> readback;
        const auto rbHeap = heapProps(D3D12_HEAP_TYPE_READBACK);
        const auto rbDesc = bufferResourceDesc(totalBytes);
        if (FAILED(device.device()->CreateCommittedResource(
                &rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
        {
            return false;
        }

        device.executeImmediate([&](ID3D12GraphicsCommandList* cmd) {
            if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE)
            {
                const auto b = makeTransitionBarrier(resource, currentState, D3D12_RESOURCE_STATE_COPY_SOURCE);
                cmd->ResourceBarrier(1, &b);
            }

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource        = resource;
            srcLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            srcLoc.SubresourceIndex = 0;

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource       = readback.Get();
            dstLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dstLoc.PlacedFootprint = fp;

            cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

            if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE)
            {
                const auto b = makeTransitionBarrier(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, currentState);
                cmd->ResourceBarrier(1, &b);
            }
        });

        const u8* mapped = nullptr;
        D3D12_RANGE range{ 0, static_cast<SIZE_T>(totalBytes) };
        if (FAILED(readback->Map(0, &range, reinterpret_cast<void**>(const_cast<u8**>(&mapped)))))
            return false;

        const u32 bmpRowStride = alignUp32(width * 3, 4);
        const u32 imageBytes = bmpRowStride * height;

        BITMAPFILEHEADER bfh{};
        bfh.bfType    = 0x4D42; // 'BM'
        bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
        bfh.bfSize    = bfh.bfOffBits + imageBytes;

        BITMAPINFOHEADER bih{};
        bih.biSize        = sizeof(BITMAPINFOHEADER);
        bih.biWidth       = static_cast<LONG>(width);
        bih.biHeight      = static_cast<LONG>(height); // Bottom-up
        bih.biPlanes      = 1;
        bih.biBitCount    = 24;
        bih.biCompression = BI_RGB;
        bih.biSizeImage   = imageBytes;

        std::ofstream out(outBmpPath, std::ios::binary);
        if (!out.is_open())
        {
            D3D12_RANGE emptyW{ 0, 0 };
            readback->Unmap(0, &emptyW);
            return false;
        }

        out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
        out.write(reinterpret_cast<const char*>(&bih), sizeof(bih));

        std::vector<u8> rowBuf(bmpRowStride, 0);
        const bool isR10G10B10A2 = (srcDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
        for (i32 y = static_cast<i32>(height) - 1; y >= 0; --y)
        {
            const u8* srcRow = mapped + static_cast<usize>(y) * fp.Footprint.RowPitch;
            for (u32 x = 0; x < width; ++x)
            {
                if (isR10G10B10A2)
                {
                    const u32 w = *reinterpret_cast<const u32*>(srcRow + x * 4);
                    rowBuf[x * 3 + 0] = static_cast<u8>((w >> 22) & 0xFFu); // B (bits 20..29 >> 2)
                    rowBuf[x * 3 + 1] = static_cast<u8>((w >> 12) & 0xFFu); // G (bits 10..19 >> 2)
                    rowBuf[x * 3 + 2] = static_cast<u8>((w >>  2) & 0xFFu); // R (bits 0..9 >> 2)
                }
                else
                {
                    rowBuf[x * 3 + 0] = srcRow[x * 4 + 2]; // B
                    rowBuf[x * 3 + 1] = srcRow[x * 4 + 1]; // G
                    rowBuf[x * 3 + 2] = srcRow[x * 4 + 0]; // R
                }
            }
            out.write(reinterpret_cast<const char*>(rowBuf.data()), static_cast<std::streamsize>(bmpRowStride));
        }

        D3D12_RANGE emptyW{ 0, 0 };
        readback->Unmap(0, &emptyW);
        return out.good();
    }
}
