#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Math/Math.h>
#include <Acheron/RHI/D3D12CommandContext.h>
#include <Acheron/RHI/D3D12Device.h>
#include <array>
#include <unordered_map>
#include <vector>

namespace acheron::rhi
{
    struct RtInstanceInput
    {
        const Mesh* mesh{ nullptr };
        Mat4 worldMatrix{ Mat4::identity() };
        u32 instanceId{ 0 };
        u8 instanceMask{ 0xFF };
        bool isOpaque{ true };
        D3D12_GPU_VIRTUAL_ADDRESS customBlasAddress{ 0 }; // Acheron 23.0 — Dynamic refitted BLAS VA override
    };

    // Hardware DirectX Raytracing (DXR 1.1) Acceleration Structure Manager (BLAS cache + Triple-Buffered TLAS)
    class RaytracingScene final : NonCopyable
    {
    public:
        explicit RaytracingScene(D3D12Device& device);
        ~RaytracingScene();

        [[nodiscard]] bool isSupported() const noexcept { return m_supported; }

        // Lazily builds GPU BLAS for any uncached or updated mesh, then builds frameSlot's Hardware TLAS
        bool buildTlas(
            D3D12CommandContext& cmdCtx,
            u32 frameSlot,
            const std::vector<RtInstanceInput>& instances);

        // Acheron 23.0 — Build or refit a per-entity triple-buffered dynamic BLAS (ALLOW_UPDATE / PERFORM_UPDATE)
        D3D12_GPU_VIRTUAL_ADDRESS refitDynamicBlas(
            D3D12CommandContext& cmdCtx,
            u64 entityKey,
            u32 frameSlot,
            const Mesh& mesh,
            D3D12_GPU_VIRTUAL_ADDRESS skinnedPositionsVA);

        [[nodiscard]] bool hasValidTlas(u32 frameSlot) const noexcept;
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS tlasGpuAddress(u32 frameSlot) const noexcept;
        [[nodiscard]] DescriptorHandle tlasSrv(u32 frameSlot) const noexcept;

        [[nodiscard]] u32 cachedBlasCount() const noexcept { return static_cast<u32>(m_blasCache.size()); }
        [[nodiscard]] u32 dynamicBlasCount() const noexcept { return static_cast<u32>(m_dynamicBlasCache.size()); }
        [[nodiscard]] u32 lastInstanceCount() const noexcept { return m_lastInstanceCount; }

        void clearCache();

    private:
        struct BlasEntry
        {
            D3D12_GPU_VIRTUAL_ADDRESS vbAddress{ 0 };
            u32 indexCount{ 0 };
            ComPtr<ID3D12Resource> resultBuffer;
        };

        struct DynamicBlasSlot
        {
            ComPtr<ID3D12Resource> resultBuffer;
            ComPtr<ID3D12Resource> scratchBuffer;
            u64 resultBytes{ 0 };
            u64 scratchBytes{ 0 };
            u32 vertexCount{ 0 };
            u32 indexCount{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS ibAddress{ 0 };
            bool builtOnce{ false };
        };

        struct TlasSlot
        {
            ComPtr<ID3D12Resource> resultBuffer;
            ComPtr<ID3D12Resource> scratchBuffer;
            ComPtr<ID3D12Resource> instanceBuffer;
            D3D12_RAYTRACING_INSTANCE_DESC* mappedInstances{ nullptr };
            u64 resultBytes{ 0 };
            u64 scratchBytes{ 0 };
            u32 instanceCapacity{ 0 };
            DescriptorHandle srv{};
            bool valid{ false };
        };

        D3D12_GPU_VIRTUAL_ADDRESS getOrBuildBlas(const Mesh& mesh);
        void ensureTlasCapacity(TlasSlot& slot, u32 instanceCount, u64 reqResultBytes, u64 reqScratchBytes, u32 frameSlot);

        D3D12Device& m_device;
        bool m_supported{ false };
        std::unordered_map<const Mesh*, BlasEntry> m_blasCache;
        std::unordered_map<u64, std::array<DynamicBlasSlot, kFramesInFlight>> m_dynamicBlasCache;
        std::array<TlasSlot, kFramesInFlight> m_tlasSlots{};
        u32 m_lastInstanceCount{ 0 };
    };
}
