#pragma once

#include <Acheron/RHI/D3D12Device.h>
#include <array>

namespace acheron::rhi
{
    struct DynamicAllocation
    {
        void* cpuPtr{ nullptr };
        D3D12_GPU_VIRTUAL_ADDRESS gpuAddress{ 0 };
        u64 offset{ 0 };
        u64 size{ 0 };
    };

    // Static Default-Heap GPU buffer (Vertex Buffer, Index Buffer, Structured Buffer)
    class GpuBuffer final : NonCopyable
    {
    public:
        GpuBuffer() = default;
        ~GpuBuffer() = default;

        void createStatic(
            D3D12Device& device,
            const void* data,
            u64 byteSize,
            D3D12_RESOURCE_STATES finalState,
            std::wstring_view debugName = L"GpuBuffer");

        [[nodiscard]] ID3D12Resource* native() const noexcept { return m_resource.Get(); }
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS gpuAddress() const noexcept { return m_resource ? m_resource->GetGPUVirtualAddress() : 0; }
        [[nodiscard]] u64 byteSize() const noexcept { return m_byteSize; }
        [[nodiscard]] bool isValid() const noexcept { return m_resource != nullptr; }

    private:
        ComPtr<ID3D12Resource> m_resource;
        u64 m_byteSize{ 0 };
    };

    // Per-frame persistently mapped linear upload allocator (constants, dynamic vertices, instances)
    class UploadRingBuffer final : NonCopyable
    {
    public:
        UploadRingBuffer() = default;
        ~UploadRingBuffer();

        void initialize(D3D12Device& device, u64 bytesPerFrame = 8ull * 1024 * 1024);
        void resetFrame(u32 frameSlot);

        [[nodiscard]] DynamicAllocation allocate(u32 frameSlot, u64 byteSize, u64 alignment = 256);

        template <typename T>
        [[nodiscard]] DynamicAllocation allocateConstant(u32 frameSlot, const T& value)
        {
            auto alloc = allocate(frameSlot, sizeof(T), 256);
            std::memcpy(alloc.cpuPtr, &value, sizeof(T));
            return alloc;
        }

        [[nodiscard]] ID3D12Resource* native() const noexcept { return m_buffer.Get(); }
        [[nodiscard]] u64 usedBytes(u32 frameSlot) const noexcept { return m_frameOffsets[frameSlot]; }
        [[nodiscard]] u64 bytesPerFrame() const noexcept { return m_bytesPerFrame; }

    private:
        ComPtr<ID3D12Resource> m_buffer;
        u8* m_mappedBase{ nullptr };
        D3D12_GPU_VIRTUAL_ADDRESS m_gpuBase{ 0 };
        u64 m_bytesPerFrame{ 0 };
        std::array<u64, kFramesInFlight> m_frameOffsets{};
    };
}
