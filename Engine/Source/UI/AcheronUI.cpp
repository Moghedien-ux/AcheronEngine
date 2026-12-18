#include <Acheron/UI/AcheronUI.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/RHI/D3D12PipelineState.h>
#include <Acheron/RHI/D3D12SwapChain.h>
#include <windowsx.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace acheron::ui
{
    namespace
    {
        struct alignas(16) UiFrameCBData
        {
            f32 invScreenW;
            f32 invScreenH;
            f32 time;
            f32 dpiScale;
        };

        u64 fnv1a(u64 h, std::string_view s) noexcept
        {
            for (char c : s)
            {
                h ^= static_cast<u8>(c);
                h *= 1099511628211ull;
            }
            return h;
        }

        void rgbToHsv(Vec3 rgb, f32& h, f32& s, f32& v) noexcept
        {
            const f32 cMax = (std::max)({ rgb.x, rgb.y, rgb.z });
            const f32 cMin = (std::min)({ rgb.x, rgb.y, rgb.z });
            const f32 d = cMax - cMin;
            v = cMax;
            s = (cMax > 1e-5f) ? (d / cMax) : 0.0f;
            if (d < 1e-5f) { h = 0.0f; return; }
            if (cMax == rgb.x)      h = std::fmod((rgb.y - rgb.z) / d, 6.0f);
            else if (cMax == rgb.y) h = (rgb.z - rgb.x) / d + 2.0f;
            else                    h = (rgb.x - rgb.y) / d + 4.0f;
            h /= 6.0f;
            if (h < 0.0f) h += 1.0f;
        }

        Vec3 hsvToRgb(f32 h, f32 s, f32 v) noexcept
        {
            const f32 c = v * s;
            const f32 x = c * (1.0f - std::abs(std::fmod(h * 6.0f, 2.0f) - 1.0f));
            const f32 m = v - c;
            Vec3 r{};
            const f32 h6 = h * 6.0f;
            if (h6 < 1.0f)      r = { c, x, 0 };
            else if (h6 < 2.0f) r = { x, c, 0 };
            else if (h6 < 3.0f) r = { 0, c, x };
            else if (h6 < 4.0f) r = { 0, x, c };
            else if (h6 < 5.0f) r = { x, 0, c };
            else                r = { c, 0, x };
            return { r.x + m, r.y + m, r.z + m };
        }

        bool isKeyword(std::string_view w) noexcept
        {
            static constexpr std::string_view kWords[] = {
                "var", "let", "fn", "function", "if", "else", "while", "for", "return", "true", "false",
                "float", "float2", "float3", "float4", "uint", "int", "bool", "void", "struct", "cbuffer"
            };
            for (auto k : kWords) if (k == w) return true;
            return false;
        }

        bool isApiIdent(std::string_view w) noexcept
        {
            static constexpr std::string_view kApi[] = {
                "onStart", "onUpdate", "getPosX", "getPosY", "getPosZ", "setPos", "move", "rotate", "setScale",
                "distToPlayer", "distTo", "setLightIntensity", "setLightColor", "setLightRange", "setColorTint",
                "burstParticles", "playSound", "applyImpulse", "addScore", "showBanner", "spawnOrb", "log",
                "time", "dt", "isKeyDown", "isKeyPressed", "sin", "cos", "tan", "sqrt", "abs", "clamp", "lerp", "pow"
            };
            for (auto a : kApi) if (a == w) return true;
            return false;
        }
    }

    AcheronUI::AcheronUI(rhi::D3D12Device& device, HWND hwnd, DXGI_FORMAT backBufferFormat)
        : m_device(device)
        , m_hwnd(hwnd)
        , m_backBufferFormat(backBufferFormat)
    {
        m_fonts.build(&m_device);
        initPipeline();

        // Create triple-buffered persistently mapped upload vertex buffers
        const u64 vbBytes = static_cast<u64>(kMaxVerticesPerFrame) * sizeof(UiVertex);
        const auto hp = rhi::heapProps(D3D12_HEAP_TYPE_UPLOAD);
        const auto rd = rhi::bufferResourceDesc(vbBytes);
        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&m_vbSlots[i])), "CreateAcheronUiVB");
            rhi::setDebugName(m_vbSlots[i].Get(), std::format(L"AcheronUI_VB_{}", i));
            D3D12_RANGE readNone{ 0, 0 };
            rhi::checkHr(m_vbSlots[i]->Map(0, &readNone, reinterpret_cast<void**>(&m_vbMapped[i])), "MapAcheronUiVB");
        }

        ACH_LOG_INFO("AcheronUI", "Native DirectX 12 Hardware SDF UI Renderer initialized (zero external UI libraries).");
    }

    AcheronUI::~AcheronUI()
    {
        m_device.waitForGpuIdle();
        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            if (m_vbSlots[i] && m_vbMapped[i])
            {
                D3D12_RANGE written{ 0, 0 };
                m_vbSlots[i]->Unmap(0, &written);
                m_vbMapped[i] = nullptr;
            }
        }
    }

    void AcheronUI::initPipeline()
    {
        auto vs = m_compiler.compileFromFile(L"AcheronUI.hlsl", L"VSMain", L"vs_6_0");
        auto ps = m_compiler.compileFromFile(L"AcheronUI.hlsl", L"PSMain", L"ps_6_0");
        if (!vs || !ps)
        {
            throw EngineException("Failed to compile native AcheronUI.hlsl shader!");
        }

        D3D12_DESCRIPTOR_RANGE1 fontRange{};
        fontRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        fontRange.NumDescriptors     = 1;
        fontRange.BaseShaderRegister = 0;
        fontRange.RegisterSpace      = 0;
        fontRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

        D3D12_DESCRIPTOR_RANGE1 bindlessRange{};
        bindlessRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        bindlessRange.NumDescriptors     = rhi::D3D12Device::kBindlessTextureCapacity;
        bindlessRange.BaseShaderRegister = 0;
        bindlessRange.RegisterSpace      = 1;
        bindlessRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

        D3D12_ROOT_PARAMETER1 params[3]{};
        params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.Num32BitValues = 4;
        params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges   = &fontRange;
        params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

        params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable.NumDescriptorRanges = 1;
        params[2].DescriptorTable.pDescriptorRanges   = &bindlessRange;
        params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxAnisotropy    = 1;
        sampler.ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
        sampler.MaxLOD           = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister   = 0;
        sampler.RegisterSpace    = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rsDesc.Desc_1_1.NumParameters     = _countof(params);
        rsDesc.Desc_1_1.pParameters       = params;
        rsDesc.Desc_1_1.NumStaticSamplers = 1;
        rsDesc.Desc_1_1.pStaticSamplers   = &sampler;
        rsDesc.Desc_1_1.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        m_rootSignature = rhi::createRootSignature(m_device.device(), rsDesc, L"RS_AcheronUI");

        const D3D12_INPUT_ELEMENT_DESC layout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(UiVertex, pos),       D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(UiVertex, uv),        D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(UiVertex, color),     D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(UiVertex, color2),    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(UiVertex, rect),      D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(UiVertex, params),    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",    2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(UiVertex, borderCol), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 3, DXGI_FORMAT_R32_UINT,           0, offsetof(UiVertex, flags),     D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
        };

        rhi::GraphicsPsoDesc psoDesc{};
        psoDesc.rootSignature = m_rootSignature.Get();
        psoDesc.vs            = *vs;
        psoDesc.ps            = *ps;
        psoDesc.inputLayout   = layout;
        psoDesc.cullMode      = D3D12_CULL_MODE_NONE;
        psoDesc.depthEnable   = false;
        psoDesc.depthWrite    = false;
        psoDesc.alphaBlend    = true;
        psoDesc.rtvFormats[0] = m_backBufferFormat;
        psoDesc.dsvFormat     = DXGI_FORMAT_UNKNOWN;
        psoDesc.debugName     = L"PSO_AcheronUI";
        m_pso = rhi::createGraphicsPso(m_device.device(), psoDesc);
    }

    bool AcheronUI::handleWin32Message(HWND /*hwnd*/, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
            case WM_MOUSEMOVE:
                m_mousePos = { static_cast<f32>(GET_X_LPARAM(lp)), static_cast<f32>(GET_Y_LPARAM(lp)) };
                return false;
            case WM_LBUTTONDOWN:
                m_mouseDown[0] = true; m_nextMousePressed[0] = true;
                m_mousePos = { static_cast<f32>(GET_X_LPARAM(lp)), static_cast<f32>(GET_Y_LPARAM(lp)) };
                return false;
            case WM_LBUTTONDBLCLK:
                m_mouseDown[0] = true; m_nextMousePressed[0] = true; m_nextMouseDblClick = true;
                m_mousePos = { static_cast<f32>(GET_X_LPARAM(lp)), static_cast<f32>(GET_Y_LPARAM(lp)) };
                return false;
            case WM_LBUTTONUP:
                m_mouseDown[0] = false; m_nextMouseReleased[0] = true;
                return false;
            case WM_RBUTTONDOWN:
                m_mouseDown[1] = true; m_nextMousePressed[1] = true;
                m_mousePos = { static_cast<f32>(GET_X_LPARAM(lp)), static_cast<f32>(GET_Y_LPARAM(lp)) };
                return false;
            case WM_RBUTTONUP:
                m_mouseDown[1] = false; m_nextMouseReleased[1] = true;
                return false;
            case WM_MBUTTONDOWN:
                m_mouseDown[2] = true; m_nextMousePressed[2] = true;
                m_mousePos = { static_cast<f32>(GET_X_LPARAM(lp)), static_cast<f32>(GET_Y_LPARAM(lp)) };
                return false;
            case WM_MBUTTONUP:
                m_mouseDown[2] = false; m_nextMouseReleased[2] = true;
                return false;
            case WM_MOUSEWHEEL:
                m_wheelAccum += static_cast<f32>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<f32>(WHEEL_DELTA);
                return false;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
                if (wp < 256) { m_keysDown[wp] = true; m_nextKeysPressed[wp] = true; }
                return false;
            case WM_KEYUP:
            case WM_SYSKEYUP:
                if (wp < 256) { m_keysDown[wp] = false; }
                return false;
            case WM_CHAR:
                if (wp >= 32 && wp < 127)
                {
                    m_nextCharInput.push_back(static_cast<char>(wp));
                }
                return false;
            case WM_SETCURSOR:
                if (LOWORD(lp) == HTCLIENT)
                {
                    LPCWSTR cid = IDC_ARROW;
                    if (m_desiredCursor == CursorShape::ResizeEW) cid = IDC_SIZEWE;
                    else if (m_desiredCursor == CursorShape::ResizeNS) cid = IDC_SIZENS;
                    else if (m_desiredCursor == CursorShape::IBeam) cid = IDC_IBEAM;
                    else if (m_desiredCursor == CursorShape::Hand) cid = IDC_HAND;
                    SetCursor(LoadCursorW(nullptr, cid));
                    return true;
                }
                return false;
            default:
                return false;
        }
    }

    void AcheronUI::beginFrame(u32 screenW, u32 screenH, f32 dt, f32 elapsedTime)
    {
        m_screenW     = static_cast<f32>((std::max)(1u, screenW));
        m_screenH     = static_cast<f32>((std::max)(1u, screenH));
        m_dt          = dt;
        m_elapsedTime = elapsedTime;

        // Snapshot frame edge events
        m_mouseDelta = m_mousePos - m_prevMousePos;
        m_prevMousePos = m_mousePos;
        m_wheelDelta = m_wheelAccum;
        m_wheelAccum = 0.0f;

        for (int i = 0; i < 3; ++i)
        {
            m_mousePressed[i]      = m_nextMousePressed[i];
            m_mouseReleased[i]     = m_nextMouseReleased[i];
            m_nextMousePressed[i]  = false;
            m_nextMouseReleased[i] = false;
        }
        m_mouseDblClick     = m_nextMouseDblClick;
        m_nextMouseDblClick = false;

        for (int i = 0; i < 256; ++i)
        {
            m_keysPressed[i]     = m_nextKeysPressed[i];
            m_nextKeysPressed[i] = false;
        }
        m_charInput = std::move(m_nextCharInput);
        m_nextCharInput.clear();

        // Sync modifier keys cleanly with Win32 async state
        m_keysDown[VK_CONTROL] = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        m_keysDown[VK_SHIFT]   = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        m_keysDown[VK_MENU]    = (GetKeyState(VK_MENU) & 0x8000) != 0;

        for (auto& l : m_layers) l.clear();
        m_layer = DrawLayer::Base;
        m_clipStack.clear();
        m_clipStack.push_back({ 0.0f, 0.0f, m_screenW, m_screenH });
        m_idStack.clear();
        m_idStack.push_back(14695981039346656037ull);
        m_panelRects.clear();
        m_scrollStack.clear();
        m_deferredPopups.clear();
        m_tooltipText.clear();
        m_desiredCursor = CursorShape::Arrow;
        m_popupOpenedThisFrame = false;
        m_activePopupRect = {};
    }

    void AcheronUI::endFrame()
    {
        // Execute deferred popups on Popup layer
        if (!m_deferredPopups.empty())
        {
            setLayer(DrawLayer::Popup);
            pushClipRect({ 0, 0, m_screenW, m_screenH }, false);
            for (auto& fn : m_deferredPopups) fn();
            popClipRect();
        }

        // Dismiss popup if user pressed Escape or clicked outside the popup rect
        if (m_openPopupId != 0 && !m_popupOpenedThisFrame)
        {
            if (keyPressed(VK_ESCAPE) ||
                ((mousePressed(0) || mousePressed(1)) && !m_activePopupRect.contains(m_mousePos)))
            {
                m_openPopupId = 0;
            }
        }

        // Render topmost Tooltip on Tooltip layer
        if (!m_tooltipText.empty())
        {
            setLayer(DrawLayer::Tooltip);
            pushClipRect({ 0, 0, m_screenW, m_screenH }, false);
            const Vec2 sz = m_fonts.measureText(FontId::Small, m_tooltipText);
            f32 tx = m_mousePos.x + 14.0f;
            f32 ty = m_mousePos.y + 18.0f;
            const f32 tw = sz.x + 16.0f;
            const f32 th = sz.y + 10.0f;
            if (tx + tw > m_screenW - 8.0f) tx = m_screenW - tw - 8.0f;
            if (ty + th > m_screenH - 8.0f) ty = m_mousePos.y - th - 8.0f;
            const Rect tr{ tx, ty, tw, th };
            drawRectGrad(tr, Theme::bgElevated, Theme::bgPanel, 5.0f, Theme::borderStrong, 1.0f, 10.0f);
            drawText({ tx + 8.0f, ty + 5.0f }, m_tooltipText, FontId::Small, Theme::textPrimary);
            popClipRect();
        }

        if (!m_mouseDown[0] && !m_mouseDown[1] && !m_mouseDown[2])
        {
            m_activeId = 0;
        }
    }

    void AcheronUI::render(ID3D12GraphicsCommandList* cmdList, u32 frameSlot)
    {
        const u32 slot = frameSlot % kFramesInFlight;
        UiVertex* dst = m_vbMapped[slot];
        if (!dst || !m_pso || !m_rootSignature) return;

        u32 totalVerts = 0;
        std::array<u32, static_cast<usize>(DrawLayer::Count)> layerBaseOffsets{};

        for (usize li = 0; li < static_cast<usize>(DrawLayer::Count); ++li)
        {
            layerBaseOffsets[li] = totalVerts;
            const auto& v = m_layers[li].vertices;
            const u32 avail = (totalVerts < kMaxVerticesPerFrame) ? (kMaxVerticesPerFrame - totalVerts) : 0u;
            const u32 count = (std::min)(static_cast<u32>(v.size()), avail);
            if (count > 0)
            {
                std::memcpy(dst + totalVerts, v.data(), static_cast<usize>(count) * sizeof(UiVertex));
                totalVerts += count;
            }
        }
        if (totalVerts == 0) return;

        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, m_screenW, m_screenH, 0.0f, 1.0f };
        cmdList->RSSetViewports(1, &vp);
        cmdList->SetGraphicsRootSignature(m_rootSignature.Get());
        cmdList->SetPipelineState(m_pso.Get());
        cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        const UiFrameCBData cb{ 1.0f / m_screenW, 1.0f / m_screenH, m_elapsedTime, 1.0f };
        cmdList->SetGraphicsRoot32BitConstants(0, 4, &cb, 0);
        cmdList->SetGraphicsRootDescriptorTable(1, m_fonts.texture().srv().gpu);
        cmdList->SetGraphicsRootDescriptorTable(2, m_device.srvHeap().handleAt(0).gpu);

        D3D12_VERTEX_BUFFER_VIEW vbv{};
        vbv.BufferLocation = m_vbSlots[slot]->GetGPUVirtualAddress();
        vbv.SizeInBytes    = totalVerts * sizeof(UiVertex);
        vbv.StrideInBytes  = sizeof(UiVertex);
        cmdList->IASetVertexBuffers(0, 1, &vbv);

        for (usize li = 0; li < static_cast<usize>(DrawLayer::Count); ++li)
        {
            const u32 baseOff = layerBaseOffsets[li];
            for (const auto& dc : m_layers[li].cmds)
            {
                if (dc.vertexCount == 0) continue;
                const u32 start = baseOff + dc.vertexOffset;
                if (start >= totalVerts) continue;
                const u32 safeCount = (std::min)(dc.vertexCount, totalVerts - start);

                const D3D12_RECT sc{
                    static_cast<LONG>(std::clamp(std::floor(dc.clipRect.x), 0.0f, m_screenW)),
                    static_cast<LONG>(std::clamp(std::floor(dc.clipRect.y), 0.0f, m_screenH)),
                    static_cast<LONG>(std::clamp(std::ceil(dc.clipRect.right()), 0.0f, m_screenW)),
                    static_cast<LONG>(std::clamp(std::ceil(dc.clipRect.bottom()), 0.0f, m_screenH))
                };
                if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
                cmdList->RSSetScissorRects(1, &sc);
                cmdList->DrawInstanced(safeCount, 1, start, 0);
            }
        }
    }

    void AcheronUI::registerPanelRect(Rect r)
    {
        if (!r.empty()) m_panelRects.push_back(r);
    }

    bool AcheronUI::wantsCaptureMouse() const noexcept
    {
        if (m_activeId != 0 || m_openPopupId != 0) return true;
        for (const auto& r : m_panelRects)
            if (r.contains(m_mousePos)) return true;
        return false;
    }

    bool AcheronUI::wantsCaptureKeyboard() const noexcept
    {
        return m_focusedInputId != 0 || m_inlineNumEditId != 0;
    }

    void AcheronUI::pushId(std::string_view s)
    {
        m_idStack.push_back(fnv1a(m_idStack.back(), s));
    }

    void AcheronUI::pushId(u64 v)
    {
        u64 h = m_idStack.back() ^ v;
        h *= 1099511628211ull;
        m_idStack.push_back(h);
    }

    void AcheronUI::popId()
    {
        if (m_idStack.size() > 1) m_idStack.pop_back();
    }

    u64 AcheronUI::makeId(std::string_view label) const noexcept
    {
        return fnv1a(m_idStack.back(), label);
    }

    void AcheronUI::setLayer(DrawLayer layer) { m_layer = layer; }

    void AcheronUI::pushClipRect(Rect r, bool intersectCurrent)
    {
        if (intersectCurrent && !m_clipStack.empty()) r = r.intersect(m_clipStack.back());
        m_clipStack.push_back(r);
    }

    void AcheronUI::popClipRect()
    {
        if (m_clipStack.size() > 1) m_clipStack.pop_back();
    }

    Rect AcheronUI::currentClipRect() const noexcept
    {
        return m_clipStack.empty() ? Rect{ 0, 0, m_screenW, m_screenH } : m_clipStack.back();
    }

    bool AcheronUI::isHovered(Rect r) const noexcept
    {
        if (m_openPopupId != 0 && m_layer != DrawLayer::Popup) return false;
        const Rect clipped = r.intersect(currentClipRect());
        return !clipped.empty() && clipped.contains(m_mousePos);
    }

    void AcheronUI::openPopup(u64 id, Vec2 anchor)
    {
        m_openPopupId          = id;
        m_popupAnchor          = anchor;
        m_popupOpenedThisFrame = true;
    }

    void AcheronUI::closePopup(u64 id)
    {
        if (m_openPopupId == id) m_openPopupId = 0;
    }

    void AcheronUI::closeAllPopups() { m_openPopupId = 0; }
    void AcheronUI::setTooltip(std::string_view text) { m_tooltipText = std::string(text); }

    bool& AcheronUI::collapseState(u64 id, bool defaultVal)
    {
        auto [it, inserted] = m_collapseStates.emplace(id, defaultVal);
        return it->second;
    }

    f32& AcheronUI::scrollState(u64 id)
    {
        auto [it, inserted] = m_scrollOffsets.emplace(id, 0.0f);
        return it->second;
    }

    void AcheronUI::emitTri(const UiVertex& v0, const UiVertex& v1, const UiVertex& v2)
    {
        auto& lb = m_layers[static_cast<usize>(m_layer)];
        const Rect cr = currentClipRect();
        if (cr.empty()) return;

        if (lb.cmds.empty() ||
            std::abs(lb.cmds.back().clipRect.x - cr.x) > 0.25f ||
            std::abs(lb.cmds.back().clipRect.y - cr.y) > 0.25f ||
            std::abs(lb.cmds.back().clipRect.w - cr.w) > 0.25f ||
            std::abs(lb.cmds.back().clipRect.h - cr.h) > 0.25f)
        {
            lb.cmds.push_back(DrawCmd{ static_cast<u32>(lb.vertices.size()), 0, cr });
        }
        lb.vertices.push_back(v0);
        lb.vertices.push_back(v1);
        lb.vertices.push_back(v2);
        lb.cmds.back().vertexCount += 3;
    }

    void AcheronUI::emitQuad(const UiVertex& v0, const UiVertex& v1, const UiVertex& v2, const UiVertex& v3)
    {
        emitTri(v0, v1, v2);
        emitTri(v0, v2, v3);
    }

    void AcheronUI::drawRectGrad(Rect r, Color top, Color bot, f32 radius, Color border, f32 borderW, f32 shadowBlur)
    {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        const f32 pad = (shadowBlur > 0.5f) ? (shadowBlur + 2.0f) : 1.0f;
        const f32 x0 = r.x - pad, y0 = r.y - pad;
        const f32 x1 = r.right() + pad, y1 = r.bottom() + pad;
        const Vec2 c = r.center();
        const Vec2 h{ r.w * 0.5f, r.h * 0.5f };

        auto mk = [&](f32 px, f32 py, f32 u, f32 v) -> UiVertex {
            return UiVertex{
                { px, py }, { u, v },
                { top.r, top.g, top.b, top.a },
                { bot.r, bot.g, bot.b, bot.a },
                { c.x, c.y, h.x, h.y },
                { radius, borderW, shadowBlur, 0.0f },
                { border.r, border.g, border.b, border.a },
                0u
            };
        };
        emitQuad(mk(x0, y0, 0, 0), mk(x1, y0, 1, 0), mk(x1, y1, 1, 1), mk(x0, y1, 0, 1));
    }

    void AcheronUI::drawRect(Rect r, Color fill, f32 radius, Color border, f32 borderW, f32 shadowBlur)
    {
        drawRectGrad(r, fill, fill, radius, border, borderW, shadowBlur);
    }

    void AcheronUI::drawCircle(Vec2 center, f32 radius, Color fill, Color border, f32 borderW, f32 glow)
    {
        const f32 pad = (glow > 0.5f) ? (glow + 2.0f) : 1.5f;
        const f32 ex = radius + pad;
        auto mk = [&](f32 px, f32 py) -> UiVertex {
            return UiVertex{
                { px, py }, { 0, 0 },
                { fill.r, fill.g, fill.b, fill.a },
                { fill.r, fill.g, fill.b, fill.a },
                { center.x, center.y, radius, radius },
                { radius, borderW, glow, 0.0f },
                { border.r, border.g, border.b, border.a },
                6u
            };
        };
        emitQuad(mk(center.x - ex, center.y - ex), mk(center.x + ex, center.y - ex),
                 mk(center.x + ex, center.y + ex), mk(center.x - ex, center.y + ex));
    }

    void AcheronUI::drawImage(Rect r, u32 bindlessTexIdx, f32 radius, Color tint, Color border, f32 borderW)
    {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        const Vec2 c = r.center();
        const Vec2 h{ r.w * 0.5f, r.h * 0.5f };
        const u32 flg = 2u | ((bindlessTexIdx & 0xFFu) << 8u);
        auto mk = [&](f32 px, f32 py, f32 u, f32 v) -> UiVertex {
            return UiVertex{
                { px, py }, { u, v },
                { tint.r, tint.g, tint.b, tint.a },
                { tint.r, tint.g, tint.b, tint.a },
                { c.x, c.y, h.x, h.y },
                { radius, borderW, 0.0f, 0.0f },
                { border.r, border.g, border.b, border.a },
                flg
            };
        };
        emitQuad(mk(r.x, r.y, 0, 0), mk(r.right(), r.y, 1, 0), mk(r.right(), r.bottom(), 1, 1), mk(r.x, r.bottom(), 0, 1));
    }

    void AcheronUI::drawTriangle(Vec2 a, Vec2 b, Vec2 c, Color col)
    {
        auto mk = [&](Vec2 p) -> UiVertex {
            return UiVertex{ { p.x, p.y }, { 0, 0 }, { col.r, col.g, col.b, col.a }, { col.r, col.g, col.b, col.a },
                             { 0, 0, 1, 1 }, { 0, 0, 0, 1.0f }, { 0, 0, 0, 0 }, 5u };
        };
        emitTri(mk(a), mk(b), mk(c));
    }

    void AcheronUI::drawLine(Vec2 a, Vec2 b, f32 thickness, Color col)
    {
        const Vec2 d = b - a;
        const f32 len = d.length();
        if (len < 0.01f) return;
        const Vec2 n{ -d.y / len, d.x / len };
        const f32 half = thickness * 0.5f;
        const f32 aa = 0.85f;

        auto mk = [&](Vec2 p, f32 edgeAlpha) -> UiVertex {
            return UiVertex{ { p.x, p.y }, { 0, 0 }, { col.r, col.g, col.b, col.a }, { col.r, col.g, col.b, col.a },
                             { 0, 0, 1, 1 }, { 0, 0, 0, edgeAlpha }, { 0, 0, 0, 0 }, 5u };
        };
        // Core solid strip + 2 soft AA fringe strips
        const Vec2 aL = a + n * half, aR = a - n * half;
        const Vec2 bL = b + n * half, bR = b - n * half;
        emitQuad(mk(aL, 1.0f), mk(bL, 1.0f), mk(bR, 1.0f), mk(aR, 1.0f));
        emitQuad(mk(aL + n * aa, 0.0f), mk(bL + n * aa, 0.0f), mk(bL, 1.0f), mk(aL, 1.0f));
        emitQuad(mk(aR, 1.0f), mk(bR, 1.0f), mk(bR - n * aa, 0.0f), mk(aR - n * aa, 0.0f));
    }

    void AcheronUI::drawBezierWire(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, f32 thickness, Color col, bool glow)
    {
        constexpr int kSegs = 22;
        Vec2 prev = p0;
        for (int i = 1; i <= kSegs; ++i)
        {
            const f32 t = static_cast<f32>(i) / static_cast<f32>(kSegs);
            const f32 u = 1.0f - t;
            const Vec2 cur = p0 * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + p3 * (t * t * t);
            if (glow) drawLine(prev, cur, thickness * 3.0f, col.withAlpha(col.a * 0.24f));
            drawLine(prev, cur, thickness, col);
            prev = cur;
        }
    }

    void AcheronUI::drawChevron(Vec2 c, f32 sz, bool expanded, Color col)
    {
        const f32 h = sz * 0.45f;
        if (expanded)
            drawTriangle({ c.x - h, c.y - h * 0.55f }, { c.x + h, c.y - h * 0.55f }, { c.x, c.y + h * 0.75f }, col);
        else
            drawTriangle({ c.x - h * 0.5f, c.y - h }, { c.x + h * 0.75f, c.y }, { c.x - h * 0.5f, c.y + h }, col);
    }

    void AcheronUI::drawCheckmark(Vec2 c, f32 sz, Color col)
    {
        const f32 r = sz * 0.36f;
        drawLine({ c.x - r, c.y + 0.5f }, { c.x - r * 0.2f, c.y + r * 0.85f }, 2.1f, col);
        drawLine({ c.x - r * 0.2f, c.y + r * 0.85f }, { c.x + r * 1.1f, c.y - r * 0.85f }, 2.1f, col);
    }

    void AcheronUI::drawPlayIcon(Vec2 c, f32 sz, Color col)
    {
        const f32 h = sz * 0.5f;
        drawTriangle({ c.x - h * 0.65f, c.y - h }, { c.x + h * 0.9f, c.y }, { c.x - h * 0.65f, c.y + h }, col);
    }

    void AcheronUI::drawStopIcon(Vec2 c, f32 sz, Color col)
    {
        const f32 h = sz * 0.44f;
        drawRect({ c.x - h, c.y - h, h * 2.0f, h * 2.0f }, col, 1.5f);
    }

    void AcheronUI::drawPauseIcon(Vec2 c, f32 sz, Color col)
    {
        const f32 h = sz * 0.48f, w = sz * 0.26f, gap = sz * 0.16f;
        drawRect({ c.x - gap - w, c.y - h, w, h * 2.0f }, col, 1.0f);
        drawRect({ c.x + gap,     c.y - h, w, h * 2.0f }, col, 1.0f);
    }

    void AcheronUI::drawText(Vec2 pos, std::string_view text, FontId font, Color col)
    {
        if (text.empty() || !m_fonts.isBuilt()) return;
        const auto& f = m_fonts.face(font);
        f32 x = std::floor(pos.x);
        f32 y = std::floor(pos.y);

        for (usize i = 0; i < text.size(); ++i)
        {
            const u8 b = static_cast<u8>(text[i]);
            char c = text[i];
            if (b >= 0x80u)
            {
                if (b == 0xE2u && i + 2 < text.size())
                {
                    const u8 b1 = static_cast<u8>(text[i + 1]);
                    const u8 b2 = static_cast<u8>(text[i + 2]);
                    if (b1 == 0x80u && (b2 == 0x94u || b2 == 0x93u)) c = '-';
                    else if (b1 == 0x86u && b2 == 0x92u)             c = '>';
                    else                                             c = ' ';
                    i += 2;
                }
                else if (b == 0xC3u && i + 1 < text.size())
                {
                    c = (static_cast<u8>(text[i + 1]) == 0x97u) ? 'x' : ' ';
                    i += 1;
                }
                else continue;
            }
            if (c == '\n') { x = std::floor(pos.x); y += f.lineHeight; continue; }
            if (c == '\t') { x += f.glyph(' ').advance * 4.0f; continue; }
            const auto& g = f.glyph(c);
            if (c != ' ' && g.width > 0.0f && g.height > 0.0f)
            {
                const f32 gx0 = std::floor(x + g.bearingX);
                const f32 gy0 = std::floor(y + g.bearingY);
                const f32 gx1 = gx0 + g.width;
                const f32 gy1 = gy0 + g.height;
                auto mk = [&](f32 px, f32 py, f32 u, f32 v) -> UiVertex {
                    return UiVertex{
                        { px, py }, { u, v },
                        { col.r, col.g, col.b, col.a },
                        { col.r, col.g, col.b, col.a },
                        { 0, 0, 1, 1 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 },
                        1u
                    };
                };
                emitQuad(mk(gx0, gy0, g.u0, g.v0), mk(gx1, gy0, g.u1, g.v0),
                         mk(gx1, gy1, g.u1, g.v1), mk(gx0, gy1, g.u0, g.v1));
            }
            x += g.advance;
        }
    }

    void AcheronUI::drawTextAligned(Rect r, std::string_view text, FontId font, Color col, TextAlign align, f32 padX)
    {
        const Vec2 sz = m_fonts.measureText(font, text);
        const f32 ty = r.y + (r.h - m_fonts.lineHeight(font)) * 0.5f + 1.0f;
        f32 tx = r.x + padX;
        if (align == TextAlign::Center) tx = r.x + (r.w - sz.x) * 0.5f;
        else if (align == TextAlign::Right) tx = r.right() - sz.x - padX;
        drawText({ tx, ty }, text, font, col);
    }

    void AcheronUI::drawTextClipped(Rect r, std::string_view text, FontId font, Color col, f32 padX)
    {
        pushClipRect(r);
        drawTextAligned(r, text, font, col, TextAlign::Left, padX);
        popClipRect();
    }

    void AcheronUI::drawProgressBar(Rect r, f32 fraction, std::string_view overlay, Color barCol)
    {
        drawRect(r, Theme::bgInput, 4.0f, Theme::borderSubtle, 1.0f);
        const f32 fw = (r.w - 2.0f) * std::clamp(fraction, 0.0f, 1.0f);
        if (fw > 1.0f)
        {
            drawRectGrad({ r.x + 1.0f, r.y + 1.0f, fw, r.h - 2.0f }, barCol, barCol.brighten(0.75f), 3.0f);
        }
        if (!overlay.empty())
        {
            drawTextAligned(r, overlay, FontId::Small, Theme::textPrimary, TextAlign::Left, 6.0f);
        }
    }

    void AcheronUI::drawSparklineArea(Rect r, const f32* samples, usize count, usize offset, f32 maxVal, Color lineCol, Color fillCol)
    {
        drawRect(r, Theme::bgInput, 5.0f, Theme::borderSubtle, 1.0f);
        if (!samples || count < 2 || maxVal <= 1e-4f) return;

        // Subtle horizontal reference gridlines
        for (int g = 1; g <= 3; ++g)
        {
            const f32 gy = r.y + r.h * (static_cast<f32>(g) / 4.0f);
            drawLine({ r.x + 2, gy }, { r.right() - 2, gy }, 1.0f, Theme::borderSubtle.withAlpha(0.45f));
        }

        pushClipRect(r.inset(1.0f));
        const f32 stepX = (r.w - 4.0f) / static_cast<f32>(count - 1);
        Vec2 prevPt{};
        for (usize i = 0; i < count; ++i)
        {
            const f32 val = samples[(offset + i) % count];
            const f32 norm = std::clamp(val / maxVal, 0.0f, 1.0f);
            const Vec2 pt{ r.x + 2.0f + static_cast<f32>(i) * stepX, r.bottom() - 2.0f - norm * (r.h - 6.0f) };
            if (i > 0)
            {
                const Vec2 b0{ prevPt.x, r.bottom() - 1.0f };
                const Vec2 b1{ pt.x, r.bottom() - 1.0f };
                drawTriangle(prevPt, pt, b1, fillCol);
                drawTriangle(prevPt, b1, b0, fillCol);
                drawLine(prevPt, pt, 1.6f, lineCol);
            }
            prevPt = pt;
        }
        popClipRect();
    }

    // =========================================================================
    // Interactive Studio Widgets
    // =========================================================================
    bool AcheronUI::button(std::string_view idLabel, Rect r, std::string_view text, const ButtonStyle& style)
    {
        const u64 id = makeId(idLabel);
        const bool hov = !style.disabled && isHovered(r);
        if (hov) setCursor(CursorShape::Hand);

        bool clicked = false;
        if (hov && mousePressed(0)) m_activeId = id;
        if (m_activeId == id && mouseReleased(0))
        {
            if (hov) clicked = true;
            m_activeId = 0;
        }

        const bool down = (m_activeId == id && hov);
        Color top = style.fillTop, bot = style.fillBot;
        if (style.disabled) { top = top.withAlpha(0.45f); bot = bot.withAlpha(0.45f); }
        else if (down)      { top = style.activeCol; bot = style.activeCol; }
        else if (hov)       { top = style.hoverTop;  bot = style.hoverBot; }

        const Color bdr = (hov && !style.disabled) ? Theme::borderStrong : style.border;
        drawRectGrad(r, top, bot, style.radius, bdr, bdr.a > 0.01f ? 1.0f : 0.0f);
        drawTextAligned(r, text, style.font, style.disabled ? Theme::textMuted : style.textCol, TextAlign::Center, 4.0f);
        return clicked;
    }

    bool AcheronUI::toggleButton(std::string_view idLabel, Rect r, std::string_view text, bool active, Color activeAccent)
    {
        ButtonStyle st = active ? ButtonStyle::accent(activeAccent) : ButtonStyle{};
        return button(idLabel, r, text, st);
    }

    bool AcheronUI::checkbox(std::string_view idLabel, Rect r, std::string_view label, bool& value)
    {
        const u64 id = makeId(idLabel);
        const bool hov = isHovered(r);
        if (hov) setCursor(CursorShape::Hand);

        bool changed = false;
        if (hov && mousePressed(0))
        {
            value = !value;
            changed = true;
            m_activeId = id;
        }

        const f32 boxSz = 16.0f;
        const Rect box{ r.x + 2.0f, r.y + (r.h - boxSz) * 0.5f, boxSz, boxSz };
        if (value)
        {
            drawRectGrad(box, Theme::accentCyan, Theme::accentCyanDk, 4.0f, Theme::accentCyan.brighten(1.1f), 1.0f);
            drawCheckmark(box.center(), boxSz, Color::hex(0x091118));
        }
        else
        {
            drawRect(box, Theme::bgInput, 4.0f, hov ? Theme::borderStrong : Theme::borderSubtle, 1.0f);
        }

        if (!label.empty())
        {
            drawTextAligned({ box.right() + 7.0f, r.y, r.right() - box.right() - 7.0f, r.h },
                label, FontId::Regular, hov ? Theme::textPrimary : Theme::textSecondary, TextAlign::Left, 0.0f);
        }
        return changed;
    }

    bool AcheronUI::sliderFloat(std::string_view idLabel, Rect r, std::string_view label, f32& val, f32 minV, f32 maxV, const char* fmt)
    {
        const u64 id = makeId(idLabel);
        const bool hasLabel = !label.empty();
        const f32 labelW = hasLabel ? (std::min)(130.0f, r.w * 0.42f) : 0.0f;
        const Rect trackR{ r.x + labelW, r.y + 1.0f, (std::max)(40.0f, r.w - labelW), r.h - 2.0f };

        if (hasLabel)
        {
            drawTextClipped({ r.x, r.y, labelW - 4.0f, r.h }, label, FontId::Regular, Theme::textSecondary, 0.0f);
        }

        const bool hov = isHovered(trackR);
        if (hov || m_activeId == id) setCursor(CursorShape::ResizeEW);

        bool changed = false;
        if (hov && mousePressed(0)) m_activeId = id;
        if (m_activeId == id && mouseDown(0))
        {
            const f32 norm = std::clamp((m_mousePos.x - trackR.x) / (std::max)(1.0f, trackR.w), 0.0f, 1.0f);
            const f32 nv = minV + (maxV - minV) * norm;
            if (std::abs(nv - val) > 1e-6f) { val = nv; changed = true; }
        }

        const f32 frac = (maxV > minV) ? std::clamp((val - minV) / (maxV - minV), 0.0f, 1.0f) : 0.0f;
        drawRect(trackR, Theme::bgInput, 5.0f, (hov || m_activeId == id) ? Theme::accentCyan.withAlpha(0.75f) : Theme::borderSubtle, 1.0f);

        const f32 fillW = (trackR.w - 2.0f) * frac;
        if (fillW > 2.0f)
        {
            drawRectGrad({ trackR.x + 1.0f, trackR.y + 1.0f, fillW, trackR.h - 2.0f },
                Theme::accentAmber.withAlpha(0.45f), Theme::accentAmberDk.withAlpha(0.35f), 4.0f);
        }

        // Crisp glowing thumb bar
        const f32 thumbX = trackR.x + 4.0f + (trackR.w - 8.0f) * frac;
        drawRect({ thumbX - 2.5f, trackR.y + 3.0f, 5.0f, trackR.h - 6.0f },
            (m_activeId == id) ? Theme::accentCyan : Theme::accentAmber, 2.5f);

        char buf[64]{};
        std::snprintf(buf, sizeof(buf), fmt, val);
        drawTextAligned(trackR, buf, FontId::Small, Theme::textPrimary, TextAlign::Center, 4.0f);
        return changed;
    }

    bool AcheronUI::dragFloat(std::string_view idLabel, Rect r, std::string_view label, f32& val, f32 speed, f32 minV, f32 maxV, const char* fmt)
    {
        const u64 id = makeId(idLabel);
        const bool hasLabel = !label.empty();
        const f32 labelW = hasLabel ? (std::min)(126.0f, r.w * 0.42f) : 0.0f;
        const Rect fieldR{ r.x + labelW, r.y + 1.0f, (std::max)(36.0f, r.w - labelW), r.h - 2.0f };

        if (hasLabel)
        {
            drawTextClipped({ r.x, r.y, labelW - 4.0f, r.h }, label, FontId::Regular, Theme::textSecondary, 0.0f);
        }

        // Inline numeric typing mode (activated on double-click!)
        if (m_inlineNumEditId == id)
        {
            const bool stillEditing = (m_focusedInputId == id);
            (void)textInput(idLabel, fieldR, m_inlineNumEditBuf, "", FontId::Small);
            if (keyPressed(VK_RETURN) || (mousePressed(0) && !fieldR.contains(m_mousePos)) || !stillEditing)
            {
                char* endPtr = nullptr;
                const f32 parsed = std::strtof(m_inlineNumEditBuf.c_str(), &endPtr);
                bool changed = false;
                if (endPtr && endPtr != m_inlineNumEditBuf.c_str())
                {
                    val = std::clamp(parsed, minV, maxV);
                    changed = true;
                }
                m_inlineNumEditId = 0;
                m_focusedInputId  = 0;
                return changed;
            }
            if (keyPressed(VK_ESCAPE))
            {
                m_inlineNumEditId = 0;
                m_focusedInputId  = 0;
            }
            return false;
        }

        const bool hov = isHovered(fieldR);
        if (hov || m_activeId == id) setCursor(CursorShape::ResizeEW);

        bool changed = false;
        if (hov && mouseDoubleClicked())
        {
            char buf[48]{};
            std::snprintf(buf, sizeof(buf), "%.3f", val);
            m_inlineNumEditBuf = buf;
            m_inlineNumEditId  = id;
            m_focusedInputId   = id;
            m_textCaret        = m_inlineNumEditBuf.size();
            m_textSelStart     = 0;
            m_activeId         = 0;
            return false;
        }
        if (hov && mousePressed(0))
        {
            m_activeId = id;
            m_dragStartVal = val;
            m_dragStartMouseX = m_mousePos.x;
        }
        if (m_activeId == id && mouseDown(0))
        {
            const f32 mult = shiftDown() ? 0.2f : (ctrlDown() ? 4.0f : 1.0f);
            const f32 nv = std::clamp(m_dragStartVal + (m_mousePos.x - m_dragStartMouseX) * speed * mult, minV, maxV);
            if (std::abs(nv - val) > 1e-6f) { val = nv; changed = true; }
        }

        drawRect(fieldR, Theme::bgInput, 4.0f, (hov || m_activeId == id) ? Theme::accentCyan.withAlpha(0.7f) : Theme::borderSubtle, 1.0f);
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), fmt, val);
        drawTextAligned(fieldR, buf, FontId::Small, Theme::textPrimary, TextAlign::Center, 4.0f);
        return changed;
    }

    bool AcheronUI::vec3Control(std::string_view idLabel, Rect r, std::string_view label, Vec3& v, f32 speed, f32 resetVal)
    {
        bool changed = false;
        pushId(idLabel);
        const f32 lblW = (std::min)(76.0f, r.w * 0.26f);
        drawTextClipped({ r.x, r.y, lblW - 2.0f, r.h }, label, FontId::Regular, Theme::textSecondary, 0.0f);

        const f32 remW = (std::max)(90.0f, r.w - lblW);
        const f32 gap = 4.0f;
        const f32 cellW = (remW - gap * 2.0f) / 3.0f;
        const f32 btnW = 18.0f;

        auto axis = [&](int idx, const char* ax, f32& val, Color c) {
            const f32 cx = r.x + lblW + static_cast<f32>(idx) * (cellW + gap);
            ButtonStyle bs = ButtonStyle::accent(c);
            bs.radius = 4.0f;
            bs.font = FontId::Small;
            if (button(ax, { cx, r.y + 1.0f, btnW, r.h - 2.0f }, ax, bs))
            {
                val = resetVal;
                changed = true;
            }
            if (dragFloat(std::string("d_") + ax, { cx + btnW + 2.0f, r.y, cellW - btnW - 2.0f, r.h }, "", val, speed, -1000.0f, 1000.0f, "%.2f"))
                changed = true;
        };

        axis(0, "X", v.x, Color::hex(0xC8323B));
        axis(1, "Y", v.y, Color::hex(0x289B4D));
        axis(2, "Z", v.z, Color::hex(0x2B72D6));

        popId();
        return changed;
    }

    std::string AcheronUI::getClipboardText() const
    {
        std::string out;
        if (!OpenClipboard(m_hwnd)) return out;
        if (HANDLE h = GetClipboardData(CF_TEXT))
        {
            if (const char* p = static_cast<const char*>(GlobalLock(h)))
            {
                out = p;
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
        return out;
    }

    void AcheronUI::setClipboardText(const std::string& text) const
    {
        if (!OpenClipboard(m_hwnd)) return;
        EmptyClipboard();
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
        if (hMem)
        {
            if (void* dst = GlobalLock(hMem))
            {
                std::memcpy(dst, text.c_str(), text.size() + 1);
                GlobalUnlock(hMem);
                SetClipboardData(CF_TEXT, hMem);
            }
        }
        CloseClipboard();
    }

    bool AcheronUI::textInput(std::string_view idLabel, Rect r, std::string& text, std::string_view placeholder, FontId font)
    {
        const u64 id = makeId(idLabel);
        const bool hov = isHovered(r);
        if (hov) setCursor(CursorShape::IBeam);

        if (hov && mousePressed(0))
        {
            m_focusedInputId = id;
            m_textCaret      = m_fonts.charIndexAtX(font, text, m_mousePos.x - (r.x + 7.0f));
            m_textSelStart   = m_textCaret;
            if (mouseDoubleClicked()) { m_textSelStart = 0; m_textCaret = text.size(); }
        }
        else if (m_focusedInputId == id && mousePressed(0) && !hov)
        {
            m_focusedInputId = 0;
        }

        const bool focused = (m_focusedInputId == id);
        bool changed = false;

        if (focused)
        {
            m_textCaret    = (std::min)(m_textCaret, text.size());
            m_textSelStart = (std::min)(m_textSelStart, text.size());
            auto deleteSel = [&]() -> bool {
                if (m_textCaret == m_textSelStart) return false;
                const usize lo = (std::min)(m_textCaret, m_textSelStart);
                const usize hi = (std::max)(m_textCaret, m_textSelStart);
                text.erase(lo, hi - lo);
                m_textCaret = m_textSelStart = lo;
                changed = true;
                return true;
            };

            if (ctrlDown() && keyPressed('A')) { m_textSelStart = 0; m_textCaret = text.size(); }
            if (ctrlDown() && keyPressed('C') && m_textCaret != m_textSelStart)
            {
                const usize lo = (std::min)(m_textCaret, m_textSelStart);
                const usize hi = (std::max)(m_textCaret, m_textSelStart);
                setClipboardText(text.substr(lo, hi - lo));
            }
            if (ctrlDown() && keyPressed('V'))
            {
                deleteSel();
                std::string clip = getClipboardText();
                std::erase_if(clip, [](char c) { return c == '\r' || c == '\n'; });
                text.insert(m_textCaret, clip);
                m_textCaret += clip.size();
                m_textSelStart = m_textCaret;
                changed = true;
            }
            if (keyPressed(VK_LEFT))
            {
                if (m_textCaret > 0) --m_textCaret;
                if (!shiftDown()) m_textSelStart = m_textCaret;
            }
            if (keyPressed(VK_RIGHT))
            {
                if (m_textCaret < text.size()) ++m_textCaret;
                if (!shiftDown()) m_textSelStart = m_textCaret;
            }
            if (keyPressed(VK_HOME)) { m_textCaret = 0; if (!shiftDown()) m_textSelStart = 0; }
            if (keyPressed(VK_END))  { m_textCaret = text.size(); if (!shiftDown()) m_textSelStart = m_textCaret; }
            if (keyPressed(VK_BACK))
            {
                if (!deleteSel() && m_textCaret > 0)
                {
                    text.erase(m_textCaret - 1, 1);
                    --m_textCaret;
                    m_textSelStart = m_textCaret;
                    changed = true;
                }
            }
            if (keyPressed(VK_DELETE))
            {
                if (!deleteSel() && m_textCaret < text.size())
                {
                    text.erase(m_textCaret, 1);
                    changed = true;
                }
            }
            if (!m_charInput.empty() && !ctrlDown())
            {
                deleteSel();
                text.insert(m_textCaret, m_charInput);
                m_textCaret += m_charInput.size();
                m_textSelStart = m_textCaret;
                changed = true;
            }
        }

        drawRect(r, Theme::bgInput, 4.0f, focused ? Theme::borderFocus : (hov ? Theme::borderStrong : Theme::borderSubtle), 1.0f);
        pushClipRect(r.inset(4.0f, 1.0f));

        const f32 ty = r.y + (r.h - m_fonts.lineHeight(font)) * 0.5f + 1.0f;
        const f32 tx = r.x + 7.0f;

        if (focused && m_textCaret != m_textSelStart)
        {
            const usize lo = (std::min)(m_textCaret, m_textSelStart);
            const usize hi = (std::max)(m_textCaret, m_textSelStart);
            const f32 sx0 = tx + m_fonts.measureText(font, std::string_view(text).substr(0, lo)).x;
            const f32 sx1 = tx + m_fonts.measureText(font, std::string_view(text).substr(0, hi)).x;
            drawRect({ sx0, r.y + 3.0f, (std::max)(2.0f, sx1 - sx0), r.h - 6.0f }, Theme::accentCyan.withAlpha(0.32f), 2.0f);
        }

        if (text.empty() && !placeholder.empty())
            drawText({ tx, ty }, placeholder, font, Theme::textMuted);
        else
            drawText({ tx, ty }, text, font, Theme::textPrimary);

        if (focused && (static_cast<int>(m_elapsedTime * 2.2f) & 1) == 0)
        {
            const f32 cx = tx + m_fonts.measureText(font, std::string_view(text).substr(0, (std::min)(m_textCaret, text.size()))).x;
            drawRect({ cx, r.y + 4.0f, 1.6f, r.h - 8.0f }, Theme::accentCyan, 0.5f);
        }
        popClipRect();
        return changed;
    }

    bool AcheronUI::codeEditor(std::string_view idLabel, Rect r, std::string& text, bool syntaxHighlight, bool* outCtrlS)
    {
        const u64 id = makeId(idLabel);
        const bool hov = isHovered(r);
        if (hov) setCursor(CursorShape::IBeam);
        if (outCtrlS) *outCtrlS = false;

        // Split into line spans for crisp gutter, hit-testing & syntax highlighting
        struct LineSpan { usize start; usize len; };
        std::vector<LineSpan> lines;
        {
            usize pos = 0;
            while (true)
            {
                const usize nl = text.find('\n', pos);
                if (nl == std::string::npos) { lines.push_back({ pos, text.size() - pos }); break; }
                lines.push_back({ pos, nl - pos });
                pos = nl + 1;
            }
        }

        const f32 lineH = m_fonts.lineHeight(FontId::Mono);
        const f32 gutterW = 42.0f;
        f32& scrollY = m_codeScrollY[id];
        const f32 contentH = static_cast<f32>(lines.size()) * lineH + 24.0f;
        const f32 maxScroll = (std::max)(0.0f, contentH - r.h);
        if (hov && std::abs(m_wheelDelta) > 0.001f)
            scrollY = std::clamp(scrollY - m_wheelDelta * lineH * 3.0f, 0.0f, maxScroll);
        scrollY = std::clamp(scrollY, 0.0f, maxScroll);

        const Rect codeRect{ r.x + gutterW, r.y, r.w - gutterW - 10.0f, r.h };

        if (hov && mousePressed(0))
        {
            m_focusedInputId = id;
            const i32 clickedLine = std::clamp(static_cast<i32>((m_mousePos.y - (r.y + 6.0f) + scrollY) / lineH),
                0, static_cast<i32>(lines.size()) - 1);
            const auto& ls = lines[static_cast<usize>(clickedLine)];
            const std::string_view lineView(text.data() + ls.start, ls.len);
            const usize col = m_fonts.charIndexAtX(FontId::Mono, lineView, m_mousePos.x - (codeRect.x + 8.0f));
            m_textCaret = m_textSelStart = ls.start + col;
        }
        else if (m_focusedInputId == id && mousePressed(0) && !hov)
        {
            m_focusedInputId = 0;
        }

        const bool focused = (m_focusedInputId == id);
        bool changed = false;

        if (focused)
        {
            m_textCaret    = (std::min)(m_textCaret, text.size());
            m_textSelStart = (std::min)(m_textSelStart, text.size());
            if (ctrlDown() && keyPressed('S') && outCtrlS) *outCtrlS = true;
            if (ctrlDown() && keyPressed('A')) { m_textSelStart = 0; m_textCaret = text.size(); }
            if (ctrlDown() && keyPressed('C') && m_textCaret != m_textSelStart)
            {
                const usize lo = (std::min)(m_textCaret, m_textSelStart);
                const usize hi = (std::max)(m_textCaret, m_textSelStart);
                setClipboardText(text.substr(lo, hi - lo));
            }
            if (ctrlDown() && keyPressed('V'))
            {
                if (m_textCaret != m_textSelStart)
                {
                    const usize lo = (std::min)(m_textCaret, m_textSelStart);
                    const usize hi = (std::max)(m_textCaret, m_textSelStart);
                    text.erase(lo, hi - lo);
                    m_textCaret = m_textSelStart = lo;
                }
                std::string clip = getClipboardText();
                std::erase(clip, '\r');
                text.insert(m_textCaret, clip);
                m_textCaret += clip.size();
                m_textSelStart = m_textCaret;
                changed = true;
            }
            if (keyPressed(VK_RETURN))
            {
                text.insert(m_textCaret, 1, '\n');
                ++m_textCaret; m_textSelStart = m_textCaret; changed = true;
            }
            if (keyPressed(VK_TAB))
            {
                text.insert(m_textCaret, "    ");
                m_textCaret += 4; m_textSelStart = m_textCaret; changed = true;
            }
            if (keyPressed(VK_BACK))
            {
                if (m_textCaret != m_textSelStart)
                {
                    const usize lo = (std::min)(m_textCaret, m_textSelStart);
                    const usize hi = (std::max)(m_textCaret, m_textSelStart);
                    text.erase(lo, hi - lo);
                    m_textCaret = m_textSelStart = lo;
                    changed = true;
                }
                else if (m_textCaret > 0)
                {
                    text.erase(m_textCaret - 1, 1);
                    --m_textCaret; m_textSelStart = m_textCaret; changed = true;
                }
            }
            if (keyPressed(VK_DELETE) && m_textCaret < text.size())
            {
                text.erase(m_textCaret, 1); changed = true;
            }
            if (keyPressed(VK_LEFT) && m_textCaret > 0) { --m_textCaret; if (!shiftDown()) m_textSelStart = m_textCaret; }
            if (keyPressed(VK_RIGHT) && m_textCaret < text.size()) { ++m_textCaret; if (!shiftDown()) m_textSelStart = m_textCaret; }
            if (!m_charInput.empty() && !ctrlDown())
            {
                text.insert(m_textCaret, m_charInput);
                m_textCaret += m_charInput.size();
                m_textSelStart = m_textCaret;
                changed = true;
            }
        }

        // Rebuild line spans if edited
        if (changed)
        {
            lines.clear();
            usize pos = 0;
            while (true)
            {
                const usize nl = text.find('\n', pos);
                if (nl == std::string::npos) { lines.push_back({ pos, text.size() - pos }); break; }
                lines.push_back({ pos, nl - pos });
                pos = nl + 1;
            }
        }

        // Background + Line Gutter
        drawRect(r, Color::hex(0x0A0D13), 5.0f, focused ? Theme::borderFocus : Theme::borderSubtle, 1.0f);
        drawRect({ r.x + 1.0f, r.y + 1.0f, gutterW - 1.0f, r.h - 2.0f }, Color::hex(0x0E121B), 4.0f);
        drawLine({ r.x + gutterW, r.y + 2.0f }, { r.x + gutterW, r.bottom() - 2.0f }, 1.0f, Theme::borderSubtle);

        pushClipRect(r.inset(2.0f));
        const f32 baseY = r.y + 6.0f - scrollY;
        const f32 codeX = codeRect.x + 8.0f;

        for (usize li = 0; li < lines.size(); ++li)
        {
            const f32 ly = baseY + static_cast<f32>(li) * lineH;
            if (ly + lineH < r.y || ly > r.bottom()) continue;

            const auto& ls = lines[li];
            const bool caretOnLine = focused && m_textCaret >= ls.start && m_textCaret <= ls.start + ls.len;
            if (caretOnLine)
            {
                drawRect({ codeRect.x + 1.0f, ly - 1.0f, codeRect.w - 2.0f, lineH }, Color::hex(0x161D2B), 0.0f);
            }

            // Line number in gutter
            char numBuf[16]{};
            std::snprintf(numBuf, sizeof(numBuf), "%3zu", li + 1);
            drawText({ r.x + 6.0f, ly }, numBuf, FontId::Mono, caretOnLine ? Theme::accentAmber : Theme::textMuted);

            const std::string_view sv(text.data() + ls.start, ls.len);
            if (!syntaxHighlight)
            {
                drawText({ codeX, ly }, sv, FontId::Mono, Theme::textPrimary);
            }
            else
            {
                // Syntax-highlighted rendering per token
                f32 cx = codeX;
                usize i = 0;
                const usize n = sv.size();
                while (i < n)
                {
                    if (sv[i] == '/' && i + 1 < n && sv[i + 1] == '/')
                    {
                        const auto rem = sv.substr(i);
                        drawText({ cx, ly }, rem, FontId::Mono, Color::hex(0x63738D));
                        break;
                    }
                    if (sv[i] == '"')
                    {
                        usize j = i + 1;
                        while (j < n && sv[j] != '"') { if (sv[j] == '\\' && j + 1 < n) ++j; ++j; }
                        if (j < n) ++j;
                        const auto tok = sv.substr(i, j - i);
                        drawText({ cx, ly }, tok, FontId::Mono, Color::hex(0x34D399));
                        cx += m_fonts.measureText(FontId::Mono, tok).x;
                        i = j;
                        continue;
                    }
                    if (std::isdigit(static_cast<unsigned char>(sv[i])))
                    {
                        usize j = i;
                        while (j < n && (std::isdigit(static_cast<unsigned char>(sv[j])) || sv[j] == '.')) ++j;
                        const auto tok = sv.substr(i, j - i);
                        drawText({ cx, ly }, tok, FontId::Mono, Color::hex(0x38BDF8));
                        cx += m_fonts.measureText(FontId::Mono, tok).x;
                        i = j;
                        continue;
                    }
                    if (std::isalpha(static_cast<unsigned char>(sv[i])) || sv[i] == '_')
                    {
                        usize j = i;
                        while (j < n && (std::isalnum(static_cast<unsigned char>(sv[j])) || sv[j] == '_')) ++j;
                        const auto tok = sv.substr(i, j - i);
                        Color tc = Theme::textPrimary;
                        if (isKeyword(tok))       tc = Color::hex(0xF59E0B);
                        else if (isApiIdent(tok)) tc = Color::hex(0x22D3EE);
                        drawText({ cx, ly }, tok, FontId::Mono, tc);
                        cx += m_fonts.measureText(FontId::Mono, tok).x;
                        i = j;
                        continue;
                    }
                    const auto ch = sv.substr(i, 1);
                    const Color sc = (sv[i] == '{' || sv[i] == '}' || sv[i] == '(' || sv[i] == ')')
                        ? Color::hex(0xA78BFA) : Theme::textSecondary;
                    drawText({ cx, ly }, ch, FontId::Mono, sc);
                    cx += m_fonts.measureText(FontId::Mono, ch).x;
                    ++i;
                }
            }

            if (caretOnLine && (static_cast<int>(m_elapsedTime * 2.2f) & 1) == 0)
            {
                const usize col = m_textCaret - ls.start;
                const f32 caretX = codeX + m_fonts.measureText(FontId::Mono, sv.substr(0, col)).x;
                drawRect({ caretX, ly + 1.0f, 1.8f, lineH - 2.0f }, Theme::accentCyan, 0.5f);
            }
        }
        popClipRect();

        // Scrollbar thumb
        if (maxScroll > 1.0f)
        {
            const f32 barH = (std::max)(24.0f, r.h * (r.h / contentH));
            const f32 barY = r.y + 2.0f + (r.h - 4.0f - barH) * (scrollY / maxScroll);
            drawRect({ r.right() - 7.0f, barY, 5.0f, barH }, Theme::borderStrong, 2.5f);
        }
        return changed;
    }

    bool AcheronUI::comboBox(std::string_view idLabel, Rect r, std::string_view label, const std::vector<std::string>& items, i32& selectedIdx)
    {
        const u64 id = makeId(idLabel);
        const bool hasLabel = !label.empty();
        const f32 labelW = hasLabel ? (std::min)(126.0f, r.w * 0.40f) : 0.0f;
        const Rect boxR{ r.x + labelW, r.y + 1.0f, (std::max)(60.0f, r.w - labelW), r.h - 2.0f };

        if (hasLabel)
            drawTextClipped({ r.x, r.y, labelW - 4.0f, r.h }, label, FontId::Regular, Theme::textSecondary, 0.0f);

        const bool hov = isHovered(boxR);
        if (hov) setCursor(CursorShape::Hand);

        if (hov && mousePressed(0))
        {
            if (isPopupOpen(id)) closePopup(id);
            else openPopup(id, { boxR.x, boxR.bottom() + 2.0f });
        }

        const bool open = isPopupOpen(id);
        drawRectGrad(boxR, Theme::bgSurface, Theme::bgPanelDeep, 4.0f, open ? Theme::borderFocus : (hov ? Theme::borderStrong : Theme::borderSubtle), 1.0f);

        const std::string preview = (selectedIdx >= 0 && static_cast<usize>(selectedIdx) < items.size())
            ? items[static_cast<usize>(selectedIdx)] : "(None)";
        drawTextClipped({ boxR.x + 2.0f, boxR.y, boxR.w - 22.0f, boxR.h }, preview, FontId::Regular, Theme::textPrimary, 6.0f);
        drawChevron({ boxR.right() - 12.0f, boxR.center().y }, 9.0f, true, Theme::textSecondary);

        bool changed = false;
        if (open)
        {
            const f32 itemH = 24.0f;
            const f32 popH = (std::min)(260.0f, static_cast<f32>((std::max)(static_cast<usize>(1), items.size())) * itemH + 8.0f);
            f32 py = m_popupAnchor.y;
            if (py + popH > m_screenH - 8.0f) py = (std::max)(8.0f, boxR.y - popH - 2.0f);
            const Rect popR{ m_popupAnchor.x, py, (std::max)(boxR.w, 160.0f), popH };

            // Capture pointer to selectedIdx carefully: since comboBox executes during frame, we defer visual popup draw
            // and apply clicks directly on Popup layer!
            i32* pSel = &selectedIdx;
            // Check click immediately against popup rect so return value updates cleanly on this frame!
            m_activePopupRect = popR;
            const auto itemsCopy = items;
            f32& scr = m_scrollOffsets[id ^ 0x9E3779B9ull];
            const f32 totalH = static_cast<f32>(itemsCopy.size()) * itemH;
            const f32 maxScr = (std::max)(0.0f, totalH - (popH - 8.0f));
            if (popR.contains(m_mousePos) && std::abs(m_wheelDelta) > 0.001f)
                scr = std::clamp(scr - m_wheelDelta * itemH * 2.5f, 0.0f, maxScr);

            for (usize i = 0; i < itemsCopy.size(); ++i)
            {
                const Rect ir{ popR.x + 4.0f, popR.y + 4.0f + static_cast<f32>(i) * itemH - scr, popR.w - 8.0f, itemH };
                if (ir.bottom() < popR.y + 4.0f || ir.y > popR.bottom() - 4.0f) continue;
                if (ir.contains(m_mousePos) && mousePressed(0) && !m_popupOpenedThisFrame)
                {
                    *pSel = static_cast<i32>(i);
                    changed = true;
                    closePopup(id);
                    break;
                }
            }

            const i32 curVal = *pSel;
            deferPopupDraw([this, popR, itemsCopy, curVal, itemH, scr]() {
                m_activePopupRect = popR;
                drawRectGrad(popR, Theme::bgElevated, Theme::bgPanel, 6.0f, Theme::borderStrong, 1.0f, 12.0f);
                pushClipRect(popR.inset(3.0f));
                for (usize i = 0; i < itemsCopy.size(); ++i)
                {
                    const Rect ir{ popR.x + 4.0f, popR.y + 4.0f + static_cast<f32>(i) * itemH - scr, popR.w - 8.0f, itemH };
                    if (ir.bottom() < popR.y || ir.y > popR.bottom()) continue;
                    const bool isHov = ir.contains(m_mousePos);
                    const bool isSel = (static_cast<i32>(i) == curVal);
                    if (isHov || isSel)
                        drawRect(ir, isHov ? Theme::accentCyanDk.withAlpha(0.65f) : Theme::bgSurfaceHover, 4.0f);
                    drawTextClipped(ir, itemsCopy[i], isSel ? FontId::Bold : FontId::Regular,
                        isSel ? Theme::accentCyan : Theme::textPrimary, 8.0f);
                }
                popClipRect();
            });
        }
        return changed;
    }

    void AcheronUI::drawHsvColorPickerPopup(u64 popupId, Vec2 anchor, Vec3& rgb, f32* optAlpha)
    {
        const f32 pw = 236.0f;
        const f32 ph = optAlpha ? 248.0f : 222.0f;
        f32 px = std::clamp(anchor.x, 8.0f, m_screenW - pw - 8.0f);
        f32 py = anchor.y;
        if (py + ph > m_screenH - 8.0f) py = (std::max)(8.0f, anchor.y - ph - 26.0f);
        const Rect popR{ px, py, pw, ph };
        m_activePopupRect = popR;

        if (m_pickerColorId != popupId)
        {
            rgbToHsv(rgb, m_pickerHue, m_pickerSat, m_pickerVal);
            m_pickerColorId = popupId;
        }

        const Rect svRect{ px + 12.0f, py + 12.0f, pw - 24.0f, 138.0f };
        const Rect hueRect{ px + 12.0f, svRect.bottom() + 10.0f, pw - 24.0f, 18.0f };

        const u64 svId  = popupId ^ 0x1111ull;
        const u64 hueId = popupId ^ 0x2222ull;
        if (svRect.contains(m_mousePos) && mousePressed(0)) m_activeId = svId;
        if (hueRect.contains(m_mousePos) && mousePressed(0)) m_activeId = hueId;

        if (m_activeId == svId && mouseDown(0))
        {
            m_pickerSat = std::clamp((m_mousePos.x - svRect.x) / svRect.w, 0.0f, 1.0f);
            m_pickerVal = std::clamp(1.0f - (m_mousePos.y - svRect.y) / svRect.h, 0.0f, 1.0f);
            rgb = hsvToRgb(m_pickerHue, m_pickerSat, m_pickerVal);
        }
        if (m_activeId == hueId && mouseDown(0))
        {
            m_pickerHue = std::clamp((m_mousePos.x - hueRect.x) / hueRect.w, 0.0f, 0.999f);
            rgb = hsvToRgb(m_pickerHue, m_pickerSat, m_pickerVal);
        }

        if (optAlpha)
        {
            const Rect alpR{ px + 12.0f, hueRect.bottom() + 8.0f, pw - 24.0f, 18.0f };
            const u64 alpId = popupId ^ 0x3333ull;
            if (alpR.contains(m_mousePos) && mousePressed(0)) m_activeId = alpId;
            if (m_activeId == alpId && mouseDown(0))
                *optAlpha = std::clamp((m_mousePos.x - alpR.x) / alpR.w, 0.0f, 1.0f);
        }

        const f32 hSnap = m_pickerHue, sSnap = m_pickerSat, vSnap = m_pickerVal;
        const Vec3 rgbSnap = rgb;
        const bool hasA = (optAlpha != nullptr);
        const f32 aSnap = optAlpha ? *optAlpha : 1.0f;

        deferPopupDraw([this, popR, svRect, hueRect, hSnap, sSnap, vSnap, rgbSnap, hasA, aSnap]() {
            m_activePopupRect = popR;
            drawRectGrad(popR, Theme::bgElevated, Theme::bgPanel, 8.0f, Theme::borderStrong, 1.0f, 14.0f);

            // Mode 3: GPU HSV Saturation-Value Square
            auto emitModeQuad = [&](Rect q, u32 mode, f32 extra) {
                const Vec2 c = q.center();
                const Vec2 h{ q.w * 0.5f, q.h * 0.5f };
                auto mk = [&](f32 x, f32 y) -> UiVertex {
                    return UiVertex{ { x, y }, { 0, 0 }, { 1, 1, 1, 1 }, { 1, 1, 1, 1 },
                                     { c.x, c.y, h.x, h.y }, { 4.0f, 0.0f, 0.0f, extra }, { 0, 0, 0, 0 }, mode };
                };
                emitQuad(mk(q.x, q.y), mk(q.right(), q.y), mk(q.right(), q.bottom()), mk(q.x, q.bottom()));
            };

            emitModeQuad(svRect, 3u, hSnap);
            drawRect(svRect, Theme::transparent, 4.0f, Theme::borderStrong, 1.0f);
            drawCircle({ svRect.x + sSnap * svRect.w, svRect.y + (1.0f - vSnap) * svRect.h }, 6.0f,
                Theme::transparent, Color::hex(0xFFFFFF), 2.0f, 3.0f);

            // Mode 4: GPU HSV Hue Bar
            emitModeQuad(hueRect, 4u, 0.0f);
            drawRect(hueRect, Theme::transparent, 4.0f, Theme::borderStrong, 1.0f);
            drawRect({ hueRect.x + hSnap * hueRect.w - 2.5f, hueRect.y - 1.0f, 5.0f, hueRect.h + 2.0f },
                Color::hex(0xFFFFFF), 2.0f, Color::hex(0x000000), 1.0f);

            f32 infoY = hueRect.bottom() + 10.0f;
            if (hasA)
            {
                const Rect alpR{ popR.x + 12.0f, hueRect.bottom() + 8.0f, popR.w - 24.0f, 18.0f };
                drawProgressBar(alpR, aSnap, std::format("Alpha: {:.2f}", aSnap), Theme::accentCyan);
                infoY = alpR.bottom() + 8.0f;
            }

            // Preview swatch + RGB hex readout
            drawRect({ popR.x + 12.0f, infoY, 32.0f, 22.0f }, Color::rgba(rgbSnap.x, rgbSnap.y, rgbSnap.z, aSnap), 4.0f, Theme::borderStrong, 1.0f);
            char hexBuf[48]{};
            std::snprintf(hexBuf, sizeof(hexBuf), "#%02X%02X%02X  (%.2f, %.2f, %.2f)",
                static_cast<u32>(std::clamp(rgbSnap.x * 255.0f, 0.0f, 255.0f)),
                static_cast<u32>(std::clamp(rgbSnap.y * 255.0f, 0.0f, 255.0f)),
                static_cast<u32>(std::clamp(rgbSnap.z * 255.0f, 0.0f, 255.0f)),
                rgbSnap.x, rgbSnap.y, rgbSnap.z);
            drawTextAligned({ popR.x + 50.0f, infoY, popR.w - 60.0f, 22.0f }, hexBuf, FontId::Mono, Theme::textSecondary, TextAlign::Left, 0.0f);
        });
    }

    bool AcheronUI::colorSwatch3(std::string_view idLabel, Rect r, std::string_view label, Vec3& rgb)
    {
        const u64 id = makeId(idLabel);
        const f32 lblW = !label.empty() ? (std::min)(126.0f, r.w * 0.42f) : 0.0f;
        const Rect swR{ r.x + lblW, r.y + 2.0f, (std::max)(44.0f, r.w - lblW), r.h - 4.0f };

        if (!label.empty())
            drawTextClipped({ r.x, r.y, lblW - 4.0f, r.h }, label, FontId::Regular, Theme::textSecondary, 0.0f);

        const bool hov = isHovered(swR);
        if (hov) setCursor(CursorShape::Hand);
        if (hov && mousePressed(0))
        {
            if (isPopupOpen(id)) closePopup(id);
            else openPopup(id, { swR.x, swR.bottom() + 4.0f });
        }

        drawRect(swR, Color::rgba(rgb.x, rgb.y, rgb.z, 1.0f), 4.0f, hov ? Theme::textPrimary : Theme::borderStrong, 1.0f);

        const Vec3 before = rgb;
        if (isPopupOpen(id)) drawHsvColorPickerPopup(id, m_popupAnchor, rgb, nullptr);
        return (rgb - before).lengthSq() > 1e-8f;
    }

    bool AcheronUI::colorSwatch4(std::string_view idLabel, Rect r, std::string_view label, Vec4& rgba)
    {
        const u64 id = makeId(idLabel);
        const f32 lblW = !label.empty() ? (std::min)(126.0f, r.w * 0.42f) : 0.0f;
        const Rect swR{ r.x + lblW, r.y + 2.0f, (std::max)(44.0f, r.w - lblW), r.h - 4.0f };

        if (!label.empty())
            drawTextClipped({ r.x, r.y, lblW - 4.0f, r.h }, label, FontId::Regular, Theme::textSecondary, 0.0f);

        const bool hov = isHovered(swR);
        if (hov) setCursor(CursorShape::Hand);
        if (hov && mousePressed(0))
        {
            if (isPopupOpen(id)) closePopup(id);
            else openPopup(id, { swR.x, swR.bottom() + 4.0f });
        }

        drawRect(swR, Color::rgba(rgba.x, rgba.y, rgba.z, rgba.w), 4.0f, hov ? Theme::textPrimary : Theme::borderStrong, 1.0f);

        Vec3 rgb{ rgba.x, rgba.y, rgba.z };
        f32 a = rgba.w;
        if (isPopupOpen(id)) drawHsvColorPickerPopup(id, m_popupAnchor, rgb, &a);
        const bool changed = (std::abs(rgb.x - rgba.x) + std::abs(rgb.y - rgba.y) + std::abs(rgb.z - rgba.z) + std::abs(a - rgba.w)) > 1e-5f;
        rgba = { rgb.x, rgb.y, rgb.z, a };
        return changed;
    }

    bool AcheronUI::collapsingHeader(std::string_view idLabel, Rect r, std::string_view title, bool defaultOpen, Color accent)
    {
        const u64 id = makeId(idLabel);
        bool& open = collapseState(id, defaultOpen);
        const bool hov = isHovered(r);
        if (hov) setCursor(CursorShape::Hand);
        if (hov && mousePressed(0)) open = !open;

        drawRectGrad(r, hov ? Theme::bgSurfaceHover : Theme::bgHeaderTop, Theme::bgHeaderBot, 4.0f, Theme::borderSubtle, 1.0f);
        // Left accent stripe
        drawRect({ r.x + 1.0f, r.y + 3.0f, 3.0f, r.h - 6.0f }, accent, 1.5f);
        drawChevron({ r.x + 15.0f, r.center().y }, 9.0f, open, Theme::textSecondary);
        drawTextAligned({ r.x + 24.0f, r.y, r.w - 28.0f, r.h }, title, FontId::Bold, Theme::textPrimary, TextAlign::Left, 0.0f);
        return open;
    }

    f32 AcheronUI::beginScrollArea(std::string_view idLabel, Rect viewportRect, f32 contentHeight)
    {
        const u64 id = makeId(idLabel);
        f32& scr = scrollState(id);
        const f32 maxScr = (std::max)(0.0f, contentHeight - viewportRect.h);
        if (isHovered(viewportRect) && std::abs(m_wheelDelta) > 0.001f)
        {
            scr = std::clamp(scr - m_wheelDelta * 36.0f, 0.0f, maxScr);
        }
        scr = std::clamp(scr, 0.0f, maxScr);

        m_scrollStack.push_back(ScrollCtx{ id, viewportRect, contentHeight });
        pushClipRect(viewportRect);
        return scr;
    }

    void AcheronUI::endScrollArea()
    {
        if (m_scrollStack.empty()) return;
        const ScrollCtx sc = m_scrollStack.back();
        m_scrollStack.pop_back();
        popClipRect();

        const f32 maxScr = (std::max)(0.0f, sc.contentH - sc.rect.h);
        if (maxScr > 1.0f)
        {
            f32& scr = scrollState(sc.id);
            const f32 trackH = sc.rect.h - 4.0f;
            const f32 thumbH = (std::max)(26.0f, trackH * (sc.rect.h / sc.contentH));
            const f32 thumbY = sc.rect.y + 2.0f + (trackH - thumbH) * (scr / maxScr);
            const Rect thumbR{ sc.rect.right() - 7.0f, thumbY, 5.0f, thumbH };

            const u64 thumbId = sc.id ^ 0x55AA55AAull;
            if (isHovered({ sc.rect.right() - 10.0f, sc.rect.y, 10.0f, sc.rect.h }) && mousePressed(0))
                m_activeId = thumbId;
            if (m_activeId == thumbId && mouseDown(0))
            {
                const f32 t = std::clamp((m_mousePos.y - (sc.rect.y + 2.0f) - thumbH * 0.5f) / (std::max)(1.0f, trackH - thumbH), 0.0f, 1.0f);
                scr = t * maxScr;
            }
            drawRect(thumbR, (m_activeId == thumbId || isHovered(thumbR)) ? Theme::accentAmber : Theme::borderStrong, 2.5f);
        }
    }

    bool AcheronUI::splitterVertical(std::string_view idLabel, f32 x, f32 y, f32 h, f32& widthRef, f32 minW, f32 maxW, bool invertDelta)
    {
        const u64 id = makeId(idLabel);
        const Rect hitR{ x - 3.0f, y, 6.0f, h };
        const bool hov = isHovered(hitR);
        if (hov || m_activeId == id) setCursor(CursorShape::ResizeEW);

        bool changed = false;
        if (hov && mousePressed(0)) m_activeId = id;
        if (m_activeId == id && mouseDown(0))
        {
            const f32 delta = invertDelta ? -m_mouseDelta.x : m_mouseDelta.x;
            const f32 nw = std::clamp(widthRef + delta, minW, maxW);
            if (std::abs(nw - widthRef) > 0.1f) { widthRef = nw; changed = true; }
        }

        const Color col = (m_activeId == id) ? Theme::accentCyan : (hov ? Theme::accentAmber.withAlpha(0.75f) : Theme::borderSubtle);
        drawRect({ x - 1.0f, y, (hov || m_activeId == id) ? 2.5f : 1.0f, h }, col);
        return changed;
    }

    bool AcheronUI::splitterHorizontal(std::string_view idLabel, f32 x, f32 y, f32 w, f32& heightRef, f32 minH, f32 maxH, bool invertDelta)
    {
        const u64 id = makeId(idLabel);
        const Rect hitR{ x, y - 3.0f, w, 6.0f };
        const bool hov = isHovered(hitR);
        if (hov || m_activeId == id) setCursor(CursorShape::ResizeNS);

        bool changed = false;
        if (hov && mousePressed(0)) m_activeId = id;
        if (m_activeId == id && mouseDown(0))
        {
            const f32 delta = invertDelta ? -m_mouseDelta.y : m_mouseDelta.y;
            const f32 nh = std::clamp(heightRef + delta, minH, maxH);
            if (std::abs(nh - heightRef) > 0.1f) { heightRef = nh; changed = true; }
        }

        const Color col = (m_activeId == id) ? Theme::accentCyan : (hov ? Theme::accentAmber.withAlpha(0.75f) : Theme::borderSubtle);
        drawRect({ x, y - 1.0f, w, (hov || m_activeId == id) ? 2.5f : 1.0f }, col);
        return changed;
    }
}
