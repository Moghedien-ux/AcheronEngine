#pragma once

#include <Acheron/Gfx/GfxCommon.h>
#include <array>
#include <atomic>
#include <mutex>
#include <vector>

namespace acheron::gfx
{
    // ---------------------------------------------------------------------------------
    // BindlessDescriptorHeap — the single shader-visible CBV/SRV/UAV (or sampler) heap.
    //
    // Layout:  [0]                          reserved null descriptor
    //          [1 .. persistentCapacity)    persistent views (textures/buffers), free-list
    //          [persistentCapacity .. end)  transient ring: one linear slice per frame in flight
    //
    // Shaders reach any descriptor directly with SM 6.6 `ResourceDescriptorHeap[index]`,
    // so there are no descriptor tables to build per draw — a draw just pushes indices.
    // ---------------------------------------------------------------------------------
    class BindlessDescriptorHeap : NonCopyable
    {
    public:
        void initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                        u32 persistentCapacity, u32 transientPerFrame, std::string_view name);

        [[nodiscard]] u32 allocate();
        void free(u32 index);

        // Contiguous transient range valid for the current frame only. Returns first index.
        [[nodiscard]] u32 allocateTransient(u32 count = 1);
        void beginFrame(u32 frameSlot);

        [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cpu(u32 index) const noexcept
        {
            return { m_cpuStart.ptr + static_cast<SIZE_T>(index) * m_increment };
        }
        [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE gpu(u32 index) const noexcept
        {
            return { m_gpuStart.ptr + static_cast<UINT64>(index) * m_increment };
        }

        [[nodiscard]] ID3D12DescriptorHeap* native() const noexcept { return m_heap.Get(); }
        [[nodiscard]] u32 persistentInUse() const noexcept { return m_persistentInUse.load(std::memory_order_relaxed); }
        [[nodiscard]] u32 persistentCapacity() const noexcept { return m_persistentCapacity; }
        [[nodiscard]] u32 increment() const noexcept { return m_increment; }

    private:
        ComPtr<ID3D12DescriptorHeap> m_heap;
        D3D12_CPU_DESCRIPTOR_HANDLE m_cpuStart{};
        D3D12_GPU_DESCRIPTOR_HANDLE m_gpuStart{};
        u32 m_increment{ 0 };
        u32 m_persistentCapacity{ 0 };
        u32 m_transientPerFrame{ 0 };
        u32 m_frameSlot{ 0 };
        std::atomic<u32> m_transientOffset{ 0 };
        std::atomic<u32> m_persistentInUse{ 0 };
        std::mutex m_mutex;
        std::vector<u32> m_freeList;
    };

    // ---------------------------------------------------------------------------------
    // CpuDescriptorHeap — non-shader-visible heap for RTVs / DSVs (and CPU-side UAVs
    // needed by ClearUnorderedAccessView*).
    // ---------------------------------------------------------------------------------
    class CpuDescriptorHeap : NonCopyable
    {
    public:
        void initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, u32 capacity, std::string_view name);

        [[nodiscard]] u32 allocate();
        void free(u32 index);

        [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cpu(u32 index) const noexcept
        {
            return { m_cpuStart.ptr + static_cast<SIZE_T>(index) * m_increment };
        }
        [[nodiscard]] u32 indexOf(D3D12_CPU_DESCRIPTOR_HANDLE h) const noexcept
        {
            if (h.ptr < m_cpuStart.ptr || m_increment == 0) return kInvalidIndex;
            return static_cast<u32>((h.ptr - m_cpuStart.ptr) / m_increment);
        }

    private:
        ComPtr<ID3D12DescriptorHeap> m_heap;
        D3D12_CPU_DESCRIPTOR_HANDLE m_cpuStart{};
        u32 m_increment{ 0 };
        u32 m_capacity{ 0 };
        std::mutex m_mutex;
        std::vector<u32> m_freeList;
    };
}
