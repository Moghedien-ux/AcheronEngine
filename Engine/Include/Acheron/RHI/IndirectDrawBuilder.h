#pragma once

#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron::rhi
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Indirect Draw Builder
    //
    // Collapses a visible instance list into per-mesh DrawIndexedIndirect
    // arguments (D3D12_DRAW_INDEXED_INSTANCED_ARGUMENTS layout) so the renderer
    // can submit the whole frame with a single ExecuteIndirect — the core of
    // GPU-driven rendering.
    // ---------------------------------------------------------------------------

    struct IndirectInstance
    {
        u32 meshId{ 0 };
        u32 indexCount{ 0 };
        u32 startIndex{ 0 };
        u32 baseVertex{ 0 };
    };

    struct IndirectDraw
    {
        u32 meshId{ 0 };
        u32 indexCount{ 0 };
        u32 startIndex{ 0 };
        u32 baseVertex{ 0 };
        u32 instanceCount{ 0 };
        u32 baseInstance{ 0 };
    };

    class IndirectDrawBuilder final
    {
    public:
        // Groups instances by meshId (first-seen order) into one indirect draw
        // per mesh; baseInstance advances across the whole batch.
        static std::vector<IndirectDraw> build(const std::vector<IndirectInstance>& instances);

        // Byte size of one D3D12_DRAW_INDEXED_INSTANCED_ARGUMENTS (5 * u32).
        static constexpr u32 strideBytes() noexcept { return 5u * sizeof(u32); }
    };
}