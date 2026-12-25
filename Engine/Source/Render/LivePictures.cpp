// T26.9: see LivePictures.h.
#include <Acheron/Render/LivePictures.h>

#include <Acheron/Audio/Clip.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/World/Scene.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>

namespace acheron::render
{
    using namespace gfx;
    using namespace world;

    namespace
    {
        constexpr u32 kFirstView = 64;    // numbers of viewports: below are players and the Studio's panes
        constexpr u32 kFinerThing = 2;    // a thing is drawn twice as large to each side: smooth edges without a history
        constexpr u32 kSettle = 120;      // frames in which a new thing is drawn again and again: its textures are still on their way
        constexpr f64 kKeep = 2.0;        // s that a picture nobody asks for stays
        constexpr f32 kStageFov = 24.0f;  // degrees: a long lens, as for the picture of a thing for sale

        struct Loaded
        {
            std::unique_ptr<FilmReader> reader;
            content::AudioClipAsset sound;
            bool hasSound{ false };
            std::string error;
            std::vector<FilmLine> lines;
        };

        std::vector<FilmLine> linesOf(const std::filesystem::path& film, const std::string& language)
        {
            for (const std::string& end : { "." + language + ".srt", std::string(".srt") })
            {
                std::ifstream f(std::filesystem::path(film).replace_extension(end), std::ios::binary);
                if (f) return readFilmLines(std::string{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() });
            }
            return {};
        }

        // What another place looks like: as the game, without what only pays on the whole screen.
        RenderSettings cameraSettings(const RenderSettings& s, bool plain)
        {
            RenderSettings p = s;
            p.renderScale = 1.0f;
            p.dynamicResolution = false;
            p.debugView = DebugView::Lit;
            p.grid = p.selectionOutline = false;
            p.motionBlur = p.depthOfField = p.godRays = p.rainOnCamera = false;
            p.brightness = 1.0f;        // the finished picture gets the player's once
            p.colorVision = 0;
            p.cascadeResolution = (std::min)(s.cascadeResolution, 1024u);
            p.clusterLodPixels = (std::max)(s.clusterLodPixels, 1.5f);
            p.manyLights = false;
            p.cookPakTextures = s.cookPakTextures;
            p.adaptiveShading = false;
            if (plain)
            {
                p.volumetricClouds = p.volumetricFog = p.contactShadows = p.localExposure = p.gtao = false;
                p.cascadeCount = (std::min)(s.cascadeCount, 2u);
            }
            return p;
        }

        // A thing in the light of a studio: nothing of the world around the player.
        RenderSettings stageSettings(const RenderSettings& s)
        {
            RenderSettings p = cameraSettings(s, true);
            p.taa = p.autoExposure = p.bloom = p.atmosphere = p.fogVolumes = p.cirrus = p.localExposure = p.nightLight = false;
            p.weather = p.surfaceLayers = p.ocean = p.rivers = p.underwater = p.largeTerrain = p.biomes = p.grass = p.decals = false;
            p.fur = p.furCoat = p.cloth = p.impostors = p.lookZones = p.colorGrading = p.lightning = p.aurora = p.sharedAir = p.timeOfDay = false;
            p.weatherFlakes = p.terrainHorizonShadow = p.litParticles = p.particleFog = p.bentNormals = p.adaptiveCloudQueue = false;
            p.timeOverride = -1.0f;
            p.weatherOverride = -1;
            p.weatherKind = 0;
            p.sharpen = 0.0f;
            p.specularAA = true;
            p.areaLights = p.localLightShadows = false;
            p.cascadeCount = 1;
            return p;
        }

        ecs::EntityId playerOf(Scene& scene)
        {
            ecs::EntityId found = ecs::kNullEntity;
            scene.registry().each<CharacterControllerComponent>([&](ecs::EntityId e, const CharacterControllerComponent& c) {
                if (found == ecs::kNullEntity && c.enablePlayerInput && (scene.localPlayer() < 0 || c.player == scene.localPlayer())) found = e;
            });
            return found;
        }

        void eachBelow(const Scene& scene, ecs::EntityId e, const std::function<void(ecs::EntityId)>& use)
        {
            use(e);
            for (const ecs::EntityId c : scene.childrenOf(e)) eachBelow(scene, c, use);
        }
    }

    struct LivePictures::Slot
    {
        std::string path;
        u64 id{ 0 };
        std::array<gfx::TextureHandle, 2> sides{};
        gfx::TextureHandle target{};           // what the renderer draws into
        u32 width{ 0 }, height{ 0 }, finer{ 0 };
        u16 mips{ 1 };
        u32 shown{ 0 };
        bool drawn{ false }, ready{ false };
        f64 askedFor{ 0.0 };

        // a film
        std::string file, failed;         // failed: this file cannot be played; said once
        std::future<Loaded> loading;
        std::unique_ptr<FilmReader> reader;
        std::array<gfx::BufferHandle, kMaxFramesInFlight> bytes{};
        u64 bytesSize{ 0 };
        std::shared_ptr<const FilmPicture> next;
        std::vector<FilmLine> lines;
        std::chrono::steady_clock::time_point last{};
        f64 clock{ 0.0 };
        bool running{ false }, loop{ false }, flat{ false }, over{ false };
        f32 volume{ 1.0f };
        u32 round{ 0 };
        u64 sound{ 0 }, playing{ 0 };     // its clip, and the call
        ecs::EntityId speaker{ ecs::kNullEntity };
        Vec3 at{};

        // a camera
        u32 view{ kInvalidIndex };
        bool cut{ true }, plain{ false };
        f64 lastView{ -1.0 }, due{ 0.0 };
        RenderView from{};

        // a stage
        std::unique_ptr<Scene> stage;
        std::string what, material;
        ThingWish wish;
        ecs::EntityId holder{ ecs::kNullEntity }, inner{ ecs::kNullEntity }, sun{ ecs::kNullEntity }, rim{ ecs::kNullEntity }, room{ ecs::kNullEntity };
        ecs::EntityId of{ ecs::kNullEntity };  // it copies this one of the game
        std::vector<std::pair<ecs::EntityId, ecs::EntityId>> copies;  // of the game, on the stage
        u64 seenRevision{ 0 };
        u32 settle{ 0 };
        bool wanted{ false };
    };

    std::string screenPath(const Scene& scene, ecs::EntityId e)
    {
        const auto* s = scene.registry().tryGet<ScreenComponent>(e);
        if (!s) return {};
        return s->name.empty() ? std::format("live://screen/{:016x}", scene.uuid(e)) : "live://" + s->name;
    }

    LivePictures::LivePictures(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets), m_classes(std::make_unique<entity::ClassLibrary>(assets))
    {
        const auto cs = [&](const char* name, const char* entry) { return device.pipelines().createCompute({ name, { "World/LivePicture.hlsl", entry, "cs_6_6" } }); };
        m_film = cs("LivePicture.Film", "FilmCS");
        m_take = cs("LivePicture.Take", "TakeCS");
        m_mip  = cs("LivePicture.Mip", "MipCS");
    }

    LivePictures::~LivePictures()
    {
        audio = nullptr;  // it may be gone already
        for (auto& [path, s] : m_slots) release(*s);
    }

    void LivePictures::clear()
    {
        for (auto it = m_slots.begin(); it != m_slots.end();)
        {
            if (it->first == "live://film") { ++it; continue; }
            release(*it->second);
            it = m_slots.erase(it);
        }
        m_views.clear();
    }

    LivePictures::Slot& LivePictures::slot(const std::string& path)
    {
        auto& s = m_slots[path];
        if (!s)
        {
            s = std::make_unique<Slot>();
            s->path = path;
            s->id = m_assets.liveTexture(path);
        }
        s->askedFor = m_time;
        return *s;
    }

    void LivePictures::release(Slot& s)
    {
        closeFilm(s);
        m_assets.showLive(s.id, kInvalidIndex, 0, 0);
        for (gfx::TextureHandle& t : s.sides) if (t.isValid()) { m_device.destroy(t); t = {}; }
        if (s.target.isValid()) { m_device.destroy(s.target); s.target = {}; }
        if (s.view != kInvalidIndex) m_freeViews.push_back(std::exchange(s.view, kInvalidIndex));
        s.ready = s.drawn = false;
        s.width = s.height = 0;
        s.stage.reset();
    }

    // False: there is no such size.
    bool LivePictures::resize(Slot& s, u32 width, u32 height, u32 finer)
    {
        width = std::clamp(width, 8u, 4096u); height = std::clamp(height, 8u, 4096u);
        while (finer > 1 && (width * finer > 4096 || height * finer > 4096)) --finer;
        if (s.width == width && s.height == height && s.finer == finer && s.sides[0].isValid()) return true;
        m_assets.showLive(s.id, kInvalidIndex, 0, 0);
        for (gfx::TextureHandle& t : s.sides) if (t.isValid()) { m_device.destroy(t); t = {}; }
        if (s.target.isValid()) { m_device.destroy(s.target); s.target = {}; }
        s.width = width; s.height = height; s.finer = finer;
        s.mips = TextureDesc::fullMipCount(width, height);
        s.ready = s.drawn = false;
        s.cut = true;
        TextureDesc d{};
        d.width = width; d.height = height;
        d.mipLevels = s.mips;
        d.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        d.usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        d.name = "LivePicture " + s.path;
        for (gfx::TextureHandle& t : s.sides) t = m_device.createTexture(d);
        if (finer > 0)
        {
            TextureDesc r{};
            r.width = width * finer; r.height = height * finer;
            r.format = DXGI_FORMAT_R8G8B8A8_UNORM;
            r.usage = TextureUsage::RenderTarget | TextureUsage::ShaderResource;
            r.clearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            r.name = "LivePicture.Target";
            s.target = m_device.createTexture(r);
        }
        return true;
    }

    // ---- films --------------------------------------------------------------------------------
    void LivePictures::openFilm(Slot& s, const std::string& file)
    {
        closeFilm(s);
        s.file = file;
        s.failed.clear();
        s.over = false;
        s.clock = 0.0;
        s.round = 0;
        const std::filesystem::path disk = std::filesystem::path(m_assets.contentRoot()) / file;
        const bool known = m_assets.audioClip(content::AssetDatabase::idFromPath(file)) != nullptr;
        s.loading = std::async(std::launch::async, [disk, file, known, loop = s.loop, root = m_assets.contentRoot(), language = language] {
            Loaded l;
            l.reader = std::make_unique<FilmReader>();
            if (!isFilmFile(file)) { l.error = "a film is an .mp4, .m4v, .mov, .wmv or .avi file"; return l; }
            if (!l.reader->open(disk, loop, l.error)) return l;
            std::string silent;
            if (!known && l.reader->format().sound) l.hasSound = audio::readSoundClip(root, file, l.sound, silent);
            l.lines = linesOf(disk, language);
            return l;
        });
    }

    void LivePictures::closeFilm(Slot& s)
    {
        if (s.loading.valid()) (void)s.loading.get();
        if (s.reader) m_stats.late += s.reader->late();
        s.reader.reset();
        s.next.reset();
        s.lines.clear();
        s.file.clear();
        s.running = false;
        if (s.playing && audio) audio->stop(s.playing, 0.05f);
        s.playing = 0;
        for (gfx::BufferHandle& b : s.bytes) if (b.isValid()) { m_device.destroy(b); b = {}; }
        s.bytesSize = 0;
    }

    void LivePictures::stepFilm(Slot& s, const Moment& now, bool playing)
    {
        if (s.loading.valid() && (now.deterministic || s.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
        {
            Loaded l = s.loading.get();
            if (!l.error.empty())
            {
                s.failed = l.error;
                s.over = true;
                ACH_LOG_WARN("Film", "{}: {}", s.file, l.error);
                return;
            }
            s.reader = std::move(l.reader);
            s.lines = std::move(l.lines);
            const FilmFormat& f = s.reader->format();
            ACH_LOG_INFO("Film", "{}: {} x {}, {:.2f} pictures a second, {:.1f} s{}{}", s.file, f.width, f.height, f.rate, f.seconds, f.sound ? "" : ", silent",
                         s.lines.empty() ? std::string() : std::format(", {} lines", s.lines.size()));
            s.sound = content::AssetDatabase::idFromPath(s.file);
            if (l.hasSound) s.sound = m_assets.addAudioClip(s.file, std::move(l.sound));
            else if (!m_assets.audioClip(s.sound)) s.sound = 0;
            resize(s, f.width, f.height, 0);
        }
        if (!s.reader || s.over) return;

        const auto say = [&] {
            if (s.playing && audio) audio->stop(s.playing, 0.02f);
            s.playing = 0;
            if (!audio || s.sound == 0 || s.volume <= 0.0f) return;
            audio::SoundCall c;
            c.sound = s.sound; c.entity = s.speaker; c.at = s.at; c.volume = s.volume; c.flat = s.flat; c.always = true;
            s.playing = audio->play(m_assets, c);
        };
        const auto time = std::chrono::steady_clock::now();
        if (!s.flat && !now.playing)  // the game stands still, and its sounds with it
        {
            s.last = time;
            if (auto p = s.reader->take(s.clock)) s.next = std::move(p);
            return;
        }
        if (playing && !s.running)
        {
            s.running = true;
            s.last = time;
            say();
        }
        else if (playing) s.clock += now.deterministic ? static_cast<f64>(now.dt) : std::chrono::duration<f64>(time - s.last).count();
        else if (s.running) { if (s.playing && audio) audio->stop(s.playing, 0.05f); s.playing = 0; s.running = false; s.over = true; return; }
        s.last = time;
        if (auto p = s.reader->take(s.clock))
        {
            if (p->round != s.round) { s.round = p->round; if (s.running) say(); }
            s.next = std::move(p);
        }
        if (!s.loop && s.reader->ended() && s.clock > s.reader->format().seconds) s.over = true;
        if (const std::string e = s.reader->error(); !e.empty() && s.failed.empty()) { s.failed = e; ACH_LOG_WARN("Film", "{}: {}", s.file, e); }
    }

    bool LivePictures::playFilm(const std::string& path, f32 volume, bool loop)
    {
        if (!isFilmFile(path)) return false;
        Slot& s = slot("live://film");
        s.volume = volume;
        s.loop = loop;
        s.flat = true;
        if (s.ready || s.drawn) { m_assets.showLive(s.id, kInvalidIndex, 0, 0); s.ready = s.drawn = false; }
        openFilm(s, path);
        return true;
    }

    void LivePictures::stopFilm()
    {
        const auto it = m_slots.find("live://film");
        if (it == m_slots.end()) return;
        if (audio) audio->setSnapshot("Film", false);
        release(*it->second);
        m_slots.erase(it);
    }

    bool LivePictures::filmPlaying() const
    {
        const auto it = m_slots.find("live://film");
        return it != m_slots.end() && !it->second->over;
    }

    f64 LivePictures::filmSeconds() const
    {
        const auto it = m_slots.find("live://film");
        return it != m_slots.end() ? it->second->clock : 0.0;
    }

    u64 LivePictures::filmTexture() const
    {
        const auto it = m_slots.find("live://film");
        return it != m_slots.end() && it->second->ready ? it->second->id : 0;
    }

    Vec2 LivePictures::filmSize() const
    {
        const auto it = m_slots.find("live://film");
        return it != m_slots.end() ? Vec2{ static_cast<f32>(it->second->width), static_cast<f32>(it->second->height) } : Vec2{ 0, 0 };
    }

    const FilmLine* LivePictures::filmLine() const
    {
        const auto it = m_slots.find("live://film");
        if (it == m_slots.end() || !it->second->running) return nullptr;
        for (const FilmLine& l : it->second->lines) if (l.from <= it->second->clock && it->second->clock < l.to) return &l;
        return nullptr;
    }

    bool LivePictures::screenPlaying(const Scene& scene, ecs::EntityId screen) const
    {
        const auto it = m_slots.find(screenPath(scene, screen));
        return it != m_slots.end() && !it->second->file.empty() && !it->second->over;
    }

    void LivePictures::restart(const Scene& scene, ecs::EntityId screen)
    {
        const auto it = m_slots.find(screenPath(scene, screen));
        if (it != m_slots.end() && !it->second->file.empty()) openFilm(*it->second, std::string(it->second->file));
    }

    // ---- once per frame -----------------------------------------------------------------------
    void LivePictures::turn()
    {
        for (auto& [path, s] : m_slots)
        {
            if (!s->drawn) continue;
            s->drawn = false;
            s->shown ^= 1;
            s->ready = true;
            m_assets.showLive(s->id, m_device.get(s->sides[s->shown]).srv, s->width, s->height);
        }
    }

    void LivePictures::update(Scene& scene, const RenderSettings& settings, const Moment& now)
    {
        const auto t0 = std::chrono::steady_clock::now();
        ++m_tick;
        ++m_stats.frames;
        m_time += now.dt;
        m_views.clear();
        turn();
        for (auto& [path, s] : m_slots) s->wanted = false;

        // Who shows what. A picture is wanted where somebody sees it: on a mesh, in a menu, thrown by a lamp.
        m_wanted.assign(now.seen.begin(), now.seen.end());
        auto& reg = scene.registry();
        reg.each<LightComponent>([&](ecs::EntityId, const LightComponent& l) { if (l.pattern.isValid()) m_wanted.push_back(l.pattern.id); });
        const auto isSeen = [&](const MeshRendererComponent& mr, const TransformComponent& t, f32 reach) {
            const content::MeshAsset* mesh = m_assets.mesh(mr.mesh.id);
            if (!mesh || !mr.visible || mr.hiddenHere) return false;
            const auto& M = t.world.m;
            const f32 scale = (std::max)({ Vec3(M._11, M._12, M._13).length(), Vec3(M._21, M._22, M._23).length(), Vec3(M._31, M._32, M._33).length() });
            const f32 radius = mesh->sphere.w * scale;
            const Vec3 centre = t.world.transformVector(mesh->sphere.xyz());
            for (const Eye& eye : now.eyes)
            {
                const Vec3 to = (t.worldPosition - eye.position).toFloat() + centre;
                const f32 d = to.length();
                if (d - radius > reach) continue;
                if (d <= radius) return true;
                const f32 tall = std::tan(eye.fovY * 0.5f), half = std::atan(tall * std::sqrt(1.0f + eye.aspect * eye.aspect));  // to the corner of the picture
                if (std::acos(std::clamp(Vec3::dot(to, eye.forward) / d, -1.0f, 1.0f)) <= half + std::asin((std::min)(radius / d, 1.0f))) return true;
            }
            return false;
        };
        struct Screen { ecs::EntityId e; ScreenComponent* s; MeshRendererComponent* mr; const TransformComponent* t; bool seen; };
        std::vector<Screen> screens;
        reg.each<ScreenComponent, TransformComponent>([&](ecs::EntityId e, ScreenComponent& s, TransformComponent& t) {
            auto* mr = reg.tryGet<MeshRendererComponent>(e);
            if (!settings.livePictures || !s.on) { if (mr) mr->materialShown = 0; return; }
            const bool seen = mr && isSeen(*mr, t, s.reach);
            screens.push_back({ e, &s, mr, &t, seen });
            if (seen && s.shows == ScreenShows::Other && !s.other.empty()) m_wanted.push_back(content::AssetDatabase::idFromPath("live://" + s.other));
        });
        m_stats.screens = static_cast<u32>(screens.size());
        for (Screen& c : screens)
        {
            const ScreenComponent& s = *c.s;
            u64 texture = 0;
            if (s.shows == ScreenShows::Other) texture = s.other.empty() ? 0 : m_assets.liveTexture("live://" + s.other);
            else
            {
                Slot& l = slot(screenPath(scene, c.e));
                texture = l.id;
                const bool wanted = c.seen || !c.mr || std::ranges::find(m_wanted, l.id) != m_wanted.end();
                if (s.shows == ScreenShows::Film)
                {
                    const bool plays = s.playing;
                    l.loop = s.loop; l.volume = s.volume; l.speaker = c.e; l.flat = false;
                    l.at = c.t->worldPosition.toFloat();
                    if (l.file != s.film || (now.playing && plays && !l.running && l.over && l.failed.empty())) { if (s.film.empty()) closeFilm(l); else openFilm(l, s.film); }
                    if (!l.file.empty()) stepFilm(l, now, plays);
                    if (l.reader) l.reader->setLoop(s.loop);
                    l.wanted = wanted;
                }
                else
                {
                    if (!l.file.empty()) closeFilm(l);
                    ecs::EntityId from = scene.find(s.camera);
                    if (from == ecs::kNullEntity) from = c.e;
                    const auto* cam = reg.tryGet<CameraComponent>(from);
                    const auto* at = reg.tryGet<TransformComponent>(from);
                    const f64 step = s.perSecond > 0.0f ? 1.0 / s.perSecond : 0.0;
                    if (cam && at && wanted && (l.lastView < 0.0 || m_time - l.lastView >= step * 0.999))
                    {
                        resize(l, static_cast<u32>((std::max)(s.width, 8)), static_cast<u32>((std::max)(s.height, 8)), 1);
                        RenderView& v = l.from;
                        v = {};
                        v.position = at->worldPosition;
                        v.forward  = at->world.transformVector({ 0, 0, 1 }).normalized();
                        v.view     = RenderView::makeView(v.position, v.forward, at->world.transformVector({ 0, 1, 0 }).normalized());
                        v.nearPlane = cam->nearPlane;
                        v.fovY   = cam->fovDegrees * kDegToRad;
                        v.width  = l.width; v.height = l.height;
                        v.aspect = static_cast<f32>(l.width) / static_cast<f32>(l.height);
                        if (cam->flat)
                        {
                            v.orthographic = true;
                            v.orthoHeight  = cam->flatHeight;
                            v.position     = v.position - DVec3(v.forward * 200.0f);
                            v.clear        = 200.0f;
                            v.view         = RenderView::makeView(v.position, v.forward, at->world.transformVector({ 0, 1, 0 }).normalized());
                            v.projection   = RenderView::makeOrthoProjection(cam->flatHeight * v.aspect, cam->flatHeight, 0.05f, 4000.0f);
                        }
                        else v.projection = RenderView::makeProjection(v.fovY, v.aspect, v.nearPlane);
                        v.deltaTime = l.lastView < 0.0 ? now.dt : static_cast<f32>(m_time - l.lastView);
                        l.plain = s.plain;
                        l.due   = l.lastView < 0.0 ? 1e6 : (m_time - l.lastView) / (std::max)(step, 1.0 / 120.0);
                        m_views.push_back(&l);
                    }
                }
            }
            if (!c.mr) continue;
            // Dark glass, and behind it the picture: its light is what the material sends out.
            const std::string path = std::format("live://material/{:016x}", scene.uuid(c.e));
            const u64 id = content::AssetDatabase::idFromPath(path);
            if (!m_assets.material(id)) { content::MaterialAsset m; m.name = "Screen"; (void)m_assets.addOwnMaterial(path, m); }
            content::MaterialAsset& m = *m_assets.material(id);
            m.baseColor = { 0.012f, 0.012f, 0.013f };
            m.metallic = 0.0f;
            m.roughness = s.roughness;
            m.emissive = { 1.0f, 1.0f, 1.0f };
            m.emissiveIntensity = s.brightness;
            m.emissiveTexture = AssetRef{ texture };
            c.mr->materialShown = id;
        }

        // The film over the whole screen
        if (const auto it = m_slots.find("live://film"); it != m_slots.end())
        {
            it->second->askedFor = m_time;
            it->second->wanted = true;
            stepFilm(*it->second, now, true);
            if (audio) audio->setSnapshot("Film", true);
            m_views.clear();  // nobody sees them now
        }

        // Cameras take turns: whoever is furthest behind comes first.
        const u32 most = now.deterministic ? static_cast<u32>(m_views.size()) : (std::max)(settings.livePictureViews, 1u);
        if (m_views.size() > most)
        {
            std::ranges::sort(m_views, [](const Slot* a, const Slot* b) { return a->due != b->due ? a->due > b->due : a->path < b->path; });
            m_views.resize(most);
        }

        if (settings.livePictures)
            for (const ThingWish& w : now.things)
            {
                Slot& s = slot(w.path);
                if (w.what.empty()) { if (s.stage) release(s); s.wish = w; continue; }
                const bool same = s.wish == w;
                if (!s.stage || s.what != w.what || s.material != w.material || (s.of != ecs::kNullEntity && (!scene.isValid(s.of) || s.seenRevision != scene.revision())))
                {
                    s.what = w.what; s.material = w.material;
                    s.wish = w;
                    buildStage(s, scene);
                    s.settle = kSettle;
                }
                resize(s, w.width, w.height, kFinerThing);
                s.wish = w;
                if (!same || !s.ready || s.of != ecs::kNullEntity) s.settle = (std::max)(s.settle, 1u);
                s.wanted = s.settle > 0;
                if (s.settle > 0) --s.settle;
            }

        m_stats.cameras = m_stats.films = m_stats.things = 0;
        for (auto it = m_slots.begin(); it != m_slots.end();)
        {
            Slot& s = *it->second;
            if (m_time - s.askedFor > kKeep) { release(s); it = m_slots.erase(it); continue; }
            ++(s.stage ? m_stats.things : !s.file.empty() ? m_stats.films : m_stats.cameras);
            ++it;
        }
        m_stats.cpuMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    // ---- the stage ----------------------------------------------------------------------------
    void LivePictures::buildStage(Slot& s, Scene& game)
    {
        s.stage = std::make_unique<Scene>();
        s.copies.clear();
        s.of = ecs::kNullEntity;
        s.seenRevision = game.revision();
        Scene& st = *s.stage;
        auto& reg = st.registry();
        s.room = st.createEntity("Room");
        {
            EnvironmentComponent env{};
            env.physicalSky = env.volumetricFog = env.volumetricClouds = env.timeOfDayEnabled = false;
            env.fogDensity = 0.0f;
            env.skyZenith  = { 0.55f, 0.60f, 0.70f };
            env.skyHorizon = { 0.20f, 0.21f, 0.23f };
            env.ground     = { 0.05f, 0.045f, 0.04f };
            env.shadowDistance = 12.0f;
            reg.emplace<EnvironmentComponent>(s.room) = env;
        }
        const auto light = [&](const char* name, LightType type, const Vec3& color) {
            const ecs::EntityId e = st.createEntity(name);
            auto& l = reg.emplace<LightComponent>(e);
            l.type = type; l.color = color; l.castShadows = type == LightType::Directional; l.range = 14.0f;
            return e;
        };
        s.sun = light("Key", LightType::Directional, { 1.0f, 0.96f, 0.90f });
        s.rim = light("Rim", LightType::Point, { 0.75f, 0.86f, 1.0f });
        s.holder = st.createEntity("Holder");
        s.inner  = st.createEntity("Inner", s.holder);

        if (s.what.starts_with("entity:"))
        {
            const std::string name = s.what.substr(7);
            s.of = name == "player" ? playerOf(game) : game.findByName(name);
            if (s.of != ecs::kNullEntity)
                eachBelow(game, s.of, [&](ecs::EntityId e) {
                    if (!game.registry().has<MeshRendererComponent>(e)) return;
                    const ecs::EntityId c = st.createEntity("Copy", s.inner);
                    reg.emplace<MeshRendererComponent>(c);
                    s.copies.emplace_back(e, c);
                });
        }
        else if (const u64 id = m_assets.resolve(s.what, s.what.ends_with(".achclass") ? reflect::AssetKind::Class : reflect::AssetKind::Mesh); id && m_assets.entityClass(id))
            (void)m_classes->spawn(st, id, {}, Quat::identity(), s.inner);
        else if (id && m_assets.mesh(id))
        {
            const ecs::EntityId e = st.createEntity("Mesh", s.inner);
            auto& mr = reg.emplace<MeshRendererComponent>(e);
            mr.mesh = AssetRef{ id };
            if (!s.material.empty()) mr.material = AssetRef{ m_assets.resolve(s.material, reflect::AssetKind::Material) };
        }
        else ACH_LOG_WARN("Interface", "A menu shows '{}': there is no such class or mesh", s.what);

        // As large as the ball around it, whatever its size: the same light and the same shadows for a ring and for a ship.
        poseStage(s, game, {});
        AABB box;
        reg.each<MeshRendererComponent, TransformComponent>([&](ecs::EntityId, const MeshRendererComponent& mr, const TransformComponent& t) {
            const content::MeshAsset* m = m_assets.mesh(mr.shown && mr.shown != ~0ull ? mr.shown : mr.mesh.id);
            if (!m || !mr.visible || !m->bounds.isValid()) return;
            for (u32 i = 0; i < 8; ++i)
                box.expand(t.world.transformPoint({ (i & 1) ? m->bounds.max.x : m->bounds.min.x, (i & 2) ? m->bounds.max.y : m->bounds.min.y, (i & 4) ? m->bounds.max.z : m->bounds.min.z }));
        });
        if (!box.isValid()) return;
        const Vec3 centre = (box.min + box.max) * 0.5f, half = (box.max - box.min) * 0.5f;
        f32 round = 0.0f;  // the balls around its meshes are often closer than the corners of the box
        reg.each<MeshRendererComponent, TransformComponent>([&](ecs::EntityId, const MeshRendererComponent& mr, const TransformComponent& t) {
            const content::MeshAsset* m = m_assets.mesh(mr.shown && mr.shown != ~0ull ? mr.shown : mr.mesh.id);
            if (!m || !mr.visible || !m->bounds.isValid()) return;
            const auto& M = t.world.m;
            const f32 scale = (std::max)({ Vec3(M._11, M._12, M._13).length(), Vec3(M._21, M._22, M._23).length(), Vec3(M._31, M._32, M._33).length() });
            round = (std::max)(round, (t.world.transformPoint(m->sphere.xyz()) - centre).length() + m->sphere.w * scale);
        });
        const f32 size = 1.0f / (std::max)((std::min)(half.length(), round), 1e-4f);
        TransformComponent& in = st.transform(s.inner);
        in.scale = { size, size, size };
        in.position = DVec3(centre * -size);
        s.askedFor = m_time;
    }

    void LivePictures::poseStage(Slot& s, Scene& game, const DVec3& at)
    {
        Scene& st = *s.stage;
        const ThingWish& w = s.wish;
        TransformComponent& holder = st.transform(s.holder);
        holder.position = at;
        holder.rotation = Quat::fromEulerDegrees({ 0.0f, w.turn, 0.0f });
        // The viewer stands at +z and looks back: a thing is seen from the front.
        TransformComponent& sun = st.transform(s.sun);
        sun.rotation = Quat::fromEulerDegrees({ 38.0f, 180.0f + 38.0f, 0.0f });
        TransformComponent& rim = st.transform(s.rim);
        rim.position = at + DVec3(Vec3{ -1.9f, 1.7f, -2.3f });
        st.registry().get<LightComponent>(s.sun).intensity = 2.6f * w.light;
        st.registry().get<LightComponent>(s.rim).intensity = 16.0f * w.light;
        st.registry().get<EnvironmentComponent>(s.room).ambientIntensity = 0.55f * w.light;

        if (s.of != ecs::kNullEntity && game.isValid(s.of))
        {
            const Mat4 back = game.transform(s.of).world.withTranslation({ 0, 0, 0 }).inverse();
            const DVec3 origin = game.transform(s.of).worldPosition;
            for (const auto& [from, to] : s.copies)
            {
                const auto* mr = game.registry().tryGet<MeshRendererComponent>(from);
                if (!mr) continue;
                auto& c = st.registry().get<MeshRendererComponent>(to);
                c = *mr;
                c.posedAs = from.pack();
                c.hiddenHere = false;
                c.impostor = false;
                const TransformComponent& t = game.transform(from);
                const Mat4 rel = t.world.withTranslation((t.worldPosition - origin).toFloat()) * back;
                TransformComponent& own = st.transform(to);
                DirectX::XMVECTOR scale, turn, place;
                if (DirectX::XMMatrixDecompose(&scale, &turn, &place, rel.toXM())) { own.position = DVec3(Vec3(place)); own.rotation = Quat(turn).normalized(); own.scale = Vec3(scale); }
            }
        }
        st.updateTransforms();
    }

    // ---- drawing ------------------------------------------------------------------------------
    void LivePictures::addFinish(RenderGraph& graph, Slot& s, RGTexture from, bool film)
    {
        struct Data { RGTexture from, to; };
        const u32 back = s.shown ^ 1;
        const RGTexture to = graph.importTexture(s.sides[back], D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        const u32 bytes = film ? m_device.get(s.bytes[m_device.frameSlot()]).srv : kInvalidIndex;
        const FilmFormat format = film ? s.reader->format() : FilmFormat{};
        const u32 kind = (format.hd ? 0u : 1u) | (format.fullRange ? 2u : 0u);
        graph.addPass<Data>(film ? "Film Picture" : "Live Picture", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) {
                b.computePass();
                if (from.isValid()) d.from = b.read(from);
                d.to = b.write(to, RGAccess::UnorderedAccess);
                b.sideEffect();
            },
            [this, bytes, kind, film, w = s.width, h = s.height, mips = s.mips, finer = s.finer](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(film ? m_film : m_take);
                if (!cmd.hasValidPipeline()) return;
                const u32 a[5] = { film ? bytes : ctx.srv(d.from), ctx.uav(d.to, 0), w, h, film ? kind : finer };
                cmd.setPushConstants(a, 5);
                cmd.dispatch((w + 7) / 8, (h + 7) / 8);
                cmd.setPipeline(m_mip);
                if (!cmd.hasValidPipeline()) return;
                ID3D12Resource* res = ctx.texture(d.to).resource.Get();
                u32 sw = w, sh = h;
                for (u32 m = 1; m < mips; ++m)
                {
                    const u32 dw = (std::max)(sw / 2, 1u), dh = (std::max)(sh / 2, 1u);
                    cmd.uavBarrier(res);
                    const u32 p[6] = { ctx.uav(d.to, m - 1), ctx.uav(d.to, m), dw, dh, sw, sh };
                    cmd.setPushConstants(p, 6);
                    cmd.dispatch((dw + 7) / 8, (dh + 7) / 8);
                    sw = dw; sh = dh;
                }
            });
        s.drawn = true;
    }

    void LivePictures::addPasses(RenderGraph& graph, WorldRenderer& renderer, Scene& scene, const RenderView& main, const RenderSettings& settings)
    {
        if (m_slots.empty()) return;
        const auto t0 = std::chrono::steady_clock::now();
        PipelineCache& pc = m_device.pipelines();
        if (!pc.canUse(m_film) || !pc.canUse(m_take) || !pc.canUse(m_mip)) return;
        const auto viewNumber = [&](Slot& s) {
            if (s.view == kInvalidIndex)
            {
                if (!m_freeViews.empty()) { s.view = m_freeViews.back(); m_freeViews.pop_back(); }
                else s.view = m_nextView++;
                s.cut = true;
            }
            return kFirstView + s.view;
        };

        for (auto& [path, sp] : m_slots)
        {
            Slot& s = *sp;
            if (!s.next || !s.wanted || !s.reader || !s.sides[0].isValid()) continue;
            const FilmPicture& p = *s.next;
            const u64 size = (p.bytes.size() + 3) & ~u64{ 3 };
            if (s.bytesSize < size)
            {
                for (gfx::BufferHandle& b : s.bytes)
                {
                    if (b.isValid()) m_device.destroy(b);
                    BufferDesc d{};
                    d.size = size;
                    d.usage = BufferUsage::ShaderResource;
                    d.memory = MemoryType::Upload;
                    d.name = "Film.Bytes";
                    b = m_device.createBuffer(d);
                }
                s.bytesSize = size;
            }
            std::memcpy(m_device.get(s.bytes[m_device.frameSlot()]).mapped, p.bytes.data(), p.bytes.size());
            addFinish(graph, s, {}, true);
            s.next.reset();
            ++m_stats.filmPictures;
        }

        for (Slot* s : m_views)
        {
            if (!s->target.isValid()) continue;
            const RGTexture target = graph.importTexture(s->target);
            const u32 number = viewNumber(*s);
            s->from.cameraCut = s->cut;
            s->cut = false;
            renderer.addPasses(graph, scene, s->from, cameraSettings(settings, s->plain), nullptr, target, number);
            addFinish(graph, *s, target, false);
            s->lastView = m_time;
            ++m_stats.views;
        }

        for (auto& [path, sp] : m_slots)
        {
            Slot& s = *sp;
            if (!s.stage || !s.wanted || !s.target.isValid()) continue;
            // High above the player: the numbers stay small where the graphics card counts from, and nothing of the game is near.
            const DVec3 at{ std::round(main.position.x), std::round(main.position.y) + 1500.0, std::round(main.position.z) };
            poseStage(s, scene, at);
            const ThingWish& w = s.wish;
            RenderView v{};
            v.stage  = true;
            v.width  = s.width * s.finer; v.height = s.height * s.finer;
            v.aspect = static_cast<f32>(v.width) / static_cast<f32>(v.height);
            v.fovY   = kStageFov * kDegToRad;
            const f32 tan = std::tan(v.fovY * 0.5f) * (std::min)(v.aspect, 1.0f);
            const f32 away = 1.04f / std::sin(std::atan(tan)) / std::clamp(w.zoom, 0.2f, 8.0f);
            const f32 tilt = std::clamp(w.tilt, -89.0f, 89.0f) * kDegToRad;
            const Vec3 from{ 0.0f, std::sin(tilt) * away, std::cos(tilt) * away };
            v.position  = at + DVec3(from);
            v.forward   = (from * -1.0f).normalized();
            v.view      = RenderView::makeView(v.position, v.forward, { 0, 1, 0 });
            v.nearPlane = 0.05f;
            v.projection = RenderView::makeProjection(v.fovY, v.aspect, v.nearPlane);
            v.deltaTime = main.deltaTime;
            v.cameraCut = true;
            const RGTexture target = graph.importTexture(s.target);
            renderer.addPasses(graph, *s.stage, v, stageSettings(settings), nullptr, target, viewNumber(s));
            addFinish(graph, s, target, false);
            ++m_stats.thingViews;
        }
        m_stats.cpuMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    std::string LivePictures::report() const
    {
        if (m_stats.views + m_stats.filmPictures + m_stats.thingViews == 0) return {};
        u32 late = m_stats.late;
        for (const auto& [path, s] : m_slots) if (s->reader) late += s->reader->late();
        return std::format("Live pictures (T26.9): {} screens; {} views of cameras, {} pictures of films ({} late), {} of things in menus | CPU {:.3f} ms a frame",
                           m_stats.screens, m_stats.views, m_stats.filmPictures, late, m_stats.thingViews, m_stats.cpuMs / static_cast<f64>((std::max)(m_stats.frames, u64{ 1 })));
    }

    std::string checkLivePictures(content::AssetDatabase& assets)
    {
        const u64 id = assets.resolve("live://selftest", reflect::AssetKind::Texture);
        const content::TextureAsset* t = assets.texture(id);
        if (!t || !t->live || t->srv == kInvalidIndex) return "a live picture is no texture";
        if (std::ranges::find(assets.textures(), id) != assets.textures().end()) return "a live picture is in the list of textures";
        const u32 nothing = t->srv;
        assets.showLive(id, 7, 64, 32);
        if (t->srv != 7 || t->width != 64) return "a live picture does not show what it is given";
        assets.showLive(id, kInvalidIndex, 0, 0);
        if (t->srv != nothing) return "a live picture stays when it should go dark";
        content::MaterialAsset m;
        m.name = "Own";
        const u64 own = assets.addOwnMaterial("live://material/selftest", m);
        if (!assets.material(own) || std::ranges::find(assets.materials(), own) != assets.materials().end()) return "a material of the renderer is in the list";

        Scene scene;
        const ecs::EntityId e = scene.createEntity("Monitor");
        auto& s = scene.registry().emplace<ScreenComponent>(e);
        const std::string plain = screenPath(scene, e);
        s.name = "Gate";
        if (!plain.starts_with("live://screen/") || screenPath(scene, e) != "live://Gate") return "a screen has the wrong name";
        return {};
    }
}
