#pragma once

#include <Acheron/Gfx/GfxCommon.h>
#include <array>
#include <string>
#include <type_traits>
#include <vector>

namespace acheron::gfx
{
#define ACH_GFX_ENUM_FLAGS(E)                                                                          \
    constexpr E operator|(E a, E b) noexcept { return static_cast<E>(static_cast<std::underlying_type_t<E>>(a) | static_cast<std::underlying_type_t<E>>(b)); } \
    constexpr E operator&(E a, E b) noexcept { return static_cast<E>(static_cast<std::underlying_type_t<E>>(a) & static_cast<std::underlying_type_t<E>>(b)); } \
    constexpr E& operator|=(E& a, E b) noexcept { a = a | b; return a; }                               \
    constexpr bool any(E v) noexcept { return static_cast<std::underlying_type_t<E>>(v) != 0; }

    // ---------------------------------------------------------------------------------
    // Handles (generational: stale handles are detected instead of aliasing a new object)
    // ---------------------------------------------------------------------------------
    struct GfxBufferTag {};
    struct GfxTextureTag {};
    struct GfxPipelineTag {};
    using BufferHandle   = acheron::Handle<GfxBufferTag>;
    using TextureHandle  = acheron::Handle<GfxTextureTag>;
    using PipelineHandle = acheron::Handle<GfxPipelineTag>;

    enum class MemoryType : u8
    {
        GpuOnly = 0,  // DEFAULT heap, placed in a TLSF-managed VRAM block
        Upload,       // CPU write / GPU read, persistently mapped
        Readback      // GPU write / CPU read, persistently mapped
    };

    enum class BufferUsage : u32
    {
        None                  = 0,
        Vertex                = 1u << 0,
        Index                 = 1u << 1,
        Constant              = 1u << 2,
        ShaderResource        = 1u << 3,  // bindless SRV (raw ByteAddressBuffer if stride==0, else StructuredBuffer)
        UnorderedAccess       = 1u << 4,  // bindless UAV
        IndirectArgs          = 1u << 5,
        AccelerationStructure = 1u << 6,
    };
    ACH_GFX_ENUM_FLAGS(BufferUsage)

    enum class TextureUsage : u32
    {
        None            = 0,
        ShaderResource  = 1u << 0,
        RenderTarget    = 1u << 1,
        DepthStencil    = 1u << 2,
        UnorderedAccess = 1u << 3,
    };
    ACH_GFX_ENUM_FLAGS(TextureUsage)

    enum class TextureDimension : u8
    {
        Texture2D = 0,
        Texture3D,
        TextureCube
    };

    struct BufferDesc
    {
        u64 size{ 0 };
        u32 stride{ 0 };  // 0 => raw (ByteAddressBuffer) views
        BufferUsage usage{ BufferUsage::ShaderResource };
        MemoryType memory{ MemoryType::GpuOnly };
        std::string name{ "Buffer" };
    };

    struct TextureDesc
    {
        TextureDimension dimension{ TextureDimension::Texture2D };
        u32 width{ 1 };
        u32 height{ 1 };
        u32 depthOrArraySize{ 1 };  // depth for 3D, array layers for 2D, cube count*6 for cubes
        u16 mipLevels{ 1 };
        DXGI_FORMAT format{ DXGI_FORMAT_R8G8B8A8_UNORM };
        TextureUsage usage{ TextureUsage::ShaderResource };
        u32 sampleCount{ 1 };
        std::array<f32, 4> clearColor{ 0.0f, 0.0f, 0.0f, 0.0f };
        f32 clearDepth{ 0.0f };  // reversed-Z by default: 0 is the far plane
        u8 clearStencil{ 0 };
        std::string name{ "Texture" };

        [[nodiscard]] static u16 fullMipCount(u32 w, u32 h, u32 d = 1) noexcept
        {
            u32 m = w > h ? w : h;
            if (d > m) m = d;
            u16 levels = 1;
            while (m > 1) { m >>= 1; ++levels; }
            return levels;
        }
    };

    // Sub-allocation inside a GPU heap (or a dedicated committed resource).
    struct GpuAllocation
    {
        ID3D12Heap* heap{ nullptr };
        u64 offset{ 0 };
        u64 size{ 0 };
        u32 category{ 0 };
        u32 block{ kInvalidIndex };
        u32 node{ kInvalidIndex };
        bool dedicated{ false };
        u32 owner{ kInvalidIndex };  // GpuMemoryAllocator::owners()

        [[nodiscard]] bool isPlaced() const noexcept { return heap != nullptr; }
    };

    struct Buffer
    {
        BufferDesc desc{};
        ComPtr<ID3D12Resource> resource;
        GpuAllocation allocation{};
        D3D12_GPU_VIRTUAL_ADDRESS gpuAddress{ 0 };
        u8* mapped{ nullptr };
        u32 srv{ kInvalidIndex };  // bindless index (ResourceDescriptorHeap[srv])
        u32 uav{ kInvalidIndex };
        u32 cbv{ kInvalidIndex };
        D3D12_RESOURCE_STATES state{ D3D12_RESOURCE_STATE_COMMON };
    };

    struct Texture
    {
        TextureDesc desc{};
        ComPtr<ID3D12Resource> resource;
        GpuAllocation allocation{};
        u32 srv{ kInvalidIndex };             // whole-resource bindless SRV
        std::vector<u32> mipSrvs;             // per-mip bindless SRVs (for pyramids / downsample chains)
        std::vector<u32> mipUavs;             // per-mip bindless UAVs
        std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> rtvs;  // per mip (all slices)
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{ 0 };
        D3D12_CPU_DESCRIPTOR_HANDLE dsvReadOnly{ 0 };
        u32 rtvBase{ kInvalidIndex };
        u32 dsvBase{ kInvalidIndex };
        D3D12_RESOURCE_STATES state{ D3D12_RESOURCE_STATE_COMMON };
        bool ownsResource{ true };  // false for swap chain back buffers
        bool needsInit{ false };    // placed RT/DS memory: must be discarded/cleared before first use

        [[nodiscard]] u32 uav(u32 mip = 0) const noexcept { return mip < mipUavs.size() ? mipUavs[mip] : kInvalidIndex; }
        [[nodiscard]] u32 srvMip(u32 mip) const noexcept { return mip < mipSrvs.size() ? mipSrvs[mip] : kInvalidIndex; }
    };

    // Root signature layout shared by every graphics/compute pipeline in the engine.
    // All resources are reached through SM 6.6 ResourceDescriptorHeap[] / SamplerDescriptorHeap[].
    namespace root
    {
        inline constexpr u32 kPushConstants      = 0;  // b0: 16 x 32-bit values (dword 0 = drawId, set by ExecuteIndirect)
        inline constexpr u32 kPassConstants      = 1;  // b1: root CBV for per-pass data
        inline constexpr u32 kViewConstants      = 2;  // b2: root CBV for per-view / per-frame data
        inline constexpr u32 kParameterCount     = 3;
        inline constexpr u32 kPushConstantDwords = 16;
    }

    // Static samplers baked into the global root signature (s0..s7, space0).
    enum class StaticSampler : u32
    {
        LinearWrap = 0,
        LinearClamp,
        PointWrap,
        PointClamp,
        AnisoWrap,       // 16x
        AnisoClamp,      // 16x
        ShadowCmpLinear, // reversed-Z comparison (GREATER_EQUAL)
        LinearMirror,
        Count
    };
}
