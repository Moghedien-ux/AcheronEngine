// T26.1: kinds of weather in the Inspector. They lie in Content/Weather; what is changed is seen at once in the scene that has the
// kind. Docs/Gameplay/Phase26.md.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/World/Scene.h>
#include <Acheron/World/WeatherKind.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>

namespace acheron::editor
{
    using namespace world;

    namespace
    {
        struct Group { const char* title; const char* first; bool open; };  // begins with this field
        constexpr Group kGroups[] = {
            { "Sky", "clouds", true }, { "Air", "fog", true }, { "What Falls", "rain", true }, { "On the Ground", "snowCover", false },
            { "Lightning", "lightning", false }, { "Northern Lights", "aurora", false }, { "Sound", "sound", false }
        };
        u32 shade(const Vec3& c)
        {
            const auto part = [](f32 v) { return static_cast<u32>(std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f + 0.5f); };
            return ui::rgba(part(c.x), part(c.y), part(c.z));
        }
    }

    // A small picture of it: sky and fog, clouds, what falls.
    void EditorApp::drawWeatherIcon(u64 id, const ui::Rect& r)
    {
        const content::WeatherAsset* a = m_assets->weather(id);
        if (!a || !a->kind) return;
        const WeatherKind& k = *a->kind;
        ui::DrawList& dl = m_ui.draw();
        const f32 dark = 0.35f + 0.65f * std::clamp(k.sun, 0.0f, 1.0f), haze = std::clamp(k.fog * 14.0f, 0.0f, 1.0f);
        const Vec3 blue{ 0.10f, 0.27f, 0.62f }, grey{ 0.42f, 0.45f, 0.50f };
        const auto mix = [](const Vec3& x, const Vec3& y, f32 t) { return x + (y - x) * t; };
        const Vec3 fog = k.fogColor * (0.75f * dark), top = k.aurora > 0.0f ? Vec3{ 0.01f, 0.02f, 0.06f } : mix(mix(blue, grey, k.clouds) * dark, fog, haze);
        dl.gradientV(r, shade(top), shade(k.aurora > 0.0f ? mix(top, k.auroraColor * 0.6f, 0.7f) : mix(mix({ 0.45f, 0.62f, 0.85f }, grey, k.clouds) * dark, fog, 0.4f + 0.6f * haze)));
        const f32 w = r.w, h = r.h;
        const i32 heaps = static_cast<i32>(k.clouds * 5.0f + 0.5f);
        for (i32 i = 0; i < heaps && k.aurora <= 0.0f; ++i)
            dl.circleFilled({ r.x + w * (0.14f + 0.18f * static_cast<f32>(i)), r.y + h * (0.24f + 0.05f * static_cast<f32>(i % 2)) }, w * 0.115f, shade(Vec3{ 0.80f, 0.83f, 0.88f } * (0.45f + 0.55f * dark)), 16);
        const i32 drops = static_cast<i32>(k.rain * 10.0f + 0.5f), flakes = static_cast<i32>(k.flakes * 16.0f + 0.5f);
        for (i32 i = 0; i < drops; ++i)
        {
            const f32 x = std::fmod(0.13f + 0.379f * static_cast<f32>(i), 1.0f), y = std::fmod(0.07f + 0.617f * static_cast<f32>(i), 1.0f) * 0.5f + 0.4f;
            dl.line({ r.x + w * x, r.y + h * y }, { r.x + w * (x - 0.03f), r.y + h * (std::min)(y + 0.12f, 0.98f) }, ui::rgba(190, 215, 245, 220), 1.5f);
        }
        for (i32 i = 0; i < flakes; ++i)
            dl.circleFilled({ r.x + w * std::fmod(0.11f + 0.379f * static_cast<f32>(i), 1.0f), r.y + h * (std::fmod(0.05f + 0.617f * static_cast<f32>(i), 1.0f) * 0.62f + 0.34f) }, w * 0.018f, shade(k.flakeColor), 8);
        if (k.lightning > 0.0f)
        {
            const u32 c = shade(k.lightningColor);
            const Vec2 p[4]{ { r.x + w * 0.58f, r.y + h * 0.30f }, { r.x + w * 0.46f, r.y + h * 0.55f }, { r.x + w * 0.56f, r.y + h * 0.58f }, { r.x + w * 0.44f, r.y + h * 0.88f } };
            for (i32 i = 0; i < 3; ++i) dl.line(p[i], p[i + 1], c, 2.0f);
        }
        if (k.snowCover > 0.02f || k.dustCover > 0.02f)
            dl.rectFilled({ r.x, r.bottom() - h * 0.08f, w, h * 0.08f }, shade(k.snowCover >= k.dustCover ? Vec3{ 0.92f, 0.95f, 1.0f } : k.dustColor));
    }

    // All values of a kind. True: something has changed.
    bool EditorApp::drawWeatherKind(u64 id)
    {
        content::WeatherAsset* a = m_assets->weather(id);
        if (!a || !a->kind) { m_ui.textDim("This weather can not be read."); return false; }
        const bool ownFile = a->path.find("://") == std::string::npos;
        WeatherKind k = *a->kind;
        bool changed = false, open = true;
        m_ui.pushId(id);
        const ui::Rect picture = m_ui.allocate(m_ui.availableWidth(), m_ui.frameHeight() * 2.2f);
        drawWeatherIcon(id, { picture.x, picture.y, picture.h, picture.h });
        m_ui.drawText(m_ui.draw(), { picture.x + picture.h + 8.0f, picture.y + 4.0f }, a->name + (m_weatherUnsaved.contains(id) ? " *" : ""), m_ui.style().text);
        m_ui.drawText(m_ui.draw(), { picture.x + picture.h + 8.0f, picture.y + 4.0f + m_font.lineHeight() }, a->path, m_ui.style().textDim);
        for (const reflect::FieldInfo& f : weatherKindType().fields)
        {
            for (const Group& g : kGroups) if (f.name == g.first) open = m_ui.collapsingHeader(std::format("{}##weather{}", g.title, g.first), g.open);
            if (open) changed |= drawField(f, &k, id);
        }
        if (changed)
        {
            if (!m_weatherUnsaved.contains(id)) m_weatherUnsaved[id] = a->json;
            k.lightningFarthest = (std::max)(k.lightningFarthest, k.lightningNearest);
            setWeatherKind(*m_assets, id, k);
        }
        const f32 third = (m_ui.availableWidth() - 8.0f) / 3.0f;
        if (m_ui.button("Copy##weather", { third, 0 })) createWeather(id);
        m_ui.tooltip("A new kind that begins with these values.");
        m_ui.sameLine();
        if (m_ui.button("Undo All##weather", { third, 0 }) && m_weatherUnsaved.contains(id))
        {
            std::string error;
            (void)updateWeatherAsset(*m_assets, id, m_weatherUnsaved[id], error);
            m_weatherUnsaved.erase(id);
        }
        m_ui.tooltip("Back to the file.");
        m_ui.sameLine();
        if (m_ui.button("Save##weather", { third, 0 }) && ownFile) saveWeather();
        m_ui.tooltip("Writes all kinds that have changed. Saving the scene does that too.");
        m_ui.popId();
        return changed;
    }

    // Below the Environment: the kind it has, or a way to get one.
    void EditorApp::drawWeatherSection(EnvironmentComponent& env)
    {
        if (!m_ui.collapsingHeader("Weather Kind##t261", env.weatherKind.isValid())) return;
        if (env.weatherKind.isValid())
        {
            if (!env.weatherEnabled) m_ui.textDim("Weather Enabled is off: this kind is not seen.");
            (void)drawWeatherKind(env.weatherKind.id);
            return;
        }
        m_ui.textDim("The five states of Weather State are at work.");
        std::vector<std::string> names{ "Choose a kind..." };
        for (const u64 id : m_assets->weathers()) names.push_back(m_assets->nameOf(id));
        i32 chosen = 0;
        if (m_ui.combo("##weatherChoose", chosen, names) && chosen > 0)
        {
            beginEdit("Weather Kind");
            env.weatherEnabled = true;
            env.weatherKind.id = m_assets->weathers()[static_cast<usize>(chosen - 1)];
        }
        if (m_ui.button("New Kind", { m_ui.availableWidth(), 0 })) createWeather(0);
    }

    // `from`: begins with the values of this one; 0 = with the standard ones. The scene gets it if it has an Environment.
    void EditorApp::createWeather(u64 from)
    {
        const std::filesystem::path folder = std::filesystem::path(m_assets->contentRoot()) / std::string(kWeatherFolder);
        std::error_code ec;
        const std::string first = from != 0 ? m_assets->nameOf(from) + " Copy" : "Weather";
        std::string name = first;
        for (u32 i = 2; std::filesystem::exists(folder / (name + std::string(kWeatherExtension)), ec); ++i) name = std::format("{} {}", first, i);
        const content::WeatherAsset* a = from != 0 ? m_assets->weather(from) : nullptr;
        std::filesystem::create_directories(folder, ec);
        const std::string path = std::string(kWeatherFolder) + name + std::string(kWeatherExtension);
        if (!graphWriteFileAtomic((folder / (name + std::string(kWeatherExtension))).string(), writeWeather(a && a->kind ? *a->kind : WeatherKind{}, &m_assets->resolver()))) { notify(std::format("Cannot write {}", path)); return; }
        const u64 id = loadWeatherFile(*m_assets, path);
        if (id != 0) useWeather(id);
        notify(std::format("New weather: {}", path));
    }

    // The scene goes over to it.
    void EditorApp::useWeather(u64 id)
    {
        EnvironmentComponent* env = nullptr;
        m_scene.registry().each<EnvironmentComponent>([&](ecs::EntityId, EnvironmentComponent& e) { env = &e; });
        if (!env) { notify("The scene has no Environment"); return; }
        beginEdit("Weather Kind");
        env->weatherEnabled = true;
        env->weatherKind.id = id;
    }

    // --strike: the same one in every frame, so that a picture shows it.
    void EditorApp::holdStrike(const render::RenderView& view)
    {
        if (m_options.strike <= 0.0f) return;
        const Vec3 f = view.forward;
        WeatherStrike s;
        s.distance = m_options.strike;
        s.foot = view.position + DVec3{ f.x, 0.0, f.z } * (m_options.strike / (std::max)(std::hypot(f.x, f.z), 0.01f));
        s.top = 1350.0f;
        s.power[0] = 1.0f;
        s.seed = 20261224u;
        s.bolt = s.heard = true;
        m_scene.weatherNow().strikes.assign(1, s);
    }

    void EditorApp::saveWeather()
    {
        for (auto it = m_weatherUnsaved.begin(); it != m_weatherUnsaved.end();)
        {
            const content::WeatherAsset* a = m_assets->weather(it->first);
            if (!a || a->path.find("://") != std::string::npos) { it = m_weatherUnsaved.erase(it); continue; }
            if (!graphWriteFileAtomic((std::filesystem::path(m_assets->contentRoot()) / a->path).string(), a->json)) { notify(std::format("Cannot write {}", a->path)); ++it; continue; }
            notify(std::format("Saved {}", a->path));
            it = m_weatherUnsaved.erase(it);
        }
    }
}
