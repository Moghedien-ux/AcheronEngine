#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/GpuProfiler.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <chrono>
#include <sstream>

namespace acheron::gfx
{
    namespace
    {
        constexpr u64 kEvictAfterFrames = 120;
        constexpr u64 kMinTransientHeap = 16ull << 20;

        bool isWriteAccess(RGAccess a) noexcept
        {
            return a == RGAccess::UnorderedAccess || a == RGAccess::RenderTarget ||
                   a == RGAccess::DepthWrite || a == RGAccess::CopyDest;
        }

        u32 queueIndex(QueueType q) noexcept { return q == QueueType::Compute ? 1u : 0u; }

        u64 hashResourceDesc(const D3D12_RESOURCE_DESC& d) noexcept
        {
            u64 h = hashCombine(static_cast<u64>(d.Dimension), d.Width);
            h = hashCombine(h, d.Height);
            h = hashCombine(h, d.DepthOrArraySize);
            h = hashCombine(h, d.MipLevels);
            h = hashCombine(h, static_cast<u64>(d.Format));
            h = hashCombine(h, d.SampleDesc.Count);
            h = hashCombine(h, static_cast<u64>(d.Layout));
            h = hashCombine(h, static_cast<u64>(d.Flags));
            return h;
        }

        // Does `current` already allow an access that needs `required`?
        bool stateSatisfies(D3D12_RESOURCE_STATES current, D3D12_RESOURCE_STATES required) noexcept
        {
            if (current == required) return true;
            if (required == D3D12_RESOURCE_STATE_COMMON || current == D3D12_RESOURCE_STATE_COMMON) return false;
            const u32 c = static_cast<u32>(current), r = static_cast<u32>(required);
            return isReadOnlyState(current) && isReadOnlyState(required) && (c & r) == r;
        }
    }

    // =================================================================================
    // Builder
    // =================================================================================
    RGTexture RGBuilder::createTexture(std::string_view name, const RGTextureDesc& desc)
    {
        RenderGraph::Node n{};
        n.name      = std::string(name);
        n.isTexture = true;
        n.tdesc     = desc;
        if (n.tdesc.mipLevels == 0)
        {
            n.tdesc.mipLevels = TextureDesc::fullMipCount(desc.width, desc.height,
                desc.dimension == TextureDimension::Texture3D ? desc.depthOrArraySize : 1);
        }
        return { m_graph.addNode(std::move(n)) };
    }

    RGBuffer RGBuilder::createBuffer(std::string_view name, const RGBufferDesc& desc)
    {
        RenderGraph::Node n{};
        n.name      = std::string(name);
        n.isTexture = false;
        n.bdesc     = desc;
        n.bdesc.size = alignUp((std::max)(desc.size, u64{ 4 }), 4);
        return { m_graph.addNode(std::move(n)) };
    }

    RGTexture RGBuilder::read(RGTexture t, RGAccess a)
    {
        if (!t.isValid()) throw EngineException("RGBuilder::read: invalid texture");
        m_graph.m_passes[m_pass].accesses.push_back({ t.node, a, isWriteAccess(a) });
        return t;
    }

    RGTexture RGBuilder::write(RGTexture t, RGAccess a)
    {
        if (!t.isValid()) throw EngineException("RGBuilder::write: invalid texture");
        m_graph.m_passes[m_pass].accesses.push_back({ t.node, a, true });
        return t;
    }

    RGBuffer RGBuilder::read(RGBuffer b, RGAccess a)
    {
        if (!b.isValid()) throw EngineException("RGBuilder::read: invalid buffer");
        m_graph.m_passes[m_pass].accesses.push_back({ b.node, a, isWriteAccess(a) });
        return b;
    }

    RGBuffer RGBuilder::write(RGBuffer b, RGAccess a)
    {
        if (!b.isValid()) throw EngineException("RGBuilder::write: invalid buffer");
        m_graph.m_passes[m_pass].accesses.push_back({ b.node, a, true });
        return b;
    }

    void RGBuilder::sideEffect()
    {
        m_graph.m_passes[m_pass].sideEffect = true;
    }

    void RGBuilder::computePass()
    {
        m_graph.m_passes[m_pass].computeOnly = true;
    }

    // =================================================================================
    // Context
    // =================================================================================
    Texture& RGContext::texture(RGTexture t) const { return *m_graph.m_nodes[t.node].texture; }
    Buffer& RGContext::buffer(RGBuffer b) const { return *m_graph.m_nodes[b.node].buffer; }
    u32 RGContext::srv(RGTexture t) const { return texture(t).srv; }
    u32 RGContext::srv(RGTexture t, u32 mip) const { return texture(t).srvMip(mip); }
    u32 RGContext::uav(RGTexture t, u32 mip) const { return texture(t).uav(mip); }
    u32 RGContext::srv(RGBuffer b) const { return buffer(b).srv; }
    u32 RGContext::uav(RGBuffer b) const { return buffer(b).uav; }
    D3D12_CPU_DESCRIPTOR_HANDLE RGContext::rtv(RGTexture t, u32 mip) const { return texture(t).rtvs.at(mip); }
    D3D12_CPU_DESCRIPTOR_HANDLE RGContext::dsv(RGTexture t, bool readOnly) const
    {
        const Texture& tex = texture(t);
        return readOnly ? tex.dsvReadOnly : tex.dsv;
    }
    Extent2u RGContext::extent(RGTexture t, u32 mip) const
    {
        const TextureDesc& d = texture(t).desc;
        return { (std::max)(d.width >> mip, 1u), (std::max)(d.height >> mip, 1u) };
    }
    GfxDevice& RGContext::device() const noexcept { return m_graph.m_device; }

    // =================================================================================
    // Graph
    // =================================================================================
    RenderGraph::RenderGraph(GfxDevice& device)
        : m_device(device)
    {
        m_heaps.resize(GpuMemoryAllocator::kCategoryCount);
    }

    RenderGraph::~RenderGraph()
    {
        for (auto& [k, e] : m_textureCache) m_device.deferReleaseTexture(std::move(e->texture));
        for (auto& [k, e] : m_bufferCache) m_device.deferReleaseBuffer(std::move(e->buffer));
        for (auto& h : m_heaps)
        {
            if (h.heap) m_device.deferRelease(ComPtr<IUnknown>(h.heap));
        }
    }

    void RenderGraph::reset()
    {
        m_passes.clear();
        m_nodes.clear();
        m_batches.clear();
        m_order.clear();
    }

    u32 RenderGraph::beginPass(std::string_view name, RGQueue queue)
    {
        Pass p{};
        p.name  = std::string(name);
        p.queue = queue;
        m_passes.push_back(std::move(p));
        return static_cast<u32>(m_passes.size() - 1);
    }

    u32 RenderGraph::addNode(Node&& n)
    {
        m_nodes.push_back(std::move(n));
        return static_cast<u32>(m_nodes.size() - 1);
    }

    RGTexture RenderGraph::importTexture(TextureHandle texture, std::optional<D3D12_RESOURCE_STATES> finalState)
    {
        Texture& t = m_device.get(texture);
        Node n{};
        n.name            = t.desc.name;
        n.isTexture       = true;
        n.imported        = true;
        n.importedTexture = texture;
        n.finalState      = finalState;
        n.tdesc.dimension = t.desc.dimension;
        n.tdesc.width     = t.desc.width;
        n.tdesc.height    = t.desc.height;
        n.tdesc.depthOrArraySize = t.desc.depthOrArraySize;
        n.tdesc.mipLevels = t.desc.mipLevels;
        n.tdesc.format    = t.desc.format;
        return { addNode(std::move(n)) };
    }

    RGBuffer RenderGraph::importBuffer(BufferHandle buffer, std::optional<D3D12_RESOURCE_STATES> finalState)
    {
        Buffer& b = m_device.get(buffer);
        Node n{};
        n.name           = b.desc.name;
        n.isTexture      = false;
        n.imported       = true;
        n.importedBuffer = buffer;
        n.finalState     = finalState;
        n.bdesc.size     = b.desc.size;
        n.bdesc.stride   = b.desc.stride;
        return { addNode(std::move(n)) };
    }

    ID3D12Resource* RenderGraph::nativeOf(const Node& n) const
    {
        return n.isTexture ? n.texture->resource.Get() : n.buffer->resource.Get();
    }

    D3D12_RESOURCE_STATES& RenderGraph::stateOf(Node& n) const
    {
        return n.isTexture ? n.texture->state : n.buffer->state;
    }

    D3D12_RESOURCE_STATES RenderGraph::stateFor(RGAccess a, QueueType q, bool computeOnly) const
    {
        constexpr auto kAllShader = static_cast<D3D12_RESOURCE_STATES>(
            static_cast<u32>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) | static_cast<u32>(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
        switch (a)
        {
            case RGAccess::ShaderRead:
                return (q == QueueType::Graphics && !computeOnly) ? kAllShader : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            case RGAccess::UnorderedAccess: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            case RGAccess::RenderTarget:    return D3D12_RESOURCE_STATE_RENDER_TARGET;
            case RGAccess::DepthWrite:      return D3D12_RESOURCE_STATE_DEPTH_WRITE;
            case RGAccess::DepthRead:
                return static_cast<D3D12_RESOURCE_STATES>(static_cast<u32>(D3D12_RESOURCE_STATE_DEPTH_READ) | static_cast<u32>(kAllShader));
            case RGAccess::CopySource:       return D3D12_RESOURCE_STATE_COPY_SOURCE;
            case RGAccess::CopyDest:         return D3D12_RESOURCE_STATE_COPY_DEST;
            case RGAccess::IndirectArgs:          return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
            case RGAccess::IndexBuffer:           return D3D12_RESOURCE_STATE_INDEX_BUFFER;
            case RGAccess::VertexOrConstant:      return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
            case RGAccess::AccelerationStructure: return D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
            case RGAccess::ShadingRate:           return D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
        }
        return D3D12_RESOURCE_STATE_COMMON;
    }

    void RenderGraph::addWait(u32 batch, u32 onBatch, u32 node)
    {
        if (batch == onBatch || m_batches[batch].queue == m_batches[onBatch].queue) return;
        auto& w = m_batches[batch].waits;
        if (std::find(w.begin(), w.end(), onBatch) == w.end())
        {
            w.push_back(onBatch);
            m_batches[batch].waitNodes.push_back(node);
        }
    }

    // =================================================================================
    // Compile
    // =================================================================================
    void RenderGraph::cullPasses()
    {
        // Walk backwards: a pass lives if it has side effects or writes something a live
        // pass (or the outside world, via imports) needs.
        std::vector<bool> needed(m_nodes.size(), false);
        for (u32 i = 0; i < m_nodes.size(); ++i) needed[i] = m_nodes[i].imported;

        for (i32 i = static_cast<i32>(m_passes.size()) - 1; i >= 0; --i)
        {
            Pass& p = m_passes[static_cast<u32>(i)];
            bool alive = p.sideEffect;
            for (const Access& a : p.accesses)
            {
                if (a.write && needed[a.node]) { alive = true; break; }
            }
            p.alive = alive;
            if (alive)
            {
                for (const Access& a : p.accesses) needed[a.node] = true;
            }
        }

        m_order.clear();
        for (u32 i = 0; i < m_passes.size(); ++i)
        {
            if (m_passes[i].alive) m_order.push_back(i);
        }
        m_stats.declaredPasses = static_cast<u32>(m_passes.size());
        m_stats.culledPasses   = static_cast<u32>(m_passes.size() - m_order.size());
    }

    void RenderGraph::computeLifetimes()
    {
        m_stats.asyncComputePasses = 0;
        for (u32 pos = 0; pos < m_order.size(); ++pos)
        {
            Pass& p = m_passes[m_order[pos]];
            if (!m_asyncCompute) p.queue = RGQueue::Graphics;
            const bool async = p.queue == RGQueue::AsyncCompute;
            if (async) ++m_stats.asyncComputePasses;

            for (const Access& a : p.accesses)
            {
                Node& n = m_nodes[a.node];
                n.touched   = true;
                n.firstPass = (std::min)(n.firstPass, pos);
                n.lastPass  = (std::max)(n.lastPass, pos);
                n.usedByAsync |= async;

                if (n.isTexture)
                {
                    switch (a.access)
                    {
                        case RGAccess::ShaderRead:      n.textureUsage |= TextureUsage::ShaderResource; break;
                        case RGAccess::UnorderedAccess: n.textureUsage |= TextureUsage::UnorderedAccess; break;
                        case RGAccess::RenderTarget:    n.textureUsage |= TextureUsage::RenderTarget; break;
                        case RGAccess::DepthWrite:      n.textureUsage |= TextureUsage::DepthStencil; break;
                        case RGAccess::DepthRead:       n.textureUsage |= TextureUsage::DepthStencil | TextureUsage::ShaderResource; break;
                        default: break;
                    }
                }
                else
                {
                    switch (a.access)
                    {
                        case RGAccess::ShaderRead:       n.bufferUsage |= BufferUsage::ShaderResource; break;
                        case RGAccess::UnorderedAccess:  n.bufferUsage |= BufferUsage::UnorderedAccess; break;
                        case RGAccess::IndirectArgs:     n.bufferUsage |= BufferUsage::IndirectArgs; break;
                        case RGAccess::IndexBuffer:           n.bufferUsage |= BufferUsage::Index; break;
                        case RGAccess::VertexOrConstant:      n.bufferUsage |= BufferUsage::Vertex; break;
                        case RGAccess::AccelerationStructure: n.bufferUsage |= BufferUsage::AccelerationStructure; break;
                        default: break;
                    }
                }
            }
        }

        // Resources touched by async compute overlap in time with graphics work, so they are
        // excluded from aliasing by giving them a whole-frame lifetime.
        for (Node& n : m_nodes)
        {
            if (n.touched && n.usedByAsync && !n.imported)
            {
                n.firstPass = 0;
                n.lastPass  = static_cast<u32>(m_order.empty() ? 0 : m_order.size() - 1);
            }
        }
    }

    void RenderGraph::evictCategory(u32 category)
    {
        for (auto it = m_textureCache.begin(); it != m_textureCache.end();)
        {
            if (it->second->category == category)
            {
                m_device.deferReleaseTexture(std::move(it->second->texture));
                it = m_textureCache.erase(it);
            }
            else ++it;
        }
        for (auto it = m_bufferCache.begin(); it != m_bufferCache.end();)
        {
            if (it->second->category == category)
            {
                m_device.deferReleaseBuffer(std::move(it->second->buffer));
                it = m_bufferCache.erase(it);
            }
            else ++it;
        }
    }

    void RenderGraph::allocateTransients()
    {
        GpuMemoryAllocator& mem = m_device.memory();
        ID3D12Device* dev = m_device.native();

        m_stats.transientResources      = 0;
        m_stats.transientBytesRequested = 0;
        m_stats.transientBytesAllocated = 0;

        // 1) Size every transient resource.
        std::vector<D3D12_RESOURCE_DESC> descs(m_nodes.size());
        std::vector<D3D12_CLEAR_VALUE> clears(m_nodes.size());
        std::vector<u8> hasClear(m_nodes.size(), 0);
        std::vector<TextureDesc> texDescs(m_nodes.size());
        std::vector<BufferDesc> bufDescs(m_nodes.size());
        std::vector<std::vector<u32>> byCategory(GpuMemoryAllocator::kCategoryCount);

        for (u32 i = 0; i < m_nodes.size(); ++i)
        {
            Node& n = m_nodes[i];
            if (n.imported)
            {
                if (n.isTexture) n.texture = &m_device.get(n.importedTexture);
                else             n.buffer  = &m_device.get(n.importedBuffer);
                continue;
            }
            if (!n.touched) continue;

            if (n.isTexture)
            {
                TextureDesc& td = texDescs[i];
                td.dimension        = n.tdesc.dimension;
                td.width            = n.tdesc.width;
                td.height           = n.tdesc.height;
                td.depthOrArraySize = n.tdesc.depthOrArraySize;
                td.mipLevels        = n.tdesc.mipLevels;
                td.format           = n.tdesc.format;
                td.sampleCount      = n.tdesc.sampleCount;
                td.clearColor       = n.tdesc.clearColor;
                td.clearDepth       = n.tdesc.clearDepth;
                td.usage            = n.textureUsage == TextureUsage::None ? TextureUsage::ShaderResource : n.textureUsage;
                td.name             = n.name;
                bool clear = false;
                descs[i]    = describeTexture(td, clears[i], clear);
                hasClear[i] = clear ? 1 : 0;
            }
            else
            {
                BufferDesc& bd = bufDescs[i];
                bd.size   = n.bdesc.size;
                bd.stride = n.bdesc.stride;
                bd.usage  = n.bufferUsage;
                bd.name   = n.name;
                descs[i]  = describeBuffer(bd);
            }

            const u64 dk = hashResourceDesc(descs[i]);
            auto it = m_allocInfoCache.find(dk);
            if (it == m_allocInfoCache.end())
            {
                it = m_allocInfoCache.emplace(dk, dev->GetResourceAllocationInfo(0, 1, &descs[i])).first;
            }
            n.allocSize    = it->second.SizeInBytes;
            n.allocAlign   = (std::max)(static_cast<u64>(it->second.Alignment), static_cast<u64>(D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT));
            n.heapCategory = mem.categoryFor(descs[i]);
            byCategory[n.heapCategory].push_back(i);
            m_stats.transientBytesRequested += n.allocSize;
            ++m_stats.transientResources;
        }

        // 2) Memory aliasing: greedy interval packing (largest first). Two resources may share
        //    bytes only if their pass lifetimes don't overlap.
        for (u32 c = 0; c < byCategory.size(); ++c)
        {
            auto& list = byCategory[c];
            if (list.empty()) continue;
            std::sort(list.begin(), list.end(), [&](u32 a, u32 b) { return m_nodes[a].allocSize > m_nodes[b].allocSize; });

            std::vector<u32> placed;
            u64 heapSize = 0;
            for (u32 idx : list)
            {
                Node& n = m_nodes[idx];
                std::vector<std::pair<u64, u64>> busy;  // [start, end) of lifetime-overlapping placements
                for (u32 o : placed)
                {
                    const Node& m = m_nodes[o];
                    const bool overlap = n.firstPass <= m.lastPass && m.firstPass <= n.lastPass;
                    if (overlap) busy.emplace_back(m.heapOffset, m.heapOffset + m.allocSize);
                }
                std::sort(busy.begin(), busy.end());
                u64 offset = 0;
                for (const auto& [start, end] : busy)
                {
                    if (alignUp(offset, n.allocAlign) + n.allocSize <= start) break;
                    offset = (std::max)(offset, end);
                }
                n.heapOffset = alignUp(offset, n.allocAlign);
                heapSize = (std::max)(heapSize, n.heapOffset + n.allocSize);
                placed.push_back(idx);
            }

            for (u32 a : list)
            {
                for (u32 b : list)
                {
                    if (a == b) continue;
                    const Node& x = m_nodes[a];
                    const Node& y = m_nodes[b];
                    if (x.heapOffset < y.heapOffset + y.allocSize && y.heapOffset < x.heapOffset + x.allocSize)
                    {
                        m_nodes[a].aliased = true;
                        break;
                    }
                }
            }

            // 3) Grow the category heap if needed (old heap + its resources retire safely).
            TransientHeap& heap = m_heaps[c];
            // T15.5: a heap that was needed for a larger picture is given back, sooner when memory is short.
            const u64 fitSize = alignUp((std::max)(heapSize + heapSize / 4, kMinTransientHeap), 64ull * 1024ull);
            if (!heap.heap || fitSize > heap.size - heap.size / 4) heap.fitsSince = m_frame;
            const bool shrink = heap.heap && m_frame > heap.fitsSince + (m_device.vram().pressure() > 0 ? 30u : 600u);
            if (heapSize > heap.size || shrink)
            {
                if (heap.heap)
                {
                    evictCategory(c);
                    m_device.deferRelease(ComPtr<IUnknown>(heap.heap));
                    heap.heap.Reset();
                }
                D3D12_HEAP_DESC hd{};
                hd.SizeInBytes = fitSize;
                hd.Properties  = heapProperties(D3D12_HEAP_TYPE_DEFAULT);
                hd.Alignment   = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
                hd.Flags       = mem.heapFlagsFor(static_cast<GpuMemoryAllocator::Category>(c));
                checkHr(dev->CreateHeap(&hd, IID_PPV_ARGS(&heap.heap)), "CreateHeap(RenderGraphTransient)");
                setDebugName(heap.heap.Get(), std::format("Acheron_RGTransientHeap_{}", c));
                heap.size = hd.SizeInBytes;
                ++heap.generation;
                {
                    u64 total = 0;
                    for (const TransientHeap& h : m_heaps) total += h.size;
                    mem.reportExternal("Render targets of the frame", total);
                }
                heap.fitsSince = m_frame;
                GFX_LOG_INFO("Render graph transient heap {} {} to {} MiB.", c, shrink ? "reduced" : "grown", heap.size >> 20);
            }
            m_stats.transientBytesAllocated += heapSize;
        }

        // 4) Bind each logical resource to a cached placed resource (created on first sight).
        for (u32 i = 0; i < m_nodes.size(); ++i)
        {
            Node& n = m_nodes[i];
            if (n.imported || !n.touched) continue;
            const TransientHeap& heap = m_heaps[n.heapCategory];

            u64 key = hashCombine(hashResourceDesc(descs[i]), n.heapOffset);
            key = hashCombine(key, (static_cast<u64>(n.heapCategory) << 32) | heap.generation);
            key = hashCombine(key, n.isTexture ? static_cast<u64>(n.textureUsage) : (static_cast<u64>(n.bufferUsage) << 8) | n.bdesc.stride);

            if (n.isTexture)
            {
                auto it = m_textureCache.find(key);
                if (it == m_textureCache.end())
                {
                    auto entry = std::make_unique<CachedTexture>();
                    entry->category = n.heapCategory;
                    Texture& t = entry->texture;
                    t.desc = texDescs[i];
                    checkHr(dev->CreatePlacedResource(heap.heap.Get(), n.heapOffset, &descs[i], D3D12_RESOURCE_STATE_COMMON,
                        hasClear[i] ? &clears[i] : nullptr, IID_PPV_ARGS(&t.resource)), "CreatePlacedResource(RG texture)");
                    setDebugName(t.resource.Get(), std::format("RG_{}", n.name));
                    t.state = D3D12_RESOURCE_STATE_COMMON;
                    m_device.createViews(t);
                    it = m_textureCache.emplace(key, std::move(entry)).first;
                    n.aliased = true;  // brand-new placed memory: initialise (discard) on first use
                }
                it->second->lastUsedFrame = m_frame;
                n.texture = &it->second->texture;
            }
            else
            {
                auto it = m_bufferCache.find(key);
                if (it == m_bufferCache.end())
                {
                    auto entry = std::make_unique<CachedBuffer>();
                    entry->category = n.heapCategory;
                    Buffer& b = entry->buffer;
                    b.desc = bufDescs[i];
                    const D3D12_RESOURCE_STATES initState = any(b.desc.usage & BufferUsage::AccelerationStructure)
                        ? D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE
                        : D3D12_RESOURCE_STATE_COMMON;
                    checkHr(dev->CreatePlacedResource(heap.heap.Get(), n.heapOffset, &descs[i], initState,
                        nullptr, IID_PPV_ARGS(&b.resource)), "CreatePlacedResource(RG buffer)");
                    setDebugName(b.resource.Get(), std::format("RG_{}", n.name));
                    b.state      = initState;
                    b.gpuAddress = b.resource->GetGPUVirtualAddress();
                    m_device.createViews(b);
                    it = m_bufferCache.emplace(key, std::move(entry)).first;
                    n.aliased = true;
                }
                it->second->lastUsedFrame = m_frame;
                n.buffer = &it->second->buffer;
            }
        }
    }

    void RenderGraph::buildBatches()
    {
        m_batches.clear();
        bool anyAsync = false;
        for (u32 pi : m_order) anyAsync |= (m_passes[pi].queue == RGQueue::AsyncCompute);

        // With async compute we bracket the frame by graphics batches: the prologue is the
        // fork point every compute batch can wait on, the epilogue joins compute back.
        if (anyAsync) m_batches.push_back(Batch{ QueueType::Graphics });

        // Fence waits happen at batch boundaries, so a graphics pass that consumes async results
        // starts a new graphics batch: the passes before it then run concurrently with the async
        // work instead of waiting for it. Dependencies here are the write hazards (read after an
        // async write, write after an async access); waits caused by state transitions are still
        // added later by computeBarriers, at the start of whichever batch the pass lands in.
        std::vector<i32> asyncWrite, asyncAccess;  // per node: latest compute batch that wrote / touched it
        if (anyAsync)
        {
            asyncWrite.assign(m_nodes.size(), -1);
            asyncAccess.assign(m_nodes.size(), -1);
        }
        std::vector<i32> deps;  // compute batches the current graphics batch already waits for
        auto asyncDep = [&](const Access& a) { return a.write ? asyncAccess[a.node] : asyncWrite[a.node]; };

        for (u32 pi : m_order)
        {
            Pass& p = m_passes[pi];
            const QueueType q = p.queue == RGQueue::AsyncCompute ? QueueType::Compute : QueueType::Graphics;
            bool split = m_batches.empty() || m_batches.back().queue != q;
            if (!split && q == QueueType::Compute)
            {
                // A compute pass that does not consume the current compute batch starts its own,
                // so graphics consumers of the earlier batch get its fence without waiting for this one.
                const i32 cur = static_cast<i32>(m_batches.size() - 1);
                split = std::none_of(p.accesses.begin(), p.accesses.end(), [&](const Access& a) {
                    return asyncWrite[a.node] == cur || (a.write && asyncAccess[a.node] == cur);
                });
            }
            else if (!split && anyAsync && q == QueueType::Graphics && !m_batches.back().passes.empty())
            {
                for (const Access& a : p.accesses)
                {
                    const i32 c = asyncDep(a);
                    if (c >= 0 && std::find(deps.begin(), deps.end(), c) == deps.end())
                    {
                        split = true;
                        break;
                    }
                }
            }
            if (split)
            {
                m_batches.push_back(Batch{ q });
                deps.clear();
            }
            const i32 bi = static_cast<i32>(m_batches.size() - 1);
            m_batches.back().passes.push_back(pi);
            p.batch = static_cast<u32>(bi);
            if (!anyAsync) continue;
            for (const Access& a : p.accesses)
            {
                if (q == QueueType::Compute)
                {
                    asyncAccess[a.node] = bi;
                    if (a.write) asyncWrite[a.node] = bi;
                }
                else if (const i32 c = asyncDep(a); c >= 0 && std::find(deps.begin(), deps.end(), c) == deps.end())
                {
                    deps.push_back(c);
                }
            }
        }

        if (anyAsync)
        {
            u32 firstCompute = kInvalidIndex, lastCompute = kInvalidIndex;
            for (u32 b = 0; b < m_batches.size(); ++b)
            {
                if (m_batches[b].queue != QueueType::Compute) continue;
                if (firstCompute == kInvalidIndex) firstCompute = b;
                lastCompute = b;
            }
            m_batches.push_back(Batch{ QueueType::Graphics });
            addWait(static_cast<u32>(m_batches.size() - 1), lastCompute);
            // The first compute batch must start after this frame's graphics work began, which
            // orders it after the previous frame's use of the shared transient heaps.
            addWait(firstCompute, 0);
        }
        if (m_batches.empty()) m_batches.push_back(Batch{ QueueType::Graphics });
        m_stats.batches = static_cast<u32>(m_batches.size());
    }

    void RenderGraph::computeBarriers()
    {
        m_stats.barriers = 0;
        for (u32 pi : m_order)
        {
            Pass& p = m_passes[pi];
            p.barriers.clear();
            p.discards.clear();
            const u32 b = p.batch;
            const QueueType q = m_batches[b].queue;
            const u32 qi = queueIndex(q);
            const u32 oi = 1 - qi;

            // Merge multiple declarations of the same resource inside one pass.
            struct Merged { u32 node; D3D12_RESOURCE_STATES state; bool write; };
            std::vector<Merged> merged;
            for (const Access& a : p.accesses)
            {
                const Node& n = m_nodes[a.node];
                const D3D12_RESOURCE_STATES s = stateFor(a.access, q, p.computeOnly);
                auto it = std::find_if(merged.begin(), merged.end(), [&](const Merged& m) { return m.node == a.node; });
                if (it == merged.end())
                {
                    merged.push_back({ a.node, s, a.write });
                }
                else if (a.write || it->write)
                {
                    if (it->write && a.write && it->state != s)
                    {
                        throw EngineException(std::format("Pass '{}' writes '{}' with two different states", p.name, n.name));
                    }
                    if (a.write) it->state = s;
                    it->write = true;
                }
                else
                {
                    it->state = static_cast<D3D12_RESOURCE_STATES>(static_cast<u32>(it->state) | static_cast<u32>(s));
                }
            }

            for (const Merged& m : merged)
            {
                Node& n = m_nodes[m.node];
                const auto noteAccess = [&] {
                    n.lastBatch[qi] = static_cast<i32>(b);
                    n.lastWrite[qi] = m.write;
                    if (m.write) n.lastWriteBatch[qi] = static_cast<i32>(b);
                };
                if (!n.isTexture && n.buffer->desc.memory != MemoryType::GpuOnly)
                {
                    noteAccess();
                    continue;  // upload/readback heaps have a fixed state
                }

                ID3D12Resource* res = nativeOf(n);
                D3D12_RESOURCE_STATES& cur = stateOf(n);
                const bool firstUse = !n.imported && n.lastBatch[0] < 0 && n.lastBatch[1] < 0;
                const bool transition = !stateSatisfies(cur, m.state) || (q == QueueType::Compute && !isComputeQueueCompatible(cur));

                // Cross-queue hazards. Writing or changing the state waits for the other queue's
                // last use; reading waits for its last write or transition (tracked separately, so
                // a same-queue read in between cannot hide an earlier write).
                if (m.write || transition)
                {
                    if (n.lastBatch[oi] >= 0) addWait(b, static_cast<u32>(n.lastBatch[oi]), m.node);
                }
                else if (n.lastWriteBatch[oi] >= 0)
                {
                    addWait(b, static_cast<u32>(n.lastWriteBatch[oi]), m.node);
                }

                if (firstUse && n.aliased)
                {
                    p.barriers.push_back(aliasingBarrier(nullptr, res));
                }

                if (transition)
                {
                    const D3D12_RESOURCE_BARRIER tb = transitionBarrier(res, cur, m.state);
                    const bool computeCapable = isComputeQueueCompatible(cur) && isComputeQueueCompatible(m.state);
                    i32 g = -1;  // graphics batch that performs a compute-side transition
                    if (q == QueueType::Compute)
                    {
                        g = static_cast<i32>(b) - 1;
                        while (g >= 0 && m_batches[static_cast<u32>(g)].queue != QueueType::Graphics) --g;
                        // Running the transition on the graphics queue keeps later graphics readers
                        // free of a wait on this compute batch. That is only safe when no compute
                        // batch could still be using the resource while that graphics batch runs.
                        bool ordered = n.lastBatch[1] < 0;
                        if (!ordered && g >= 0)
                        {
                            for (u32 w : m_batches[static_cast<u32>(g)].waits)
                            {
                                if (m_batches[w].queue == QueueType::Compute && static_cast<i32>(w) >= n.lastBatch[1]) ordered = true;
                            }
                        }
                        if (computeCapable && (!ordered || g < 0)) g = -1;
                        else if (g < 0) throw EngineException("RenderGraph: no graphics batch available for a compute-incompatible transition");
                    }
                    if (g < 0)
                    {
                        p.barriers.push_back(tb);
                        n.lastWriteBatch[qi] = static_cast<i32>(b);
                    }
                    else
                    {
                        // At the end of the latest graphics batch (the compute queue cannot
                        // leave/enter graphics-only states, or this avoids a later wait).
                        m_batches[static_cast<u32>(g)].epilogue.push_back(tb);
                        n.lastWriteBatch[0] = (std::max)(n.lastWriteBatch[0], g);
                        addWait(b, static_cast<u32>(g), m.node);
                    }
                    cur = m.state;
                }
                else if ((cur == D3D12_RESOURCE_STATE_UNORDERED_ACCESS || cur == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) &&
                         !firstUse && (m.write || n.lastWrite[0] || n.lastWrite[1]))
                {
                    p.barriers.push_back(uavBarrier(res));
                }

                const bool rtOrDs = m.state == D3D12_RESOURCE_STATE_RENDER_TARGET || m.state == D3D12_RESOURCE_STATE_DEPTH_WRITE;
                if (firstUse && n.aliased && n.isTexture && rtOrDs)
                {
                    p.discards.push_back(res);  // aliased RT/DS memory must be (re)initialised
                }
                else if (n.imported && n.isTexture && rtOrDs && n.texture && n.texture->needsInit)
                {
                    p.discards.push_back(res);  // freshly created persistent RT/DS (not-zeroed heap)
                    n.texture->needsInit = false;
                }

                noteAccess();
            }
            m_stats.barriers += static_cast<u32>(p.barriers.size());
        }

        // Final states requested by imports (e.g. PRESENT for the back buffer).
        Batch& last = m_batches.back();
        for (Node& n : m_nodes)
        {
            if (!n.imported || !n.finalState) continue;
            if (!n.isTexture && n.buffer->desc.memory != MemoryType::GpuOnly) continue;
            D3D12_RESOURCE_STATES& cur = stateOf(n);
            if (cur != *n.finalState)
            {
                last.epilogue.push_back(transitionBarrier(nativeOf(n), cur, *n.finalState));
                cur = *n.finalState;
            }
        }
        for (const Batch& bt : m_batches) m_stats.barriers += static_cast<u32>(bt.epilogue.size());
    }

    void RenderGraph::compile()
    {
        cullPasses();
        computeLifetimes();
        allocateTransients();
        buildBatches();
        computeBarriers();
    }

    // =================================================================================
    // Execute
    // =================================================================================
    void RenderGraph::record()
    {
        // T18.2: reserve one barrier scope per recorded batch and link same-queue neighbours,
        // so a batch's wait for the previous batch is timed from the end of that batch's list
        // (the queue-level fence wait happens outside any command list). Scopes are reserved
        // here, serially, because the two timestamps of that first segment are written by two
        // different batches, which record in parallel.
        {
            GpuProfiler& prof = m_device.profiler();
            std::array<i32, 2> prev{ -1, -1 };
            for (u32 b = 0; b < m_batches.size(); ++b)
            {
                Batch& bt = m_batches[b];
                bt.barrierScope = kInvalidIndex;
                bt.nextGapScope = kInvalidIndex;
                bt.waitFromPrev = false;
                if (bt.passes.empty() && bt.epilogue.empty()) continue;
                const u32 qi = queueIndex(bt.queue);
                bt.barrierScope = prof.prepareBarrierScope(std::format("Barriers #{}", b), bt.queue);
                if (bt.barrierScope == kInvalidIndex) continue;
                if (prev[qi] >= 0)
                {
                    bt.waitFromPrev = true;
                    m_batches[static_cast<u32>(prev[qi])].nextGapScope = bt.barrierScope;
                }
                prev[qi] = static_cast<i32>(b);
            }
        }

        splitBatches();
        JobSystem* jobs = m_device.jobSystem();
        const auto parts = [this](usize begin, usize end) { for (usize i = begin; i < end; ++i) recordPart(m_parts[i]); };
        if (jobs && m_parallelRecording && m_parts.size() > 1) jobs->parallelFor(m_parts.size(), 1, parts, jobs->frameThreads());
        else parts(0, m_parts.size());
    }

    void RenderGraph::splitBatches()
    {
        constexpr f32 kUnknown = 0.005f;        // ms, a pass without a measurement
        constexpr f32 kListCost = 0.02f;        // ms, about what another command list costs
        constexpr f32 kMinPart = 0.08f;
        constexpr u32 kMaxParts = 16;           // per batch
        m_passCosts.resize(m_passes.size());
        f32 total = 0.0f;
        for (const u32 p : m_order)
        {
            PassCost& c = m_passCosts[p];
            if (c.name != m_passes[p].name) { c.name = m_passes[p].name; c.ms = 0.0f; }
            total += c.ms > 0.0f ? c.ms : kUnknown;
        }
        JobSystem* jobs   = m_device.jobSystem();
        const u32 threads = jobs && m_parallelRecording && m_splitRecording ? jobs->frameThreads() : 1u;
        // Somewhat more parts than threads, so that threads which start late find less to do.
        const f32 wanted = threads > 1 ? (std::max)(total / (1.5f * static_cast<f32>(threads)), kMinPart) : 1e9f;

        m_parts.clear();
        for (u32 bi = 0; bi < m_batches.size(); ++bi)
        {
            Batch& b    = m_batches[bi];
            b.firstPart = static_cast<u32>(m_parts.size());
            b.partCount = 0;
            if (b.passes.empty() && b.epilogue.empty()) continue;
            Part part{ bi };
            f32 filled = 0.0f;
            for (u32 k = 0; k < b.passes.size(); ++k)
            {
                const f32 known = m_passCosts[b.passes[k]].ms, ms = known > 0.0f ? known : kUnknown;
                if (k > part.begin && filled + 0.5f * ms > wanted && filled > kListCost && m_parts.size() - b.firstPart + 1 < kMaxParts)
                {
                    part.end = k;
                    m_parts.push_back(part);
                    part.begin = k;
                    filled = 0.0f;
                }
                filled += ms;
            }
            part.end = static_cast<u32>(b.passes.size());
            m_parts.push_back(part);
            b.partCount = static_cast<u32>(m_parts.size()) - b.firstPart;
        }
        m_stats.commandLists = static_cast<u32>(m_parts.size());
    }

    void RenderGraph::recordPart(Part& part)
    {
        const Batch& b = m_batches[part.batch];
        const bool first = part.begin == 0, last = part.end == b.passes.size();

        CommandList* cl = m_device.queue(b.queue).acquireList();
        GpuProfiler& prof = m_device.profiler();
        const u32 bs = b.barrierScope;
        u32 seg = kInvalidIndex;
        bool segOpen = false;
        if (bs != kInvalidIndex && !first)
        {
            seg     = prof.beginBarrierSegment(*cl, bs);
            segOpen = seg != kInvalidIndex;
        }
        else if (bs != kInvalidIndex)
        {
            if (b.waitFromPrev)
            {
                prof.writeSegmentEnd(*cl, bs, 0);         // closes the wait begun at the previous batch's end
                seg = prof.beginBarrierSegment(*cl, bs);  // segment for the first pass's barriers
            }
            else
            {
                prof.writeSegmentBegin(*cl, bs, 0);       // first batch on the queue: prologue barriers
                seg = 0;
            }
            segOpen = (seg != kInvalidIndex);
        }

        for (usize k = part.begin; k < part.end; ++k)
        {
            Pass& p = m_passes[b.passes[k]];
            const auto started = std::chrono::steady_clock::now();
            cl->flushBarriers();
            if (!p.barriers.empty())
            {
                cl->native()->ResourceBarrier(static_cast<UINT>(p.barriers.size()), p.barriers.data());
            }
            for (ID3D12Resource* r : p.discards) cl->discard(r);

            // The pass timer starts after its barriers and ends before the trailing flush:
            // barrier drains land in the barrier scope, not in the pass.
            if (segOpen)
            {
                prof.endBarrierSegment(*cl, bs, seg);
                segOpen = false;
            }
            {
                ScopedGpuEvent scope(*cl, p.name);
                RGContext ctx(*cl, *this);
                if (p.execute) p.execute(ctx);
            }
            cl->flushBarriers();
            // Only keep a segment open when it can measure something: the next pass's
            // barriers, the epilogue, or this pass's trailing flush before them.
            // A part of a batch ends without one: the next part's list starts its own.
            const bool more = (k + 1 < part.end && !m_passes[b.passes[k + 1]].barriers.empty()) || (last && !b.epilogue.empty());
            f32& cost = m_passCosts[b.passes[k]].ms;
            const f32 ms = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - started).count();
            cost = cost > 0.0f ? cost + (ms - cost) * 0.1f : ms;
            if (bs != kInvalidIndex && more)
            {
                seg = prof.beginBarrierSegment(*cl, bs);
                segOpen = (seg != kInvalidIndex);
            }
        }
        if (last && !b.epilogue.empty())
        {
            cl->flushBarriers();
            cl->native()->ResourceBarrier(static_cast<UINT>(b.epilogue.size()), b.epilogue.data());
        }
        if (segOpen) prof.endBarrierSegment(*cl, bs, seg);
        // The next same-queue batch's wait starts here, before the GPU fence wait executes.
        if (last && b.nextGapScope != kInvalidIndex) prof.writeSegmentBegin(*cl, b.nextGapScope, 0);
        part.list = cl;
    }

    void RenderGraph::submit()
    {
        for (Batch& b : m_batches)
        {
            CommandQueue& q = m_device.queue(b.queue);
            for (u32 w : b.waits) q.waitFor(m_batches[w].sync);
            std::array<CommandList*, 32> lists{};
            for (u32 i = 0; i < b.partCount; ++i) lists[i] = m_parts[b.firstPart + i].list;
            b.sync = b.partCount ? q.submit(std::span<CommandList* const>(lists.data(), b.partCount)) : q.signal();
        }
    }

    void RenderGraph::evictUnused()
    {
        for (auto it = m_textureCache.begin(); it != m_textureCache.end();)
        {
            if (it->second->lastUsedFrame + kEvictAfterFrames < m_frame)
            {
                m_device.deferReleaseTexture(std::move(it->second->texture));
                it = m_textureCache.erase(it);
            }
            else ++it;
        }
        for (auto it = m_bufferCache.begin(); it != m_bufferCache.end();)
        {
            if (it->second->lastUsedFrame + kEvictAfterFrames < m_frame)
            {
                m_device.deferReleaseBuffer(std::move(it->second->buffer));
                it = m_bufferCache.erase(it);
            }
            else ++it;
        }
    }

    void RenderGraph::execute()
    {
        using Clock = std::chrono::steady_clock;
        const auto t0 = Clock::now();

        ScopedCpuTimer lap("Graph: compile");
        m_device.syncUploads();
        compile();
        const auto t1 = Clock::now();
        lap.next("Graph: record");
        record();
        lap.next("Graph: submit");
        const auto t2 = Clock::now();
        submit();
        evictUnused();

        m_stats.compileMs = std::chrono::duration<f32, std::milli>(t1 - t0).count();
        m_stats.recordMs  = std::chrono::duration<f32, std::milli>(t2 - t1).count();
        ++m_frame;
    }

    std::string RenderGraph::describeBatches() const
    {
        std::string s;
        for (u32 b = 0; b < m_batches.size(); ++b)
        {
            const Batch& bt = m_batches[b];
            s += std::format("\n  #{} {}", b, bt.queue == QueueType::Compute ? "compute " : "graphics");
            if (!bt.waits.empty())
            {
                s += " waits";
                for (usize i = 0; i < bt.waits.size(); ++i)
                {
                    const u32 node = i < bt.waitNodes.size() ? bt.waitNodes[i] : kInvalidIndex;
                    s += std::format(" #{}({})", bt.waits[i], node == kInvalidIndex ? std::string("order") : m_nodes[node].name);
                }
            }
            s += std::format(" | {} epilogue barriers |", bt.epilogue.size());
            for (u32 pi : bt.passes) s += std::format(" {};", m_passes[pi].name);
        }
        return s;
    }

    std::string RenderGraph::dumpGraphviz() const
    {
        std::ostringstream o;
        o << "digraph RenderGraph {\n  rankdir=LR;\n  node [fontname=\"Segoe UI\"];\n";
        for (u32 i = 0; i < m_passes.size(); ++i)
        {
            const Pass& p = m_passes[i];
            const char* color = !p.alive ? "gray80" : (p.queue == RGQueue::AsyncCompute ? "gold" : "lightskyblue");
            o << "  p" << i << " [shape=box, style=filled, fillcolor=" << color << ", label=\"" << p.name
              << (p.alive ? "" : "\\n(culled)") << "\"];\n";
        }
        for (u32 i = 0; i < m_nodes.size(); ++i)
        {
            const Node& n = m_nodes[i];
            o << "  r" << i << " [shape=ellipse, style=filled, fillcolor=" << (n.imported ? "palegreen" : "white")
              << ", label=\"" << n.name;
            if (!n.imported && n.touched) o << "\\n" << (n.allocSize >> 10) << " KiB @" << (n.heapOffset >> 10) << (n.aliased ? " (aliased)" : "");
            o << "\"];\n";
        }
        for (u32 i = 0; i < m_passes.size(); ++i)
        {
            for (const Access& a : m_passes[i].accesses)
            {
                if (a.write) o << "  p" << i << " -> r" << a.node << " [color=firebrick];\n";
                else         o << "  r" << a.node << " -> p" << i << ";\n";
            }
        }
        o << "}\n";
        return o.str();
    }
}
