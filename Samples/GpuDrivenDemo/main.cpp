// =====================================================================================
// Acheron — GPU-Driven Rendering Demo
// -------------------------------------------------------------------------------------
// Exercises the whole low-level layer end to end:
//   * bindless SM 6.6 resources, one global root signature
//   * async copy-queue uploads of all geometry (single global vertex/index buffer)
//   * GPU frustum + Hi-Z occlusion culling of 100k+ instances, wave-compacted
//   * ExecuteIndirect with a GPU-written draw count (zero CPU cost per object)
//   * Hi-Z pyramid built on the ASYNC COMPUTE queue, overlapping the tonemap pass
//   * render graph: transient aliasing, automatic barriers, cross-queue fences
//   * pipeline library (no PSO stutter on second launch) + shader hot reload
//   * HDR10 output when the display supports it (--hdr)
//
// Controls: WASD/QE move, hold RMB + mouse to look, Shift = fast, wheel = speed
//           O = occlusion culling on/off   F = freeze culling camera   C = async compute on/off
//           V = vsync on/off   P = print GPU timings + write RenderGraph.dot   Esc = quit
// =====================================================================================

#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Gfx/Gfx.h>
#include <Gfx/GpuDrivenShared.hlsli>

#include <DirectXMath.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#if defined(ACHERON_AGILITY_SDK_VERSION)
ACHERON_D3D12_AGILITY_SDK(ACHERON_AGILITY_SDK_VERSION, ".\\D3D12\\")
#endif

using namespace acheron;
using namespace acheron::gfx;
using namespace DirectX;

namespace
{
    // ---------------------------------------------------------------------------------
    // Window
    // ---------------------------------------------------------------------------------
    struct AppState
    {
        HWND hwnd{ nullptr };
        u32 width{ 1600 };
        u32 height{ 900 };
        bool resizePending{ false };
        bool minimized{ false };
        bool quit{ false };
        bool focused{ true };
        f32 speedScale{ 1.0f };
        std::vector<WPARAM> pressedKeys;  // edge-triggered toggles
    };
    AppState g_app;

    LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
            case WM_SIZE:
                g_app.minimized = (wp == SIZE_MINIMIZED);
                if (!g_app.minimized)
                {
                    g_app.width  = (std::max)(1u, static_cast<u32>(LOWORD(lp)));
                    g_app.height = (std::max)(1u, static_cast<u32>(HIWORD(lp)));
                    g_app.resizePending = true;
                }
                return 0;
            case WM_ACTIVATE:
                g_app.focused = LOWORD(wp) != WA_INACTIVE;
                return 0;
            case WM_KEYDOWN:
                if (wp == VK_ESCAPE) PostQuitMessage(0);
                if (!(lp & (1 << 30))) g_app.pressedKeys.push_back(wp);  // ignore auto-repeat
                return 0;
            case WM_MOUSEWHEEL:
                g_app.speedScale *= (GET_WHEEL_DELTA_WPARAM(wp) > 0) ? 1.25f : 0.8f;
                g_app.speedScale = std::clamp(g_app.speedScale, 0.05f, 50.0f);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }

    HWND createWindow(u32 width, u32 height)
    {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = wndProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AcheronGpuDrivenDemo";
        RegisterClassExW(&wc);

        RECT r{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Acheron — GPU-Driven Demo", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(hwnd, SW_SHOW);
        return hwnd;
    }

    // ---------------------------------------------------------------------------------
    // Procedural geometry
    // ---------------------------------------------------------------------------------
    struct MeshData
    {
        std::vector<gpu::GpuVertex> vertices;
        std::vector<u32> indices;
    };

    gpu::float3 f3(f32 x, f32 y, f32 z) { return { x, y, z }; }

    // D3D's default front face is clockwise: make every triangle's geometric normal agree with
    // its (outward) vertex normals so back-face culling is always correct.
    void fixWinding(MeshData& m)
    {
        for (usize t = 0; t + 2 < m.indices.size(); t += 3)
        {
            const XMVECTOR a = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&m.vertices[m.indices[t]].position));
            const XMVECTOR b = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&m.vertices[m.indices[t + 1]].position));
            const XMVECTOR c = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&m.vertices[m.indices[t + 2]].position));
            const XMVECTOR n = XMVector3Cross(XMVectorSubtract(b, a), XMVectorSubtract(c, a));
            XMVECTOR vn = XMVectorZero();
            for (u32 k = 0; k < 3; ++k)
            {
                vn = XMVectorAdd(vn, XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(&m.vertices[m.indices[t + k]].normal)));
            }
            if (XMVectorGetX(XMVector3Dot(n, vn)) < 0.0f) std::swap(m.indices[t + 1], m.indices[t + 2]);
        }
    }

    MeshData makeCube()
    {
        MeshData m;
        const f32 n[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
        for (const auto& fn : n)
        {
            const XMVECTOR normal = XMVectorSet(fn[0], fn[1], fn[2], 0);
            const XMVECTOR up = std::fabs(fn[1]) > 0.5f ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
            const XMVECTOR u = XMVector3Cross(up, normal);
            const XMVECTOR v = XMVector3Cross(normal, u);
            const u32 base = static_cast<u32>(m.vertices.size());
            const f32 corners[4][2] = { { -1, -1 }, { -1, 1 }, { 1, 1 }, { 1, -1 } };
            for (const auto& c : corners)
            {
                XMFLOAT3 p;
                XMStoreFloat3(&p, XMVectorScale(XMVectorAdd(normal, XMVectorAdd(XMVectorScale(u, c[0]), XMVectorScale(v, c[1]))), 0.5f));
                m.vertices.push_back({ f3(p.x, p.y, p.z), f3(fn[0], fn[1], fn[2]), { c[0] * 0.5f + 0.5f, c[1] * 0.5f + 0.5f } });
            }
            m.indices.insert(m.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
        }
        fixWinding(m);
        return m;
    }

    MeshData makeSphere(u32 slices, u32 stacks)
    {
        MeshData m;
        for (u32 y = 0; y <= stacks; ++y)
        {
            const f32 v = static_cast<f32>(y) / stacks;
            const f32 phi = v * XM_PI;
            for (u32 x = 0; x <= slices; ++x)
            {
                const f32 u = static_cast<f32>(x) / slices;
                const f32 theta = u * XM_2PI;
                const f32 nx = std::sin(phi) * std::cos(theta), ny = std::cos(phi), nz = std::sin(phi) * std::sin(theta);
                m.vertices.push_back({ f3(nx * 0.5f, ny * 0.5f, nz * 0.5f), f3(nx, ny, nz), { u, v } });
            }
        }
        for (u32 y = 0; y < stacks; ++y)
        {
            for (u32 x = 0; x < slices; ++x)
            {
                const u32 a = y * (slices + 1) + x, b = a + slices + 1;
                m.indices.insert(m.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
            }
        }
        fixWinding(m);
        return m;
    }

    MeshData makeTorus(f32 major, f32 minor, u32 rings, u32 sides)
    {
        MeshData m;
        for (u32 i = 0; i <= rings; ++i)
        {
            const f32 a = static_cast<f32>(i) / rings * XM_2PI;
            for (u32 j = 0; j <= sides; ++j)
            {
                const f32 b = static_cast<f32>(j) / sides * XM_2PI;
                const f32 cx = std::cos(a), cz = std::sin(a);
                const f32 nx = std::cos(b) * cx, ny = std::sin(b), nz = std::cos(b) * cz;
                const f32 px = (major + minor * std::cos(b)) * cx, py = minor * std::sin(b), pz = (major + minor * std::cos(b)) * cz;
                m.vertices.push_back({ f3(px, py, pz), f3(nx, ny, nz), { static_cast<f32>(i) / rings, static_cast<f32>(j) / sides } });
            }
        }
        for (u32 i = 0; i < rings; ++i)
        {
            for (u32 j = 0; j < sides; ++j)
            {
                const u32 a = i * (sides + 1) + j, b = a + sides + 1;
                m.indices.insert(m.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
            }
        }
        fixWinding(m);
        return m;
    }

    u32 packColor(f32 r, f32 g, f32 b)
    {
        auto c = [](f32 v) { return static_cast<u32>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return c(r) | (c(g) << 8) | (c(b) << 16) | (255u << 24);
    }

    u32 hsvColor(f32 h, f32 s, f32 v)
    {
        const f32 i = std::floor(h * 6.0f), f = h * 6.0f - i;
        const f32 p = v * (1 - s), q = v * (1 - f * s), t = v * (1 - (1 - f) * s);
        switch (static_cast<int>(i) % 6)
        {
            case 0: return packColor(v, t, p);
            case 1: return packColor(q, v, p);
            case 2: return packColor(p, v, t);
            case 3: return packColor(p, q, v);
            case 4: return packColor(t, p, v);
            default: return packColor(v, p, q);
        }
    }

    gpu::GpuInstance makeInstance(u32 mesh, XMFLOAT3 pos, XMFLOAT3 scale, f32 yaw, u32 color)
    {
        const f32 c = std::cos(yaw), s = std::sin(yaw);
        // world = T * R_y * S (column-vector convention), stored as three rows of a 3x4 matrix
        gpu::GpuInstance inst{};
        inst.worldRow0  = { c * scale.x, 0.0f, s * scale.z, pos.x };
        inst.worldRow1  = { 0.0f, scale.y, 0.0f, pos.y };
        inst.worldRow2  = { -s * scale.x, 0.0f, c * scale.z, pos.z };
        inst.meshIndex  = mesh;
        inst.colorRGBA8 = color;
        inst.maxScale   = (std::max)({ scale.x, scale.y, scale.z });
        return inst;
    }

    // ---------------------------------------------------------------------------------
    // Camera
    // ---------------------------------------------------------------------------------
    struct Camera
    {
        XMFLOAT3 position{ 0.0f, 45.0f, -420.0f };
        f32 yaw{ 0.0f };
        f32 pitch{ -0.12f };
        f32 fovY{ XMConvertToRadians(60.0f) };
        f32 nearZ{ 0.1f };
        f32 drawDistance{ 4000.0f };

        [[nodiscard]] XMVECTOR forward() const
        {
            return XMVectorSet(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw), 0.0f);
        }

        [[nodiscard]] XMMATRIX view() const
        {
            return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0, 1, 0, 0));
        }

        // Reversed-Z, infinite far plane: depth 1 at the near plane -> 0 at infinity.
        [[nodiscard]] XMMATRIX projection(f32 aspect) const
        {
            const f32 f = 1.0f / std::tan(fovY * 0.5f);
            return XMMATRIX(f / aspect, 0.0f, 0.0f, 0.0f,
                            0.0f, f, 0.0f, 0.0f,
                            0.0f, 0.0f, 0.0f, 1.0f,
                            0.0f, 0.0f, nearZ, 0.0f);
        }
    };

    void storeMatrix(gpu::float4x4& dst, FXMMATRIX m)
    {
        XMFLOAT4X4 tmp;
        XMStoreFloat4x4(&tmp, m);
        std::memcpy(&dst, &tmp, sizeof(dst));
    }

    // World-space frustum planes from a row-vector view-projection (clip = v * M).
    void extractFrustum(gpu::float4 planes[6], FXMMATRIX viewProj, const Camera& cam)
    {
        XMFLOAT4X4 m;
        XMStoreFloat4x4(&m, viewProj);
        auto col = [&](int j) { return XMVectorSet(m.m[0][j], m.m[1][j], m.m[2][j], m.m[3][j]); };
        const XMVECTOR c0 = col(0), c1 = col(1), c2 = col(2), c3 = col(3);
        XMVECTOR p[6] = {
            XMVectorAdd(c3, c0), XMVectorSubtract(c3, c0),  // left, right
            XMVectorAdd(c3, c1), XMVectorSubtract(c3, c1),  // bottom, top
            XMVectorSubtract(c3, c2),                       // near (reversed-Z: z <= w)
            XMVectorZero(),
        };
        // Far plane = draw distance along the view direction (the projection itself is infinite).
        const XMVECTOR fwd = cam.forward();
        const f32 d = XMVectorGetX(XMVector3Dot(fwd, XMLoadFloat3(&cam.position))) + cam.drawDistance;
        p[5] = XMVectorSetW(XMVectorNegate(fwd), d);

        for (int i = 0; i < 6; ++i)
        {
            const f32 len = XMVectorGetX(XMVector3Length(p[i]));
            XMFLOAT4 out;
            XMStoreFloat4(&out, XMVectorScale(p[i], 1.0f / (std::max)(len, 1e-6f)));
            planes[i] = { out.x, out.y, out.z, out.w };
        }
    }

    // ---------------------------------------------------------------------------------
    // Command line
    // ---------------------------------------------------------------------------------
    struct Options
    {
        bool debugLayer{ false };
        bool gpuValidation{ false };
        bool hdr{ false };
        bool asyncCompute{ true };
        bool occlusion{ true };
        bool resizeTest{ false };  // smoke test: resize the window twice during a --frames run
        u32 instanceCount{ 120'000 };
        u32 frames{ 0 };  // 0 = run until closed (smoke tests pass a frame count)
        std::string screenshot;  // BMP written from the last frame of a --frames run
    };

    Options parseOptions(int argc, char** argv)
    {
        Options o;
        for (int i = 1; i < argc; ++i)
        {
            const std::string a = argv[i];
            if (a == "--debug") o.debugLayer = true;
            else if (a == "--gpu-validation") o.debugLayer = o.gpuValidation = true;
            else if (a == "--hdr") o.hdr = true;
            else if (a == "--no-async") o.asyncCompute = false;
            else if (a == "--no-occlusion") o.occlusion = false;
            else if (a == "--resize-test") o.resizeTest = true;
            else if (a == "--instances" && i + 1 < argc) o.instanceCount = static_cast<u32>(std::stoul(argv[++i]));
            else if (a == "--frames" && i + 1 < argc) o.frames = static_cast<u32>(std::stoul(argv[++i]));
            else if (a == "--screenshot" && i + 1 < argc) o.screenshot = argv[++i];
        }
        o.instanceCount = std::clamp(o.instanceCount, 1000u, 2'000'000u);
        return o;
    }

    // 24-bit bottom-up BMP from tightly described RGBA8 rows.
    bool writeBmp(const std::string& path, const u8* rgba, u32 width, u32 height, u64 rowPitch)
    {
        const u32 rowBytes = (width * 3 + 3) & ~3u;
        const u32 dataSize = rowBytes * height;
        BITMAPFILEHEADER fh{};
        BITMAPINFOHEADER ih{};
        fh.bfType    = 0x4D42;
        fh.bfOffBits = sizeof(fh) + sizeof(ih);
        fh.bfSize    = fh.bfOffBits + dataSize;
        ih.biSize        = sizeof(ih);
        ih.biWidth       = static_cast<LONG>(width);
        ih.biHeight      = static_cast<LONG>(height);
        ih.biPlanes      = 1;
        ih.biBitCount    = 24;
        ih.biCompression = BI_RGB;
        ih.biSizeImage   = dataSize;

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
        f.write(reinterpret_cast<const char*>(&ih), sizeof(ih));
        std::vector<u8> row(rowBytes, 0);
        for (u32 y = 0; y < height; ++y)
        {
            const u8* src = rgba + static_cast<u64>(height - 1 - y) * rowPitch;
            for (u32 x = 0; x < width; ++x)
            {
                row[x * 3 + 0] = src[x * 4 + 2];
                row[x * 3 + 1] = src[x * 4 + 1];
                row[x * 3 + 2] = src[x * 4 + 0];
            }
            f.write(reinterpret_cast<const char*>(row.data()), rowBytes);
        }
        return static_cast<bool>(f);
    }

    void writeTextFile(const char* path, const std::string& text)
    {
        std::ofstream f(path, std::ios::trunc);
        f << text;
    }
}

// =====================================================================================
// Demo
// =====================================================================================
class GpuDrivenDemo
{
public:
    explicit GpuDrivenDemo(const Options& opt)
        : m_opt(opt)
    {
        GfxDeviceDesc dd{};
        dd.enableDebugLayer    = opt.debugLayer;
        dd.enableGpuValidation = opt.gpuValidation;
        m_device = std::make_unique<GfxDevice>(dd);
        m_device->setJobSystem(&m_jobs);

        SwapChainDesc sd{};
        sd.window              = g_app.hwnd;
        sd.width               = g_app.width;
        sd.height              = g_app.height;
        sd.preferredColorSpace = opt.hdr ? OutputColorSpace::Hdr10 : OutputColorSpace::SdrSrgb;
        m_swapChain = std::make_unique<SwapChain>(*m_device, sd);

        m_graph = std::make_unique<RenderGraph>(*m_device);
        m_graph->setAsyncComputeEnabled(opt.asyncCompute);
        m_occlusion = opt.occlusion;

        createPipelines();
        createScene();
        createHiZ();

        for (auto& rb : m_readbacks)
        {
            BufferDesc bd{};
            bd.size   = sizeof(u32);
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "VisibleCountReadback";
            rb = m_device->createBuffer(bd);
        }
    }

    ~GpuDrivenDemo()
    {
        m_device->waitIdle();
        m_graph.reset();
        for (BufferHandle h : { m_vertexBuffer, m_indexBuffer, m_meshBuffer, m_instanceBuffer }) m_device->destroy(h);
        for (BufferHandle h : m_readbacks) m_device->destroy(h);
        m_device->destroy(m_hiz);
        m_swapChain.reset();
    }

    void run()
    {
        using Clock = std::chrono::steady_clock;
        auto last = Clock::now();
        m_runStart = last;
        auto titleTimer = last;
        f64 cpuMsAccum = 0.0;
        u32 frameAccum = 0;

        MSG msg{};
        while (!g_app.quit)
        {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT) g_app.quit = true;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (g_app.quit) break;
            if (g_app.minimized) { Sleep(16); continue; }

            const auto now = Clock::now();
            const f32 dt = (std::min)(std::chrono::duration<f32>(now - last).count(), 0.1f);
            last = now;

            handleInput(dt);
            if (m_opt.resizeTest && m_opt.frames)
            {
                const u64 f = m_device->frameIndex();
                if (f == m_opt.frames / 3)     SetWindowPos(g_app.hwnd, nullptr, 0, 0, 1280, 720, SWP_NOMOVE | SWP_NOZORDER);
                if (f == 2 * m_opt.frames / 3) SetWindowPos(g_app.hwnd, nullptr, 0, 0, 1920, 1080, SWP_NOMOVE | SWP_NOZORDER);
            }
            if (g_app.resizePending)
            {
                g_app.resizePending = false;
                m_swapChain->resize(g_app.width, g_app.height);
                createHiZ();
            }

            const auto cpuStart = Clock::now();
            renderFrame(dt);
            cpuMsAccum += std::chrono::duration<f64, std::milli>(Clock::now() - cpuStart).count();
            ++frameAccum;

            if (std::chrono::duration<f32>(now - titleTimer).count() > 0.5f)
            {
                const f32 secs = std::chrono::duration<f32>(now - titleTimer).count();
                updateTitle(frameAccum / secs, static_cast<f32>(cpuMsAccum / frameAccum));
                titleTimer = now;
                cpuMsAccum = 0.0;
                frameAccum = 0;
            }
            if (m_opt.frames && m_device->frameIndex() >= m_opt.frames) break;
        }

        if (m_captureBuffer.isValid())
        {
            m_device->waitIdle();
            const Buffer& cb = m_device->get(m_captureBuffer);
            const auto& fp = m_captureFootprint.Footprint;
            const bool ok = writeBmp(m_opt.screenshot, cb.mapped + m_captureFootprint.Offset, fp.Width, fp.Height, fp.RowPitch);
            ACH_LOG_INFO("Demo", "Screenshot {} -> {}", ok ? "written" : "FAILED", m_opt.screenshot);
            m_device->destroy(m_captureBuffer);
            m_captureBuffer = {};
        }

        // ---- run summary (also what the smoke test checks) ---------------------------
        const f64 totalSec = std::chrono::duration<f64>(Clock::now() - m_runStart).count();
        const u64 frames   = m_device->frameIndex();
        const auto& s      = m_graph->stats();
        ACH_LOG_INFO("Demo", "Summary: {} frames in {:.2f} s = {:.1f} FPS avg | visible {}/{} | GPU gfx {:.3f} ms, async {:.3f} ms",
            frames, totalSec, frames / (std::max)(totalSec, 1e-6), m_visibleCount, m_instanceCount,
            m_device->profiler().queueTimeMs(QueueType::Graphics), m_device->profiler().queueTimeMs(QueueType::Compute));
        ACH_LOG_INFO("Demo", "Graph: {}/{} passes, {} batches, {} async, {} barriers, transient {:.1f} -> {:.1f} MiB, compile {:.3f} ms, record {:.3f} ms",
            s.declaredPasses - s.culledPasses, s.declaredPasses, s.batches, s.asyncComputePasses, s.barriers,
            s.transientBytesRequested / 1048576.0, s.transientBytesAllocated / 1048576.0, s.compileMs, s.recordMs);
        printGpuTimings();
        ACH_LOG_INFO("Demo", "D3D12 validation errors this run: {}", m_device->pollDebugMessages() + Logger::instance().getErrorCount());
    }

private:
    // ---------------------------------------------------------------------------------
    void createPipelines()
    {
        PipelineCache& pc = m_device->pipelines();

        m_clearCountPso = pc.createCompute({ "ClearDrawCount", { "Gfx/GpuCulling.hlsl", "ClearCountCS", "cs_6_6" } });
        m_cullPso       = pc.createCompute({ "GpuCulling", { "Gfx/GpuCulling.hlsl", "CullCS", "cs_6_6" } });
        m_hizPso        = pc.createCompute({ "BuildHiZ", { "Gfx/HiZ.hlsl", "BuildHiZCS", "cs_6_6" } });

        GraphicsPipelineDesc mesh{};
        mesh.name                   = "MeshIndirect";
        mesh.vs                     = { "Gfx/MeshIndirect.hlsl", "MainVS", "vs_6_6" };
        mesh.ps                     = { "Gfx/MeshIndirect.hlsl", "MainPS", "ps_6_6" };
        mesh.renderTargetCount      = 1;
        mesh.renderTargetFormats[0] = kSceneColorFormat;
        mesh.depthFormat            = kDepthFormat;
        mesh.depthFunc              = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        m_meshPso = pc.createGraphics(mesh);

        createTonemapPipeline();

        for (PipelineHandle h : { m_clearCountPso, m_cullPso, m_hizPso, m_meshPso, m_tonemapPso })
        {
            if (pc.hasFailed(h)) throw EngineException("A demo pipeline failed to compile — see log above.");
        }
        GFX_LOG_INFO("Pipelines ready ({} from disk library, {} compiled).", pc.libraryHits(), pc.libraryMisses());
    }

    void createTonemapPipeline()
    {
        PipelineCache& pc = m_device->pipelines();
        if (m_tonemapPso.isValid()) pc.destroy(m_tonemapPso);
        GraphicsPipelineDesc tm{};
        tm.name                   = "Tonemap";
        tm.vs                     = { "Gfx/Tonemap.hlsl", "FullscreenVS", "vs_6_6" };
        tm.ps                     = { "Gfx/Tonemap.hlsl", "TonemapPS", "ps_6_6" };
        tm.cullMode               = D3D12_CULL_MODE_NONE;
        tm.depthTest              = false;
        tm.depthWrite             = false;
        tm.renderTargetCount      = 1;
        tm.renderTargetFormats[0] = m_swapChain->renderTargetFormat();
        m_tonemapPso = pc.createGraphics(tm);
        m_tonemapFormat = m_swapChain->renderTargetFormat();
    }

    // ---------------------------------------------------------------------------------
    void createScene()
    {
        std::vector<gpu::GpuVertex> vertices;
        std::vector<u32> indices;
        std::vector<gpu::GpuMesh> meshes;

        for (const MeshData& md : { makeCube(), makeSphere(32, 20), makeTorus(0.35f, 0.15f, 40, 16) })
        {
            gpu::GpuMesh gm{};
            gm.indexCount = static_cast<u32>(md.indices.size());
            gm.firstIndex = static_cast<u32>(indices.size());
            gm.baseVertex = static_cast<u32>(vertices.size());
            f32 radius = 0.0f;
            for (const auto& v : md.vertices)
            {
                radius = (std::max)(radius, std::sqrt(v.position.x * v.position.x + v.position.y * v.position.y + v.position.z * v.position.z));
            }
            gm.boundingSphere = { 0.0f, 0.0f, 0.0f, radius };
            meshes.push_back(gm);
            vertices.insert(vertices.end(), md.vertices.begin(), md.vertices.end());
            indices.insert(indices.end(), md.indices.begin(), md.indices.end());
        }

        std::vector<gpu::GpuInstance> instances;
        instances.reserve(m_opt.instanceCount + 512);
        std::mt19937 rng(0xAC4E70);
        std::uniform_real_distribution<f32> uni(0.0f, 1.0f);

        // Ground slab
        instances.push_back(makeInstance(0, { 0.0f, -1.0f, 0.0f }, { 3200.0f, 2.0f, 3200.0f }, 0.0f, packColor(0.42f, 0.45f, 0.40f)));

        // Long walls: big occluders that make Hi-Z culling matter.
        for (u32 i = 0; i < 260; ++i)
        {
            const f32 ang = uni(rng) * XM_2PI, dist = 80.0f + uni(rng) * 1250.0f;
            const XMFLOAT3 scale{ 60.0f + uni(rng) * 120.0f, 18.0f + uni(rng) * 30.0f, 4.0f + uni(rng) * 4.0f };
            instances.push_back(makeInstance(0, { std::cos(ang) * dist, scale.y * 0.5f, std::sin(ang) * dist }, scale,
                uni(rng) * XM_2PI, packColor(0.62f, 0.58f, 0.52f)));
        }

        // Scattered props
        while (instances.size() < m_opt.instanceCount)
        {
            const f32 ang = uni(rng) * XM_2PI, dist = std::sqrt(uni(rng)) * 1400.0f;
            const u32 mesh = static_cast<u32>(uni(rng) * 2.999f);
            const f32 s = 1.0f + uni(rng) * uni(rng) * 9.0f;
            const XMFLOAT3 scale{ s, mesh == 0 ? s * (0.5f + uni(rng) * 2.5f) : s, s };
            instances.push_back(makeInstance(mesh, { std::cos(ang) * dist, scale.y * (mesh == 2 ? 0.15f : 0.5f), std::sin(ang) * dist },
                scale, uni(rng) * XM_2PI, hsvColor(uni(rng), 0.55f + 0.3f * uni(rng), 0.65f + 0.35f * uni(rng))));
        }
        m_instanceCount = static_cast<u32>(instances.size());

        // All static data goes to VRAM through the async copy queue.
        auto make = [&](const char* name, const auto& data, u32 stride, BufferUsage usage) {
            BufferDesc bd{};
            bd.size   = data.size() * sizeof(data[0]);
            bd.stride = stride;
            bd.usage  = usage;
            bd.name   = name;
            return m_device->createBuffer(bd, data.data());
        };
        m_vertexBuffer   = make("GlobalVertices", vertices, sizeof(gpu::GpuVertex), BufferUsage::ShaderResource);
        m_indexBuffer    = make("GlobalIndices", indices, 0, BufferUsage::Index);
        m_meshBuffer     = make("Meshes", meshes, sizeof(gpu::GpuMesh), BufferUsage::ShaderResource);
        m_instanceBuffer = make("Instances", instances, sizeof(gpu::GpuInstance), BufferUsage::ShaderResource);

        GFX_LOG_INFO("Scene: {} instances, {} vertices, {} indices ({:.1f} MiB uploaded on the copy queue).",
            m_instanceCount, vertices.size(), indices.size(),
            (vertices.size() * sizeof(gpu::GpuVertex) + indices.size() * 4 + instances.size() * sizeof(gpu::GpuInstance)) / 1048576.0);
    }

    void createHiZ()
    {
        if (m_hiz.isValid()) m_device->destroy(m_hiz);
        TextureDesc td{};
        td.width     = (std::max)(1u, g_app.width / 2);
        td.height    = (std::max)(1u, g_app.height / 2);
        td.mipLevels = 0;  // full chain
        td.format    = DXGI_FORMAT_R32_FLOAT;
        td.usage     = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        td.name      = "HiZPyramid";
        m_hiz = m_device->createTexture(td);
        m_hizValid = false;  // contains garbage until built once

        if (m_tonemapFormat != m_swapChain->renderTargetFormat()) createTonemapPipeline();  // SDR <-> HDR switch
    }

    // ---------------------------------------------------------------------------------
    void handleInput(f32 dt)
    {
        for (WPARAM k : g_app.pressedKeys)
        {
            switch (k)
            {
                case 'O': m_occlusion = !m_occlusion; break;
                case 'F':
                    m_freezeCulling = !m_freezeCulling;
                    m_frozenCamera  = m_camera;
                    break;
                case 'C': m_graph->setAsyncComputeEnabled(!m_graph->asyncComputeEnabled()); break;
                case 'V': m_swapChain->setVSync(!m_swapChain->vsync()); break;
                case 'P': printGpuTimings(); break;
                default: break;
            }
        }
        g_app.pressedKeys.clear();
        if (!g_app.focused) return;

        auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };

        POINT cursor{};
        GetCursorPos(&cursor);
        if (down(VK_RBUTTON))
        {
            if (m_looking)
            {
                m_camera.yaw   += (cursor.x - m_lastCursor.x) * 0.0025f;
                m_camera.pitch -= (cursor.y - m_lastCursor.y) * 0.0025f;
                m_camera.pitch  = std::clamp(m_camera.pitch, -1.55f, 1.55f);
            }
            m_looking = true;
        }
        else
        {
            m_looking = false;
        }
        m_lastCursor = cursor;

        const f32 speed = 60.0f * g_app.speedScale * (down(VK_SHIFT) ? 6.0f : 1.0f) * dt;
        const XMVECTOR fwd   = m_camera.forward();
        const XMVECTOR right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), fwd));
        XMVECTOR pos = XMLoadFloat3(&m_camera.position);
        if (down('W')) pos = XMVectorAdd(pos, XMVectorScale(fwd, speed));
        if (down('S')) pos = XMVectorSubtract(pos, XMVectorScale(fwd, speed));
        if (down('D')) pos = XMVectorAdd(pos, XMVectorScale(right, speed));
        if (down('A')) pos = XMVectorSubtract(pos, XMVectorScale(right, speed));
        if (down('E')) pos = XMVectorAdd(pos, XMVectorSet(0, speed, 0, 0));
        if (down('Q')) pos = XMVectorSubtract(pos, XMVectorSet(0, speed, 0, 0));
        XMStoreFloat3(&m_camera.position, pos);
    }

    // ---------------------------------------------------------------------------------
    void renderFrame(f32 dt)
    {
        m_time += dt;
        Profiler::instance().beginFrame();
        m_swapChain->waitForNextFrame();
        m_device->beginFrame();

        // GPU -> CPU stats from the frame that last used this slot (already complete).
        const u32 slot = m_device->frameSlot();
        if (m_device->frameIndex() >= kMaxFramesInFlight)
        {
            std::memcpy(&m_visibleCount, m_device->get(m_readbacks[slot]).mapped, sizeof(u32));
        }

        // Hot reload: edit any .hlsl/.hlsli while running and the pipelines rebuild.
        if ((m_device->frameIndex() % 30) == 0) m_device->pipelines().reloadChangedShaders();

        // ---- view constants ----------------------------------------------------------
        const f32 aspect = static_cast<f32>(g_app.width) / static_cast<f32>(g_app.height);
        const XMMATRIX viewProj = XMMatrixMultiply(m_camera.view(), m_camera.projection(aspect));
        const Camera& cullCam   = m_freezeCulling ? m_frozenCamera : m_camera;
        const XMMATRIX cullViewProj = XMMatrixMultiply(cullCam.view(), cullCam.projection(aspect));

        const Texture& hizTex = m_device->get(m_hiz);
        gpu::SceneView view{};
        storeMatrix(view.viewProj, viewProj);
        storeMatrix(view.cullViewProj, cullViewProj);
        std::memcpy(&view.prevViewProj, &m_prevViewProj, sizeof(view.prevViewProj));
        extractFrustum(view.frustumPlanes, cullViewProj, cullCam);
        view.cameraPosition    = { m_camera.position.x, m_camera.position.y, m_camera.position.z, m_time };
        view.sunDirection      = { 0.45f, 0.75f, 0.35f, 0.0f };
        view.sunColor          = { 3.2f, 2.9f, 2.5f, 0.0f };
        view.ambientColor      = { 0.35f, 0.45f, 0.62f, 0.0f };
        view.fogColorDensity   = { 0.55f, 0.65f, 0.80f, 0.00045f };
        view.viewportSize      = { static_cast<f32>(g_app.width), static_cast<f32>(g_app.height) };
        view.hizSize           = { static_cast<f32>(hizTex.desc.width), static_cast<f32>(hizTex.desc.height) };
        view.hizSrv            = hizTex.srv;
        view.hizMipCount       = hizTex.desc.mipLevels;
        view.occlusionCulling  = (m_occlusion && m_hizValid) ? 1u : 0u;
        view.instanceCount     = m_instanceCount;
        view.vertexBufferSrv   = m_device->get(m_vertexBuffer).srv;
        view.meshBufferSrv     = m_device->get(m_meshBuffer).srv;
        view.instanceBufferSrv = m_device->get(m_instanceBuffer).srv;
        view.frameIndex        = static_cast<u32>(m_device->frameIndex());
        // Per-frame upload memory is persistently mapped: write the constants straight into it.
        const TransientAllocation viewMem = m_device->allocateFrameMemory(sizeof(view), 256);
        std::memcpy(viewMem.cpu, &view, sizeof(view));
        m_viewCb = viewMem.gpu;

        m_captureThisFrame = !m_opt.screenshot.empty() && m_opt.frames > 0 && m_device->frameIndex() + 1 == m_opt.frames;
        buildGraph();
        m_graph->execute();
        m_swapChain->present();
        m_device->endFrame();
        Profiler::instance().endFrame();

        storeMatrix(m_prevViewProj, viewProj);
        m_hizValid = true;
    }

    void buildGraph()
    {
        RenderGraph& g = *m_graph;
        g.reset();

        const RGTexture backBuffer = g.importTexture(m_swapChain->currentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);
        const RGTexture hiz        = g.importTexture(m_hiz);
        const RGBuffer vertices    = g.importBuffer(m_vertexBuffer);
        const RGBuffer indices     = g.importBuffer(m_indexBuffer);
        const RGBuffer meshes      = g.importBuffer(m_meshBuffer);
        const RGBuffer instances   = g.importBuffer(m_instanceBuffer);
        const RGBuffer readback    = g.importBuffer(m_readbacks[m_device->frameSlot()]);
        const u32 width = g_app.width, height = g_app.height;
        const D3D12_GPU_VIRTUAL_ADDRESS viewCb = m_viewCb;
        const u32 instanceCount = m_instanceCount;

        // ---- 1. GPU culling -> indirect draw list ------------------------------------
        struct CullData { RGBuffer commands, count; };
        const CullData& cull = g.addPass<CullData>("GPU Culling", RGQueue::Graphics,
            [&](RGBuilder& b, CullData& d) {
                d.commands = b.createBuffer("DrawCommands", { u64{ instanceCount } * sizeof(gpu::GpuDrawCommand), sizeof(gpu::GpuDrawCommand) });
                d.count    = b.createBuffer("DrawCount", { 16, 0 });
                b.write(d.commands, RGAccess::UnorderedAccess);
                b.write(d.count, RGAccess::UnorderedAccess);
                b.read(meshes);
                b.read(instances);
                b.read(hiz);
            },
            [=, this](const CullData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const u32 args[2] = { ctx.uav(d.commands), ctx.uav(d.count) };
                cmd.setPipeline(m_clearCountPso);
                cmd.setViewConstants(viewCb);
                cmd.setPushConstants(args, 2, 1);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.count).resource.Get());
                cmd.setPipeline(m_cullPso);
                cmd.setPushConstants(args, 2, 1);
                cmd.dispatchGroups(instanceCount, 64);
            });

        // ---- 2. Opaque scene through ExecuteIndirect ---------------------------------
        struct DrawData { RGTexture color, depth; RGBuffer commands, count; };
        const DrawData& draw = g.addPass<DrawData>("Opaque ExecuteIndirect", RGQueue::Graphics,
            [&](RGBuilder& b, DrawData& d) {
                RGTextureDesc color{};
                color.width = width; color.height = height; color.format = kSceneColorFormat;
                color.clearColor = { 0.55f, 0.65f, 0.80f, 1.0f };
                RGTextureDesc depth = color;
                depth.format = kDepthFormat;
                depth.clearDepth = 0.0f;
                d.color    = b.write(b.createTexture("SceneColor", color), RGAccess::RenderTarget);
                d.depth    = b.write(b.createTexture("SceneDepth", depth), RGAccess::DepthWrite);
                d.commands = b.read(cull.commands, RGAccess::IndirectArgs);
                d.count    = b.read(cull.count, RGAccess::IndirectArgs);
                b.read(indices, RGAccess::IndexBuffer);
                b.read(vertices);
                b.read(meshes);
                b.read(instances);
            },
            [=, this](const DrawData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.color);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                const f32 sky[4] = { 0.55f, 0.65f, 0.80f, 1.0f };
                cmd.clearRenderTarget(rtv, sky);
                cmd.clearDepthStencil(dsv, 0.0f);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.setPipeline(m_meshPso);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(viewCb);
                cmd.setIndexBuffer(m_device->get(m_indexBuffer));
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd.executeIndirect(m_device->drawIndexedIndirectSignature(), instanceCount,
                    ctx.buffer(d.commands), 0, &ctx.buffer(d.count), 0);
            });

        // ---- 3. Hi-Z pyramid on the async compute queue (feeds next frame's culling) ---
        struct HiZData { RGTexture depth, hiz; };
        g.addPass<HiZData>("Hi-Z Pyramid", RGQueue::AsyncCompute,
            [&](RGBuilder& b, HiZData& d) {
                d.depth = b.read(draw.depth, RGAccess::ShaderRead);
                d.hiz   = b.write(hiz, RGAccess::UnorderedAccess);
            },
            [=, this](const HiZData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                Texture& pyramid = ctx.texture(d.hiz);
                cmd.setPipeline(m_hizPso);
                if (!cmd.hasValidPipeline()) return;
                u32 srcW = width, srcH = height;
                for (u32 mip = 0; mip < pyramid.desc.mipLevels; ++mip)
                {
                    const Extent2u dst = ctx.extent(d.hiz, mip);
                    const u32 args[7] = { mip == 0 ? ctx.srv(d.depth) : pyramid.uav(mip - 1), pyramid.uav(mip),
                                          srcW, srcH, dst.width, dst.height, mip == 0 ? 0u : 1u };
                    cmd.setPushConstants(args, 7, 1);
                    cmd.dispatchGroups(dst.width, 8, dst.height, 8);
                    cmd.uavBarrier(pyramid.resource.Get());
                    srcW = dst.width;
                    srcH = dst.height;
                }
            });

        // ---- 4. Tonemap to the back buffer (overlaps with the Hi-Z build) ------------
        struct ToneData { RGTexture scene, output; };
        g.addPass<ToneData>("Tonemap", RGQueue::Graphics,
            [&](RGBuilder& b, ToneData& d) {
                d.scene  = b.read(draw.color, RGAccess::ShaderRead);
                d.output = b.write(backBuffer, RGAccess::RenderTarget);
            },
            [=, this](const ToneData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.output);
                cmd.setRenderTargets({ &rtv, 1 }, nullptr);
                const Extent2u e = ctx.extent(d.output);
                cmd.setViewportAndScissor(e.width, e.height);
                cmd.setPipeline(m_tonemapPso);
                if (!cmd.hasValidPipeline()) return;
                const f32 exposure = 1.0f, paperWhite = 200.0f, peak = 1000.0f;
                const OutputColorSpace cs = m_swapChain->colorSpace();
                u32 args[5] = { ctx.srv(d.scene), cs == OutputColorSpace::Hdr10 ? 1u : (cs == OutputColorSpace::ScRgb ? 2u : 0u), 0, 0, 0 };
                std::memcpy(&args[2], &exposure, 4);
                std::memcpy(&args[3], &paperWhite, 4);
                std::memcpy(&args[4], &peak, 4);
                cmd.setPushConstants(args, 5, 1);
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd.draw(3);
            });

        // ---- 5. Visible-count readback for the HUD -----------------------------------
        struct ReadbackData { RGBuffer src, dst; };
        g.addPass<ReadbackData>("Stats Readback", RGQueue::Graphics,
            [&](RGBuilder& b, ReadbackData& d) {
                d.src = b.read(cull.count, RGAccess::CopySource);
                d.dst = b.write(readback, RGAccess::CopyDest);
                b.sideEffect();
            },
            [](const ReadbackData& d, RGContext& ctx) {
                ctx.cmd.copyBuffer(ctx.buffer(d.dst), 0, ctx.buffer(d.src), 0, sizeof(u32));
            });

        // ---- 6. Optional frame capture (--screenshot) ---------------------------------
        if (m_captureThisFrame)
        {
            Texture& bbTex = m_device->get(m_swapChain->currentBackBuffer());
            const D3D12_RESOURCE_DESC rd = bbTex.resource->GetDesc();
            UINT64 total = 0;
            m_device->native()->GetCopyableFootprints(&rd, 0, 1, 0, &m_captureFootprint, nullptr, nullptr, &total);
            BufferDesc bd{};
            bd.size   = total;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "ScreenshotReadback";
            m_captureBuffer = m_device->createBuffer(bd);
            const RGBuffer capture = g.importBuffer(m_captureBuffer);

            struct CaptureData { RGTexture src; RGBuffer dst; };
            g.addPass<CaptureData>("Screenshot", RGQueue::Graphics,
                [&](RGBuilder& b, CaptureData& d) {
                    d.src = b.read(backBuffer, RGAccess::CopySource);
                    d.dst = b.write(capture, RGAccess::CopyDest);
                    b.sideEffect();
                },
                [footprint = m_captureFootprint](const CaptureData& d, RGContext& ctx) {
                    D3D12_TEXTURE_COPY_LOCATION dst{};
                    dst.pResource       = ctx.buffer(d.dst).resource.Get();
                    dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dst.PlacedFootprint = footprint;
                    D3D12_TEXTURE_COPY_LOCATION src{};
                    src.pResource        = ctx.texture(d.src).resource.Get();
                    src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    src.SubresourceIndex = 0;
                    ctx.cmd.flushBarriers();
                    ctx.cmd.native()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                });
        }
    }

    // ---------------------------------------------------------------------------------
    void updateTitle(f32 fps, f32 cpuMs)
    {
        const auto& s   = m_graph->stats();
        const auto mem  = m_device->memory().stats();
        GpuProfiler& gp = m_device->profiler();
        const std::wstring title = std::format(
            L"Acheron GPU-Driven | {:.0f} FPS | CPU {:.2f} ms | GPU gfx {:.2f} ms, async {:.2f} ms | visible {}/{} | "
            L"occlusion {} {}| async {} | vsync {} | graph {}/{} passes, {} barriers, transient {:.0f}->{:.0f} MiB | VRAM {} MiB",
            fps, cpuMs, gp.queueTimeMs(QueueType::Graphics), gp.queueTimeMs(QueueType::Compute),
            m_visibleCount, m_instanceCount, m_occlusion ? L"on" : L"off", m_freezeCulling ? L"(FROZEN) " : L"",
            m_graph->asyncComputeEnabled() ? L"on" : L"off", m_swapChain->vsync() ? L"on" : L"off",
            s.declaredPasses - s.culledPasses, s.declaredPasses, s.barriers,
            s.transientBytesRequested / 1048576.0, s.transientBytesAllocated / 1048576.0,
            mem.currentUsageBytes >> 20);
        SetWindowTextW(g_app.hwnd, title.c_str());
    }

    void printGpuTimings()
    {
        ACH_LOG_INFO("Demo", "---- GPU timings (ms) ----");
        for (const auto& r : m_device->profiler().results())
        {
            ACH_LOG_INFO("Demo", "{:>8} {}{:<28} start {:7.3f}  dur {:7.3f}", queueName(r.queue),
                std::string(r.depth * 2, ' '), r.name, r.startMs, r.durationMs);
        }
        const auto& s = m_graph->stats();
        ACH_LOG_INFO("Demo", "Graph: {} batches, {} async passes, compile {:.3f} ms, record {:.3f} ms",
            s.batches, s.asyncComputePasses, s.compileMs, s.recordMs);
        writeTextFile("RenderGraph.dot", m_graph->dumpGraphviz());
        ACH_LOG_INFO("Demo", "Wrote RenderGraph.dot (render with: dot -Tpng RenderGraph.dot -o graph.png)");
    }

    static constexpr DXGI_FORMAT kSceneColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    static constexpr DXGI_FORMAT kDepthFormat      = DXGI_FORMAT_D32_FLOAT;

    Options m_opt;
    JobSystem m_jobs{};
    std::unique_ptr<GfxDevice> m_device;
    std::unique_ptr<SwapChain> m_swapChain;
    std::unique_ptr<RenderGraph> m_graph;

    PipelineHandle m_clearCountPso, m_cullPso, m_hizPso, m_meshPso, m_tonemapPso;
    DXGI_FORMAT m_tonemapFormat{ DXGI_FORMAT_UNKNOWN };

    BufferHandle m_vertexBuffer, m_indexBuffer, m_meshBuffer, m_instanceBuffer;
    std::array<BufferHandle, kMaxFramesInFlight> m_readbacks{};
    gfx::TextureHandle m_hiz;
    bool m_hizValid{ false };
    u32 m_instanceCount{ 0 };
    u32 m_visibleCount{ 0 };

    Camera m_camera{};
    Camera m_frozenCamera{};
    bool m_freezeCulling{ false };
    bool m_occlusion{ true };
    bool m_looking{ false };
    POINT m_lastCursor{};
    f32 m_time{ 0.0f };
    gpu::float4x4 m_prevViewProj{};
    D3D12_GPU_VIRTUAL_ADDRESS m_viewCb{ 0 };
    std::chrono::steady_clock::time_point m_runStart{};
    bool m_captureThisFrame{ false };
    BufferHandle m_captureBuffer{};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_captureFootprint{};
};

int main(int argc, char** argv)
{
    try
    {
        const Options opt = parseOptions(argc, argv);
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // crisp, 1:1 pixels
        g_app.hwnd = createWindow(g_app.width, g_app.height);
        GpuDrivenDemo demo(opt);
        demo.run();
    }
    catch (const std::exception& e)
    {
        ACH_LOG_CRIT("Demo", "Fatal: {}", e.what());
        bool smokeTest = false;
        for (int i = 1; i < argc; ++i) smokeTest |= std::string(argv[i]) == "--frames";
        if (!smokeTest) MessageBoxA(nullptr, e.what(), "Acheron - fatal error", MB_OK | MB_ICONERROR);
        return 1;
    }
    return 0;
}
