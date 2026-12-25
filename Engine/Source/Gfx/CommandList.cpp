#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/GpuProfiler.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <cstring>
#include <iterator>

namespace acheron::gfx
{
    namespace
    {
        D3D12_COMMAND_LIST_TYPE toListType(QueueType t) noexcept
        {
            switch (t)
            {
                case QueueType::Compute: return D3D12_COMMAND_LIST_TYPE_COMPUTE;
                case QueueType::Copy:    return D3D12_COMMAND_LIST_TYPE_COPY;
                default:                 return D3D12_COMMAND_LIST_TYPE_DIRECT;
            }
        }
    }

    CommandList::CommandList(GfxDevice& device, QueueType type)
        : m_device(device), m_type(type)
    {
        m_barriers.reserve(64);
    }

    CommandList::~CommandList() = default;

    void CommandList::begin(ID3D12CommandAllocator* allocator)
    {
        if (!m_list)
        {
            checkHr(m_device.native()->CreateCommandList(0, toListType(m_type), allocator, nullptr, IID_PPV_ARGS(&m_list)),
                "CreateCommandList");
            (void)m_list.As(&m_list6);
            setDebugName(m_list.Get(), std::format("Acheron_{}List", queueName(m_type)));
        }
        else
        {
            checkHr(m_list->Reset(allocator, nullptr), "CommandList::Reset");
        }

        m_barriers.clear();
        m_computeBound  = false;
        m_pipelineValid = false;
        m_timerDepth    = 0;

        if (m_type != QueueType::Copy)
        {
            ID3D12DescriptorHeap* heaps[] = { m_device.resourceHeap().native(), m_device.samplerHeap().native() };
            m_list->SetDescriptorHeaps(2, heaps);
            m_list->SetComputeRootSignature(m_device.rootSignature());
            if (m_type == QueueType::Graphics)
            {
                m_list->SetGraphicsRootSignature(m_device.rootSignature());
            }
        }
    }

    void CommandList::close()
    {
        flushBarriers();
        checkHr(m_list->Close(), "CommandList::Close");
    }

    // ---------------------------------------------------------------------------------
    // Barriers
    // ---------------------------------------------------------------------------------
    void CommandList::barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after, u32 subresource)
    {
        if (!resource) return;
        if (before == after)
        {
            if (before == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) m_barriers.push_back(gfx::uavBarrier(resource));
            return;
        }
        m_barriers.push_back(transitionBarrier(resource, before, after, subresource));
    }

    void CommandList::transition(Buffer& buffer, D3D12_RESOURCE_STATES after)
    {
        if (buffer.desc.memory != MemoryType::GpuOnly) return;  // upload/readback heaps have fixed states
        barrier(buffer.resource.Get(), buffer.state, after);
        buffer.state = after;
    }

    void CommandList::transition(Texture& texture, D3D12_RESOURCE_STATES after)
    {
        barrier(texture.resource.Get(), texture.state, after);
        texture.state = after;
    }

    void CommandList::transition(BufferHandle h, D3D12_RESOURCE_STATES after) { transition(m_device.get(h), after); }
    void CommandList::transition(TextureHandle h, D3D12_RESOURCE_STATES after) { transition(m_device.get(h), after); }

    void CommandList::uavBarrier(ID3D12Resource* resource)
    {
        m_barriers.push_back(gfx::uavBarrier(resource));
    }

    void CommandList::aliasingBarrier(ID3D12Resource* before, ID3D12Resource* after)
    {
        m_barriers.push_back(gfx::aliasingBarrier(before, after));
    }

    void CommandList::flushBarriers()
    {
        if (m_barriers.empty()) return;
        m_list->ResourceBarrier(static_cast<UINT>(m_barriers.size()), m_barriers.data());
        m_barriers.clear();
    }

    // ---------------------------------------------------------------------------------
    // Pipelines & parameters
    // ---------------------------------------------------------------------------------
    void CommandList::setPipeline(PipelineHandle pipeline)
    {
        auto& cache = m_device.pipelines();
        setPipeline(cache.get(pipeline), cache.isCompute(pipeline));
    }

    void CommandList::setPipeline(ID3D12PipelineState* pso, bool isCompute)
    {
        m_computeBound  = isCompute;
        m_pipelineValid = (pso != nullptr);
        if (pso) m_list->SetPipelineState(pso);
    }

    void CommandList::setPushConstants(const void* data, u32 dwordCount, u32 dwordOffset)
    {
        if (dwordOffset + dwordCount > root::kPushConstantDwords)
        {
            throw EngineException("Push constants exceed 16 dwords");
        }
        if (m_computeBound) m_list->SetComputeRoot32BitConstants(root::kPushConstants, dwordCount, data, dwordOffset);
        else                m_list->SetGraphicsRoot32BitConstants(root::kPushConstants, dwordCount, data, dwordOffset);
    }

    void CommandList::setPassConstants(D3D12_GPU_VIRTUAL_ADDRESS address)
    {
        if (m_computeBound) m_list->SetComputeRootConstantBufferView(root::kPassConstants, address);
        else                m_list->SetGraphicsRootConstantBufferView(root::kPassConstants, address);
    }

    void CommandList::setViewConstants(D3D12_GPU_VIRTUAL_ADDRESS address)
    {
        // View constants are usually shared by graphics and compute work: bind both tables.
        if (m_type == QueueType::Graphics) m_list->SetGraphicsRootConstantBufferView(root::kViewConstants, address);
        m_list->SetComputeRootConstantBufferView(root::kViewConstants, address);
    }

    TransientAllocation CommandList::allocateTransient(u64 size, u64 alignment)
    {
        return m_device.allocateFrameMemory(size, alignment);
    }

    TransientAllocation CommandList::uploadTransient(const void* data, u64 size, u64 alignment)
    {
        TransientAllocation a = m_device.allocateFrameMemory(size, alignment);
        std::memcpy(a.cpu, data, static_cast<usize>(size));
        return a;
    }

    // ---------------------------------------------------------------------------------
    // Render targets
    // ---------------------------------------------------------------------------------
    void CommandList::setRenderTargets(std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> rtvs, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv)
    {
        m_list->OMSetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.empty() ? nullptr : rtvs.data(), FALSE, dsv);
    }

    void CommandList::setViewportAndScissor(u32 width, u32 height, f32 minDepth, f32 maxDepth)
    {
        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<f32>(width), static_cast<f32>(height), minDepth, maxDepth };
        const D3D12_RECT sc{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        m_list->RSSetViewports(1, &vp);
        m_list->RSSetScissorRects(1, &sc);
    }

    void CommandList::clearRenderTarget(D3D12_CPU_DESCRIPTOR_HANDLE rtv, const f32 color[4])
    {
        flushBarriers();
        m_list->ClearRenderTargetView(rtv, color, 0, nullptr);
    }

    void CommandList::clearDepthStencil(D3D12_CPU_DESCRIPTOR_HANDLE dsv, f32 depth, u8 stencil, D3D12_CLEAR_FLAGS flags)
    {
        flushBarriers();
        m_list->ClearDepthStencilView(dsv, flags, depth, stencil, 0, nullptr);
    }

    void CommandList::discard(ID3D12Resource* resource)
    {
        flushBarriers();
        m_list->DiscardResource(resource, nullptr);
    }

    // ---------------------------------------------------------------------------------
    // Drawing
    // ---------------------------------------------------------------------------------
    void CommandList::setIndexBuffer(const Buffer& buffer, DXGI_FORMAT format, u64 offset)
    {
        D3D12_INDEX_BUFFER_VIEW v{};
        v.BufferLocation = buffer.gpuAddress + offset;
        v.SizeInBytes    = static_cast<UINT>(buffer.desc.size - offset);
        v.Format         = format;
        m_list->IASetIndexBuffer(&v);
    }

    void CommandList::setPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY topology)
    {
        m_list->IASetPrimitiveTopology(topology);
    }

    void CommandList::draw(u32 vertexCount, u32 instanceCount, u32 firstVertex, u32 firstInstance)
    {
        flushBarriers();
        m_list->DrawInstanced(vertexCount, instanceCount, firstVertex, firstInstance);
    }

    void CommandList::drawIndexed(u32 indexCount, u32 instanceCount, u32 firstIndex, i32 baseVertex, u32 firstInstance)
    {
        flushBarriers();
        m_list->DrawIndexedInstanced(indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
    }

    void CommandList::dispatch(u32 x, u32 y, u32 z)
    {
        flushBarriers();
        m_list->Dispatch(x, y, z);
    }

    void CommandList::dispatchGroups(u32 countX, u32 groupSizeX, u32 countY, u32 groupSizeY)
    {
        dispatch((countX + groupSizeX - 1) / groupSizeX, (countY + groupSizeY - 1) / groupSizeY, 1);
    }

    void CommandList::dispatchMesh(u32 x, u32 y, u32 z)
    {
        if (!m_list6) throw EngineException("DispatchMesh requires ID3D12GraphicsCommandList6");
        flushBarriers();
        m_list6->DispatchMesh(x, y, z);
    }

    void CommandList::executeIndirect(ID3D12CommandSignature* signature, u32 maxCommands, const Buffer& args, u64 argsOffset,
                                      const Buffer* count, u64 countOffset)
    {
        flushBarriers();
        m_list->ExecuteIndirect(signature, maxCommands, args.resource.Get(), argsOffset,
            count ? count->resource.Get() : nullptr, countOffset);
    }

    // ---------------------------------------------------------------------------------
    // Copies
    // ---------------------------------------------------------------------------------
    void CommandList::copyBuffer(const Buffer& dst, u64 dstOffset, const Buffer& src, u64 srcOffset, u64 size)
    {
        copyBuffer(dst.resource.Get(), dstOffset, src.resource.Get(), srcOffset, size);
    }

    void CommandList::copyBuffer(ID3D12Resource* dst, u64 dstOffset, ID3D12Resource* src, u64 srcOffset, u64 size)
    {
        flushBarriers();
        m_list->CopyBufferRegion(dst, dstOffset, src, srcOffset, size);
    }

    void CommandList::copyResource(ID3D12Resource* dst, ID3D12Resource* src)
    {
        flushBarriers();
        m_list->CopyResource(dst, src);
    }

    // ---------------------------------------------------------------------------------
    // Markers (PIX-compatible unicode events) and GPU timers
    // ---------------------------------------------------------------------------------
    void CommandList::beginEvent(std::string_view name)
    {
        wchar_t buf[128];
        const usize n = (std::min)(name.size(), std::size(buf) - 1);
        for (usize i = 0; i < n; ++i) buf[i] = static_cast<wchar_t>(static_cast<unsigned char>(name[i]));
        buf[n] = L'\0';
        m_list->BeginEvent(0 /* WINPIX_EVENT_UNICODE_VERSION */, buf, static_cast<UINT>((n + 1) * sizeof(wchar_t)));
    }

    void CommandList::endEvent()
    {
        m_list->EndEvent();
    }

    u32 CommandList::beginTimer(std::string_view name)
    {
        beginEvent(name);
        const u32 id = m_device.profiler().beginScope(*this, name, m_timerDepth);
        ++m_timerDepth;
        return id;
    }

    void CommandList::endTimer(u32 scope)
    {
        if (m_timerDepth > 0) --m_timerDepth;
        m_device.profiler().endScope(*this, scope);
        endEvent();
    }

    void CommandList::setShadingRateImage(ID3D12Resource* image)
    {
        flushBarriers();
        ComPtr<ID3D12GraphicsCommandList5> list;
        if (FAILED(m_list->QueryInterface(IID_PPV_ARGS(&list)))) return;
        const D3D12_SHADING_RATE_COMBINER combiners[D3D12_RS_SET_SHADING_RATE_COMBINER_COUNT] = { D3D12_SHADING_RATE_COMBINER_PASSTHROUGH,
            image ? D3D12_SHADING_RATE_COMBINER_OVERRIDE : D3D12_SHADING_RATE_COMBINER_PASSTHROUGH };
        list->RSSetShadingRate(D3D12_SHADING_RATE_1X1, combiners);
        list->RSSetShadingRateImage(image);
    }
}
