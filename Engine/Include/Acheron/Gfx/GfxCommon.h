#pragma once
// =====================================================================================
// Acheron Gfx — low-level DirectX 12 foundation (shared definitions)
// -------------------------------------------------------------------------------------
// Everything in acheron::gfx is written from scratch on top of the raw D3D12/DXGI API:
// no d3dx12.h, no D3D12MA, no third-party helpers.
// =====================================================================================

#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Types.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <format>
#include <string>
#include <string_view>

namespace acheron::gfx
{
    using Microsoft::WRL::ComPtr;

    // Number of CPU frames that may be recorded ahead of the GPU.
    inline constexpr u32 kMaxFramesInFlight = acheron::kFramesInFlight;

    enum class QueueType : u8
    {
        Graphics = 0,
        Compute  = 1,
        Copy     = 2,
        Count
    };
    inline constexpr u32 kQueueCount = static_cast<u32>(QueueType::Count);

    [[nodiscard]] constexpr const char* queueName(QueueType q) noexcept
    {
        switch (q)
        {
            case QueueType::Graphics: return "Graphics";
            case QueueType::Compute:  return "Compute";
            case QueueType::Copy:     return "Copy";
            default:                  return "?";
        }
    }

    // A point on a queue's monotonically increasing timeline fence.
    // "Work up to `value` on `queue`" — used for CPU waits, GPU cross-queue waits and
    // fence-gated resource reclamation.
    struct SyncPoint
    {
        QueueType queue{ QueueType::Graphics };
        u64 value{ 0 };

        [[nodiscard]] constexpr bool isValid() const noexcept { return value != 0; }
    };

    // ---------------------------------------------------------------------------------
    // Error handling
    // ---------------------------------------------------------------------------------
    std::string hrToString(HRESULT hr);

    // Throws EngineException on failure. Device-removed errors also dump DRED breadcrumbs
    // (see GfxDevice::reportDeviceRemoved) through the registered hook.
    void throwHrFailure(HRESULT hr, std::string_view context);

    inline void checkHr(HRESULT hr, std::string_view context)
    {
        if (FAILED(hr)) [[unlikely]]
        {
            throwHrFailure(hr, context);
        }
    }

    inline void setDebugName(ID3D12Object* obj, std::string_view name)
    {
        if (!obj || name.empty()) return;
        std::wstring w(name.size(), L'\0');
        for (usize i = 0; i < name.size(); ++i) w[i] = static_cast<wchar_t>(static_cast<unsigned char>(name[i]));
        obj->SetName(w.c_str());
    }

    // ---------------------------------------------------------------------------------
    // Hashing (FNV-1a 64 + combine). Used for PSO keys, shader cache, render graph cache.
    // ---------------------------------------------------------------------------------
    [[nodiscard]] constexpr u64 hashBytes(const void* data, usize size, u64 seed = 0xcbf29ce484222325ull) noexcept
    {
        const auto* p = static_cast<const unsigned char*>(data);
        u64 h = seed;
        for (usize i = 0; i < size; ++i)
        {
            h ^= static_cast<u64>(p[i]);
            h *= 0x100000001b3ull;
        }
        return h;
    }

    [[nodiscard]] inline u64 hashString(std::string_view s, u64 seed = 0xcbf29ce484222325ull) noexcept
    {
        return hashBytes(s.data(), s.size(), seed);
    }

    [[nodiscard]] constexpr u64 hashCombine(u64 a, u64 b) noexcept
    {
        // 64-bit variant of boost::hash_combine with a stronger mixer.
        b ^= b >> 33; b *= 0xff51afd7ed558ccdull; b ^= b >> 33;
        return a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2));
    }

    template <typename T>
    [[nodiscard]] inline u64 hashPod(const T& v, u64 seed = 0xcbf29ce484222325ull) noexcept
    {
        return hashBytes(&v, sizeof(T), seed);
    }

    // ---------------------------------------------------------------------------------
    // Raw D3D12 struct builders (our own replacement for d3dx12.h)
    // ---------------------------------------------------------------------------------
    [[nodiscard]] inline D3D12_HEAP_PROPERTIES heapProperties(D3D12_HEAP_TYPE type) noexcept
    {
        D3D12_HEAP_PROPERTIES p{};
        p.Type                 = type;
        p.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        p.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        p.CreationNodeMask     = 1;
        p.VisibleNodeMask      = 1;
        return p;
    }

    [[nodiscard]] inline D3D12_RESOURCE_DESC bufferDesc(u64 size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) noexcept
    {
        D3D12_RESOURCE_DESC d{};
        d.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width            = size;
        d.Height           = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels        = 1;
        d.Format           = DXGI_FORMAT_UNKNOWN;
        d.SampleDesc.Count = 1;
        d.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        d.Flags            = flags;
        return d;
    }

    [[nodiscard]] inline D3D12_RESOURCE_BARRIER transitionBarrier(
        ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
        u32 subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) noexcept
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource   = res;
        b.Transition.Subresource = subresource;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter  = after;
        return b;
    }

    [[nodiscard]] inline D3D12_RESOURCE_BARRIER uavBarrier(ID3D12Resource* res) noexcept
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.UAV.pResource = res;
        return b;
    }

    [[nodiscard]] inline D3D12_RESOURCE_BARRIER aliasingBarrier(ID3D12Resource* before, ID3D12Resource* after) noexcept
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type                     = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
        b.Aliasing.pResourceBefore = before;
        b.Aliasing.pResourceAfter  = after;
        return b;
    }

    // ---------------------------------------------------------------------------------
    // Format helpers
    // ---------------------------------------------------------------------------------
    [[nodiscard]] bool isDepthFormat(DXGI_FORMAT f) noexcept;
    [[nodiscard]] bool hasStencil(DXGI_FORMAT f) noexcept;
    [[nodiscard]] bool isSrgbFormat(DXGI_FORMAT f) noexcept;
    [[nodiscard]] bool isBlockCompressed(DXGI_FORMAT f) noexcept;
    // Resource format used to create a depth texture that can also be sampled (D32 -> R32_TYPELESS).
    [[nodiscard]] DXGI_FORMAT depthResourceFormat(DXGI_FORMAT depthFormat) noexcept;
    // SRV format for sampling the depth plane (D32 -> R32_FLOAT, D24S8 -> R24_UNORM_X8_TYPELESS).
    [[nodiscard]] DXGI_FORMAT depthSrvFormat(DXGI_FORMAT depthFormat) noexcept;
    // Strip _SRGB so the texture can also carry UAVs; RTV/SRV may still use the sRGB variant.
    [[nodiscard]] DXGI_FORMAT linearFormat(DXGI_FORMAT f) noexcept;
    [[nodiscard]] u32 formatBitsPerPixel(DXGI_FORMAT f) noexcept;

    // ---------------------------------------------------------------------------------
    // Queue capability helpers for resource states (compute/copy queues cannot transition
    // into graphics-only states).
    // ---------------------------------------------------------------------------------
    [[nodiscard]] constexpr bool isComputeQueueCompatible(D3D12_RESOURCE_STATES s) noexcept
    {
        // Plain integer math so this stays constexpr on every compiler (the SDK's enum flag
        // operators are only constexpr on MSVC).
        constexpr u32 kGraphicsOnly =
            static_cast<u32>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER) | static_cast<u32>(D3D12_RESOURCE_STATE_INDEX_BUFFER) |
            static_cast<u32>(D3D12_RESOURCE_STATE_RENDER_TARGET) | static_cast<u32>(D3D12_RESOURCE_STATE_DEPTH_WRITE) |
            static_cast<u32>(D3D12_RESOURCE_STATE_DEPTH_READ) | static_cast<u32>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) |
            static_cast<u32>(D3D12_RESOURCE_STATE_STREAM_OUT) | static_cast<u32>(D3D12_RESOURCE_STATE_RESOLVE_DEST) |
            static_cast<u32>(D3D12_RESOURCE_STATE_RESOLVE_SOURCE) | static_cast<u32>(D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
        return (static_cast<u32>(s) & kGraphicsOnly) == 0;
    }

    [[nodiscard]] constexpr bool isReadOnlyState(D3D12_RESOURCE_STATES s) noexcept
    {
        constexpr u32 kWrite =
            static_cast<u32>(D3D12_RESOURCE_STATE_RENDER_TARGET) | static_cast<u32>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS) |
            static_cast<u32>(D3D12_RESOURCE_STATE_DEPTH_WRITE) | static_cast<u32>(D3D12_RESOURCE_STATE_STREAM_OUT) |
            static_cast<u32>(D3D12_RESOURCE_STATE_COPY_DEST) | static_cast<u32>(D3D12_RESOURCE_STATE_RESOLVE_DEST);
        return (static_cast<u32>(s) & kWrite) == 0;
    }
}

// Convenience logging categories
#define GFX_LOG_INFO(...)  ACH_LOG_INFO("Gfx", __VA_ARGS__)
#define GFX_LOG_WARN(...)  ACH_LOG_WARN("Gfx", __VA_ARGS__)
#define GFX_LOG_ERROR(...) ACH_LOG_ERROR("Gfx", __VA_ARGS__)
