#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Core/Logger.h>
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <format>
#include <string>
#include <string_view>

namespace acheron::rhi
{
    using Microsoft::WRL::ComPtr;

    inline std::string hrToString(HRESULT hr)
    {
        char* msgBuf = nullptr;
        const DWORD len = FormatMessageA(
            FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
            reinterpret_cast<LPSTR>(&msgBuf), 0, nullptr);
        std::string msg = (len > 0 && msgBuf) ? std::string(msgBuf, len) : "Unknown HRESULT";
        if (msgBuf) LocalFree(msgBuf);
        while (!msg.empty() && (msg.back() == '\r' || msg.back() == '\n')) msg.pop_back();
        return std::format("0x{:08X} ({})", static_cast<u32>(hr), msg);
    }

    inline void checkHr(HRESULT hr, std::string_view context)
    {
        if (FAILED(hr))
        {
            const std::string err = std::format("D3D12 Error [{}]: {}", context, hrToString(hr));
            ACH_LOG_CRIT("D3D12", "{}", err);
            throw EngineException(err);
        }
    }

    inline void setDebugName(ID3D12Object* obj, std::wstring_view name)
    {
        if (obj && !name.empty())
        {
            obj->SetName(std::wstring(name).c_str());
        }
    }

    // Lightweight zero-dependency D3D12 structure builders (replacing d3dx12.h)
    inline D3D12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE type) noexcept
    {
        D3D12_HEAP_PROPERTIES props{};
        props.Type                 = type;
        props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        props.CreationNodeMask     = 1;
        props.VisibleNodeMask      = 1;
        return props;
    }

    inline D3D12_RESOURCE_DESC bufferResourceDesc(u64 byteSize, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) noexcept
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Alignment          = 0;
        desc.Width              = byteSize;
        desc.Height             = 1;
        desc.DepthOrArraySize   = 1;
        desc.MipLevels          = 1;
        desc.Format             = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count   = 1;
        desc.SampleDesc.Quality = 0;
        desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags              = flags;
        return desc;
    }

    inline D3D12_RESOURCE_DESC tex2DResourceDesc(
        u32 width, u32 height, DXGI_FORMAT format,
        u16 mipLevels = 1,
        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) noexcept
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Alignment          = 0;
        desc.Width              = width;
        desc.Height             = height;
        desc.DepthOrArraySize   = 1;
        desc.MipLevels          = mipLevels;
        desc.Format             = format;
        desc.SampleDesc.Count   = 1;
        desc.SampleDesc.Quality = 0;
        desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags              = flags;
        return desc;
    }

    inline D3D12_RESOURCE_BARRIER makeTransitionBarrier(
        ID3D12Resource* resource,
        D3D12_RESOURCE_STATES before,
        D3D12_RESOURCE_STATES after,
        u32 subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) noexcept
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        b.Transition.pResource   = resource;
        b.Transition.Subresource = subresource;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter  = after;
        return b;
    }

    inline D3D12_RESOURCE_BARRIER makeUavBarrier(ID3D12Resource* resource = nullptr) noexcept
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.Flags         = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        b.UAV.pResource = resource;
        return b;
    }
}
