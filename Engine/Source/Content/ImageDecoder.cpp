#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Platform/AppWindow.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace acheron::content
{
    using Microsoft::WRL::ComPtr;

    namespace
    {
        IWICImagingFactory* wicFactory()
        {
            thread_local ComPtr<IWICImagingFactory> factory;
            if (!factory)
            {
                (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
                {
                    return nullptr;
                }
            }
            return factory.Get();
        }

        bool decodeFrame(IWICBitmapDecoder* decoder, std::vector<u8>& rgba, u32& width, u32& height)
        {
            ComPtr<IWICBitmapFrameDecode> frame;
            if (FAILED(decoder->GetFrame(0, &frame))) return false;
            ComPtr<IWICFormatConverter> conv;
            if (FAILED(wicFactory()->CreateFormatConverter(&conv))) return false;
            if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                    WICBitmapPaletteTypeCustom)))
            {
                return false;
            }
            UINT w = 0, h = 0;
            conv->GetSize(&w, &h);
            if (w == 0 || h == 0) return false;
            width  = w;
            height = h;
            rgba.resize(static_cast<usize>(w) * h * 4);
            return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(rgba.size()), rgba.data()));
        }
    }

    bool decodeImageFile(const std::string& file, std::vector<u8>& rgba, u32& width, u32& height)
    {
        IWICImagingFactory* f = wicFactory();
        if (!f) return false;
        ComPtr<IWICBitmapDecoder> decoder;
        const std::wstring w = platform::toWide(file);
        if (FAILED(f->CreateDecoderFromFilename(w.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) return false;
        return decodeFrame(decoder.Get(), rgba, width, height);
    }

    bool decodeHeightFile(const std::string& file, std::vector<u16>& heights, u32& side)
    {
        const std::filesystem::path path = platform::toWide(file);
        const std::string ext = path.extension().string();
        if (ext == ".r16" || ext == ".raw" || ext == ".R16" || ext == ".RAW")
        {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            const u64 bytes = in ? static_cast<u64>(in.tellg()) : 0;
            side = static_cast<u32>(std::lround(std::sqrt(static_cast<f64>(bytes / 2))));
            if (side < 2 || u64{ side } * side * 2 != bytes) return false;
            heights.resize(usize{ side } * side);
            in.seekg(0);
            return static_cast<bool>(in.read(reinterpret_cast<char*>(heights.data()), static_cast<std::streamsize>(bytes)));
        }
        IWICImagingFactory* f = wicFactory();
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> conv;
        UINT w = 0, h = 0;
        if (!f || FAILED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) || FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(f->CreateFormatConverter(&conv)) || FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat16bppGray, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)) ||
            FAILED(conv->GetSize(&w, &h)) || w != h || w < 2)
            return false;
        side = w;
        heights.resize(usize{ w } * h);
        return SUCCEEDED(conv->CopyPixels(nullptr, w * 2, static_cast<UINT>(heights.size() * 2), reinterpret_cast<BYTE*>(heights.data())));
    }

    bool decodeImageMemory(const u8* bytes, usize size, std::vector<u8>& rgba, u32& width, u32& height)
    {
        IWICImagingFactory* f = wicFactory();
        if (!f || !bytes || size == 0) return false;
        ComPtr<IWICStream> stream;
        if (FAILED(f->CreateStream(&stream))) return false;
        if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes), static_cast<DWORD>(size)))) return false;
        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) return false;
        return decodeFrame(decoder.Get(), rgba, width, height);
    }
}
