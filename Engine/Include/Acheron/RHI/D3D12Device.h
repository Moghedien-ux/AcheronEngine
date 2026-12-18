#pragma once

#include <Acheron/RHI/D3D12Common.h>
#include <Acheron/RHI/D3D12DescriptorHeap.h>
#include <functional>
#include <mutex>
#include <string>

namespace acheron::rhi
{
    struct DeviceDesc
    {
        bool enableDebugLayer{ false };
        bool enableGpuValidation{ false };
    };

    struct AdapterInfo
    {
        std::string name;
        u64 dedicatedVramMB{ 0 };
        u64 sharedMemMB{ 0 };
        bool supportsTearing{ false };
        bool supportsRaytracing{ false };
        bool supportsInlineRaytracing{ false };
        bool supportsMeshShaders{ false };
        bool supportsVrsTier2{ false };
        bool supportsAsyncCompute{ false };
        bool supportsAtomic64{ false };
        u32  vrsTileSize{ 16 };
        std::string maxShaderModel;
    };

    class D3D12Device final : NonCopyable
    {
    public:
        static constexpr u32 kBindlessTextureCapacity = 256;
        static constexpr u32 kTotalSrvHeapCapacity    = 2048;
        static constexpr u32 kRtvHeapCapacity         = 256;
        static constexpr u32 kDsvHeapCapacity         = 64;

        explicit D3D12Device(const DeviceDesc& desc);
        ~D3D12Device();

        void waitForGpuIdle();

        // Execute a synchronous GPU upload / initialization command batch immediately
        void executeImmediate(const std::function<void(ID3D12GraphicsCommandList*)>& recordFn);

        // Drain D3D12 InfoQueue messages into Logger and return error count
        u32 pollDebugMessages();

        // Allocate a slot in the contiguous [0..kBindlessTextureCapacity) bindless texture table
        [[nodiscard]] u32 allocateBindlessTextureSlot();
        void freeBindlessTextureSlot(u32 slot);

        [[nodiscard]] IDXGIFactory6* factory() const noexcept { return m_factory.Get(); }
        [[nodiscard]] IDXGIAdapter4* adapter() const noexcept { return m_adapter.Get(); }
        [[nodiscard]] ID3D12Device* device() const noexcept { return m_device.Get(); }
        [[nodiscard]] ID3D12Device5* device5() const noexcept { return m_device5.Get(); }
        [[nodiscard]] ID3D12CommandQueue* graphicsQueue() const noexcept { return m_graphicsQueue.Get(); }
        [[nodiscard]] ID3D12CommandQueue* computeQueue() const noexcept { return m_computeQueue.Get(); }

        [[nodiscard]] DescriptorHeap& rtvHeap() noexcept { return m_rtvHeap; }
        [[nodiscard]] DescriptorHeap& dsvHeap() noexcept { return m_dsvHeap; }
        [[nodiscard]] DescriptorHeap& srvHeap() noexcept { return m_srvHeap; }

        [[nodiscard]] const AdapterInfo& adapterInfo() const noexcept { return m_adapterInfo; }
        [[nodiscard]] u64 gpuTimestampFrequency() const noexcept { return m_timestampFreq; }
        [[nodiscard]] u64 computeTimestampFrequency() const noexcept { return m_computeTimestampFreq; }
        [[nodiscard]] bool debugLayerEnabled() const noexcept { return m_debugLayerEnabled; }
        [[nodiscard]] u32 totalValidationErrors() const noexcept { return m_validationErrors; }

    private:
        void populateNullBindlessDescriptors();

        ComPtr<IDXGIFactory6> m_factory;
        ComPtr<IDXGIAdapter4> m_adapter;
        ComPtr<ID3D12Device> m_device;
        ComPtr<ID3D12Device5> m_device5;
        ComPtr<ID3D12InfoQueue> m_infoQueue;
        ComPtr<ID3D12CommandQueue> m_graphicsQueue;
        ComPtr<ID3D12CommandQueue> m_computeQueue;

        // Immediate execution context (static uploads, mip copies, screenshots)
        ComPtr<ID3D12CommandAllocator> m_uploadAllocator;
        ComPtr<ID3D12GraphicsCommandList> m_uploadCmdList;
        ComPtr<ID3D12Fence> m_uploadFence;
        HANDLE m_uploadFenceEvent{ nullptr };
        u64 m_uploadFenceValue{ 0 };
        std::mutex m_uploadMutex;

        // Global wait-idle fence
        ComPtr<ID3D12Fence> m_idleFence;
        HANDLE m_idleFenceEvent{ nullptr };
        u64 m_idleFenceValue{ 0 };

        DescriptorHeap m_rtvHeap;
        DescriptorHeap m_dsvHeap;
        DescriptorHeap m_srvHeap;

        std::mutex m_bindlessMutex;
        std::vector<u32> m_freeBindlessSlots;

        AdapterInfo m_adapterInfo{};
        u64 m_timestampFreq{ 1 };
        u64 m_computeTimestampFreq{ 1 };
        bool m_debugLayerEnabled{ false };
        u32 m_validationErrors{ 0 };
    };
}
