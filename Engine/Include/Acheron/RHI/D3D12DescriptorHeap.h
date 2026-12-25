#pragma once

#include <Acheron/RHI/D3D12Common.h>
#include <mutex>
#include <vector>

namespace acheron::rhi
{
    struct DescriptorHandle
    {
        D3D12_CPU_DESCRIPTOR_HANDLE cpu{ 0 };
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{ 0 };
        u32 index{ kInvalidIndex };

        [[nodiscard]] bool isValid() const noexcept { return index != kInvalidIndex; }
    };

    class DescriptorHeap final : NonCopyable
    {
    public:
        DescriptorHeap() = default;
        ~DescriptorHeap() = default;

        void initialize(
            ID3D12Device* device,
            D3D12_DESCRIPTOR_HEAP_TYPE type,
            u32 capacity,
            bool shaderVisible,
            u32 reservedPrefixCount = 0,
            std::wstring_view debugName = L"DescriptorHeap");

        // Allocate from the dynamic free-list range [reservedPrefixCount .. capacity)
        [[nodiscard]] DescriptorHandle allocate();
        void free(u32 index);
        void free(const DescriptorHandle& handle);

        // Access a fixed slot (e.g., inside the reserved bindless texture table [0 .. reservedPrefixCount))
        [[nodiscard]] DescriptorHandle handleAt(u32 index) const noexcept;
        [[nodiscard]] u32 indexFromCpu(D3D12_CPU_DESCRIPTOR_HANDLE cpu) const noexcept;

        [[nodiscard]] ID3D12DescriptorHeap* native() const noexcept { return m_heap.Get(); }
        [[nodiscard]] u32 descriptorSize() const noexcept { return m_descriptorSize; }
        [[nodiscard]] u32 capacity() const noexcept { return m_capacity; }
        [[nodiscard]] u32 reservedPrefix() const noexcept { return m_reservedPrefix; }
        [[nodiscard]] bool isShaderVisible() const noexcept { return m_shaderVisible; }

    private:
        ComPtr<ID3D12DescriptorHeap> m_heap;
        D3D12_DESCRIPTOR_HEAP_TYPE m_type{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV };
        D3D12_CPU_DESCRIPTOR_HANDLE m_cpuStart{ 0 };
        D3D12_GPU_DESCRIPTOR_HANDLE m_gpuStart{ 0 };
        u32 m_descriptorSize{ 0 };
        u32 m_capacity{ 0 };
        u32 m_reservedPrefix{ 0 };
        bool m_shaderVisible{ false };

        mutable std::mutex m_mutex;
        std::vector<u32> m_freeList;
    };
}
