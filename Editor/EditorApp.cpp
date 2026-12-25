// Acheron Studio — core: frame loop, viewport camera, gizmos, picking, scene operations,
// undo/redo and play mode. Panels live in EditorPanels.cpp.
#include "EditorApp.h"
#include "EditorMath.h"
#include <Acheron/Story/Story.h>
#include <Acheron/Core/CrashReport.h>
#include <Acheron/Game/Texts.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/Entity/EntityCheck.h>
#include <Acheron/Content/LtcFit.h>
#include <DirectXPackedVector.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Anim/ControlRig.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Content/AssetCooker.h>
#include <Acheron/Content/ClusterPages.h>
#include <Acheron/Content/ClusterStreamer.h>
#include <Acheron/Content/GamePackager.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Render/QualityPresets.h>
#include <Acheron/Render/RaytracingWorld.h>
#include <Acheron/Render/WeatherSystem.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/FighterClips.h>
#include <Acheron/World/Foliage.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/World/LightPattern.h>
#include <Acheron/World/LookZones.h>
#include <Acheron/World/FollowCamera.h>
#include <Acheron/World/CameraShake.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Morph.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/World/TreeGenerator.h>
#include <Acheron/World/Terrain.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/UI/Interface.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <wincodec.h>
#include <wrl/client.h>

namespace acheron::editor
{
    using namespace gfx;
    using namespace world;
    using Clock = std::chrono::steady_clock;

    namespace
    {
        constexpr usize kMaxUndo = 128;

        bool writeBmp(const std::string& path, const u8* rgba, u32 width, u32 height, u64 rowPitch)
        {
            const u32 rowBytes = (width * 3 + 3) & ~3u;
            const u32 dataSize = rowBytes * height;
            BITMAPFILEHEADER fh{};
            BITMAPINFOHEADER ih{};
            fh.bfType      = 0x4D42;
            fh.bfOffBits   = sizeof(fh) + sizeof(ih);
            fh.bfSize      = fh.bfOffBits + dataSize;
            ih.biSize      = sizeof(ih);
            ih.biWidth     = static_cast<LONG>(width);
            ih.biHeight    = static_cast<LONG>(height);
            ih.biPlanes    = 1;
            ih.biBitCount  = 24;
            ih.biCompression = BI_RGB;
            ih.biSizeImage = dataSize;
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

        // T6.2: decode any WIC-readable image (BMP/PNG) into 32bpp RGBA for golden compares.
        bool readImageWic(const std::string& path, std::vector<u8>& outRgba, u32& outW, u32& outH)
        {
            const std::wstring wpath(path.begin(), path.end());
            ComPtr<IWICImagingFactory> factory;
            HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
            if (FAILED(hr)) hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
            if (FAILED(hr)) return false;
            ComPtr<IWICBitmapDecoder> decoder;
            hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
            if (FAILED(hr)) return false;
            ComPtr<IWICBitmapFrameDecode> frame;
            hr = decoder->GetFrame(0, &frame);
            if (FAILED(hr)) return false;
            ComPtr<IWICFormatConverter> conv;
            hr = factory->CreateFormatConverter(&conv);
            if (FAILED(hr)) return false;
            hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
            if (FAILED(hr)) return false;
            UINT w = 0, h = 0;
            if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0) return false;
            outRgba.resize(static_cast<usize>(w) * h * 4);
            hr = conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(outRgba.size()), outRgba.data());
            if (FAILED(hr)) return false;
            outW = w;
            outH = h;
            return true;
        }

        // T16.4: encode a PNG via WIC (32bpp RGBA). Rows are repacked from the (256-byte
        // aligned) readback rowPitch into the tightly packed buffer WritePixels wants.
    }

        bool writeImagePngWic(const std::string& path, const u8* rgba, u32 width, u32 height, u64 rowPitch)
        {
            const std::wstring wpath(path.begin(), path.end());
            ComPtr<IWICImagingFactory> factory;
            HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
            if (FAILED(hr)) hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
            if (FAILED(hr)) return false;
            ComPtr<IWICStream> stream;
            if (FAILED(factory->CreateStream(&stream))) return false;
            if (FAILED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE))) return false;
            ComPtr<IWICBitmapEncoder> encoder;
            if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
            if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
            ComPtr<IWICBitmapFrameEncode> frame;
            if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) return false;
            if (FAILED(frame->Initialize(nullptr))) return false;
            if (FAILED(frame->SetSize(width, height))) return false;
            WICPixelFormatGUID pixFmt = GUID_WICPixelFormat32bppRGBA;
            if (FAILED(frame->SetPixelFormat(&pixFmt))) return false;
            std::vector<u8> packed(static_cast<usize>(width) * height * 4);
            for (u32 y = 0; y < height; ++y)
                std::memcpy(packed.data() + static_cast<usize>(y) * width * 4,
                            rgba + static_cast<u64>(y) * rowPitch, static_cast<usize>(width) * 4);
            if (pixFmt == GUID_WICPixelFormat32bppBGRA)  // what the PNG encoder settles on
                for (usize i = 0; i < packed.size(); i += 4) std::swap(packed[i], packed[i + 2]);
            else if (pixFmt != GUID_WICPixelFormat32bppRGBA) return false;
            if (FAILED(frame->WritePixels(height, width * 4, static_cast<UINT>(packed.size()), packed.data()))) return false;
            if (FAILED(frame->Commit())) return false;
            if (FAILED(encoder->Commit())) return false;
            return true;
        }

    namespace
    {

        // T6.3 --bench: mean + p95 of a sample set.
        struct BenchStat { f64 mean{ 0.0 }, p95{ 0.0 }; };
        BenchStat benchStat(std::vector<f64> v)
        {
            BenchStat r{};
            if (v.empty()) return r;
            f64 sum = 0.0;
            for (f64 d : v) sum += d;
            r.mean = sum / static_cast<f64>(v.size());
            std::sort(v.begin(), v.end());
            const usize idx = (std::min)(v.size() - 1, static_cast<usize>(std::ceil(0.95 * static_cast<f64>(v.size()))) - 1);
            r.p95 = v[idx];
            return r;
        }

        JsonValue benchMsObj(const BenchStat& s)
        {
            return JsonValue(JsonValue::Object{ { "mean", s.mean }, { "p95", s.p95 } });
        }

        // T17.5: aggregate one frame's CPU scopes by name (many scopes share a name, e.g. one
        // "PSO create" per pipeline built) and format the largest ones for the hitch report.
        std::string formatCauses(const std::vector<ProfileSample>& samples, usize maxEntries = 6)
        {
            std::unordered_map<std::string, f64> byName;
            for (const auto& s : samples) byName[s.name] += s.durationMs;
            std::vector<std::pair<std::string, f64>> v(byName.begin(), byName.end());
            std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            std::string out;
            const usize n = (std::min)(v.size(), maxEntries);
            for (usize i = 0; i < n; ++i) out += std::format(" '{}' {:.1f} ms", v[i].first, v[i].second);
            if (v.size() > n) out += std::format(" (+{} more)", v.size() - n);
            return out.empty() ? std::string(" (no CPU scopes recorded)") : out;
        }

        std::string readFile(const std::string& path)
        {
            std::ifstream f(path, std::ios::binary);
            if (!f) return {};
            std::stringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }

        constexpr u32 kAxisColors[3] = { ui::rgba(230, 70, 70), ui::rgba(120, 210, 70), ui::rgba(70, 130, 240) };
        constexpr u32 kHighlight     = ui::rgba(255, 220, 60);

        // ---- procedural 4K textures for the streaming gallery ------------------------------
        u32 hash32(u32 x)
        {
            x ^= x >> 16; x *= 0x7FEB352Du;
            x ^= x >> 15; x *= 0x846CA68Bu;
            x ^= x >> 16;
            return x;
        }
        f32 hashf(i32 x, i32 y, u32 seed)
        {
            return static_cast<f32>(hash32(static_cast<u32>(x) * 0x8DA6B343u ^ static_cast<u32>(y) * 0xD8163841u ^ seed) & 0xFFFFFFu) / 16777215.0f;
        }
        f32 valueNoise(f32 x, f32 y, u32 seed)
        {
            const f32 fx = std::floor(x), fy = std::floor(y);
            const i32 xi = static_cast<i32>(fx), yi = static_cast<i32>(fy);
            f32 tx = x - fx, ty = y - fy;
            tx = tx * tx * (3.0f - 2.0f * tx);
            ty = ty * ty * (3.0f - 2.0f * ty);
            const f32 a = hashf(xi, yi, seed), b = hashf(xi + 1, yi, seed), c = hashf(xi, yi + 1, seed), d = hashf(xi + 1, yi + 1, seed);
            return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
        }
        Vec3 hsv(f32 h, f32 s, f32 v)
        {
            h = h - std::floor(h);
            auto ch = [&](f32 n) {
                const f32 k = std::fmod(n + h * 6.0f, 6.0f);
                return v - v * s * std::clamp((std::min)(k, 4.0f - k), 0.0f, 1.0f);
            };
            return { ch(5.0f), ch(3.0f), ch(1.0f) };
        }

        struct GalleryPattern
        {
            u32 seed{ 0 };
            f32 hue{ 0 };
            f32 brickW{ 512 }, brickH{ 256 };
        };

        f32 smooth01(f32 e0, f32 e1, f32 x)
        {
            const f32 t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        // Height in [~0, ~1.2]: bevelled bricks with mortar grooves plus two octaves of noise.
        f32 galleryHeight(const GalleryPattern& p, f32 x, f32 y, f32* mortarDist = nullptr, i32* brickId = nullptr)
        {
            const f32 row = std::floor(y / p.brickH);
            const f32 ox  = std::fmod(row, 2.0f) * p.brickW * 0.5f;
            const f32 lx  = std::fmod(x + ox, p.brickW), ly = std::fmod(y, p.brickH);
            const f32 edge = (std::min)((std::min)(lx, p.brickW - lx), (std::min)(ly, p.brickH - ly));
            if (mortarDist) *mortarDist = edge;
            if (brickId) *brickId = static_cast<i32>(row) * 64 + static_cast<i32>(std::floor((x + ox) / p.brickW));
            f32 h = smooth01(5.0f, 24.0f, edge);
            h += (valueNoise(x / 48.0f, y / 48.0f, p.seed) - 0.5f) * 0.18f;
            h += (valueNoise(x / 5.0f, y / 5.0f, p.seed + 1) - 0.5f) * 0.07f;
            return h;
        }

        void generateGalleryTexture(u32 index, bool normal, u32 size, std::vector<u8>& rgba, JobSystem* jobs)
        {
            GalleryPattern p{};
            p.seed   = hash32(index * 7919u + 17u);
            p.hue    = static_cast<f32>(index) * 0.137f;
            p.brickW = (index % 3 == 0) ? 512.0f : (index % 3 == 1 ? 384.0f : 256.0f);
            p.brickH = p.brickW * 0.5f;
            rgba.assign(static_cast<usize>(size) * size * 4, 255);
            auto rows = [&](usize y0, usize y1) {
                for (usize yy = y0; yy < y1; ++yy)
                {
                    const f32 y = static_cast<f32>(yy) + 0.5f;
                    for (u32 xx = 0; xx < size; ++xx)
                    {
                        const f32 x = static_cast<f32>(xx) + 0.5f;
                        u8* o = rgba.data() + (yy * size + xx) * 4;
                        if (normal)
                        {
                            const f32 k = 6.0f;
                            const f32 dx = (galleryHeight(p, x + 1.0f, y) - galleryHeight(p, x - 1.0f, y)) * k;
                            const f32 dy = (galleryHeight(p, x, y + 1.0f) - galleryHeight(p, x, y - 1.0f)) * k;
                            const Vec3 n = Vec3(-dx, dy, 1.0f).normalized();
                            o[0] = static_cast<u8>(std::clamp(n.x * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
                            o[1] = static_cast<u8>(std::clamp(n.y * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
                            o[2] = static_cast<u8>(std::clamp(n.z * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f + 0.5f);
                        }
                        else
                        {
                            f32 mortar = 0.0f;
                            i32 brick = 0;
                            (void)galleryHeight(p, x, y, &mortar, &brick);
                            const f32 tone = 0.55f + 0.45f * hashf(brick, 3, p.seed);
                            Vec3 c = hsv(p.hue + (hashf(brick, 5, p.seed) - 0.5f) * 0.08f, 0.55f, 0.85f) * tone;
                            if (mortar < 6.0f) c = Vec3(0.62f, 0.6f, 0.57f) * (0.8f + 0.2f * valueNoise(x / 3.0f, y / 3.0f, p.seed + 2));
                            c = c * (0.8f + 0.35f * valueNoise(x / 2.5f, y / 2.5f, p.seed + 3));  // texel-level grain
                            if ((xx % 64u) == 0 || (yy % 64u) == 0) c = c * 0.78f;               // fine engraved grid
                            o[0] = static_cast<u8>(std::clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
                            o[1] = static_cast<u8>(std::clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
                            o[2] = static_cast<u8>(std::clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
                        }
                    }
                }
            };
            if (jobs) jobs->parallelFor(size, 16, rows);
            else rows(0, size);
        }
    }

    // =================================================================================
    // Lifetime
    // =================================================================================
    EditorApp::EditorApp(const EditorOptions& options)
        : m_options(options)
    {
        Profiler::instance().beginFrame();  // T17.5: scopes during construction = cold-start causes
        platform::AppWindowDesc wd{};
        wd.title     = L"Acheron Studio";
        // T16.4: offline capture renders at the requested output size instead of the editor layout size.
        wd.width     = options.captureDir.empty() && options.captureFilm.empty() ? options.windowWidth : options.captureWidth;
        wd.height    = options.captureDir.empty() && options.captureFilm.empty() ? options.windowHeight : options.captureHeight;
        wd.maximized = options.frames == 0;
        m_window = std::make_unique<platform::AppWindow>(wd);

        GfxDeviceDesc dd{};
        dd.enableDebugLayer    = options.debugLayer;
        dd.enableGpuValidation = options.gpuValidation;
        dd.psoWarmUp           = !options.noPsoWarmUp;
        dd.vramBudgetMB        = options.vramBudgetMB;
        // T17.5: --shader-cache <dir> redirects the DXC disk cache, the PSO library and
        // pso_cache.bin into <dir> (bench.ps1 cold-start pass points it at a wiped temp dir).
        if (!options.shaderCacheDir.empty())
        {
            dd.shaderCacheDirectory = options.shaderCacheDir;
            dd.pipelineCachePath    = (std::filesystem::path(options.shaderCacheDir) / "AcheronPipelines.bin").string();
        }
        m_device = std::make_unique<GfxDevice>(dd);
        m_device->setJobSystem(&m_jobs);
        m_device->pipelines().setReport(options.psoReport);

        SwapChainDesc sd{};
        sd.window           = m_window->handle();
        sd.width            = (std::max)(1u, m_window->width());
        sd.height           = (std::max)(1u, m_window->height());
        sd.srgbRenderTarget = false;  // UI and the viewport are already display-encoded
        sd.vsync            = options.frames == 0 || options.vsync;
        m_swapChain = std::make_unique<SwapChain>(*m_device, sd);
        m_pacer     = std::make_unique<FramePacer>(*m_device, *m_swapChain);

        m_graph    = std::make_unique<RenderGraph>(*m_device);
        m_graph->setAsyncComputeEnabled(!options.noAsync);
        m_assets   = std::make_unique<content::AssetDatabase>(*m_device);
        m_physics.setJobs(&m_jobs);  // T25.1
        m_scene.setMeshes([this](u64 id) { return m_assets->mesh(id); });
        (void)anim::registerBuiltinCharacter(*m_assets);
        (void)world::registerBuiltinFoliage(*m_assets);
        m_builtinAudio     = audio::registerBuiltinAudio(*m_assets);
        m_builtinScripts   = script::registerBuiltinScripts(*m_assets);
        m_builtinPrefabs   = world::registerBuiltinPrefabs(*m_assets);
        m_module.watch("GameModule.dll", "ModuleCache");  // T21.3
        reloadGameCode();
        scanClasses();  // T21.2
        m_builtinMatGraphs = content::registerBuiltinMaterialGraphs(*m_assets);
        m_activeMatGraph   = m_builtinMatGraphs.plasmaGraph;
        if (options.frames > 0) m_audio.setMuted(true);
        if (options.soundCard) { m_audio.setMuted(false); m_audio.setSilent(true); }  // T25.6
        if (!options.recordSound.empty()) { m_audio.setMuted(false); m_audio.record(options.recordSound); }  // T25.6
        m_renderer = std::make_unique<render::WorldRenderer>(*m_device, *m_assets);
        m_live = std::make_unique<render::LivePictures>(*m_device, *m_assets);  // T26.9
        m_live->audio = &m_audio;

        const f32 dpi = m_window->dpiScale();
        ui::Style& st = m_ui.style();
        st.scale          = dpi;
        st.fontSize       = std::round(15.0f * dpi);
        st.padding        = std::round(8.0f * dpi);
        st.itemSpacing    = std::round(4.0f * dpi);
        st.framePadding   = std::round(4.0f * dpi);
        st.indent         = std::round(16.0f * dpi);
        st.scrollbarWidth = std::round(10.0f * dpi);
        m_leftWidth    *= dpi;
        m_rightWidth   *= dpi;
        m_bottomHeight *= dpi;
        if (!m_font.build(L"Segoe UI", st.fontSize)) throw std::runtime_error("Failed to build the UI font");
        m_uiRenderer = std::make_unique<ui::UiRenderer>(*m_device, m_swapChain->renderTargetFormat());
        m_uiRenderer->uploadFont(m_font);
        m_ui.setFont(&m_font);

        if (!options.openScene.empty() && loadScene(options.openScene)) {}
        else if (options.whiteFurnace) createWhiteFurnaceScene();
        else if (options.sssLab) createSssLabScene();
        else if (options.creatureDemo) createCreatureDemoScene();
        else if (options.retargetDemo) createRetargetDemoScene();
        else if (options.translucencyLab) createTranslucencyLabScene();
        else if (options.decalLab) createDecalLabScene();
        else if (options.giRoom) createGiRoomScene();
        else if (options.nightCity > 0) createNightCityScene(options.nightCity);
        else if (options.reflectionLab) createReflectionLabScene();
        else if (options.areaLightLab) createAreaLightLabScene();
        else if (options.clusterLab > 0) createClusterLabScene(options.clusterLab);
        else if (options.clusterField > 0) createClusterFieldScene(options.clusterField, options.clusterCopies);
        else if (options.statueGallery > 0) createStatueGalleryScene(options.statueGallery);
        else if (options.forest > 0) createForestScene(options.forest);
        else if (options.megatexture) createMegatextureScene();
        else if (options.largeTerrain > 0) createLargeTerrainScene(options.largeTerrain);
        else if (options.ocean)
        {
            m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
            createLight(LightType::Directional);
            m_scene.registry().emplace<OceanComponent>(m_scene.createEntity("Ocean")).wind = options.oceanWind;
            if (options.oceanOvercast)
                m_scene.registry().each<EnvironmentComponent>([](EntityId, EnvironmentComponent& env) {
                    env.cloudCoverage = 1.f;
                    env.mieScale = 3.f;
                });
            const u64 stone = m_assets->resolve("builtin://material/Rough Stone", reflect::AssetKind::Material);
            auto& shore = m_scene.transform(createPrimitive("Beach", m_assets->plane, stone));
            shore.position = {-6, 0, 0};
            shore.scale = {100, 1, 150};
            shore.rotation = Quat::fromEulerDegrees({0, -13, -9});
            for (int j = 0; j < 7; ++j)
            {
                const float f = static_cast<float>(j);
                auto& rock = m_scene.transform(createPrimitive("Breakwater", m_assets->cube, stone));
                rock.position = {3.8f + 1.65f*f, -0.75f, 9.f + 3.2f*f};
                rock.scale = {1.2f + 0.21f*f, 5.f + 1.6f*std::sin(f*3.8f), 1.7f};
                rock.rotation = Quat::fromEulerDegrees({6.f*f, 23.f*f, 9.f*f-22.f});
            }
            m_viewports[0].camera.position = {0, 2, 0};
            m_viewports[0].camera.pitch = -0.13f;
            const EntityId cam = m_scene.createEntity("Main Camera");
            m_scene.registry().emplace<CameraComponent>(cam).primary = true;
            m_scene.transform(cam).position = {0, 2, 0};
            m_scene.transform(cam).rotation = Quat::fromEulerDegrees({7, 0, 0});
            m_selected = ecs::kNullEntity;
            m_scene.updateTransforms();
        }
        else if (options.pomLab) createPomLabScene();
        else if (options.materialLab) createMaterialLabScene();
        else if (options.smokeDemo) createSmokeDemoScene();
        else if (options.magicDemo) createMagicDemoScene();
        else if (options.combatDemo) { if (options.noCombatVfx) m_renderSettings.combatVfx = false; createCombatDemoScene(); }
        else if (options.phase3Demo) createPhase3DemoScene();
        else if (options.physicsDemo) createPhysicsDemoScene(options.physicsDemo);  // T25.1
        else if (options.worldDemo > 0) createWorldDemoScene(options.worldDemo);  // T25.4
        else if (options.soundsDemo) createSoundsDemoScene();  // T25.6
        else if (options.effectsDemo > 0) createEffectsDemoScene(options.effectsDemo, options.effectsByHand);  // T25.5
        else if (options.breakingDemo >= 0) createBreakingDemoScene(static_cast<u32>(options.breakingDemo));  // T25.9
        else if (options.buildingDemo >= 0) createBuildingDemoScene(static_cast<u32>(options.buildingDemo));  // T25.3
        else if (options.vehicleDemo >= 0) createVehicleDemoScene(static_cast<u32>(options.vehicleDemo));  // T25.2
        else if (options.navDemo) createNavDemoScene();  // T24.1
        else if (game::GameProject project; !options.project.empty() && project.load(levelFile("Content/Game.achgame")) && !project.start.empty() && loadScene(levelFile(project.start).generic_string())) {}  // T25.10
        else createDefaultScene();
        if (options.openMatGraphTab) m_bottomTab = 3;
        script::scriptDebugger().graphs = !options.noGraphDebug && (options.frames == 0 || !options.openGraph.empty() || !options.uiScript.empty());  // benchmarks run them as games do
        if (!options.uiScript.empty()) { m_uiScript.load(options.uiScript); m_ui.recordLabels(true); }
        if (!options.importGltf.empty()) importGltf(options.importGltf);
        if (!options.retargetGltf.empty()) runRetargetCli();
        if (options.lights > 0) createLightGrid(options.lights);
        if (options.objects > 0) createObjectField(options.objects);
        if (options.farMountains)
        {
            // T7.4 test geometry: a 2 km heightfield scaled 25x / 8x (50 km wide, up to 3.2 km high) so terrain
            // 10-30 km out exists to receive the far cloud shadow cascade; the flattened centre sits under the demo.
            const EntityId fm = m_scene.createEntity("Far Mountains");
            auto& ft = m_scene.registry().emplace<TerrainComponent>(fm);
            ft.worldSize = 2000.0f;
            ft.maxHeight = 400.0f;
            ft.resolution = 257;
            ft.chunksPerSide = 8;
            ft.noiseFrequency = 0.004f;
            ft.seed = 7;
            m_scene.transform(fm).position = { 0.0f, -60.0f, 0.0f };
            m_scene.transform(fm).scale = { 25.0f, 8.0f, 25.0f };
            world::updateSceneTerrains(m_scene, *m_assets, *m_device);
            m_build.update(m_scene, *m_assets, !m_playing);
        }
        if (options.giHills)
        {
            // T9.5 test geometry: hills around the demo (1 km terrain, flattened centre under the demo terrain) so
            // sunlit and shaded slopes exist 100-500 m out for the far DDGI cascades.
            const EntityId hills = m_scene.createEntity("GI Hills");
            auto& ht = m_scene.registry().emplace<TerrainComponent>(hills);
            ht.worldSize = 1000.0f;
            ht.maxHeight = 260.0f;
            ht.resolution = 257;
            ht.chunksPerSide = 8;
            ht.noiseFrequency = 0.006f;
            ht.seed = 11;
            m_scene.transform(hills).position = { 0.0f, -30.0f, 0.0f };
            world::updateSceneTerrains(m_scene, *m_assets, *m_device);
            m_build.update(m_scene, *m_assets, !m_playing);
        }
        if (options.fogCave)
        {
            // T7.9 test geometry: a stone cave mouth (two walls + roof + back) at z = 30 with a fog volume filling it
            const EntityId root = m_scene.createEntity("Fog Cave");
            m_scene.transform(root).position = { 0.0f, 3.5f, 0.0f };  // demo terrain is ~3.5 m high here
            const u64 stone = m_assets->resolve("builtin://material/Rough Stone", reflect::AssetKind::Material);
            const struct { Vec3 p, s; } parts[4] = { { { -4.5f, 3.0f, 34.0f }, { 1.0f, 6.0f, 10.0f } }, { { 4.5f, 3.0f, 34.0f }, { 1.0f, 6.0f, 10.0f } },
                                                     { { 0.0f, 6.5f, 34.0f }, { 10.0f, 1.0f, 10.0f } }, { { 0.0f, 3.0f, 39.5f }, { 10.0f, 6.0f, 1.0f } } };
            for (const auto& part : parts)
            {
                const EntityId e = createPrimitive("Cave Rock", m_assets->cube, stone, root);
                m_scene.transform(e).position = part.p;
                m_scene.transform(e).scale    = part.s;
            }
            const EntityId fv = m_scene.createEntity("Cave Fog", root);
            m_scene.registry().emplace<FogVolumeComponent>(fv).extents = { 4.5f, 3.5f, 6.0f };
            m_scene.transform(fv).position = { 0.0f, 2.5f, 33.0f };
            m_scene.updateTransforms();
        }
        if (options.textureBudgetMB > 0) m_assets->streamer().settings().budgetMB = options.textureBudgetMB;
        if (options.noTextureFeedback) m_assets->streamer().settings().streaming = false;
        if (options.debugView < static_cast<u32>(render::DebugView::Count)) m_renderSettings.debugView = static_cast<render::DebugView>(options.debugView);
        if (options.streamingGallery && options.statueGallery == 0 && !options.megatexture && options.largeTerrain == 0)
        {
            createStreamingGallery();
            m_viewports[0].camera.position = { 40.0f, 2.2f, -6.0f };
            m_viewports[0].camera.yaw      = 0.0f;
            m_viewports[0].camera.pitch    = -0.04f;
            m_viewports[0].cameraCut       = true;
        }
        if (options.clusterField > 0 || options.statueGallery > 0)
        {
            m_viewports[0].camera.position = { 0.0f, 3.0f, -3.0f };
            m_viewports[0].camera.yaw      = 0.0f;
            m_viewports[0].camera.pitch    = -0.12f;
            m_viewports[0].cameraCut       = true;
        }
        if (options.megatexture)
        {
            f32 ground = 0.0f;
            Vec3 n{};
            (void)world::sampleSceneTerrain(m_scene, 0.0, -300.0, ground, n);
            m_viewports[0].camera.position = { 0.0f, ground + 12.0f, -300.0f };
            m_viewports[0].camera.yaw      = 0.0f;
            m_viewports[0].camera.pitch    = -0.18f;
            m_viewports[0].cameraCut       = true;
        }
        if (options.forest > 0)
        {
            m_viewports[0].camera.position = { 0.0f, 24.0f, -40.0f };
            m_viewports[0].camera.yaw      = 0.0f;
            m_viewports[0].camera.pitch    = -0.12f;
            m_viewports[0].cameraCut       = true;
        }
        if (options.clusterLab > 0)
        {
            m_viewports[0].camera.position = { 0.0f, 2.7f, -8.5f };
            m_viewports[0].camera.yaw      = 0.0f;
            m_viewports[0].camera.pitch    = -0.2f;
            m_viewports[0].cameraCut       = true;
        }
        if (!options.preset.empty())  // T15.3: first, so that every other switch still counts
        {
            if (const auto preset = render::parseQualityPreset(options.preset)) render::applyQualityPreset(m_renderSettings, *preset);
            else ACH_LOG_WARN("Studio", "--preset '{}' is unknown (low, medium, high, ultra, cinematic)", options.preset);
        }
        if (options.preset.empty() || options.renderScale < 1.0f) m_renderSettings.renderScale = std::clamp(options.renderScale, 0.5f, 1.0f);
        if (options.forwardPath) m_renderSettings.meshletPipeline = false;
        if (options.noLod) m_renderSettings.meshLod = false;
        if (options.noClusterLod) m_renderSettings.clusterLod = false;
        if (options.exactCoverage) m_renderSettings.exactCoverage = true;
        if (options.preset.empty() || options.clusterLodPixels != 1.0f) m_renderSettings.clusterLodPixels = std::clamp(options.clusterLodPixels, 0.1f, 16.0f);
        if (options.noSwRaster) m_renderSettings.swRaster = false;
        if (options.noCutouts) m_renderSettings.cutouts = false;
        if (options.noTextureTiles) m_renderSettings.textureTiles = false;
        if (options.noLargeTerrain) m_renderSettings.largeTerrain = false;
        if (options.noTerrainVt) m_renderSettings.terrainVt = false;
        if (options.noTerrainHoles) m_renderSettings.terrainHoles = false;
        if (options.noGroundTextures) m_renderSettings.groundTextures = false;
        if (options.foliageLod > 0.0f) m_renderSettings.foliageLodScale = options.foliageLod;
        if (options.noAntiTiling) m_renderSettings.terrainAntiTiling = false;
        if (options.noBiomes) m_renderSettings.biomes = false;
        if (options.noGrass) m_renderSettings.grass = false;
        if (options.noTreeWind) m_renderSettings.treeWind = false;
        if (options.noGroundDeform) m_renderSettings.groundDeform = false;
        if (options.terrainVtPages > 0) m_renderSettings.terrainVtPages = options.terrainVtPages;
        m_renderSettings.directStorage = !options.noDirectStorage;
        m_renderSettings.cookCompress  = !options.noPakCompression;
        m_assets->fileReader().setDirect(m_renderSettings.directStorage);
        if (options.noClusterStreaming) m_renderSettings.clusterStreaming = m_renderSettings.cookClusterStreaming = false;
        if (options.noPakTextures) m_renderSettings.cookPakTextures = false;
        if (options.clusterPoolMB > 0) m_renderSettings.clusterPoolMB = options.clusterPoolMB;
        m_renderSettings.vramBudgetMB = options.vramBudgetMB;
        if (options.noVramBudget) m_renderSettings.vramBudget = false;
        if (options.noImpostors) m_renderSettings.impostors = false;
        if (options.noImpostorCards) m_renderSettings.impostorCards = false;
        if (options.noImpostorFade) m_renderSettings.impostorFade = false;
        m_renderSettings.swRasterPixels = std::clamp(options.swRasterPixels, 0.0f, 8.0f);
        m_renderSettings.swRasterMinTriangles = options.swRasterMinTriangles;
        if (options.binning) m_renderSettings.materialBinning = true;
        if (options.noForwardBinning) m_renderSettings.forwardBinning = false;
        if (options.forwardPrepass) m_renderSettings.forwardDepthPrepass = true;
        if (options.noForwardPrepass) m_renderSettings.forwardDepthPrepass = false;
        if (options.specularAa) m_renderSettings.specularAA = true;
        if (options.noSpecularAa) m_renderSettings.specularAA = false;
        if (options.noTaa) m_renderSettings.taa = false;
        if (options.latencyMode >= 0) m_renderSettings.latencyMode = static_cast<u32>(options.latencyMode);  // T15.6
        if (options.fpsLimit >= 0.0f) m_renderSettings.fpsLimit = options.fpsLimit;
        if (options.noAdaptiveShading) m_renderSettings.adaptiveShading = false;  // T15.4
        if (options.noLeanShading) m_renderSettings.leanShading = false;  // T19.1
        if (options.noFastFoliageGi) m_renderSettings.fastFoliageGi = false;  // T19.1
        if (options.shadingContrast >= 0.0f) m_renderSettings.adaptiveShadingContrast = options.shadingContrast;
        if (options.noRaytracing) m_renderSettings.ddgi = m_renderSettings.rtReflections = m_renderSettings.shortRangeGiRays = m_renderSettings.manyLights = false;
        if (options.noIncrementalRt) m_renderSettings.incrementalRt = false;  // T18.4
        if (options.noAtmosphere) m_renderSettings.atmosphere = false;
        if (options.noFog) m_renderSettings.volumetricFog = false;
        if (options.noOcean) m_renderSettings.ocean = false;
        if (options.noRivers) m_renderSettings.rivers = false;
        if (options.noWaterShading) m_renderSettings.waterShading = false;
        if (options.noUnderwater) m_renderSettings.underwater = false;
        if (options.noClouds) m_renderSettings.volumetricClouds = false;
        if (options.noNavigation) m_renderSettings.navigation = false;  // T24.1
        if (options.noMinds) m_renderSettings.minds = false;  // T24.2
        if (options.noStory) m_renderSettings.stories = false;  // T24.3
        m_renderSettings.showMinds = options.showMinds;
        m_entities.minds = &m_minds;
        if (options.noCloudBilateral) m_renderSettings.cloudBilateral = false;
        if (options.noCloudFlyThrough) m_renderSettings.cloudFlyThrough = false;
        if (options.noFogVolumes) m_renderSettings.fogVolumes = false;
        if (options.localShadows) m_renderSettings.localLightShadows = true;
        if (options.noLocalShadows) m_renderSettings.localLightShadows = false;
        if (options.noFogNoiseTex) m_renderSettings.fogNoiseTexture = false;
        if (options.noFogAmortize) m_renderSettings.fogTemporalAmortize = false;  // T17.4
        if (options.noGodRays) m_renderSettings.godRays = false;  // T20.1
        if (options.noLocalExposure) m_renderSettings.localExposure = false;  // T20.2
        if (options.noNightLight) m_renderSettings.nightLight = false;  // T20.2
        if (options.noCirrus) m_renderSettings.cirrus = false;
        if (options.noCloudShadowFar) m_renderSettings.cloudShadowFar = false;
        if (options.noAdaptiveClouds) m_renderSettings.adaptiveCloudQueue = false;
        if (options.noTerrainShadow) m_renderSettings.terrainHorizonShadow = false;
        if (options.noTimeOfDay) m_renderSettings.timeOfDay = false;
        m_renderSettings.timeOverride = options.timeOverride;
        m_renderSettings.daySpeed     = options.daySpeed;
        if (options.noWeather) m_renderSettings.weather = false;
        m_renderSettings.weatherOverride = options.weatherOverride;
        if (options.noFlakes) m_renderSettings.weatherFlakes = false;  // T26.1
        if (options.noLightning) m_renderSettings.lightning = false;
        if (options.noAurora) m_renderSettings.aurora = false;
        if (options.noSharedAir) m_renderSettings.sharedAir = false;  // T26.3
        if (options.noLookZones) m_renderSettings.lookZones = false;  // T26.2
        if (!options.weatherKind.empty())
        {
            m_renderSettings.weatherKind = world::findWeather(*m_assets, options.weatherKind);
            if (m_renderSettings.weatherKind == 0) ACH_LOG_WARN("Studio", "There is no weather '{}' in Content/Weather", options.weatherKind);
        }
        if (options.weatherDemo) m_renderSettings.weatherDemo = true;
        if (options.rainOnCamera) m_renderSettings.rainOnCamera = true;
        if (options.noAo) m_renderSettings.gtao = false;
        if (options.noContactShadows) m_renderSettings.contactShadows = false;
        if (options.noBentNormals) m_renderSettings.bentNormals = false;
        if (options.noProbeRelocation) m_renderSettings.ddgiProbeRelocation = false;
        if (options.noDdgiCascades) m_renderSettings.ddgiCascades = false;
        if (options.noSsgi) m_renderSettings.shortRangeGi = false;
        if (options.noSsgiRays) m_renderSettings.shortRangeGiRays = false;
        if (options.noRestir) m_renderSettings.manyLights = false;
        if (options.restir) m_renderSettings.manyLightsThreshold = 0;
        if (options.noEmissiveLights) m_renderSettings.emissiveLights = false;
        if (options.restirReference) m_renderSettings.manyLightsReference = true;
        if (options.noAreaLights) m_renderSettings.areaLights = false;
        if (options.noShadowSpread) m_renderSettings.shadowTurnSpread = false;
        if (options.noClothPages) m_renderSettings.shadowClothPieces = false;
        if (options.noShadowCache) m_renderSettings.shadowStaticCache = false;
        if (options.noShadowPlants) m_renderSettings.shadowPlantLayer = false;
        if (options.noCascadeCache) m_renderSettings.cascadeCache = false;  // T17.3
        if (options.noCameraRelative) m_renderSettings.cameraRelative = false;
        if (!options.cookClusterHierarchies) m_renderSettings.cookClusterHierarchies = false;
        if (options.noHybridReflections) m_renderSettings.hybridReflections = false;
        if (options.noScreenReflections) m_renderSettings.screenReflections = false;
        if (options.showProbes) m_renderSettings.ddgiShowProbes = true;
        if (options.noExtendedBrdf) m_renderSettings.extendedBrdf = false;
        if (options.noSss) m_renderSettings.subsurfaceScattering = false;
        if (options.translucency >= 0) m_renderSettings.translucency = options.translucency == 1;
        if (options.decals >= 0) m_renderSettings.decals = options.decals == 1;
        if (options.noPom) m_renderSettings.parallaxOcclusion = false;
        if (options.noSkin) m_renderSettings.skinShading = false;
        if (options.noEyes) m_renderSettings.eyeShading = false;
        if (options.noFur) m_renderSettings.fur = false;
        if (options.noFurSim) m_renderSettings.furSimulation = false;
        if (options.noFurCoat) m_renderSettings.furCoat = false;
        if (options.noMtFrame) m_renderSettings.multithreadedFrame = false;
        if (options.noUpdateRates) m_entities.useRates = false;  // T21.1
        setUpGame();  // T21.7
        if (options.frameThreads > 0) m_jobs.setFrameThreads(static_cast<u32>(options.frameThreads));
        if (options.furStrands >= 0) m_renderSettings.furStrandCharacters = static_cast<u32>(options.furStrands);
        if (options.noCloth) m_renderSettings.cloth = false;
        if (options.noDynamicBones) anim::setDynamicBonesEnabled(false);
        if (options.noRagdoll) anim::setRagdollsEnabled(false);
        if (options.noBodyPlacement) anim::setBodyPlacementEnabled(false);  // T26.4
        if (options.noCrowdLod) anim::crowdSettings().enabled = false;  // T26.12
        m_vibrates = !options.noVibration;  // T26.13
        m_audio.window = !options.noLoudnessWindow;
        if (options.crowdPoses > 0) anim::crowdSettings().poses = options.crowdPoses;
        if (options.noMotionMatching) anim::setMotionMatchingEnabled(false);  // T26.11
        if (options.noLivePictures) m_renderSettings.livePictures = false;  // T26.9
        if (options.noLightPatterns) m_renderSettings.lightPatterns = false;  // T26.8
        if (options.noFaces) anim::setFacesEnabled(false);  // T26.7
        if (options.noInertialBlend) anim::setInertialBlendingEnabled(false);
        if (options.noMorphs) m_renderSettings.morphs = false;
        if (options.noCharacterLod) m_renderSettings.characterLod = false;
        if (options.furPixels > 0.0f) m_renderSettings.furMinPixels = options.furPixels;
        if (options.noLayers) m_renderSettings.surfaceLayers = false;
        m_renderSettings.snowAmount = std::clamp(options.snow, 0.0f, 1.0f);
        m_renderSettings.dustAmount = std::clamp(options.dust, 0.0f, 1.0f);
        m_renderSettings.mossAmount = std::clamp(options.moss, 0.0f, 1.0f);
        if (options.particleOit) m_renderSettings.particleOit = true;
        if (options.noLitParticles) m_renderSettings.litParticles = false;
        if (options.noParticleFog) m_renderSettings.particleFog = false;
        if (options.noParticleFeatures) m_renderSettings.particleFeatures = false;
        if (options.noCombatVfx) m_renderSettings.combatVfx = false;
        m_renderSettings.brightness  = std::clamp(options.brightness, 0.5f, 1.8f);  // T25.10
        m_renderSettings.colorVision = static_cast<u32>(std::clamp(options.colorVision, 0, 3));
        if (options.whiteFurnace)
        {
            m_renderSettings.atmosphere       = false;
            m_renderSettings.volumetricFog    = false;
            m_renderSettings.volumetricClouds = false;
            m_renderSettings.gtao             = false;
            m_renderSettings.contactShadows   = false;
            m_renderSettings.shortRangeGi     = false;
            m_renderSettings.ddgi             = false;
            m_renderSettings.rtReflections    = false;
            m_renderSettings.autoExposure     = false;
            m_renderSettings.bloom            = false;
            m_renderSettings.motionBlur       = false;
            m_renderSettings.depthOfField     = false;
            m_renderSettings.colorGrading     = false;
            m_renderSettings.grid             = false;
        }
        m_renderSettings.deterministic = options.deterministic;  // T6.2: freeze the shader clock
        if (options.noMotionBlur || (options.deterministic && !options.motionBlur)) m_renderSettings.motionBlur = false;
        if (options.combatDemo)
        {
            const bool lowPreset = (options.preset == "low" || options.preset == "Low");
            if (!options.noCombatVfx && !options.noMotionBlur && !lowPreset) m_renderSettings.motionBlur = true;
            if (options.noCombatVfx) m_renderSettings.motionBlur = false;
        }
        if (options.motionBlur) m_renderSettings.motionBlur = true;
        if (options.shutterAngle >= 0.0f) m_renderSettings.motionBlurShutterAngle = std::clamp(options.shutterAngle, 0.0f, 360.0f);
        if (options.mbCameraScale >= 0.0f) m_renderSettings.motionBlurCameraScale = std::clamp(options.mbCameraScale, 0.0f, 2.0f);
        if (options.mbObjectScale >= 0.0f) m_renderSettings.motionBlurObjectScale = std::clamp(options.mbObjectScale, 0.0f, 2.0f);
        if (options.noDof) m_renderSettings.depthOfField = false;
        if (options.noColorGrading) m_renderSettings.colorGrading = false;
        if (options.legacyTaau) m_renderSettings.legacyTaau = true;
        if (options.drs)
        {
            m_renderSettings.dynamicResolution = true;
            m_renderSettings.drsTargetMs       = std::clamp(options.drsTargetMs, 2.0f, 100.0f);
            m_renderSettings.drsRoom           = std::clamp(options.drsRoom, 0.0f, 0.5f);
        }
        m_drs.reset(m_renderSettings.renderScale);

        // T16.4 — offline capture mode: fixed 1/60 s timestep, full internal resolution,
        // clean frame (no grid / selection outline), viewport fills the whole window, and
        // one PNG per m_captureEvery rendered frames into captureDir.
        if (!options.captureDir.empty() || !options.captureFilm.empty())
        {
            m_options.deterministic = true;  // offline capture always runs the fixed timestep
            m_captureActive = true;
            m_captureEvery  = (std::max)(1u, 60u / (std::max)(1u, options.captureFps));
            m_renderSettings.grid = false;
            m_renderSettings.selectionOutline = false;
            m_showIcons = false;
            if (!options.drs && options.renderScale >= 0.999f) m_renderSettings.renderScale = 1.0f;  // default capture to full resolution unless caller picked a scale
            std::error_code ec;
            if (!options.captureDir.empty()) std::filesystem::create_directories(options.captureDir, ec);
            if (!options.captureFilm.empty() && options.recordSound.empty()) { m_audio.setMuted(false); m_audio.record({}); }  // T26.9
            ACH_LOG_INFO("Studio", "T16.4 capture mode: dir '{}', {}x{}, {} fps (every {}th frame), fixed 1/60 s step",
                options.captureDir.empty() ? options.captureFilm : options.captureDir, options.captureWidth, options.captureHeight, 60u / m_captureEvery, m_captureEvery);
        }
        // T6.2: an offline deterministic run ignores the OS mouse and keyboard, so a cursor resting over the window
        // (Outliner hover highlight) or a stray click cannot change golden screenshots.
        if (m_options.deterministic && (m_options.frames > 0 || m_captureActive)) m_window->setInputFrozen(true);
        // T16.4 — spline camera sequencer with keyframed time of day and weather.
        if (!options.cinematic.empty() && !options.noCinematic)
        {
            m_cinematic.emplace();
            std::string err;
            const bool ok = options.cinematic == "default"
                ? (m_cinematic = CinematicSequence::defaultFlyover(), true)
                : m_cinematic->loadJson(options.cinematic, err);
            if (!ok)
            {
                ACH_LOG_ERROR("Studio", "T16.4 cinematic '{}' failed to load: {} — sequencer off", options.cinematic, err);
                m_cinematic.reset();
            }
            else
            {
                m_renderSettings.cinematicSequencer = true;
                ACH_LOG_INFO("Studio", "T16.4 cinematic '{}': {} keys, {:.1f} s", options.cinematic, m_cinematic->keys.size(), m_cinematic->duration);
            }
        }
        if (options.noCinematic) m_renderSettings.cinematicSequencer = false;
        // T16.4: a bare "--capture-dir <dir> --cinematic <seq>" renders exactly one pass of the
        // sequence at the fixed 1/60 s step, so a 60 s fly-over needs no explicit --frames.
        if (m_captureActive && m_options.frames == 0 && m_cinematic)
            m_options.frames = static_cast<u32>(std::ceil(m_cinematic->duration * 60.0f)) + 1u;
        if (options.viewports >= 4) m_viewportLayout = ViewportLayout::Quad4;
        else if (options.viewports >= 2) m_viewportLayout = ViewportLayout::Split2;
        m_viewports[0].projection = ViewportProjection::Perspective;
        m_viewports[1].projection = ViewportProjection::Top;
        m_viewports[1].orthoHeight = 28.0f;
        m_viewports[2].projection = ViewportProjection::Front;
        m_viewports[2].orthoTarget = { 0.0f, 2.0f, 0.0f };
        m_viewports[2].orthoHeight = 20.0f;
        m_viewports[3].projection = ViewportProjection::Right;
        m_viewports[3].orthoTarget = { 0.0f, 2.0f, 0.0f };
        m_viewports[3].orthoHeight = 20.0f;
        if (options.camera.size() >= 5)
        {
            m_viewports[0].camera.position = { options.camera[0], options.camera[1], options.camera[2] };
            if (options.cameraOnGround)
            {
                f32 ground = 0.0f;
                Vec3 n{};
                if (world::sampleSceneTerrain(m_scene, options.camera[0], options.camera[2], ground, n)) m_viewports[0].camera.position.y += ground;
            }
            m_viewports[0].camera.yaw      = options.camera[3];
            m_viewports[0].camera.pitch    = options.camera[4];
            m_viewports[0].cameraCut       = true;
        }
        if (options.heroDemo)  // T16.2: four metres in front of the camera
        {
            EditorCamera& c = m_viewports[0].camera;
            DVec3 at = c.position + DVec3(Vec3{ std::sin(c.yaw), 0.0f, std::cos(c.yaw) } * 4.0f);
            f32 ground = 0.0f;
            Vec3 n{};
            at.y = world::sampleSceneTerrain(m_scene, at.x, at.z, ground, n) ? ground : 0.0;
            m_scene.registry().each<CharacterControllerComponent>([](EntityId, CharacterControllerComponent& cc) { cc.enablePlayerInput = false; });
            const bool customCoatDemo = options.dynamicBonesDemo || options.clothingDemo || options.clothingMeshVerts > 0 || options.clothingLodDemo;
            const EntityId hero = spawnPlayer(at, c.yaw / kDegToRad, options.heroView.size() < 4 && !customCoatDemo);
            if (options.dynamicBonesDemo) (void)anim::attachHeroCoat(m_scene, *m_assets, hero);
            if (options.clothingDemo)  // T23.2: 3 running heroes side by side (Plain | Dynamic Bones | GPU Cloth)
            {
                // Keep a wide meadow clearing along the full demo run path so trees never block comparison views.
                const EntityId clear = m_scene.createEntity("ClothingDemoClearing");
                m_scene.registry().emplace<BiomeClearingComponent>(clear).radius = 65.0f;
                m_scene.transform(clear).position = at + DVec3(Vec3{ std::sin(c.yaw), 0.0f, std::cos(c.yaw) } * 30.0f);
                const Vec3 side = Vec3{ std::cos(c.yaw), 0.0f, -std::sin(c.yaw) } * 1.35f;
                // Center: Dynamic Bones (T23.1)
                (void)anim::attachHeroCoat(m_scene, *m_assets, hero);
                // Left: Plain Animation (static coat following rest bones)
                const EntityId heroPlain = spawnPlayer(at - DVec3(side), c.yaw / kDegToRad, false);
                m_scene.name(heroPlain) = "Hero Plain";
                m_scene.registry().get<CharacterControllerComponent>(heroPlain).enablePlayerInput = false;
                m_scene.registry().get<HeroComponent>(heroPlain).demoHeading = c.yaw / kDegToRad;
                const EntityId plainCoat = anim::attachHeroCoat(m_scene, *m_assets, heroPlain);
                m_scene.name(plainCoat) = "Hero Coat Plain";
                m_scene.registry().get<DynamicBonesComponent>(plainCoat).enabled = false;
                // Right: GPU Cloth (T23.2 Clothing tool)
                const EntityId heroCloth = spawnPlayer(at + DVec3(side), c.yaw / kDegToRad, false);
                m_scene.name(heroCloth) = "Hero Cloth";
                m_scene.registry().get<CharacterControllerComponent>(heroCloth).enablePlayerInput = false;
                m_scene.registry().get<HeroComponent>(heroCloth).demoHeading = c.yaw / kDegToRad;
                const EntityId clothCoat = anim::attachHeroCoat(m_scene, *m_assets, heroCloth);
                m_scene.name(clothCoat) = "Hero Coat Cloth";
                (void)content::convertHeroCoatToCloth(m_scene, *m_assets, clothCoat, 0, 25.0f);
            }
            else if (options.clothingMeshVerts > 0 || options.clothingLodDemo)  // T23.2: 5k/50k proxy perf & LOD demo
            {
                const EntityId coat = anim::attachHeroCoat(m_scene, *m_assets, hero);
                if (options.clothingMeshVerts >= 50000)
                {
                    const u64 mid = m_assets->addMesh("builtin://mesh/hero_coat_50k", "Hero Coat 50k", anim::makeHeroCoatMesh(200, 124), false);
                    m_scene.registry().get<MeshRendererComponent>(coat).mesh.id = mid;
                }
                else if (options.clothingMeshVerts >= 5000)
                {
                    const u64 mid = m_assets->addMesh("builtin://mesh/hero_coat_5k", "Hero Coat 5k", anim::makeHeroCoatMesh(64, 38), false);
                    m_scene.registry().get<MeshRendererComponent>(coat).mesh.id = mid;
                }
                (void)content::convertHeroCoatToCloth(m_scene, *m_assets, coat, 0, options.clothingLodDemo ? 8.0f : 50.0f);
            }
            if (options.animWaveDemo)
            {
                const u64 waveId = anim::ensureHeroWaveClip(*m_assets);
                if (waveId)
                {
                    anim::LayerOptions lo{};
                    lo.mask   = "UpperBody";
                    lo.weight = 1.0f;
                    lo.fadeIn = 0.2f;
                    (void)anim::addAnimLayer(m_scene, *m_assets, hero, waveId, lo);
                }
            }
            m_scene.registry().get<HeroComponent>(hero).demoHeading = c.yaw / kDegToRad;
            m_scene.updateTransforms();
        }
        // T10.1 test harness: move the whole scene (and the start cameras) far from the origin.
        if (options.worldOffset.size() >= 3)
        {
            const DVec3 off{ options.worldOffset[0], options.worldOffset[1], options.worldOffset[2] };
            const auto roots = m_scene.roots();
            for (const EntityId e : roots) m_scene.transform(e).position += off;
            m_scene.registry().each<FoliageComponent, TransformComponent>([&](EntityId, FoliageComponent& fc, TransformComponent&) { fc.instanceOrigin += off; });
            m_scene.updateTransforms();
            for (ViewportPane& pane : m_viewports)
            {
                pane.camera.position += off;
                pane.camera.orbitPivot = (DVec3(pane.camera.orbitPivot) + off).toFloat();
                pane.orthoTarget = (DVec3(pane.orthoTarget) + off).toFloat();
                pane.cameraCut = true;
            }
            ACH_LOG_INFO("Studio", "T10.1 world offset ({}, {}, {}) applied to {} root entities", off.x, off.y, off.z, roots.size());
        }
        if (options.cascadedShadows) m_renderSettings.shadowTechnique = render::ShadowTechnique::Cascaded;
        if (!options.gradePreset.empty() || !options.tonemap.empty() || options.lensEffects || options.physicalExposure)
        {
            m_scene.registry().each<EnvironmentComponent>([&](EntityId, EnvironmentComponent& ec) {
                if (options.gradePreset == "neutral")      applyColorGradePreset(ec, ColorGradePreset::Neutral);
                else if (options.gradePreset == "sunset")  applyColorGradePreset(ec, ColorGradePreset::WarmSunset);
                else if (options.gradePreset == "storm")   applyColorGradePreset(ec, ColorGradePreset::ColdStorm);

                if (options.tonemap == "aces")        ec.tonemapCurve = TonemapCurve::Aces;
                else if (options.tonemap == "filmic") ec.tonemapCurve = TonemapCurve::Filmic;

                if (options.lensEffects)
                {
                    ec.lensFlareIntensity  = 0.35f;
                    ec.chromaticAberration = 0.35f;
                    ec.vignetteIntensity   = 0.42f;
                    ec.filmGrainIntensity  = 0.18f;
                }
                if (options.physicalExposure)
                {
                    ec.physicalExposure = true;
                    if (options.physFStop > 0.0f)   ec.cameraApertureFStop = options.physFStop;
                    if (options.physShutter > 0.0f) ec.cameraShutterSpeed  = options.physShutter;
                    if (options.physIso > 0.0f)     ec.cameraIso           = options.physIso;
                }
            });
        }
        if (!options.select.empty()) select(m_scene.findByName(options.select));

        m_renderer->prepareGraphMaterials(m_renderSettings);  // T18.3: together, before the first frame asks for them one by one
        if (!options.packageDir.empty())
        {
            const auto res = packageGame(options.packageDir, "AcheronGame", options.packageFor, options.packageAddOn);
            if (!res.ok) ACH_LOG_ERROR("Packager", "CLI packaging failed: {}", res.error);
        }

        m_clean = takeSnapshot("Initial");
        m_dirty = false;
        ACH_LOG_INFO("Studio", "Acheron Studio ready on {} ({} entities, {} meshes, {} materials)", m_device->caps().adapterName,
            m_scene.entityCount(), m_assets->meshes().size(), m_assets->materials().size());
        Profiler::instance().endFrame();  // T17.5: startup scopes stay readable until frame 0 begins
    }

    EditorApp::~EditorApp()
    {
        m_audio.stopAll();  // playing voices read the clips in m_assets from XAudio2's thread
        m_device->waitIdle();
        for (ViewportPane& vp : m_viewports)
        {
            if (vp.texture.isValid()) m_device->destroy(vp.texture);
        }
        if (m_captureBuffer.isValid()) m_device->destroy(m_captureBuffer);
        if (m_frameCaptureBuffer.isValid()) m_device->destroy(m_frameCaptureBuffer);
        m_uiRenderer.reset();
        m_live.reset();  // T26.9
        m_renderer.reset();
        m_scene.clear();
        m_assets.reset();
        m_graph.reset();
        m_pacer.reset();
        m_swapChain.reset();
    }

    int EditorApp::run()
    {
        auto last = Clock::now();
        const auto start = last;
        // T17.5: CPU scopes recorded while the app was constructed (device, scene load, asset
        // cook) are the cold-start causes; keep them until frame 0's beginFrame clears them.
        m_startupCauses = Profiler::instance().copyLastCpuSamples();
        if (m_options.frames > 0) m_cpuFrameTimes.reserve(m_options.frames);
        // T18.3: new or changed shaders compile on worker threads; the window stays alive and says so.
        for (u32 done = 0, all = 0; m_device->pipelines().startupProgress(done, all);)
        {
            m_window->setTitle(std::format(L"Acheron Studio - preparing shaders {} of {}", done, all));
            if (!m_window->update()) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        crashDetail("Graphics card", m_device->caps().adapterName);  // T25.10
        if (m_options.frames == 0 || m_options.autosave > 0.0f) lookForAutosave();
        while (!m_quit || !mayEnd())
        {
            const auto begin = Clock::now();
            if (m_editorFrame == 30) Profiler::instance().collectSections(m_options.frames > 0);
            Profiler::instance().beginFrame();  // T17.5: per-frame CPU scopes for hitch attribution
            // T15.6: the waits come first, so the input the frame is made from is as new as possible.
            m_pacer->configure(static_cast<LatencyMode>((std::min)(m_renderSettings.latencyMode, 2u)), m_renderSettings.fpsLimit);
            if (m_pacer->mode() != LatencyMode::Off && !m_window->minimized()) m_pacer->waitForFrame();
            if (!m_window->update()) { m_quit = true; continue; }
            if (m_uiScript.active()) m_window->replaceInput(m_uiScript.next(m_ui));
            m_pacer->inputSampled();
            const auto now = Clock::now();
            // T6.2 --deterministic: fixed 60 Hz step instead of the wall clock.
            const f32 dt = m_options.deterministic
                ? (1.0f / 60.0f)
                : (std::min)(std::chrono::duration<f32>(now - last).count(), 0.1f);
            last = now;
            frame(dt);
            Profiler::instance().endFrame();
            // T17.5: real wall-clock ms of frame() incl. the present wait. The on-screen readout
            // stays faked under --deterministic; this measurement is always real.
            const f64 cpuMs = std::chrono::duration<f64, std::milli>(Clock::now() - begin).count();
            m_cpuFrameMs = m_options.deterministic
                ? 1000.0 / 60.0
                : cpuMs;
            if (m_options.frames > 0)
            {
                m_cpuFrameTimes.push_back(cpuMs);
                const u32 frameIdx = static_cast<u32>(m_cpuFrameTimes.size()) - 1;  // m_editorFrame is already 1-based here
                if (frameIdx == 0)
                {
                    FILETIME created{}, unused{}, nowFt{};
                    GetProcessTimes(GetCurrentProcess(), &created, &unused, &unused, &unused);
                    GetSystemTimeAsFileTime(&nowFt);
                    const auto ticks = [](FILETIME f) { return (static_cast<u64>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
                    m_timeToFirstFrameMs = static_cast<f64>(ticks(nowFt) - ticks(created)) / 1e4;
                }
                if (cpuMs > 33.0) m_cpuHitches.push_back({ frameIdx, cpuMs, Profiler::instance().copyLastCpuSamples() });
            }
            if (m_options.frames && m_editorFrame >= m_options.frames) break;
        }
        m_device->waitIdle();
        captureScreenshot();

        const f64 secs = std::chrono::duration<f64>(Clock::now() - start).count();
        const render::WorldRenderStats& rs = m_renderer->stats();
        if (rs.clusterLod)
        {
            // T10.3: the CPU reference (selectClusterCut, T10.2) for every hierarchy instance, against the GPU counters.
            u64 cpuClusters = 0, cpuTriangles = 0;
            std::vector<u32> cut;
            m_scene.registry().each<MeshRendererComponent, TransformComponent>([&](ecs::EntityId, MeshRendererComponent& mr, TransformComponent& t) {
                const content::MeshAsset* mesh = m_assets->mesh(mr.mesh.id);
                if (!mr.visible || !mesh || !mesh->clusterHierarchy || mesh->dagGroupCount == 0) return;
                const Mat4 W = t.world.withTranslation((t.worldPosition - rs.clusterView.origin).toFloat());
                const Vec3 eye = W.inverse().transformPoint((rs.clusterView.eye - rs.clusterView.origin).toFloat());
                if (rs.clusterView.inViewOnly)  // T16.8: as ClusterLodSelectCS: what is outside the view has no camera cut
                {
                    const auto& V = rs.clusterView.viewProj.m;
                    const auto& L = W.m;
                    const f32 scale = (std::max)({ Vec3(L._11, L._12, L._13).length(), Vec3(L._21, L._22, L._23).length(), Vec3(L._31, L._32, L._33).length() });
                    const Vec3 c = W.transformPoint(mesh->sphere.xyz());
                    const f32 r = mesh->sphere.w * scale * 1.05f + 0.1f;
                    const f32 x = c.x * V._11 + c.y * V._21 + c.z * V._31 + V._41, y = c.x * V._12 + c.y * V._22 + c.z * V._32 + V._42, w = c.x * V._14 + c.y * V._24 + c.z * V._34 + V._44;
                    const f32 lx = Vec3(V._11, V._21, V._31).length(), ly = Vec3(V._12, V._22, V._32).length(), lw = Vec3(V._14, V._24, V._34).length();
                    if (w <= -r * lw || std::abs(x) >= w + (lw + lx) * r || std::abs(y) >= w + (lw + ly) * r) return;
                }
                // The instance scale divides the eye distance as it multiplies the error: uniform scale -> mesh-space test.
                std::vector<u8> pages, groups;  // T10.5: with the pages that are there now (exact once streaming has settled)
                if (mesh->clusterPages)
                {
                    pages.resize(mesh->clusterPages->pages.size());
                    for (u32 p = 0; p < pages.size(); ++p) pages[p] = m_assets->clusterStreamer().resident(mesh->firstPage + p) ? 1 : 0;
                    content::groupResidency(*mesh->clusterPages, pages, groups);
                }
                content::selectClusterCut(*mesh->clusterHierarchy, eye, mesh->windHierarchy ? rs.foliageTau : rs.clusterTau, cut, mesh->clusterPages ? &groups : nullptr);
                cpuClusters += cut.size();
                for (u32 ci : cut) cpuTriangles += mesh->clusterHierarchy->clusters[ci].triangleCount;
            });
            ACH_LOG_INFO("Studio", "Cluster LOD check: camera cut GPU {} clusters / {} triangles, CPU reference {} clusters / {} triangles", rs.clusterCutClusters,
                rs.clusterCutTriangles, cpuClusters, cpuTriangles);
            if (rs.coveredPixels)
                ACH_LOG_INFO("Studio", "Cluster LOD density: {} triangles drawn over {} covered pixels = {:.3f} triangles per pixel", rs.trianglesDrawn,
                    rs.coveredPixels, static_cast<f64>(rs.trianglesDrawn) / rs.coveredPixels);
        }
        if (const auto& ts = m_renderer->stats().terrain; ts.active)
        {
            ACH_LOG_INFO("Studio", "Large terrain: {} levels, {} tiles resident ({} wanted), {} uploaded, {} evicted, reach at least {:.2f} | {} patches ({} late), {} into shadow pages | CPU update {:.2f} ms max",
                ts.levels, ts.resident, ts.wanted, ts.uploadsTotal, ts.evicted, ts.shortest, ts.patches, ts.patchesLate, ts.shadowPatches, m_terrainUpdateMs);
            if (m_options.exactCoverage) ACH_LOG_INFO("Studio", "Large terrain holes: {} pixels in {} frames", m_terrainHoles, m_terrainHoleFrames);
            if (const auto& vt = m_renderer->stats().terrainVt; vt.active)
                ACH_LOG_INFO("Studio", "Terrain virtual texture: {} levels, {} of {} pages resident, {} asked for, {} missing | {} baked, {} of them again, {} evicted | {} roads, {} decals | bias {:.2f} | CPU update {:.2f} ms last, {:.2f} ms max",
                    vt.levels, vt.resident, vt.pool, vt.wanted, vt.missing, vt.bakedTotal, vt.rebaked, vt.evicted, vt.roads, vt.decals, vt.bias, vt.updateMs, m_terrainVtMs);
        }
        if (const u32 stamps = m_renderer->stats().groundStamps; stamps > 0) ACH_LOG_INFO("Studio", "Ground deformation: {} stamps", stamps);
        if (const auto& fs = m_renderer->stats().fur; fs.active || fs.coats > 0)
            ACH_LOG_INFO("Studio", "Fur: {} on screen, {} strands, {} drawn, {} guides simulated, {} coats", fs.furs, fs.strands, fs.drawn, fs.guides, fs.coats);
        if (const auto& cs = m_renderer->stats().cloth; cs.cloths > 0)
            ACH_LOG_INFO("Studio", "Cloth: {} simulated, {} particles, {} links, {} capsules near them", cs.cloths, cs.particles, cs.links, cs.capsules);
        if (const auto& gs = m_renderer->stats().grass; gs.active)
            ACH_LOG_INFO("Studio", "Grass: {} blocks, {} mesh shader groups (up to {:.2f} M blades), {} pushers", gs.blocks, gs.groups, static_cast<f64>(gs.blades) * 1e-6, gs.pushers);
        if (const auto& bs = m_renderer->stats().biomes; bs.active)
            ACH_LOG_INFO("Studio", "Biomes: {} species, {} tiles ({} missing), {} instances, {} drawn as meshes | {} tiles placed, {} instances did not fit | pool {} of {} chunks | worker {:.1f} ms per tile, {:.1f} ms max | CPU update {:.2f} ms last, {:.2f} ms max",
                bs.species, bs.tiles, bs.missing, bs.instances, bs.meshes, bs.placedTotal, bs.overflow, bs.usedChunks, bs.poolChunks, bs.tileCpuMs, bs.tileCpuMaxMs, bs.updateMs, m_biomeMs);
        const f64 gpuN = static_cast<f64>((std::max)(m_gpuSamples, 1u));
        ACH_LOG_INFO("Studio", "Summary: {} frames in {:.2f} s = {:.1f} FPS avg | {} entities | GPU gfx {:.3f} ms | {} path, {} meshlets, render {}x{}",
            m_editorFrame, secs, m_editorFrame / (std::max)(secs, 1e-3), m_scene.entityCount(), m_device->profiler().queueTimeMs(QueueType::Graphics),
            rs.meshletPath ? "meshlet" : "forward", rs.meshlets, rs.renderWidth, rs.renderHeight);
        ACH_LOG_INFO("Studio", "{}", describeTiming(*m_pacer));
        ACH_LOG_INFO("Studio", "GPU averages over {} frames: graphics busy {:.3f} ms, async compute {:.3f} ms, graphics frame span {:.3f} ms | render graph {} batches, {} async passes{} | barriers: graphics {:.3f} ms, async wait {:.3f} ms",
            m_gpuSamples, m_gpuGfxSum / gpuN, m_gpuAsyncSum / gpuN, m_gpuSpanSum / gpuN, m_graph->stats().batches, m_graph->stats().asyncComputePasses,
            m_graph->asyncComputeEnabled() ? "" : " (async compute off)", m_gpuGfxBarrierSum / gpuN, m_gpuAsyncBarrierSum / gpuN);
        if (m_mostPlayers > 0) ACH_LOG_INFO("Studio", "Players: {}, {} pictures", m_mostPlayers, m_players.views().size());  // T25.7
        m_net->report();
        if (m_spriteFrames > 0) ACH_LOG_INFO("Studio", "2D: {} sprites, {} tile maps | CPU {:.3f} ms on average over {} frames", m_sprites.sprites(), m_sprites.maps(), m_spriteMsSum / m_spriteFrames, m_spriteFrames);
        if (m_breakFrames > 0) ACH_LOG_INFO("Studio", "Breaking (T25.9): {} things, {} broken, {} loose bodies | CPU {:.3f} ms on average, {:.3f} ms at most over {} frames, cut in {:.1f} ms", m_breaks.stats().things, m_breaks.stats().broken, m_breaks.stats().loose,
                         m_breakMsSum / m_breakFrames, m_breaks.stats().most, m_breakFrames, m_breaks.stats().cutMs);
        if (m_physicsFrames > 0)  // T25.1
        {
            const physics::SimPhysicsStats& ps = m_physics.stats();
            ACH_LOG_INFO("Studio", "Physics (T25.1): {} bodies ({} awake), {} colliders, {} joints, {} contact points | CPU {:.3f} ms average over {} frames, {:.3f} ms at most", ps.rigidBodies, ps.activeBodies, ps.colliders, ps.joints, ps.contacts,
                         m_physicsMsSum / m_physicsFrames, m_physicsFrames, m_physicsMsMost);
            if (ps.wheels + ps.wings + ps.floating > 0) ACH_LOG_INFO("Studio", "Vehicles and water (T25.2): {} wheels, {} wings, {} floating bodies (at the end)", ps.wheels, ps.wings, ps.floating);
        }
        if (m_mindFrames > 0)  // T24.2
        {
            const mind::MindStats& ms = m_minds.stats();
            ACH_LOG_INFO("Studio", "AI (T24.2): {} senses, {} minds | CPU {:.3f} ms average over {} frames, {:.3f} ms at most | last frame: {} rays, {} thoughts", ms.senses, ms.minds, m_mindMsSum / m_mindFrames, m_mindFrames, m_mindMsMost, ms.rays, ms.thoughts);
        }
        if (const std::string told = m_game->story().report(); !told.empty()) ACH_LOG_INFO("Studio", "{}", told);  // T24.3
        if (const std::string told = m_audio.report(); !told.empty()) ACH_LOG_INFO("Studio", "{}", told);  // T25.6
        if (const world::Felt most = m_players.mostFelt(); most.low + most.high > 0.0f) ACH_LOG_INFO("Studio", "Vibration (T26.13): up to {:.2f} heavy, {:.2f} light", most.low, most.high);
        if (const std::string told = m_live->report(); !told.empty()) ACH_LOG_INFO("Studio", "{}", told);  // T26.9
        if (const game::StreamStats& ls = m_game->stream().stats(); ls.parts > 0)  // T25.4
            ACH_LOG_INFO("Studio", "Levels in pieces (T25.4): {} of {} here, {} topmost entities, {} pictures | {} came, {} went, {} at once | {:.2f} ms last, {:.2f} ms most", ls.here, ls.parts, ls.entities, ls.pictures, ls.arrived, ls.left, ls.atOnce, ls.ms, ls.mostMs);
        if (m_navFrames > 0)  // T24.1
        {
            const NavStats& ns = m_navigation.stats();
            if (m_build.count() > 0) ACH_LOG_INFO("Studio", "Building (T25.3): {} blocks and spline meshes, {} made since the start, {:.3f} ms last", m_build.count(), m_build.made(), m_build.milliseconds());
            if (const anim::CrowdStats& cs = anim::crowdStats(); cs.characters > 1 && cs.frames > 0)  // T26.12
                ACH_LOG_INFO("Studio", "Crowd (T26.12): {} characters, {} of them with a pose less than every frame (stretched {:.2f}) | on average {:.1f} new poses, {:.1f} shown anew and {:.1f} shared a frame | {} skinned meshes stood still in the last frame",
                    cs.characters, cs.slower, cs.stretch, static_cast<f64>(cs.allPosed) / static_cast<f64>(cs.frames), static_cast<f64>(cs.allShown) / static_cast<f64>(cs.frames), static_cast<f64>(cs.allShared) / static_cast<f64>(cs.frames), m_renderer->stats().standingSkins);
            ACH_LOG_INFO("Studio", "Navigation (T24.1): {} tiles ({} building), {} polygons, {} links, {} agents ({} moving) | CPU {:.3f} ms average over {} frames, {:.3f} ms last (stream {:.3f}, path {:.3f}, agents {:.3f}) | paths {} ({} partial, {} failed, {} repaired) | tile build {:.2f} ms average, {:.2f} ms max, {} built",
                ns.tiles, ns.tilesBuilding, ns.polys, ns.links, ns.agents, ns.agentsMoving, m_navMsSum / m_navFrames, m_navFrames, ns.lastUpdateMs,
                ns.lastStreamMs, ns.lastPathMs, ns.lastAgentMs,
                ns.paths, ns.pathPartialTotal, ns.pathFailedTotal, ns.pathRepairedTotal, ns.tileBuildMsAvg, ns.tileBuildMsMax, ns.tilesBuiltTotal);
        }
        // T17.5: CPU frame-time hitch report — real wall-clock ms per frame (incl. present wait),
        // so CPU stalls that the GPU-only lines above cannot see are caught here.
        if (!m_options.packageDir.empty() && m_options.packageFor.empty() && m_device->framesShown() >= 30) m_device->pipelines().exportList((std::filesystem::path(m_options.packageDir) / "ShaderCache").string());  // T16.6
        if (!m_cpuFrameTimes.empty())
        {
            std::vector<f64> srt = m_cpuFrameTimes;
            std::sort(srt.begin(), srt.end());
            const f64 cpuMax = srt.back();
            const usize p99idx = (std::min)(srt.size() - 1, static_cast<usize>(std::ceil(0.99 * static_cast<f64>(srt.size()))) - 1);
            const f64 cpuP99 = srt[p99idx];
            u32 hitches33 = 0;
            for (f64 v : m_cpuFrameTimes) if (v > 33.0) ++hitches33;
            ACH_LOG_INFO("Studio", "CPU frame max {:.2f} ms, p99 {:.2f} ms, hitches {} (>33 ms) | time-to-first-frame {:.0f} ms",
                cpuMax, cpuP99, hitches33, m_timeToFirstFrameMs);
            if (constexpr usize kWarm = 120; m_cpuFrameTimes.size() > kWarm * 2)
            {
                const auto worst = std::max_element(m_cpuFrameTimes.begin() + kWarm, m_cpuFrameTimes.end());
                ACH_LOG_INFO("Studio", "After the first {} frames: longest {:.2f} ms (frame {}), {} over 20 ms, {} over 16.7 ms of {}", kWarm, *worst, worst - m_cpuFrameTimes.begin(),
                    std::count_if(m_cpuFrameTimes.begin() + kWarm, m_cpuFrameTimes.end(), [](f64 v) { return v > 20.0; }),
                    std::count_if(m_cpuFrameTimes.begin() + kWarm, m_cpuFrameTimes.end(), [](f64 v) { return v > 16.7; }), m_cpuFrameTimes.size() - kWarm);
            }
            if (m_timeToFirstFrameMs > 50.0)
                ACH_LOG_INFO("Studio", "COLD-START {:.0f} ms to first frame — startup scopes:{}", m_timeToFirstFrameMs, formatCauses(m_startupCauses));
            for (const CpuHitch& h : m_cpuHitches)
                ACH_LOG_INFO("Studio", "HITCH frame {:3} {:8.2f} ms:{}", h.frame, h.ms, formatCauses(h.causes));
        }
        // T15.1: where the CPU frame goes, without its waits for the GPU and the display.
        if (const u32 n = Profiler::instance().sectionFrames(); n > 0)
        {
            f64 wall = 0.0, waits = 0.0;
            for (usize i = 30; i < m_cpuFrameTimes.size(); ++i) wall += m_cpuFrameTimes[i];
            const std::vector<CpuSection> sections = Profiler::instance().sections();
            for (const CpuSection& s : sections)
                if (!s.worker && (s.name == "Present wait" || s.name == "Begin frame (GPU wait)" || s.name == "Present")) waits += s.sumMs;
            ACH_LOG_INFO("Studio", "CPU averages over {} frames: work {:.3f} ms, waits {:.3f} ms, frame {:.3f} ms", n, (wall - waits) / n, waits / n, wall / n);
            for (const CpuSection& s : sections)
                if (s.sumMs / n >= 0.005)
                    ACH_LOG_INFO("Studio", "  CPU {}{}{:<{}} {:.3f} ms{}", s.worker ? "(worker) " : "", std::string(s.depth * 2, ' '), s.name, 40 - (std::min)(s.depth * 2, 20u), s.sumMs / n,
                        s.count > n + n / 10 ? std::format(" in {:.1f} parts", static_cast<f64>(s.count) / n) : "");
        }
        {
            std::vector<std::pair<f32, std::string>> slow;
            m_graph->passRecordTimes([&](std::string_view name, f32 ms) { slow.emplace_back(ms, name); });
            std::sort(slow.begin(), slow.end(), std::greater<>());
            std::string text;
            f32 sum = 0.0f;
            for (usize i = 0; i < slow.size(); ++i)
            {
                sum += slow[i].first;
                if (i < 6) text += std::format("{}{} {:.3f}", i ? ", " : "", slow[i].second, slow[i].first);
            }
            ACH_LOG_INFO("Studio", "CPU recording: {} passes in {} command lists, {:.3f} ms on one thread | {}", slow.size(), m_graph->stats().commandLists, sum, text);
        }
        ACH_LOG_INFO("Studio", "Sky upkeep average over {} frames: {:.4f} ms (sky capture {:.4f} ms)", m_gpuSamples, m_gpuSkySum / gpuN,
            m_gpuSkyCaptureSum / gpuN);
        {
            // Graphics-queue idle gaps of the last profiled frame: where it waited (on a fence, or
            // for submission). Pairs with the async compute timeline printed below them.
            std::vector<const gfx::GpuProfiler::ScopeResult*> gfxScopes, asyncScopes;
            for (const auto& r : m_device->profiler().results())
            {
                if (r.depth != 0) continue;
                if (r.queue == QueueType::Graphics) gfxScopes.push_back(&r);
                else if (r.queue == QueueType::Compute) asyncScopes.push_back(&r);
            }
            const auto byStart = [](const auto* a, const auto* b) { return a->startMs < b->startMs; };
            std::sort(gfxScopes.begin(), gfxScopes.end(), byStart);
            std::sort(asyncScopes.begin(), asyncScopes.end(), byStart);
            f64 end = 0.0, idle = 0.0;
            std::string gaps;
            for (const auto* s : gfxScopes)
            {
                const f64 gap = s->startMs - end;
                if (gap > 0.005)
                {
                    idle += gap;
                    gaps += std::format(" [{:.3f} before '{}' @{:.3f}]", gap, s->name, s->startMs);
                }
                end = (std::max)(end, s->startMs + s->durationMs);
            }
            ACH_LOG_INFO("Studio", "Graphics queue idle {:.3f} ms in the last frame:{}", idle, gaps.empty() ? std::string(" none") : gaps);
            std::string timeline;
            for (const auto* s : asyncScopes) timeline += std::format(" ['{}' @{:.3f} +{:.3f}]", s->name, s->startMs, s->durationMs);
            if (!timeline.empty()) ACH_LOG_INFO("Studio", "Async compute timeline (own clock origin):{}", timeline);
            if (m_graph->stats().asyncComputePasses > 0) ACH_LOG_INFO("Studio", "Render graph batches (last frame):{}", m_graph->describeBatches());
        }
        ACH_LOG_INFO("Studio", "Meshlets rasterized: {} of {} (phase 1: {}, phase 2: {})", rs.meshletsDrawn, rs.meshlets, rs.meshletsPhase1, rs.meshletsPhase2);
        ACH_LOG_INFO("Studio", "Material binning: {} ({} bins, {} textured) | shading code: {} | forward binning: {} | forward depth prepass: {} | SSSS: {}", rs.materialBinning ? "on" : "off", rs.materialBins, rs.texturedBins, render::shadeFeatureText(rs.shadeFeatures),
            rs.forwardBinning ? "on" : "off", m_renderSettings.forwardDepthPrepass ? "on" : "off",
            rs.subsurfaceScattering ? "active" : (m_renderSettings.subsurfaceScattering ? "standby" : "off"));
        ACH_LOG_INFO("Studio", "Translucency: {} ({} translucent instances) | particle OIT: {}", m_renderSettings.translucency ? "on" : "off", rs.translucentInstances, m_renderSettings.particleOit ? "on" : "off");
        ACH_LOG_INFO("Studio", "Particles: {} emitters | lit: {} | fog coupling: {} | features: {} ({} ribbons, {} mesh, {} light slots)",
                     rs.particleEmitters,
                     m_renderSettings.litParticles ? (rs.litParticlesActive ? "active" : "standby") : "off",
                     m_renderSettings.particleFog ? (rs.particleFogActive ? "active" : "standby") : "off",
                     m_renderSettings.particleFeatures ? (rs.particleFeaturesActive ? "active" : "standby") : "off",
                     rs.particleRibbons, rs.particleMeshEmitters, rs.particleLightSlots);
        ACH_LOG_INFO("Studio", "Decals: {} ({} decals)", m_renderSettings.decals ? "on" : "off", rs.decals);
        ACH_LOG_INFO("Studio", "Parallax occlusion + height blend: {}", m_renderSettings.parallaxOcclusion ? "on" : "off");
        ACH_LOG_INFO("Studio", "Terrain anti-tiling: {}", m_renderSettings.terrainAntiTiling ? "on" : "off");
        ACH_LOG_INFO("Studio", "Skin detail: {} | eyes: {}", m_renderSettings.skinShading ? "on" : "off", m_renderSettings.eyeShading ? "on" : "off");
        ACH_LOG_INFO("Studio", "Surface layers: {} (snow {:.2f}, dust {:.2f}, moss {:.2f})", m_renderSettings.surfaceLayers ? "on" : "off",
                     m_renderSettings.snowAmount, m_renderSettings.dustAmount, m_renderSettings.mossAmount);
        ACH_LOG_INFO("Studio", "Weather (T7.7): {} (state {:.2f}, wetness {:.2f}, rain {:.2f}, {} drops, occl {}, lens {})",
                     m_renderSettings.weather ? (rs.weatherActive ? "active" : "standby") : "off",
                     rs.weatherStateValue, rs.weatherWetness, rs.weatherRain, rs.rainDropCount,
                     rs.rainOcclusionActive ? "on" : "off", m_renderSettings.rainOnCamera ? "on" : "off");
        if (const world::WeatherNow& wn = m_scene.weatherNow(); wn.active && wn.kind != 0)
            ACH_LOG_INFO("Studio", "Weather kind (T26.1): {} ({:.0f}%): {} flakes, snow {:.2f}, dust {:.2f}, wind {:.1f} m/s, {} strikes, aurora {:.2f}", m_assets->nameOf(wn.kind), wn.share * 100.0f, rs.weatherFlakes,
                         rs.weatherSnow, rs.weatherDust, wn.wind, rs.weatherStrikes, wn.aurora);
        ACH_LOG_INFO("Studio", "Camera-relative: {} | render origin ({:.0f}, {:.0f}, {:.0f})", m_renderSettings.cameraRelative ? "on" : "off",
                     rs.renderOrigin.x, rs.renderOrigin.y, rs.renderOrigin.z);
        ACH_LOG_INFO("Studio", "God rays: {}", rs.godRays ? "on" : "off");
        ACH_LOG_INFO("Studio", "GTAO: {} | bent normals: {}", rs.gtaoActive ? "on" : "off", rs.bentNormalsActive ? "on" : "off");
        ACH_LOG_INFO("Studio", "Many lights: {} | {} local lights ({} area), {} emissive triangles", rs.manyLightsActive ? "ReSTIR" : "clustered", rs.localLights, rs.areaLights, rs.emissiveTriangles);
        ACH_LOG_INFO("Studio", "Reflections: {}", !rs.hybridReflectionsActive ? (rs.rtReflectionsActive ? "rays only (T3)" : "sky only")
                     : !rs.rtReflectionsActive ? "hybrid, screen only" : m_renderSettings.screenReflections ? "hybrid, screen + rays" : "hybrid, rays only");
        ACH_LOG_INFO("Studio", "Short-range GI: {} | radius {:.1f} m | ray fallback {}", rs.shortRangeGiActive ? "on" : "off", m_renderSettings.shortRangeGiRadius,
            rs.shortRangeGiRaysActive ? "on" : "off");
        ACH_LOG_INFO("Studio", "Motion blur: {} (shutter {:.0f} deg, camera {:.2f}x, object {:.2f}x)", rs.motionBlurActive ? "on" : "off",
            m_renderSettings.motionBlurShutterAngle, m_renderSettings.motionBlurCameraScale, m_renderSettings.motionBlurObjectScale);
        if (m_combatDemo.active())
            ACH_LOG_INFO("Studio", "Combat VFX (T16.3): {} (t={:.2f} s, timeScale={:.2f}x)", m_renderSettings.combatVfx ? "on" : "off", m_combatDemo.time(), m_combatDemo.timeScale());
        ACH_LOG_INFO("Studio", "Depth of field: {} (focus {:.2f} m, f/{:.1f}, {:.0f} mm{})", rs.dofActive ? "on" : "off",
            rs.dofFocusDistance, rs.dofFStop, rs.dofFocalLengthMm, rs.dofCinematic ? ", cinematic" : "");
        ACH_LOG_INFO("Studio", "Color pipeline: {} (LUT {}, tonemap {}, exposure {}, lens {}{})",
            m_renderSettings.colorGrading ? "on" : "off",
            rs.colorGradingActive ? "active" : "bypass",
            rs.filmicTonemap ? "filmic" : "aces",
            rs.physicalExposureActive ? std::format("physical EV100 {:.2f}", rs.physicalEv100) : (m_renderSettings.autoExposure ? "auto" : "manual"),
            rs.lensEffectsActive ? "on" : "off",
            rs.lensFlareActive ? "+flare" : "");
        {
            const auto& ds = m_drs.stats();
            if (rs.shadingTiles > 0) ACH_LOG_INFO("Studio", "Adaptive shading: {:.1f}% of {} tiles at quarter rate", 100.0f * static_cast<f32>(rs.coarseTiles) / static_cast<f32>(rs.shadingTiles), rs.shadingTiles);
            ACH_LOG_INFO("Studio", "Upscaler: {} (scale {:.0f}% [{}x{}], reactive {}) | Dynamic resolution: {}{}",
                !m_renderSettings.taa ? "off" : (rs.enhancedUpscaler ? "T14.7" : "legacy"),
                rs.activeRenderScale * 100.0f, rs.renderWidth, rs.renderHeight,
                rs.reactiveMaskActive ? "on" : "off",
                ds.active ? "on" : "off",
                ds.active ? std::format(" (target {:.1f} ms, filtered span {:.2f} ms, range {:.0f}..{:.0f}%, adj {} [up {} / down {}])",
                    ds.targetMs, ds.filteredSpanMs, ds.minScaleSeen * 100.0f, ds.maxScaleSeen * 100.0f,
                    ds.adjustments, ds.stepUps, ds.stepDowns) : std::string());
        }
        if (rs.ddgiActive || rs.rtReflectionsActive)
        {
            ACH_LOG_INFO("Studio", "Raytracing: {} TLAS instances, {} BLAS | TLAS builds {} / refits {} / skipped {} | DDGI probes per frame {} of {}",
                rs.rtInstances, rs.rtBlasCount, rs.rtTlasBuilds, rs.rtTlasUpdates, rs.rtTlasSkips, rs.ddgiProbesUpdated, rs.ddgiProbes);
            if (rs.rtCompactedBlas > 0 || rs.rtDynBlasBuilds > 0 || rs.rtDynBlasRefits > 0 || rs.rtGpuDescsActive)
                ACH_LOG_INFO("Studio", "Incremental RT AS (T18.4): {} | static BLAS compacted {} ({:.1f} -> {:.1f} KiB, saved {:.1f}%) | dyn BLAS builds {} / refits {} | GPU descs {}",
                    m_renderSettings.incrementalRt ? "on" : "off",
                    rs.rtCompactedBlas,
                    rs.rtBlasUncompactedBytes / 1024.0,
                    rs.rtBlasCompactedBytes / 1024.0,
                    rs.rtBlasUncompactedBytes > 0 ? 100.0 * static_cast<f64>(rs.rtBlasUncompactedBytes - rs.rtBlasCompactedBytes) / static_cast<f64>(rs.rtBlasUncompactedBytes) : 0.0,
                    rs.rtDynBlasBuilds, rs.rtDynBlasRefits,
                    rs.rtGpuDescsActive ? "on" : "off");
        }
        if (rs.ddgiActive)
            ACH_LOG_INFO("Studio", "DDGI cascades: {} | spacing {:.1f} .. {:.1f} m, reach {:.0f} m | terrain sky visibility {}", rs.ddgiCascades, rs.ddgiCascadeSpacing[0],
                rs.ddgiCascadeSpacing[(std::max)(rs.ddgiCascades, 1u) - 1], 5.5f * rs.ddgiCascadeSpacing[(std::max)(rs.ddgiCascades, 1u) - 1], rs.terrainSkyVisibility ? "on" : "off");
        if (rs.ddgiActive)
            ACH_LOG_INFO("Studio", "DDGI probe relocation: {} | probes {} active / {} sleeping / {} off / {} relocated | rays this frame {} of {}",
                rs.ddgiRelocationActive ? "on" : "off", rs.ddgiProbesActive, rs.ddgiProbesSleeping, rs.ddgiProbesOff, rs.ddgiProbesRelocated,
                rs.ddgiRaysPerFrame, rs.ddgiRaysPerFrameFull);
        ACH_LOG_INFO("Studio", "Mesh LOD {}: instances per LOD {} / {} / {} / {} / {} / {} / {} / {} ({} extra LOD levels in the asset database)",
            m_renderSettings.meshLod ? "on" : "off", rs.lodInstances[0], rs.lodInstances[1], rs.lodInstances[2], rs.lodInstances[3],
            rs.lodInstances[4], rs.lodInstances[5], rs.lodInstances[6], rs.lodInstances[7], m_assets->stats().meshLods);
        if (rs.clusterLod || !m_renderSettings.clusterLod)
            ACH_LOG_INFO("Studio", "Cluster LOD {}: {} instances, error {:.2f} px | camera cut {} clusters / {} triangles, shadow cut {} clusters / {} triangles, drawn {} triangles{}",
                rs.clusterLod ? "on" : "off", rs.clusterInstances, m_renderSettings.clusterLodPixels, rs.clusterCutClusters, rs.clusterCutTriangles,
                rs.clusterShadowClusters, rs.clusterShadowTriangles, rs.trianglesDrawn, rs.clusterOverflow ? std::format(", {} instances did not fit", rs.clusterOverflow) : std::string());
        if (const content::ClusterStreamingStats& cs = m_assets->clusterStreamer().stats(); cs.pages > 0)
            ACH_LOG_INFO("Studio", "Cluster streaming {}: {} meshes, {} of {} pages resident ({} root), pool {:.0f} MiB of {:.0f} MiB (peak {:.0f}), {} loaded / {} evicted, {:.0f} MiB uploaded, missing {} ({} on screen), {} dependency violations, CPU {:.3f} ms",
                m_renderSettings.clusterStreaming ? "on" : "off", cs.meshes, cs.residentPages, cs.pages, cs.rootPages, cs.poolBytes / 1048576.0, cs.totalBytes / 1048576.0,
                cs.peakUsedSlots / 8.0, cs.pagesLoaded, cs.pagesEvicted, cs.bytesUploaded / 1048576.0, cs.missingPages, cs.missingOnScreen, cs.violations, cs.cpuMs);
        if (const std::string io = m_assets->describeStreaming(); !io.empty()) ACH_LOG_INFO("Studio", "{}", io);  // T15.2
        if (rs.impostors || rs.impostorsWaiting > 0)
            ACH_LOG_INFO("Studio", "Impostors {}: {} objects, {} drawn, {} (object, shadow page) pairs, {} mesh instances | {} loaded, {} baked, {} waiting | drew into shadow pages in {} frames", rs.impostors ? "on" : "off",
                rs.impostorObjects, rs.impostorsDrawn, rs.impostorShadowPairs, rs.foliageInstances, rs.impostorsLoaded, rs.impostorsBaked, rs.impostorsWaiting, m_impostorShadowFrames);
        ACH_LOG_INFO("Studio", "Software raster {}: {} clusters / {} triangles (largest triangle {:.2f} px; {} triangles qualify, runs from {})", rs.swRaster ? "on" : "off",
            rs.swClusters, rs.swRaster ? rs.swTriangles : 0u, m_renderSettings.swRasterPixels, rs.swTriangles, m_renderSettings.swRasterMinTriangles);
        ACH_LOG_INFO("Studio", "Shadows: {} | VSM pages resident {} / {}, last frame rendered {} pages with {} draws | local shadow lights {} | static layer: {} pages reused, {} built with {} draws", rs.vsmActive ? "virtual" : "cascaded",
            rs.vsmPagesResident, rs.vsmPoolPages, rs.vsmPagesRendered, rs.vsmCommands, rs.vsmLocalLights,
            rs.vsmPagesReused, rs.vsmPagesBuilt, rs.vsmStaticCommands);
        if (rs.cascadeCacheActive) ACH_LOG_INFO("Studio", "Cascade cache: last frame {} cascades kept, {} drawn again, {} copies between the static and the final layer", rs.cascadesCached, rs.cascadesRebuilt, rs.cascadeCopies);
        {
            const content::StreamingStats& ts = m_assets->streamer().stats();
            if (const auto& es = m_entities.stats(); es.instances > 0 && m_entityFrames > 0)
                ACH_LOG_INFO("Studio", "Entities: {} instances of classes, {} with logic, {} asleep | {:.0f} updated per frame, {:.3f} ms on average{}", es.instances, es.withLogic,
                             es.asleep, static_cast<f64>(m_entityUpdates) / m_entityFrames, m_entityMs / m_entityFrames, m_entities.useRates ? "" : " (update rates off)");
            if (m_game->saved() + m_game->loaded() > 0)
                ACH_LOG_INFO("Studio", "Game: {} facts, {} saved ({:.1f} KiB, {:.2f} ms of the frame, {:.2f} ms in the background), {} loaded ({:.1f} ms)", m_entities.facts.all().size(), m_game->saved(),
                             m_game->times().bytes / 1024.0, m_game->times().collectMs, m_game->times().writeMs, m_game->loaded(), m_game->times().loadMs);
            if (const script::ScriptStats& ss = script::scriptStats(); ss.runs > 0 && m_entityFrames > 0)
                ACH_LOG_INFO("Studio", "Scripts: {} handlers ran, {:.0f} instructions each, {} errors", ss.runs, static_cast<f64>(ss.instructions) / static_cast<f64>(ss.runs), ss.errors);
            if (const anim::RagdollStats& doll = anim::lastRagdollStats(); doll.blows + doll.falls > 0)
                ACH_LOG_INFO("Studio", "Ragdolls (T23.4): {} blows, {} falls, {} stood up | CPU {:.3f} ms on average over {} frames with a moving one", doll.blows, doll.falls, doll.stood, doll.cpuMs / static_cast<f64>((std::max<u64>)(doll.frames, 1)), doll.frames);
            ACH_LOG_INFO("Studio", "Texture streaming: {} textures ({} streamed), resident {:.1f} MiB of {:.0f} MiB budget, wanted {:.1f} MiB, full chains {:.1f} MiB, {} mips loaded / {} evicted, {:.1f} MiB uploaded",
                ts.textures, ts.streamed, ts.residentBytes / 1048576.0, ts.budgetBytes / 1048576.0, ts.wantedBytes / 1048576.0,
                ts.fullBytes / 1048576.0, ts.mipsLoaded, ts.mipsEvicted, ts.bytesUploaded / 1048576.0);
            if (ts.tiledTextures > 0)
                ACH_LOG_INFO("Studio", "Texture tiles: {} textures, {} of {} tiles resident, wanted {}, missing {}, {} loaded / {} evicted, peak {:.1f} MiB, pool {:.0f} MiB, CPU {:.3f} ms (worst {:.2f})",
                    ts.tiledTextures, ts.tilesResident, ts.tiles, ts.tilesWanted, ts.tilesMissing, ts.tilesLoaded, ts.tilesEvicted, ts.peakResidentBytes / 1048576.0, ts.poolBytes / 1048576.0, ts.tileCpuMs, ts.tileCpuMaxMs);
        }
        {   // T15.5
            const gfx::GpuMemoryAllocator::Stats ms = m_device->memory().stats();
            ACH_LOG_INFO("Studio", "Video memory: process {:.0f} MiB of {:.0f} MiB | resources {:.0f} MiB in {:.0f} MiB of blocks | other heaps {:.0f} MiB", ms.currentUsageBytes / 1048576.0,
                ms.budgetBytes / 1048576.0, ms.usedBytes / 1048576.0, ms.reservedBytes / 1048576.0, ms.externalBytes / 1048576.0);
            const gfx::VramBudget& vb = m_device->vram();
            ACH_LOG_INFO("Studio", "Video memory budget {}{}: {:.0f} MiB allowed, {:.0f} MiB outside the pools, {:.0f} MiB missing, quality step {} of {}", vb.enabled() ? "on" : "off",
                vb.state().forced ? " (forced)" : "", vb.state().budget / 1048576.0, vb.state().fixed / 1048576.0, vb.state().deficit / 1048576.0, vb.pressure(), gfx::VramBudget::kMaxPressure);
            for (const gfx::VramBudget::Pool& p : vb.pools())
                ACH_LOG_INFO("Studio", "  VRAM pool {:<20} {:7.1f} MiB, wants {:7.1f} (least {:.1f}, most {:.1f})", p.name, p.used / 1048576.0, p.wanted / 1048576.0, p.minimum / 1048576.0, p.maximum / 1048576.0);
            const auto owners = m_device->memory().owners();
            for (usize i = 0; i < (std::min<usize>)(owners.size(), 40); ++i)
                ACH_LOG_INFO("Studio", "  VRAM {:<40} {:8.1f} MiB  ({})", owners[i].name, owners[i].bytes / 1048576.0, owners[i].count);
        }
        // Averages over the same frames as the line above; a pass that did not run every frame counts with its share.
        if (!m_passLog.empty())          // --pass-log: does one pass change its pace during the run?
        {
            const usize step = (std::max)(usize{ 1 }, m_passLog.size() / 60);
            std::string line;
            for (usize i = 0; i < m_passLog.size(); i += step) line += std::format(" {:.2f}", m_passLog[i]);
            std::ranges::sort(m_passLog);
            const auto at = [&](f64 share) { return m_passLog[static_cast<usize>(share * static_cast<f64>(m_passLog.size() - 1))]; };
            ACH_LOG_INFO("Studio", "Pass '{}': least {:.3f}, 25% {:.3f}, half {:.3f}, 75% {:.3f}, 95% {:.3f}, most {:.3f} ms | every {}. frame:{}", m_options.passLog,
                         at(0.0), at(0.25), at(0.5), at(0.75), at(0.95), at(1.0), step, line);
        }
        for (const PassSum& p : m_gpuPassSums)
            ACH_LOG_INFO("Studio", "  GPU {:<22} {:.3f} ms{}", p.name, p.sum / gpuN, p.barrier ? " (barrier/wait)" : "");
        if (m_gpuPassSums.empty())      // a run too short for averages: the last frame
            for (const auto& r : m_device->profiler().results())
                ACH_LOG_INFO("Studio", "  GPU {:<22} {:.3f} ms{}", r.name, r.durationMs, r.kind == gfx::GpuScopeKind::Barrier ? " (barrier/wait)" : "");
        if (!m_options.bench.empty()) writeBenchReport();  // T6.3: Tools/logs/bench/<name>.json
        if (m_captureActive)  // T16.4: capture summary + manifest next to the PNG sequence
        {
            const auto& fp = m_frameCaptureFootprint.Footprint;
            const f64 fps = 60.0 / static_cast<f64>(m_captureEvery);
            ACH_LOG_INFO("Studio", "CAPTURE: {} PNG frames -> {} ({}x{}, {:.0f} fps, {:.1f} s at fixed 1/60 s step, cinematic '{}')",
                m_captureCount, m_options.captureDir, fp.Width, fp.Height, fps, m_editorFrame / 60.0, m_options.cinematic);
            const JsonValue man(JsonValue::Object{
                { "frames", m_captureCount },
                { "width", static_cast<u32>(fp.Width) },
                { "height", static_cast<u32>(fp.Height) },
                { "fps", fps },
                { "seconds", m_editorFrame / 60.0 },
                { "fixedStepSeconds", 1.0 / 60.0 },
                { "cinematic", m_options.cinematic },
            });
            if (!m_options.captureDir.empty())
            {
                std::ofstream mf(m_options.captureDir + "\\manifest.json", std::ios::binary | std::ios::trunc);
                if (mf) mf << json::write(man, true);
            }
            if (m_filmWriter)  // T26.9
            {
                std::string why;
                if (m_filmWriter->close(why)) ACH_LOG_INFO("Studio", "CAPTURE: the film {} is written", m_options.captureFilm);
                else ACH_LOG_ERROR("Studio", "CAPTURE: the film {} is not complete: {}", m_options.captureFilm, why);
                m_filmWriter.reset();
            }
        }
        ACH_LOG_INFO("Studio", "D3D12 validation errors this run: {}", m_device->pollDebugMessages() + Logger::instance().getErrorCount());
        // T6.2: golden-image compare after the screenshot was written (exit code 3 on mismatch).
        if (!m_options.compare.empty() && !m_options.screenshot.empty())
            return compareWithGolden();
        if (m_uiScript.failed()) return 4;
        return 0;
    }

    void EditorApp::captureScreenshot()
    {
        if (!m_captureBuffer.isValid()) return;
        const Buffer& cb = m_device->get(m_captureBuffer);
        const auto& fp = m_captureFootprint.Footprint;
        const bool ok = writeBmp(m_options.screenshot, cb.mapped + m_captureFootprint.Offset, fp.Width, fp.Height, fp.RowPitch);
        ACH_LOG_INFO("Studio", "Screenshot {} -> {}", ok ? "written" : "FAILED", m_options.screenshot);
        m_device->destroy(m_captureBuffer);
        m_captureBuffer = {};
    }

    // T6.2: compare the screenshot BMP against a golden BMP. Per-pixel Rec.709 luminance
    // difference; PSNR over luminance; "bad" = pixels with |diff| > 0.05. Exit code 3 when
    // bad% exceeds the tolerance (default 0.5%).
    int EditorApp::compareWithGolden() const
    {
        std::vector<u8> shot, golden;
        u32 sw = 0, sh = 0, gw = 0, gh = 0;
        if (!readImageWic(m_options.screenshot, shot, sw, sh) || !readImageWic(m_options.compare, golden, gw, gh))
        {
            ACH_LOG_ERROR("Studio", "IMAGE COMPARE: FAILED to load '{}' or golden '{}'", m_options.screenshot, m_options.compare);
            return 3;
        }
        if (sw != gw || sh != gh)
        {
            ACH_LOG_ERROR("Studio", "IMAGE COMPARE: SIZE MISMATCH {}x{} vs golden {}x{} -> bad 100%", sw, sh, gw, gh);
            return 3;
        }
        const u64 n = static_cast<u64>(sw) * sh;
        f64 mse = 0.0;
        u64 bad = 0;
        for (u64 i = 0; i < n; ++i)
        {
            const f32 ls = (0.2126f * shot[i * 4 + 0] + 0.7152f * shot[i * 4 + 1] + 0.0722f * shot[i * 4 + 2]) / 255.0f;
            const f32 lg = (0.2126f * golden[i * 4 + 0] + 0.7152f * golden[i * 4 + 1] + 0.0722f * golden[i * 4 + 2]) / 255.0f;
            const f32 d = ls - lg;
            mse += static_cast<f64>(d) * d;
            if (std::fabs(d) > 0.05f) ++bad;
        }
        mse /= static_cast<f64>(n);
        const f64 psnr   = mse > 0.0 ? 10.0 * std::log10(1.0 / mse) : 999.0;
        const f64 badPct = 100.0 * static_cast<f64>(bad) / static_cast<f64>(n);
        // The compare runs on the 8-bit display-encoded BMP, where a 10% sun change only moves
        // PSNR to ~51 dB with 0 bad pixels, so a PSNR floor flags deliberate changes too.
        // Self-compares measure 87+ dB, leaving a wide margin. See Docs/Graphics/Phase6.md.
        constexpr f64 kPsnrFlagDb = 60.0;
        const bool flagged = badPct > static_cast<f64>(m_options.compareTolerancePct) || psnr < kPsnrFlagDb;
        ACH_LOG_INFO("Studio", "IMAGE COMPARE: PSNR {:.2f} dB, bad {:.3f}% (tolerance {:.2f}%, psnr floor {:.0f} dB, luminance error > 0.05, {}x{}, golden {}) -> {}",
            psnr, badPct, static_cast<f64>(m_options.compareTolerancePct), kPsnrFlagDb, sw, sh, m_options.compare,
            flagged ? "FLAGGED" : "ok");
        return flagged ? 3 : 0;
    }

    // T6.3 --bench: write Tools/logs/bench/<name>.json with per-pass GPU ms (mean/p95 over the
    // steady-state frames), frame span, VRAM use and meshlets drawn. Consumed by
    // Tools/dev/bench.ps1 and compared against Tools/perf_baseline.json.
    void EditorApp::writeBenchReport()
    {
        namespace fs = std::filesystem;
        wchar_t exeBuf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
        const fs::path root = fs::path(exeBuf).parent_path().parent_path();  // build-acheron -> repo root
        const fs::path dir  = root / "Tools" / "logs" / "bench";
        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path out = dir / (m_options.bench + ".json");

        const render::WorldRenderStats& rs = m_renderer->stats();
        const gfx::GpuMemoryAllocator::Stats mem = m_device->memory().stats();
        const BenchStat span = benchStat(m_benchSpan);
        const BenchStat meshlets = benchStat(m_benchMeshlets);

        // T17.5: CPU frame-time stats over ALL frames (cold-start hitches live in the first
        // frames, so unlike the GPU samples above there is no warm-up skip here).
        f64 cpuMean = 0.0, cpuMax = 0.0, cpuP99 = 0.0;
        u32 hitches33 = 0, hitches33AfterFirst = 0, over50AfterFirst = 0, over50AfterFirstExclPresent = 0;
        if (!m_cpuFrameTimes.empty())
        {
            for (f64 d : m_cpuFrameTimes) cpuMean += d;
            cpuMean /= static_cast<f64>(m_cpuFrameTimes.size());
            std::vector<f64> srt = m_cpuFrameTimes;
            std::sort(srt.begin(), srt.end());
            cpuMax = srt.back();
            const usize p99idx = (std::min)(srt.size() - 1, static_cast<usize>(std::ceil(0.99 * static_cast<f64>(srt.size()))) - 1);
            cpuP99 = srt[p99idx];
            for (usize i = 0; i < m_cpuFrameTimes.size(); ++i)
            {
                if (m_cpuFrameTimes[i] > 33.0) { ++hitches33; if (i > 0) ++hitches33AfterFirst; }
                if (i > 0 && m_cpuFrameTimes[i] > 50.0) ++over50AfterFirst;
            }
        }
        JsonValue::Array hitchArr;  // frames over 50 ms with their aggregated CPU scopes (the cause)
        for (const CpuHitch& h : m_cpuHitches)
        {
            if (hitchArr.size() >= 64) break;  // cap: enough to diagnose, small in the JSON
            std::unordered_map<std::string, f64> byName;
            for (const auto& s : h.causes) byName[s.name] += s.durationMs;
            std::vector<std::pair<std::string, f64>> v(byName.begin(), byName.end());
            std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            JsonValue::Array causes;
            for (const auto& [n, ms] : v) causes.push_back(JsonValue(JsonValue::Object{ { "name", n }, { "ms", ms } }));
            // Swapchain-latency throttling right after a giant (allowed) cold frame 0 shows up as
            // 'Present wait'; it is downstream of frame 0, not engine work, so the bench hard
            // budget counts frames over 50 ms only when present-wait is NOT the dominant cause.
            const f64 presentWaitMs = byName.count("Present wait") ? byName["Present wait"] : 0.0;
            const bool presentDominated = presentWaitMs > 0.6 * h.ms;
            if (h.frame > 0 && h.ms > 50.0 && !presentDominated) ++over50AfterFirstExclPresent;
            hitchArr.push_back(JsonValue(JsonValue::Object{
                { "frame", h.frame },
                { "ms", h.ms },
                { "presentWaitMs", presentWaitMs },
                { "causes", JsonValue(std::move(causes)) },
            }));
        }

        JsonValue::Object passes;
        for (const auto& [key, v] : m_benchPasses)
        {
            const bool compute = key.size() >= 8 && key.compare(key.size() - 8, 8, "|compute") == 0;
            const std::string name = key.substr(0, key.size() - (compute ? 8u : 4u));
            const BenchStat st = benchStat(v);
            passes[key] = JsonValue(JsonValue::Object{
                { "name", name },
                { "queue", compute ? "compute" : "graphics" },
                { "meanMs", st.mean },
                { "p95Ms", st.p95 },
            });
        }

        const usize passCount = passes.size();
        JsonValue doc(JsonValue::Object{
            { "name", m_options.bench },
            { "frames", static_cast<u32>(m_editorFrame) },
            { "warmupFrames", 30u },
            { "samples", static_cast<u32>(m_benchSpan.size()) },
            { "deterministic", true },
            { "adapter", m_device->caps().adapterName },
            { "renderWidth", rs.renderWidth },
            { "renderHeight", rs.renderHeight },
            { "meshletPath", rs.meshletPath },
            { "frameSpanMs", benchMsObj(span) },
            { "graphicsBusyMs", benchMsObj(benchStat(m_benchGfx)) },
            { "asyncComputeMs", benchMsObj(benchStat(m_benchAsync)) },
            { "timeToFirstFrameMs", m_timeToFirstFrameMs },  // T17.5: cold-start gate
            { "cpuFrameMs", JsonValue(JsonValue::Object{     // T17.5: real wall-clock CPU frame times
                { "mean", cpuMean },
                { "p99", cpuP99 },
                { "max", cpuMax },
                { "hitchesOver33ms", static_cast<f64>(hitches33) },
                { "hitchesOver33msAfterFirst", static_cast<f64>(hitches33AfterFirst) },
                { "framesOver50msAfterFirst", static_cast<f64>(over50AfterFirst) },
                { "framesOver50msAfterFirstExclPresentWait", static_cast<f64>(over50AfterFirstExclPresent) },
            }) },
            { "hitches", JsonValue(std::move(hitchArr)) },  // T17.5: [{frame, ms, causes:[{name, ms}]}]
            { "vramBytes", JsonValue(JsonValue::Object{
                { "dxgiCurrentUsage", static_cast<f64>(mem.currentUsageBytes) },
                { "reserved", static_cast<f64>(mem.reservedBytes) },
                { "used", static_cast<f64>(mem.usedBytes) },
            }) },
            { "meshletsDrawn", JsonValue(JsonValue::Object{
                { "mean", meshlets.mean },
                { "last", m_benchMeshlets.empty() ? 0.0 : m_benchMeshlets.back() },
            }) },
            { "passes", JsonValue(std::move(passes)) },
        });

        std::ofstream f(out, std::ios::binary | std::ios::trunc);
        f << json::write(doc, true);
        ACH_LOG_INFO("Studio", "BENCH {} -> {} ({} passes, {} steady-state frames, frame span mean {:.3f} ms, p95 {:.3f} ms | CPU max {:.2f} ms, hitches>33 {}, >50 after first {}, first frame {:.0f} ms)",
            m_options.bench, out.string(), passCount, m_benchSpan.size(), span.mean, span.p95, cpuMax, hitches33AfterFirst, over50AfterFirst, m_timeToFirstFrameMs);
    }

    // =================================================================================
    // Frame
    // =================================================================================
    void EditorApp::frame(f32 dt)
    {
        if (m_window->minimized())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            return;
        }
        if (m_window->consumeResize())
        {
            m_device->waitIdle();
            m_swapChain->resize((std::max)(1u, m_window->width()), (std::max)(1u, m_window->height()));
        }

        if (m_pacer->mode() == LatencyMode::Off) m_pacer->waitForFrame();
        {
            ACH_PROFILE_SCOPE("Begin frame");
            m_device->beginFrame();
        }
        if ((m_device->frameIndex() % 30) == 0)
        {
            m_device->pipelines().reloadChangedShaders();
            reloadGameCode();
        }

        m_frameTimes[m_frameTimeHead] = dt * 1000.0f;
        m_frameTimeHead = (m_frameTimeHead + 1) % static_cast<u32>(m_frameTimes.size());
        // T6.2 --deterministic: keep the on-screen FPS readout constant so screenshots match.
        if (dt > 0 && !m_options.deterministic) m_fpsSmoothed += (1.0f / dt - m_fpsSmoothed) * 0.05f;

        for (u32 i = 0; i < viewportCount(); ++i)
        {
            if (auto pick = m_renderer->takePickResult(i))
            {
                if (m_gizmoDragAxis < 0) { const EntityId e = pickable(entityFromPickId(*pick)); if (m_pickMore) selectMore(e); else select(e); }
            }
        }

        // T6.3 --bench pins the camera path: no flythrough / camera spin during a bench run.
        if (m_options.flythrough && m_options.frames > 0 && m_options.bench.empty())
        {
            // Down the gallery, then hold still for the last 150 frames so streaming settles.
            const u32 moveFrames = m_options.frames > 300 ? m_options.frames - 150 : m_options.frames;
            const f32 t = (std::min)(1.0f, static_cast<f32>(m_editorFrame) / static_cast<f32>(moveFrames));
            if (m_options.statueGallery > 0)
            {
                // T10.5: down the aisle between two statue columns, weaving, looking left and right.
                m_viewports[0].camera.position = { 1.75f + 0.5f * std::sin(t * 9.0f), 1.7f, -4.0f + t * 32.0f };
                m_viewports[0].camera.yaw      = 0.9f * std::sin(t * 14.0f);
                m_viewports[0].camera.pitch    = -0.06f;
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
            }
            else if (m_options.largeTerrain > 0)
            {
                // T11.1: once across the terrain at --terrain-speed m/s, 25 to 45 m above the ground ahead.
                EditorCamera& cam = m_viewports[0].camera;
                const f64 half = static_cast<f64>(m_options.largeTerrain) * 500.0 - 300.0, across = 2.0 * half;
                const f64 weave = 0.66 * std::cos(m_terrainFlight / across * 11.0);  // slope of the path below
                m_terrainFlight = (std::min)(m_terrainFlight + static_cast<f64>(m_options.terrainSpeed) * static_cast<f64>(m_dt) / std::sqrt(1.0 + weave * weave), across);
                const auto path = [&](f64 along) { return DVec3{ 0.06 * across * std::sin(along / across * 11.0), 0.0, along - half }; };
                const DVec3 at = path(m_terrainFlight), next = path(m_terrainFlight + 1.0);
                f32 clear = -1.0e6f;
                for (i32 i = -2; i <= 6; ++i)  // the highest ground from 60 m behind to 180 m ahead
                {
                    const DVec3 p = path(m_terrainFlight + i * 30.0);
                    f32 ground = 0.0f;
                    Vec3 n{};
                    if (world::sampleSceneTerrain(m_scene, p.x, p.z, ground, n)) clear = (std::max)(clear, ground);
                }
                const f32 want = clear + 25.0f;
                m_terrainFlightHeight = m_editorFrame <= 1 ? want : m_terrainFlightHeight + (want - m_terrainFlightHeight) * (std::min)(1.0f, m_dt * 3.0f);
                cam.position = { at.x, m_terrainFlightHeight, at.z };
                cam.yaw      = static_cast<f32>(std::atan2(next.x - at.x, next.z - at.z));
                cam.pitch    = -0.10f;
            }
            else if (m_options.megatexture)
            {
                // T10.7: 600 m over the terrain, weaving between 4 and 44 m above the ground.
                EditorCamera& cam = m_viewports[0].camera;
                const f32 x = 120.0f * std::sin(t * 7.0f), z = -300.0f + t * 600.0f;
                f32 ground = 0.0f;
                Vec3 n{};
                (void)world::sampleSceneTerrain(m_scene, x, z, ground, n);
                cam.position = { x, ground + 24.0f + 20.0f * std::cos(t * 12.0f), z };
                cam.yaw      = 0.8f * std::cos(t * 7.0f);
                cam.pitch    = -0.25f;
            }
            else
            {
                m_viewports[0].camera.position = { 40.0f, 2.2f, -6.0f + t * 60.0f };
                m_viewports[0].camera.yaw      = 0.0f;
                m_viewports[0].camera.pitch    = -0.04f;
            }
        }
        if (m_options.cameraSpin != 0.0f && m_options.bench.empty()) m_viewports[0].camera.yaw += m_options.cameraSpin;
        if (m_options.trails) moveTrailMakers();
        if (m_options.creatureRun)  // T13.4: around the one that stands, at 2.6 m/s
            if (const EntityId e = m_scene.findByName("Creature Walking"); e != ecs::kNullEntity)
            {
                const f64 a = static_cast<f64>(m_editorFrame) / 60.0 * 2.6 / 1.7;
                auto& t = m_scene.transform(e);
                t.position = { 1.7 * std::cos(a), 0.0, 1.7 * std::sin(a) };
                t.rotation = Quat::fromEulerDegrees({ 0.0f, static_cast<f32>(-a * 57.29577951), 0.0f });
                for (const EntityId part : m_scene.childrenOf(e))
                    if (auto* s = m_scene.registry().tryGet<SkinnedMeshComponent>(part)) s->playRate = 2.1f;
            }
        if (m_options.cameraStrafe != 0.0f && m_options.bench.empty()) m_viewports[0].camera.position.x += m_options.cameraStrafe;

        // T16.4 — spline camera sequencer: sample the sequence and drive the viewport
        // camera, the sun (time of day) and the weather (EnvironmentComponent fields).
        if (m_renderSettings.cinematicSequencer && m_cinematic)
        {
            m_cinematicTime += dt;
            const CinematicSample s = m_cinematic->sample(m_cinematicTime);
            EditorCamera& cam = m_viewports[0].camera;
            cam.position   = s.position;
            cam.yaw        = s.yaw;
            cam.pitch      = s.pitch;
            cam.fovDegrees = s.fovDegrees;
            if (m_editorFrame == 0) m_viewports[0].cameraCut = true;  // reset TAA history at the cut
            if (s.timeOfDay >= 0.0f)
            {
                m_renderSettings.daySpeed = 0.0f;              // freeze the clock; the keys own the sun
                m_renderSettings.timeOverride = s.timeOfDay;
            }
            m_scene.registry().each<EnvironmentComponent>([&](ecs::EntityId, EnvironmentComponent& env) {
                env.cloudCoverage    = s.cloudCoverage;
                env.cloudDensity     = s.cloudDensity;
                env.cloudType        = s.cloudType;
                env.heightFogDensity = s.heightFogDensity;
                env.fogNoise         = s.fogNoise;
                env.cirrusCoverage   = s.cirrusCoverage;
                if (s.hasExposure) env.exposureEV = s.exposureEV;
            });
            m_cinematicDof = {};
            if (s.hasDof)
            {
                m_cinematicDof.enabled       = true;
                m_cinematicDof.focusDistance = s.focusDistance;
                m_cinematicDof.fStop         = s.fStop;
                m_cinematicDof.focalLengthMm = s.focalLengthMm;
                m_cinematicDof.cinematic     = true;
            }
        }
        if (m_options.clusterStreamingToggle)  // pool rebuilds while frames are in flight
        {
            if (m_editorFrame == 100) m_renderSettings.clusterStreaming = false;
            if (m_editorFrame == 200) m_renderSettings.clusterStreaming = true;
            if (m_editorFrame == 300) m_renderSettings.clusterPoolMB = (std::max)(m_renderSettings.clusterPoolMB / 2, 1u);
        }
        if (m_options.textureTilesToggle)  // whole mips and tiles replace each other while frames are in flight
        {
            if (m_editorFrame == 100) m_renderSettings.textureTiles = false;
            if (m_editorFrame == 200) m_renderSettings.textureTiles = true;
            if (m_editorFrame == 300) m_assets->streamer().settings().budgetMB = (std::max)(m_assets->streamer().settings().budgetMB / 2, 1u);
        }
        if (m_options.statueGallery > 0 && (m_editorFrame % 100) == 0)
        {
            const content::ClusterStreamingStats& cs = m_assets->clusterStreamer().stats();
            ACH_LOG_INFO("Clusters", "frame {:4}: resident {:5} of {} pages (pool {}) | requested {:5}, missing {:4} ({:4} on screen) | in flight {:3} | in {:5} out {:5} | violations {}",
                m_editorFrame, cs.residentPages, cs.pages, cs.poolPages, cs.requestedPages, cs.missingPages, cs.missingOnScreen, cs.inFlight, cs.pagesLoaded, cs.pagesEvicted, cs.violations);
        }
        if (m_options.statueGallery > 0 && m_options.exactCoverage)  // hole test: compare with a --no-cluster-streaming run, frame by frame
            ACH_LOG_INFO("Clusters", "coverage {} {} missing {}", m_editorFrame, m_renderer->stats().coveredPixels, m_assets->clusterStreamer().stats().missingOnScreen);
        if (m_renderer->stats().impostorShadowPairs > 0) ++m_impostorShadowFrames;  // cached pages: most frames have none
        if (const auto& ts = m_renderer->stats().terrain; m_options.largeTerrain > 0 && ts.active)
        {
            m_terrainHoles += m_renderer->stats().holePixels;
            m_terrainHoleFrames += m_renderer->stats().holePixels > 0 ? 1 : 0;
            if (m_renderer->stats().holePixels > 0 && m_terrainHoleFrames <= 10)
                ACH_LOG_WARN("Terrain", "frame {}: {} hole pixels (lowest {}, {}), {} tiles uploaded so far, camera {:.0f}, {:.0f}, {:.0f}", m_editorFrame, m_renderer->stats().holePixels,
                    m_renderer->stats().holeAt & 0xFFFFu, m_renderer->stats().holeAt >> 16, ts.uploadsTotal, m_viewports[0].camera.position.x, m_viewports[0].camera.position.y, m_viewports[0].camera.position.z);
            m_terrainUpdateMs = (std::max)(m_terrainUpdateMs, m_editorFrame > 2 ? ts.updateMs : 0.0f);
            m_biomeMs         = (std::max)(m_biomeMs, m_editorFrame > 2 ? m_renderer->stats().biomes.updateMs : 0.0f);
            m_terrainVtMs     = (std::max)(m_terrainVtMs, m_editorFrame > 2 ? m_renderer->stats().terrainVt.updateMs : 0.0f);
            if (m_options.flythrough && (m_editorFrame % 200) == 0)
                ACH_LOG_INFO("Terrain", "frame {:4}: {:.0f} m flown | tiles {} of {} wanted, {} loading, {} uploaded | finest level to {:.0f} m, reach at least {:.2f} | patches {} + {} late, {} into shadow pages",
                    m_editorFrame, m_terrainFlight, ts.resident, ts.wanted, ts.loading, ts.uploadsTotal, ts.reach, ts.shortest, ts.patches - ts.patchesLate, ts.patchesLate, ts.shadowPatches);
        }
        if (m_options.megatexture && (m_editorFrame % 100) == 0)
        {
            const content::StreamingStats& ts = m_assets->streamer().stats();
            ACH_LOG_INFO("Streaming", "frame {:4}: {:4} of {} tiles resident ({:.1f} MiB, peak {:.1f}, pool {:.0f}) | wanted {:4}, missing {:3} | in flight {:3} | in {:5} out {:5} | over budget {}",
                m_editorFrame, ts.tilesResident, ts.tiles, ts.residentBytes / 1048576.0, ts.peakResidentBytes / 1048576.0, ts.poolBytes / 1048576.0, ts.tilesWanted, ts.tilesMissing, ts.tilesInFlight,
                ts.tilesLoaded, ts.tilesEvicted, ts.budgetLimited);
        }
        if (m_options.streamingGallery && m_options.statueGallery == 0 && !m_options.megatexture && m_options.largeTerrain == 0 && (m_editorFrame % 100) == 0)
        {
            const content::StreamingStats& ts = m_assets->streamer().stats();
            ACH_LOG_INFO("Streaming", "frame {:4}: resident {:6.1f} MiB (wanted {:6.1f}, full {:6.1f}, pool {:5.0f}) | mips in {:4} out {:4} | io {:2} uploads {:2} | waiting {}",
                m_editorFrame, ts.residentBytes / 1048576.0, ts.wantedBytes / 1048576.0, ts.fullBytes / 1048576.0, ts.poolBytes / 1048576.0,
                ts.mipsLoaded, ts.mipsEvicted, ts.ioInFlight, ts.uploadsInFlight, ts.budgetLimited);
        }

        ScopedCpuTimer lap("Editor UI");
        buildUi(dt);
        lap.next("Simulation");
        if (m_options.selfTest)
        {
            // T18.4: exercise live add -> hide -> show -> small move -> far move -> delete across real rendered frames.
            if (m_device->caps().supportsRaytracing() && (m_renderSettings.ddgi || m_renderSettings.rtReflections))
            {
                const auto& rs = m_renderer->stats();
                auto& rt = m_rtSelfTest;
                if (m_editorFrame == 4)
                {
                    rt = {};
                    rt.baseInstances = rs.rtInstances;
                    rt.lastBuilds    = rs.rtTlasBuilds;
                    rt.lastUpdates   = rs.rtTlasUpdates;
                    rt.entity = createPrimitive("T184_RtMutationTest", m_assets->cube,
                        m_assets->resolve("builtin://material/Gold", reflect::AssetKind::Material));
                    m_scene.transform(rt.entity).position = { 2.0, 1.5, 2.0 };
                    m_scene.updateTransforms();
                }
                else if (m_editorFrame == 5 && m_scene.isValid(rt.entity))
                {
                    rt.addOk = (rs.rtInstances == rt.baseInstances + 1) && (rs.rtTlasBuilds > rt.lastBuilds);
                    rt.lastBuilds = rs.rtTlasBuilds;
                    rt.lastUpdates = rs.rtTlasUpdates;
                    m_scene.registry().get<MeshRendererComponent>(rt.entity).visible = false;
                }
                else if (m_editorFrame == 6 && m_scene.isValid(rt.entity))
                {
                    rt.hideOk = (rs.rtInstances == rt.baseInstances) && (rs.rtTlasBuilds > rt.lastBuilds);
                    rt.lastBuilds = rs.rtTlasBuilds;
                    rt.lastUpdates = rs.rtTlasUpdates;
                    m_scene.registry().get<MeshRendererComponent>(rt.entity).visible = true;
                }
                else if (m_editorFrame == 7 && m_scene.isValid(rt.entity))
                {
                    rt.showOk = (rs.rtInstances == rt.baseInstances + 1) && (rs.rtTlasBuilds > rt.lastBuilds);
                    rt.lastBuilds = rs.rtTlasBuilds;
                    rt.lastUpdates = rs.rtTlasUpdates;
                    m_scene.transform(rt.entity).position.x += 0.25;
                    m_scene.updateTransforms();
                }
                else if (m_editorFrame == 8 && m_scene.isValid(rt.entity))
                {
                    rt.moveSmallOk = (rs.rtTlasUpdates > rt.lastUpdates);
                    rt.lastBuilds = rs.rtTlasBuilds;
                    rt.lastUpdates = rs.rtTlasUpdates;
                    m_scene.transform(rt.entity).position.x += 12.0;  // > 4 m displacement -> full TLAS rebuild
                    m_scene.updateTransforms();
                }
                else if (m_editorFrame == 9 && m_scene.isValid(rt.entity))
                {
                    rt.moveFarOk = !m_renderSettings.incrementalRt || (rs.rtTlasBuilds > rt.lastBuilds);
                    rt.lastBuilds = rs.rtTlasBuilds;
                    rt.lastUpdates = rs.rtTlasUpdates;
                    // Two of the same mesh; next frame the older one goes and a third comes: the same count, but both places in
                    // the list have another owner, one of whom did not move.
                    m_scene.transform(rt.entity).position = { 2.0, 1.5, 2.0 };
                    rt.second = createPrimitive("T184_RtMutationTest2", m_assets->cube, m_assets->resolve("builtin://material/Gold", reflect::AssetKind::Material));
                    m_scene.transform(rt.second).position = { 3.0, 1.5, 2.0 };
                    m_scene.updateTransforms();
                }
                else if (m_editorFrame == 10 && m_scene.isValid(rt.entity))
                {
                    m_scene.destroyEntity(rt.entity);
                    rt.entity = createPrimitive("T184_RtMutationTest3", m_assets->cube, m_assets->resolve("builtin://material/Gold", reflect::AssetKind::Material));
                    m_scene.transform(rt.entity).position = { 4.0, 1.5, 2.0 };
                    m_scene.updateTransforms();
                    rt.lastBuilds = rs.rtTlasBuilds;
                }
                else if (m_editorFrame == 11 && m_scene.isValid(rt.entity))
                {
                    rt.swapOk = !m_renderSettings.incrementalRt || rs.rtTlasBuilds > rt.lastBuilds || rs.rtMovedInstances >= 2;
                    rt.lastBuilds = rs.rtTlasBuilds;
                    m_scene.destroyEntity(rt.entity);
                    m_scene.destroyEntity(rt.second);
                    rt.entity = rt.second = ecs::kNullEntity;
                }
                else if (m_editorFrame == 12)
                {
                    rt.deleteOk = (rs.rtInstances == rt.baseInstances) && (rs.rtTlasBuilds > rt.lastBuilds);
                    rt.ran = true;
                }
            }
            if (m_editorFrame == 12) runSelfTest();
        }

        if (m_options.makeMap && m_editorFrame == 30) takeMap(ecs::kNullEntity);  // T26.15
        if (m_options.playFrames > 0)
        {
            if (m_editorFrame == 5) play();
            else if (m_playing && m_editorFrame == 5ull + m_options.playFrames) m_paused = true;
        }
        if ((m_options.net.host || !m_options.net.join.empty()) && m_editorFrame == 5 && !m_playing) play();  // T25.8
        if (m_options.heroDemo && m_editorFrame == 3) play();
        if (!m_options.editClass.empty() && m_editorFrame == 2) openClass(m_assets->resolve(m_options.editClass, reflect::AssetKind::Class));
        updateClassStage();
        if (!m_options.openGraph.empty() && m_editorFrame == 2)
        {
            openGraph(m_options.openGraph);
            if (!m_options.breakAt.empty()) script::scriptDebugger().breakpoints.insert({ m_options.openGraph, static_cast<u32>(std::atoi(m_options.breakAt.c_str())) });
        }
        if (!m_options.openAnimGraph.empty() && m_editorFrame == 2) openAnimGraph(m_options.openAnimGraph);
        if (!m_options.openInterface.empty() && m_editorFrame == 2)  // T24.4
        {
            if (const u64 id = m_assets->resolve(m_options.openInterface, reflect::AssetKind::Script)) openInterface(id);
            else ACH_LOG_WARN("Studio", "There is no interface '{}'.", m_options.openInterface);
        }
        if (!m_options.sprite.empty() && m_editorFrame == 2)  // T25.7
        {
            if (const u64 id = m_assets->resolve(m_options.sprite, reflect::AssetKind::Sprite)) openSprite(id);
            else ACH_LOG_WARN("Studio", "There is no sprite sheet '{}'.", m_options.sprite);
        }
        if (!m_options.sound.empty() && m_editorFrame == 2)  // T25.6
        {
            if (m_options.sound == audio::kProjectMix) openMixer();
            else if (const u64 id = m_assets->resolve(m_options.sound, reflect::AssetKind::Sound)) openSound(id);
            else ACH_LOG_WARN("Studio", "There is no sound '{}'.", m_options.sound);
        }
        if (!m_options.effect.empty() && m_editorFrame == 2)  // T25.5
        {
            if (const u64 id = m_assets->resolve(m_options.effect, reflect::AssetKind::Effect)) openEffect(id);
            else ACH_LOG_WARN("Studio", "There is no effect '{}'.", m_options.effect);
        }
        if (!m_options.story.empty() && m_editorFrame == 2)  // T24.3
        {
            if (const u64 id = m_assets->resolve(m_options.story, reflect::AssetKind::Script)) openStory(id);
            else ACH_LOG_WARN("Studio", "There is no quest or cutscene '{}'.", m_options.story);
        }
        if (m_options.entityBench > 0 && m_editorFrame == 2) entity::spawnBenchEntities(m_scene, *m_assets, m_options.entityBench, m_options.scriptBench);
        if (m_options.entityBench > 0 && m_editorFrame == 3) play();
        if (m_playing)  // T21.7: between two frames of the game
        {
            const bool keys = !m_paused && !m_flying && !m_ui.wantsKeyboard() &&
                              !(m_bottomTab == kGraphTab && m_logicGraph.hasKeys) &&
                              !(m_bottomTab == kAnimGraphTab && m_animGraph.nav.hasKeys) && !interfaceHasKeys() && !storyHasKeys() && !effectHasKeys() && !soundHasKeys() && !spriteHasKeys() && !languagesHaveKeys();
            m_gameKeys = keys;
            m_gameStands = m_paused || (m_game->ui().pausesGame() && !m_net->active()) || m_net->waiting();  // T24.4: behind its menu
            m_gameInput = keys && !m_game->ui().takesInput();
            m_game->viewer = playerViews() ? m_players.views()[0].focus : m_viewports[0].camera.position;  // T25.4
            if (m_game->update(m_gameStands ? 0.0f : dt, m_gameInput ? &m_window->input() : nullptr).quit) { stop(); notify("The game asked to quit"); }
        }
        if (m_playing && m_gameStands) { (void)m_net->begin(0.0f, dt, nullptr, m_viewports[0].camera.forward()); m_net->end(); }  // T25.8: the others are still there
        if (m_playing && !m_gameStands)
        {
            if (m_options.heroDemo && (m_options.heroAuto || m_options.frames > 0))
            {
                if (m_options.clothingDemo)
                    m_scene.registry().each<HeroComponent>([&](EntityId he, HeroComponent&) { world::driveHeroDemo(m_scene, he, m_scene.playTime()); });
                else
                    world::driveHeroDemo(m_scene, playedHero(), m_scene.playTime());
            }
            const f32 playSimDt = dt * m_scene.timeScale();
            const platform::InputState* playInput = (!m_flying && !m_ui.wantsKeyboard() && !m_game->ui().takesInput()) ? &m_window->input() : nullptr;
            if (m_options.autoPlay) { m_autoPlayer.play(m_game->controls, m_handsFree, playSimDt); playInput = &m_handsFree; }
            playInput = m_players.begin(m_scene, playInput, playSimDt, m_heroLook);  // T25.7
            m_mostPlayers = (std::max)(m_mostPlayers, m_players.count());
            const Vec3 lookAhead = m_players.active() ? m_players.forward() : m_viewports[0].camera.forward();
            playInput = m_net->begin(playSimDt, dt, playInput, lookAhead);  // T25.8
            m_scene.tick(playSimDt);
            world::updateSplineFollowers(m_scene, playSimDt);  // T25.3
            m_physics.step(m_scene, playSimDt, playInput, lookAhead);
            if (const physics::SimPhysicsStats& ps = m_physics.stats(); ps.rigidBodies > 0) { m_physicsMsSum += ps.milliseconds; m_physicsMsMost = (std::max)(m_physicsMsMost, ps.milliseconds); ++m_physicsFrames; }
            m_audio.collided(m_scene, *m_assets, m_physics.collisions());  // T25.6
            script::ScriptContext sctx{ &m_scene, m_assets.get(), &m_audio, playInput, m_scene.playTime(), lookAhead };
            m_scripts.tick(sctx, playSimDt, m_physics.collisions());
            {
                std::vector<entity::Viewer>& viewers = m_entityViewers;  // T21.1
                viewers.clear();
                for (u32 v = 0; v < playerViews(); ++v) viewers.push_back(game::viewerOf(m_players.views()[v]));  // T25.7
                if (viewers.empty()) for (u32 v = 0; v < viewportCount(); ++v)
                {
                    const auto& cam = m_viewports[v].camera;
                    viewers.push_back({ cam.position, cam.forward(), std::cos((std::min)(cam.fovDegrees * 1.2f, 170.0f) * 0.5f * kDegToRad) });
                }
                m_net->addViewers(viewers);
                for (const physics::CollisionEvent& ev : m_physics.collisions()) m_entities.collided(ev.entityA, ev.entityB, ev.impactSpeed);
                for (const physics::OverlapEvent& ev : m_physics.overlaps()) m_entities.overlapped(ev.trigger, ev.other, ev.entered);
                for (const EntityId e : m_physics.brokenJoints()) m_entities.jointBroke(e);
                script::scriptDebugger().stops.clear();
                m_entities.cameraForward = lookAhead;
            m_minds.settings.enabled = m_renderSettings.minds;  // T24.2
            m_game->story().enabled = m_renderSettings.stories;  // T24.3
            m_minds.explain(m_selected);
                m_entities.tick(playSimDt, viewers, playInput);
            if (const mind::MindStats& ms = m_minds.stats(); ms.senses + ms.minds > 0) { m_mindMsSum += ms.milliseconds; m_mindMsMost = (std::max)(m_mindMsMost, ms.milliseconds); ++m_mindFrames; }
                if (const auto& stops = script::scriptDebugger().stops; !stops.empty())  // T21.4: a breakpoint
                {
                    m_paused = true;
                    openGraph(std::string(stops[0].path));
                }
                if (m_editorFrame >= 30) { m_entityMs += m_entities.stats().milliseconds; m_entityUpdates += m_entities.stats().updated; ++m_entityFrames; }
            }
            world::updateSceneCameraShakes(m_scene, dt);
            world::updateFollowCameras(m_scene, playSimDt, playInput);  // T25.2
        }
        lap.next("World streaming, terrain, foliage");
        updateLevelPreviews();  // T25.4
        world::updateSceneTerrains(m_scene, *m_assets, *m_device);
        m_build.update(m_scene, *m_assets, !m_playing);  // T25.3
        if (!m_playing || !m_gameStands)  // T25.9
        {
            m_breaks.update(m_scene, *m_assets, m_jobs, m_physics.collisions(), dt * m_scene.timeScale(), m_playing, m_options.deterministic);
            if (m_playing) m_entities.broke(m_breaks.events());
            if (m_breaks.stats().things + m_breaks.stats().loose > 0) { m_breakMsSum += m_breaks.stats().milliseconds; ++m_breakFrames; }
        }
        updateSprites(m_playing && !m_gameStands ? dt * m_scene.timeScale() : dt);  // T25.7
        world::updateLargeTerrains(m_scene, *m_assets, *m_device, m_options.frames > 0 || m_options.deterministic ? -1.0 : 12.0);
        if (!m_options.cutLand.empty())  // T26.10
            m_scene.registry().each<LargeTerrainComponent, TransformComponent>([&](EntityId, LargeTerrainComponent& tc, const TransformComponent& tr) {
                if (!tc.store || m_options.cutLand.empty()) return;
                std::stringstream list(m_options.cutLand);
                for (std::string one; std::getline(list, one, '+');)
                    if (f32 x = 0, z = 0, r = 0; sscanf_s(one.c_str(), "%f,%f,%f", &x, &z, &r) == 3) world::cutLargeTerrain(tc, tr, { x, 0.0, z }, r);
                m_options.cutLand.clear();
                world::saveTerrainEdits(m_scene, m_scenePath);
            });
        world::loadReferencedTrees(m_scene, *m_assets);
        world::loadReferencedCreature(m_scene, *m_assets);
        world::updateEquipment(m_scene, *m_assets, m_options.deterministic);  // T23.3
        if (m_rig.painting && m_scene.isValid(m_rig.paintEntity)) if (auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(m_rig.paintEntity)) mr->shown = 0;  // all of it while it is painted
        if (m_options.river && !m_playing && m_scene.registry().has<CharacterControllerComponent>(m_wader))
        {
            m_wadeTime+=dt;
            if (m_scene.registry().has<RigidBodyComponent>(m_float))
            {
                auto& drift=m_scene.transform(m_float);
                drift.position.z=7.0-1.6*std::sin(m_wadeTime*0.9);
            }
            auto& walker=m_scene.transform(m_wader);
            double x=4.8*std::cos(m_wadeTime*0.42+0.58),z=9.0;
            float y{};
            Vec3 normal{};
            if (sampleSceneTerrain(m_scene,x,z,y,normal))
                walker.position={x,y+0.03,z};
            walker.rotation=Quat::fromEulerDegrees({0,std::sin(m_wadeTime*0.42f+0.58f)>0 ? -90.f : 90.f,0});
        }
        if (m_magicDemoActive && !m_paused) updateMagicDemo(dt);
        f32 simDt = dt * m_scene.timeScale();
        if (m_combatDemo.active() && !m_paused)
        {
            simDt = m_combatDemo.preAnimUpdate(m_scene, *m_assets, dt, m_renderSettings.combatVfx,
                                               m_options.camera.empty() && !m_flying,
                                               m_viewports[0].camera, m_combatDof, m_viewports[0].cameraCut);
        }
        m_simDt = simDt;
        world::updateSceneFoliage(m_scene);
        lap.next("Animation");
        {
            // T16.2: the hero's pose, then the camera that follows it.
            const EntityId hero = playedHero();
            world::updateHeroes(m_scene, *m_assets, m_paused ? 0.0f : simDt, m_playing && m_players.active() ? m_players.forward() : hero != ecs::kNullEntity ? m_heroCamera.forward : Vec3{ 0, 0, 1 }, m_playing);
            if (hero != ecs::kNullEntity)
            {
                EditorCamera& c = m_viewports[0].camera;
                if (hero != m_heroSeen) { m_heroCamera = {}; m_heroCamera.reset(m_scene, hero); m_viewports[0].cameraCut = true; }
                if (!m_paused) m_heroCamera.update(m_scene, hero, dt);
                if (m_options.heroView.size() >= 3)
                {
                    const Vec3 ahead = m_scene.transform(hero).rotation.rotate({ 0, 0, 1 });
                    m_heroCamera.yaw      = std::atan2(ahead.x, ahead.z) + m_options.heroView[0] * kDegToRad;
                    m_heroCamera.pitch    = m_options.heroView[1] * kDegToRad;
                    m_heroCamera.distance = m_options.heroView[2];
                    if (m_options.clothingDemo)
                    {
                        // Aim cleanly at mid-body of the center hero so all 3 heroes fill the frame without uphill lift clipping them.
                        const Vec3 fwd{ std::cos(m_heroCamera.pitch) * std::sin(m_heroCamera.yaw),
                                        std::sin(m_heroCamera.pitch),
                                        std::cos(m_heroCamera.pitch) * std::cos(m_heroCamera.yaw) };
                        const DVec3 focus = m_scene.transform(hero).position + DVec3(Vec3{ 0.0f, 0.92f, 0.0f });
                        m_heroCamera.position = focus - DVec3(fwd * m_heroCamera.distance);
                    }
                }
                c.position = m_heroCamera.position;
                c.yaw = m_heroCamera.yaw; c.pitch = m_heroCamera.pitch; c.fovDegrees = m_heroCamera.fovDegrees;
            }
            else if (m_heroSeen != ecs::kNullEntity) m_viewports[0].camera.fovDegrees = 60.0f;
            m_heroSeen = hero;
        }
        // T24.1: the boxes and doors of the nav demo move, stand still for a while and move again.
        if (m_options.navDemo)
        {
            m_navTime += dt;
            for (usize i = 0; i < m_navDoors.size(); ++i)
                if (m_scene.isValid(m_navDoors[i]))
                    m_scene.transform(m_navDoors[i]).rotation = Quat::fromEulerDegrees({ 0.0f, 90.0f * std::clamp(2.0f * std::sin(m_navTime * 0.45f + static_cast<f32>(i) * 1.3f), 0.0f, 1.0f), 0.0f });
            for (usize i = 0; i < m_navBoxes.size(); ++i)
                if (m_scene.isValid(m_navBoxes[i]))
                    m_scene.transform(m_navBoxes[i]).position = m_navBoxHome[i] + DVec3{ 0.0, 0.0, 9.0 * std::clamp(2.0 * std::sin(m_navTime * 0.7 + static_cast<f64>(i) * 1.7), -1.0, 1.0) };
        }
        JobSystem* const frameJobs = m_renderSettings.multithreadedFrame ? &m_jobs : nullptr;  // T15.1
        previewClip(m_dt);  // T22.2
        previewCutscene(m_dt);  // T24.3
        m_crowdViews.clear();  // T26.12: who looks, as big as it is rendered
        for (u32 v = 0; v < (playerViews() ? playerViews() : viewportCount()); ++v)
        {
            const ViewportPane& pane = m_viewports[playerViews() ? 0 : v];
            const f32 w = static_cast<f32>((std::max)(pane.width, 64u)) * m_renderSettings.renderScale, h = static_cast<f32>((std::max)(pane.height, 64u)) * m_renderSettings.renderScale;
            if (playerViews()) { const game::PlayerView& p = m_players.views()[v]; m_crowdViews.push_back(anim::crowdView(p.camera.position, p.camera.forward(), p.camera.fovDegrees, w * p.w, h * p.h)); }
            else if (pane.projection == ViewportProjection::Perspective) m_crowdViews.push_back(anim::crowdView(pane.camera.position, pane.camera.forward(), pane.camera.fovDegrees, w, h));
            else { m_crowdViews.clear(); break; }  // from far away through no lens: everybody is as big
        }
        anim::updateSceneAnimations(m_scene, *m_assets, m_options.pauseAnim ? 0.0f : simDt, !m_paused, frameJobs, m_playing, &m_viewports[0].camera.position, &m_entities.facts, m_crowdViews);
        if (m_combatDemo.active() && !m_paused)
            m_combatDemo.postAnimUpdate(m_scene, *m_assets, simDt, m_renderSettings.combatVfx);
        lap.next("Transforms");
        m_scene.updateTransforms(frameJobs);
        // T24.1: navigation sees this frame's places; it streams tiles, runs paths and moves agents.
        m_navigation.enabled = m_renderSettings.navigation;
        if (m_renderSettings.navigation)
        {
            m_navigation.setJobs(&m_jobs);
            const f32 navDt = ((m_playing && !m_paused) || m_options.navDemo) ? m_simDt : 0.0f;
            const auto navT0 = Clock::now();
            m_navigation.update(m_scene, navDt);
            if (m_editorFrame >= 120)  // steady state: the streaming of the first seconds is not averaged
            {
                m_navMsSum += std::chrono::duration<f64, std::milli>(Clock::now() - navT0).count();
                ++m_navFrames;
            }
            if (m_playing)
                for (const Navigation::Event& ev : m_navigation.events())
                    if (ev.kind == Navigation::Event::Kind::Link)
                    {
                        const auto type = m_entities.declareMessage("onNavLink");
                        m_entities.send(ev.link, ev.agent, type);
                        m_entities.send(ev.agent, ev.link, type);
                    }
                    else m_entities.send(ev.agent, ev.agent, m_entities.declareMessage(ev.kind == Navigation::Event::Kind::Arrived ? "onArrived" : "onPathFailed"));
            m_navigation.clearEvents();
        }
        if (m_playing && !m_paused) m_entities.afterAnimation();  // T21.6
        if (m_playing && !m_gameStands) m_net->end();
        if (m_playing && !m_paused) showPlayers(dt);  // T25.7
        if (m_playing && !m_paused && playerViews() == 0)  // T21.5: cameras of the scene that ask for the view
        {
            EditorCamera& c = m_viewports[0].camera;
            if (!m_viewTaken || playedHero() != ecs::kNullEntity) m_ownView = { c.position, c.yaw, c.pitch, c.fovDegrees };
            const world::CameraView v = m_gameCamera.update(m_scene, m_ownView, dt, m_game->story().shot());
            if (m_gameCamera.cut()) m_viewports[0].cameraCut = true;
            if (m_gameCamera.overridden() || m_viewTaken) { c.position = v.position; c.yaw = v.yaw; c.pitch = v.pitch; c.fovDegrees = v.fovDegrees; c.clear = v.clear; }
            m_viewTaken = m_gameCamera.overridden();
        }
        m_game->story().applyTime(m_renderSettings);  // T24.3
        vfx::updateEffects(m_scene, *m_assets, m_combatDemo.active() ? m_simDt : m_dt, m_playing && !m_paused, playerViews() ? m_players.focuses() : std::span<const DVec3>(&m_viewports[0].camera.position, 1));  // T25.5
        lap.next("Audio, overlay");
        {   // T26.13: only while a game runs
            const bool feels = m_playing && !m_paused && !m_gameStands;
            if (!m_playing) m_scene.vibrations().clear();
            const std::array<world::Felt, 4> felt = feels ? m_players.feel(m_scene, m_window->input(), m_viewports[0].camera.position, dt) : std::array<world::Felt, 4>{};
            const f32 k = m_vibrates ? m_game->ui().options.vibration : 0.0f;
            for (u32 n = 0; n < 4; ++n) m_window->vibrate(n, felt[n].low * k, felt[n].high * k);
        }
        game::hearPlayers(m_audio, playerViews() ? m_players.views() : std::span<const game::PlayerView>{});  // T25.7
        m_audio.update(m_scene, *m_assets, dt, (playerViews() ? m_players.views()[0].ear : m_viewports[0].camera.position).toFloat(), m_viewports[0].camera.forward(), m_viewports[0].camera.up(), m_playing, m_paused || m_game->ui().pausesGame());
        buildOverlay();
        lap.next("Render");
        renderFrame();
        lap.next("Editor bookkeeping");
        endFrameTransactions();
        autosave();  // T25.10
        if (m_options.crashTest > 0 && m_editorFrame == (std::max)(30u, m_options.frames / 2)) crashOnPurpose(m_options.crashTest);

        // Title
        std::wstring title = L"Acheron Studio - ";
        if (!m_options.project.empty()) title += std::filesystem::path(m_options.project).filename().wstring() + L" - ";
        if (m_stage) title += L"Class " + std::filesystem::path(m_stage->draft.name).wstring();
        else title += m_scenePath.empty() ? L"Untitled" : std::filesystem::path(m_scenePath).filename().wstring();
        if (m_dirty) title += L" *";
        if (m_playing) title += L"  [PLAYING]";
        if (title != m_title)
        {
            m_title = title;
            m_window->setTitle(title);
        }
        if (m_statusTime > 0) m_statusTime -= dt;
        if (m_editorFrame >= 30)  // steady-state GPU averages for the summary line (skips warm-up)
        {
            const gfx::GpuProfiler& gp = m_device->profiler();
            m_gpuGfxSum  += gp.queueTimeMs(QueueType::Graphics);
            m_gpuSpanSum += gp.queueSpanMs(QueueType::Graphics);
            m_gpuAsyncSum += gp.queueWorkMs(QueueType::Compute);  // T18.2: busy work, waits reported separately
            m_gpuGfxBarrierSum += gp.queueBarrierMs(QueueType::Graphics);
            m_gpuAsyncBarrierSum += gp.queueBarrierMs(QueueType::Compute);
            for (const auto& r : gp.results())
            {
                if (r.name.starts_with("Sky") || r.name.starts_with("Atmosphere Transmittance") || r.name.starts_with("Atmosphere Multi")) m_gpuSkySum += r.durationMs;
                if (r.name.starts_with("Sky Capture")) m_gpuSkyCaptureSum += r.durationMs;
            }
            ++m_gpuSamples;
            if (m_options.frames > 0)       // per pass, for the summary: the n-th pass of a name in every frame belongs together
            {
                usize at = 0;               // a pass seen for the first time is listed behind the one before it
                for (const auto& r : gp.results())
                {
                    usize i = 0;
                    while (i < m_gpuPassSums.size() && (m_gpuPassSums[i].seen == m_gpuSamples || m_gpuPassSums[i].name != r.name)) ++i;
                    if (i == m_gpuPassSums.size())
                    {
                        i = (std::min)(at, m_gpuPassSums.size());
                        m_gpuPassSums.insert(m_gpuPassSums.begin() + static_cast<std::ptrdiff_t>(i), { r.name, 0.0, 0, r.kind == gfx::GpuScopeKind::Barrier });
                    }
                    m_gpuPassSums[i].sum += r.durationMs;
                    if (!m_options.passLog.empty() && r.name == m_options.passLog) m_passLog.push_back(static_cast<f32>(r.durationMs));
                    m_gpuPassSums[i].seen = m_gpuSamples;
                    at = i + 1;
                }
            }
            if (!m_options.bench.empty())  // T6.3: per-frame samples for the bench report
            {
                m_benchSpan.push_back(gp.queueSpanMs(QueueType::Graphics));
                m_benchGfx.push_back(gp.queueTimeMs(QueueType::Graphics));
                m_benchAsync.push_back(gp.queueWorkMs(QueueType::Compute));
                m_benchMeshlets.push_back(static_cast<f64>(m_renderer->stats().meshletsDrawn));
                for (const gfx::GpuProfiler::ScopeResult& r : gp.results())
                {
                    const char* q = r.queue == QueueType::Compute ? "compute" : "gfx";
                    m_benchPasses[std::string(r.name) + "|" + q].push_back(r.durationMs);
                }
            }
        }
        ++m_editorFrame;
    }

    void EditorApp::buildUi(f32 dt)
    {
        const platform::InputState& in = m_window->input();
        const f32 W = static_cast<f32>(m_window->width()), H = static_cast<f32>(m_window->height());
        if (m_options.vramTo > 0)  // T15.5 test
            m_renderSettings.vramBudgetMB = m_editorFrame >= m_options.vramFrom && m_editorFrame < m_options.vramTo ? m_options.vramBudgetMB : 0;
        if (!m_newLetters.empty()) { if (m_font.add(m_newLetters)) m_uiRenderer->uploadFont(m_font); m_newLetters.clear(); }  // T25.10
        m_live->turn();  // T26.9: menus take the pictures finished last, not the ones this frame draws
        m_ui.beginFrame(in, W, H, dt);
        m_dt = dt;

        // ---- global shortcuts ---------------------------------------------------------------
        const bool forGraph = (m_logicGraph.hasKeys && m_bottomTab == kGraphTab) ||
                              (m_animGraph.nav.hasKeys && m_bottomTab == kAnimGraphTab) || interfaceHasKeys() || storyHasKeys() || effectHasKeys() || soundHasKeys() || spriteHasKeys() || languagesHaveKeys();  // T21.4 / T22.4: its own undo, save, delete ...
        if (!m_ui.wantsKeyboard() && !m_flying)
        {
            const bool forRig = m_rightTab == kRigTab && m_rig.skeleton != 0;  // T23.3
            const bool forCloth = m_rightTab == kClothTab && m_scene.isValid(m_clothTool.entity);  // T23.2
            const bool forClip = clipEditing();  // T22.2
            if (!forGraph && in.ctrl && in.pressed('Z')) { if (forRig) undoRig(in.shift); else if (forCloth) undoClothTool(in.shift); else if (forClip) undoClip(in.shift); else if (in.shift) redo(); else undo(); }
            if (!forGraph && in.ctrl && in.pressed('Y')) { if (forRig) undoRig(true); else if (forCloth) undoClothTool(true); else if (forClip) undoClip(true); else redo(); }
            if (!forGraph && in.ctrl && in.pressed('S'))
            {
                saveClips();  // T22.2
                if (m_stage) (void)saveClass();
                else if (forClip && m_scenePath.empty() && !in.shift) {}
                else if (m_scenePath.empty() || in.shift)
                {
                    if (auto p = m_window->saveFileDialog(L"Acheron scene (*.achscene)\0*.achscene\0All files\0*.*\0", L"achscene")) saveScene(*p);
                }
                else saveScene(m_scenePath);
            }
            if (in.ctrl && in.pressed('O'))
            {
                if (auto p = m_window->openFileDialog(L"Acheron scene (*.achscene)\0*.achscene\0All files\0*.*\0")) loadScene(*p);
            }
            if (in.ctrl && in.pressed('N')) newScene();
            if (!forGraph && !forClip && in.ctrl && in.pressed('D')) duplicateSelection();
            if (in.ctrl && in.pressed('P')) { if (m_playing) stop(); else play(); }
            if (!forGraph && !forClip && in.pressed(VK_DELETE)) deleteSelection();
            if (!forGraph && in.ctrl && in.pressed('G')) { if (in.shift) ungroupSelection(); else groupSelection(); }  // T25.3
            if (!forGraph && !forClip && in.pressed(VK_END)) dropSelection();
            if (!forGraph && !in.ctrl && !in.alt)
            {
                if (in.pressed('H') && !forClip) hideSelection();
                if (in.pressed('W')) m_gizmoMode = GizmoMode::Translate;
                if (in.pressed('E')) m_gizmoMode = GizmoMode::Rotate;
                if (in.pressed('R')) m_gizmoMode = GizmoMode::Scale;
                if (in.pressed('F')) focusSelection();
                if (in.pressed('G')) m_renderSettings.grid = !m_renderSettings.grid;
            }
            if (in.pressed(VK_ESCAPE) && m_playing && !m_game->ui().takesInput()) stop();
        }

        // ---- layout -------------------------------------------------------------------------
        const ui::Style& st = m_ui.style();
        const f32 menuH   = m_ui.frameHeight() + 4.0f * st.scale;
        const f32 toolH   = m_ui.frameHeight() + 12.0f * st.scale;
        const f32 statusH = m_ui.frameHeight();
        const f32 split   = 4.0f * st.scale;

        applyEditorState();  // T25.3
        m_ui.draw().rectFilled({ 0, 0, W, H }, st.windowBg);
        const ui::Rect menu{ 0, 0, W, menuH };
        const ui::Rect tool{ 0, menuH, W, toolH };
        const ui::Rect status{ 0, H - statusH, W, statusH };
        const f32 top = menuH + toolH, bottom = H - statusH;

        m_leftWidth    = std::clamp(m_leftWidth, 160.0f * st.scale, W * 0.35f);
        m_rightWidth   = std::clamp(m_rightWidth, 220.0f * st.scale, W * 0.45f);
        if (m_bottomTab == kClipTab && !m_clip.seen) { m_clip.seen = true; m_bottomHeight = (std::max)(m_bottomHeight, 300.0f * st.scale); }  // T22.2
        if (m_bottomTab == kEffectTab && !m_effectSeen) { m_effectSeen = true; m_bottomHeight = (std::max)(m_bottomHeight, 360.0f * st.scale); }  // T25.5
        if (m_bottomTab == kSpriteTab && !m_spriteSeen) { m_spriteSeen = true; m_bottomHeight = (std::max)(m_bottomHeight, 340.0f * st.scale); }  // T25.7
        if (m_bottomTab == kLanguageTab && !m_languageEdit) m_bottomHeight = (std::max)(m_bottomHeight, 320.0f * st.scale);  // T25.10
        if (m_bottomTab == kSoundTab && !m_soundSeen) { m_soundSeen = true; m_bottomHeight = (std::max)(m_bottomHeight, 360.0f * st.scale); }  // T25.6
        if (m_bottomTab == kStoryTab && !m_storySeen) { m_storySeen = true; m_bottomHeight = (std::max)(m_bottomHeight, 300.0f * st.scale); }  // T24.3
        m_bottomHeight = std::clamp(m_bottomHeight, 100.0f * st.scale, (bottom - top) * ((m_bottomTab == kGraphTab || m_bottomTab == kAnimGraphTab) ? 0.85f : 0.7f));

        const bool largeGraph = (m_bottomTab == kGraphTab && m_logicGraph.large) ||
                                (m_bottomTab == kAnimGraphTab && m_animGraph.nav.large) || interfaceIsLarge();  // T21.4 / T22.4: the game and the inspector right of the graph
        const f32 smallView = largeGraph ? m_rightWidth * 0.62f : 0.0f;
        const f32 under = (m_bottomTab == kClipTab || m_bottomTab == kStoryTab || m_bottomTab == kEffectTab || m_bottomTab == kSoundTab || m_bottomTab == kSpriteTab || m_bottomTab == kLanguageTab || (m_bottomTab == kInterfaceTab && !largeGraph)) ? m_bottomHeight + split : 0.0f;  // T22.2, T24.4: a timeline or an interface editor needs the whole width
        const ui::Rect left{ 0, top, m_leftWidth, bottom - top - under };
        const ui::Rect right{ W - m_rightWidth, top + smallView, m_rightWidth, bottom - top - smallView - under };
        const f32 cx = left.right() + split, cw = right.x - split - cx;
        const ui::Rect bottomPanel = largeGraph ? ui::Rect{ 0, top, right.x - split, bottom - top } : under > 0.0f ? ui::Rect{ 0, bottom - m_bottomHeight, W, m_bottomHeight } : ui::Rect{ cx, bottom - m_bottomHeight, cw, m_bottomHeight };
        const ui::Rect viewport = largeGraph ? ui::Rect{ right.x, top, right.w, smallView - split } : ui::Rect{ cx, top, cw, bottomPanel.y - split - top };

        if (m_captureActive)
        {
            // T16.4 offline capture: the viewport fills the whole window, no editor chrome.
            m_ui.draw().rectFilled({ 0, 0, W, H }, st.windowBg);
            drawViewport({ 0, 0, W, H });
            m_ui.endFrame();
            if (!m_flying) m_window->setCursor(m_ui.cursorShape());
            return;
        }

        if (!largeGraph) drawOutliner(left);
        drawInspector(right);
        drawViewport(viewport);
        drawContentBrowser(bottomPanel);
        drawProjectWindows();  // T25.10
        drawToolbar(tool);
        drawStatusBar(status);

        // Splitters (dragging moves the panel edge)
        {
            f32 v = m_leftWidth;
            if (!largeGraph && m_ui.splitter("##splitL", { left.right(), top, split, bottom - top - under }, true, v, 160.0f * st.scale, W * 0.35f)) m_leftWidth = v;
            f32 r = W - m_rightWidth;
            if (m_ui.splitter("##splitR", { right.x - split, top, split, bottom - top - under }, true, r, W * 0.55f, W - 220.0f * st.scale)) m_rightWidth = W - r;
            f32 b = bottomPanel.y;
            if (!largeGraph && m_ui.splitter("##splitB", { bottomPanel.x, bottomPanel.y - split, bottomPanel.w, split }, false, b, top + 120.0f * st.scale, bottom - 100.0f * st.scale)) m_bottomHeight = bottom - b;
        }

        drawMenuBar(menu);  // last, so its popups sit above everything
        m_ui.endFrame();

        if (!m_flying) m_window->setCursor(m_ui.cursorShape());
    }

    // T26.9: screens, films, and things in menus
    void EditorApp::updateLivePictures()
    {
        std::vector<render::LivePictures::Eye> eyes;
        for (u32 i = 0; i < viewportCount(); ++i)
        {
            const render::RenderView v = currentView(i);
            eyes.push_back({ v.position, v.forward, v.fovY, v.aspect });
        }
        std::vector<render::ThingWish> things;
        std::vector<u64> seen;
        if (m_playing) m_game->ui().screens.live(things, seen);
        interfaceWishes(things, seen);
        render::LivePictures::Moment now;
        now.eyes = eyes; now.things = things; now.seen = seen;
        now.dt = m_dt;
        now.playing = m_playing && !m_paused && !m_game->ui().pausesGame();
        now.deterministic = m_options.deterministic;
        m_game->ui().live = m_live.get();
        m_live->update(m_scene, m_renderSettings, now);
    }

    void EditorApp::renderFrame()
    {
        RenderGraph& g = *m_graph;
        g.reset();
        const RGTexture backBuffer = g.importTexture(m_swapChain->currentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);

        std::vector<RGTexture> viewportTextures;
        const u32 vpCount = viewportCount();
        bool mapShot = false;  // T26.15
        if (!m_options.noWorld)
        {
            // T14.7: Dynamic resolution updates once per frame from measured GPU graphics frame span.
            const f32 lastGpuSpanMs = static_cast<f32>(m_device->profiler().queueSpanMs(QueueType::Graphics));
            const bool drsEnabled   = m_renderSettings.dynamicResolution && m_renderSettings.taa;
            const f32 drsScale      = m_drs.update(drsEnabled, m_renderSettings.drsAimMs(), lastGpuSpanMs,
                                                   m_renderSettings.renderScale, m_viewports[0].cameraCut);
            if (drsEnabled) m_renderSettings.renderScale = drsScale;

            updateLivePictures();  // T26.9
            for (u32 i = 0; i < vpCount; ++i)
            {
                ViewportPane& pane = m_viewports[i];
                if (!pane.texture.isValid() || pane.width == 0 || pane.height == 0) continue;
                const RGTexture vt = g.importTexture(pane.texture);
                render::RenderView view = currentView(i);
                if (i == 0) holdStrike(view);
                view.cameraCut = pane.cameraCut;
                pane.cameraCut = false;
                if (i == 0 && m_mapMaker.running())  // T26.15: no lines and signs of the Studio on a map
                {
                    view.cameraCut |= m_mapMaker.cut();
                    m_renderer->addPasses(g, m_scene, view, MapMaker::settings(m_renderSettings, m_scene), nullptr, vt, i);
                    mapShot = m_mapMaker.ready(m_renderer->stats());
                }
                else m_renderer->addPasses(g, m_scene, view, m_renderSettings, &m_overlay, vt, i);
                viewportTextures.push_back(vt);
            }
            if (!viewportTextures.empty()) m_live->addPasses(g, *m_renderer, m_scene, currentView(0), m_renderSettings);
        }

        // T16.4 offline capture: every m_captureEvery-th frame, copy the viewport render
        // into a readback buffer; the PNG is written after endFrame (GPU wait) below.
        if (mapShot || (m_captureActive && !viewportTextures.empty() && (m_editorFrame % m_captureEvery) == 0))
        {
            Texture& vpTex = m_device->get(m_viewports[0].texture);
            const D3D12_RESOURCE_DESC rd = vpTex.resource->GetDesc();
            if (mapShot && m_frameCaptureBuffer.isValid()) { m_device->destroy(m_frameCaptureBuffer); m_frameCaptureBuffer = {}; }  // it may be of another size
            if (!m_frameCaptureBuffer.isValid())
            {
                UINT64 total = 0;
                m_device->native()->GetCopyableFootprints(&rd, 0, 1, 0, &m_frameCaptureFootprint, nullptr, nullptr, &total);
                BufferDesc bd{};
                bd.size   = total;
                bd.usage  = BufferUsage::None;
                bd.memory = MemoryType::Readback;
                bd.name   = "FrameCaptureReadback";
                m_frameCaptureBuffer = m_device->createBuffer(bd);
            }
            const RGBuffer capture = g.importBuffer(m_frameCaptureBuffer);
            const RGTexture src = viewportTextures[0];
            struct CaptureData { RGTexture src; RGBuffer dst; };
            g.addPass<CaptureData>("FrameCapture", RGQueue::Graphics,
                [&](RGBuilder& b, CaptureData& d) {
                    d.src = b.read(src, RGAccess::CopySource);
                    d.dst = b.write(capture, RGAccess::CopyDest);
                    b.sideEffect();
                },
                [footprint = m_frameCaptureFootprint](const CaptureData& d, RGContext& ctx) {
                    D3D12_TEXTURE_COPY_LOCATION dst{};
                    dst.pResource       = ctx.buffer(d.dst).resource.Get();
                    dst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dst.PlacedFootprint = footprint;
                    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                    srcLoc.pResource        = ctx.texture(d.src).resource.Get();
                    srcLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    srcLoc.SubresourceIndex = 0;
                    ctx.cmd.flushBarriers();
                    ctx.cmd.native()->CopyTextureRegion(&dst, 0, 0, 0, &srcLoc, nullptr);
                });
            m_frameCapturePending = true;
        }

        const f32 clear[4] = { 0.118f, 0.122f, 0.137f, 1.0f };
        static const ui::Context kEmptyUi{};
        m_uiRenderer->addPass(g, backBuffer, m_options.noUi ? kEmptyUi : m_ui, viewportTextures, clear);

        // Smoke-test capture of the final frame (UI included).
        if (!m_options.screenshot.empty() && m_options.frames > 0 && m_editorFrame + 1 == m_options.frames && !m_captureBuffer.isValid())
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

        g.execute();
        {
            ACH_PROFILE_SCOPE("Present");  // T17.5: present can block on frame latency
            m_pacer->present();
        }
        {
            ACH_PROFILE_SCOPE("End frame");
            m_device->endFrame();
        }

        // T16.4: write the captured frame's PNG. Offline capture only — the readback needs
        // the copy finished, so this waits on the GPU (never on the interactive hot path).
        if (m_frameCapturePending)
        {
            m_device->waitIdle();
            m_frameCapturePending = false;
            if (mapShot)
            {
                const bool last = m_mapMaker.take(m_scene, m_device->get(m_frameCaptureBuffer).mapped + m_frameCaptureFootprint.Offset, m_frameCaptureFootprint.Footprint.RowPitch);
                m_device->destroy(m_frameCaptureBuffer);
                m_frameCaptureBuffer = {};
                if (last) keepMap();
            }
            else writeFramePng();
        }
    }

    // T16.4: write the pending captured frame as <captureDir>/frame_NNNNNN.png.
    void EditorApp::writeFramePng()
    {
        if (!m_frameCaptureBuffer.isValid()) return;
        const Buffer& cb = m_device->get(m_frameCaptureBuffer);
        const auto& fp = m_frameCaptureFootprint.Footprint;
        if (!m_options.captureFilm.empty())  // T26.9
        {
            const u32 rate = 60u / m_captureEvery;
            if (!m_filmWriter)
            {
                std::string why;
                m_filmWriter = std::make_unique<render::FilmWriter>();
                if (!m_filmWriter->open(m_options.captureFilm, fp.Width, fp.Height, rate, true, why)) { ACH_LOG_ERROR("Studio", "CAPTURE: {}: {}", m_options.captureFilm, why); m_filmWriter.reset(); m_options.captureFilm.clear(); }
            }
            if (m_filmWriter)
            {
                (void)m_filmWriter->picture({ cb.mapped + m_frameCaptureFootprint.Offset, static_cast<usize>(fp.RowPitch) * fp.Height }, fp.RowPitch);
                const std::vector<i16>& all = m_audio.recorded();
                if (all.size() > m_filmSound) (void)m_filmWriter->sound(std::span<const i16>(all).subspan(m_filmSound));
                m_filmSound = all.size();
            }
            if (m_options.captureDir.empty()) { ++m_captureCount; return; }
        }
        const std::string path = std::format("{}\\frame_{:06d}.png", m_options.captureDir, m_captureCount);
        const bool ok = writeImagePngWic(path, cb.mapped + m_frameCaptureFootprint.Offset, fp.Width, fp.Height, fp.RowPitch);
        if (ok) ++m_captureCount;
        if (!ok || (m_captureCount % 120) == 1)
            ACH_LOG_INFO("Studio", "CAPTURE: {} {} ({}x{})", ok ? "wrote" : "FAILED", path, fp.Width, fp.Height);
    }

    void EditorApp::ensureViewportTarget(u32 idx, u32 width, u32 height)
    {
        if (idx == 0 && m_mapMaker.running()) width = height = MapMaker::kPiece;  // T26.15
        else         if (idx == 0 && m_options.viewportWidth > 0 && m_options.viewportHeight > 0)
        {
            width  = m_options.viewportWidth;
            height = m_options.viewportHeight;
        }
        ViewportPane& pane = m_viewports[idx];
        width  = (std::max)(1u, width);
        height = (std::max)(1u, height);
        if (pane.texture.isValid() && width == pane.width && height == pane.height) return;
        if (pane.texture.isValid()) m_device->destroy(pane.texture);
        TextureDesc td{};
        td.width      = width;
        td.height     = height;
        td.format     = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.usage      = TextureUsage::RenderTarget | TextureUsage::ShaderResource;
        td.clearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        td.name       = std::format("Editor.Viewport{}", idx);
        pane.texture = m_device->createTexture(td);
        pane.width   = width;
        pane.height  = height;
    }

    // =================================================================================
    // Viewport: camera, picking, gizmo
    // =================================================================================
    render::RenderView EditorApp::currentView(u32 idx) const
    {
        if (idx == 0 && m_mapMaker.running()) { render::RenderView v = m_mapMaker.view(); v.deltaTime = m_dt; return v; }  // T26.15
        const ViewportPane& pane = m_viewports[idx];
        render::RenderView v{};
        v.width     = (std::max)(1u, pane.width);
        v.height    = (std::max)(1u, pane.height);
        v.aspect    = static_cast<f32>(v.width) / static_cast<f32>(v.height);
        v.deltaTime = m_combatDemo.active() ? m_simDt : m_dt;
        if (m_options.deterministic && m_options.river && !m_playing) v.waterTime=m_wadeTime;
        if (pane.projection == ViewportProjection::Perspective)
        {
            v.position   = pane.camera.position;
            v.forward    = pane.camera.forward();
            v.fovY       = pane.camera.fovDegrees * kDegToRad;
            v.nearPlane  = 0.05f;
            v.clear      = pane.camera.clear;
            Vec3 viewUp{ 0, 1, 0 };
            if (m_renderSettings.combatVfx && idx == 0)
            {
                m_scene.registry().each<CameraShakeComponent>([&](EntityId, const CameraShakeComponent& sh) {
                    world::applyCameraShake(sh, v.position, v.forward, viewUp);
                });
            }
            v.view       = render::RenderView::makeView(v.position, v.forward, viewUp);
            v.projection = render::RenderView::makeProjection(v.fovY, v.aspect, v.nearPlane);

            // T14.4: per-camera bokeh DoF (off by default; active if primary CameraComponent enables it,
            // cinematic sequencer keyframes set focusDistance/fStop, or CLI --dof overrides it).
            bool foundPrimaryCam = false;
            m_scene.registry().each<CameraComponent>([&](EntityId, const CameraComponent& cc) {
                if (foundPrimaryCam && !cc.primary) return;
                foundPrimaryCam = cc.primary || foundPrimaryCam;
                if (cc.dofEnabled)
                {
                    v.dof.enabled          = true;
                    v.dof.focusDistance    = cc.dofFocusDistance;
                    v.dof.fStop            = cc.dofFStop;
                    v.dof.focalLengthMm    = cc.dofFocalLengthMm;
                    v.dof.sensorHeightMm   = cc.dofSensorHeightMm;
                    v.dof.bladeCount       = static_cast<u32>((std::max)(0, cc.dofBladeCount));
                    v.dof.bladeRotationDeg = cc.dofBladeRotation;
                    v.dof.cinematic        = cc.dofCinematic;
                    v.dof.anamorphic       = cc.dofAnamorphic;
                    v.dof.catsEye          = cc.dofCatsEye;
                    if (!cc.dofFocusEntity.empty())
                    {
                        const EntityId target = m_scene.findByName(cc.dofFocusEntity);
                        if (m_scene.isValid(target) && m_scene.registry().has<TransformComponent>(target))
                        {
                            const DVec3 delta = m_scene.registry().get<TransformComponent>(target).worldPosition - v.position;
                            const f32 dist = Vec3::dot(delta.toFloat(), v.forward);
                            if (dist > 0.1f) v.dof.focusDistance = dist;
                        }
                    }
                }
                else
                {
                    v.dof.enabled = false;
                }
            });
            if (m_renderSettings.cinematicSequencer && m_cinematicDof.enabled)
                v.dof = m_cinematicDof;
            if (&pane == &m_viewports[0]) (void)m_game->story().depthOfField(v.dof);  // T24.3
            if (&pane == &m_viewports[0] && playedHero() != ecs::kNullEntity) v.foliageNearFade = m_heroCamera.foliageFade();
            if (m_combatDemo.active() && m_renderSettings.combatVfx && m_combatDof.enabled)
                v.dof = m_combatDof;
            if (m_options.dofOverride)
            {
                v.dof.enabled       = true;
                v.dof.focusDistance = m_options.dofFocusDistance;
                v.dof.fStop         = m_options.dofFStop;
                v.dof.focalLengthMm = m_options.dofFocalLengthMm;
            }
            if (m_options.dofCinematic) v.dof.cinematic = true;
            if (m_options.dofBlades >= 0) v.dof.bladeCount = static_cast<u32>(m_options.dofBlades);
        }
        else
        {
            v.orthographic = true;
            v.orthoHeight  = (std::max)(pane.orthoHeight, 0.5f);
            v.nearPlane    = 0.1f;
            constexpr f32 kDist = 200.0f;
            Vec3 dir{ 0, -1, 0 }, up{ 0, 0, 1 };
            if (pane.projection == ViewportProjection::Front)      { dir = { 0, 0, 1 };  up = { 0, 1, 0 }; }
            else if (pane.projection == ViewportProjection::Right) { dir = { -1, 0, 0 }; up = { 0, 1, 0 }; }
            v.forward    = dir;
            v.position   = pane.orthoTarget - dir * kDist;
            v.view       = render::RenderView::makeView(v.position, dir, up);
            v.projection = render::RenderView::makeOrthoProjection(v.orthoHeight * v.aspect, v.orthoHeight, 0.1f, kDist * 2.5f);
        }
        return v;
    }

    bool EditorApp::screenRay(u32 idx, f32 mx, f32 my, Vec3& origin, Vec3& dir) const
    {
        const ViewportPane& pane = m_viewports[idx];
        const ui::Rect& r = pane.rect;
        if (r.w <= 0 || r.h <= 0) return false;
        const f32 nx = ((mx - r.x) / r.w) * 2.0f - 1.0f;
        const f32 ny = 1.0f - ((my - r.y) / r.h) * 2.0f;
        const f32 aspect = r.w / r.h;
        if (pane.projection == ViewportProjection::Perspective)
        {
            const f32 t = std::tan(pane.camera.fovDegrees * kDegToRad * 0.5f);
            origin = pane.camera.position.toFloat();
            dir = (pane.camera.forward() + pane.camera.right() * (nx * t * aspect) + pane.camera.up() * (ny * t)).normalized();
        }
        else
        {
            const render::RenderView v = currentView(idx);
            const Mat4 inv = v.viewProjection().inverse();
            const Vec4 p = inv.transformVec4({ nx, ny, 1.0f, 1.0f });
            origin = Vec3(p.x, p.y, p.z) * (1.0f / (std::abs(p.w) > 1e-6f ? p.w : 1.0f));
            dir    = v.forward;
        }
        return true;
    }

    bool EditorApp::worldToScreen(u32 idx, const Vec3& p, Vec2& out) const
    {
        const ViewportPane& pane = m_viewports[idx];
        const ui::Rect& r = pane.rect;
        if (r.h <= 0) return false;
        if (pane.projection == ViewportProjection::Perspective)
        {
            const Vec3 d = p - pane.camera.position.toFloat();
            const f32 z = Vec3::dot(d, pane.camera.forward());
            if (z < 0.05f) return false;
            const f32 t = std::tan(pane.camera.fovDegrees * kDegToRad * 0.5f);
            const f32 x = Vec3::dot(d, pane.camera.right()) / (z * t * (r.w / r.h));
            const f32 y = Vec3::dot(d, pane.camera.up()) / (z * t);
            out = { r.x + (x + 1.0f) * 0.5f * r.w, r.y + (1.0f - y) * 0.5f * r.h };
            return true;
        }
        const render::RenderView v = currentView(idx);
        const Vec4 clip = v.viewProjection().transformVec4({ p.x, p.y, p.z, 1.0f });
        if (std::abs(clip.w) < 1e-6f) return false;
        const f32 x = clip.x / clip.w, y = clip.y / clip.w;
        out = { r.x + (x + 1.0f) * 0.5f * r.w, r.y + (1.0f - y) * 0.5f * r.h };
        return true;
    }

    void EditorApp::updateCamera(u32 idx, f32 dt, bool hovered)
    {
        // T16.4: the sequencer / capture mode owns the camera.
        if (m_renderSettings.cinematicSequencer || m_captureActive) return;
        const platform::InputState& in = m_window->input();
        ViewportPane& pane = m_viewports[idx];
        if (pane.projection != ViewportProjection::Perspective)
        {
            if (!hovered) return;
            if (in.wheel != 0) pane.orthoHeight = std::clamp(pane.orthoHeight * (in.wheel > 0 ? 0.88f : 1.0f / 0.88f), 1.0f, 500.0f);
            if (in.mouseDown[1] || in.mouseDown[2])
            {
                const f32 unitsPerPx = pane.orthoHeight / (std::max)(pane.rect.h, 1.0f);
                Vec3 right{ 1, 0, 0 }, up{ 0, 0, 1 };
                if (pane.projection == ViewportProjection::Front)      { right = { 1, 0, 0 }; up = { 0, 1, 0 }; }
                else if (pane.projection == ViewportProjection::Right) { right = { 0, 0, 1 }; up = { 0, 1, 0 }; }
                pane.orthoTarget += right * (-in.rawDeltaX * unitsPerPx) + up * (in.rawDeltaY * unitsPerPx);
            }
            return;
        }
        EditorCamera& c = pane.camera;
        if (playerViews() > 0)  // T25.7: hold the right button to look around
        {
            if (hovered && in.mousePressed[1] && !m_players.showsMouse()) { m_heroLook = true; m_window->setMouseLocked(true); }
            if (m_heroLook && !in.mouseDown[1]) { m_heroLook = false; m_window->setMouseLocked(false); }
            return;
        }
        if (idx == 0 && playedHero() != ecs::kNullEntity)  // T16.2: the hero's camera; hold the right button to look around
        {
            if (hovered && in.mousePressed[1]) { m_heroLook = true; m_window->setMouseLocked(true); }
            if (m_heroLook && !in.mouseDown[1]) { m_heroLook = false; m_window->setMouseLocked(false); }
            if (m_heroLook) m_heroCamera.look(in.rawDeltaX, in.rawDeltaY);
            const Vec2 stick = in.actions().value(in, "Look");  // T21.7
            if (hovered && in.wheel != 0) m_heroCamera.zoom(in.wheel);
            if (stick.x != 0 || stick.y != 0) m_heroCamera.look(stick.x * 3.2f * m_dt, stick.y * -2.2f * m_dt, 1.0f);
            return;
        }
        if (m_heroLook) { m_heroLook = false; m_window->setMouseLocked(false); }

        if (hovered && in.mousePressed[1] && !m_flying)
        {
            m_flying = true;
            m_flyingViewport = idx;
            m_window->setMouseLocked(true);
        }
        if (m_flying && m_flyingViewport == idx && !in.mouseDown[1])
        {
            m_flying = false;
            m_window->setMouseLocked(false);
        }

        if (m_flying && m_flyingViewport == idx)
        {
            c.yaw   += in.rawDeltaX * 0.0025f;
            c.pitch  = std::clamp(c.pitch - in.rawDeltaY * 0.0025f, -1.55f, 1.55f);
            if (in.wheel != 0) c.speed = std::clamp(c.speed * (in.wheel > 0 ? 1.2f : 1.0f / 1.2f), 0.25f, 400.0f);
            Vec3 move{};
            if (in.down('W')) move += c.forward();
            if (in.down('S')) move -= c.forward();
            if (in.down('D')) move += c.right();
            if (in.down('A')) move -= c.right();
            if (in.down('E')) move += Vec3{ 0, 1, 0 };
            if (in.down('Q')) move -= Vec3{ 0, 1, 0 };
            const f32 boost = in.shift ? 4.0f : (in.ctrl ? 0.25f : 1.0f);
            if (move.lengthSq() > 0) c.position += move.normalized() * (c.speed * boost * dt);
            return;
        }
        if (!hovered) return;

        // Wheel dolly, middle-drag pan, Alt+LMB orbit around the pivot.
        if (in.wheel != 0) c.position += c.forward() * (in.wheel * (std::max)(0.5f, c.speed * 0.25f));
        if (in.mouseDown[2])
        {
            const f32 k = c.speed * 0.004f;
            c.position += c.right() * (-in.rawDeltaX * k) + c.up() * (in.rawDeltaY * k);
        }
        if (in.alt && in.mouseDown[0])
        {
            const f32 dist = static_cast<f32>((c.position - c.orbitPivot).length());
            c.yaw   += in.rawDeltaX * 0.005f;
            c.pitch  = std::clamp(c.pitch - in.rawDeltaY * 0.005f, -1.55f, 1.55f);
            c.position = c.orbitPivot - c.forward() * dist;
        }
    }

    void EditorApp::focusSelection()
    {
        if (!m_scene.isValid(m_selected)) return;
        const TransformComponent& t = m_scene.transform(m_selected);
        Vec3 center = t.world.getTranslation();
        f32 radius = 1.0f;
        AABB all{};  // with everything below it: a character is an empty entity with its meshes as children
        std::vector<EntityId> todo{ m_selected };
        for (usize i = 0; i < todo.size() && i < 4096; ++i)
        {
            if (const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(todo[i]))
                if (const content::MeshAsset* mesh = m_assets->mesh(mr->mesh.id))
                {
                    const AABB b = mesh->bounds.transformed(m_scene.transform(todo[i]).world);
                    all.expand(b.min);
                    all.expand(b.max);
                }
            for (const EntityId c : m_scene.childrenOf(todo[i])) todo.push_back(c);
        }
        if (all.isValid())
        {
            center = all.center();
            radius = (std::max)(all.extents().length(), 0.25f);
        }
        ViewportPane& pane = m_viewports[m_activeViewport];
        if (pane.projection == ViewportProjection::Perspective)
        {
            const f32 dist = radius / std::sin(pane.camera.fovDegrees * kDegToRad * 0.5f) * 1.1f;
            pane.camera.position   = center - pane.camera.forward() * dist;
            pane.camera.orbitPivot = center;
        }
        else
        {
            pane.orthoTarget = center;
            pane.orthoHeight = (std::max)(radius * 4.0f, 4.0f);
        }
    }

    void EditorApp::updateGizmo(u32 idx, bool hovered)
    {
        const platform::InputState& in = m_window->input();
        const ViewportPane& pane = m_viewports[idx];
        m_gizmoHoverAxis = -1;
        if (!m_scene.isValid(m_selected) || m_flying || in.alt)
        {
            m_gizmoDragAxis = -1;
            return;
        }

        TransformComponent& t = m_scene.transform(m_selected);
        Mat4 handle{};
        const bool onRig = rigHandle(handle);  // T23.3: a socket or a body in place of the entity
        if ((m_rightTab == kRigTab || clipEditing()) && !onRig) { m_gizmoDragAxis = -1; return; }
        const Mat4& target = onRig ? handle : t.world;
        const Vec3 center = (m_gizmoDragAxis >= 0) ? m_dragCenter : target.getTranslation();
        const f32 size = pane.projection == ViewportProjection::Perspective
            ? (center - pane.camera.position.toFloat()).length() * 0.16f * (pane.camera.fovDegrees / 60.0f)
            : pane.orthoHeight * 0.14f;
        const bool localAxes = m_gizmoLocal || m_gizmoMode == GizmoMode::Scale;
        const Mat4& basis = (m_gizmoDragAxis >= 0) ? m_dragStartWorld : target;
        Vec3 axes[3];
        for (int i = 0; i < 3; ++i) axes[i] = localAxes ? rowAxis(basis, i) : Vec3{ i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f };

        const Vec2 mouse{ in.mouseX, in.mouseY };
        Vec3 ro{}, rd{ 0, 0, 1 };
        if (!screenRay(idx, in.mouseX, in.mouseY, ro, rd)) return;

        // ---- hover -----------------------------------------------------------------------
        if (m_gizmoDragAxis < 0 && hovered)
        {
            f32 best = 8.0f * m_ui.style().scale;
            Vec2 c2{};
            if (worldToScreen(idx, center, c2))
            {
                for (int i = 0; i < 3; ++i)
                {
                    if (m_gizmoMode == GizmoMode::Rotate)
                    {
                        const Vec3 a = Vec3::cross(axes[i], std::abs(axes[i].y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized();
                        const Vec3 b = Vec3::cross(axes[i], a);
                        Vec2 prev{};
                        bool hasPrev = false;
                        for (int k = 0; k <= 48; ++k)
                        {
                            const f32 ang = kTwoPi * k / 48.0f;
                            Vec2 s{};
                            const bool ok = worldToScreen(idx, center + (a * std::cos(ang) + b * std::sin(ang)) * (size * 0.9f), s);
                            if (ok && hasPrev)
                            {
                                const f32 dd = distToSegment(mouse, prev, s);
                                if (dd < best) { best = dd; m_gizmoHoverAxis = i; }
                            }
                            prev = s;
                            hasPrev = ok;
                        }
                    }
                    else
                    {
                        Vec2 e{};
                        if (!worldToScreen(idx, center + axes[i] * size, e)) continue;
                        const f32 dd = distToSegment(mouse, c2, e);
                        if (dd < best) { best = dd; m_gizmoHoverAxis = i; }
                    }
                }
                if (m_gizmoMode != GizmoMode::Rotate && !(onRig && m_gizmoMode == GizmoMode::Translate) && (mouse - c2).length() < 9.0f * m_ui.style().scale) m_gizmoHoverAxis = 3;
            }

            // ---- begin drag ------------------------------------------------------------
            if (m_gizmoHoverAxis >= 0 && in.mousePressed[0])
            {
                m_gizmoDragAxis  = m_gizmoHoverAxis;
                m_dragStartWorld = target;
                m_dragStartScale = t.scale;
                if (onRig && m_rig.page == 1) if (const content::RigAsset* rig = m_assets->rig(m_rig.skeleton)) if (const content::RigBody* b = rig->body(m_assets->skeleton(m_rig.skeleton)->bones[static_cast<usize>(m_selectedBone)].name)) m_rig.startRadius = b->radius;
                m_dragCenter     = center;
                m_dragMouseX     = in.mouseX;
                m_dragMouseY     = in.mouseY;
                m_dragAxis       = m_gizmoDragAxis < 3 ? axes[m_gizmoDragAxis] : Vec3{ 0, 1, 0 };
                m_clickPending   = false;
                if (!onRig) beginMove();  // T25.3
                if (m_gizmoMode == GizmoMode::Rotate)
                {
                    Vec3 hit;
                    m_dragStartVec = rayPlane(ro, rd, center, m_dragAxis, hit) ? (hit - center).normalized() : Vec3{};
                }
                else if (m_gizmoDragAxis < 3)
                {
                    f32 p = 0;
                    closestOnAxis(center, m_dragAxis, ro, rd, p);
                    m_dragStartParam = p;
                }
            }
        }

        // ---- drag ---------------------------------------------------------------------------
        if (m_gizmoDragAxis >= 0)
        {
            m_gizmoHoverAxis = m_gizmoDragAxis;
            if (!in.mouseDown[0])
            {
                m_gizmoDragAxis = -1;
            }
            else
            {
                bool changed = false;
                if (m_gizmoMode == GizmoMode::Translate && m_gizmoDragAxis == 3)
                {
                    if ((Vec2{ in.mouseX, in.mouseY } - Vec2{ m_dragMouseX, m_dragMouseY }).length() > 3.0f) m_dragMouseY = -1e6f;
                    if (m_dragMouseY < -1e5f) changed = moveOverSurface(ro, rd, m_snap || in.ctrl);
                }
                else if (m_gizmoMode == GizmoMode::Translate)
                {
                    f32 p = 0;
                    if (closestOnAxis(m_dragCenter, m_dragAxis, ro, rd, p))
                    {
                        f32 delta = p - m_dragStartParam;
                        const f32 step = onRig ? 0.01f : m_make.moveStep;
                        const i32 a = m_gizmoDragAxis;
                        if ((m_snap || in.ctrl) && !onRig && m_make.toGrid && !localAxes) delta = std::round((m_dragCenter[a] + delta) / step) * step - m_dragCenter[a];
                        else if (m_snap || in.ctrl) delta = std::round(delta / step) * step;
                        if (!onRig && m_make.toThings) delta = snapToThings(m_dragAxis, delta, size * 0.12f);
                        const Mat4 how = Mat4::translation(m_dragAxis * delta);
                        if (onRig) moveRigHandle(m_dragStartWorld * how, 1.0f); else moveSelected(how);
                        changed = !onRig;
                    }
                }
                else if (m_gizmoMode == GizmoMode::Rotate)
                {
                    Vec3 hit;
                    if (m_dragStartVec.lengthSq() > 0 && rayPlane(ro, rd, m_dragCenter, m_dragAxis, hit))
                    {
                        const Vec3 v = (hit - m_dragCenter).normalized();
                        f32 angle = std::atan2(Vec3::dot(Vec3::cross(m_dragStartVec, v), m_dragAxis), Vec3::dot(m_dragStartVec, v));
                        const f32 step = (onRig ? 15.0f : m_make.turnStep) * kDegToRad;
                        if (m_snap || in.ctrl) angle = std::round(angle / step) * step;
                        const Mat4 how = Mat4::translation(-m_dragCenter) * Mat4::rotation(Quat::fromAxisAngle(m_dragAxis, angle)) * Mat4::translation(m_dragCenter);
                        if (onRig) moveRigHandle(m_dragStartWorld * how, 1.0f); else moveSelected(how);
                        changed = !onRig;
                    }
                }
                else
                {
                    f32 factor = 1.0f;
                    if (m_gizmoDragAxis == 3) factor = 1.0f + (in.mouseX - m_dragMouseX) * 0.01f;
                    else
                    {
                        f32 p = 0;
                        if (closestOnAxis(m_dragCenter, m_dragAxis, ro, rd, p) && std::abs(m_dragStartParam) > 1e-4f) factor = p / m_dragStartParam;
                    }
                    if (const f32 step = onRig ? 0.1f : m_make.scaleStep; m_snap || in.ctrl) factor = std::round(factor / step) * step;
                    factor = (std::max)(factor, 0.01f);
                    Vec3 s = m_dragStartScale;
                    if (m_gizmoDragAxis == 3) s = s * factor;
                    else s[m_gizmoDragAxis] *= factor;
                    if (onRig) moveRigHandle(handle, factor); else m_scene.transform(m_selected).scale = s;
                    if (!onRig)
                        for (const Make::Other& o : m_make.others)  // T25.3
                            if (const EntityId e = m_scene.findByUuid(o.uuid); m_scene.isValid(e))
                            {
                                if (m_gizmoDragAxis == 3) m_scene.setWorldTransform(e, o.world * Mat4::translation(-m_dragCenter) * Mat4::scale(Vec3(factor)) * Mat4::translation(m_dragCenter));
                                else { m_scene.transform(e).scale = o.scale; m_scene.transform(e).scale[m_gizmoDragAxis] *= factor; }
                            }
                    changed = !onRig;
                }
                if (changed)
                {
                    m_scene.updateTransforms();
                    beginEdit(m_gizmoMode == GizmoMode::Translate ? "Move" : (m_gizmoMode == GizmoMode::Rotate ? "Rotate" : "Scale"));
                }
            }
        }
    }

    void EditorApp::buildOverlay()
    {
        m_overlay.lines.swap(m_brushOverlay.lines);
        m_overlay.overlayLines.swap(m_brushOverlay.overlayLines);
        m_brushOverlay.lines.clear();
        m_brushOverlay.overlayLines.clear();
        m_overlay.selectedEntity = m_scene.isValid(m_selected) ? m_selected.index + 1 : 0;

        ecs::Registry& reg = m_scene.registry();
        const u32 lightColor = ui::rgba(255, 210, 90);

        const EditorCamera& cam = m_viewports[0].camera;
        if (m_renderSettings.ddgiShowProbes && m_renderSettings.ddgi)
        {
            const auto& probes = m_renderer->ddgiProbeDebug();
            if (!probes.empty())
            {
                // T9.4 probe states (read back a few frames late): green active, blue sleeping, red off;
                // a relocated probe is drawn where it traces from, joined to its grid point.
                // T9.5: circles grow with the cascade spacing; coarse probes inside a finer cascade are skipped
                // (pixels there use the finer one).
                const auto& rstats = m_renderer->stats();
                auto insideCascade = [&](const Vec3& p, u32 c) {
                    const Vec3 rel = (p - rstats.ddgiCascadeOrigin[c]) / rstats.ddgiCascadeSpacing[c];
                    return rel.x > 0.0f && rel.y > 0.0f && rel.z > 0.0f && rel.x < 11.0f && rel.y < 5.0f && rel.z < 11.0f;
                };
                const u32 stateCol[3] = { ui::rgba(80, 235, 120, 210), ui::rgba(90, 140, 255, 150), ui::rgba(255, 70, 60, 230) };
                for (const auto& p : probes)
                {
                    const f32 scale = rstats.ddgiCascadeSpacing[p.cascade] / rstats.ddgiCascadeSpacing[0];
                    if ((p.position - cam.position.toFloat()).lengthSq() > 3600.0f * scale * scale) continue;
                    if (p.cascade > 0 && insideCascade(p.gridPosition, p.cascade - 1)) continue;
                    const u32 col = stateCol[p.state < 3 ? p.state : 2];
                    // Off probes sit inside geometry: draw them on top (small) so stuck probes stay visible.
                    const bool off = p.state == 2;
                    m_overlay.circle(p.position, cam.right(), cam.up(), scale * (off ? 0.06f : (p.state == 1 ? 0.07f : 0.12f)), col, off, 10);
                    if ((p.position - p.gridPosition).lengthSq() > 0.01f * scale * scale) m_overlay.line(p.gridPosition, p.position, col, off);
                }
            }
            else
            {
                // Relocation off: the probe grid follows the camera (see WorldRenderer); draw every other probe.
                const auto& rstats = m_renderer->stats();
                const f32 sp = rstats.ddgiSpacing > 0.0f ? rstats.ddgiSpacing : std::clamp(m_renderSettings.ddgiSpacing, 0.75f, 16.0f);
                const Vec3 org = rstats.ddgiSpacing > 0.0f ? rstats.ddgiOrigin : Vec3{ -5.5f * sp, 0.5f, -5.5f * sp };
                const u32 col = ui::rgba(90, 220, 255, 180);
                for (int z = 0; z < 12; z += 2)
                    for (int y = 0; y < 6; y += 2)
                        for (int x = 0; x < 12; x += 2)
                        {
                            const Vec3 p = org + Vec3(static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)) * sp;
                            m_overlay.circle(p, cam.right(), cam.up(), 0.12f, col, false, 10);
                        }
            }
        }
        // Light & camera icons
        reg.each<LightComponent, TransformComponent>([&](EntityId e, LightComponent& l, TransformComponent& t) {
            const Vec3 p = t.world.getTranslation();
            if (e != m_selected && (!m_showIcons || (p - cam.position.toFloat()).lengthSq() > 80.0f * 80.0f)) return;
            const Vec3 f = rowAxis(t.world, 2);
            const Vec3 a = rowAxis(t.world, 0), b = rowAxis(t.world, 1);
            const bool sel = (e == m_selected);
            const u32 col = sel ? kHighlight : lightColor;
            switch (l.type)
            {
                case LightType::Directional:
                    m_overlay.circle(p, a, b, 0.5f, col);
                    for (int k = 0; k < 4; ++k)
                    {
                        const f32 ang = kTwoPi * k / 4.0f;
                        const Vec3 o = p + (a * std::cos(ang) + b * std::sin(ang)) * 0.5f;
                        m_overlay.line(o, o + f * 2.0f, col);
                    }
                    break;
                case LightType::Point:
                    if (sel)
                    {
                        m_overlay.circle(p, { 1, 0, 0 }, { 0, 1, 0 }, l.range, col);
                        m_overlay.circle(p, { 1, 0, 0 }, { 0, 0, 1 }, l.range, col);
                        m_overlay.circle(p, { 0, 1, 0 }, { 0, 0, 1 }, l.range, col);
                    }
                    else
                    {
                        // camera-facing icon, fixed screen size
                        const f32 s = (p - cam.position.toFloat()).length() * 0.012f;
                        m_overlay.circle(p, cam.right(), cam.up(), s, col, false, 12);
                    }
                    break;
                case LightType::Spot:
                {
                    const f32 len = sel ? l.range : 1.0f;
                    const f32 r = len * std::tan(l.outerConeDegrees * kDegToRad);
                    const Vec3 c = p + f * len;
                    m_overlay.circle(c, a, b, r, col);
                    for (int k = 0; k < 4; ++k)
                    {
                        const f32 ang = kTwoPi * k / 4.0f;
                        m_overlay.line(p, c + (a * std::cos(ang) + b * std::sin(ang)) * r, col);
                    }
                    break;
                }
                case LightType::Rect:
                case LightType::Disk:
                {
                    const Mat4& w = t.world;
                    const f32 hw = 0.5f * l.width * w.transformVector({ 1, 0, 0 }).length(), hh = 0.5f * l.height * w.transformVector({ 0, 1, 0 }).length();
                    const bool disk = l.type == LightType::Disk;
                    const int segments = disk ? 32 : 4;
                    const auto corner = [&](int k) {
                        const f32 ang = kTwoPi * (static_cast<f32>(k) + 0.5f) / static_cast<f32>(segments), r = disk ? 1.0f : 1.41421356f;
                        return p + a * (std::cos(ang) * r * hw) + b * (std::sin(ang) * r * hh);
                    };
                    for (int k = 0; k < segments; ++k) m_overlay.line(corner(k), corner(k + 1), col);
                    m_overlay.line(p, p + f * 0.75f, col);
                    if (l.twoSided) m_overlay.line(p, p - f * 0.75f, col);
                    break;
                }
            }
        });
        reg.each<CameraComponent, TransformComponent>([&](EntityId e, CameraComponent& c, TransformComponent& t) {
            const Vec3 p = t.world.getTranslation();
            if (e != m_selected && !m_showIcons) return;
            const Vec3 f = rowAxis(t.world, 2), r = rowAxis(t.world, 0), u = rowAxis(t.world, 1);
            const f32 d = 1.0f, h = std::tan(c.fovDegrees * kDegToRad * 0.5f) * d, w = h * 16.0f / 9.0f;
            const u32 col = e == m_selected ? kHighlight : ui::rgba(200, 200, 210);
            const Vec3 corners[4] = { p + f * d + r * w + u * h, p + f * d - r * w + u * h, p + f * d - r * w - u * h, p + f * d + r * w - u * h };
            for (int k = 0; k < 4; ++k)
            {
                m_overlay.line(p, corners[k], col);
                m_overlay.line(corners[k], corners[(k + 1) % 4], col);
            }
            m_overlay.line(p + f * d + u * (h * 1.2f), p + f * d + u * (h * 1.6f), col);
        });

        // Skinned skeleton & IK debug visualization
        reg.each<SkinnedMeshComponent, TransformComponent>([&](EntityId e, SkinnedMeshComponent& sk, TransformComponent& t) {
            if (!sk.showSkeleton && e != m_selected) return;
            const content::SkeletonAsset* skel = m_assets->skeleton(sk.skeleton.id);
            if (!skel || sk.boneModelPositions.size() != skel->bones.size()) return;
            const u32 boneCol = ui::rgba(90, 235, 160);
            for (usize i = 0; i < skel->bones.size(); ++i)
            {
                const Vec3 wp = t.world.transformPoint(sk.boneModelPositions[i]);
                const i32 p = skel->bones[i].parentIndex;
                if (p >= 0 && static_cast<usize>(p) < sk.boneModelPositions.size())
                {
                    m_overlay.line(t.world.transformPoint(sk.boneModelPositions[p]), wp, boneCol, true);
                }
            }
            if (sk.ikEnabled)
            {
                const Vec3 wt = t.world.transformPoint(sk.ikTarget);
                m_overlay.circle(wt, cam.right(), cam.up(), 0.08f, ui::rgba(255, 80, 220), true, 14);
            }
        });

        drawRigOverlay();  // T23.3
        // T23.1: Dynamic Bones viewport visualization (chains, particle radii, sideways ties, cone limits, body capsules)
        reg.each<DynamicBonesComponent>([&](EntityId e, DynamicBonesComponent& db) {
            if (!db.debugDraw && !(e == m_selected && db.enabled)) return;
            anim::DynamicBoneDebugData dbg;
            if (!anim::extractDynamicBoneDebug(db, dbg)) return;
            for (const auto& s : dbg.segments)
            {
                const u32 segCol = s.sleeping ? ui::rgba(110, 150, 210, 200) : ui::rgba(255, 205, 70, 240);
                m_overlay.line(s.a, s.b, segCol, true);
                m_overlay.circle(s.b, cam.right(), cam.up(), s.radiusB, segCol, true, 12);
            }
            for (const auto& tie : dbg.ties)
                m_overlay.line(tie.a, tie.b, ui::rgba(245, 115, 220, 190), true);
            for (const auto& cn : dbg.cones)
            {
                const Vec3 ax = cn.axis.normalized();
                const Vec3 u = Vec3::cross(ax, std::abs(ax.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized();
                const Vec3 v = Vec3::cross(ax, u).normalized();
                const f32 dist = cn.length * std::cos(cn.halfAngleRad);
                const f32 rad  = cn.length * std::sin(cn.halfAngleRad);
                const Vec3 ctr = cn.origin + ax * dist;
                const u32 coneCol = ui::rgba(90, 220, 255, 140);
                m_overlay.circle(ctr, u, v, rad, coneCol, true, 16);
                m_overlay.line(cn.origin, ctr + u * rad, coneCol, true);
                m_overlay.line(cn.origin, ctr - u * rad, coneCol, true);
                m_overlay.line(cn.origin, ctr + v * rad, coneCol, true);
                m_overlay.line(cn.origin, ctr - v * rad, coneCol, true);
            }
            for (const auto& cap : dbg.capsules)
            {
                const Vec3 ab = cap.b - cap.a;
                const Vec3 ax = ab.lengthSq() > 1e-6f ? ab.normalized() : Vec3{ 0, 1, 0 };
                const Vec3 u = Vec3::cross(ax, std::abs(ax.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized();
                const Vec3 v = Vec3::cross(ax, u).normalized();
                const u32 capCol = ui::rgba(255, 130, 55, 140);
                m_overlay.circle(cap.a, u, v, cap.radius, capCol, false, 16);
                m_overlay.circle(cap.b, u, v, cap.radius, capCol, false, 16);
                m_overlay.line(cap.a + u * cap.radius, cap.b + u * cap.radius, capCol, false);
                m_overlay.line(cap.a - u * cap.radius, cap.b - u * cap.radius, capCol, false);
                m_overlay.line(cap.a + v * cap.radius, cap.b + v * cap.radius, capCol, false);
                m_overlay.line(cap.a - v * cap.radius, cap.b - v * cap.radius, capCol, false);
            }
        });

        if (m_terrainBrushValid)
        {
            m_overlay.circle(m_terrainBrushHit + Vec3{ 0, 0.12f, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, m_terrainBrushRadius, ui::rgba(90, 235, 140), true, 48);
        }

        drawCellGrid();  // T25.4
        if (!m_playing && m_scene.isValid(m_selected) && m_scene.registry().has<BreakableComponent>(m_selected))  // T25.9: where it will be cut
            if (const auto cut = m_breaks.preview(m_scene, *m_assets, m_jobs, m_selected))
            {
                const TransformComponent& t = m_scene.transform(m_selected);
                const Quat turn = rotationOf(t.world);
                const u32 col = 0xFF40C8FFu;
                const Vec3 eye = m_viewports[m_activeViewport].camera.position.toFloat();
                const auto at = [&](const Vec3& p) { const Vec3 w = t.worldPosition.toFloat() + turn.rotate(p); return w + (eye - w) * 0.003f; };  // in front of the face they lie in
                for (const auto& [a, b] : cut->lines) m_overlay.line(at(a), at(b), col);
            }

        // T24.1: navmesh polygons, portals, off-mesh links, tiles being built and the selected agent's path.
        if (m_renderSettings.showNavigation || m_options.navDemo)
        {
            static std::vector<Navigation::DebugLine> navLines;
            navLines.clear();
            m_navigation.debugLines(navLines, m_scene, m_selected, m_viewports[0].camera.position);
            for (const Navigation::DebugLine& l : navLines) m_overlay.line(l.a, l.b, l.color);
        }

        // T24.2: what characters see, believe and do.
        m_mindTexts.clear();
        if (m_renderSettings.showMinds && m_playing)
        {
            static std::vector<mind::MindSystem::DebugLine> lines;
            lines.clear();
            m_minds.debug(m_scene, m_selected, lines, m_mindTexts);
            for (const auto& l : lines) m_overlay.line(l.a.toFloat(), l.b.toFloat(), l.color);
        }

        // Audio source gizmo & attenuation rings
        reg.each<AudioSourceComponent, TransformComponent>([&](EntityId e, AudioSourceComponent& a, TransformComponent& tr) {
            const Vec3 p = tr.world.getTranslation();
            const bool sel = (e == m_selected);
            if (!sel && !m_showIcons) return;
            const u32 col = sel ? ui::rgba(110, 220, 255) : ui::rgba(110, 190, 240, 180);
            const f32 rIcon = (p - cam.position.toFloat()).length() * 0.014f;
            m_overlay.circle(p, cam.right(), cam.up(), rIcon, col, false, 14);
            if (sel && a.spatial3D)
            {
                m_overlay.circle(p, { 1, 0, 0 }, { 0, 0, 1 }, (std::max)(a.minDistance, 0.2f), ui::rgba(90, 235, 170), false, 32);
                m_overlay.circle(p, { 1, 0, 0 }, { 0, 0, 1 }, (std::max)(a.maxDistance, 1.0f), ui::rgba(110, 180, 255, 140), false, 48);
            }
        });

        drawSplineOverlay();  // T25.3
        for (const EntityId e : selection())
            if (const auto* also = e != m_selected ? reg.tryGet<MeshRendererComponent>(e) : nullptr)
                if (const content::MeshAsset* mesh = m_assets->mesh(also->mesh.id)) m_overlay.box(mesh->bounds, m_scene.transform(e).world, ui::rgba(255, 170, 60, 160));
        if (m_scene.isValid(m_selected) && !reg.has<MeshRendererComponent>(m_selected))
            if (const auto* s = reg.tryGet<EditorStateComponent>(m_selected); s && s->group)
                if (const AABB b = boundsBelow(m_selected); b.isValid()) m_overlay.box(b, Mat4{}, ui::rgba(120, 200, 255, 160));
        if (!m_scene.isValid(m_selected)) return;
        const TransformComponent& t = m_scene.transform(m_selected);
        drawPhysicsOverlay(m_selected);  // T25.1
        if (const auto* m = reg.tryGet<WorldMapComponent>(m_selected))  // T26.15: what the picture covers
        {
            const Vec3 c = t.worldPosition.toFloat(), h{ m->size.x * 0.5f, m->size.y > 0.0f ? m->size.y * 0.5f : 1.0f, m->size.z * 0.5f };
            m_overlay.box({ c - h, c + h }, Mat4{}, ui::rgba(120, 220, 160, 220));
        }
        if (const auto* z = reg.tryGet<LookZoneComponent>(m_selected); z && z->shape != ZoneShape::Everywhere)  // T26.2: its rim, and where it counts fully
        {
            const u32 rim = ui::rgba(255, 210, 90, 220), full = ui::rgba(255, 210, 90, 90);
            if (z->shape == ZoneShape::Box)
            {
                const Vec3 h = z->size * 0.5f;
                const f32 sx = (std::max)(t.world.transformVector({ 1, 0, 0 }).length(), 1e-4f), sz = (std::max)(t.world.transformVector({ 0, 0, 1 }).length(), 1e-4f);
                m_overlay.box({ -h, h }, t.world, rim);
                if (const Vec3 in{ h.x - z->fade / sx, h.y, h.z - z->fade / sz }; z->fade > 0.0f && in.x > 0.0f && in.z > 0.0f) m_overlay.box({ -in, in }, t.world, full);
            }
            else
            {
                const Vec3 at = t.world.getTranslation();
                const f32 r = z->radius * t.world.transformVector({ 1, 0, 0 }).length();
                for (const auto& [q, c] : { std::pair{ r, rim }, std::pair{ r - z->fade, full } })
                    if (q > 0.0f)
                    {
                        m_overlay.circle(at, { 1, 0, 0 }, { 0, 0, 1 }, q, c);
                        m_overlay.circle(at, { 1, 0, 0 }, { 0, 1, 0 }, q, c);
                        m_overlay.circle(at, { 0, 1, 0 }, { 0, 0, 1 }, q, c);
                    }
            }
        }
        if (const auto* cc = reg.tryGet<CharacterControllerComponent>(m_selected))
        {
            const u32 ccCol = ui::rgba(90, 210, 255, 220);
            const Vec3 p = t.world.getTranslation() + Vec3{ 0, cc->height * 0.5f, 0 };
            const f32 r = cc->radius;
            const f32 hh = (std::max)(cc->height * 0.5f - r, 0.0f);
            m_overlay.circle(p + Vec3{ 0, hh, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, r, ccCol);
            m_overlay.circle(p - Vec3{ 0, hh, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, r, ccCol);
            m_overlay.line(p + Vec3{ r, -hh, 0 }, p + Vec3{ r, hh, 0 }, ccCol);
            m_overlay.line(p + Vec3{ -r, -hh, 0 }, p + Vec3{ -r, hh, 0 }, ccCol);
        }
        if (const auto* mr = reg.tryGet<MeshRendererComponent>(m_selected))
        {
            if (const content::MeshAsset* mesh = m_assets->mesh(mr->mesh.id)) m_overlay.box(mesh->bounds, t.world, ui::rgba(255, 170, 60, 160));
        }

        // Gizmo (always on top)
        if (m_flying) return;
        Mat4 handle{};
        const bool onRig = rigHandle(handle);  // T23.3
        if ((m_rightTab == kRigTab || clipEditing()) && !onRig) return;
        const Mat4& target = onRig ? handle : t.world;
        const Vec3 center = (m_gizmoDragAxis >= 0 && m_gizmoMode != GizmoMode::Translate) ? m_dragCenter : target.getTranslation();
        const f32 size = (center - cam.position.toFloat()).length() * 0.16f * (cam.fovDegrees / 60.0f);
        const bool localAxes = m_gizmoLocal || m_gizmoMode == GizmoMode::Scale;
        for (int i = 0; i < 3; ++i)
        {
            const Vec3 ax = localAxes ? rowAxis(target, i) : Vec3{ i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f };
            const u32 col = (m_gizmoHoverAxis == i) ? kHighlight : kAxisColors[i];
            const Vec3 side = Vec3::cross(ax, std::abs(ax.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized();
            const Vec3 side2 = Vec3::cross(ax, side);
            if (Vec2 s{}; !m_options.uiScript.empty() && worldToScreen(m_activeViewport, m_gizmoMode == GizmoMode::Rotate ? center + side * (size * 0.9f) : center + ax * (size * 0.7f), s))
                m_ui.mark(std::format("gizmo:{}", "xyz"[i]), { s.x - 1, s.y - 1, 2, 2 });
            if (m_gizmoMode == GizmoMode::Rotate)
            {
                m_overlay.circle(center, side, side2, size * 0.9f, col, true, 64);
                continue;
            }
            const Vec3 tip = center + ax * size;
            m_overlay.line(center, tip, col, true);
            if (m_gizmoMode == GizmoMode::Translate)
            {
                const Vec3 base = center + ax * (size * 0.82f);
                for (int k = 0; k < 8; ++k)
                {
                    const f32 ang = kTwoPi * k / 8.0f;
                    m_overlay.line(tip, base + (side * std::cos(ang) + side2 * std::sin(ang)) * (size * 0.06f), col, true);
                }
            }
            else
            {
                const f32 s = size * 0.05f;
                const Vec3 o = tip;
                m_overlay.line(o - side * s - side2 * s, o + side * s - side2 * s, col, true);
                m_overlay.line(o + side * s - side2 * s, o + side * s + side2 * s, col, true);
                m_overlay.line(o + side * s + side2 * s, o - side * s + side2 * s, col, true);
                m_overlay.line(o - side * s + side2 * s, o - side * s - side2 * s, col, true);
            }
        }
        if (Vec2 s{}; !m_options.uiScript.empty() && worldToScreen(m_activeViewport, center, s)) m_ui.mark("gizmo:middle", { s.x - 1, s.y - 1, 2, 2 });
        if (m_gizmoMode != GizmoMode::Rotate && !(onRig && m_gizmoMode == GizmoMode::Translate))
        {
            const u32 col = m_gizmoHoverAxis == 3 ? kHighlight : ui::rgba(230, 230, 230);
            m_overlay.circle(center, cam.right(), cam.up(), size * 0.07f, col, true, 16);
        }
    }

    // =================================================================================
    // Scene operations
    // =================================================================================
    void EditorApp::select(EntityId e)
    {
        m_selected = m_scene.isValid(e) ? e : ecs::kNullEntity;
        m_also.clear();
        if (m_scene.isValid(m_selected)) m_selectedAsset = 0;
        // Keep the committed snapshot's selection current so undo restores what was selected
        // when the edit happened, not an older selection.
        if (!m_transactionOpen) m_clean.selection = m_scene.isValid(m_selected) ? m_scene.uuid(m_selected) : 0;
    }

    EntityId EditorApp::entityFromPickId(u32 pickId) const
    {
        if (pickId == 0) return ecs::kNullEntity;
        for (EntityId e : m_scene.registry().entities())
        {
            if (e.index == pickId - 1) return e;
        }
        return ecs::kNullEntity;
    }

    EntityId EditorApp::createPrimitive(const std::string& name, u64 mesh, u64 material, EntityId parent)
    {
        const EntityId e = m_scene.createEntity(name, parent);
        auto& mr = m_scene.registry().emplace<MeshRendererComponent>(e);
        mr.mesh.id     = mesh;
        mr.material.id = material ? material : m_assets->defaultMaterial;
        return e;
    }

    EntityId EditorApp::createLight(LightType type, EntityId parent)
    {
        const char* names[] = { "Directional Light", "Point Light", "Spot Light", "Rectangle Light", "Disk Light" };
        const EntityId e = m_scene.createEntity(names[static_cast<int>(type)], parent);
        auto& l = m_scene.registry().emplace<LightComponent>(e);
        l.type = type;
        if (type == LightType::Directional)
        {
            l.intensity = 4.0f;
            l.color     = { 1.0f, 0.96f, 0.9f };
            m_scene.transform(e).rotation = Quat::fromEulerDegrees({ 50.0f, -30.0f, 0.0f });
        }
        else if (type == LightType::Spot)
        {
            m_scene.transform(e).rotation = Quat::fromEulerDegrees({ 90.0f, 0.0f, 0.0f });
            l.intensity = 40.0f;
        }
        else if (type == LightType::Rect || type == LightType::Disk)
        {
            m_scene.transform(e).rotation = Quat::fromEulerDegrees({ 90.0f, 0.0f, 0.0f });
            l.intensity = 40.0f;
            if (type == LightType::Disk) l.width = 1.0f;
        }
        return e;
    }

    // A square grid of coloured point lights hovering over the ground (exercises clustered lighting).
    EntityId EditorApp::createLightGrid(u32 count)
    {
        const EntityId root = m_scene.createEntity(std::format("Light Grid ({})", count));
        const u32 side = (std::max)(1u, static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(count)))));
        const f32 spacing = 2.5f;
        u32 rng = 0x9E3779B9u;
        auto rnd = [&]() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return static_cast<f32>(rng & 0xFFFFFF) / 16777215.0f; };
        for (u32 i = 0; i < count; ++i)
        {
            const EntityId e = m_scene.createEntity(std::format("Grid Light {}", i), root);
            auto& l = m_scene.registry().emplace<LightComponent>(e);
            l.type = LightType::Point;
            const f32 h = rnd();
            l.color = { 0.5f + 0.5f * std::cos(kTwoPi * h), 0.5f + 0.5f * std::cos(kTwoPi * (h + 0.333f)), 0.5f + 0.5f * std::cos(kTwoPi * (h + 0.667f)) };
            l.intensity = 6.0f;
            l.range = 4.0f;
            const f32 x = (static_cast<f32>(i % side) - side * 0.5f) * spacing;
            const f32 z = (static_cast<f32>(i / side) - side * 0.5f) * spacing;
            m_scene.transform(e).position = { x, 0.5f + rnd() * 0.6f, z };
            if (m_options.spotLights)
            {
                // T9.1 --spot-lights: 2.5 m high spots tilted 60 degrees down from horizontal, random heading
                // (forward = local +Z), so their cones and shadows land beside them on the ground.
                l.type = LightType::Spot;
                l.intensity = 14.0f;
                l.range = 7.0f;
                l.innerConeDegrees = 24.0f;
                l.outerConeDegrees = 36.0f;
                TransformComponent& t = m_scene.transform(e);
                t.position.y = 2.5f;
                t.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, kTwoPi * rnd()) * Quat::fromAxisAngle({ 1, 0, 0 }, 60.0f * kDegToRad);
            }
        }
        m_scene.updateTransforms();
        return root;
    }

    // A large field of mixed primitives, half of it hidden behind a long wall (exercises GPU
    // instance culling, meshlet cone culling and two-phase occlusion culling).
    EntityId EditorApp::createObjectField(u32 count)
    {
        const EntityId root = m_scene.createEntity(std::format("Object Field ({})", count));
        const u64 meshes[3] = { m_assets->sphere, m_assets->torus, m_assets->cube };
        const char* mats[4] = { "Gold", "Copper", "Red Plastic", "Blue Plastic" };
        const u32 side = (std::max)(1u, static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(count)))));
        const f32 spacing = 2.2f;
        for (u32 i = 0; i < count; ++i)
        {
            const u32 x = i % side, z = i / side;
            const EntityId e = createPrimitive(std::format("Field {}", i), meshes[(x + z) % 3],
                m_assets->resolve(std::string("builtin://material/") + mats[(x * 7 + z) % 4], reflect::AssetKind::Material), root);
            TransformComponent& t = m_scene.transform(e);
            t.position = { (static_cast<f32>(x) - side * 0.5f) * spacing, 0.6f, 16.0f + static_cast<f32>(z) * spacing };
            t.scale = { 0.9f, 0.9f, 0.9f };
            t.rotation = Quat::fromEulerDegrees({ static_cast<f32>((i * 37) % 360), static_cast<f32>((i * 53) % 360), 0.0f });
        }
        const EntityId wall = createPrimitive("Occluder Wall", m_assets->cube, m_assets->resolve("builtin://material/Rough Stone", reflect::AssetKind::Material), root);
        m_scene.transform(wall).position = { 0.0f, 4.0f, 13.0f };
        m_scene.transform(wall).scale = { side * spacing * 0.5f, 8.0f, 1.0f };
        m_scene.updateTransforms();
        return root;
    }

    EntityId EditorApp::createStreamingGallery()
    {
        // 24 panels, each with its own 4096^2 base colour + normal map (cooked once into the
        // DerivedDataCache, then streamed): ~800 MiB of full mip chains.
        constexpr u32 kPanels = 24;
        constexpr u32 kSize   = 4096;
        const EntityId root = m_scene.createEntity("Texture Streaming Gallery");
        JobSystem* jobs = m_device->jobSystem();
        for (u32 i = 0; i < kPanels; ++i)
        {
            const u64 version = content::hashBytes("acheron-gallery-v1", 18, i);
            const u64 albedo = m_assets->addTextureSource(std::format("generated://streaming-gallery/{}/albedo", i),
                std::format("Gallery {} Albedo", i), content::TextureKind::Color, version, [&](std::vector<u8>& rgba, u32& w, u32& h) {
                    generateGalleryTexture(i, false, kSize, rgba, jobs);
                    w = h = kSize;
                    return true;
                });
            const u64 normal = m_assets->addTextureSource(std::format("generated://streaming-gallery/{}/normal", i),
                std::format("Gallery {} Normal", i), content::TextureKind::Normal, version, [&](std::vector<u8>& rgba, u32& w, u32& h) {
                    generateGalleryTexture(i, true, kSize, rgba, jobs);
                    w = h = kSize;
                    return true;
                });
            content::MaterialAsset ma{};
            ma.name      = std::format("Gallery {}", i);
            ma.baseColor = { 1.0f, 1.0f, 1.0f };
            ma.roughness = 0.7f;
            ma.metallic  = 0.0f;
            ma.baseColorTexture.id = albedo;
            ma.normalTexture.id    = normal;
            const u64 mat = m_assets->addMaterial(std::format("project://materials/Gallery {}", i), std::move(ma));

            const EntityId panel = createPrimitive(std::format("Gallery Panel {}", i), m_assets->cube, mat, root);
            TransformComponent& t = m_scene.transform(panel);
            const u32 side = i % 2, row = i / 2;
            t.position = { side ? 46.0f : 34.0f, 3.0f, static_cast<f32>(row) * 7.0f };
            t.scale    = { 0.3f, 5.0f, 6.0f };
        }
        m_scene.updateTransforms();
        return root;
    }

    void EditorApp::createDefaultScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };

        const EntityId env = m_scene.createEntity("Environment");
        m_scene.registry().emplace<EnvironmentComponent>(env);
        createLight(LightType::Directional);

        const EntityId ground = createPrimitive("Ground", assets.plane, mat("Prototype Grid"));
        m_scene.transform(ground).scale = { 60.0f, 1.0f, 60.0f };
        {
            auto& gc = m_scene.registry().emplace<ColliderComponent>(ground);
            gc.shape       = ColliderShape::Box;
            gc.halfExtents = { 0.5f, 0.25f, 0.5f };
            gc.offset      = { 0.0f, -0.25f, 0.0f };
        }

        const EntityId props = m_scene.createEntity("Showcase");
        struct P { const char* name; u64 mesh; const char* material; Vec3 pos; Vec3 scale; Vec3 euler; };
        const P items[] = {
            { "Gold Sphere", assets.sphere, "Gold", { 0, 1.0f, 0 }, { 2, 2, 2 }, {} },
            { "Red Cube", assets.cube, "Red Plastic", { -3.5f, 0.75f, 1.5f }, { 1.5f, 1.5f, 1.5f }, { 0, 25, 0 } },
            { "Chrome Torus", assets.torus, "Chrome", { 3.5f, 1.2f, 1.0f }, { 2, 2, 2 }, { 70, 0, 0 } },
            { "Copper Cylinder", assets.cylinder, "Copper", { 1.5f, 1.0f, 4.5f }, { 1.2f, 2.0f, 1.2f }, {} },
            { "Blue Cone", assets.cone, "Blue Plastic", { -1.8f, 0.9f, 4.8f }, { 1.4f, 1.8f, 1.4f }, {} },
            { "Glow Orb", assets.sphere, "Emissive Orange", { 0.0f, 3.4f, 2.6f }, { 0.6f, 0.6f, 0.6f }, {} },
        };
        for (const P& p : items)
        {
            const EntityId e = createPrimitive(p.name, p.mesh, mat(p.material), props);
            TransformComponent& t = m_scene.transform(e);
            t.position = p.pos;
            t.scale    = p.scale;
            t.rotation = Quat::fromEulerDegrees(p.euler);
        }
        if (EntityId e = m_scene.findByName("Chrome Torus"); m_scene.isValid(e)) m_scene.registry().emplace<RotatorComponent>(e).degreesPerSecond = 40.0f;
        if (EntityId e = m_scene.findByName("Red Cube"); m_scene.isValid(e)) m_scene.registry().emplace<RotatorComponent>(e).degreesPerSecond = -25.0f;
        if (EntityId e = m_scene.findByName("Glow Orb"); m_scene.isValid(e)) m_scene.registry().emplace<OscillatorComponent>(e);

        const EntityId pillars = m_scene.createEntity("Pillars");
        for (int i = 0; i < 8; ++i)
        {
            const f32 a = kTwoPi * i / 8.0f;
            const EntityId e = createPrimitive(std::format("Pillar {}", i + 1), assets.cube, mat("Rough Stone"), pillars);
            TransformComponent& t = m_scene.transform(e);
            t.position = { std::cos(a) * 11.0f, 2.5f, std::sin(a) * 11.0f };
            t.scale    = { 0.9f, 5.0f, 0.9f };
        }

        const EntityId lights = m_scene.createEntity("Lights");
        const Vec3 colors[3] = { { 1.0f, 0.45f, 0.2f }, { 0.25f, 0.55f, 1.0f }, { 0.4f, 1.0f, 0.5f } };
        for (int i = 0; i < 3; ++i)
        {
            const EntityId e = createLight(LightType::Point, lights);
            m_scene.name(e) = std::format("Point Light {}", i + 1);
            const f32 a = kTwoPi * i / 3.0f + 0.5f;
            m_scene.transform(e).position = { std::cos(a) * 6.0f, 1.6f, std::sin(a) * 6.0f };
            auto& l = m_scene.registry().get<LightComponent>(e);
            l.color = colors[i];
            l.intensity = 30.0f;
            l.range = 9.0f;
        }

        const EntityId cam = m_scene.createEntity("Main Camera");
        m_scene.registry().emplace<CameraComponent>(cam);
        m_scene.transform(cam).position = { 0.0f, 3.0f, -14.0f };
        m_scene.transform(cam).rotation = Quat::fromEulerDegrees({ 8.0f, 0.0f, 0.0f });

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera = EditorCamera{};
        notify("Created the default scene");
    }

    void EditorApp::createPhase3DemoScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.ambientIntensity = 0.45f;
        ec.fogDensity       = 0.0022f;

        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 42.0f, -38.0f, 0.0f });
        m_scene.registry().get<LightComponent>(sun).intensity = 4.6f;

        // 1. Heightfield Terrain (4-layer PBR splat: grass/rock/dirt/snow)
        const EntityId terrain = m_scene.createEntity("Alpine Terrain");
        auto& tc = m_scene.registry().emplace<TerrainComponent>(terrain);
        tc.worldSize     = 140.0f;
        tc.maxHeight     = 14.0f;
        tc.resolution    = 129;
        tc.chunksPerSide = 4;
        world::updateSceneTerrains(m_scene, assets, *m_device);

        // Helper to place objects cleanly on the terrain surface
        auto terrainY = [&](f32 x, f32 z) {
            f32 h = 0.0f; Vec3 n{ 0, 1, 0 };
            (void)world::sampleSceneTerrain(m_scene, x, z, h, n);
            return h;
        };
        const f32 baseH = terrainY(0.0f, 0.0f);
        auto placeOnTerrain = [&](EntityId e, f32 x, f32 z, f32 yOffset = 0.0f) {
            m_scene.transform(e).position = { x, terrainY(x, z) + yOffset, z };
        };

        // 2. Foliage: swaying grass meadow & pine forest
        {
            const EntityId grass = m_scene.createEntity("Grass Meadow");
            auto& fc = m_scene.registry().emplace<FoliageComponent>(grass);
            fc.mesh.id       = content::AssetDatabase::idFromPath("builtin://mesh/grass_clump");
            fc.material.id   = content::AssetDatabase::idFromPath("builtin://material/Grass Foliage");
            fc.instanceCount = 650;
            fc.scatterRadius = 45.0f;
            fc.minScale      = 0.8f;
            fc.maxScale      = 1.5f;
            fc.windStrength  = 0.85f;
        }
        {
            const EntityId pines = m_scene.createEntity("Pine Forest");
            auto& fc = m_scene.registry().emplace<FoliageComponent>(pines);
            fc.mesh.id       = content::AssetDatabase::idFromPath("builtin://mesh/pine_tree");
            fc.material.id   = content::AssetDatabase::idFromPath("builtin://material/Pine Foliage");
            fc.instanceCount = 90;
            fc.scatterRadius = 55.0f;
            fc.minHeight     = baseH + 0.8f;
            fc.minScale      = 1.0f;
            fc.maxScale      = 1.9f;
            fc.windStrength  = 0.35f;
        }
        world::loadReferencedTrees(m_scene, *m_assets);
        world::loadReferencedCreature(m_scene, *m_assets);
        world::updateSceneFoliage(m_scene);

        // 3. Node-Based Material Graph Hero Showcase (Plasma Sphere, Hologram Torus, Marble Pillar, Chrome Reflector)
        const EntityId heroes = m_scene.createEntity("Material Graph Showcase");
        {
            const EntityId e = createPrimitive("Plasma Sphere (MatGraph)", assets.sphere, m_builtinMatGraphs.plasmaMat, heroes);
            placeOnTerrain(e, 0.0f, 0.0f, 1.5f);
            m_scene.transform(e).scale = { 2.2f, 2.2f, 2.2f };
        }
        {
            const EntityId e = createPrimitive("Hologram Torus (MatGraph)", assets.torus, m_builtinMatGraphs.hologramMat, heroes);
            placeOnTerrain(e, 3.8f, 1.2f, 1.6f);
            m_scene.transform(e).scale = { 2.0f, 2.0f, 2.0f };
            m_scene.transform(e).rotation = Quat::fromEulerDegrees({ 65.0f, 0.0f, 0.0f });
            m_scene.registry().emplace<RotatorComponent>(e).degreesPerSecond = 35.0f;
        }
        {
            const EntityId e = createPrimitive("Checker Glow Cube (MatGraph)", assets.cube, m_builtinMatGraphs.checkerMat, heroes);
            placeOnTerrain(e, -3.6f, 1.5f, 1.1f);
            m_scene.transform(e).scale = { 1.6f, 1.6f, 1.6f };
            m_scene.transform(e).rotation = Quat::fromEulerDegrees({ 0.0f, 30.0f, 0.0f });
        }
        {
            const EntityId e = createPrimitive("Mirror Chrome Sphere (RT)", assets.sphere, mat("Chrome"), heroes);
            placeOnTerrain(e, 0.0f, 4.2f, 1.5f);
            m_scene.transform(e).scale = { 2.2f, 2.2f, 2.2f };
        }

        // 4. Articulated Skinned Character (Blend Space + IK + Character Controller)
        {
            const u64 meshId = content::AssetDatabase::idFromPath("builtin://mesh/mannequin");
            const u64 skelId = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
            const EntityId ch = createPrimitive("Animated Hero (IK + Controller)", meshId, mat("Gold"));
            auto& sk = m_scene.registry().emplace<SkinnedMeshComponent>(ch);
            sk.skeleton.id  = skelId;
            sk.speedParam   = 0.45f;
            sk.ikEnabled    = true;
            sk.ikTarget     = { 0.45f, 1.55f, 0.35f };
            auto& cc = m_scene.registry().emplace<CharacterControllerComponent>(ch);
            cc.enablePlayerInput = true;
            placeOnTerrain(ch, -1.8f, -2.5f, 0.05f);
        }

        // 5. Prefabs: Torch Pillars (Stone + Point Light + GPU Fire Particles + 3D Campfire Audio)
        for (int i = 0; i < 4; ++i)
        {
            const f32 ang = kTwoPi * i / 4.0f + 0.78f;
            const f32 px = std::cos(ang) * 7.5f, pz = std::sin(ang) * 7.5f;
            const f32 py = terrainY(px, pz);
            (void)world::instantiatePrefab(m_scene, assets, m_builtinPrefabs.torchPillar, { px, py + 1.4f, pz });
        }

        // 6. Dynamic Physics Crates & Bouncy Sphere
        for (int i = 0; i < 3; ++i)
        {
            const f32 px = 5.5f + i * 0.25f, pz = -3.2f;
            const f32 py = terrainY(px, pz);
            (void)world::instantiatePrefab(m_scene, assets, m_builtinPrefabs.physicsCrate, { px, py + 1.2f + i * 1.15f, pz });
        }

        // 7. AcheronScript Orbiting Beacon + GPU Particle Fountain
        {
            const EntityId orb = createPrimitive("Scripted Beacon", assets.sphere, mat("Emissive Orange"));
            placeOnTerrain(orb, 0.0f, 0.0f, 3.8f);
            m_scene.transform(orb).scale = { 0.5f, 0.5f, 0.5f };
            auto& sc = m_scene.registry().emplace<ScriptComponent>(orb);
            sc.script.id = m_builtinScripts.orbit;
            sc.paramA = 3.2f;
            sc.paramB = 1.4f;
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(orb);
            pe.emissionRate      = 120.0f;
            pe.colorStart        = { 0.35f, 0.85f, 1.0f };
            pe.colorEnd          = { 0.95f, 0.25f, 0.95f };
            pe.emissiveIntensity = 10.0f;
            pe.curlNoiseStrength = 1.6f;
        }

        // 8. Primary Camera + Audio Listener + Streaming Source
        const EntityId cam = m_scene.createEntity("Main Camera");
        m_scene.registry().emplace<CameraComponent>(cam).primary = true;
        m_scene.registry().emplace<AudioListenerComponent>(cam);
        m_scene.registry().emplace<StreamingSourceComponent>(cam);
        const f32 camY = terrainY(-6.5f, -9.5f);
        m_scene.transform(cam).position = { -6.5f, camY + 4.4f, -9.5f };
        m_scene.transform(cam).rotation = Quat::fromEulerDegrees({ 14.0f, 32.0f, 0.0f });

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { -6.5f, camY + 4.4f, -9.5f };
        m_viewports[0].camera.yaw      = 0.56f;
        m_viewports[0].camera.pitch    = -0.22f;
        notify("Loaded Phase 3 World & Simulation Showcase");
    }

    // T24.1: 100 characters crossing a changing 1 km square, with moving boxes and swinging doors.
    void EditorApp::createNavDemoScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_navDoors.clear();
        m_navBoxes.clear();
        m_navBoxHome.clear();
        m_navTime = 0.0f;
        auto& assets = *m_assets;
        auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };

        const EntityId env = m_scene.createEntity("Environment");
        m_scene.registry().emplace<EnvironmentComponent>(env);
        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 45.0f, -30.0f, 0.0f });

        // 1 km of terrain, 32 m tiles over it.
        const EntityId terrain = m_scene.createEntity("Nav Terrain");
        TerrainComponent& tc = m_scene.registry().emplace<TerrainComponent>(terrain);
        tc.worldSize = 1000.0f;
        tc.maxHeight = 22.0f;
        tc.resolution = 257;
        tc.chunksPerSide = 8;
        tc.noiseFrequency = 0.004f;
        tc.seed = 21;
        world::updateSceneTerrains(m_scene, assets, *m_device);
        const auto groundY = [&](f32 x, f32 z) {
            f32 h = 0.0f;
            Vec3 n{ 0, 1, 0 };
            (void)sampleSceneTerrain(m_scene, x, z, h, n);
            return h;
        };

        // 100 characters: ten rows of ten crossing from the west to the east.
        EntityId firstWalker = ecs::kNullEntity;
        for (u32 i = 0; i < 100; ++i)
        {
            const f32 z = -225.0f + static_cast<f32>(i % 10) * 50.0f + static_cast<f32>(i / 10) * 2.5f;
            const f32 x = -430.0f + static_cast<f32>(i / 10) * 4.0f;
            const EntityId e = createPrimitive(std::format("Walker {}", i), assets.sphere, mat(i % 3 == 0 ? "Red Plastic" : "Blue Plastic"));
            if (i == 0) firstWalker = e;
            TransformComponent& tr = m_scene.transform(e);
            tr.position = { x, groundY(x, z) + 0.8f, z };
            tr.scale = { 0.7f, 1.6f, 0.7f };
            NavAgentComponent& a = m_scene.registry().emplace<NavAgentComponent>(e);
            a.speed = 3.0f + static_cast<f32>(i % 5) * 0.35f;
            a.goal = { 430.0, groundY(430.0f, z), z + static_cast<f32>(static_cast<i32>(i % 7) - 3) * 4.0 };
            a.state = NavAgentState::Moving;
        }

        // Six doors in short walls.
        for (u32 i = 0; i < 6; ++i)
        {
            const f32 dx = -250.0f + static_cast<f32>(i) * 100.0f;
            const f32 dz = -160.0f + static_cast<f32>(i % 3) * 160.0f;
            const f32 gy = groundY(dx, dz);
            for (i32 side = -1; side <= 1; side += 2)
            {
                const EntityId w = createPrimitive(std::format("Door Wall {}/{}", i, side), assets.cube, mat("Rough Stone"));
                m_scene.transform(w).position = { dx, gy + 1.5f, dz + static_cast<f32>(side) * 6.0f };
                m_scene.transform(w).scale = { 1.0f, 3.0f, 9.0f };
                ColliderComponent& wc = m_scene.registry().emplace<ColliderComponent>(w);
                wc.shape = ColliderShape::Box;
                wc.halfExtents = { 0.5f, 0.5f, 0.5f };
            }
            const EntityId door = createPrimitive(std::format("Nav Door {}", i), assets.cube, mat("Copper"));
            TransformComponent& dt = m_scene.transform(door);
            dt.position = { dx, gy, dz - 1.5f };
            dt.scale = { 0.4f, 3.0f, 3.0f };
            ColliderComponent& dc = m_scene.registry().emplace<ColliderComponent>(door);
            dc.shape = ColliderShape::Box;
            dc.halfExtents = { 0.5f, 0.5f, 0.5f };
            dc.offset = { 0.0f, 0.5f, 0.5f };
            m_scene.registry().emplace<RigidBodyComponent>(door).bodyType = RigidBodyType::Kinematic;
            m_navDoors.push_back(door);
        }

        // Boxes that move and stop: walked around while they move, part of the ground while they stand.
        for (u32 i = 0; i < 12; ++i)
        {
            const f32 bx = -320.0f + static_cast<f32>(i) * 55.0f;
            const f32 bz = -120.0f + static_cast<f32>(i % 4) * 80.0f;
            const f32 gy = groundY(bx, bz);
            const EntityId b = createPrimitive(std::format("Nav Box {}", i), assets.cube, mat("Gold"));
            TransformComponent& bt = m_scene.transform(b);
            bt.position = { bx, gy + 1.0f, bz };
            bt.scale = { 2.0f, 2.0f, 2.0f };
            ColliderComponent& bc = m_scene.registry().emplace<ColliderComponent>(b);
            bc.shape = ColliderShape::Box;
            bc.halfExtents = { 0.5f, 0.5f, 0.5f };
            m_scene.registry().emplace<RigidBodyComponent>(b).bodyType = RigidBodyType::Kinematic;
            m_navBoxes.push_back(b);
            m_navBoxHome.push_back(DVec3{ bx, gy + 1.0f, bz });
        }

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { -470.0f, 80.0f, 0.0f };
        m_viewports[0].camera.yaw = kHalfPi;
        m_viewports[0].camera.pitch = -0.3f;
        m_navigation.settings().streamRadius = 96.0f;
        m_navigation.settings().maxTiles = 2048;
        m_renderSettings.showNavigation = true;
        m_selected = firstWalker;  // its path is drawn with the mesh
        notify("Loaded the navigation demo: 100 characters crossing 1 km");
    }

    // T14.1: dusk campfire & smoke column between the low sun and the camera, plus a distant secondary plume.
    void EditorApp::createSmokeDemoScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.physicalSky      = true;
        ec.volumetricFog    = true;
        ec.volumetricClouds = true;
        ec.ambientIntensity = 0.45f;
        ec.skyLightIntensity = 0.90f;
        ec.heightFogDensity = 0.0085f;
        ec.heightFogFalloff = 0.07f;
        ec.heightFogBase    = 0.0f;
        ec.fogAnisotropy    = 0.55f;
        ec.volumetricRange  = 120.0f;
        ec.cloudCoverage    = 0.42f;

        // Dusk low sun behind-left of the smoke column: sunDir ~ (-0.23, +0.24, +0.94) so the smoke
        // sits between the sun and the default camera while casting a long soft shadow across the ground.
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Dusk Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 14.0f, 166.0f, 0.0f });
        {
            auto& l = m_scene.registry().get<LightComponent>(sun);
            l.color     = { 1.0f, 0.72f, 0.42f };
            l.intensity = 5.2f;
        }

        // Ground plane + stone monoliths/boulders for VSM shadows, local-light bounce, and scale reference.
        const EntityId ground = createPrimitive("Ground", assets.plane, mat("Rough Stone"));
        m_scene.transform(ground).position = { 0.0f, 0.0f, 0.0f };
        m_scene.transform(ground).scale    = { 80.0f, 1.0f, 80.0f };

        // Campfire stone ring + crossed logs at (0, 0, 0)
        const EntityId campRoot = m_scene.createEntity("Campfire");
        for (int i = 0; i < 8; ++i)
        {
            const f32 ang = kTwoPi * static_cast<f32>(i) / 8.0f;
            const EntityId rock = createPrimitive("Camp Stone", assets.sphere, mat("Rough Stone"), campRoot);
            m_scene.transform(rock).position = { std::cos(ang) * 0.72f, 0.14f, std::sin(ang) * 0.72f };
            m_scene.transform(rock).scale    = { 0.34f, 0.22f, 0.30f };
            m_scene.transform(rock).rotation = Quat::fromEulerDegrees({ 0.0f, ang * kRadToDeg, 0.0f });
        }
        for (int i = 0; i < 3; ++i)
        {
            const f32 ang = static_cast<f32>(i) * 60.0f + 15.0f;
            const EntityId log = createPrimitive("Camp Log", assets.cube, mat("Rough Stone"), campRoot);
            m_scene.transform(log).position = { 0.0f, 0.14f, 0.0f };
            m_scene.transform(log).scale    = { 1.15f, 0.14f, 0.16f };
            m_scene.transform(log).rotation = Quat::fromEulerDegrees({ 12.0f, ang, 8.0f });
        }

        // Nearby stone pillars to cast VSM shadows and receive campfire light + smoke shadow.
        {
            const EntityId p1 = createPrimitive("West Pillar", assets.cube, mat("Rough Stone"));
            m_scene.transform(p1).position = { -3.4f, 1.6f, 2.2f };
            m_scene.transform(p1).scale    = { 0.85f, 3.2f, 0.85f };
            const EntityId p2 = createPrimitive("East Cairn", assets.cube, mat("Rough Stone"));
            m_scene.transform(p2).position = { 3.6f, 1.1f, -1.6f };
            m_scene.transform(p2).scale    = { 1.1f, 2.2f, 0.9f };
            m_scene.transform(p2).rotation = Quat::fromEulerDegrees({ 0.0f, 24.0f, 0.0f });
        }

        // Campfire point light (casts local VSM shadow and illuminates the rising smoke column from below).
        {
            const EntityId fireLight = createLight(LightType::Point, campRoot);
            m_scene.name(fireLight) = "Campfire Light";
            m_scene.transform(fireLight).position = { 0.0f, 0.65f, 0.0f };
            auto& l = m_scene.registry().get<LightComponent>(fireLight);
            l.color       = { 1.0f, 0.42f, 0.10f };
            l.intensity   = 18.0f;
            l.range       = 14.0f;
            l.castShadows = true;
        }

        // Fire flames (additive, injects warm volumetric emission into froxel fog)
        {
            const EntityId flames = m_scene.createEntity("Campfire Flames", campRoot);
            m_scene.transform(flames).position = { 0.0f, 0.25f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(flames);
            pe.maxParticles      = 512;
            pe.emissionRate      = 100.0f;
            pe.lifetimeMin       = 0.45f;
            pe.lifetimeMax       = 0.90f;
            pe.speedMin          = 1.0f;
            pe.speedMax          = 2.1f;
            pe.spreadDegrees     = 20.0f;
            pe.gravity           = { 0.0f, 1.8f, 0.0f };
            pe.drag              = 0.35f;
            pe.curlNoiseStrength = 0.85f;
            pe.sizeStart         = 0.24f;
            pe.sizeEnd           = 0.05f;
            pe.colorStart        = { 1.0f, 0.72f, 0.22f };
            pe.colorEnd          = { 0.95f, 0.16f, 0.02f };
            pe.emissiveIntensity = 4.5f;
            pe.additive          = true;
            pe.shape             = EmitterShape::Cone;
            pe.shapeRadius       = 0.34f;
            pe.injectFog         = true;
            pe.fogDensity        = 0.85f;
            pe.prewarmSeconds    = 1.0f;
        }

        // Rising embers (additive)
        {
            const EntityId embers = m_scene.createEntity("Campfire Embers", campRoot);
            m_scene.transform(embers).position = { 0.0f, 0.40f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(embers);
            pe.maxParticles      = 256;
            pe.emissionRate      = 35.0f;
            pe.lifetimeMin       = 1.6f;
            pe.lifetimeMax       = 3.2f;
            pe.speedMin          = 1.8f;
            pe.speedMax          = 3.4f;
            pe.spreadDegrees     = 34.0f;
            pe.gravity           = { 0.2f, 0.4f, 0.05f };
            pe.drag              = 0.15f;
            pe.curlNoiseStrength = 2.1f;
            pe.sizeStart         = 0.035f;
            pe.sizeEnd           = 0.008f;
            pe.colorStart        = { 1.0f, 0.65f, 0.18f };
            pe.colorEnd          = { 0.95f, 0.20f, 0.02f };
            pe.emissiveIntensity = 12.0f;
            pe.additive          = true;
            pe.shape             = EmitterShape::Cone;
            pe.shapeRadius       = 0.32f;
            pe.injectFog         = true;
            pe.fogDensity        = 0.25f;
            pe.prewarmSeconds    = 2.5f;
        }

        // Hero Smoke Column (non-additive, lit by sun+VSM, campfire point light, DDGI, self-shadow + froxel fog)
        {
            const EntityId smoke = m_scene.createEntity("Smoke Column", campRoot);
            m_scene.transform(smoke).position = { 0.0f, 0.85f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(smoke);
            pe.maxParticles      = 1024;
            pe.emissionRate      = 68.0f;
            pe.lifetimeMin       = 4.4f;
            pe.lifetimeMax       = 6.0f;
            pe.speedMin          = 1.35f;
            pe.speedMax          = 1.95f;
            pe.spreadDegrees     = 14.0f;
            pe.gravity           = { 0.22f, 0.26f, 0.05f };
            pe.drag              = 0.14f;
            pe.curlNoiseStrength = 0.90f;
            pe.sizeStart         = 0.44f;
            pe.sizeEnd           = 1.70f;
            pe.colorStart        = { 0.28f, 0.26f, 0.26f };
            pe.colorEnd          = { 0.44f, 0.45f, 0.48f };
            pe.emissiveIntensity = 1.0f;
            pe.additive          = false;
            pe.shape             = EmitterShape::Cone;
            pe.shapeRadius       = 0.34f;
            pe.lit               = true;
            pe.phaseG            = 0.62f;
            pe.selfShadow        = 1.55f;
            pe.opacity           = 0.78f;
            pe.injectFog         = true;
            pe.fogDensity        = 1.60f;
            pe.prewarmSeconds    = 5.5f;
        }

        // Distant secondary campfire & fine smoke plume (~30 m out: exercises sub-froxel volumetric regime)
        {
            const EntityId farCamp = m_scene.createEntity("Distant Signal Fire");
            m_scene.transform(farCamp).position = { 9.0f, 0.35f, 26.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(farCamp);
            pe.maxParticles      = 512;
            pe.emissionRate      = 55.0f;
            pe.lifetimeMin       = 3.8f;
            pe.lifetimeMax       = 5.2f;
            pe.speedMin          = 1.25f;
            pe.speedMax          = 1.85f;
            pe.spreadDegrees     = 12.0f;
            pe.gravity           = { 0.18f, 0.24f, 0.0f };
            pe.drag              = 0.18f;
            pe.curlNoiseStrength = 0.7f;
            pe.sizeStart         = 0.22f;
            pe.sizeEnd           = 0.50f;
            pe.colorStart        = { 0.38f, 0.36f, 0.35f };
            pe.colorEnd          = { 0.55f, 0.57f, 0.60f };
            pe.emissiveIntensity = 1.0f;
            pe.additive          = false;
            pe.shape             = EmitterShape::Cone;
            pe.shapeRadius       = 0.25f;
            pe.lit               = true;
            pe.phaseG            = 0.58f;
            pe.selfShadow        = 1.10f;
            pe.opacity           = 0.80f;
            pe.injectFog         = true;
            pe.fogDensity        = 1.80f;
            pe.prewarmSeconds    = 4.8f;
        }

        const EntityId cam = m_scene.createEntity("Main Camera");
        m_scene.registry().emplace<CameraComponent>(cam).primary = true;
        m_scene.transform(cam).position = { 0.0f, 3.2f, -9.2f };
        m_scene.transform(cam).rotation = Quat::fromEulerDegrees({ -6.0f, 0.0f, 0.0f });

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { 0.0f, 3.2f, -9.2f };
        m_viewports[0].camera.yaw      = 0.0f;
        m_viewports[0].camera.pitch    = 0.10f;
        notify("Loaded Dusk Campfire & Smoke Demo (T14.1)");
    }

    // T14.2: looping deterministic "Magic Attack" demo combining all 7 particle features:
    //   1. Two-point sword-edge ribbon with sub-frame Hermite + SLERP arc interpolation & arc-length UVs
    //   2. Sparks with particle trails, GPU depth-buffer collisions bouncing off floor & pillars, and
    //      GPU top-N clustered particle lights illuminating the ground, pillars and smoke
    //   3. OnCollision GPU append-buffer events spawning warm secondary bounce embers
    //   4. 8x8 billowing smoke puff flipbook with motion-vector frame blending, 3D curl noise & vortex swirl,
    //      lit from inside by the impact flash and bouncing spark lights + T14.1 froxel fog coupling
    //   5. GPU-indirect spinning arcane crystal/stone mesh shards bouncing off the ground
    void EditorApp::createMagicDemoScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_magicDemoActive = false;
        m_magicTime = 0.0f;
        m_magicCycle = 0;
        m_magicImpactFired = false;

        auto& assets = *m_assets;
        auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.physicalSky       = true;
        ec.volumetricFog     = true;
        ec.volumetricClouds  = true;
        ec.ambientIntensity  = 0.28f;
        ec.skyLightIntensity = 0.55f;
        ec.heightFogDensity  = 0.011f;
        ec.heightFogFalloff  = 0.08f;
        ec.heightFogBase     = 0.0f;
        ec.fogAnisotropy     = 0.58f;
        ec.volumetricRange   = 90.0f;
        ec.cloudCoverage     = 0.35f;

        // Low twilight rim sun so the arcane slash, bouncing spark lights, and internally lit smoke pop dramatically.
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Twilight Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 11.0f, 152.0f, 0.0f });
        {
            auto& l = m_scene.registry().get<LightComponent>(sun);
            l.color     = { 0.88f, 0.62f, 0.48f };
            l.intensity = 2.6f;
        }

        // Stone arena floor + surrounding monolith pillars for bouncing sparks, light illumination & scale reference.
        const EntityId ground = createPrimitive("Arena Floor", assets.plane, mat("Rough Stone"));
        m_scene.transform(ground).position = { 0.0f, 0.0f, 0.0f };
        m_scene.transform(ground).scale    = { 60.0f, 1.0f, 60.0f };

        const Vec3 pillarPos[4] = {
            { -3.2f, 1.7f,  1.8f },
            {  3.1f, 1.9f,  1.5f },
            { -2.6f, 1.3f, -2.1f },
            {  2.8f, 1.4f, -1.9f },
        };
        for (int i = 0; i < 4; ++i)
        {
            const EntityId p = createPrimitive(std::format("Arena Pillar {}", i + 1), assets.cube, mat("Rough Stone"));
            m_scene.transform(p).position = pillarPos[i];
            m_scene.transform(p).scale    = { 0.85f, pillarPos[i].y * 2.0f, 0.85f };
            m_scene.transform(p).rotation = Quat::fromEulerDegrees({ 0.0f, 18.0f * static_cast<f32>(i), 0.0f });
        }

        // Low stone impact dais at (0, 0, 0)
        const EntityId dais = createPrimitive("Impact Dais", assets.cube, mat("Rough Stone"));
        m_scene.transform(dais).position = { 0.0f, 0.08f, 0.0f };
        m_scene.transform(dais).scale    = { 3.2f, 0.16f, 3.2f };

        // Animated Arcane Greatsword (visible blade + guard + ribbon edge emitter)
        m_magicSword = m_scene.createEntity("Arcane Greatsword");
        {
            const EntityId blade = createPrimitive("Sword Blade", assets.cube, mat("Chrome"), m_magicSword);
            m_scene.transform(blade).position = { 0.0f, 1.05f, 0.0f };
            m_scene.transform(blade).scale    = { 0.09f, 1.75f, 0.03f };
            const EntityId guard = createPrimitive("Sword Crossguard", assets.cube, mat("Gold"), m_magicSword);
            m_scene.transform(guard).position = { 0.0f, 0.16f, 0.0f };
            m_scene.transform(guard).scale    = { 0.42f, 0.06f, 0.08f };
            const EntityId hilt = createPrimitive("Sword Hilt", assets.cube, mat("Rough Stone"), m_magicSword);
            m_scene.transform(hilt).position = { 0.0f, -0.10f, 0.0f };
            m_scene.transform(hilt).scale    = { 0.05f, 0.42f, 0.05f };

            // 1. Two-point sword-edge arcane slash ribbon
            m_magicRibbon = m_scene.createEntity("Slash Ribbon", m_magicSword);
            m_scene.transform(m_magicRibbon).position = { 0.0f, 0.22f, 0.0f };
            auto& pr = m_scene.registry().emplace<ParticleEmitterComponent>(m_magicRibbon);
            pr.ribbonMode          = ParticleRibbonMode::EmitterStrip;
            pr.ribbonBladeLength   = 1.68f;
            pr.ribbonUvScale       = 0.85f;
            pr.ribbonSegmentLength = 0.045f;
            pr.lifetimeMin         = 0.42f;
            pr.lifetimeMax         = 0.48f;
            pr.colorStart          = { 0.10f, 0.72f, 1.00f };
            pr.colorEnd            = { 0.48f, 0.06f, 0.95f };
            pr.emissiveIntensity   = 2.6f;
            pr.additive            = true;
            pr.opacity             = 0.92f;
            pr.injectFog           = true;
            pr.fogDensity          = 0.55f;
            pr.playing             = true;
        }

        // 2. Secondary Bounce Embers (event target spawned on spark ground collisions)
        {
            const EntityId embers = m_scene.createEntity("Bounce Embers");
            m_scene.transform(embers).position = { 0.0f, 0.2f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(embers);
            pe.maxParticles        = 1024;
            pe.emissionRate        = 0.0f;  // spawned purely by GPU OnCollision events!
            pe.lifetimeMin         = 0.35f;
            pe.lifetimeMax         = 0.85f;
            pe.speedMin            = 1.2f;
            pe.speedMax            = 3.4f;
            pe.spreadDegrees       = 75.0f;
            pe.gravity             = { 0.0f, -8.5f, 0.0f };
            pe.drag                = 0.35f;
            pe.curlNoiseStrength   = 0.8f;
            pe.sizeStart           = 0.042f;
            pe.sizeEnd             = 0.008f;
            pe.colorStart          = { 1.00f, 0.68f, 0.16f };
            pe.colorEnd            = { 1.00f, 0.18f, 0.02f };
            pe.emissiveIntensity   = 6.5f;
            pe.additive            = true;
            pe.shape               = EmitterShape::Point;
            pe.injectFog           = false;
            pe.collisionEnabled    = true;
            pe.collisionBounce     = 0.42f;
            pe.collisionFriction   = 0.30f;
            pe.collisionKillChance = 0.25f;
            pe.collisionThickness  = 0.30f;
        }

        // 3. Impact Sparks: particle trails + GPU depth collisions + GPU clustered particle lights + OnCollision events
        {
            m_magicSparks = m_scene.createEntity("Impact Sparks");
            m_scene.transform(m_magicSparks).position = { 0.0f, 0.32f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(m_magicSparks);
            pe.maxParticles         = 512;
            pe.emissionRate         = 10.0f;  // subtle ambient crackle between bursts
            pe.lifetimeMin          = 1.05f;
            pe.lifetimeMax          = 1.95f;
            pe.speedMin             = 3.8f;
            pe.speedMax             = 8.5f;
            pe.spreadDegrees        = 72.0f;
            pe.gravity              = { 0.0f, -11.5f, 0.0f };
            pe.drag                 = 0.22f;
            pe.curlNoiseStrength    = 0.9f;
            pe.curlFrequency        = 0.65f;
            pe.sizeStart            = 0.026f;
            pe.sizeEnd              = 0.005f;
            pe.colorStart           = { 0.32f, 0.84f, 1.00f };
            pe.colorEnd             = { 1.00f, 0.36f, 0.05f };
            pe.emissiveIntensity    = 5.0f;
            pe.additive             = true;
            pe.shape                = EmitterShape::Sphere;
            pe.shapeRadius          = 0.28f;
            pe.injectFog            = true;
            pe.fogDensity           = 0.35f;
            pe.ribbonMode           = ParticleRibbonMode::ParticleTrail;
            pe.ribbonUvScale        = 1.4f;
            pe.collisionEnabled     = true;
            pe.collisionBounce      = 0.62f;
            pe.collisionFriction    = 0.16f;
            pe.collisionKillChance  = 0.06f;
            pe.collisionThickness   = 0.40f;
            pe.emitLights           = true;
            pe.lightRange           = 6.4f;
            pe.lightIntensity       = 0.03f;
            pe.eventTrigger         = ParticleEventTrigger::OnCollision;
            pe.eventTargetEntity    = "Bounce Embers";
            pe.eventSpawnCount      = 2;
            pe.eventInheritVelocity = 0.25f;
        }

        // 4. Arcane Impact Flash (intense GPU particle light burst lighting the smoke from inside + froxel glow)
        {
            m_magicFlash = m_scene.createEntity("Arcane Impact Flash");
            m_scene.transform(m_magicFlash).position = { 0.0f, 0.72f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(m_magicFlash);
            pe.maxParticles      = 64;
            pe.emissionRate      = 0.0f;
            pe.lifetimeMin       = 0.55f;
            pe.lifetimeMax       = 1.05f;
            pe.speedMin          = 0.35f;
            pe.speedMax          = 1.15f;
            pe.spreadDegrees     = 140.0f;
            pe.gravity           = { 0.0f, 0.45f, 0.0f };
            pe.drag              = 1.6f;
            pe.curlNoiseStrength = 0.4f;
            pe.sizeStart         = 0.48f;
            pe.sizeEnd           = 0.12f;
            pe.colorStart        = { 0.25f, 0.82f, 1.00f };
            pe.colorEnd          = { 0.52f, 0.16f, 1.00f };
            pe.emissiveIntensity = 5.5f;
            pe.additive          = true;
            pe.shape             = EmitterShape::Sphere;
            pe.shapeRadius       = 0.25f;
            pe.injectFog         = true;
            pe.fogDensity        = 1.35f;
            pe.emitLights        = true;
            pe.lightRange        = 12.0f;
            pe.lightIntensity    = 0.10f;
        }

        // 5. Flipbook Smoke Burst (8x8 billowing smoke + motion vectors + 3D curl + vortex swirl + T14.1 lighting & fog)
        {
            m_magicSmoke = m_scene.createEntity("Arcane Smoke Burst");
            m_scene.transform(m_magicSmoke).position = { 0.0f, 0.35f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(m_magicSmoke);
            pe.maxParticles        = 384;
            pe.emissionRate        = 10.0f;  // light lingering wisps between strikes
            pe.lifetimeMin         = 1.55f;
            pe.lifetimeMax         = 2.45f;
            pe.speedMin            = 1.6f;
            pe.speedMax            = 3.8f;
            pe.spreadDegrees       = 82.0f;
            pe.gravity             = { 0.0f, 0.85f, 0.0f };
            pe.drag                = 1.05f;
            pe.curlNoiseStrength   = 1.65f;
            pe.curlFrequency       = 0.55f;
            pe.vortexStrength      = 7.5f;
            pe.vortexPull          = 1.6f;
            pe.vortexAxis          = { 0.0f, 1.0f, 0.0f };
            pe.vortexRadius        = 3.2f;
            pe.vortexFalloff       = 1.4f;
            pe.sizeStart           = 0.48f;
            pe.sizeEnd             = 1.45f;
            pe.colorStart          = { 0.72f, 0.76f, 0.84f };
            pe.colorEnd            = { 0.50f, 0.52f, 0.58f };
            pe.emissiveIntensity   = 1.0f;
            pe.additive            = false;
            pe.shape               = EmitterShape::Cone;
            pe.shapeRadius         = 0.45f;
            pe.lit                 = true;
            pe.phaseG              = 0.52f;
            pe.selfShadow          = 0.65f;
            pe.opacity             = 0.88f;
            pe.injectFog           = true;
            pe.fogDensity          = 1.35f;
            pe.flipbookCols        = 8;
            pe.flipbookRows        = 8;
            pe.flipbookFps         = 0.0f;   // full 64-frame puff evolution over particle lifetime
            pe.flipbookMotionScale = 0.45f;
        }

        // 6. Spinning Arcane Crystal / Stone Debris Mesh Particles (GPU ExecuteIndirect + collisions + 3D spin)
        {
            m_magicShards = m_scene.createEntity("Arcane Debris Shards");
            m_scene.transform(m_magicShards).position = { 0.0f, 0.35f, 0.0f };
            auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(m_magicShards);
            pe.maxParticles        = 128;
            pe.emissionRate        = 0.0f;
            pe.lifetimeMin         = 1.4f;
            pe.lifetimeMax         = 2.3f;
            pe.speedMin            = 2.8f;
            pe.speedMax            = 6.4f;
            pe.spreadDegrees       = 68.0f;
            pe.gravity             = { 0.0f, -12.0f, 0.0f };
            pe.drag                = 0.12f;
            pe.curlNoiseStrength   = 0.15f;
            pe.sizeStart           = 0.17f;
            pe.sizeEnd             = 0.06f;
            pe.colorStart          = { 0.65f, 0.88f, 1.00f };
            pe.colorEnd            = { 0.55f, 0.58f, 0.65f };
            pe.emissiveIntensity   = 1.0f;
            pe.additive            = false;
            pe.lit                 = true;
            pe.opacity             = 1.0f;
            pe.injectFog           = false;
            pe.shape               = EmitterShape::Sphere;
            pe.shapeRadius         = 0.32f;
            pe.mesh                = reflect::AssetRef{ assets.cube };
            pe.material            = reflect::AssetRef{ mat("Rough Stone") };
            pe.spinSpeed           = 9.5f;
            pe.collisionEnabled    = true;
            pe.collisionBounce     = 0.48f;
            pe.collisionFriction   = 0.32f;
            pe.collisionThickness  = 0.45f;
        }

        const EntityId cam = m_scene.createEntity("Main Camera");
        m_scene.registry().emplace<CameraComponent>(cam).primary = true;
        m_scene.transform(cam).position = { -0.35f, 2.75f, -8.5f };
        m_scene.transform(cam).rotation = Quat::fromEulerDegrees({ -12.0f, 3.0f, 0.0f });

        m_magicDemoActive = true;
        updateMagicDemo(0.0f);
        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { -0.35, 2.55, -6.2 };
        m_viewports[0].camera.yaw      = 0.05f;
        m_viewports[0].camera.pitch    = -0.22f;
        notify("Loaded Magic Attack Demo (T14.2)");
    }

    void EditorApp::updateMagicDemo(f32 dt)
    {
        if (!m_magicDemoActive || !m_scene.registry().has<TransformComponent>(m_magicSword))
        {
            m_magicDemoActive = false;
            return;
        }

        constexpr f32 kCycleLen = 3.0f;
        m_magicTime += (std::max)(dt, 0.0f);
        const u32 cycle = static_cast<u32>(m_magicTime / kCycleLen);
        if (cycle != m_magicCycle)
        {
            m_magicCycle = cycle;
            m_magicImpactFired = false;
        }
        const f32 t = m_magicTime - static_cast<f32>(cycle) * kCycleLen;

        // Smooth 220-degree diagonal arcane greatsword cleave (t in [0.0, 0.72]) -> ground impact at t = 0.72 -> recover
        f32 swingAngle = -1.95f;
        f32 tiltAngle  = -0.45f;
        Vec3 hiltPos{ -1.25f, 1.95f, -0.35f };
        bool ribbonActive = true;

        if (t < 0.72f)
        {
            const f32 u = t / 0.72f;
            // Ease-in-out cubic acceleration into heavy cleave impact
            const f32 s = u * u * (3.0f - 2.0f * u);
            swingAngle = -1.95f + s * 3.85f;
            tiltAngle  = -0.55f + s * 1.35f;
            const f32 arcR = 1.25f;
            hiltPos = {
                std::sin(swingAngle * 0.65f) * arcR * 0.85f,
                1.90f - s * 1.48f + std::sin(u * kPi) * 0.45f,
                -0.45f * std::cos(swingAngle * 0.65f) + 0.15f
            };
            ribbonActive = true;
        }
        else if (t < 1.20f)
        {
            // Follow-through right after ground strike
            const f32 u = (t - 0.72f) / 0.48f;
            const f32 s = 1.0f - (1.0f - u) * (1.0f - u);
            swingAngle = 1.90f + s * 0.25f;
            tiltAngle  = 0.80f + s * 0.12f;
            hiltPos = { 0.85f + s * 0.15f, 0.42f + s * 0.08f, -0.10f };
            ribbonActive = (t < 0.86f);
        }
        else
        {
            // Smooth windup return to start pose (ribbon stays paused during reset so tail fades out cleanly)
            const f32 u = std::clamp((t - 1.20f) / (kCycleLen - 1.20f), 0.0f, 1.0f);
            const f32 s = u * u * (3.0f - 2.0f * u);
            swingAngle = 2.15f * (1.0f - s) - 1.95f * s;
            tiltAngle  = 0.92f * (1.0f - s) - 0.55f * s;
            hiltPos = {
                1.00f * (1.0f - s) - 1.25f * s,
                0.50f * (1.0f - s) + 1.95f * s + std::sin(u * kPi) * 0.35f,
                -0.10f * (1.0f - s) - 0.35f * s
            };
            ribbonActive = false;
        }

        auto& st = m_scene.transform(m_magicSword);
        st.position = hiltPos;
        st.rotation = Quat::fromEulerDegrees({ tiltAngle * kRadToDeg, swingAngle * kRadToDeg * 0.55f, -swingAngle * kRadToDeg * 0.65f });

        if (m_scene.registry().has<ParticleEmitterComponent>(m_magicRibbon))
            m_scene.registry().get<ParticleEmitterComponent>(m_magicRibbon).playing = ribbonActive;

        // Trigger synchronized impact burst (sparks + flash + flipbook vortex smoke + spinning mesh shards) at t >= 0.72
        if (!m_magicImpactFired && t >= 0.72f)
        {
            m_magicImpactFired = true;
            if (m_scene.registry().has<ParticleEmitterComponent>(m_magicSparks))
                m_scene.registry().get<ParticleEmitterComponent>(m_magicSparks).pendingBurst += 220;
            if (m_scene.registry().has<ParticleEmitterComponent>(m_magicFlash))
                m_scene.registry().get<ParticleEmitterComponent>(m_magicFlash).pendingBurst += 18;
            if (m_scene.registry().has<ParticleEmitterComponent>(m_magicSmoke))
                m_scene.registry().get<ParticleEmitterComponent>(m_magicSmoke).pendingBurst += 88;
            if (m_scene.registry().has<ParticleEmitterComponent>(m_magicShards))
                m_scene.registry().get<ParticleEmitterComponent>(m_magicShards).pendingBurst += 36;
        }
    }

    void EditorApp::createCombatDemoScene()
    {
        m_magicDemoActive = false;
        m_selected = ecs::kNullEntity;
        m_combatDemo.load(m_scene, *m_assets, m_renderSettings.combatVfx);
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_combatDof = {};
        if (m_options.camera.empty())
        {
            m_combatDemo.preAnimUpdate(m_scene, *m_assets, 0.0f, m_renderSettings.combatVfx, true,
                                       m_viewports[0].camera, m_combatDof, m_viewports[0].cameraCut);
        }
        notify("Loaded Combat VFX Demo (T16.3)");
    }

    void EditorApp::createMaterialLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.ambientIntensity = 0.65f;
        ec.fogDensity       = 0.0f;
        ec.volumetricFog    = false;
        ec.volumetricClouds = false;
        ec.cirrusCoverage   = 0.0f;

        // Sun positioned front-right-high so every sphere shows specular highlight, terminator and sky fill.
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 40.0f, -34.0f, 0.0f });
        {
            auto& l = m_scene.registry().get<LightComponent>(sun);
            l.color     = { 1.0f, 0.96f, 0.90f };
            l.intensity = 4.0f;
        }

        // Neutral dark studio ground plane
        content::MaterialAsset floorMat{};
        floorMat.name      = "MaterialLab Floor";
        floorMat.baseColor = { 0.16f, 0.16f, 0.17f };
        floorMat.roughness = 0.85f;
        floorMat.metallic  = 0.0f;
        const u64 floorId  = assets.addMaterial("generated://material-lab/floor", floorMat);
        const EntityId ground = createPrimitive("Studio Floor", assets.plane, floorId);
        m_scene.transform(ground).scale = { 80.0f, 1.0f, 80.0f };

        const EntityId grid = m_scene.createEntity("Material Lab Grid");
        constexpr int kCols = 7;
        constexpr f32 kDx = 1.65f;
        constexpr f32 kDy = 1.65f;
        constexpr f32 kBaseY = 1.05f;
        constexpr f32 kScale = 1.28f;

        auto spawnSphere = [&](const std::string& label, const std::string& path, const content::MaterialAsset& ma, int row, int col) {
            const u64 mid = assets.addMaterial(path, ma);
            const EntityId e = createPrimitive(label, assets.sphere, mid, grid);
            TransformComponent& tr = m_scene.transform(e);
            tr.position = { (col - (kCols - 1) * 0.5f) * kDx, kBaseY + row * kDy, 0.0f };
            tr.scale    = { kScale, kScale, kScale };
        };

        // Row 0: Standard — gold roughness sweep (0.05 -> 0.95)
        for (int c = 0; c < kCols; ++c)
        {
            const f32 t = static_cast<f32>(c) / (kCols - 1);
            content::MaterialAsset m{};
            m.name         = std::format("Standard_Rough_{}", c);
            m.shadingModel = content::ShadingModel::Standard;
            m.baseColor    = { 0.95f, 0.76f, 0.34f };
            m.metallic     = 1.0f;
            m.roughness    = 0.05f + t * 0.90f;
            spawnSphere(m.name, std::format("generated://material-lab/std_{}", c), m, 0, c);
        }

        // Row 1: ClearCoat — matte crimson base; cols 0..3 sweep weight 0..1 (r=0.06), cols 4..6 sweep coat roughness
        const f32 coatWeights[kCols] = { 0.0f, 0.33f, 0.67f, 1.0f, 1.0f, 1.0f, 1.0f };
        const f32 coatRoughs[kCols]  = { 0.06f, 0.06f, 0.06f, 0.06f, 0.16f, 0.38f, 0.72f };
        for (int c = 0; c < kCols; ++c)
        {
            content::MaterialAsset m{};
            m.name               = std::format("ClearCoat_{}", c);
            m.shadingModel       = content::ShadingModel::ClearCoat;
            m.baseColor          = { 0.62f, 0.04f, 0.05f };
            m.metallic           = 0.0f;
            m.roughness          = 0.72f;
            m.clearCoat          = coatWeights[c];
            m.clearCoatRoughness = coatRoughs[c];
            spawnSphere(m.name, std::format("generated://material-lab/coat_{}", c), m, 1, c);
        }

        // Row 2: Cloth (Charlie sheen) — deep velvet sweeping sheenRoughness 0.08 -> 1.0
        for (int c = 0; c < kCols; ++c)
        {
            const f32 t = static_cast<f32>(c) / (kCols - 1);
            content::MaterialAsset m{};
            m.name           = std::format("Cloth_Sheen_{}", c);
            m.shadingModel   = content::ShadingModel::Cloth;
            m.baseColor      = { 0.10f, 0.04f, 0.28f };
            m.metallic       = 0.0f;
            m.roughness      = 0.90f;
            m.sheenColor     = { 0.95f, 0.85f, 1.0f };
            m.sheenRoughness = 0.08f + t * 0.92f;
            spawnSphere(m.name, std::format("generated://material-lab/cloth_{}", c), m, 2, c);
        }

        // Row 3: Anisotropic GGX — brushed titanium sweeping anisotropy -0.9 -> +0.9
        for (int c = 0; c < kCols; ++c)
        {
            const f32 t = static_cast<f32>(c) / (kCols - 1);
            content::MaterialAsset m{};
            m.name               = std::format("Anisotropic_{}", c);
            m.shadingModel       = content::ShadingModel::Anisotropic;
            m.baseColor          = { 0.86f, 0.84f, 0.80f };
            m.metallic           = 1.0f;
            m.roughness          = 0.34f;
            m.anisotropy         = -0.90f + t * 1.80f;
            m.anisotropyRotation = 0.0f;
            spawnSphere(m.name, std::format("generated://material-lab/aniso_{}", c), m, 3, c);
        }

        // Row 4: Subsurface — alabaster/wax sweeping subsurfaceRadius 0.0 -> 1.0
        for (int c = 0; c < kCols; ++c)
        {
            const f32 t = static_cast<f32>(c) / (kCols - 1);
            content::MaterialAsset m{};
            m.name             = std::format("Subsurface_{}", c);
            m.shadingModel     = content::ShadingModel::Subsurface;
            m.baseColor        = { 0.86f, 0.72f, 0.60f };
            m.metallic         = 0.0f;
            m.roughness        = 0.42f;
            m.subsurfaceColor  = { 0.95f, 0.18f, 0.08f };
            m.subsurfaceRadius = t;
            spawnSphere(m.name, std::format("generated://material-lab/sss_{}", c), m, 4, c);
        }

        // Row 5: TwoSidedFoliage — leaf green sweeping transmission (subsurfaceRadius) 0.0 -> 1.0
        for (int c = 0; c < kCols; ++c)
        {
            const f32 t = static_cast<f32>(c) / (kCols - 1);
            content::MaterialAsset m{};
            m.name             = std::format("Foliage_Trans_{}", c);
            m.shadingModel     = content::ShadingModel::TwoSidedFoliage;
            m.baseColor        = { 0.16f, 0.46f, 0.10f };
            m.metallic         = 0.0f;
            m.roughness        = 0.52f;
            m.subsurfaceColor  = { 0.72f, 0.95f, 0.16f };
            m.subsurfaceRadius = t;
            spawnSphere(m.name, std::format("generated://material-lab/foliage_{}", c), m, 5, c);
        }

        // Backlight point lights behind the foliage row to demonstrate backlit transmission
        const EntityId backlights = m_scene.createEntity("Foliage Backlights");
        for (int i = 0; i < 3; ++i)
        {
            const EntityId bl = createLight(LightType::Point, backlights);
            m_scene.name(bl) = std::format("Backlight {}", i + 1);
            m_scene.transform(bl).position = { (i - 1) * 3.6f, kBaseY + 5 * kDy + 0.3f, 2.2f };
            auto& l = m_scene.registry().get<LightComponent>(bl);
            l.color     = { 1.0f, 0.95f, 0.80f };
            l.intensity = 90.0f;
            l.range     = 10.0f;
        }

        const EntityId cam = m_scene.createEntity("Main Camera");
        m_scene.registry().emplace<CameraComponent>(cam).primary = true;
        m_scene.transform(cam).position = { 0.0f, 5.2f, -11.8f };

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { 0.0f, 5.2f, -11.8f };
        m_viewports[0].camera.yaw      = 0.0f;
        m_viewports[0].camera.pitch    = 0.0f;
        notify("Loaded Phase 8 Material Lab (6 shading models x 7 parameter sweeps)");
    }

    // T9.6 test scene: colour bleeding within a few metres. A sunlit white floor between a red and a green
    // wall, a turning white block (moving receiver and occluder), a thin blade and a white sphere.
    void EditorApp::createGiRoomScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 50.0f, -50.0f, 0.0f });

        auto material = [&](const char* name, const Vec3& color) {
            content::MaterialAsset m{};
            m.name      = name;
            m.baseColor = color;
            m.roughness = 0.9f;
            return assets.addMaterial(std::string("generated://gi-room/") + name, m);
        };
        const u64 white = material("White", { 0.8f, 0.8f, 0.8f }), red = material("Red", { 0.75f, 0.05f, 0.04f }), green = material("Green", { 0.08f, 0.55f, 0.08f });
        auto box = [&](const char* name, u64 mat, const Vec3& pos, const Vec3& scale) {
            const EntityId e = createPrimitive(name, assets.cube, mat);
            m_scene.transform(e).position = pos;
            m_scene.transform(e).scale    = scale;
            return e;
        };
        m_scene.transform(createPrimitive("Floor", assets.plane, white)).scale = { 60.0f, 1.0f, 60.0f };
        box("Red Wall", red, { -3.0f, 1.5f, 6.0f }, { 0.3f, 3.0f, 6.0f });
        box("Green Wall", green, { 3.0f, 1.5f, 6.0f }, { 0.3f, 3.0f, 6.0f });
        box("Back Wall", white, { 0.0f, 1.5f, 9.15f }, { 6.3f, 3.0f, 0.3f });
        box("Blade", white, { -1.9f, 0.5f, 4.2f }, { 0.03f, 1.0f, 0.8f });
        const EntityId block = box("Turning Block", white, { 0.6f, 0.6f, 6.6f }, { 1.2f, 1.2f, 1.2f });
        m_scene.registry().emplace<RotatorComponent>(block).degreesPerSecond = 40.0f;
        m_scene.transform(createPrimitive("Sphere", assets.sphere, white)).position = { -1.4f, 0.5f, 6.2f };
    }

    // T9.8: a street with puddles (roughness map), metal balls from mirror to rough, a standing mirror, a sign and a turning block.
    void EditorApp::createReflectionLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 38.0f, -50.0f, 0.0f });

        auto material = [&](const std::string& name, const Vec3& color, f32 roughness, f32 metallic = 0.0f, const Vec3& emissive = {}, f32 intensity = 0.0f) {
            content::MaterialAsset m{};
            m.name              = name;
            m.baseColor         = color;
            m.roughness         = roughness;
            m.metallic          = metallic;
            m.emissive          = emissive;
            m.emissiveIntensity = intensity;
            return assets.addMaterial("generated://reflection-lab/" + name, m);
        };
        auto place = [&](const std::string& name, u64 mesh, u64 mat, const Vec3& pos, const Vec3& scale) {
            const EntityId e = createPrimitive(name, mesh, mat);
            m_scene.transform(e).position = pos;
            m_scene.transform(e).scale    = scale;
            return e;
        };

        // Tiling value noise -> puddles: G = roughness (0.02 wet .. 0.7 dry), albedo darker where wet.
        constexpr u32 kN = 256;
        std::vector<u8> rough(kN * kN * 4), albedo(kN * kN * 4);
        auto lattice = [](u32 x, u32 y, u32 period, u32 seed) {
            u32 h = (x % period) * 374761393u + (y % period) * 668265263u + seed * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
        };
        auto noise = [&](u32 px, u32 py, u32 period, u32 seed) {
            const f32 fx = static_cast<f32>(px * period) / kN, fy = static_cast<f32>(py * period) / kN;
            const u32 x = static_cast<u32>(fx), y = static_cast<u32>(fy);
            f32 u = fx - static_cast<f32>(x), v = fy - static_cast<f32>(y);
            u = u * u * (3.0f - 2.0f * u);
            v = v * v * (3.0f - 2.0f * v);
            const f32 a = lattice(x, y, period, seed) * (1 - u) + lattice(x + 1, y, period, seed) * u;
            const f32 b = lattice(x, y + 1, period, seed) * (1 - u) + lattice(x + 1, y + 1, period, seed) * u;
            return a * (1 - v) + b * v;
        };
        for (u32 y = 0; y < kN; ++y)
            for (u32 x = 0; x < kN; ++x)
            {
                const f32 n    = noise(x, y, 5, 1) * 0.6f + noise(x, y, 11, 2) * 0.28f + noise(x, y, 40, 3) * 0.12f;
                const f32 wet  = std::clamp((0.52f - n) * 9.0f, 0.0f, 1.0f);
                const f32 fine = noise(x, y, 120, 4);
                const usize i  = (usize{ y } * kN + x) * 4;
                const f32 r = (0.55f + 0.15f * fine) * (1.0f - wet) + 0.02f * wet;
                const u8 c  = static_cast<u8>((0.42f + 0.12f * fine) * (1.0f - 0.45f * wet) * 255.0f);
                rough[i] = 255; rough[i + 1] = static_cast<u8>(r * 255.0f + 0.5f); rough[i + 2] = 0; rough[i + 3] = 255;
                albedo[i] = c; albedo[i + 1] = c; albedo[i + 2] = static_cast<u8>(c + 4); albedo[i + 3] = 255;
            }
        content::MaterialAsset street{};
        street.name      = "Wet Street";
        street.roughness = 1.0f;
        street.uvScale   = 6.0f;
        street.baseColorTexture.id         = assets.addTexture("generated://reflection-lab/street_albedo", "StreetAlbedo", albedo.data(), kN, kN, true);
        street.metallicRoughnessTexture.id = assets.addTexture("generated://reflection-lab/street_roughness", "StreetRoughness", rough.data(), kN, kN, false);
        const u64 streetId = assets.addMaterial("generated://reflection-lab/street", street);
        m_scene.transform(createPrimitive("Street", assets.plane, streetId)).scale = { 60.0f, 1.0f, 60.0f };

        const u64 ball = assets.addMesh("generated://reflection-lab/ball", "Ball", content::primitives::sphere(64, 40));
        for (u32 i = 0; i < 8; ++i)
        {
            const f32 r = i == 0 ? 0.02f : static_cast<f32>(i) * 0.1f;
            place(std::format("Metal {:.1f}", r), ball, material(std::format("Metal {}", i), { 0.95f, 0.93f, 0.88f }, r, 1.0f), { static_cast<f32>(i) * 1.25f - 4.375f, 0.55f, 4.0f }, { 1.1f, 1.1f, 1.1f });
        }
        place("Mirror", assets.cube, material("Mirror", { 0.95f, 0.95f, 0.95f }, 0.02f, 1.0f), { -6.5f, 1.6f, 6.5f }, { 0.1f, 3.2f, 5.0f });
        place("Red Wall", assets.cube, material("Red", { 0.7f, 0.06f, 0.05f }, 0.8f), { -3.0f, 2.0f, 11.0f }, { 4.0f, 4.0f, 0.4f });
        place("Blue Wall", assets.cube, material("Blue", { 0.05f, 0.15f, 0.6f }, 0.8f), { 2.0f, 1.5f, 12.0f }, { 4.0f, 3.0f, 0.4f });
        place("Yellow Pillar", assets.cube, material("Yellow", { 0.8f, 0.6f, 0.06f }, 0.7f), { 5.5f, 2.5f, 9.0f }, { 0.8f, 5.0f, 0.8f });
        place("Sign", assets.cube, material("Sign", { 0.05f, 0.05f, 0.05f }, 0.6f, 0.0f, { 0.2f, 0.9f, 1.0f }, 4.0f), { 2.0f, 2.2f, 11.7f }, { 2.4f, 0.5f, 0.1f });
        place("Behind Camera", assets.cube, material("Green", { 0.08f, 0.5f, 0.1f }, 0.8f), { 0.0f, 2.0f, -9.0f }, { 6.0f, 4.0f, 0.4f });
        const EntityId block = place("Turning Block", assets.cube, material("White", { 0.8f, 0.8f, 0.8f }, 0.8f), { -1.0f, 0.9f, 8.0f }, { 1.2f, 1.2f, 1.2f });
        m_scene.registry().emplace<RotatorComponent>(block).degreesPerSecond = 60.0f;
    }

    // T9.9: at night, five panels (rectangle, disk, ...) over floor strips of rising roughness, a ceiling panel over blocks
    // (soft shadows) and one ball per shading model.
    void EditorApp::createAreaLightLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_showIcons = false;  // the panels show themselves
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));

        auto material = [&](const std::string& name, const Vec3& color, f32 roughness, f32 metallic = 0.0f, content::ShadingModel model = content::ShadingModel::Standard) {
            content::MaterialAsset m{};
            m.name         = name;
            m.baseColor    = color;
            m.roughness    = roughness;
            m.metallic     = metallic;
            m.shadingModel = model;
            return m;
        };
        auto add = [&](const content::MaterialAsset& m) { return assets.addMaterial("generated://area-light-lab/" + m.name, m); };
        auto place = [&](const std::string& name, u64 mesh, u64 mat, const Vec3& pos, const Vec3& scale) {
            const EntityId e = createPrimitive(name, mesh, mat);
            m_scene.transform(e).position = pos;
            m_scene.transform(e).scale    = scale;
            return e;
        };
        content::MeshData disc;
        {
            content::Vertex v{};
            v.normal = { 0, 1, 0 };
            v.uv     = { 0.5f, 0.5f };
            disc.vertices.push_back(v);
            constexpr u32 kSegments = 64;
            for (u32 i = 0; i < kSegments; ++i)
            {
                const f32 ang = kTwoPi * static_cast<f32>(i) / kSegments;
                v.position = { 0.5f * std::cos(ang), 0.0f, 0.5f * std::sin(ang) };
                v.uv       = { 0.5f + v.position.x, 0.5f - v.position.z };
                disc.vertices.push_back(v);
                disc.indices.insert(disc.indices.end(), { 0u, 1u + (i + 1u) % kSegments, 1u + i });
            }
        }
        const u64 discId = assets.addMesh("generated://area-light-lab/disc", "Disc", std::move(disc));
        // The light and, as its child, the glowing surface that shows it.
        auto panel = [&](const std::string& name, LightType type, const Vec3& pos, const Vec3& euler, f32 width, f32 height, const Vec3& color, f32 intensity) {
            const EntityId e = createLight(type);
            m_scene.name(e) = name;
            m_scene.transform(e).position = pos;
            m_scene.transform(e).rotation = Quat::fromEulerDegrees(euler);
            auto& l = m_scene.registry().get<LightComponent>(e);
            l.color     = color;
            l.intensity = intensity;
            l.range     = 25.0f;
            l.width     = width;
            l.height    = height;
            const bool isDisk = type == LightType::Disk;
            content::MaterialAsset glow = material(name + " Glow", { 0, 0, 0 }, 1.0f);
            glow.emissive          = color;
            glow.emissiveIntensity = intensity / (width * height * (isDisk ? kPi * 0.25f : 1.0f));
            const EntityId s = createPrimitive(name + " Surface", isDisk ? discId : assets.plane, add(glow), e);
            m_scene.transform(s).rotation = Quat::fromEulerDegrees({ 90.0f, 0.0f, 0.0f });
            m_scene.transform(s).scale    = { width, 1.0f, height };
            m_scene.registry().get<MeshRendererComponent>(s).castShadows = false;
        };

        const f32 roughness[5] = { 0.06f, 0.15f, 0.3f, 0.5f, 0.8f };
        const Vec3 colors[5]   = { { 1.0f, 0.62f, 0.30f }, { 0.35f, 0.65f, 1.0f }, { 1.0f, 0.90f, 0.75f }, { 1.0f, 0.35f, 0.45f }, { 0.45f, 1.0f, 0.60f } };
        for (u32 i = 0; i < 5; ++i)
        {
            const f32 x = (static_cast<f32>(i) - 2.0f) * 3.0f;
            place(std::format("Floor {:.2f}", roughness[i]), assets.cube, add(material(std::format("Floor {}", i), { 0.10f, 0.10f, 0.11f }, roughness[i])), { x, -0.1f, 2.0f }, { 2.98f, 0.2f, 24.0f });
            panel(std::format("Panel {}", i), i % 2 == 0 ? LightType::Rect : LightType::Disk, { x, 1.7f, 9.0f }, { 0.0f, 180.0f, 0.0f }, i % 2 == 0 ? 1.8f : 1.5f, i % 2 == 0 ? 1.0f : 1.5f, colors[i], 7.0f);
        }
        panel("Ceiling Panel", LightType::Rect, { 0.0f, 4.5f, -2.0f }, { 90.0f, 0.0f, 0.0f }, 2.4f, 1.2f, { 1.0f, 0.96f, 0.90f }, 16.0f);

        const u64 matte = add(material("Matte", { 0.6f, 0.6f, 0.6f }, 0.8f));
        place("Pillar", assets.cube, matte, { -5.6f, 0.9f, -1.2f }, { 0.35f, 1.8f, 0.35f });
        place("Block", assets.cube, matte, { 5.4f, 0.5f, -1.4f }, { 1.0f, 1.0f, 1.0f });
        const u64 ball = assets.addMesh("generated://area-light-lab/ball", "Ball", content::primitives::sphere(64, 40));
        content::MaterialAsset balls[6] = { material("Metal", { 0.95f, 0.80f, 0.55f }, 0.25f, 1.0f), material("Clear Coat", { 0.5f, 0.03f, 0.03f }, 0.6f, 0.0f, content::ShadingModel::ClearCoat),
                                            material("Cloth", { 0.10f, 0.14f, 0.35f }, 0.9f, 0.0f, content::ShadingModel::Cloth), material("Brushed", { 0.8f, 0.8f, 0.82f }, 0.35f, 1.0f, content::ShadingModel::Anisotropic),
                                            material("Skin", { 0.80f, 0.55f, 0.45f }, 0.45f, 0.0f, content::ShadingModel::Subsurface), material("Leaf", { 0.20f, 0.45f, 0.10f }, 0.5f, 0.0f, content::ShadingModel::TwoSidedFoliage) };
        balls[1].clearCoat = 1.0f;
        balls[1].clearCoatRoughness = 0.08f;
        balls[2].sheenColor = { 0.5f, 0.6f, 0.9f };
        balls[3].anisotropy = 0.7f;
        balls[4].subsurfaceColor = { 1.0f, 0.35f, 0.2f };
        balls[4].subsurfaceRadius = 0.6f;
        balls[5].subsurfaceColor = { 0.5f, 0.9f, 0.2f };
        balls[5].subsurfaceRadius = 0.8f;
        for (u32 i = 0; i < 6; ++i) place(balls[i].name, ball, add(balls[i]), { (static_cast<f32>(i) - 2.5f) * 1.4f, 0.55f, -2.0f }, { 1.1f, 1.1f, 1.1f });
    }

    // T10.2: the cluster hierarchy of a sculpture. Back row: one statue per fixed level, left to right from full
    // detail to the root, every cluster in its own colour. Front row: view-dependent cuts (the selection the GPU will
    // make in T10.3) for an eye next to the left side, coloured by level. A crack would show the sky through the
    // surface; overlapping levels would flicker.
    void EditorApp::createClusterLabScene(u32 n)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        createLight(LightType::Directional);

        content::MeshData source = content::primitives::sculpture(n);
        std::vector<Vec3> positions(source.vertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = source.vertices[i].position;
        content::ClusterHierarchy h;
        content::ClusterBuildStats st{};
        content::buildClusterHierarchy(positions, source.indices, h, &st);
        const content::ClusterValidation v = content::validateClusterHierarchy(h, positions, source.indices);
        ACH_LOG_INFO("Cluster", "Cluster lab: {} triangles -> {} levels, {} clusters, {} groups in {:.0f} ms; validation {}: {}", source.indices.size() / 3,
            h.levelCount, h.clusters.size(), h.groups.size(), st.totalMs, v.ok ? "PASSED" : "FAILED", v.message);

        // Palette: 256 saturated colours, one texel each; a cluster samples the centre of its texel.
        constexpr u32 kPalette = 256;
        std::vector<u8> px(kPalette * 4);
        for (u32 i = 0; i < kPalette; ++i)
        {
            u32 x = i * 0x9E3779B1u;
            x ^= x >> 15;
            x *= 0x2C1B3C6Du;
            x ^= x >> 12;
            const f32 hue = static_cast<f32>(x & 0xFFFF) / 65536.0f * 6.0f;
            const f32 f = hue - std::floor(hue);
            const f32 rgb[6][3] = { { 1, f, 0 }, { 1 - f, 1, 0 }, { 0, 1, f }, { 0, 1 - f, 1 }, { f, 0, 1 }, { 1, 0, 1 - f } };
            const f32* c = rgb[static_cast<u32>(hue) % 6];
            const f32 light = 0.35f + 0.65f * static_cast<f32>((x >> 16) & 0xFF) / 255.0f;
            for (u32 k = 0; k < 3; ++k) px[i * 4 + k] = static_cast<u8>(255.0f * (0.15f + 0.85f * c[k]) * light);
            px[i * 4 + 3] = 255;
        }
        const u64 paletteTex = assets.addTexture("generated://cluster-lab/palette", "Cluster Palette", px.data(), kPalette, 1, true);
        content::MaterialAsset mat{};
        mat.name      = "Cluster Colours";
        mat.baseColor = { 1, 1, 1 };
        mat.roughness = 0.6f;
        mat.baseColorTexture.id = paletteTex;
        const u64 clusterMat = assets.addMaterial("generated://cluster-lab/clusters", mat);
        content::MaterialAsset floorMat{};
        floorMat.name      = "Floor";
        floorMat.baseColor = { 0.18f, 0.18f, 0.19f };
        floorMat.roughness = 0.9f;
        const EntityId floor = createPrimitive("Floor", assets.plane, assets.addMaterial("generated://cluster-lab/floor", floorMat));
        m_scene.transform(floor).scale = { 40.0f, 1.0f, 20.0f };

        // A mesh of the chosen clusters; each cluster gets its own vertices so it can carry its own colour.
        auto makeMesh = [&](const std::vector<u32>& clusters, auto&& colourOf) {
            content::MeshData m;
            for (u32 ci : clusters)
            {
                const content::HierarchyCluster& c = h.clusters[ci];
                const u32 base = static_cast<u32>(m.vertices.size());
                const f32 u = (static_cast<f32>(colourOf(ci) % kPalette) + 0.5f) / kPalette;
                for (u32 k = 0; k < c.vertexCount; ++k)
                {
                    content::Vertex vx = source.vertices[h.vertices[c.vertexOffset + k]];
                    vx.uv = { u, 0.5f };
                    m.vertices.push_back(vx);
                }
                for (u32 t = 0; t < c.triangleCount; ++t)
                {
                    const u32 p = h.triangles[c.triangleOffset + t];
                    m.indices.insert(m.indices.end(), { base + (p & 0xFFu), base + ((p >> 8) & 0xFFu), base + ((p >> 16) & 0xFFu) });
                }
            }
            return m;
        };
        const f32 spacing = 1.35f;
        const f32 x0 = -0.5f * spacing * static_cast<f32>(h.levelCount - 1);
        std::vector<u32> cut;
        for (u32 level = 0; level < h.levelCount; ++level)
        {
            content::selectClusterLevel(h, level, cut);
            u32 tris = 0;
            for (u32 ci : cut) tris += h.clusters[ci].triangleCount;
            const u64 mesh = assets.addMesh(std::format("generated://cluster-lab/level{}", level), std::format("Level {}", level),
                makeMesh(cut, [](u32 ci) { return ci; }), false);
            const EntityId e = createPrimitive(std::format("Level {} ({} clusters, {} triangles)", level, cut.size(), tris), mesh, clusterMat);
            m_scene.transform(e).position = { x0 + spacing * static_cast<f32>(level), 0.95f, 2.5f };
            f32 maxError = 0.0f;
            for (u32 ci : cut) maxError = (std::max)(maxError, h.clusters[ci].lodError);
            ACH_LOG_INFO("Cluster", "Level {}: {} clusters, {} triangles, error {:.5f} m", level, cut.size(), tris, maxError);
        }
        // View-dependent cuts for an eye 0.4 m from the left of the statue; colour = level (same hue steps as a ramp).
        const f32 taus[3] = { 0.004f, 0.02f, 0.08f };
        for (u32 i = 0; i < 3; ++i)
        {
            content::selectClusterCut(h, Vec3(-0.9f, 0.0f, 0.0f), taus[i], cut);
            u32 tris = 0, minLevel = 99, maxLevel = 0;
            for (u32 ci : cut)
            {
                tris += h.clusters[ci].triangleCount;
                minLevel = (std::min)(minLevel, h.clusters[ci].level);
                maxLevel = (std::max)(maxLevel, h.clusters[ci].level);
            }
            const u64 mesh = assets.addMesh(std::format("generated://cluster-lab/cut{}", i), std::format("Cut {}", i),
                makeMesh(cut, [&](u32 ci) { return h.clusters[ci].level * 37u + 11u; }), false);
            const EntityId e = createPrimitive(std::format("Cut tau {} (levels {}-{}, {} triangles)", taus[i], minLevel, maxLevel, tris), mesh, clusterMat);
            m_scene.transform(e).position = { (static_cast<f32>(i) - 1.0f) * 3.0f, 0.95f, -1.0f };
            ACH_LOG_INFO("Cluster", "Cut tau {}: levels {}-{}, {} clusters, {} triangles", taus[i], minLevel, maxLevel, cut.size(), tris);
        }
    }

    // T10.3: `copies` statues of 12 n^2 triangles each (n = 409: 2.0M), one shared mesh drawn through its cluster DAG.
    void EditorApp::createClusterFieldScene(u32 n, u32 copies)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        createLight(LightType::Directional);

        content::MeshData source = content::primitives::sculpture(n);
        std::vector<Vec3> positions(source.vertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = source.vertices[i].position;
        auto h = std::make_shared<content::ClusterHierarchy>();
        content::ClusterBuildStats st{};
        content::buildClusterHierarchy(positions, source.indices, *h, &st);
        const usize triangles = source.indices.size() / 3;
        ACH_LOG_INFO("Cluster", "Cluster field: {} x {} triangles; hierarchy {} levels, {} clusters, {} groups in {:.0f} ms", copies, triangles, h->levelCount,
            h->clusters.size(), h->groups.size(), st.totalMs);
        const u64 mesh = assets.addMesh(std::format("generated://cluster-field/statue{}", n), "Statue", std::move(source), false);
        assets.setClusterHierarchy(mesh, h);

        content::MaterialAsset stone{};
        stone.name      = "Statue Stone";
        stone.baseColor = { 0.58f, 0.53f, 0.47f };
        stone.roughness = 0.75f;
        const u64 stoneMat = assets.addMaterial("generated://cluster-field/stone", stone);
        content::MaterialAsset floorMat{};
        floorMat.name      = "Floor";
        floorMat.baseColor = { 0.2f, 0.21f, 0.2f };
        floorMat.roughness = 0.9f;
        if (m_options.clusterFloor)
        {
            const EntityId floor = createPrimitive("Floor", assets.plane, assets.addMaterial("generated://cluster-field/floor", floorMat));
            m_scene.transform(floor).scale    = { 120.0f, 1.0f, 120.0f };
            m_scene.transform(floor).position = { 0.0f, 0.0f, 30.0f };
        }

        // A square grid going away from the camera, every statue turned differently.
        const u32 side = (std::max)(1u, static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(copies)))));
        constexpr f32 kSpacing = 3.5f, kScale = 1.5f;
        for (u32 i = 0; i < copies; ++i)
        {
            const u32 gx = i % side, gz = i / side;
            const EntityId e = createPrimitive(std::format("Statue {}", i), mesh, stoneMat);
            auto& t = m_scene.transform(e);
            t.position = { (static_cast<f32>(gx) - 0.5f * static_cast<f32>(side - 1)) * kSpacing, 0.95f * kScale, 3.0f + static_cast<f32>(gz) * kSpacing };
            t.rotation = Quat::fromEulerDegrees({ 0.0f, static_cast<f32>((i * 137u) % 360u), 0.0f });
            t.scale    = { kScale, kScale, kScale };
        }
    }

    // T10.7: 1 km of terrain under one 16384 x 16384 colour texture (6 cm texels) and 8192 x 8192 normals. The first run bakes them.
    void EditorApp::createMegatextureScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        createLight(LightType::Directional);
        auto& tc = m_scene.registry().emplace<TerrainComponent>(m_scene.createEntity("Terrain"));
        tc.worldSize       = 1000.0f;
        tc.maxHeight       = 160.0f;
        tc.resolution      = 257;
        tc.chunksPerSide   = 8;
        tc.noiseFrequency  = 0.006f;
        tc.seed            = 23;
        tc.megatexture     = TerrainMegatexture::Size16K;
        tc.bakeMegatexture = true;
        m_scene.updateTransforms();
        world::updateSceneTerrains(m_scene, *m_assets, *m_device);
    }

    // T11.1: 2, 4, 8 or 16 km of generated terrain under the default sky. The first run generates it (derived data cache).
    EntityId EditorApp::createBiome(EntityId parent)
    {
        const EntityId root = m_scene.createEntity("Biome", parent);
        const auto species = [&](const char* name, const char* mesh, const char* material, BiomeLayer layer, f32 spacing, f32 density) -> BiomeSpeciesComponent& {
            auto& s = m_scene.registry().emplace<BiomeSpeciesComponent>(m_scene.createEntity(name, root));
            s.mesh.id     = content::AssetDatabase::idFromPath(mesh);
            s.material.id = content::AssetDatabase::idFromPath(material);
            s.layer       = layer;
            s.spacing     = spacing;
            s.density     = density;
            return s;
        };
        const char* const oakTree = "builtin://material/Oak Tree", * const birchTree = "builtin://material/Birch Tree", * const firTree = "builtin://material/Fir Tree";  // T11.5
        const char* const rock = "builtin://mesh/boulder";
        const char* const stone = "builtin://material/Mossy Rock";
        {
            auto& s = species("Oaks", "builtin://mesh/tree_oak", oakTree, BiomeLayer::Large, 5.5f, 0.3f);
            s.grass = 1.0f; s.rock = 0.0f; s.dirt = 0.4f; s.snow = 0.0f;
            s.clusterSize = 128.0f; s.clustering = 0.8f;
            s.minMoisture = 0.25f; s.maxSlopeDegrees = 26.0f;
            s.minScale = 0.8f; s.maxScale = 1.3f;
        }
        {
            auto& s = species("Birches", "builtin://mesh/tree_birch", birchTree, BiomeLayer::Large, 5.5f, 0.25f);
            s.grass = 1.0f; s.rock = 0.0f; s.dirt = 0.5f; s.snow = 0.0f;
            s.clusterSize = 64.0f; s.clustering = 0.85f;
            s.minMoisture = 0.25f; s.maxSlopeDegrees = 30.0f;
            s.minScale = 0.75f; s.maxScale = 1.25f;
        }
        {
            auto& s = species("Firs", "builtin://mesh/tree_fir", firTree, BiomeLayer::Large, 5.5f, 0.6f);
            s.grass = 1.0f; s.rock = 0.0f; s.dirt = 0.6f; s.snow = 0.15f;
            s.clusterSize = 128.0f; s.clustering = 0.75f;
            s.minMoisture = 0.3f; s.maxSlopeDegrees = 36.0f;
            s.minScale = 0.7f; s.maxScale = 1.35f;
        }
        {
            auto& s = species("Young Firs", "builtin://mesh/tree_fir_young", firTree, BiomeLayer::Medium, 3.2f, 0.2f);
            s.grass = 1.0f; s.rock = 0.0f; s.dirt = 0.6f; s.snow = 0.1f;
            s.clusterSize = 128.0f; s.clustering = 0.8f;
            s.minMoisture = 0.25f; s.minScale = 0.25f; s.maxScale = 0.8f; s.cullDistance = 1500.0f;
        }
        {
            auto& s = species("Shrubs", "builtin://mesh/shrub", oakTree, BiomeLayer::Medium, 3.2f, 0.45f);
            s.grass = 1.0f; s.rock = 0.0f; s.dirt = 0.5f; s.snow = 0.0f;
            s.clusterSize = 32.0f; s.clustering = 0.7f;
            s.minScale = 0.6f; s.maxScale = 1.5f; s.cullDistance = 1200.0f;
        }
        {
            auto& s = species("Boulders", rock, stone, BiomeLayer::Medium, 3.2f, 0.16f);
            s.grass = 0.12f; s.rock = 1.0f; s.dirt = 0.7f; s.snow = 0.5f;
            s.clusterSize = 64.0f; s.clustering = 0.5f;
            s.maxSlopeDegrees = 48.0f; s.alignToNormal = 0.8f; s.sink = 0.25f;
            s.minScale = 0.3f; s.maxScale = 2.2f; s.windStrength = 0.0f; s.cullDistance = 2500.0f;
        }
        {
            auto& s = species("Ferns", "builtin://mesh/fern", "builtin://material/Birch Tree", BiomeLayer::Small, 2.2f, 0.7f);
            s.grass = 1.0f; s.rock = 0.0f; s.dirt = 0.3f; s.snow = 0.0f;
            s.clusterSize = 16.0f; s.clustering = 0.6f;
            s.minScale = 0.7f; s.maxScale = 1.4f; s.alignToNormal = 1.0f; s.sink = 0.02f;
            s.cullDistance = 90.0f; s.impostor = false; s.castShadows = false;
        }
        return root;
    }

    EntityId EditorApp::createGrass(EntityId parent)
    {
        const EntityId e = m_scene.createEntity("Grass", parent);
        m_scene.registry().emplace<GrassComponent>(e).material.id = content::AssetDatabase::idFromPath("builtin://material/Grass Blades");
        return e;
    }

    void EditorApp::createLargeTerrainScene(u32 km)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        createLight(LightType::Directional);
        auto& tc = m_scene.registry().emplace<LargeTerrainComponent>(m_scene.createEntity("Large Terrain"));
        tc.size = km >= 16 ? LargeTerrainSize::Km16 : km >= 8 ? LargeTerrainSize::Km8 : km >= 4 ? LargeTerrainSize::Km4 : LargeTerrainSize::Km2;
        m_scene.updateTransforms();
        world::updateLargeTerrains(m_scene, *m_assets, *m_device, -1.0);
        f32 ground = 0.0f;
        Vec3 n{};
        (void)world::sampleSceneTerrain(m_scene, 0.0, 0.0, ground, n);
        m_viewports[0].camera.position = { 0.0, ground + 60.0, 0.0 };
        m_viewports[0].camera.pitch    = -0.12f;

        // T11.2: roads and a few decals in the ground's virtual texture.
        const auto onGround = [&](f64 x, f64 z) { f32 h = 0.0f; (void)world::sampleSceneTerrain(m_scene, x, z, h, n); return DVec3{ x, h, z }; };
        const auto road = [&](const char* name, RoadSurface surface, f32 width, std::initializer_list<std::pair<f64, f64>> points) {
            const EntityId r = m_scene.createEntity(name);
            auto& rc = m_scene.registry().emplace<RoadComponent>(r);
            rc.surface = surface;
            rc.width   = width;
            for (const auto& [x, z] : points) m_scene.transform(m_scene.createEntity("Point", r)).position = onGround(x, z);
        };
        road("Track", RoadSurface::Track, 3.6f, { { -160, 40 }, { -90, 62 }, { -40, 48 }, { 5, 66 }, { 60, 60 }, { 120, 92 }, { 200, 100 } });
        road("Cobbled Road", RoadSurface::Cobbles, 5.0f, { { 5, 66 }, { 12, 100 }, { -8, 150 }, { 10, 220 }, { -30, 300 } });
        for (u32 i = 0; i < 5; ++i)
        {
            const EntityId d = m_scene.createEntity("Scorch Mark");
            auto& dc = m_scene.registry().emplace<DecalComponent>(d);
            dc.baseColor = { 0.03f, 0.026f, 0.022f };
            dc.edgeFade  = 0.6f;
            const f32 size = 3.0f + static_cast<f32>(i);
            m_scene.transform(d).position = onGround(-30.0 + i * 14.0, 36.0 + (i % 2) * 7.0);
            m_scene.transform(d).scale    = { size, 4.0f, size };
        }
        if (m_options.biome)
        {
            (void)createBiome(ecs::kNullEntity);
            const EntityId camp = m_scene.createEntity("Clearing");
            m_scene.registry().emplace<BiomeClearingComponent>(camp).radius = 18.0f;
            m_scene.transform(camp).position = onGround(-20.0, 110.0);
        }
        if (m_options.river)
        {
            ground-=1.8f;
            const auto river=m_scene.createEntity("Cascade");
            auto& stream=m_scene.registry().emplace<RiverComponent>(river);
            stream.depth=0.63f;
            stream.speed=1.25f;
            const auto point=[&](double x,double y,double z,float width) {
                auto& t=m_scene.transform(m_scene.createEntity("Point",river));
                t.position={x,ground+y,z};
                t.scale.x=width;
            };
            point(-8,5.9,62,0.8f);
            point(3,5.6,38,1);
            point(2,5.4,28,0.82f);
            point(2,0.55,24,0.85f);
            point(-1,0.25,15,1);
            point(0,0,8,1.05f);
            point(1,-0.2,0,1.2f);
            point(-3,-0.4,-12,1.35f);
            point(-3,-0.4,-22,1.6f);
            auto lake=m_scene.createEntity("Pool");
            m_scene.registry().emplace<LakeComponent>(lake).radius=14;
            m_scene.transform(lake).position={-3,ground-0.4,-22};
            m_scene.updateTransforms();
            carveWater(m_scene,lake);
            carveWater(m_scene,river,lake);
            auto rock=[&](double x,double z,float radius,double lift=0) {
                auto e=m_scene.createEntity("River boulder");
                auto& mesh=m_scene.registry().emplace<MeshRendererComponent>(e);
                mesh.mesh.id=content::AssetDatabase::idFromPath("builtin://mesh/river_rock");
                mesh.material.id=content::AssetDatabase::idFromPath("builtin://material/River Rock");
                m_scene.registry().emplace<WaterObstacleComponent>(e).radius=radius;
                auto& t=m_scene.transform(e);
                t.position={x,ground+0.03*z-0.22-0.36*radius+lift,z};
                t.scale=Vec3(radius*1.48f,radius*1.34f,radius*1.52f);
                t.rotation=Quat::fromEulerDegrees({8,float(z*37+x*53),-12});
            };
            rock(-1.6,6,0.94f);
            rock(1.7,13,1.35f);
            rock(-3.3,15,1.1f);
            rock(-2.3,21,1.7f);
            rock(4.6,22,1.1f);
            rock(5.8,25,2.2f);
            rock(-2.2,25,1.9f);
            rock(-3.2,27,2.4f);
            rock(6.7,27,2.6f);
            for (int i=0;i<5;++i)
            {
                const bool behind=i>=1 && i<=3;     // the water falls in front of these; the outer two sit in the shoulders
                rock(i==0 ? -2.4 : i==4 ? 6.5 : -4.0+3*i,behind ? 29.0 : 28.6,behind ? 2.4f : 1.7f,behind ? 2.3 : 3.0);
            }
            // A kinematic float exercises the rigid-body impulse path independently of the walker.
            m_float=createPrimitive("Float",m_assets->cube,m_assets->resolve("builtin://material/Rough Stone",reflect::AssetKind::Material),ecs::kNullEntity);
            m_scene.registry().emplace<RigidBodyComponent>(m_float).bodyType=RigidBodyType::Kinematic;
            auto& drift=m_scene.transform(m_float);
            drift.position={2.2,ground-0.04,7};
            drift.scale={0.28f,0.17f,0.84f};
            drift.rotation=Quat::fromEulerDegrees({0,28,5});
            m_viewports[0].camera.position={0,ground+2.6,0};
            m_viewports[0].camera.pitch=-0.2f;
            m_viewports[0].camera.yaw=0;
            m_showIcons=false;
            ACH_LOG_INFO("River","Demo water reference {:.3f} m",ground);
        }
        if (m_options.grass || m_options.river)
        {
            const EntityId meadow = m_options.grass ? createGrass(ecs::kNullEntity) : ecs::kNullEntity;
            if (m_options.grass && m_options.grassFull > 0.0f) m_scene.registry().get<GrassComponent>(meadow).fullDensityDistance = m_options.grassFull;
            if (!m_options.heroDemo)
            {   // a character that walks (--play) or stands in it
                const EntityId hero = m_scene.createEntity("Walker");
                if (m_options.river) m_wader=hero;
                auto& mr = m_scene.registry().emplace<MeshRendererComponent>(hero);
                mr.mesh.id     = content::AssetDatabase::idFromPath("builtin://mesh/mannequin");
                mr.material.id = content::AssetDatabase::idFromPath("builtin://material/Blue Plastic");
                m_scene.registry().emplace<SkinnedMeshComponent>(hero).skeleton.id = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
                m_scene.registry().emplace<CharacterControllerComponent>(hero);
                m_scene.transform(hero).position = onGround(3.0, 11.0) + DVec3{ 0.0, 0.05, 0.0 };
            }
            for (i32 i = 0; m_options.grass && i < 3; ++i)     // something to bend it
            {
                const EntityId ball = m_scene.createEntity(std::format("Ball {}", i + 1));
                auto& mr = m_scene.registry().emplace<MeshRendererComponent>(ball);
                mr.mesh.id     = content::AssetDatabase::idFromPath("builtin://mesh/sphere");
                mr.material.id = content::AssetDatabase::idFromPath("builtin://material/Mossy Rock");
                m_scene.registry().emplace<GrassPusherComponent>(ball).radius = 0.6f;
                m_scene.transform(ball).position = onGround(6.0 + i * 3.0, 14.0 + i * 2.0) + DVec3{ 0.0, 0.45, 0.0 };
            }
        }
        if (m_options.trails)
        {
            const EntityId walker = m_scene.createEntity("Trail Walker");
            auto& mr = m_scene.registry().emplace<MeshRendererComponent>(walker);
            mr.mesh.id     = content::AssetDatabase::idFromPath("builtin://mesh/mannequin");
            mr.material.id = content::AssetDatabase::idFromPath("builtin://material/Blue Plastic");
            m_scene.registry().emplace<SkinnedMeshComponent>(walker).skeleton.id = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
            for (u32 i = 0; i < 2; ++i)
            {
                const EntityId ball = m_scene.createEntity(i ? "Trail Ball 2" : "Trail Ball 1");
                auto& br = m_scene.registry().emplace<MeshRendererComponent>(ball);
                br.mesh.id     = content::AssetDatabase::idFromPath("builtin://mesh/sphere");
                br.material.id = content::AssetDatabase::idFromPath("builtin://material/Mossy Rock");
                m_scene.registry().emplace<GrassPusherComponent>(ball).radius = i ? 0.25f : 0.5f;
                m_scene.transform(ball).scale = i ? Vec3{ 0.5f, 0.5f, 0.5f } : Vec3{ 1.0f, 1.0f, 1.0f };
            }
            moveTrailMakers();
            if (m_options.trailsMud)  // bare earth under them
                m_scene.registry().each<LargeTerrainComponent, TransformComponent>([&](EntityId, LargeTerrainComponent& c, const TransformComponent& t) {
                    const auto mode = c.brushMode;
                    const f32 radius = c.brushRadius, strength = c.brushStrength;
                    c.brushMode = TerrainBrushMode::PaintDirt; c.brushRadius = 16.0f; c.brushStrength = 60.0f;
                    for (u32 i = 0; i < 20; ++i) applyLargeTerrainBrush(c, t, onGround(0.0, 14.0), 0.1f);
                    c.brushMode = mode; c.brushRadius = radius; c.brushStrength = strength;
                });
        }
        const EntityId cam = m_scene.createEntity("Main Camera");  // where a packaged game starts
        m_scene.registry().emplace<CameraComponent>(cam).primary = true;
        m_scene.registry().emplace<AudioListenerComponent>(cam);
        m_scene.transform(cam).position = m_viewports[0].camera.position;
        m_scene.transform(cam).rotation = Quat::fromEulerDegrees({ 7.0f, 0.0f, 0.0f });
    }

    // T11.6 --trails: circles around (0, 14), a function of the frame, so that runs agree.
    void EditorApp::moveTrailMakers()
    {
        auto& reg = m_scene.registry();
        const LargeTerrainComponent* tc = nullptr;
        const TransformComponent* tt = nullptr;
        reg.each<LargeTerrainComponent, TransformComponent>([&](EntityId, const LargeTerrainComponent& c, const TransformComponent& t) { if (!tc) { tc = &c; tt = &t; } });
        if (!tc) return;
        const f64 seconds = static_cast<f64>(m_editorFrame) / 60.0;
        const auto place = [&](const char* name, f64 radius, f64 speed, f64 start, f64 above, bool turn) {
            const EntityId e = m_scene.findByName(name);
            if (e == ecs::kNullEntity) return;
            const f64 a = start + seconds * speed / radius;
            const f64 x = radius * std::cos(a), z = 14.0 + radius * std::sin(a);
            f32 h = 0.0f;
            Vec3 n{};
            if (!sampleLargeTerrain(*tc, *tt, x, z, h, n)) return;
            auto& t = m_scene.transform(e);
            t.position = { x, static_cast<f64>(h) + above, z };
            if (turn) t.rotation = Quat::fromEulerDegrees({ 0.0f, static_cast<f32>(-a * 57.29577951) + (speed > 0.0 ? 0.0f : 180.0f), 0.0f });
        };
        place("Trail Walker", 5.0, 1.3, 4.0, 0.0, true);
        place("Trail Ball 1", 3.2, -1.6, 5.2, 0.42, false);
        place("Trail Ball 2", 7.0, 2.2, 3.6, 0.2, false);
    }

    // T10.6: a forest of `trees` conifers (two species, about 8,000 triangles each) with rocks as foliage and stone props as
    // entities; everything asks for impostors.
    void EditorApp::createForestScene(u32 trees)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        createLight(LightType::Directional);
        u32 rng = 0x2545F491u;
        const auto rnd = [&rng](f32 lo, f32 hi) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            return lo + (hi - lo) * static_cast<f32>(rng & 0xFFFFFFu) / 16777215.0f;
        };

        // Left half of the texture: bark. Right half: needles, dark near the twig, lighter at the tips.
        constexpr u32 kTex = 256;
        const auto treeTexture = [&](const char* name, Vec3 needles, Vec3 tips) {
            std::vector<u8> px(kTex * kTex * 4);
            for (u32 y = 0; y < kTex; ++y)
                for (u32 x = 0; x < kTex; ++x)
                {
                    Vec3 c;
                    if (x < kTex / 2)
                    {
                        const f32 ridge = 0.5f + 0.5f * std::sin(static_cast<f32>(x) * 0.39f + 2.0f * std::sin(static_cast<f32>(y) * 0.098f));
                        c = Vec3{ 0.36f, 0.27f, 0.20f } * (0.55f + 0.45f * ridge) * rnd(0.85f, 1.0f);
                    }
                    else
                    {
                        const f32 t = static_cast<f32>(y) / (kTex - 1), streak = 0.75f + 0.25f * std::sin(static_cast<f32>(x) * 0.785f + static_cast<f32>(y) * 0.2f);
                        c = (needles * (1.0f - t) + tips * t) * streak * rnd(0.8f, 1.0f);
                    }
                    u8* p = &px[(y * kTex + x) * 4];
                    p[0] = static_cast<u8>(std::clamp(c.x, 0.0f, 1.0f) * 255.0f);
                    p[1] = static_cast<u8>(std::clamp(c.y, 0.0f, 1.0f) * 255.0f);
                    p[2] = static_cast<u8>(std::clamp(c.z, 0.0f, 1.0f) * 255.0f);
                    p[3] = 255;
                }
            return assets.addTexture(std::format("generated://forest/{}_albedo", name), name, px.data(), kTex, kTex, true);
        };

        const auto conifer = [&](f32 height, f32 reach, u32 whorls, f32 droop) {
            content::MeshData m{};
            constexpr u32 kSides = 8, kRings = 6;
            for (u32 r = 0; r <= kRings; ++r)
                for (u32 s = 0; s <= kSides; ++s)
                {
                    const f32 t = static_cast<f32>(r) / kRings, a = static_cast<f32>(s) / kSides * kTwoPi, rad = 0.02f * height * (1.0f - 0.92f * t);
                    content::Vertex v{};
                    v.position = { std::cos(a) * rad, t * height * 0.97f, std::sin(a) * rad };
                    v.normal   = { std::cos(a), 0.05f, std::sin(a) };
                    v.uv       = { 0.48f * static_cast<f32>(s) / kSides, t * 4.0f };
                    m.vertices.push_back(v);
                }
            for (u32 r = 0; r < kRings; ++r)
                for (u32 s = 0; s < kSides; ++s)
                {
                    const u32 k = r * (kSides + 1) + s, n = k + kSides + 1;
                    m.indices.insert(m.indices.end(), { k, n, k + 1, k + 1, n, n + 1 });
                }
            content::fixWindingToNormals(m);
            // Drooping branches in whorls; every twig is a bent diamond, seen from both sides.
            const auto twig = [&](Vec3 root, Vec3 dir, Vec3 side, f32 length, f32 width) {
                const u32 b = static_cast<u32>(m.vertices.size());
                const Vec3 mid = root + dir * (length * 0.45f), tip = root + dir * length + Vec3{ 0.0f, -0.12f * length, 0.0f };
                const Vec3 p[4] = { root, mid + side * width, mid - side * width, tip };
                const f32 u[4] = { 0.75f, 0.98f, 0.52f, 0.75f }, vv[4] = { 0.02f, 0.5f, 0.5f, 0.98f };
                for (u32 i = 0; i < 4; ++i)
                {
                    content::Vertex v{};
                    v.position = p[i];
                    v.normal   = (Vec3{ p[i].x, 0.0f, p[i].z } * (1.2f / reach) + Vec3{ 0.0f, 0.8f, 0.0f } + side * (i == 1 ? 0.35f : i == 2 ? -0.35f : 0.0f)).normalized();
                    v.uv       = { u[i], vv[i] };
                    m.vertices.push_back(v);
                }
                m.indices.insert(m.indices.end(), { b, b + 1, b + 3, b, b + 3, b + 2, b, b + 3, b + 1, b, b + 2, b + 3 });
            };
            for (u32 w = 0; w < whorls; ++w)
            {
                const f32 t = static_cast<f32>(w) / (whorls - 1), y = height * (0.14f + 0.84f * t), len = reach * (std::pow(1.0f - t, 0.8f) * 0.95f + 0.05f);
                const u32 branches = 9;
                for (u32 k = 0; k < branches; ++k)
                {
                    const f32 a = (static_cast<f32>(k) + 0.5f * static_cast<f32>(w & 1u)) / branches * kTwoPi + rnd(-0.2f, 0.2f), l = len * rnd(0.8f, 1.1f);
                    const Vec3 out{ std::cos(a), 0.0f, std::sin(a) }, side{ -std::sin(a), 0.0f, std::cos(a) };
                    constexpr u32 kTwigs = 5;
                    for (u32 j = 0; j < kTwigs; ++j)
                    {
                        const f32 s = (static_cast<f32>(j) + 0.6f) / kTwigs;
                        const Vec3 at = Vec3{ 0.0f, y - droop * l * s * s + 0.12f * l * s, 0.0f } + out * (l * s * 0.8f);
                        const f32 tl = l * (0.42f - 0.2f * s), tw = 0.07f * l + 0.03f;
                        for (const f32 sign : { -1.0f, 1.0f })
                        {
                            const Vec3 d = (out * 0.75f + side * (sign * 0.75f) + Vec3{ 0.0f, -droop * s, 0.0f }).normalized();
                            twig(at, d, Vec3::cross(d, Vec3{ 0.0f, 1.0f, 0.0f }).normalized(), tl, tw);
                        }
                    }
                    twig(Vec3{ 0.0f, y - droop * l * 0.5f, 0.0f } + out * (l * 0.7f), (out + Vec3{ 0.0f, -droop, 0.0f }).normalized(), side, l * 0.3f, 0.07f * l + 0.03f);
                }
            }
            content::computeTangents(m);
            return m;
        };

        content::MaterialAsset ground{};
        ground.name      = "Forest Floor";
        ground.baseColor = { 0.115f, 0.125f, 0.065f };
        ground.roughness = 0.95f;
        const f32 radius = std::sqrt(static_cast<f32>(trees) * 60.0f / kPi);  // one tree per 60 m2
        const EntityId floor = createPrimitive("Ground", assets.plane, assets.addMaterial("project://materials/Forest Floor", ground));
        m_scene.transform(floor).scale    = { radius * 2.4f, 1.0f, radius * 2.4f };
        m_scene.transform(floor).position = { 0.0f, 0.0f, radius * 0.9f };

        struct Species { const char* name; f32 height, reach; u32 whorls; f32 droop; Vec3 needles, tips; };
        const Species species[2] = { { "Spruce", 15.0f, 3.4f, 20, 0.45f, { 0.17f, 0.27f, 0.15f }, { 0.35f, 0.47f, 0.26f } },
                                     { "Fir", 11.0f, 2.9f, 18, 0.25f, { 0.20f, 0.31f, 0.21f }, { 0.42f, 0.53f, 0.36f } } };
        const auto scatter = [&](const char* name, u64 mesh, u64 material, u32 count, u32 seed, f32 lo, f32 hi, f32 wind) {
            for (u32 part = 0; count > 0; ++part)
            {
                const u32 n = (std::min)(count, world::kMaxFoliageInstances);
                count -= n;
                const EntityId e = m_scene.createEntity(name);
                m_scene.transform(e).position = { 0.0f, 0.0f, radius * 0.9f };
                auto& fc = m_scene.registry().emplace<FoliageComponent>(e);
                fc.mesh.id       = mesh;
                fc.material.id   = material;
                fc.instanceCount = n;
                fc.scatterRadius = radius;
                fc.cullDistance  = 20000.0f;
                fc.minScale      = lo;
                fc.maxScale      = hi;
                fc.windStrength  = wind;
                fc.seed          = seed + part * 977u;
                fc.impostor      = true;
            }
        };
        for (u32 i = 0; i < 2; ++i)
        {
            const Species& s = species[i];
            content::MeshData md = conifer(s.height, s.reach, s.whorls, s.droop);
            const usize tris = md.indices.size() / 3;
            const u64 mesh = assets.addMesh(std::format("generated://forest/{}", s.name), s.name, std::move(md), true);
            ACH_LOG_INFO("Forest", "{}: {} triangles, {} LODs", s.name, tris, assets.mesh(mesh)->lods.size());
            content::MaterialAsset mat{};
            mat.name                = s.name;
            mat.baseColor           = { 1.0f, 1.0f, 1.0f };
            mat.roughness           = 0.8f;
            mat.flags               = 2u;
            mat.baseColorTexture.id = treeTexture(s.name, s.needles, s.tips);
            scatter(s.name, mesh, assets.addMaterial(std::format("project://materials/Forest {}", s.name), mat), i == 0 ? trees - trees / 2 : trees / 2, 4242u + i * 77u, 0.7f, 1.35f, 0.02f);
        }
        scatter("Rocks", content::AssetDatabase::idFromPath("builtin://mesh/boulder"), content::AssetDatabase::idFromPath("builtin://material/Mossy Rock"), trees / 16, 99u, 0.5f, 2.2f, 0.0f);

        // Props: carved stones along the clearing in front of the camera, as ordinary entities.
        content::MaterialAsset stone{};
        stone.name      = "Standing Stone";
        stone.baseColor = { 0.52f, 0.50f, 0.46f };
        stone.roughness = 0.8f;
        const u64 stoneMat = assets.addMaterial("project://materials/Forest Stone", stone);
        const u64 statue   = assets.addMesh("generated://forest/statue", "Statue", content::primitives::sculpture(24), true);
        for (u32 i = 0; i < 64; ++i)
        {
            const EntityId e = createPrimitive(std::format("Standing Stone {}", i), statue, stoneMat);
            auto& t = m_scene.transform(e);
            t.position = { (static_cast<f32>(i % 8) - 3.5f) * 14.0f, 1.4f, -20.0f + static_cast<f32>(i / 8) * 30.0f };
            t.rotation = Quat::fromEulerDegrees({ 0.0f, static_cast<f32>((i * 137u) % 360u), 0.0f });
            t.scale    = { 1.5f, 1.5f, 1.5f };
            m_scene.registry().get<MeshRendererComponent>(e).impostor = true;
        }
        m_scene.updateTransforms();
        world::loadReferencedTrees(m_scene, *m_assets);
        world::loadReferencedCreature(m_scene, *m_assets);
        world::updateSceneFoliage(m_scene);
    }

    // T10.5: 50 different sculptures, each streamed from its own .achmesh v3 file in the derived data cache (cooked on the
    // first run). The page pool defaults to a quarter of their pages.
    void EditorApp::createStatueGalleryScene(u32 n)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        createLight(LightType::Directional);

        content::MaterialAsset floorMat{};
        floorMat.name      = "Floor";
        floorMat.baseColor = { 0.2f, 0.21f, 0.2f };
        floorMat.roughness = 0.9f;
        if (m_options.clusterFloor)
        {
            const EntityId floor = createPrimitive("Floor", assets.plane, assets.addMaterial("generated://statue-gallery/floor", floorMat));
            m_scene.transform(floor).scale    = { 120.0f, 1.0f, 120.0f };
            m_scene.transform(floor).position = { 0.0f, 0.0f, 30.0f };
        }
        const Vec3 colors[3] = { { 0.58f, 0.53f, 0.47f }, { 0.36f, 0.40f, 0.42f }, { 0.55f, 0.36f, 0.25f } };
        u64 materials[3]{};
        for (u32 i = 0; i < 3; ++i)
        {
            content::MaterialAsset stone{};
            stone.name      = std::format("Gallery Stone {}", i);
            stone.baseColor = colors[i];
            stone.roughness = m_options.statuePolished ? 0.12f : 0.75f;
            stone.metallic  = m_options.statuePolished ? 1.0f : 0.0f;
            materials[i] = assets.addMaterial(std::format("generated://statue-gallery/stone{}", i), stone);
        }

        constexpr u32 kStatues = 50, kColumns = 5, kCacheVersion = 1;
        constexpr f32 kSpacing = 3.5f, kScale = 1.5f;
        const auto t0 = std::chrono::steady_clock::now();
        u32 cooked = 0;
        for (u32 i = 0; i < kStatues; ++i)
        {
            const std::filesystem::path file = content::derivedDataDirectory() / "Clusters" / std::format("sculpture_n{}_s{}_v{}.achmesh", n, i, kCacheVersion);
            std::error_code ec;
            if (!std::filesystem::exists(file, ec))
            {
                if (!content::cookStreamedMeshFile(content::primitives::sculpture(n, i), file))
                {
                    ACH_LOG_ERROR("Cluster", "Could not write '{}'.", file.string());
                    continue;
                }
                ++cooked;
            }
            const u64 size = std::filesystem::file_size(file, ec);
            const u64 mesh = content::loadCookedMeshFile(assets, std::format("generated://statue-gallery/n{}/{}", n, i), std::format("Statue {}", i), file.string(), 0, size);
            if (!mesh) continue;
            const EntityId e = createPrimitive(std::format("Statue {}", i), mesh, materials[i % 3]);
            auto& t = m_scene.transform(e);
            t.position = { (static_cast<f32>(i % kColumns) - 2.0f) * kSpacing, 0.95f * kScale, 3.0f + static_cast<f32>(i / kColumns) * kSpacing };
            t.rotation = Quat::fromEulerDegrees({ 0.0f, static_cast<f32>((i * 137u) % 360u), 0.0f });
            t.scale    = { kScale, kScale, kScale };
        }
        const u32 pages = assets.clusterStreamer().pageCount();
        m_renderSettings.clusterPoolMB = (std::max)(1u, pages / (8u * 4u));
        ACH_LOG_INFO("Cluster", "Statue gallery: {} sculptures of {} triangles, {} cooked, {} pages ({:.0f} MiB), pool {} MiB, ready in {:.1f} s", kStatues, 12ull * n * n, cooked,
            pages, pages / 8.0, m_renderSettings.clusterPoolMB, std::chrono::duration<f64>(std::chrono::steady_clock::now() - t0).count());
    }

    // T9.7: 14 x 14 city blocks at night. Street lamps, coloured wall lights and shop lights (lightCount in total), emissive
    // signs, and parked cars, stalls and poles that cast shadows. No sun, no moon.
    void EditorApp::createNightCityScene(u32 lightCount)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_showIcons = false;  // thousands of light icons
        auto& assets = *m_assets;
        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));

        u32 rng = 0x2545F491u;
        auto rnd = [&]() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return static_cast<f32>(rng & 0xFFFFFF) / 16777215.0f; };
        auto material = [&](const std::string& name, const Vec3& color, f32 roughness, f32 metallic = 0.0f, const Vec3& emissive = {}, f32 intensity = 0.0f) {
            content::MaterialAsset m{};
            m.name              = name;
            m.baseColor         = color;
            m.roughness         = roughness;
            m.metallic          = metallic;
            m.emissive          = emissive;
            m.emissiveIntensity = intensity;
            return assets.addMaterial("generated://night-city/" + name, m);
        };
        const u64 asphalt = material("Asphalt", { 0.09f, 0.09f, 0.10f }, 0.55f), pavement = material("Pavement", { 0.35f, 0.34f, 0.33f }, 0.85f);
        const u64 walls[4] = { material("Brick", { 0.42f, 0.20f, 0.15f }, 0.9f), material("Concrete", { 0.45f, 0.45f, 0.44f }, 0.8f),
                               material("Plaster", { 0.60f, 0.54f, 0.44f }, 0.85f), material("Slate", { 0.20f, 0.23f, 0.28f }, 0.4f) };
        const u64 paint[3] = { material("Car Red", { 0.55f, 0.04f, 0.03f }, 0.35f), material("Car White", { 0.75f, 0.75f, 0.75f }, 0.35f), material("Car Blue", { 0.05f, 0.12f, 0.40f }, 0.35f) };
        const u64 metal = material("Pole", { 0.30f, 0.30f, 0.32f }, 0.5f, 1.0f);
        const Vec3 neon[6] = { { 1.0f, 0.12f, 0.10f }, { 0.10f, 0.55f, 1.0f }, { 1.0f, 0.25f, 0.75f }, { 0.15f, 1.0f, 0.45f }, { 1.0f, 0.55f, 0.10f }, { 0.55f, 0.25f, 1.0f } };
        u64 signs[6];
        for (u32 i = 0; i < 6; ++i) signs[i] = material(std::format("Neon {}", i), neon[i] * 0.2f, 0.6f, 0.0f, neon[i], 6.0f);

        const EntityId city = m_scene.createEntity("City"), lamps = m_scene.createEntity("City Lights");
        auto box = [&](const char* name, u64 mat, const Vec3& pos, const Vec3& scale) {
            const EntityId e = createPrimitive(name, assets.cube, mat, city);
            m_scene.transform(e).position = pos;
            m_scene.transform(e).scale    = scale;
        };
        u32 placed = 0;
        auto light = [&](const Vec3& pos, const Vec3& color, f32 intensity, f32 range, bool spot) -> EntityId {
            if (placed >= lightCount) return ecs::kNullEntity;
            ++placed;
            const EntityId e = m_scene.createEntity("City Light", lamps);
            auto& l     = m_scene.registry().emplace<LightComponent>(e);
            l.type      = spot ? LightType::Spot : LightType::Point;
            l.color     = color;
            l.intensity = intensity;
            l.range     = range;
            l.innerConeDegrees = 40.0f;
            l.outerConeDegrees = 62.0f;
            m_scene.transform(e).position = pos;
            if (spot) m_scene.transform(e).rotation = Quat::fromAxisAngle({ 1, 0, 0 }, 90.0f * kDegToRad);
            return e;
        };

        constexpr i32 kBlocks = 14;
        constexpr f32 kPitch = 32.0f, kBlock = 22.0f;  // 10 m streets
        const f32 half = kBlocks * kPitch * 0.5f;
        const EntityId ground = createPrimitive("Street", assets.plane, asphalt, city);
        m_scene.transform(ground).scale = { half * 2.0f + 40.0f, 1.0f, half * 2.0f + 40.0f };
        struct Building { Vec3 center, size; };
        std::vector<Building> buildings;
        for (i32 bz = 0; bz < kBlocks; ++bz)
            for (i32 bx = 0; bx < kBlocks; ++bx)
            {
                const Vec3 c{ (static_cast<f32>(bx) + 0.5f) * kPitch - half, 0.0f, (static_cast<f32>(bz) + 0.5f) * kPitch - half };
                box("Pavement", pavement, c + Vec3{ 0, 0.075f, 0 }, { kBlock, 0.15f, kBlock });
                for (i32 q = 0; q < 4; ++q)  // four buildings per block, set back 2.5 m from the kerb
                {
                    const Vec3 size{ 7.6f, 8.0f + std::floor(rnd() * 7.0f) * 3.5f, 7.6f };
                    const Vec3 p = c + Vec3{ (q & 1) != 0 ? 4.7f : -4.7f, size.y * 0.5f + 0.15f, (q & 2) != 0 ? 4.7f : -4.7f };
                    box("Building", walls[static_cast<u32>(rnd() * 3.999f)], p, size);
                    buildings.push_back({ p, size });
                }
                for (i32 k = 0; k < 4; ++k)  // lamp posts at the kerb, one per side
                {
                    const f32 s = kBlock * 0.5f - 0.5f, along = (rnd() - 0.5f) * 14.0f;
                    const Vec3 p = c + (k == 0 ? Vec3{ along, 0, s } : k == 1 ? Vec3{ along, 0, -s } : k == 2 ? Vec3{ s, 0, along } : Vec3{ -s, 0, along });
                    const Vec3 out = k == 0 ? Vec3{ 0, 0, 1 } : k == 1 ? Vec3{ 0, 0, -1 } : k == 2 ? Vec3{ 1, 0, 0 } : Vec3{ -1, 0, 0 };
                    box("Lamp Post", metal, p + Vec3{ 0, 2.65f, 0 }, { 0.12f, 5.0f, 0.12f });
                    box("Lamp Arm", metal, p + out * 0.6f + Vec3{ 0, 5.1f, 0 }, k < 2 ? Vec3{ 0.12f, 0.1f, 1.3f } : Vec3{ 1.3f, 0.1f, 0.12f });
                    light(p + out * 1.1f + Vec3{ 0, 4.95f, 0 }, { 1.0f, 0.78f, 0.50f }, 30.0f, 14.0f, true);
                    // a parked car and a stall for shadows
                    const Vec3 side = k < 2 ? Vec3{ 1, 0, 0 } : Vec3{ 0, 0, 1 };
                    const Vec3 car = p + out * 1.8f + side * (3.0f + rnd() * 3.0f);
                    const u64 cp = paint[static_cast<u32>(rnd() * 2.999f)];
                    box("Car Body", cp, car + Vec3{ 0, 0.55f, 0 }, k < 2 ? Vec3{ 4.2f, 0.7f, 1.8f } : Vec3{ 1.8f, 0.7f, 4.2f });
                    box("Car Cabin", cp, car + Vec3{ 0, 1.2f, 0 }, k < 2 ? Vec3{ 2.2f, 0.6f, 1.6f } : Vec3{ 1.6f, 0.6f, 2.2f });
                    box("Stall", walls[k], p - side * (2.0f + rnd() * 2.0f) - out * 0.4f + Vec3{ 0, 0.65f, 0 }, { 0.9f, 1.0f, 0.9f });
                }
            }
        // Moving parts for motion tests (--play N): a turning searchlight over the crossing by the default test view, and a turning crate.
        if (const EntityId search = light({ 3.0f, 4.5f, -13.0f }, { 0.7f, 0.85f, 1.0f }, 60.0f, 16.0f, true); search != ecs::kNullEntity)
        {
            m_scene.transform(search).rotation = Quat::fromAxisAngle({ 1, 0, 0 }, 50.0f * kDegToRad);
            m_scene.registry().emplace<RotatorComponent>(search).degreesPerSecond = 60.0f;
        }
        const EntityId crate = createPrimitive("Turning Crate", assets.cube, walls[2], city);
        m_scene.transform(crate).position = { 1.2f, 0.75f, -14.0f };
        m_scene.transform(crate).scale    = { 1.2f, 1.2f, 1.2f };
        m_scene.registry().emplace<RotatorComponent>(crate).degreesPerSecond = 40.0f;
        for (u32 i = 0; i < 400; ++i)  // signs standing out from the facades
        {
            const Building& b = buildings[static_cast<u32>(rnd() * 0.9999f * static_cast<f32>(buildings.size()))];
            const u32 face = static_cast<u32>(rnd() * 3.999f);
            const f32 along = (rnd() - 0.5f) * 5.0f, y = 3.2f + rnd() * 3.5f, w = 1.0f + rnd() * 1.6f, h = 0.4f + rnd() * 0.7f, d = b.size.x * 0.5f + 0.12f;
            const Vec3 p = face < 2 ? Vec3{ b.center.x + along, y, b.center.z + (face == 0 ? d : -d) } : Vec3{ b.center.x + (face == 2 ? d : -d), y, b.center.z + along };
            box("Neon Sign", signs[i % 6], p, face < 2 ? Vec3{ w, h, 0.12f } : Vec3{ 0.12f, h, w });
        }
        for (u32 guard = 0; placed < lightCount && guard < lightCount * 2; ++guard)  // the rest: small coloured lights on the facades
        {
            const Building& b = buildings[static_cast<u32>(rnd() * 0.9999f * static_cast<f32>(buildings.size()))];
            const u32 face = static_cast<u32>(rnd() * 3.999f);
            const f32 along = (rnd() - 0.5f) * 7.0f, y = 1.0f + rnd() * rnd() * (b.size.y - 1.5f), d = b.size.x * 0.5f + 0.35f;
            const Vec3 p = face < 2 ? Vec3{ b.center.x + along, y, b.center.z + (face == 0 ? d : -d) } : Vec3{ b.center.x + (face == 2 ? d : -d), y, b.center.z + along };
            const Vec3 tint = rnd() < 0.55f ? Vec3{ 1.0f, 0.72f, 0.42f } : neon[static_cast<u32>(rnd() * 5.999f)];
            light(p, tint, 1.0f + rnd() * 3.0f, 7.0f, false);
        }
        m_scene.updateTransforms();
    }

    // T8.4 lab: 512 floor decals + 2 large ones over a wall base and a dynamic ball.
    void EditorApp::createDecalLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 40.0f, -30.0f, 0.0f });

        content::MaterialAsset floorMat{};
        floorMat.name      = "DecalLab Floor";
        floorMat.baseColor = { 0.55f, 0.53f, 0.50f };
        floorMat.roughness = 0.5f;
        const u64 floorId = assets.addMaterial("generated://decal-lab/floor", floorMat);
        const EntityId ground = createPrimitive("Floor", assets.plane, floorId);
        m_scene.transform(ground).scale = { 60.0f, 1.0f, 60.0f };
        // A wall the big decals straddle: the vertical face sits at 90 deg to the projection axis (angle fade test).
        const EntityId wall = createPrimitive("Wall", assets.cube, floorId);
        m_scene.transform(wall).position = { 0.0f, 1.0f, 6.0f };
        m_scene.transform(wall).scale    = { 8.0f, 2.0f, 1.0f };
        // Dynamic sphere (rigid body): masked out of decals by the per-instance flag.
        const EntityId ball = createPrimitive("Dynamic Ball", assets.sphere, floorId);
        m_scene.transform(ball).position = { 2.5f, 0.5f, 3.0f };
        auto& rb = m_scene.registry().emplace<RigidBodyComponent>(ball);
        rb.useGravity = false;

        const EntityId root = m_scene.createEntity("Decal Lab");
        const Vec3 palette[4] = { { 0.08f, 0.06f, 0.05f }, { 0.55f, 0.12f, 0.06f }, { 0.12f, 0.30f, 0.10f }, { 0.75f, 0.70f, 0.20f } };
        for (u32 i = 0; i < 512; ++i)  // 32 x 16 grid of splats on the floor
        {
            const EntityId d = m_scene.createEntity(std::format("Decal {}", i), root);
            auto& t = m_scene.transform(d);
            t.position = { -12.4f + static_cast<f32>(i % 32) * 0.8f, 0.0f, -6.0f + static_cast<f32>(i / 32) * 0.7f };
            t.rotation = Quat::fromEulerDegrees({ 0.0f, static_cast<f32>(i * 37 % 360), 0.0f });
            t.scale    = { 0.7f, 0.4f, 0.7f };
            auto& dc = m_scene.registry().emplace<DecalComponent>(d);
            dc.baseColor = palette[i % 4];
            dc.blendMode = (i % 5 == 0) ? DecalBlendMode::Multiply : DecalBlendMode::AlphaBlend;
            dc.sortOrder = static_cast<i32>(i % 3);
            if (i % 16 == 7) { dc.emissiveColor = { 1.0f, 0.4f, 0.1f }; dc.emissiveIntensity = 4.0f; }
        }
        // Large decals over the wall base and the ball: show the angle fade and the dynamic mask.
        for (u32 i = 0; i < 2; ++i)
        {
            const EntityId d = m_scene.createEntity(std::format("Big Decal {}", i), root);
            auto& t = m_scene.transform(d);
            t.position = i == 0 ? Vec3{ -1.5f, 0.0f, 5.5f } : Vec3{ 2.5f, 0.0f, 3.0f };
            t.scale    = { 3.0f, 3.0f, 3.0f };
            auto& dc = m_scene.registry().emplace<DecalComponent>(d);
            dc.baseColor = { 0.05f, 0.18f, 0.45f };
            dc.normalStrength = 0.8f;
            dc.sortOrder = 10;
        }
        ACH_LOG_INFO("Studio", "Decal lab: 514 decals (512 floor splats, 2 large over the wall base / dynamic ball)");
    }

    // T8.5 lab: a procedural cobblestone floor (height + normal + albedo) for parallax occlusion.
    void EditorApp::createPomLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        m_scene.registry().emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 28.0f, -40.0f, 0.0f });

        // Tiling Voronoi cobbles: 6x6 jittered cells per tile, height = edge distance (F2 - F1) dome.
        constexpr u32 kN = 256;
        constexpr i32 kCells = 6;
        const auto hash = [](u32 x, u32 y, u32 s) {
            u32 h = x * 374761393u + y * 668265263u + s * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
        };
        std::vector<f32> height(kN * kN);
        std::vector<u8> albedo(kN * kN * 4), normal(kN * kN * 4), hgt(kN * kN * 4);
        for (u32 y = 0; y < kN; ++y)
            for (u32 x = 0; x < kN; ++x)
            {
                const f32 px = (x + 0.5f) / kN * kCells, py = (y + 0.5f) / kN * kCells;
                const i32 cx = static_cast<i32>(px), cy = static_cast<i32>(py);
                f32 f1 = 1e9f, f2 = 1e9f;
                u32 id = 0;
                for (i32 oy = -1; oy <= 1; ++oy)
                    for (i32 ox = -1; ox <= 1; ++ox)
                    {
                        const u32 wx = static_cast<u32>((cx + ox + kCells) % kCells), wy = static_cast<u32>((cy + oy + kCells) % kCells);
                        const f32 fx = cx + ox + 0.15f + 0.7f * hash(wx, wy, 1), fy = cy + oy + 0.15f + 0.7f * hash(wx, wy, 2);
                        const f32 d = std::sqrt((px - fx) * (px - fx) + (py - fy) * (py - fy));
                        if (d < f1) { f2 = f1; f1 = d; id = wy * static_cast<u32>(kCells) + wx; }
                        else if (d < f2) f2 = d;
                    }
                const f32 e = std::clamp((f2 - f1) / 0.45f, 0.0f, 1.0f);
                const f32 h = std::sqrt(e * (2.0f - e)) * (0.8f + 0.2f * hash(id, 0, 3));  // rounded cap
                height[y * kN + x] = h;
                const f32 tint = 0.75f + 0.5f * hash(id, 0, 4);
                const f32 mortar = e < 0.08f ? 0.45f : 1.0f;
                const usize i = (static_cast<usize>(y) * kN + x) * 4;
                albedo[i + 0] = static_cast<u8>(std::clamp(118.0f * tint * mortar, 0.0f, 255.0f));
                albedo[i + 1] = static_cast<u8>(std::clamp(110.0f * tint * mortar, 0.0f, 255.0f));
                albedo[i + 2] = static_cast<u8>(std::clamp(100.0f * tint * mortar, 0.0f, 255.0f));
                albedo[i + 3] = 255;
                hgt[i + 0] = hgt[i + 1] = hgt[i + 2] = static_cast<u8>(h * 255.0f + 0.5f);
                hgt[i + 3] = 255;
            }
        // Tangent-space normal from the height (wrapping central differences); slope matches heightScale.
        constexpr f32 kHeightScale = 0.04f;
        for (u32 y = 0; y < kN; ++y)
            for (u32 x = 0; x < kN; ++x)
            {
                const f32 dhdu = (height[y * kN + (x + 1) % kN] - height[y * kN + (x + kN - 1) % kN]) * 0.5f * kN * kHeightScale;
                const f32 dhdv = (height[((y + 1) % kN) * kN + x] - height[((y + kN - 1) % kN) * kN + x]) * 0.5f * kN * kHeightScale;
                const Vec3 n = Vec3{ -dhdu, -dhdv, 1.0f }.normalized();
                const usize i = (static_cast<usize>(y) * kN + x) * 4;
                normal[i + 0] = static_cast<u8>((n.x * 0.5f + 0.5f) * 255.0f + 0.5f);
                normal[i + 1] = static_cast<u8>((n.y * 0.5f + 0.5f) * 255.0f + 0.5f);
                normal[i + 2] = static_cast<u8>((n.z * 0.5f + 0.5f) * 255.0f + 0.5f);
                normal[i + 3] = 255;
            }

        content::MaterialAsset cobble{};
        cobble.name             = "Cobblestone";
        cobble.roughness        = 0.85f;
        cobble.uvScale          = 10.0f;  // 20 m floor -> 2 m tiles of 6x6 cobbles
        cobble.heightScale      = kHeightScale;
        if (m_options.statuePolished)  // T17.2: wet looking small stones, the worst case for normal maps in the distance
        {
            cobble.roughness   = 0.15f;
            cobble.uvScale     = 40.0f;
            cobble.heightScale = 0.0f;
        }
        cobble.baseColorTexture.id = assets.addTexture("generated://pom-lab/cobble_albedo", "CobbleAlbedo", albedo.data(), kN, kN, true);
        cobble.normalTexture.id    = assets.addTexture("generated://pom-lab/cobble_normal", "CobbleNormal", normal.data(), kN, kN, false);
        cobble.heightTexture.id    = assets.addTexture("generated://pom-lab/cobble_height", "CobbleHeight", hgt.data(), kN, kN, false);
        const u64 cobbleId = assets.addMaterial("generated://pom-lab/cobble", cobble);
        const EntityId ground = createPrimitive("Cobblestone Floor", assets.plane, cobbleId);
        m_scene.transform(ground).scale = { 20.0f, 1.0f, 20.0f };
        // A reference cube for scale (1 m).
        content::MaterialAsset refMat{};
        refMat.name = "Reference";
        const EntityId cube = createPrimitive("1 m Cube", assets.cube, assets.addMaterial("generated://pom-lab/ref", refMat));
        m_scene.transform(cube).position = { 1.5f, 0.5f, -3.0f };
        ACH_LOG_INFO("Studio", "POM lab: 20 m cobblestone floor, heightScale {} (tile 2 m)", kHeightScale);
    }

    // T8.3 lab: a clear glass sphere, a tinted window and a frosted pane in front of coloured
    // pillars, with volumetric fog, clouds and the physical sky behind them.
    void EditorApp::createTranslucencyLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.volumetricFog    = true;
        ec.heightFogDensity = 0.02f;
        ec.volumetricClouds = true;
        ec.cloudCoverage    = 0.55f;

        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 28.0f, -35.0f, 0.0f });

        content::MaterialAsset floorMat{};
        floorMat.name      = "TrLab Floor";
        floorMat.baseColor = { 0.35f, 0.33f, 0.30f };
        floorMat.roughness = 0.85f;
        const EntityId ground = createPrimitive("Floor", assets.plane, assets.addMaterial("generated://translucency-lab/floor", floorMat));
        m_scene.transform(ground).scale = { 80.0f, 1.0f, 80.0f };

        const EntityId root = m_scene.createEntity("Translucency Lab");
        // Coloured pillars behind the glass: make refraction and tint visible.
        const Vec3 colors[4] = { { 0.8f, 0.1f, 0.08f }, { 0.9f, 0.75f, 0.1f }, { 0.1f, 0.55f, 0.15f }, { 0.1f, 0.25f, 0.85f } };
        for (u32 i = 0; i < 4; ++i)
        {
            content::MaterialAsset pm{};
            pm.name      = std::format("TrLab Pillar {}", i);
            pm.baseColor = colors[i];
            pm.roughness = 0.6f;
            const EntityId p = createPrimitive(std::format("Pillar {}", i), assets.cube, assets.addMaterial(std::format("generated://translucency-lab/pillar{}", i), pm), root);
            m_scene.transform(p).position = { -3.0f + 2.0f * static_cast<f32>(i), 1.5f, 4.0f };
            m_scene.transform(p).scale    = { 0.5f, 3.0f, 0.5f };
        }

        const u64 hiSphere = assets.addMesh("generated://translucency-lab/hires_sphere", "HiResSphere", content::primitives::sphere(64, 40));
        content::MaterialAsset glass{};
        glass.name                = "Glass";
        glass.translucent         = true;
        glass.baseColor           = { 0.95f, 0.97f, 1.0f };
        glass.opacity             = 0.05f;
        glass.roughness           = 0.04f;
        glass.refractionThickness = 0.25f;
        const EntityId sphere = createPrimitive("Glass Sphere", hiSphere, assets.addMaterial("generated://translucency-lab/glass", glass), root);
        m_scene.transform(sphere).position = { -1.6f, 1.3f, 0.0f };
        m_scene.transform(sphere).scale    = { 2.2f, 2.2f, 2.2f };

        content::MaterialAsset tint = glass;
        tint.name                = "Tinted Window";
        tint.baseColor           = { 0.25f, 0.75f, 0.55f };
        tint.opacity             = 0.35f;
        tint.refractionThickness = 0.01f;
        const EntityId window = createPrimitive("Tinted Window", assets.cube, assets.addMaterial("generated://translucency-lab/tinted", tint), root);
        m_scene.transform(window).position = { 1.4f, 1.6f, 0.5f };
        m_scene.transform(window).scale    = { 2.0f, 2.6f, 0.04f };

        content::MaterialAsset frost = glass;
        frost.name                = "Frosted Pane";
        frost.opacity             = 0.15f;
        frost.roughness           = 0.6f;
        frost.refractionThickness = 0.02f;
        const EntityId pane = createPrimitive("Frosted Pane", assets.cube, assets.addMaterial("generated://translucency-lab/frosted", frost), root);
        m_scene.transform(pane).position = { 3.6f, 1.6f, 1.5f };
        m_scene.transform(pane).scale    = { 1.4f, 2.6f, 0.04f };

        // Premultiplied-alpha smoke behind the window: exercises --particle-oit (WBOIT).
        const EntityId smoke = createPrimitive("Smoke Emitter", assets.sphere, assets.addMaterial("generated://translucency-lab/emitter", content::MaterialAsset{}), root);
        m_scene.transform(smoke).position = { 1.2f, 0.3f, 2.2f };
        m_scene.transform(smoke).scale    = { 0.2f, 0.2f, 0.2f };
        auto& pe = m_scene.registry().emplace<ParticleEmitterComponent>(smoke);
        pe.additive          = false;
        pe.emissionRate      = 90.0f;
        pe.colorStart        = { 0.9f, 0.5f, 0.2f };
        pe.colorEnd          = { 0.25f, 0.25f, 0.3f };
        pe.emissiveIntensity = 1.0f;
        pe.curlNoiseStrength = 1.2f;
    }

    // T13.1: the procedural creature in a studio: a soft key light, a cool rim light from behind and a low sun.
    EntityId EditorApp::createClothBanner(const Vec3& position, f32 yawDegrees, const char* material)
    {
        (void)world::loadBuiltinCreature(*m_assets, content::AssetDatabase::idFromPath(world::kClothSheetMesh));
        (void)world::loadBuiltinCreature(*m_assets, content::AssetDatabase::idFromPath(material));
        const EntityId e = createPrimitive("Banner", content::AssetDatabase::idFromPath(world::kClothSheetMesh), content::AssetDatabase::idFromPath(material));
        m_scene.registry().emplace<ClothComponent>(e).pinned = 0.0f;
        m_scene.transform(e).position = position;
        m_scene.transform(e).rotation = Quat::fromEulerDegrees({ 0.0f, yawDegrees, 0.0f });
        return e;
    }

    // T13.6 --face-demo: a face driven by a script alone. Moods follow each other, it talks in between, blinks and looks around.
    static constexpr const char* kFaceScript = R"(
fn bump(x) { return clamp(1.0 - abs(x), 0.0, 1.0); }
fn ease(x) { return x * x * (3.0 - 2.0 * x); }
fn mood(t, i) {
    var x = t - i * 2.4 - 1.2;
    return ease(clamp(bump(x / 1.5) * 2.2, 0.0, 1.0));
}
fn onUpdate(dt) {
    var t = time();
    var c = t - floor(t / 14.4) * 14.4;

    var smile = mood(c, 1.0); var anger = mood(c, 2.0); var wonder = mood(c, 3.0); var sad = mood(c, 4.0);
    var talk = mood(c, 0.0) + mood(c, 5.0);

    var vowel = 0.5 + 0.5 * sin(t * 17.0) * sin(t * 5.3 + 1.0);
    setMorph("Jaw Open", talk * vowel * 0.75 + wonder * 0.55 + anger * 0.25);
    setMorph("Pucker", talk * clamp(sin(t * 7.1), 0.0, 1.0) * 0.8 + wonder * 0.35);
    setMorph("Wide", talk * clamp(sin(t * 7.1 + 3.1), 0.0, 1.0) * 0.8);
    setMorph("Smile", smile);
    setMorph("Squint", smile * 0.5);
    setMorph("Snarl", anger);
    setMorph("Brow Down", anger);
    setMorph("Brow Up", wonder + sad * 0.3);
    setMorph("Frown", sad);

    var b = t - floor(t / 3.7) * 3.7;
    var shut = clamp(bump((b - 0.15) / 0.13) * 1.6, 0.0, 1.0);
    setMorph("Blink L", shut);
    setMorph("Blink R", shut);

    var turn = sin(t * 0.55) * 1.6;
    lookAt(getPos() + vec3(turn, 1.52 + 0.35 * sin(t * 0.8), 1.8), 1.0);
}
)";

    void EditorApp::createCreatureDemoScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.ambientIntensity = 0.45f;
        ec.fogDensity       = 0.0f;
        ec.volumetricFog    = false;
        ec.volumetricClouds = false;

        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 32.0f, 128.0f, 0.0f });
        m_scene.registry().get<LightComponent>(sun).color     = { 1.0f, 0.93f, 0.84f };
        m_scene.registry().get<LightComponent>(sun).intensity = 3.2f;

        const auto panel = [&](const char* name, const Vec3& at, const Vec3& target, f32 w, f32 h, const Vec3& color, f32 intensity) {
            const EntityId e = createLight(LightType::Rect);
            m_scene.name(e) = name;
            const Vec3 d = (target - at).normalized();
            m_scene.transform(e).position = at;
            m_scene.transform(e).rotation = Quat::fromEulerDegrees({ -std::asin(d.y) * 180.0f / kPi, std::atan2(d.x, d.z) * 180.0f / kPi, 0.0f });
            auto& l = m_scene.registry().get<LightComponent>(e);
            l.color = color; l.intensity = intensity; l.width = w; l.height = h; l.range = 14.0f;
        };
        panel("Key Light", { -1.5f, 2.35f, 1.9f }, { 0.0f, 1.45f, 0.0f }, 0.9f, 1.2f, { 1.0f, 0.95f, 0.88f }, 9.0f);
        panel("Rim Light", { 1.7f, 2.2f, -1.6f }, { 0.0f, 1.45f, 0.0f }, 0.5f, 1.6f, { 0.72f, 0.84f, 1.0f }, 9.0f);

        content::MaterialAsset floorMat{};
        floorMat.name      = "Creature Studio";
        floorMat.baseColor = { 0.16f, 0.155f, 0.15f };
        floorMat.roughness = 0.85f;
        const u64 studio   = assets.addMaterial("generated://creature-demo/studio", floorMat);
        const EntityId ground = createPrimitive("Studio Floor", assets.plane, studio);
        m_scene.transform(ground).scale = { 40.0f, 1.0f, 40.0f };
        const EntityId wall = createPrimitive("Studio Wall", assets.cube, studio);
        m_scene.transform(wall).position = { 0.0f, 3.0f, -5.0f };
        m_scene.transform(wall).scale    = { 24.0f, 6.0f, 0.2f };

        const EntityId standing = world::spawnCreature(m_scene, assets, { 0.0f, 0.0f, 0.0f }, 0.0f, false, m_options.clothDemo);
        const EntityId walker = world::spawnCreature(m_scene, assets, { 1.9f, 0.0f, -1.6f }, -20.0f, true, m_options.clothDemo);
        if (m_options.clothDemo)  // T13.5
        {
            (void)createClothBanner({ -2.6f, 3.1f, -2.4f }, 25.0f, world::kClothMaterial);
            (void)createClothBanner({ 3.0f, 3.1f, -3.4f }, -20.0f, world::kLinenMaterial);
            ec.cloudWindSpeed = 3.0f;
        }
        if (m_options.faceDemo || !m_options.face.empty())  // T13.6
        {
            const auto& parts = m_scene.registry().get<HierarchyComponent>(standing).children;
            if (!m_options.face.empty())
                for (const EntityId e : parts) m_scene.registry().emplace<MorphComponent>(e).weights = m_options.face;
            if (m_options.faceDemo) m_scene.registry().emplace<ScriptComponent>(standing).inlineSource = kFaceScript;
        }
        m_scene.name(walker) = "Creature Walking";
        if (m_options.creatureRun) ec.cloudWindSpeed = 6.0f;  // a breeze

        if (m_options.crowd > 0)  // T13.7
        {
            m_scene.destroyEntity(standing);
            m_scene.destroyEntity(walker);
            m_scene.destroyEntity(wall);
            if (auto* wet = assets.material(studio)) wet->roughness = 0.10f;
            const u32 columns = (std::max)(1u, static_cast<u32>(std::ceil(std::sqrt(static_cast<f32>(m_options.crowd) * 2.0f))));
            for (u32 i = 0; i < m_options.crowd; ++i)
            {
                const u32 row = i / columns, column = i % columns, h = i * 2654435761u;
                const f32 a = static_cast<f32>(h >> 24) / 255.0f, b = static_cast<f32>((h >> 16) & 255u) / 255.0f, c = static_cast<f32>((h >> 8) & 255u) / 255.0f;
                const Vec3 at{ (static_cast<f32>(column) - 0.5f * static_cast<f32>(columns - 1)) * 1.45f + (a - 0.5f) * 0.5f, 0.0f, -static_cast<f32>(row) * 1.9f - b * 0.7f };
                const EntityId one = world::spawnCreature(m_scene, assets, at, (c - 0.5f) * 50.0f, i % 5 != 0, false);
                for (const EntityId part : m_scene.registry().get<HierarchyComponent>(one).children)
                    if (auto* s = m_scene.registry().tryGet<SkinnedMeshComponent>(part)) { s->playRate = 0.8f + 0.5f * a; s->animTime = b * 3.0f; }
            }
            m_scene.updateTransforms();
            m_viewports[0].camera.position = { 0.0f, 1.9f, 5.2f };
            m_viewports[0].camera.yaw      = kPi;
            m_viewports[0].camera.pitch    = -0.16f;
            return;
        }

        m_scene.updateTransforms();
        m_viewports[0].camera.position = { -0.10f, 1.55f, 0.62f };
        m_viewports[0].camera.yaw      = kPi - 0.10f;
        m_viewports[0].camera.pitch    = -0.06f;
    }

    void EditorApp::createSssLabScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.ambientIntensity = 0.20f;
        ec.fogDensity       = 0.0f;
        ec.volumetricFog    = false;
        ec.volumetricClouds = false;

        // Side-back-right sun: creates a crisp shadow terminator across the test sphere/head,
        // casts a sharp bar shadow onto the sphere, and backlights the thin ear planes.
        const EntityId sun = createLight(LightType::Directional);
        m_scene.name(sun) = "Sun";
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 18.0f, -122.0f, 0.0f });
        {
            auto& l = m_scene.registry().get<LightComponent>(sun);
            l.color     = { 1.0f, 0.95f, 0.88f };
            l.intensity = 5.5f;
        }

        // Studio floor
        content::MaterialAsset floorMat{};
        floorMat.name      = "SssLab Floor";
        floorMat.baseColor = { 0.14f, 0.14f, 0.16f };
        floorMat.roughness = 0.82f;
        const u64 floorId  = assets.addMaterial("generated://sss-lab/floor", floorMat);
        const EntityId ground = createPrimitive("Studio Floor", assets.plane, floorId);
        m_scene.transform(ground).scale = { 60.0f, 1.0f, 60.0f };

        // High-res sphere for smooth SSS terminators
        const u64 hiSphere = assets.addMesh("generated://sss-lab/hires_sphere", "HiResSphere", content::primitives::sphere(64, 40));

        // 1. Skin / warm alabaster Subsurface material (strong red scatter, short green/blue scatter)
        content::MaterialAsset skinMat{};
        skinMat.name             = "Skin_Subsurface";
        skinMat.shadingModel     = content::ShadingModel::Subsurface;
        skinMat.baseColor        = { 0.88f, 0.72f, 0.62f };
        skinMat.metallic         = 0.0f;
        skinMat.roughness        = 0.38f;
        skinMat.subsurfaceColor  = { 0.96f, 0.16f, 0.06f };
        skinMat.subsurfaceRadius = 0.85f;
        const u64 skinId = assets.addMaterial("generated://sss-lab/skin", skinMat);

        // 2. Dark matte occluder material (casts crisp shadow edge onto the SSS sphere)
        content::MaterialAsset occMat{};
        occMat.name      = "Shadow_Occluder";
        occMat.baseColor = { 0.10f, 0.10f, 0.12f };
        occMat.roughness = 0.75f;
        const u64 occId  = assets.addMaterial("generated://sss-lab/occluder", occMat);

        // 3. Procedural gradient thickness texture (R: 0.0 thin left -> 1.0 thick right)
        constexpr u32 kTexW = 64, kTexH = 64;
        std::vector<u8> thickRgba(static_cast<usize>(kTexW) * kTexH * 4, 255);
        for (u32 y = 0; y < kTexH; ++y)
        {
            for (u32 x = 0; x < kTexW; ++x)
            {
                const u8 v = static_cast<u8>(std::clamp(static_cast<f32>(x) / (kTexW - 1), 0.0f, 1.0f) * 255.0f + 0.5f);
                const usize i = (static_cast<usize>(y) * kTexW + x) * 4;
                thickRgba[i + 0] = v;
                thickRgba[i + 1] = v;
                thickRgba[i + 2] = v;
                thickRgba[i + 3] = 255;
            }
        }
        const u64 thickTexId = assets.addTexture("generated://sss-lab/thickness_grad", "ThicknessGradient",
                                                 thickRgba.data(), kTexW, kTexH, false);
        content::MaterialAsset thickTexMat = skinMat;
        thickTexMat.name             = "Ear_ThicknessMap";
        thickTexMat.thicknessTexture.id = thickTexId;
        const u64 thickTexMatId = assets.addMaterial("generated://sss-lab/ear_thickness_map", thickTexMat);

        // 4. Backlit TwoSidedFoliage leaf material (shadow-map thickness transmission)
        content::MaterialAsset leafMat{};
        leafMat.name             = "Leaf_Foliage";
        leafMat.shadingModel     = content::ShadingModel::TwoSidedFoliage;
        leafMat.baseColor        = { 0.18f, 0.48f, 0.10f };
        leafMat.roughness        = 0.48f;
        leafMat.subsurfaceColor  = { 0.78f, 0.96f, 0.16f };
        leafMat.subsurfaceRadius = 0.90f;
        const u64 leafId = assets.addMaterial("generated://sss-lab/leaf", leafMat);

        const EntityId root = m_scene.createEntity("SSS Lab");

        // Left: Large test sphere with sharp cast shadow bar across its lit face
        const EntityId sphere = createPrimitive("SSS Sphere", hiSphere, skinId, root);
        m_scene.transform(sphere).position = { -1.85f, 1.35f, 0.0f };
        m_scene.transform(sphere).scale    = { 1.85f, 1.85f, 1.85f };

        const EntityId bar = createPrimitive("Shadow Edge Bar", assets.cube, occId, root);
        m_scene.transform(bar).position = { -0.75f, 1.65f, 0.72f };
        m_scene.transform(bar).scale    = { 0.10f, 2.20f, 0.10f };

        // Center: Stylized sculpted test head with thin backlit ears + nose ridge
        const EntityId headGroup = m_scene.createEntity("SSS Head");
        m_scene.setParent(headGroup, root);
        m_scene.transform(headGroup).position = { 0.45f, 1.35f, 0.0f };

        const EntityId cranium = createPrimitive("Head Cranium", hiSphere, skinId, headGroup);
        m_scene.transform(cranium).scale = { 1.05f, 1.35f, 1.15f };

        const EntityId neck = createPrimitive("Head Neck", assets.cylinder, skinId, headGroup);
        m_scene.transform(neck).position = { 0.0f, -0.82f, 0.06f };
        m_scene.transform(neck).scale    = { 0.48f, 0.85f, 0.48f };

        const EntityId nose = createPrimitive("Head Nose", assets.cone, skinId, headGroup);
        m_scene.transform(nose).position = { 0.0f, -0.02f, -0.58f };
        m_scene.transform(nose).rotation = Quat::fromEulerDegrees({ -78.0f, 0.0f, 0.0f });
        m_scene.transform(nose).scale    = { 0.24f, 0.36f, 0.24f };

        // Thin 2.2 cm ear slabs on both sides of the head -> backlit by the sun!
        const EntityId leftEar = createPrimitive("Head Ear Left", hiSphere, skinId, headGroup);
        m_scene.transform(leftEar).position = { -0.58f, 0.02f, 0.02f };
        m_scene.transform(leftEar).rotation = Quat::fromEulerDegrees({ 0.0f, 18.0f, 0.0f });
        m_scene.transform(leftEar).scale    = { 0.28f, 0.46f, 0.035f };

        const EntityId rightEar = createPrimitive("Head Ear Right", hiSphere, skinId, headGroup);
        m_scene.transform(rightEar).position = { 0.58f, 0.02f, 0.02f };
        m_scene.transform(rightEar).rotation = Quat::fromEulerDegrees({ 0.0f, -18.0f, 0.0f });
        m_scene.transform(rightEar).scale    = { 0.28f, 0.46f, 0.035f };

        // Right-front: Backlit thin ear-like plane (zero-thickness plane facing camera, sun behind)
        // with an opaque pillar behind its left third to prove shadow-map thickness occlusion.
        const EntityId earPlane = createPrimitive("Backlit Ear Plane", assets.plane, skinId, root);
        m_scene.transform(earPlane).position = { 2.35f, 1.35f, 0.0f };
        m_scene.transform(earPlane).rotation = Quat::fromEulerDegrees({ -90.0f, 0.0f, 0.0f });
        m_scene.transform(earPlane).scale    = { 1.15f, 1.0f, 1.45f };

        const EntityId earOcc = createPrimitive("Backlight Occluder Pillar", assets.cube, occId, root);
        m_scene.transform(earOcc).position = { 2.65f, 1.35f, 1.10f };
        m_scene.transform(earOcc).scale    = { 0.38f, 2.40f, 0.38f };

        // Far-right top: Backlit thickness-map gradient plane (thin left -> thick right)
        const EntityId thickPlane = createPrimitive("Thickness Map Plane", assets.plane, thickTexMatId, root);
        m_scene.transform(thickPlane).position = { 3.75f, 1.85f, 0.0f };
        m_scene.transform(thickPlane).rotation = Quat::fromEulerDegrees({ -90.0f, 0.0f, 0.0f });
        m_scene.transform(thickPlane).scale    = { 0.95f, 1.0f, 0.85f };

        // Far-right bottom: Backlit thin leaf plane (TwoSidedFoliage shadow-map thickness)
        const EntityId leafPlane = createPrimitive("Backlit Leaf Plane", assets.plane, leafId, root);
        m_scene.transform(leafPlane).position = { 3.75f, 0.82f, 0.0f };
        m_scene.transform(leafPlane).rotation = Quat::fromEulerDegrees({ -90.0f, 0.0f, 0.0f });
        m_scene.transform(leafPlane).scale    = { 0.95f, 1.0f, 0.85f };

        const EntityId cam = m_scene.createEntity("Main Camera");
        m_scene.registry().emplace<CameraComponent>(cam).primary = true;
        m_scene.transform(cam).position = { 0.65f, 1.55f, -5.2f };

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { 0.65f, 1.55f, -5.2f };
        m_viewports[0].camera.yaw      = 0.0f;
        m_viewports[0].camera.pitch    = -0.04f;
        notify("Loaded Phase 8 (T8.2) SSS Lab (Burley SSSS + shadow-map & texture backlit transmission)");
    }

    void EditorApp::createWhiteFurnaceScene()
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        auto& assets = *m_assets;

        // Uniform unit-radiance white furnace environment (no sun, no fog, no AO, no DDGI)
        const EntityId env = m_scene.createEntity("Environment");
        auto& ec = m_scene.registry().emplace<EnvironmentComponent>(env);
        ec.physicalSky      = false;
        ec.volumetricFog    = false;
        ec.volumetricClouds = false;
        ec.skyZenith        = { 1.0f, 1.0f, 1.0f };
        ec.skyHorizon       = { 1.0f, 1.0f, 1.0f };
        ec.ground           = { 1.0f, 1.0f, 1.0f };
        ec.ambientIntensity = 1.0f;
        ec.exposureEV       = 0.0f;
        ec.fogDensity       = 0.0f;

        const EntityId group = m_scene.createEntity("White Furnace Spheres");
        struct Case { const char* name; content::ShadingModel model; f32 metallic; f32 rough; f32 coat; f32 coatR; f32 sheenR; f32 aniso; f32 sssR; };
        const Case cases[] = {
            { "WF_Standard_Diel",   content::ShadingModel::Standard,        0.0f, 0.45f, 0.0f, 0.05f, 0.5f, 0.0f, 0.0f },
            { "WF_Standard_Metal",  content::ShadingModel::Standard,        1.0f, 0.35f, 0.0f, 0.05f, 0.5f, 0.0f, 0.0f },
            { "WF_ClearCoat",       content::ShadingModel::ClearCoat,       0.0f, 0.65f, 1.0f, 0.05f, 0.5f, 0.0f, 0.0f },
            { "WF_Cloth",           content::ShadingModel::Cloth,           0.0f, 0.85f, 0.0f, 0.05f, 0.2f, 0.0f, 0.0f },
            { "WF_Anisotropic",     content::ShadingModel::Anisotropic,     1.0f, 0.35f, 0.0f, 0.05f, 0.5f, 0.85f, 0.0f },
            { "WF_Subsurface",      content::ShadingModel::Subsurface,      0.0f, 0.45f, 0.0f, 0.05f, 0.5f, 0.0f, 1.0f },
            { "WF_TwoSidedFoliage", content::ShadingModel::TwoSidedFoliage, 0.0f, 0.45f, 0.0f, 0.05f, 0.5f, 0.0f, 1.0f },
        };
        const int n = static_cast<int>(std::size(cases));
        for (int i = 0; i < n; ++i)
        {
            const Case& c = cases[i];
            content::MaterialAsset m{};
            m.name               = c.name;
            m.shadingModel       = c.model;
            m.baseColor          = { 1.0f, 1.0f, 1.0f };
            m.metallic           = c.metallic;
            m.roughness          = c.rough;
            m.clearCoat          = c.coat;
            m.clearCoatRoughness = c.coatR;
            m.sheenColor         = { 1.0f, 1.0f, 1.0f };
            m.sheenRoughness     = c.sheenR;
            m.anisotropy         = c.aniso;
            m.subsurfaceColor    = { 1.0f, 1.0f, 1.0f };
            m.subsurfaceRadius   = c.sssR;
            const u64 mid = assets.addMaterial(std::format("generated://white-furnace/{}", i), m);
            const EntityId e = createPrimitive(c.name, assets.sphere, mid, group);
            m_scene.transform(e).position = { (i - (n - 1) * 0.5f) * 1.65f, 1.5f, 0.0f };
            m_scene.transform(e).scale    = { 1.35f, 1.35f, 1.35f };
        }

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { 0.0f, 1.5f, -8.5f };
        m_viewports[0].camera.yaw      = 0.0f;
        m_viewports[0].camera.pitch    = 0.0f;
        notify("Loaded White-Furnace Energy Conservation Test");
    }

    void EditorApp::newScene()
    {
        if (m_stage) { closeClass(true); if (m_stage) return; }
        if (m_playing) stop();
        beginEdit("New Scene");
        dropCutPreview();
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        createStarterScene();
        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        notify("New scene");
    }

    std::string EditorApp::serializeDocument(bool pretty) const
    {
        JsonValue::Object doc;
        withoutCutPreview([&] { doc = m_scene.serializeDocument(&m_assets->resolver(), &m_jobs); });
        doc["materialGraphs"] = content::serializeMaterialGraphs(*m_assets);
        doc["materials"]      = m_assets->serializeMaterials();
        return json::write(JsonValue(std::move(doc)), pretty);
    }

    bool EditorApp::loadDocument(const std::string& text)
    {
        auto parsed = JsonValue::parse(text);
        if (!parsed)
        {
            ACH_LOG_ERROR("Studio", "Scene parse error: {}", parsed.error());
            return false;
        }
        forgetCutPreview();
        content::deserializeMaterialGraphs(*m_assets, (*parsed)["materialGraphs"]);
        m_assets->deserializeMaterials((*parsed)["materials"]);
        if (!m_scene.deserializeDocument(*parsed, &m_assets->resolver())) return false;
        content::syncSceneGarments(m_scene, *m_assets);  // T23.2: restore split bodies & recipe truth on open/undo/stop
        return true;
    }

    bool EditorApp::saveScene(const std::string& path)
    {
        if (m_stage) return saveClass();
        if (m_playing) stop();
        const std::string text = serializeDocument(true);
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(text.data(), static_cast<std::streamsize>(text.size())))
        {
            notify(std::format("Failed to save {}", path));
            ACH_LOG_ERROR("Studio", "Failed to save {}", path);
            return false;
        }
        world::saveTerrainEdits(m_scene, path);
        saveRigs();  // T23.3
        saveGarments();  // T23.2
        saveClips();  // T22.2
        saveInterfaces();  // T24.4
        saveStories();     // T24.3
        saveEffects();     // T25.5
        saveWeather();     // T26.1
        saveSounds();      // T25.6
        saveSprites();     // T25.7
        saveLanguages();   // T25.10
        m_scenePath = path;
        m_dirty = false;
        notify(std::format("Saved {}", levelPath()));
        ACH_LOG_INFO("Studio", "Saved scene {} ({} entities, {} bytes)", path, m_scene.entityCount(), text.size());
        return true;
    }

    bool EditorApp::loadScene(const std::string& path)
    {
        if (m_stage) { closeClass(true); if (m_stage) return false; }
        if (m_playing) stop();
        const std::string text = readFile(path);
        if (text.empty())
        {
            notify(std::format("Cannot read {}", path));
            ACH_LOG_ERROR("Studio", "Cannot read {}", path);
            return false;
        }
        if (!loadDocument(text)) return false;
        world::loadTerrainEdits(m_scene, path);
        m_selected = ecs::kNullEntity;
        m_scenePath = path;
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_undo.clear();
        m_redo.clear();
        m_transactionOpen = false;
        m_clean = takeSnapshot("Load");
        m_dirty = false;
        notify(std::format("Opened {}", std::filesystem::path(path).filename().string()));
        ACH_LOG_INFO("Studio", "Loaded scene {} ({} entities)", path, m_scene.entityCount());
        return true;
    }

    EntityId EditorApp::instantiate(const content::ImportedScene& imported, u32 node, EntityId parent)
    {
        const content::ImportedNode& n = imported.nodes[node];
        const EntityId e = m_scene.createEntity(n.name.empty() ? std::format("Node {}", node) : n.name, parent);
        TransformComponent& t = m_scene.transform(e);
        t.position = n.translation;
        t.rotation = n.rotation;
        t.scale    = n.scale;
        if (n.primitives.size() == 1)
        {
            auto& mr = m_scene.registry().emplace<MeshRendererComponent>(e);
            mr.mesh.id     = n.primitives[0].first;
            mr.material.id = n.primitives[0].second ? n.primitives[0].second : m_assets->defaultMaterial;
            if (n.skeletonId != 0)
            {
                auto& sk = m_scene.registry().emplace<SkinnedMeshComponent>(e);
                sk.skeleton.id = n.skeletonId;
                if (!imported.animClips.empty()) { sk.clip.id = imported.animClips[0]; sk.useAnimGraph = false; }
            }
        }
        else
        {
            for (usize i = 0; i < n.primitives.size(); ++i)
            {
                const EntityId pe = createPrimitive(std::format("{} [{}]", m_scene.name(e), i), n.primitives[i].first,
                    n.primitives[i].second ? n.primitives[i].second : m_assets->defaultMaterial, e);
                if (n.skeletonId != 0)
                {
                    auto& sk = m_scene.registry().emplace<SkinnedMeshComponent>(pe);
                    sk.skeleton.id = n.skeletonId;
                    if (!imported.animClips.empty()) { sk.clip.id = imported.animClips[0]; sk.useAnimGraph = false; }
                }
            }
        }
        for (u32 c : n.children) instantiate(imported, c, e);
        return e;
    }

    void EditorApp::importGltf(const std::string& path)
    {
        const auto t0 = Clock::now();
        const content::ImportedScene imported = m_assets->importGltf(path, m_assets->contentRoot() + "Content/Animations");
        if (!imported.ok)
        {
            notify(std::format("Import failed: {}", imported.error));
            ACH_LOG_ERROR("Studio", "glTF import failed for {}: {}", path, imported.error);
            return;
        }
        beginEdit("Import glTF");
        const EntityId root = m_scene.createEntity(imported.name.empty() ? "Imported" : imported.name);
        for (u32 r : imported.roots) instantiate(imported, r, root);
        m_scene.updateTransforms();
        select(root);
        const f64 ms = std::chrono::duration<f64, std::milli>(Clock::now() - t0).count();
        notify(std::format("Imported {} ({} meshes, {} materials, {} textures) in {:.0f} ms", imported.name, imported.meshCount, imported.materialCount,
            imported.textureCount, ms));
        ACH_LOG_INFO("Studio", "Imported {}: {} nodes, {} meshes, {} materials, {} textures in {:.1f} ms", path, imported.nodes.size(), imported.meshCount,
            imported.materialCount, imported.textureCount, ms);
    }

    void EditorApp::deleteSelection()
    {
        if (!m_scene.isValid(m_selected)) return;
        const std::vector<EntityId> list = selection();  // T25.3
        if (m_stage && isSelected(m_stage->draft.root(m_scene))) { notify("This is the class itself"); return; }
        beginEdit("Delete");
        const std::string name = m_scene.name(m_selected);
        for (const EntityId e : list) if (m_scene.isValid(e)) m_scene.destroyEntity(e);
        m_selected = ecs::kNullEntity;
        m_also.clear();
        notify(list.size() > 1 ? std::format("Deleted {} things", list.size()) : std::format("Deleted {}", name));
    }

    void EditorApp::duplicateSelection()
    {
        if (!m_scene.isValid(m_selected)) return;
        const std::vector<EntityId> list = selection();  // T25.3
        if (m_stage && isSelected(m_stage->draft.root(m_scene))) { notify("This is the class itself"); return; }
        beginEdit("Duplicate");
        std::vector<EntityId> made;
        for (const EntityId e : list)
        {
            made.push_back(m_scene.duplicate(e, &m_assets->resolver()));
            if (!m_scene.registry().has<SplinePointComponent>(e)) continue;
            const auto& all = m_scene.childrenOf(m_scene.parentOf(e));  // the next point of the curve
            m_scene.placeChild(made.back(), static_cast<usize>(std::ranges::find(all, e) - all.begin()) + 1);
        }
        m_scene.updateTransforms();
        selectAll(made);
    }

    // =================================================================================
    // Undo / redo (whole-document snapshots — robust for every kind of edit) & play mode
    // =================================================================================
    Snapshot EditorApp::takeSnapshot(const char* label) const
    {
        Snapshot s{};
        s.scene     = serializeDocument(false);
        s.selection = m_scene.isValid(m_selected) ? m_scene.uuid(m_selected) : 0;
        s.label     = label;
        if (m_stage)
        {
            const content::ClassAsset* draft = m_assets->entityClass(m_stage->draft.draftId);
            if (draft) s.classHead = draft->json;
        }
        return s;
    }

    void EditorApp::restoreSnapshot(const Snapshot& s, const world::TerrainStores* of)
    {
        const world::TerrainStores terrains = of ? *of : world::openTerrainStores(m_scene);
        if (m_stage && !s.classHead.empty()) m_assets->classLibrary().setClassJson(m_stage->draft.draftId, s.classHead);
        loadDocument(s.scene);
        world::giveTerrainStores(m_scene, terrains);
        m_selected = s.selection ? m_scene.findByUuid(s.selection) : ecs::kNullEntity;
        if (!m_scene.isValid(m_selected)) m_selected = ecs::kNullEntity;
        m_gizmoDragAxis = -1;
        m_eulerCache.clear();
    }

    // Records the pre-edit state the first time something changes; consecutive changes
    // (a drag, typing) merge into one step that closes once no widget is active.
    void EditorApp::beginEdit(const char* label)
    {
        if (m_playing) return;
        m_dirty = true;
        m_scene.touch();
        if (m_transactionOpen) return;
        m_transactionOpen = true;
        Snapshot pre = m_clean;
        pre.label = label;
        m_undo.push_back(std::move(pre));
        if (m_undo.size() > kMaxUndo) m_undo.pop_front();
        m_redo.clear();
    }

    void EditorApp::endFrameTransactions()
    {
        if (!m_transactionOpen || m_ui.anyItemActive() || m_gizmoDragAxis >= 0 || m_ui.wantsKeyboard() || m_make.stroke || m_make.side >= 0) return;
        m_transactionOpen = false;
        m_clean = takeSnapshot("");
    }

    void EditorApp::undo()
    {
        if (m_playing) return;
        if (m_transactionOpen)
        {
            m_transactionOpen = false;
            m_clean = takeSnapshot("");
        }
        if (m_undo.empty()) { notify("Nothing to undo"); return; }
        Snapshot target = std::move(m_undo.back());
        m_undo.pop_back();
        Snapshot current = takeSnapshot(target.label.c_str());
        m_redo.push_back(std::move(current));
        restoreSnapshot(target);
        m_clean = takeSnapshot("");
        m_dirty = true;
        notify(std::format("Undo {}", target.label));
    }

    void EditorApp::redo()
    {
        if (m_playing || m_redo.empty()) { if (!m_playing) notify("Nothing to redo"); return; }
        Snapshot target = std::move(m_redo.back());
        m_redo.pop_back();
        Snapshot current = takeSnapshot(target.label.c_str());
        m_undo.push_back(std::move(current));
        restoreSnapshot(target);
        m_clean = takeSnapshot("");
        m_dirty = true;
        notify(std::format("Redo {}", target.label));
    }

    void EditorApp::play()
    {
        if (m_playing) return;
        if (m_transactionOpen)
        {
            m_transactionOpen = false;
            m_clean = takeSnapshot("");
        }
        { ACH_PROFILE_SCOPE("Play: snapshot"); m_playSnapshot = takeSnapshot("Play"); }
        dropCutPreview();
        if (m_stage) m_stage->draft.syncParts(*m_assets, m_scene);  // T21.3
        m_playing = true;
        m_paused  = false;
        m_playSettings = m_renderSettings;  // the game's menu can change them
        dropLevelPreviews();  // T25.4
        m_game->viewer = m_viewports[0].camera.position;
        m_game->installed = m_game->project.addOns;  // T26.14: here all of them are there
        m_game->begin(levelPath());  // T21.7
        if (m_options.net.host) m_net->askHost();  // T25.8
        else if (!m_options.net.join.empty()) m_net->askJoin(m_options.net.join);
        if (!m_options.loadSave.empty()) m_game->requestLoad(m_options.loadSave);
        notify("Play mode - edits made now are discarded on Stop (Esc)");
        ACH_LOG_INFO("Studio", "Play");
    }

    void EditorApp::updateSprites(f32 dt)
    {
        const ViewportPane& pane = m_viewports[0];
        world::SpriteEye eye{ pane.camera.position, pane.camera.forward(), pane.camera.right() };
        if (playerViews()) eye = game::eyeOf(m_players.views()[0].camera);
        else if (pane.projection == ViewportProjection::Front) eye = { DVec3(pane.orthoTarget), { 0, 0, 1 }, { 1, 0, 0 }, true };
        else if (pane.projection == ViewportProjection::Right) eye = { DVec3(pane.orthoTarget), { 1, 0, 0 }, { 0, 0, -1 }, true };
        m_sprites.update(m_scene, *m_assets, eye, dt, m_playing && !m_gameStands);
        if (m_editorFrame >= 30 && m_sprites.sprites() + m_sprites.maps() > 0) { m_spriteMsSum += m_sprites.milliseconds(); ++m_spriteFrames; }
    }

    // The viewports show what the players see.
    void EditorApp::showPlayers(f32 dt)
    {
        m_players.update(m_scene, dt, m_viewportRect.h > 1.0f ? m_viewportRect.w / m_viewportRect.h : 16.0f / 9.0f, m_game->story().shot());
        if (m_players.views().empty()) return;
        if (m_ownPanes.empty())
        {
            if (m_flying) { m_flying = false; m_window->setMouseLocked(false); }
            for (ViewportPane& p : m_viewports) { m_ownPanes.push_back({ p.camera, p.projection }); p.projection = ViewportProjection::Perspective; }
        }
        for (usize i = 0; i < m_players.views().size(); ++i)
        {
            const game::PlayerView& v = m_players.views()[i];
            ViewportPane& p = m_viewports[i];
            p.camera.position = v.camera.position; p.camera.yaw = v.camera.yaw; p.camera.pitch = v.camera.pitch; p.camera.fovDegrees = v.camera.fovDegrees; p.camera.clear = v.camera.clear;
            p.cameraCut |= v.cut;
        }
    }

    void EditorApp::stop()
    {
        if (!m_playing) return;
        if (!m_ownPanes.empty())  // T25.7
        {
            for (usize i = 0; i < m_ownPanes.size(); ++i) { m_viewports[i].camera = m_ownPanes[i].camera; m_viewports[i].projection = m_ownPanes[i].projection; m_viewports[i].cameraCut = true; }
            m_ownPanes.clear();
            m_viewTaken = false;
        }
        m_players.reset();
        m_playing = false;
        m_paused  = false;
        m_net->leave("stopped");  // T25.8
        const world::TerrainStores terrains = m_game->firstTerrains();
        m_game->end();
        if (m_game->ui().takeGraphicsChange()) m_renderSettings = m_playSettings;
        m_game->ui().options = {};  // T25.10: what was tried in the menu; the language to play in stays
        m_game->ui().options.language = m_playLanguage;
        m_game->ui().applyOptions();
        (void)game::texts().use(m_playLanguage);
        m_game->controls = m_game->project.input;
        script::scriptDebugger().stops.clear();
        script::scriptDebugger().step = false;
        restoreSnapshot(m_playSnapshot, &terrains);
        m_entities.facts.restart();
        if (m_viewTaken)
        {
            EditorCamera& c = m_viewports[0].camera;
            c.position = m_ownView.position; c.yaw = m_ownView.yaw; c.pitch = m_ownView.pitch; c.fovDegrees = m_ownView.fovDegrees; c.clear = 0.0f;
            m_viewTaken = false;
        }
        m_gameCamera.reset();
        notify("Stopped - scene restored");
        ACH_LOG_INFO("Studio", "Stop");
    }

    // Scripted check of the editor's state machinery, used by the build verification run.
    void EditorApp::runSelfTest()
    {
        u32 failures = 0;
        auto check = [&](bool ok, const char* what) {
            ACH_LOG_INFO("SelfTest", "{:<44} {}", what, ok ? "ok" : "FAILED");
            if (!ok) ++failures;
        };
        auto commit = [&]() { m_transactionOpen = false; m_clean = takeSnapshot(""); };

        check(m_renderer->oceanSelfTest(), "T12.1: FFT impulse and CPU/GPU height");
        {
            std::string partReport;
            const bool partOk = render::ParticleSystem::runSelfTests(partReport);
            check(partOk, std::format("T14.2: particle features ({})", partReport).c_str());
        }
        {
            const std::string creature = world::checkCreature();
            check(creature.empty(), std::format("Phase13 T13.1: procedural creature: closed body, charts, weights, same twice {}", creature).c_str());
            const std::string fur = world::checkFur();
            check(fur.empty(), std::format("Phase13 T13.3: fur: same twice, on the skin, chunks are patches {}", fur).c_str());
            const std::string cloth = world::checkCloth();
            check(cloth.empty(), std::format("Phase13 T13.5: cloth: one sheet, colours, tethers, normals, paint {}", cloth).c_str());
            const std::string morphs = world::checkMorphs();
            check(morphs.empty(), std::format("Phase13 T13.6: morph targets: weights, sums, normals {}", morphs).c_str());
            const std::string morphImport = world::checkMorphImport(*m_assets);
            check(morphImport.empty(), std::format("Phase13 T13.6: morph targets and their clip from glTF, sparse ones too {}", morphImport).c_str());
            const std::string face = world::checkCreatureFace();
            check(face.empty(), std::format("Phase13 T13.6: face of the creature: no tears, lids shut {}", face).c_str());
            const std::string presets = render::checkQualityPresets();
            check(presets.empty(), "T15.3: quality presets, High equals the defaults");
            if (!presets.empty()) ACH_LOG_WARN("SelfTest", "{}", presets);
            const std::string weatherTest = render::checkWeatherSystem();
            check(weatherTest.empty(), "T7.7: weather blending, wetness rise/dry and occlusion projection");
            if (!weatherTest.empty()) ACH_LOG_WARN("SelfTest", "{}", weatherTest);
            const std::string kindTest = render::checkWeatherKinds(*m_assets);  // T26.1
            check(kindTest.empty(), "T26.1: weather made in data: files, going from kind to kind, a cycle, strikes and covers");
            if (!kindTest.empty()) ACH_LOG_WARN("SelfTest", "{}", kindTest);
            const std::string mapTest = world::checkWorldMap();  // T26.15
            check(mapTest.empty(), "T26.15: the map: places, storeys, what was seen, saving");
            if (!mapTest.empty()) ACH_LOG_WARN("SelfTest", "{}", mapTest);
            const std::string lookTest = world::checkLookZones();  // T26.2
            check(lookTest.empty(), "T26.2: look zones: lines, hours, places, order, conditions and time");
            if (!lookTest.empty()) ACH_LOG_WARN("SelfTest", "{}", lookTest);
            const std::string airTest = world::checkAir();  // T26.3
            check(airTest.empty(), "T26.3: the air: gusts travel and repeat, zones, blasts and fast bodies push it");
            if (!airTest.empty()) ACH_LOG_WARN("SelfTest", "{}", airTest);
            const std::string bodyTest = anim::checkBodyPlacement(*m_assets);  // T26.4
            check(bodyTest.empty(), "T26.4: legs found, feet on stairs and slopes, aiming, a jump onto three ledges with one clip");
            if (!bodyTest.empty()) ACH_LOG_WARN("SelfTest", "{}", bodyTest);
            const std::string matchTest = anim::checkMotionMatch(*m_assets);  // T26.11
            check(matchTest.empty(), "T26.11: motion matching: starts, turns, stops and runs out of one set of clips");
            if (!matchTest.empty()) ACH_LOG_WARN("SelfTest", "{}", matchTest);
            std::string filmReport;
            const std::string filmTest = render::checkFilms(filmReport);  // T26.9
            check(filmTest.empty(), "T26.9: a film written and read for two rounds, its times and colours, its lines");
            ACH_LOG_INFO("SelfTest", "{}", filmTest.empty() ? filmReport : filmTest);
            const std::string liveTest = render::checkLivePictures(*m_assets);
            check(liveTest.empty(), "T26.9: live pictures are textures, screens have names");
            if (!liveTest.empty()) ACH_LOG_WARN("SelfTest", "{}", liveTest);
            const std::string lightTest = world::checkLightPatterns(*m_assets);  // T26.8
            check(lightTest.empty(), "T26.8: measured profiles read, flames, pulses, faulty tubes and own curves");
            if (!lightTest.empty()) ACH_LOG_WARN("SelfTest", "{}", lightTest);
            const std::string crowdTest = anim::checkCrowds(*m_assets);  // T26.12
            check(crowdTest.empty(), "T26.12: crowds: poses as often as one sees it, less than a pixel off, shared far away and back again");
            if (!crowdTest.empty()) ACH_LOG_WARN("SelfTest", "{}", crowdTest);
            const std::string faceTest = anim::checkFaces(*m_assets);  // T26.7
            check(faceTest.empty(), "T26.7: voices read, bones and shapes of faces found, a line moves mouth, eyes and brows without a key");
            if (!faceTest.empty()) ACH_LOG_WARN("SelfTest", "{}", faceTest);
            const std::string airGpu = render::checkAirOnGpu(*m_device);
            check(airGpu.empty(), "T26.3: the air of the graphics card is the air of the processor");
            if (!airGpu.empty()) ACH_LOG_WARN("SelfTest", "{}", airGpu);
            {
                content::MeshData tree = world::makeTree(world::TreeParams{}), back;
                content::MeshAsset source{};
                source.cpuVertices   = tree.vertices;
                source.cpuIndices    = tree.indices;
                source.cpuLods       = tree.lods;
                source.windHierarchy = tree.windHierarchy;
                std::vector<content::SkinWeight> none;
                const std::vector<u8> file = content::cookMeshBinary(source);
                const bool same = content::parseCookedMesh(file.data(), file.size(), back, none, nullptr) && back.windHierarchy && back.indices == tree.indices && back.lods.size() == tree.lods.size() &&
                                  !tree.lods.empty() && back.lods.back().indices == tree.lods.back().indices;
                check(same, "T16.2: a packaged tree keeps its wind and its levels of detail");
            }
            const std::string heroTest = world::checkHero(*m_assets);
            check(heroTest.empty(), "T16.2: hero gait without sliding feet, jump and camera");
            if (!heroTest.empty()) ACH_LOG_WARN("SelfTest", "{}", heroTest);
            const std::string dynBonesTest = anim::checkDynamicBones(*m_assets);
            check(dynBonesTest.empty(), "T23.1: dynamic bones hang, capsule, 30/144 fps, teleport, off, 20-chain CPU");
            if (!dynBonesTest.empty()) ACH_LOG_WARN("SelfTest", "{}", dynBonesTest);
            {
                std::string report;
                const std::string wrong = content::checkRig(*m_assets, report);  // T23.3
                check(wrong.empty(), "T23.3: rigs, sockets, bodies, skin weights, equipment");
                if (wrong.empty()) ACH_LOG_INFO("SelfTest", "{}", report); else ACH_LOG_WARN("SelfTest", "{}", wrong);
            }
            {
                std::string report;
                const std::string wrong = content::checkGarment(*m_assets, report);  // T23.2 CPU
                check(wrong.empty(), "T23.2: garment recipes, seamless cut, re-import shuffle, brush, damaged files");
                if (wrong.empty()) ACH_LOG_INFO("SelfTest", "{}", report); else ACH_LOG_WARN("SelfTest", "{}", wrong);
                std::string gpuReport;
                const std::string gpuWrong = m_renderer->clothSelfTest(gpuReport);  // T23.2 GPU
                check(gpuWrong.empty(), "T23.2: GPU cloth 600f hero, 30/60/144fps, layers, 5k/50k proxy, LOD & ablations");
                if (gpuWrong.empty()) ACH_LOG_INFO("SelfTest", "{}", gpuReport); else ACH_LOG_WARN("SelfTest", "{}", gpuWrong);
            }
            const std::string animRtTest = anim::checkAnimRuntime(*m_assets);
            check(animRtTest.empty(), "T22.1: .achanim round-trip, compression, root motion, additive, inertial, one-shot, 100-char CPU");
            if (!animRtTest.empty()) ACH_LOG_WARN("SelfTest", "{}", animRtTest);
            const std::string retargetTest = anim::checkImportAndRetarget(*m_assets);
            check(retargetTest.empty(), "T22.5: glTF import, bone map auto-suggest, retargeting, foot IK, scale, damaged files");
            if (!retargetTest.empty()) ACH_LOG_WARN("SelfTest", "{}", retargetTest);
            const std::string clipEditTest = anim::checkClipEdit(*m_assets);
            check(clipEditTest.empty(), "T22.2: keys and eases, opening and baking clips, mirroring, pulling limbs, animated properties");
            if (!clipEditTest.empty()) ACH_LOG_WARN("SelfTest", "{}", clipEditTest);
            const std::string controlRigTest = anim::checkControlRig(*m_assets);
            check(controlRigTest.empty(), "T22.3: held hands and feet, following, ground, mirroring, chains, goals in the game");
            if (!controlRigTest.empty()) ACH_LOG_WARN("SelfTest", "{}", controlRigTest);
            const std::string ragdollTest = anim::checkRagdolls(*m_assets, m_jobs);
            check(ragdollTest.empty(), "T23.4: blows that push and pass, falls at 30/60/144 fps on ground, ledges, steps and crates, rest, saved bodies, standing up");
            if (!ragdollTest.empty()) ACH_LOG_WARN("SelfTest", "{}", ragdollTest);
            const std::string animBlendTest = anim::checkAnimGraphBlending(*m_assets);
            check(animBlendTest.empty(), "T22.4: blends that last, interrupted blends, layers, walks in step, points on a plane, graphs in states, damaged files");
            if (!animBlendTest.empty()) ACH_LOG_ERROR("SelfTest", "{}", animBlendTest);
            const std::string animGraphTest = anim::checkAnimGraphEditor(*m_assets);
            check(animGraphTest.empty(), "T22.4: .achanimgraph asset, parity, conditions, damaged files, hot-reload, save, 100-char CPU");
            if (!animGraphTest.empty()) ACH_LOG_WARN("SelfTest", "{}", animGraphTest);
            const std::string combatTest = CombatDemo::runSelfTest();
            check(combatTest.empty(), "T16.3: combat VFX camera shake, staff/shard meshes, AnimEvents and spline");
            if (!combatTest.empty()) ACH_LOG_WARN("SelfTest", "{}", combatTest);
            std::string sharing;
            const bool shares = gfx::VramBudget::selfTest(sharing);
            check(shares, "T15.5: video memory shared by priority");
            if (!shares) ACH_LOG_WARN("SelfTest", "{}", sharing);
            const std::string loops = checkJobSystem();
            check(loops.empty(), "T15.1: loops on several threads");
            if (!loops.empty()) ACH_LOG_WARN("SelfTest", "{}", loops);
            Scene trees;
            std::vector<ecs::EntityId> all;
            for (u32 i = 0; i < 2000; ++i)
            {
                const ecs::EntityId e = trees.createEntity("n");
                auto& tr    = trees.transform(e);
                tr.position = DVec3(0.37 * (i % 97), 0.1 * (i % 13), 5000.0 + i);
                tr.rotation = Quat::fromEulerDegrees({ 0.3f * static_cast<f32>(i), 1.7f * static_cast<f32>(i), 0.0f });
                if (i % 4 != 0) trees.setParent(e, all[i - 1]);
                all.push_back(e);
            }
            trees.updateTransforms();
            std::vector<Mat4> serial;
            for (const auto e : all) { serial.push_back(trees.transform(e).world); trees.transform(e).world = Mat4::identity(); }
            trees.updateTransforms(&m_jobs);
            bool same = true;
            for (usize i = 0; i < all.size(); ++i) same = same && std::memcmp(&serial[i], &trees.transform(all[i]).world, sizeof(Mat4)) == 0;
            check(same, "T15.1: transforms are the same on one thread and on several");
            const std::string levels = content::checkSkinnedLods();
            check(levels.empty(), std::format("Phase13 T13.7: levels of skinned meshes use the first vertices, the vertex pool grows {}", levels).c_str());
            const std::string cape = world::checkCreatureCape();
            check(cape.empty(), std::format("Phase13 T13.5: cape of the creature: outside of the body, hangs from the shoulders {}", cape).c_str());
            const std::string error = world::checkBuiltinTrees();
            check(error.empty(), "T11.5: generated trees");
            if (!error.empty()) ACH_LOG_WARN("SelfTest", "{}", error);
        }

        // T9.9: the committed area-light tables still belong to the shader's GGX lobe.
        {
            const auto table = content::ltcMagnitudeTable();
            f32 worst = 0.0f;
            for (const u32 r : { 8u, 24u, 40u, 63u })
                for (const u32 t : { 0u, 20u, 40u, 56u })
                {
                    const f32 x = static_cast<f32>(r) / (content::kLtcSize - 1), y = static_cast<f32>(t) / (content::kLtcSize - 1);
                    const auto expected = content::ltcMagnitude(1.0f - y * y, x * x);
                    for (u32 c = 0; c < 2; ++c)
                        worst = (std::max)(worst, std::abs(expected[c] - DirectX::PackedVector::XMConvertHalfToFloat(table[(t * content::kLtcSize + r) * 4 + c])));
                }
            check(worst < 0.01f, "area light tables match the GGX lobe");
        }

        {
            const std::string error = content::checkStorage(m_device->jobSystem());
            check(error.empty(), error.empty() ? "T15.2: block files, reads of any range, DirectStorage and thread" : ("T15.2: " + error).c_str());
        }
        if (const std::string error = content::checkImpostorCook(); error.empty()) check(true, "T10.6: impostor mips, compression, header");
        else { check(false, "T10.6: impostor mips, compression, header"); ACH_LOG_WARN("SelfTest", "{}", error); }

        {
            const std::string error = content::checkCutoutFill();
            check(error.empty(), "T16.8: holes of cut-out pictures take the colour around them");
            if (!error.empty()) ACH_LOG_WARN("SelfTest", "{}", error);
        }
        {
            const std::string error = content::checkTiledCook();
            check(error.empty(), "T10.7: tiled cook equals the plain cook");
            if (!error.empty()) ACH_LOG_WARN("SelfTest", "{}", error);
        }
        {
            const std::string error = content::checkTerrainTiles(m_device->jobSystem());
            check(error.empty(), "T11.1: terrain tiles, coarser levels, sculpting and edits file");
            if (!error.empty()) ACH_LOG_WARN("SelfTest", "{}", error);
        }

        // The editing checks need the default scene's entities; other scenes (e.g. --phase3-demo)
        // skip them instead of dereferencing an invalid selection.
        const bool defaultScene = m_scene.isValid(m_scene.findByName("Gold Sphere")) &&
                                  m_scene.isValid(m_scene.findByName("Red Cube"));
        if (!defaultScene)
        {
            ACH_LOG_INFO("SelfTest", "default scene entities not present: skipping selection/undo checks");
        }
        else
        {
            const usize base = m_scene.entityCount();
            select(m_scene.findByName("Gold Sphere"));
            check(m_scene.isValid(m_selected), "select by name");

            duplicateSelection();
            commit();
            check(m_scene.entityCount() == base + 1, "duplicate adds one entity");
            undo();
            check(m_scene.entityCount() == base, "undo removes the duplicate");
            redo();
            check(m_scene.entityCount() == base + 1, "redo restores the duplicate");
            undo();

            // Transform edit + undo
            select(m_scene.findByName("Red Cube"));
            const DVec3 before = m_scene.transform(m_selected).position;
            m_scene.transform(m_selected).position = before + DVec3{ 0, 3, 0 };
            beginEdit("Move");
            commit();
            undo();
            const EntityId cube = m_scene.findByName("Red Cube");
            check(m_scene.isValid(cube) && (m_scene.transform(cube).position - before).length() < 1e-4f, "undo restores a transform edit");
        }

        // Keep the terrain fixture independent of the current editor document.
        {
            Scene basin;
            auto terrain=basin.createEntity("Ground");
            basin.registry().emplace<LargeTerrainComponent>(terrain).size=LargeTerrainSize::Km2;
            auto river=basin.createEntity("Stream"), lake=basin.createEntity("Lake");
            basin.registry().emplace<RiverComponent>(river).speed=1.75f;
            basin.registry().emplace<LakeComponent>(lake).radius=7;
            basin.updateTransforms();
            updateLargeTerrains(basin,*m_assets,*m_device,-1.0);
            float level{};
            Vec3 normal{};
            bool bed=sampleSceneTerrain(basin,0,0,level,normal);
            for (int j=0;j<4;++j)
                basin.transform(basin.createEntity("Knot",river)).position={double(j%2),level-0.2*j,15.0-10*j};
            basin.transform(lake).position={1,level-0.6,-15};
            basin.updateTransforms();
            carveWater(basin,lake);
            carveWater(basin,river,lake);
            std::vector<Vec4> knots, curve;
            waterCurve(basin,river,{},knots,curve);
            for (auto p : curve)
            {
                float last{};
                for (int j=-10;j<=10;++j)
                {
                    float y{};
                    bed &= sampleSceneTerrain(basin,p.x+0.5*j,p.z,y,normal);
                    if (j==0) bed &= y<p.y-0.4f;
                    if (j>-10) bed &= std::abs(y-last)<0.6f;
                    last=y;
                }
            }
            check(bed && curve.size()>60,"T12.3: continuous banks and submerged bed");
            const std::string file="selftest_water.achscene";
            std::ofstream(file) << json::write(JsonValue(basin.serializeDocument(&m_assets->resolver())),false);
            saveTerrainEdits(basin,file);
            auto parsed=JsonValue::parse(readFile(file));
            Scene restored;
            bool ok=parsed && restored.deserializeDocument(*parsed,&m_assets->resolver());
            if (ok)
            {
                loadTerrainEdits(restored,file);
                restored.updateTransforms();
                updateLargeTerrains(restored,*m_assets,*m_device,-1.0);
                auto stream=restored.findByName("Stream"), pool=restored.findByName("Lake");
                auto* r=restored.registry().tryGet<RiverComponent>(stream);
                auto* l=restored.registry().tryGet<LakeComponent>(pool);
                float y{};
                ok=r && l && r->speed==1.75f && l->radius==7 && restored.childrenOf(stream).size()==4 &&
                    sampleSceneTerrain(restored,0,15,y,normal) && std::abs(y-level+0.8f)<0.05f &&
                    sampleSceneTerrain(restored,1,-15,y,normal) && std::abs(y-level+2.6f)<0.05f;
            }
            check(ok,"T12.3: river, lake and sculpt save/reload");
            std::error_code cleanup;
            std::filesystem::remove(file,cleanup);
            std::filesystem::remove(std::format("selftest_water_{:016x}.achterrain",basin.uuid(terrain)),cleanup);
        }

        // T26.10: a cave below a meadow: what falls, stands and looks there
        {
            Scene meadow;
            const EntityId land = meadow.createEntity("Ground");
            meadow.registry().emplace<LargeTerrainComponent>(land).size = LargeTerrainSize::Km2;
            meadow.updateTransforms();
            updateLargeTerrains(meadow, *m_assets, *m_device, -1.0);
            auto& tc = meadow.registry().get<LargeTerrainComponent>(land);
            cutLargeTerrain(tc, meadow.transform(land), { 80, 0, 80 }, 4.0f);
            f32 top = 0.0f, h = 0.0f;
            Vec3 n{};
            (void)sampleSceneTerrain(meadow, 80, 80, top, n);
            const auto body = [&](const char* name, const DVec3& at, bool character) {
                const EntityId e = meadow.createEntity(name);
                meadow.transform(e).position = at;
                if (character) { meadow.registry().emplace<CharacterControllerComponent>(e).enablePlayerInput = false; return e; }
                auto& c = meadow.registry().emplace<ColliderComponent>(e);
                c.shape = ColliderShape::Sphere;
                c.radius = 0.4f;
                meadow.registry().emplace<RigidBodyComponent>(e).bodyType = RigidBodyType::Dynamic;
                return e;
            };
            const auto ground = [&](f64 x, f64 z) { f32 g = 0.0f; (void)sampleSceneTerrain(meadow, x, z, g, n); return static_cast<f64>(g); };
            const EntityId floor = meadow.createEntity("Floor");  // 7 m down
            meadow.transform(floor).position = { 88, top - 7.5, 80 };
            auto& fc = meadow.registry().emplace<ColliderComponent>(floor);
            fc.shape = ColliderShape::Box;
            fc.halfExtents = { 20, 0.5f, 10 };
            const EntityId in = body("In", { 80, top + 2.0, 80 }, false), on = body("On", { 95, ground(95, 80) + 1.0, 80 }, false), under = body("Under", { 95, top - 6.0, 82 }, false);
            const EntityId falls = body("Falls", { 81.5, top + 1.0, 81 }, true), stands = body("Stands", { 97, top - 7.0, 78 }, true);
            meadow.updateTransforms();
            physics::SimPhysics physics;
            for (i32 i = 0; i < 240; ++i) { physics.step(meadow, 1.0f / 60.0f); meadow.updateTransforms(); }
            const auto y = [&](EntityId e) { return meadow.transform(e).position.y; };
            check(std::abs(y(in) - (top - 6.6)) < 0.1, "T26.10: a ball falls through a hole onto the floor of the cave");
            check(y(on) > ground(meadow.transform(on).position.x, meadow.transform(on).position.z) + 0.2, "T26.10: a ball beside it lies on the land");
            check(std::abs(y(under) - (top - 6.6)) < 0.1, "T26.10: a ball in the cave stays below the land");
            check(std::abs(y(falls) - (top - 7.0)) < 0.1 && std::abs(y(stands) - (top - 7.0)) < 0.1, "T26.10: characters fall into the cave and stand in it");
            check(groundFor(meadow, { 95, top - 6.0, 80 }, h, n) && h == kNoGround && groundFor(meadow, { 95, ground(95, 80) + 0.1, 80 }, h, n) && std::abs(h - ground(95, 80)) < 0.01, "T26.10: the ground for feet above and below the land");
            physics::RayHit hit{};
            check(physics::SimPhysics::raycast(meadow, { 95, top - 4.0f, 74 }, { 0, 1, 0 }, 50.0f, hit) && std::abs(hit.point.y - ground(95, 74)) < 0.05, "T26.10: a ray from the cave stops at the land");
            tc.brushMode = TerrainBrushMode::FillHole;
            tc.brushRadius = 6.0f;
            applyLargeTerrainBrush(tc, meadow.transform(land), { 80, 0, 80 }, 0.1f);
            check(!tc.store->anyHoles(), "T26.10: the brush fills a hole");
        }

        // Material edit round trip through save/load
        const u64 goldId = m_assets->resolve("builtin://material/Gold", reflect::AssetKind::Material);
        content::MaterialAsset* gold = m_assets->material(goldId);
        const f32 oldRough = gold ? gold->roughness : 0.0f;
        if (gold) gold->roughness = 0.77f;
        const std::string path = "selftest.achscene";
        // T10.1: double positions survive save/load bit-exactly (far from the origin)
        const DVec3 farPos{ 100000.123456789, 2.5, -123456.987654321 };
        m_scene.transform(m_scene.createEntity("LargeWorldProbe")).position = farPos;
        const usize count = m_scene.entityCount();
        check(saveScene(path), "save scene");
        if (gold) gold->roughness = 0.1f;
        check(loadScene(path), "load scene");
        check(m_scene.entityCount() == count, "entity count survives save/load");
        {
            const EntityId probe = m_scene.findByName("LargeWorldProbe");
            check(m_scene.isValid(probe) && m_scene.transform(probe).position == farPos, "T10.1: double positions survive save/load exactly");
            if (m_scene.isValid(probe)) m_scene.destroyEntity(probe);
        }
        gold = m_assets->material(goldId);
        check(gold && std::abs(gold->roughness - 0.77f) < 1e-4f, "material edits survive save/load");
        if (gold) gold->roughness = oldRough;
        std::error_code ec;
        std::filesystem::remove(path, ec);

        // Play mode restores the edit-time scene
        if (!m_scene.isValid(m_scene.findByName("Chrome Torus")))
        {
            ACH_LOG_INFO("SelfTest", "default scene's rotating torus not present: skipping play-mode checks");
        }
        else
        {
            const EntityId torus = m_scene.findByName("Chrome Torus");
            const Quat rot0 = m_scene.isValid(torus) ? m_scene.transform(torus).rotation : Quat{};
            play();
            for (int i = 0; i < 30; ++i) m_scene.tick(1.0f / 30.0f);
            const EntityId torusPlaying = m_scene.findByName("Chrome Torus");
            const bool moved = m_scene.isValid(torusPlaying) && std::abs(m_scene.transform(torusPlaying).rotation.y - rot0.y) > 1e-3f;
            stop();
            const EntityId torusAfter = m_scene.findByName("Chrome Torus");
            check(moved, "behaviours tick in play mode");
            check(m_scene.isValid(torusAfter) && std::abs(m_scene.transform(torusAfter).rotation.y - rot0.y) < 1e-5f, "stop restores the scene");
        }

        // ---- Phase 3 Comprehensive Subsystem Verification -----------------------------------
        // 1. DXR 1.1 DDGI & RT Reflections
        if (m_device->caps().supportsRaytracing())
        {
            check(m_renderer->stats().ddgiActive, "Phase3: DXR 1.1 DDGI probe volume active");
            check(m_renderer->stats().rtReflectionsActive, "Phase3: DXR 1.1 RT specular reflections active");
            std::string rtErr;
            check(render::RaytracingWorld::verifyGpuDescLayout(rtErr),
                std::format("T18.4: GPU RT instance descriptor layout matches DXR{}", rtErr.empty() ? "" : ": " + rtErr).c_str());
            if (m_renderSettings.incrementalRt)
            {
                const auto& rs = m_renderer->stats();
                check(rs.rtCompactedBlas > 0 && rs.rtBlasCompactedBytes < rs.rtBlasUncompactedBytes,
                    std::format("T18.4: static BLAS compaction ({} BLAS, {:.1f} -> {:.1f} KiB)",
                        rs.rtCompactedBlas, rs.rtBlasUncompactedBytes / 1024.0, rs.rtBlasCompactedBytes / 1024.0).c_str());
            }
            if (m_rtSelfTest.ran)
            {
                const auto& rt = m_rtSelfTest;
                check(rt.addOk && rt.hideOk && rt.showOk && rt.moveSmallOk && rt.moveFarOk && rt.swapOk && rt.deleteOk,
                    std::format("T18.4: live RT AS add({}) hide({}) show({}) move({}) far({}) swap({}) del({})",
                        rt.addOk, rt.hideOk, rt.showOk, rt.moveSmallOk, rt.moveFarOk, rt.swapOk, rt.deleteOk).c_str());
            }
        }

        // 2. Skeletal Animation, Blend Space & Two-Bone / FABRIK IK
        {
            const u64 skelId = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
            const u64 walkId = content::AssetDatabase::idFromPath("builtin://anim/walk");
            const u64 runId  = content::AssetDatabase::idFromPath("builtin://anim/run");
            const content::SkeletonAsset* skel = m_assets->skeleton(skelId);
            bool animOk = false, ikOk = false;
            if (skel && m_assets->animClip(walkId) && m_assets->animClip(runId))
            {
                anim::BlendSpace1D bs;
                bs.samples.push_back({ 0.0f, walkId });
                bs.samples.push_back({ 1.0f, runId });
                anim::Pose p;
                bs.evaluate(*skel, *m_assets, 0.5f, 0.25f, p);
                animOk = (p.boneCount() == skel->bones.size());

                // Two-Bone IK & FABRIK IK on torso/arm chain (Chest -> UpperArmR -> ForearmR)
                const i32 ch = skel->findBone("Chest");
                const i32 ua = skel->findBone("UpperArmR");
                const i32 fa = skel->findBone("ForearmR");
                if (ch >= 0 && ua >= 0 && fa >= 0)
                {
                    const Vec3 target{ 0.36f, 1.45f, 0.28f };
                    anim::solveTwoBoneIK(*skel, p, ch, ua, fa, target, { 0.4f, 1.6f, -0.4f });
                    std::vector<Mat4> model;
                    anim::computeModelMatrices(*skel, p, model);
                    const f32 dist2 = (model[fa].getTranslation() - target).length();
                    const Vec3 fabTarget{ 0.32f, 1.52f, 0.22f };
                    anim::solveFabrikIK(*skel, p, { ch, ua, fa }, fabTarget, 1.0f, 14);
                    anim::computeModelMatrices(*skel, p, model);
                    const f32 distF = (model[fa].getTranslation() - fabTarget).length();
                    ikOk = (dist2 < 0.08f && distF < 0.08f);
                }
            }
            check(animOk, "Phase3: skeletal BlendSpace1D evaluation");
            check(ikOk, "Phase3: Two-Bone IK and FABRIK IK convergence");
        }

        // 3. Terrain Heightfield + Sculpting + Foliage Scatter
        {
            Scene tmp;
            const EntityId te = tmp.createEntity("TestTerrain");
            auto& tc = tmp.registry().emplace<TerrainComponent>(te);
            tc.resolution = 33;
            tc.chunksPerSide = 2;
            tc.brushMode = TerrainBrushMode::Raise;
            tc.brushRadius = 8.0f;
            tc.brushStrength = 6.0f;
            world::updateSceneTerrains(tmp, *m_assets, *m_device);
            f32 h0 = 0.0f, h1 = 0.0f;
            Vec3 n0{ 0, 1, 0 }, n1{ 0, 1, 0 };
            (void)world::sampleSceneTerrain(tmp, 0.0f, 0.0f, h0, n0);
            world::applyTerrainBrush(tc, tmp.transform(te).world, { 0.0f, h0, 0.0f }, 0.5f, *m_assets, *m_device);
            (void)world::sampleSceneTerrain(tmp, 0.0f, 0.0f, h1, n1);
            Vec3 rayHit{};
            const bool rayOk = world::raycastTerrain(tc, tmp.transform(te).world, { 0.0f, 80.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, rayHit);
            check(h1 > h0 + 0.2f && rayOk, "Phase3: terrain sculpt + height query + raycast");

            const EntityId fe = tmp.createEntity("TestFoliage");
            auto& fc = tmp.registry().emplace<FoliageComponent>(fe);
            fc.mesh.id = content::AssetDatabase::idFromPath("builtin://mesh/grass_clump");
            fc.instanceCount = 64;
            world::updateSceneFoliage(tmp);
            check(!fc.instanceWorlds.empty(), "Phase3: foliage terrain-conforming scatter");
        }

        // 4. Rigid-Body Physics, Character Controller & Raycast (T10.1: also 102.4 km from the origin, same result)
        struct PhysResult { bool collided, rayOk, grounded; f64 ballY; };
        PhysResult physAt[2]{};
        for (int run = 0; run < 2; ++run)
        {
            const DVec3 off = run == 0 ? DVec3{} : DVec3{ 102400.0, 0.0, 102400.0 };
            Scene tmp;
            const EntityId fl = tmp.createEntity("Floor");
            auto& fc = tmp.registry().emplace<ColliderComponent>(fl);
            fc.shape = ColliderShape::Box; fc.halfExtents = { 20.0f, 0.5f, 20.0f };
            tmp.transform(fl).position = off + DVec3{ 0.0, -0.5, 0.0 };

            const EntityId ball = tmp.createEntity("Ball");
            auto& rb = tmp.registry().emplace<RigidBodyComponent>(ball);
            rb.mass = 1.0f; rb.restitution = 0.5f;
            auto& bc = tmp.registry().emplace<ColliderComponent>(ball);
            bc.shape = ColliderShape::Sphere; bc.radius = 0.5f;
            tmp.transform(ball).position = off + DVec3{ 0.0, 3.0, 0.0 };

            const EntityId player = tmp.createEntity("Player");
            tmp.registry().emplace<CharacterControllerComponent>(player).enablePlayerInput = false;
            tmp.transform(player).position = off + DVec3{ 3.0, 1.5, 0.0 };
            tmp.updateTransforms();

            physics::SimPhysics phys;
            bool collided = false;
            for (int i = 0; i < 90; ++i)
            {
                phys.step(tmp, 1.0f / 60.0f);
                if (!phys.collisions().empty()) collided = true;
            }
            physics::RayHit rhit{};
            const bool rayOk = physics::SimPhysics::raycast(tmp, (off + DVec3{ 0.0, 10.0, 0.0 }).toFloat(), { 0.0f, -1.0f, 0.0f }, 20.0f, rhit) && std::abs(rhit.point.x - static_cast<f32>(off.x)) < 0.05f;  // hit point comes back absolute
            physAt[run] = { collided, rayOk, tmp.registry().get<CharacterControllerComponent>(player).grounded, tmp.transform(ball).position.y };
        }
        check(physAt[0].collided && physAt[0].ballY > 0.35 && physAt[0].ballY < 2.5 && physAt[0].rayOk, "Phase3: rigid body gravity, collision & raycast");
        check(physAt[0].grounded, "Phase3: character controller grounding");
        check(physAt[1].collided && physAt[1].rayOk && physAt[1].grounded && physAt[1].ballY == physAt[0].ballY, "T10.1: physics 102.4 km from the origin matches the origin");

        {
            const std::string flat = world::checkSprites(), players = game::checkPlayers(), felt = world::checkVibration();
            check(felt.empty(), ("T26.13: vibration" + (felt.empty() ? felt : ": " + felt)).c_str());
            check(flat.empty(), ("T25.7: sprites and tile maps" + (flat.empty() ? flat : ": " + flat)).c_str());
            check(players.empty(), ("T25.7: players, their input and cameras" + (players.empty() ? players : ": " + players)).c_str());
            const std::string cut = world::checkBreaking(m_jobs), breaks = cut.empty() ? world::checkBreaking(*m_assets, m_jobs) : cut;
            check(breaks.empty(), breaks.empty() ? "T25.9: things that break" : ("T25.9: " + breaks).c_str());
            {
                // T16.8: equal blocks share one mesh, another size gets its own, and a block that changes leaves the others alone.
                Scene yard;
                EntityId wall[4];
                for (EntityId& e : wall) { e = yard.createEntity("Wall"); yard.registry().emplace<BlockComponent>(e).size = { 3.0f, 2.5f, 0.3f }; }
                yard.registry().get<BlockComponent>(wall[3]).size.x = 4.0f;
                yard.updateTransforms();
                const auto meshOf = [&](u32 i) { return yard.registry().get<MeshRendererComponent>(wall[i]).mesh.id; };
                m_build.update(yard, *m_assets, true);
                bool shared = meshOf(0) != 0 && meshOf(0) == meshOf(1) && meshOf(0) == meshOf(2) && meshOf(3) != meshOf(0);
                yard.registry().get<BlockComponent>(wall[1]).size.x = 4.0f;
                m_build.update(yard, *m_assets, true);
                shared = shared && meshOf(1) == meshOf(3) && meshOf(0) == meshOf(2) && meshOf(1) != meshOf(0);
                check(shared, "T16.8: equal blocks share a mesh");
            }
            {
                // T16.8: height pictures: .r16 files as other programs write them; one that is not square is refused.
                const std::filesystem::path file = std::filesystem::temp_directory_path() / "acheron_heights.r16";
                std::vector<u16> out, heights(64 * 64), odd(100);
                for (u32 i = 0; i < heights.size(); ++i) heights[i] = static_cast<u16>(i * 15);
                u32 side = 0;
                const auto store = [&](const std::vector<u16>& v) { std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * 2)); };
                store(heights);
                bool fine = content::decodeHeightFile(file.string(), out, side) && side == 64 && out == heights;
                odd.resize(101);
                store(odd);
                fine = fine && !content::decodeHeightFile(file.string(), out, side);
                std::error_code ignored;
                std::filesystem::remove(file, ignored);
                check(fine, "T16.8: height pictures");
            }
            const std::string built = world::checkBuilding(), plants = world::checkPlants();
            check(built.empty(), built.empty() ? "T25.3: splines, blocks, surface rays" : ("T25.3: " + built).c_str());
            check(plants.empty(), plants.empty() ? "T25.3: painted plants" : ("T25.3: " + plants).c_str());
            const std::string tools = checkBuildTools();
            check(tools.empty(), tools.empty() ? "T25.3: selection, groups, layers, snapping, splines and plants in the editor" : ("T25.3: tools: " + tools).c_str());
            const std::string fault = physics::checkPhysics(m_jobs);
            check(fault.empty(), fault.empty() ? "T25.1: physics: shapes, joints, layers, fast bodies, rays, 2,000 bodies; T25.2: driving, water, flying" : ("T25.1: physics: " + fault).c_str());
        }

        // 5. 3D Spatial Audio
        {
            const content::AudioClipAsset* camp = m_assets->audioClip(m_builtinAudio.campfire);
            check(camp && camp->pcm16 && !camp->pcm16->empty() && camp->durationSeconds() > 1.0f, "Phase3: 3D spatial audio synth & XAudio2 ready");
            std::string how;
            const std::string clips = audio::checkClips(), mixer = audio::checkMixer(how), docs = audio::checkSounds(*m_assets), world = audio::checkSpatialAudio(*m_assets, how);
            check(clips.empty(), clips.empty() ? "T25.6: sound files: reading, packing, streaming" : ("T25.6: sound files: " + clips).c_str());
            check(mixer.empty(), mixer.empty() ? "T25.6: mixer: level, side, pitch, filters, buses, ducking, reverb, limiter" : ("T25.6: mixer: " + mixer).c_str());
            check(docs.empty(), docs.empty() ? "T25.6: sounds, music and mixers as files" : ("T25.6: files: " + docs).c_str());
            check(world.empty(), world.empty() ? "T25.6: variants, limits, zones, steps, music in time" : ("T25.6: in the world: " + world).c_str());
            ACH_LOG_INFO("Studio", "Sound (T25.6): {}", how);
        }

        // 6. AcheronScript Runtime
        {
            Scene tmp;
            const EntityId e = tmp.createEntity("ScriptTest");
            auto& sc = tmp.registry().emplace<ScriptComponent>(e);
            sc.inlineSource = "var acc = 0; fn onStart() { acc = 2.0; } fn onUpdate(dt) { acc = acc + dt * 4.0; setPos(vec3(acc, 1.0, 0.0)); }";
            script::ScriptRuntime rt;
            script::ScriptContext sctx{ &tmp, m_assets.get(), &m_audio, nullptr, 0.0 };
            rt.beginPlay(sctx);
            rt.tick(sctx, 0.5f);
            check(sc.lastError.empty() && std::abs(tmp.transform(e).position.x - 4.0f) < 1e-3f, "Phase3: AcheronScript VM & transform bindings");

            // Runaway recursion must end in a script error, not a stack overflow.
            const EntityId r = tmp.createEntity("ScriptRecursion");
            auto& rc = tmp.registry().emplace<ScriptComponent>(r);
            rc.inlineSource = "fn f(n) { return f(n + 1); } fn onUpdate(dt) { f(0); }";
            std::string nestErr;
            const std::string deep = "var x = " + std::string(5000, '(') + "1" + std::string(5000, ')') + ";";
            const bool nestRejected = !script::ScriptRuntime::validateSource(deep, nestErr);
            script::ScriptRuntime rt2;
            rt2.beginPlay(sctx);
            rt2.tick(sctx, 0.016f);
            check(rc.lastError.find("call depth") != std::string::npos && nestRejected, "Phase3: AcheronScript recursion & nesting limits");
        }

        entity::checkEntityClasses(*m_assets, check);  // T21.1
        {
            std::string report, where = " (texts)";
            std::string wrong = game::checkTexts(report);  // T25.10
            if (wrong.empty())
            {
                std::string made;
                std::error_code wrongEnd;
                const std::filesystem::path place = std::filesystem::temp_directory_path(wrongEnd) / std::format("AcheronProjectCheck{}", GetCurrentProcessId());
                wrong = game::checkNewProject("..", place, made);
                std::filesystem::remove_all(place, wrongEnd);
                report += "; " + made;
                where = " (projects)";
            }
            check(wrong.empty(), wrong.empty() ? std::format("T25.10: texts in several languages, starting points ({})", report).c_str() : (wrong + where).c_str());
        }
        checkClassEditor(check);  // T21.2
        {
            std::string report;
            const std::string wrong = achui::checkInterface(report);  // T24.4
            check(wrong.empty(), wrong.empty() ? std::format("T24.4: interface layout, bindings, focus, events, undo, damaged files ({})", report).c_str() : wrong.c_str());
            ACH_LOG_INFO("SelfTest", "T24.4: {}", report);
            const std::string broken = achui::checkInterfaceRules(report);
            check(broken.empty(), broken.empty() ? "T24.4: the rules of an interface" : broken.c_str());
            const std::string misplaced = achui::checkInterfaceFlow(report);
            check(misplaced.empty(), misplaced.empty() ? std::format("T24.4: rows, columns and grids against a slow layout, editing, damaged files ({})", report).c_str() : misplaced.c_str());
        }
        script::checkScripts(*m_assets, check);  // T21.3
        {
            std::string report;
            std::string wrong = net::checkLinks(report);  // T25.8
            check(wrong.empty(), wrong.empty() ? "T25.8: packets, lost, late and twice" : wrong.c_str());
            ACH_LOG_INFO("SelfTest", "T25.8: {}", report);
            wrong = net::checkNet(*m_assets, m_jobs, report);
            check(wrong.empty(), wrong.empty() ? "T25.8: two computers play one game" : ("T25.8: " + wrong).c_str());
            if (wrong.empty()) ACH_LOG_INFO("SelfTest", "T25.8: {}", report);
        }
        {
            std::string report;
            const std::string wrong = game::checkGame(*m_assets, m_jobs, report);  // T21.7
            check(wrong.empty(), wrong.empty() ? "T21.7: input actions, facts, saved games" : wrong.c_str());
            ACH_LOG_INFO("SelfTest", "T21.7: {}", report);
        }
        script::checkLibrary(*m_assets, check);
        script::checkGraphs(*m_assets, check);
        {
            const std::string fight = world::checkCombat(*m_assets), moves = world::checkFighterClips(*m_assets);  // T21.6
            check(fight.empty(), ("T21.6: attributes, attack windows, layers and hits " + fight).c_str());
            check(moves.empty(), ("T21.6: moves of the staff fighter " + moves).c_str());
        }

        // 7. Prefabs (Create, Instantiate, Apply Overrides, Revert, Unpack)
        {
            Scene tmp;
            const EntityId src = tmp.createEntity("PillarSrc");
            tmp.registry().emplace<MeshRendererComponent>(src).mesh.id = m_assets->cube;
            tmp.transform(src).scale = { 1.0f, 2.0f, 1.0f };
            const u64 pfId = world::createPrefabFromEntity(tmp, src, *m_assets, "SelfTestPrefab");
            const EntityId inst2 = world::instantiatePrefab(tmp, *m_assets, pfId, { 10.0f, 0.0f, 0.0f });
            tmp.registry().get<MeshRendererComponent>(src).mesh.id = m_assets->sphere;
            const bool applied = world::applyPrefabOverrides(tmp, src, *m_assets);
            // Find the updated second instance near x=10
            bool propagated = false;
            tmp.registry().each<PrefabComponent, MeshRendererComponent, TransformComponent>([&](EntityId e, const PrefabComponent& pc, const MeshRendererComponent& mr, const TransformComponent& tr) {
                if (e != src && pc.prefab.id == pfId && std::abs(tr.position.x - 10.0f) < 1e-3f && mr.mesh.id == m_assets->sphere) propagated = true;
            });
            world::unpackPrefab(tmp, src);
            check((pfId != 0 && tmp.isValid(inst2) == false) || propagated, "Phase3: prefab instantiate & override propagation");
            check(applied && propagated && !tmp.registry().has<PrefabComponent>(src), "Phase3: prefab apply & unpack");
        }

        // 8. T25.4: previews and levels made of a selection (the streaming itself: game::checkGame)
        {
            std::string effects = vfx::checkEffects(*m_assets);  // T25.5
            if (effects.empty()) effects = m_renderer->particles().compileNow(vfx::compileLayer(vfx::everyBlock()));
            check(effects.empty(), "T25.5: effects: files, values, spawning, rounds, events, own values, the end, a shader with every block");
            if (!effects.empty()) ACH_LOG_WARN("SelfTest", "{}", effects);
            const std::string wrong = checkLevelTools();
            check(wrong.empty(), wrong.empty() ? "T25.4: levels inside of levels in the editor" : ("T25.4: tools: " + wrong).c_str());
        }

        // 9. Node-Based Material Graph Codegen + Cycle Rejection + Live DXC PSO
        {
            content::MaterialGraphAsset* plasma = m_assets->materialGraph(m_builtinMatGraphs.plasmaGraph);
            std::string hlsl, err;
            const bool genOk = plasma && content::generateMaterialGraphHlsl(*plasma, *m_assets, hlsl, err) && plasma->compileError.empty();
            content::MaterialGraphAsset cyclic{};
            cyclic.name = "Cyclic";
            cyclic.nodes.push_back({ 1, content::MatNodeKind::PbrOutput, {} });
            cyclic.nodes.push_back({ 2, content::MatNodeKind::Add, {} });
            cyclic.nodes.push_back({ 3, content::MatNodeKind::Add, {} });
            cyclic.links.push_back({ 10, 2, 0, 1, 0 });
            cyclic.links.push_back({ 11, 3, 0, 2, 0 });
            cyclic.links.push_back({ 12, 2, 0, 3, 0 });
            std::string cHlsl, cErr;
            const bool cycleCaught = !content::generateMaterialGraphHlsl(cyclic, *m_assets, cHlsl, cErr);
            check(genOk && cycleCaught, "Phase3: MaterialGraph HLSL codegen & cycle check");
        }

        // 10. Cooked Asset Pipeline (.achpak) & Standalone Game Packaging
        {
            const std::string pakPath = "selftest_cook.achpak";
            content::CookStats cs{};
            std::string cerr;
            content::CookOptions cookOptions{};
            cookOptions.clusterHierarchies = m_renderSettings.cookClusterHierarchies;
            cookOptions.pakTextures = m_renderSettings.cookPakTextures;
            cookOptions.clusterStreaming = m_renderSettings.cookClusterStreaming;
            const bool cooked = content::PakWriter::cookProject(m_scene, *m_assets, pakPath, cs, cerr, cookOptions);
            content::PakReader reader;
            Scene loaded;
            const bool mounted = cooked && reader.open(pakPath, cerr) && reader.mountAndLoadScene(loaded, *m_assets, cerr);
            check(cooked && mounted && loaded.entityCount() == m_scene.entityCount() && cs.meshes > 0, "Phase3: AssetCooker .achpak binary round-trip");

            // T10.2: every cooked rigid mesh carries a valid cluster hierarchy; primitives with open borders, poles and
            // seams validate too.
            {
                u32 withHierarchy = 0, cookedMeshes = 0, validEntries = 0;
                std::string report;
                for (const content::PakTocEntry& e : reader.entries())
                {
                    std::vector<u8> bytes;
                    if (e.kind != content::PakEntryKind::CookedMesh || !reader.readEntryBytes(e, bytes)) continue;
                    ++cookedMeshes;
                    content::MeshData md{};
                    std::vector<content::SkinWeight> sw;
                    content::ClusterHierarchy h;
                    if (!content::parseCookedMesh(bytes.data(), bytes.size(), md, sw, &h) || h.empty()) continue;
                    ++withHierarchy;
                    std::vector<Vec3> pos(md.vertices.size());
                    for (usize i = 0; i < pos.size(); ++i) pos[i] = md.vertices[i].position;
                    const content::ClusterValidation v = content::validateClusterHierarchy(h, pos, md.indices);
                    if (v.ok) ++validEntries;
                    else report += std::format(" {}: {}", e.name, v.message);
                }
                check(!cookOptions.clusterHierarchies || (withHierarchy > 0 && withHierarchy == cs.clusterHierarchies && validEntries == withHierarchy),
                    std::format("T10.2: .achmesh v2 in the pak: {} of {} meshes carry a cluster hierarchy, {} validate{}", withHierarchy, cookedMeshes, validEntries, report).c_str());
                {
                    // T10.5: page layout of a small sculpture, and cuts with random pages missing.
                    const content::MeshData md = content::primitives::sculpture(40, 3);
                    std::vector<Vec3> pos(md.vertices.size());
                    for (usize i = 0; i < pos.size(); ++i) pos[i] = md.vertices[i].position;
                    content::ClusterHierarchy h;
                    content::ClusterPageSet set;
                    std::vector<u8> pageData;
                    std::string message = "build failed";
                    const bool ok = content::buildClusterHierarchy(pos, md.indices, h) && content::buildClusterPages(md, h, set, pageData) &&
                                    content::validateClusterPages(md, h, set, pageData, message);
                    check(ok, std::format("T10.5: cluster pages: {}", message).c_str());
                }
                {
                    // T16.7: a crown of 3000 leaves of 8 triangles: every coarser level keeps the area, where collapses alone would lose it.
                    std::vector<Vec3> pos;
                    std::vector<u32> idx;
                    u32 dice = 7;
                    const auto roll = [&] { dice = dice * 1664525u + 1013904223u; return static_cast<f32>(dice >> 8) / 16777216.0f * 2.0f - 1.0f; };
                    for (u32 l = 0; l < 3000; ++l)
                    {
                        const Vec3 at(roll() * 2.0f, roll() * 2.0f, roll() * 2.0f), u = Vec3(roll(), roll(), 0.3f).normalized() * 0.04f;
                        const Vec3 v = Vec3::cross(u, Vec3(roll(), 0.4f, roll())).normalized() * 0.03f;
                        const u32 first = static_cast<u32>(pos.size());
                        for (u32 y = 0; y < 3; ++y) for (u32 x = 0; x < 3; ++x) pos.push_back(at + u * (static_cast<f32>(x) - 1.0f) + v * (static_cast<f32>(y) - 1.0f));
                        for (u32 y = 0; y < 2; ++y) for (u32 x = 0; x < 2; ++x)
                        {
                            const u32 c = first + y * 3 + x;
                            idx.insert(idx.end(), { c, c + 1, c + 3, c + 1, c + 4, c + 3 });
                        }
                    }
                    content::ClusterHierarchy h;
                    std::vector<content::ClusterExtraVertex> extra;
                    const bool built = content::buildClusterHierarchy(pos, idx, h, nullptr, 0, &extra);
                    for (const auto& e : extra) pos.push_back(e.position);
                    const auto areaOf = [&](const std::vector<u32>& t) {
                        f32 a = 0.0f;
                        for (usize i = 0; i + 2 < t.size(); i += 3) a += 0.5f * Vec3::cross(pos[t[i + 1]] - pos[t[i]], pos[t[i + 2]] - pos[t[i]]).length();
                        return a;
                    };
                    const f32 whole = areaOf(idx);
                    f32 least = 1.0f, most = 1.0f;
                    usize coarsest = idx.size() / 3;
                    std::vector<u32> cut, triangles;
                    for (u32 l = 0; l < h.levelCount; ++l)
                    {
                        content::selectClusterLevel(h, l, cut);
                        content::gatherClusterTriangles(h, cut, triangles);
                        const f32 share = areaOf(triangles) / whole;
                        least = (std::min)(least, share);
                        most  = (std::max)(most, share);
                        coarsest = triangles.size() / 3;
                    }
                    const content::ClusterValidation v = content::validateClusterHierarchy(h, pos, idx);
                    check(built && least > 0.9f && most < 1.1f && coarsest < 300 && !v.structureViolations && !v.errorViolations && !v.sphereViolations,
                        std::format("T16.7: leaves keep their area: {:.0f} to {:.0f} % over {} levels, 24000 triangles down to {}", least * 100.0f, most * 100.0f, h.levelCount, coarsest).c_str());
                }
                u32 checkedPrims = 0;
                std::string primReport;
                const u32 passedPrims = content::checkPrimitiveClusterHierarchies(checkedPrims, primReport);
                check(passedPrims == checkedPrims, std::format("T10.2: cluster hierarchies of {} primitives validate (monotonic errors, nested bounds, no cracks){}",
                    checkedPrims, passedPrims == checkedPrims ? std::string() : "\n" + primReport).c_str());
            }
            std::filesystem::remove(pakPath, ec);

            const std::string pkgDir = "selftest_pkg";
            content::PackageOptions po{};
            po.clusterHierarchies = m_renderSettings.cookClusterHierarchies;
            po.clusterStreaming = m_renderSettings.cookClusterStreaming;
            po.pakTextures = m_renderSettings.cookPakTextures;
            po.outputDir = pkgDir;
            po.gameName  = "SelfTestGame";
            const auto pkg = content::packageStandaloneGame(m_scene, *m_assets, po);
            const bool pkgFiles = pkg.ok && std::filesystem::exists(pkg.executablePath) && std::filesystem::exists(pkg.pakPath) &&
                                  std::filesystem::exists(std::filesystem::path(pkgDir) / "game.json");
            check(pkgFiles, "Phase3: Standalone Game Packager build output");
            {
                const auto t0 = std::chrono::steady_clock::now();
                const std::string wrong = content::checkParts(*m_assets, &m_jobs);  // T26.14
                check(wrong.empty(), wrong.empty() ? "T26.14: patches and add-ons" : ("T26.14: " + wrong).c_str());
                ACH_LOG_INFO("SelfTest", "T26.14: patches and add-ons in {:.0f} ms", std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count());
            }
            std::filesystem::remove_all(pkgDir, ec);
        }

        // 11. Phase 8 (T8.1): Extended BRDF White-Furnace Energy Conservation & Reflection Round-Trip
        {
            // Verify JSON serialization round-trip of ShadingModel + all extended parameters
            content::MaterialAsset srcMat{};
            srcMat.name               = "ExtBrdfRoundTrip";
            srcMat.shadingModel       = content::ShadingModel::ClearCoat;
            srcMat.clearCoat          = 0.85f;
            srcMat.clearCoatRoughness = 0.12f;
            srcMat.sheenColor         = { 0.9f, 0.7f, 0.8f };
            srcMat.sheenRoughness     = 0.35f;
            srcMat.anisotropy         = -0.65f;
            srcMat.anisotropyRotation = 0.25f;
            srcMat.subsurfaceColor    = { 0.8f, 0.2f, 0.1f };
            srcMat.subsurfaceRadius   = 0.75f;
            srcMat.porosity           = 0.40f;
            const JsonValue mj = reflect::toJson(content::AssetDatabase::materialType(), &srcMat, nullptr);
            content::MaterialAsset dstMat{};
            reflect::fromJson(content::AssetDatabase::materialType(), &dstMat, mj, nullptr);
            const bool matRtOk = dstMat.shadingModel == srcMat.shadingModel &&
                                 std::abs(dstMat.clearCoat - srcMat.clearCoat) < 1e-4f &&
                                 std::abs(dstMat.clearCoatRoughness - srcMat.clearCoatRoughness) < 1e-4f &&
                                 std::abs(dstMat.sheenRoughness - srcMat.sheenRoughness) < 1e-4f &&
                                 std::abs(dstMat.anisotropy - srcMat.anisotropy) < 1e-4f &&
                                 std::abs(dstMat.anisotropyRotation - srcMat.anisotropyRotation) < 1e-4f &&
                                 std::abs(dstMat.subsurfaceRadius - srcMat.subsurfaceRadius) < 1e-4f &&
                                 std::abs(dstMat.porosity - srcMat.porosity) < 1e-4f;
            check(matRtOk, "Phase8: MaterialAsset extended fields JSON round-trip");

            // Numerical white-furnace directional albedo test (albedo = 1, uniform unit irradiance)
            // matching the exact HLSL equations in Shaders/World/Shading.hlsli.
            auto dGgx = [](f32 nh, f32 a) {
                const f32 a2 = a * a;
                const f32 d = nh * nh * (a2 - 1.0f) + 1.0f;
                return a2 / (kPi * d * d);
            };
            auto vSmith = [](f32 nv, f32 nl, f32 a) {
                const f32 a2 = a * a;
                const f32 gv = nl * std::sqrt(nv * nv * (1.0f - a2) + a2);
                const f32 gl = nv * std::sqrt(nl * nl * (1.0f - a2) + a2);
                return 0.5f / (std::max)(gv + gl, 1e-5f);
            };
            auto fSchlick = [](f32 f0, f32 vh) { return f0 + (1.0f - f0) * std::pow(1.0f - vh, 5.0f); };
            auto dCharlie = [](f32 nh, f32 alpha) {
                const f32 invA = 1.0f / (std::max)(alpha, 0.05f);
                const f32 sin2h = (std::max)(1.0f - nh * nh, 0.0078125f);
                return (2.0f + invA) * std::pow(sin2h, invA * 0.5f) / (2.0f * kPi);
            };
            auto vAshikhmin = [](f32 nv, f32 nl) { return 1.0f / (std::max)(4.0f * (nl + nv - nl * nv), 1e-5f); };
            auto sheenAlbedo = [](f32 nv, f32 alpha) {
                const f32 b = 0.16f * alpha;
                const f32 peak = 0.54f + 0.60f / (0.55f + 2.4f * alpha);
                const f32 p = 0.78f + 0.40f / (0.25f + alpha);
                return std::clamp(b + (peak - b) * std::pow(std::clamp(1.0f - nv, 0.0f, 1.0f), p), 0.0f, 1.0f);
            };
            auto dGgxAniso = [](f32 nh, f32 th, f32 bh, f32 at, f32 ab) {
                const f32 a2 = at * ab;
                const f32 dx = ab * th, dy = at * bh, dz = a2 * nh;
                const f32 b2 = a2 / (std::max)(dx * dx + dy * dy + dz * dz, 1e-8f);
                return a2 * b2 * b2 / kPi;
            };
            auto vSmithAniso = [](f32 at, f32 ab, f32 tv, f32 bv, f32 tl, f32 bl, f32 nv, f32 nl) {
                const f32 lv = nl * std::sqrt(at * at * tv * tv + ab * ab * bv * bv + nv * nv);
                const f32 ll = nv * std::sqrt(at * at * tl * tl + ab * ab * bl * bl + nl * nl);
                return 0.5f / (std::max)(lv + ll, 1e-5f);
            };

            constexpr int kNt = 40, kNp = 40;
            const f32 nvs[4] = { 0.05f, 0.25f, 0.55f, 0.90f };
            f32 maxEnergy[6]{};
            for (int model = 0; model < 6; ++model)
            {
                const bool fullSphere = (model == 4 || model == 5);
                const f32 thMax = fullSphere ? kPi : (kPi * 0.5f);
                const f32 dth = thMax / kNt, dph = kTwoPi / kNp;
                for (f32 nv : nvs)
                {
                    const f32 sv = std::sqrt((std::max)(0.0f, 1.0f - nv * nv));
                    const Vec3 v{ sv, 0.0f, nv };
                    for (f32 param : { 0.1f, 0.45f, 0.95f })
                    {
                        f32 sum = 0.0f;
                        for (int it = 0; it < kNt; ++it)
                        {
                            const f32 th = (it + 0.5f) * dth;
                            const f32 rawNl = std::cos(th), sl = std::sin(th);
                            const f32 nl = (std::max)(rawNl, 0.0f);
                            for (int ip = 0; ip < kNp; ++ip)
                            {
                                const f32 ph = (ip + 0.5f) * dph;
                                const Vec3 l{ sl * std::cos(ph), sl * std::sin(ph), rawNl };
                                f32 fval = 0.0f;
                                if (model == 0 && nl > 0.0f)  // Standard GGX conductor (albedo=1, metallic=1)
                                {
                                    const Vec3 h = (v + l).normalized();
                                    const f32 nh = (std::max)(h.z, 0.0f);
                                    const f32 a = param * param;
                                    fval = dGgx(nh, a) * vSmith(nv, nl, a) * nl;
                                }
                                else if (model == 1 && nl > 0.0f)  // ClearCoat over rough diffuse
                                {
                                    const Vec3 h = (v + l).normalized();
                                    const f32 nh = (std::max)(h.z, 0.0f), vh = (std::max)(Vec3::dot(v, h), 0.0f);
                                    const f32 a = 0.75f * 0.75f, rc = std::clamp(param, 0.03f, 1.0f), ac = rc * rc;
                                    const f32 F = fSchlick(0.04f, vh);
                                    const f32 base = dGgx(nh, a) * vSmith(nv, nl, a) * F + (1.0f - F) / kPi;
                                    const f32 fcVh = fSchlick(0.04f, vh), fcNv = fSchlick(0.04f, nv);
                                    const f32 coat = dGgx(nh, ac) * vSmith(nv, nl, ac) * fcVh;
                                    fval = (base * (1.0f - (std::max)(fcVh, fcNv)) + coat) * nl;
                                }
                                else if (model == 2 && nl > 0.0f)  // Cloth (Charlie + Ashikhmin)
                                {
                                    const Vec3 h = (v + l).normalized();
                                    const f32 nh = (std::max)(h.z, 0.0f);
                                    const f32 alphaS = 0.20f + (1.0f - 0.20f) * param * param;
                                    const f32 diff = (1.0f - sheenAlbedo(nv, alphaS)) / kPi;
                                    const f32 sheen = dCharlie(nh, alphaS) * vAshikhmin(nv, nl);
                                    fval = (diff + sheen) * nl;
                                }
                                else if (model == 3 && nl > 0.0f)  // Anisotropic metal
                                {
                                    const Vec3 h = (v + l).normalized();
                                    const f32 nh = (std::max)(h.z, 0.0f);
                                    const f32 a = 0.35f * 0.35f, aniso = (param - 0.5f) * 1.8f;
                                    const f32 at = (std::max)(a * (1.0f + aniso), 0.001f);
                                    const f32 ab = (std::max)(a * (1.0f - aniso), 0.001f);
                                    fval = dGgxAniso(nh, h.x, h.y, at, ab) * vSmithAniso(at, ab, v.x, v.y, l.x, l.y, nv, nl) * nl;
                                }
                                else if (model == 4)  // Subsurface (full sphere)
                                {
                                    const f32 fNv = fSchlick(0.04f, nv);
                                    f32 spec = 0.0f, F = fNv;
                                    if (nl > 0.0f)
                                    {
                                        const Vec3 h = (v + l).normalized();
                                        const f32 nh = (std::max)(h.z, 0.0f), vh = (std::max)(Vec3::dot(v, h), 0.0f);
                                        const f32 a = 0.45f * 0.45f;
                                        F = fSchlick(0.04f, vh);
                                        spec = dGgx(nh, a) * vSmith(nv, nl, a) * F * nl;
                                    }
                                    const f32 fDiff = (std::max)(F, fNv);
                                    const f32 w = 0.5f * param;
                                    const f32 nlDiff = nl / kPi;
                                    const f32 wrapDiff = (std::max)(rawNl + w, 0.0f) / (kPi * (1.0f + w) * (1.0f + w));
                                    fval = (1.0f - fDiff) * (nlDiff + (wrapDiff - nlDiff) * param) + spec;
                                }
                                else if (model == 5)  // TwoSidedFoliage (full sphere)
                                {
                                    const f32 fNv = fSchlick(0.04f, nv);
                                    f32 spec = 0.0f, F = fNv;
                                    if (nl > 0.0f)
                                    {
                                        const Vec3 h = (v + l).normalized();
                                        const f32 nh = (std::max)(h.z, 0.0f), vh = (std::max)(Vec3::dot(v, h), 0.0f);
                                        const f32 a = 0.5f * 0.5f;
                                        F = fSchlick(0.04f, vh);
                                        spec = dGgx(nh, a) * vSmith(nv, nl, a) * F * nl;
                                    }
                                    const f32 fDiff = (std::max)(F, fNv);
                                    const f32 tw = 0.5f * param, w = 0.25f;
                                    const f32 frontDiff = (1.0f - fDiff) * (1.0f - tw) * (std::max)(rawNl + w, 0.0f) / (kPi * (1.0f + w) * (1.0f + w));
                                    const f32 backL = (std::max)(-rawNl, 0.0f) / kPi;
                                    const f32 vml = (std::max)(-Vec3::dot(v, l), 0.0f);
                                    const f32 backF = (2.5f / kPi) * std::pow(vml, 4.0f) * std::clamp(-rawNl + 0.15f, 0.0f, 1.0f);
                                    const f32 trans = (1.0f - fNv) * tw * (backL * 0.65f + backF * 0.35f);
                                    fval = frontDiff + spec + trans;
                                }
                                sum += fval * sl * dth * dph;
                            }
                        }
                        maxEnergy[model] = (std::max)(maxEnergy[model], sum);
                    }
                }
            }
            const bool wfOk = maxEnergy[0] <= 1.005f && maxEnergy[1] <= 1.005f && maxEnergy[2] <= 1.005f &&
                              maxEnergy[3] <= 1.005f && maxEnergy[4] <= 1.005f && maxEnergy[5] <= 1.005f;
            ACH_LOG_INFO("SelfTest", "White-furnace max directional albedo: Std={:.3f} Coat={:.3f} Cloth={:.3f} Aniso={:.3f} SSS={:.3f} Foliage={:.3f}",
                         maxEnergy[0], maxEnergy[1], maxEnergy[2], maxEnergy[3], maxEnergy[4], maxEnergy[5]);
            check(wfOk, "Phase8: Extended BRDF white-furnace <= 100% energy");
        }

        // 12. Phase 8 (T8.2): Burley Normalized Diffusion SSSS & Thin-Object Transmission
        {
            // Verify thicknessTexture JSON round-trip
            content::MaterialAsset sssMat{};
            sssMat.name             = "SssThicknessRt";
            sssMat.shadingModel     = content::ShadingModel::Subsurface;
            sssMat.subsurfaceColor  = { 0.95f, 0.18f, 0.08f };
            sssMat.subsurfaceRadius = 0.80f;
            sssMat.thicknessTexture.id = 0x123456789ABCDEF0ull;
            const JsonValue sj = reflect::toJson(content::AssetDatabase::materialType(), &sssMat, nullptr);
            content::MaterialAsset sssOut{};
            reflect::fromJson(content::AssetDatabase::materialType(), &sssOut, sj, nullptr);
            // Asset refs serialize as paths and need an asset resolver: check the field is registered as a texture ref instead.
            const reflect::FieldInfo* thickField = content::AssetDatabase::materialType().field("thicknessTexture");
            check(thickField && thickField->type == reflect::FieldType::Asset && thickField->assetKind == reflect::AssetKind::Texture &&
                  sssOut.shadingModel == content::ShadingModel::Subsurface && sssOut.subsurfaceRadius == sssMat.subsurfaceRadius,
                  "Phase8 T8.2: MaterialAsset thicknessTexture field + SSS JSON round-trip");

            // Verify 1D Burley normalized diffusion CDF normalization, chromatic shadow-edge
            // red > green > blue bleeding, and monotonic Burley thin-object transmission.
            auto burleyCdf = [](f32 x, f32 d) {
                return 0.5f - 0.125f * std::exp(-x / d) - 0.375f * std::exp(-x / (3.0f * d));
            };
            constexpr f32 u[7] = { 0.0f, 0.027778f, 0.111111f, 0.250000f, 0.444444f, 0.694444f, 1.0f };
            const f32 dCh[3] = { 0.96f * 0.035f, 0.16f * 0.035f, 0.06f * 0.035f };
            const f32 rMax = 3.5f * dCh[0];
            f32 sumNorm[3]{}, stepBleed[3]{};
            for (int c = 0; c < 3; ++c)
            {
                const f32 a1 = 0.5f * u[1] * rMax;
                const f32 wc = 2.0f * burleyCdf(a1, dCh[c]);
                f32 wSum = wc;
                f32 bleed = 0.0f;  // step edge: left (-x) = 1.0 lit, center/right (+x) = 0.0 shadow
                for (int k = 1; k <= 6; ++k)
                {
                    const f32 a = 0.5f * (u[k - 1] + u[k]) * rMax;
                    const f32 b = (k == 6 ? 1.0f : 0.5f * (u[k] + u[k + 1])) * rMax;
                    const f32 wb = (std::max)(burleyCdf(b, dCh[c]) - burleyCdf(a, dCh[c]), 0.0f);
                    wSum += 2.0f * wb;
                    bleed += wb;  // only the lit (-x) half contributes
                }
                sumNorm[c] = wSum;
                stepBleed[c] = bleed / wSum;
            }
            const bool burleyNormOk = sumNorm[0] > 0.70f && sumNorm[0] <= 1.0001f &&
                                      sumNorm[1] > 0.98f && sumNorm[1] <= 1.0001f &&
                                      sumNorm[2] > 0.99f && sumNorm[2] <= 1.0001f;
            const bool redBleedOk = stepBleed[0] > stepBleed[1] && stepBleed[1] > stepBleed[2] && stepBleed[0] > 0.25f;

            auto burleyTrans = [](f32 s, f32 d) {
                return 0.25f * std::exp(-s / d) + 0.75f * std::exp(-s / (3.0f * d));
            };
            const f32 tThin  = burleyTrans(0.005f, 0.96f * 0.06f);
            const f32 tEar   = burleyTrans(0.030f, 0.96f * 0.06f);
            const f32 tThick = burleyTrans(0.500f, 0.96f * 0.06f);
            const bool transOk = tThin > 0.90f && tEar > 0.50f && tThick < 0.05f && tThin > tEar && tEar > tThick;
            ACH_LOG_INFO("SelfTest", "Burley SSSS: norm=({:.3f},{:.3f},{:.3f}) stepBleed=({:.3f},{:.3f},{:.3f}) trans(5mm/3cm/50cm)=({:.3f},{:.3f},{:.3f})",
                         sumNorm[0], sumNorm[1], sumNorm[2], stepBleed[0], stepBleed[1], stepBleed[2], tThin, tEar, tThick);
            check(burleyNormOk && redBleedOk && transOk, "Phase8 T8.2: Burley diffusion CDF, chromatic shadow bleed & transmission");
        }

        Navigation::check(m_jobs, check);  // T24.1
        mind::checkMinds(*m_assets, check);  // T24.2
        mind::checkPlaces(*m_assets, check);  // T26.5
        story::checkStories(*m_assets, check);  // T24.3

        m_scenePath.clear();
        m_dirty = false;
        select(m_scene.findByName(m_options.select.empty() ? "Gold Sphere" : m_options.select));
        ACH_LOG_INFO("SelfTest", "Self test {} ({} failure(s))", failures == 0 ? "PASSED" : "FAILED", failures);
    }

    void EditorApp::notify(std::string msg)
    {
        m_status = std::move(msg);
        m_statusTime = 6.0f;
    }
}
