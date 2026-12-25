// The "Sprites" tab (T25.7): cuts an image into frames, makes flipbooks of them, says what is solid in a tile, and paints tile maps in the viewport.
// Docs/Gameplay/Phase25.md, section T25.7.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/World/Scene.h>
#include <Acheron/World/Sprites.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace acheron::editor
{
    using ui::Rect;
    using ui::rgba;
    using namespace world;

    namespace
    {
        constexpr const char* kFolder = "Content/Sprites/";
        constexpr u32 kDark = rgba(24, 25, 29), kRed = rgba(245, 115, 95), kSolid = rgba(90, 200, 255, 110);
        const std::vector<std::string> kShapes{ "Nothing", "Full", "Slope, Up To The Right", "Slope, Down To The Right", "Lower Half", "Platform, Only From Above" };
    }

    struct EditorApp::SpriteEdit
    {
        struct File
        {
            SpriteSheet doc;
            std::string text, saved, error;
            std::vector<std::string> undo, redo;
            bool kept{ false }, late{ false };  // late: the asset gets it when the mouse is let go
        };
        std::map<u64, File> files;
        u64 open{ 0 };
        bool hasKeys{ false };
        i32 frame{ 0 }, animation{ -1 };
        f32 zoom{ 3.0f }, time{ 0.0f };
        Vec2 scroll{};
        bool paint{ false }, follow{ true };       // follow: the edges of a set
        bool stroke{ false }, box{ false };
        i32 lastX{ 0 }, lastY{ 0 };
        [[nodiscard]] File* now() { const auto it = files.find(open); return it == files.end() ? nullptr : &it->second; }
    };

    bool EditorApp::spriteHasKeys() const { return m_bottomTab == kSpriteTab && m_spriteEdit && m_spriteEdit->hasKeys; }

    void EditorApp::openSprite(u64 id)
    {
        const content::SpriteAsset* a = m_assets->sprite(id);
        if (!a) return;
        if (!m_spriteEdit) m_spriteEdit = std::make_shared<SpriteEdit>();
        m_bottomTab = kSpriteTab;
        if (m_spriteEdit->open != id) { m_spriteEdit->open = id; m_spriteEdit->frame = 0; m_spriteEdit->animation = -1; m_spriteEdit->scroll = {}; }
        if (m_spriteEdit->files.contains(id)) return;
        SpriteEdit::File& f = m_spriteEdit->files[id];
        if (a->sheet) f.doc = *a->sheet;
        f.text = f.saved = writeSpriteSheet(f.doc);
    }

    u32 EditorApp::spritePicture(const content::SpriteAsset& a, i32 frame, Vec2& uv0, Vec2& uv1)
    {
        if (!a.look || !a.sheet || a.look->rgba.empty() || a.look->columns < 1) return 0;
        SpritePicture& p = m_spritePictures[a.id];
        if (p.hash != a.look->hash)
        {
            p.hash = a.look->hash;
            p.texture = m_assets->addTextureUncooked(std::format("generated://building/sprites/{:016x}/picture{:x}", a.id, p.hash), a.name + " picture", a.look->rgba.data(), a.look->width, a.look->height, false);
        }
        const content::TextureAsset* t = m_assets->texture(p.texture);
        if (!t) return 0;
        const world::SpriteSheet& s = *a.sheet;
        const f32 w = static_cast<f32>(a.look->width), h = static_cast<f32>(a.look->height);
        const f32 x = static_cast<f32>(s.margin + frame % a.look->columns * (s.frameWidth + s.spacing)), y = static_cast<f32>(s.margin + frame / a.look->columns * (s.frameHeight + s.spacing));
        uv0 = { x / w, y / h };
        uv1 = { (x + static_cast<f32>(s.frameWidth)) / w, (y + static_cast<f32>(s.frameHeight)) / h };
        return t->srv | (s.pixels ? ui::kSquarePixels : 0u) | (t->srgb ? ui::kColorPicture : 0u);
    }

    // Copies an image to Content/Sprites, unless it lies in the project already. Its path there, or "".
    std::string EditorApp::importImage(const std::string& file, const std::string& folder)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path root = fs::weakly_canonical(m_assets->contentRoot(), ec), from = fs::weakly_canonical(file, ec);
        std::string path = from.lexically_relative(root).generic_string();
        if (!path.empty() && !path.starts_with("..")) return path;
        fs::create_directories(root / folder, ec);
        const std::string stem = from.stem().string(), end = from.extension().string();
        std::string name = stem;
        for (u32 i = 2; fs::exists(root / folder / (name + end), ec); ++i) name = std::format("{} {}", stem, i);
        path = folder + name + end;
        if (!fs::copy_file(from, root / path, ec)) { notify(std::format("Cannot copy {}", file)); return {}; }
        return path;
    }
    std::string EditorApp::importSpriteImage(const std::string& file) { return importImage(file, kFolder); }

    void EditorApp::createSprite(const std::string& image)
    {
        namespace fs = std::filesystem;
        const std::string path = importSpriteImage(image);
        if (path.empty()) return;
        const fs::path root = m_assets->contentRoot();
        std::error_code ec;
        const std::string stem = fs::path(path).stem().string();
        std::string name = stem;
        for (u32 i = 2; fs::exists(root / kFolder / (name + std::string(kSpriteExtension)), ec); ++i) name = std::format("{} {}", stem, i);
        const std::string file = kFolder + name + std::string(kSpriteExtension);
        SpriteSheet s;
        s.image = path;
        const u64 id = m_assets->addSprite(file, {});
        std::string error;
        (void)updateSpriteAsset(*m_assets, id, writeSpriteSheet(s), error);
        if (const content::SpriteAsset* a = m_assets->sprite(id); a && a->look && a->look->width)
        {
            // A guess: a strip of squares, or else one picture.
            const i32 w = static_cast<i32>(a->look->width), h = static_cast<i32>(a->look->height);
            if (w % 32 || h % 32 || w * h <= 32 * 32) { s.frameHeight = h; s.frameWidth = w % h == 0 ? h : w; }
            s.pixels = h <= 512 && w <= 512;
            s.pixelsPerMetre = static_cast<f32>(s.frameHeight);
            (void)updateSpriteAsset(*m_assets, id, writeSpriteSheet(s), error);
        }
        if (!error.empty()) notify(error);
        if (!graphWriteFileAtomic((root / file).string(), writeSpriteSheet(s))) notify(std::format("Cannot write {}", file));
        openSprite(id);
    }

    void EditorApp::saveSprites()
    {
        if (!m_spriteEdit) return;
        for (auto& [id, f] : m_spriteEdit->files)
        {
            if (f.text == f.saved) continue;
            const std::filesystem::path path = std::filesystem::path(m_assets->contentRoot()) / m_assets->pathOf(id);
            if (!graphWriteFileAtomic(path.string(), f.text)) { notify(std::format("Cannot write {}", m_assets->pathOf(id))); continue; }
            f.saved = f.text;
            notify(std::format("Saved {}", m_assets->pathOf(id)));
        }
    }

    ecs::EntityId EditorApp::placeSprite(u64 id, const DVec3& at, bool map)
    {
        const content::SpriteAsset* a = m_assets->sprite(id);
        if (!a) return ecs::kNullEntity;
        beginEdit(map ? "Place Tile Map" : "Place Sprite");
        const ecs::EntityId e = m_scene.createEntity(m_assets->nameOf(id) + (map ? " Map" : ""));
        m_scene.transform(e).position = map ? DVec3{ std::floor(at.x), std::floor(at.y + 0.5), at.z } : at;
        if (map) m_scene.registry().emplace<TileMapComponent>(e).sheet.id = id;
        else
        {
            auto& s = m_scene.registry().emplace<SpriteComponent>(e);
            s.sheet.id = id;
            if (m_spriteEdit && m_spriteEdit->open == id) s.frame = m_spriteEdit->frame;
            if (a->sheet && !a->sheet->animations.empty()) s.animation = a->sheet->animations[0].name;
        }
        m_scene.updateTransforms();
        select(e);
        return e;
    }

    void EditorApp::drawSpritePanel(const Rect&)
    {
        if (!m_spriteEdit) m_spriteEdit = std::make_shared<SpriteEdit>();
        SpriteEdit& e = *m_spriteEdit;
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale, gap = 6.0f * s;
        const Rect all = m_ui.contentRegion();
        const platform::InputState& in = m_window->input();
        if (in.mousePressed[0] || in.mousePressed[1]) e.hasKeys = m_ui.isHovering(all);
        const f32 ratio = std::exchange(m_ui.style().labelWidthRatio, 0.46f);
        const auto image = [&]() -> std::optional<std::string> { const auto p = m_window->openFileDialog(L"Image\0*.png;*.tga;*.bmp;*.jpg;*.jpeg\0All files\0*.*\0"); return p ? std::optional<std::string>(*p) : std::nullopt; };

        // ---- what the project has ----
        const f32 listW = 160.0f * s;
        m_ui.beginPanel("##sprites", { all.x, all.y, listW, all.h }, true, kDark);
        if (m_ui.button("New From Image...", { m_ui.availableWidth(), 0 })) if (const auto p = image()) createSprite(*p);
        m_ui.tooltip("PNG with transparency. It is copied to Content/Sprites, and a sheet for it is made.");
        for (const u64 id : std::vector<u64>(m_assets->sprites()))
        {
            const std::string path = m_assets->pathOf(id);
            if (path.contains("://")) continue;
            const auto f = e.files.find(id);
            if (m_ui.selectable(m_assets->nameOf(id) + (f != e.files.end() && f->second.text != f->second.saved ? " *" : "") + "##" + path, e.open == id)) openSprite(id);
            m_ui.tooltip(path);
        }
        m_ui.endPanel();

        SpriteEdit::File* file = e.now();
        const Rect rest{ all.x + listW + gap, all.y, all.w - listW - gap, all.h };
        if (!file)
        {
            m_ui.beginPanel("##noSprite", rest, false, 0);
            m_ui.textWrapped("A sheet is an image that is cut into frames of the same size. Frames in a row are an animation for a Sprite; as tiles they are painted into a Tile Map. Both are cut out along what is opaque and stand in the world like everything else: with light, shadows and collision.", st.textDim);
            m_ui.endPanel();
            m_ui.style().labelWidthRatio = ratio;
            return;
        }
        SpriteEdit::File& f = *file;
        SpriteSheet& d = f.doc;
        const content::SpriteAsset* asset = m_assets->sprite(e.open);
        const content::SpriteLook* look = asset ? asset->look.get() : nullptr;
        const i32 columns = look ? look->columns : 0, rows = look ? look->rows : 0, count = columns * rows;
        e.frame = std::clamp(e.frame, 0, (std::max)(count - 1, 0));
        Vec2 uvA, uvB;
        const bool shown = count > 0 && asset->sheet->frameWidth == d.frameWidth && asset->sheet->frameHeight == d.frameHeight && spritePicture(*asset, 0, uvA, uvB);  // the asset is as the document
        bool changed = false;
        if (!in.mouseDown[0] && !m_ui.anyItemActive()) f.kept = false;
        const auto apply = [&] { std::string error; f.error.clear(); if (!updateSpriteAsset(*m_assets, e.open, f.text, error) || !error.empty()) f.error = error; f.late = false; };
        if (f.late && !in.mouseDown[0]) apply();
        const auto step = [&](bool forward) {
            auto& from = forward ? f.redo : f.undo;
            if (from.empty()) return;
            (forward ? f.undo : f.redo).push_back(f.text);
            f.text = from.back();
            from.pop_back();
            std::string error;
            if (auto v = readSpriteSheet(f.text, error)) f.doc = std::move(*v);
            apply(); };

        // ---- the document ----
        const f32 sideW = 270.0f * s;
        m_ui.beginPanel("##spriteSide", { rest.x, rest.y, sideW, rest.h }, true, kDark);
        const f32 third = (m_ui.availableWidth() - 8) / 3.0f;
        if (m_ui.button("Save##sprite", { third, 0 })) saveSprites();
        m_ui.sameLine(4);
        if (m_ui.button("Undo##sprite", { third, 0 })) step(false);
        m_ui.sameLine(4);
        if (m_ui.button("Redo##sprite", { third, 0 })) step(true);
        if (!f.error.empty()) m_ui.textWrapped(f.error, kRed);
        if (m_ui.collapsingHeader("Image"))
        {
            const auto pick = [&](const char* label, std::string& path, bool can) {
                m_ui.propertyLabel(label);
                const std::string name = path.empty() ? std::string("none") : std::filesystem::path(path).filename().string();
                const f32 w = m_ui.availableWidth() - (can && !path.empty() ? 28 * s : 0);
                if (m_ui.button(name + "##" + label, { w, 0 })) if (const auto p = image()) if (const std::string q = importSpriteImage(*p); !q.empty()) { path = q; changed = true; }
                m_ui.tooltip(path);
                if (can && !path.empty()) { m_ui.sameLine(4); if (m_ui.button(std::string("x##") + label, { 24 * s, 0 })) { path.clear(); changed = true; } }
            };
            pick("Picture", d.image, false);
            pick("Normal Map", d.normals, true);
            pick("Glow", d.glow, true);
            changed |= m_ui.dragInt("Frame Width", d.frameWidth, 0.2f, 1, 4096);
            changed |= m_ui.dragInt("Frame Height", d.frameHeight, 0.2f, 1, 4096);
            changed |= m_ui.dragInt("Margin", d.margin, 0.1f, 0, 1024);
            changed |= m_ui.dragInt("Between Them", d.spacing, 0.1f, 0, 1024);
            changed |= m_ui.dragFloat("Pixels Per Metre", d.pixelsPerMetre, 0.25f, 0.5f, 8192.0f, "{:.1f}");
            changed |= m_ui.sliderFloat("Stands At, Across", d.pivotX, 0.0f, 1.0f, 2);
            changed |= m_ui.sliderFloat("Stands At, Up", d.pivotY, 0.0f, 1.0f, 2);
            changed |= m_ui.checkbox("Sharp Pixels", d.pixels);
            m_ui.tooltip("Pixel art: square pixels with clean edges at every size. Off: a smooth outline.");
            changed |= m_ui.checkbox("Takes Light", d.lit);
            m_ui.tooltip("Off: always the colours of the image.");
            changed |= m_ui.checkbox("Casts Shadows", d.castShadows);
            changed |= m_ui.sliderFloat("Opaque From", d.cutoff, 0.02f, 1.0f, 2);
            m_ui.textDim(std::format("{} x {} frames", columns, rows));
        }
        if (m_ui.collapsingHeader("Animations"))
        {
            for (i32 i = 0; i < static_cast<i32>(d.animations.size()); ++i)
            {
                SpriteAnimation& a = d.animations[static_cast<usize>(i)];
                m_ui.pushId(static_cast<u64>(i) + 1);
                if (m_ui.selectable(std::format("{}  ({})##a{}", a.name, a.frames.size(), i), e.animation == i)) { e.animation = e.animation == i ? -1 : i; e.time = 0.0f; }
                if (e.animation == i)
                {
                    changed |= m_ui.inputText("Name##anim", a.name);
                    changed |= m_ui.dragFloat("Frames / Second", a.speed, 0.05f, 0.05f, 240.0f, "{:.1f}");
                    changed |= m_ui.checkbox("Loops", a.loops);
                    const f32 half = (m_ui.availableWidth() - 4) * 0.5f;
                    if (m_ui.button("No Frames##anim", { half, 0 })) { a.frames.clear(); changed = true; }
                    m_ui.sameLine(4);
                    if (m_ui.button("Remove##anim", { half, 0 })) { d.animations.erase(d.animations.begin() + i); e.animation = -1; changed = true; m_ui.popId(); break; }
                    m_ui.textWrapped("Clicked frames are added to it, shift takes them from the last one on. A right click takes the last away.", st.textDim);
                }
                m_ui.popId();
            }
            if (m_ui.button("+ Animation", { m_ui.availableWidth(), 0 }))
            {
                static constexpr const char* kNames[] = { "Idle", "Walk", "Run", "Jump", "Fall", "Attack", "Animation" };
                std::string name;
                for (const char* n : kNames) if (name.empty() && !d.animation(n)) name = n;
                for (u32 i = 2; name.empty(); ++i) if (const std::string n = std::format("Animation {}", i); !d.animation(n)) name = n;
                d.animations.push_back({ name, {}, 10.0f, name != "Jump" && name != "Attack" });
                e.animation = static_cast<i32>(d.animations.size()) - 1;
                changed = true;
            }
            m_ui.tooltip("A Sprite that follows its character takes Idle, Walk, Run, Jump, Fall and Swim by these names.");
        }
        if (m_ui.collapsingHeader("Tile") && count > 0)
        {
            m_ui.textDim(std::format("Frame {}", e.frame));
            TileKind kind;
            kind.shape = TileShape::Nothing;
            if (const TileKind* k = d.tile(e.frame)) kind = *k;
            kind.frame = e.frame;
            i32 shape = static_cast<i32>(kind.shape);
            bool now = m_ui.combo("Solid", shape, kShapes);
            now |= m_ui.inputText("Ground", kind.material);
            m_ui.tooltip("The kind of ground for the sound of steps, as in physics materials: Stone, Wood, Grass");
            if (now)
            {
                kind.shape = static_cast<TileShape>(shape);
                std::erase_if(d.tiles, [&](const TileKind& t) { return t.frame == e.frame; });
                if (kind.shape != TileShape::Nothing || !kind.material.empty()) d.tiles.insert(std::ranges::upper_bound(d.tiles, e.frame, {}, &TileKind::frame), kind);
                changed = true;
            }
            for (usize i = 0; i < d.edges.size(); ++i)
            {
                m_ui.pushId(static_cast<u64>(i) + 1000);
                changed |= m_ui.inputText("Edges", d.edges[i].name);
                if (m_ui.button(std::format("Remove (from frame {})##edges", d.edges[i].first), { m_ui.availableWidth(), 0 })) { d.edges.erase(d.edges.begin() + static_cast<std::ptrdiff_t>(i)); changed = true; m_ui.popId(); break; }
                m_ui.popId();
            }
            if (e.frame % columns + 4 <= columns && e.frame / columns + 4 <= rows)
            {
                if (m_ui.button("Edges From Here", { m_ui.availableWidth(), 0 }))
                {
                    d.edges.push_back({ std::format("Ground {}", d.edges.size() + 1), e.frame });
                    for (i32 y = 0; y < 4; ++y) for (i32 x = 0; x < 4; ++x) if (const i32 n = e.frame + x + y * columns; !d.tile(n)) d.tiles.insert(std::ranges::upper_bound(d.tiles, n, {}, &TileKind::frame), { n, TileShape::Full, {} });
                    changed = true;
                }
                m_ui.tooltip("Sixteen frames, four by four, are one kind of ground. The one with these neighbours of the same kind is taken: across +1 above, +2 right; down +4 below, +8 left.");
            }
        }
        m_ui.endPanel();

        // ---- in the scene ----
        const f32 toolsW = 220.0f * s;
        const Rect tools{ rest.right() - toolsW, rest.y, toolsW, rest.h }, work{ rest.x + sideW + gap, rest.y, rest.w - sideW - toolsW - 2 * gap, rest.h };
        m_ui.beginPanel("##spriteTools", tools, true, kDark);
        if (const SpriteAnimation* a = e.animation >= 0 && e.animation < static_cast<i32>(d.animations.size()) ? &d.animations[static_cast<usize>(e.animation)] : nullptr; shown)
        {
            // It plays, or the chosen frame stands still.
            e.time += m_dt;
            i32 i = e.frame;
            if (a && !a->frames.empty())
            {
                const i32 n = static_cast<i32>(a->frames.size()), k = static_cast<i32>(e.time * a->speed);
                if (!a->loops && k > n + static_cast<i32>(a->speed)) e.time = 0.0f;  // again after a second
                i = a->frames[static_cast<usize>(a->loops ? k % n : (std::min)(k, n - 1))];
            }
            const f32 w = m_ui.availableWidth(), h = 110.0f * s, k = (std::min)(w / static_cast<f32>(d.frameWidth), h / static_cast<f32>(d.frameHeight));
            const Rect r = m_ui.allocate(w, h);
            m_ui.draw().rectFilled(r, rgba(48, 52, 60));
            Vec2 a0, a1;
            const u32 picture = spritePicture(*asset, std::clamp(i, 0, count - 1), a0, a1);
            m_ui.draw().image({ r.x + (w - k * static_cast<f32>(d.frameWidth)) * 0.5f, r.y + (h - k * static_cast<f32>(d.frameHeight)) * 0.5f, k * static_cast<f32>(d.frameWidth), k * static_cast<f32>(d.frameHeight) }, picture, a0, a1);
        }
        const EditorCamera& cam = m_viewports[0].camera;
        const DVec3 ahead = cam.position + DVec3(cam.forward() * 6.0f);
        const f32 half = (m_ui.availableWidth() - 4) * 0.5f;
        if (m_ui.button("Place Sprite", { half, 0 })) placeSprite(e.open, ahead, false);
        m_ui.sameLine(4);
        if (m_ui.button("Place Tile Map", { half, 0 })) { placeSprite(e.open, ahead, true); e.paint = true; }
        auto* map = m_scene.isValid(m_selected) ? m_scene.registry().tryGet<TileMapComponent>(m_selected) : nullptr;
        if (map && map->sheet.id == e.open)
        {
            m_ui.checkbox("Paint Tiles", e.paint);
            m_ui.tooltip("In the viewport: the frame that is chosen here. Shift takes tiles away, Ctrl fills a rectangle, Esc ends it.");
            m_ui.checkbox("Edges Follow", e.follow);
            m_ui.tooltip("A frame of a set of edges fits itself to its neighbours.");
            if (m_ui.button("Look At It From The Front", { m_ui.availableWidth(), 0 }))
            {
                const TileGrid g = TileGrid::decode(map->tiles);
                const Mat4& m = m_scene.transform(m_selected).world;
                const f32 t = tileSize(d), wide = static_cast<f32>((std::max)(g.width, 12)) * t, high = static_cast<f32>((std::max)(g.height, 8)) * t * static_cast<f32>(d.frameHeight) / static_cast<f32>(d.frameWidth);
                const Vec3 mid{ (static_cast<f32>(g.x0) + 0.5f * static_cast<f32>(g.width)) * t, (static_cast<f32>(g.y0) + 0.5f * static_cast<f32>(g.height)) * t * static_cast<f32>(d.frameHeight) / static_cast<f32>(d.frameWidth), 0.0f };
                EditorCamera& c = m_viewports[m_activeViewport].camera;
                const Vec3 out = -m.transformVector({ 0, 0, 1 }).normalized();
                const f32 aspect = m_viewportRect.h > 1.0f ? m_viewportRect.w / m_viewportRect.h : 1.6f;
                const f32 away = (std::max)(high * 0.6f, wide * 0.55f / aspect) / std::tan(c.fovDegrees * 0.5f * kDegToRad);
                c.position = m_scene.transform(m_selected).worldPosition + DVec3(m.transformVector(mid) + out * away);
                c.yaw = std::atan2(-out.x, -out.z);
                c.pitch = std::asin(std::clamp(-out.y, -1.0f, 1.0f));
            }
        }
        else { e.paint = false; m_ui.textWrapped("Choose a Tile Map with this sheet in the scene to paint it.", st.textDim); }
        m_ui.endPanel();

        // ---- the picture ----
        m_ui.beginPanel("##spritePicture", work, false, rgba(48, 52, 60));
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(work);
        const f32 fw = static_cast<f32>(d.frameWidth) * e.zoom, fh = static_cast<f32>(d.frameHeight) * e.zoom, line = 1.0f;
        const Vec2 origin{ work.x + 8 * s - e.scroll.x, work.y + 8 * s - e.scroll.y };
        const bool over = m_ui.isHovering(work);
        if (over && in.wheel != 0.0f)
        {
            const f32 z = std::clamp(e.zoom * std::pow(1.2f, in.wheel), 0.1f, 32.0f), k = z / e.zoom;
            e.scroll = { (in.mouseX - origin.x) * k - (in.mouseX - work.x - 8 * s), (in.mouseY - origin.y) * k - (in.mouseY - work.y - 8 * s) };
            e.zoom = z;
        }
        if (over && (in.mouseDown[2] || (in.mouseDown[1] && e.animation < 0))) { e.scroll.x -= in.rawDeltaX; e.scroll.y -= in.rawDeltaY; }
        if (shown)
        {
            const SpriteAnimation* a = e.animation >= 0 && e.animation < static_cast<i32>(d.animations.size()) ? &d.animations[static_cast<usize>(e.animation)] : nullptr;
            i32 hit = -1;
            for (i32 i = 0; i < count; ++i)
            {
                const Rect r{ origin.x + static_cast<f32>(i % columns) * (fw + line), origin.y + static_cast<f32>(i / columns) * (fh + line), fw, fh };
                if (!r.intersect(work).w || !r.intersect(work).h) continue;
                m_ui.mark(std::format("frame {}", i), r);
                Vec2 a0, a1;
                const u32 picture = spritePicture(*asset, i, a0, a1);
                dl.rectFilled(r, rgba(58, 62, 72));
                dl.image(r, picture, a0, a1);
                if (const TileKind* k = d.tile(i); k && !a)
                {
                    const Vec2 p{ r.x, r.y }, q{ r.right(), r.y }, u{ r.right(), r.bottom() }, v{ r.x, r.bottom() };
                    if (k->shape == TileShape::Full) dl.rect(r.shrink(1), kSolid, 2 * s);
                    if (k->shape == TileShape::SlopeUp) dl.triangle(q, u, v, kSolid);
                    if (k->shape == TileShape::SlopeDown) dl.triangle(p, u, v, kSolid);
                    if (k->shape == TileShape::LowerHalf) dl.rectFilled({ r.x, r.y + r.h * 0.5f, r.w, r.h * 0.5f }, kSolid);
                    if (k->shape == TileShape::Platform) dl.rectFilled({ r.x, r.y, r.w, 3 * s }, kSolid);
                }
                if (a) for (usize k = 0; k < a->frames.size(); ++k) if (a->frames[k] == i) { dl.rect(r, st.accent, 1.5f * s); m_ui.drawText(dl, { r.x + 3, r.y + 1 }, std::format("{}", k + 1), st.accent, r.right()); break; }
                if (i == e.frame) dl.rect(r, rgba(255, 255, 255), 1.5f * s);
                if (over && r.contains(in.mouseX, in.mouseY)) hit = i;
            }
            for (const TileEdges& g : d.edges)
                if (e.animation < 0) dl.rect({ origin.x + static_cast<f32>(g.first % columns) * (fw + line) - 1, origin.y + static_cast<f32>(g.first / columns) * (fh + line) - 1, 4 * (fw + line) + 1, 4 * (fh + line) + 1 }, rgba(140, 230, 120), 1.5f * s);
            if (hit >= 0 && in.mousePressed[0])
            {
                const i32 was = e.frame;
                e.frame = hit;
                if (a)
                {
                    std::vector<i32>& to = d.animations[static_cast<usize>(e.animation)].frames;
                    if (in.shift && !to.empty()) for (i32 i = to.back(); i != hit;) { i += hit > i ? 1 : -1; to.push_back(i); }
                    else to.push_back(hit);
                    changed = true;
                }
                else if (was != hit && map && map->sheet.id == e.open) e.paint = true;
            }
            if (over && a && in.mousePressed[1] && !a->frames.empty()) { d.animations[static_cast<usize>(e.animation)].frames.pop_back(); changed = true; }
        }
        else if (f.error.empty() && !f.late) m_ui.textDim(d.image.empty() ? "It has no picture." : "The picture has no frame of this size.");
        dl.popClip();
        m_ui.endPanel();
        m_ui.style().labelWidthRatio = ratio;

        if (changed)
        {
            if (!std::exchange(f.kept, true)) { f.undo.push_back(f.text); if (f.undo.size() > 200) f.undo.erase(f.undo.begin()); f.redo.clear(); }
            f.text = writeSpriteSheet(d);
            if (in.mouseDown[0]) f.late = true; else apply();  // the image is cut again: not in every frame of a drag
        }
        if (!e.hasKeys || m_ui.wantsKeyboard() || m_flying) return;
        if (in.ctrl && in.pressed('S')) saveSprites();
        else if (in.ctrl && in.pressed('Z')) step(in.shift);
        else if (in.ctrl && in.pressed('Y')) step(true);
    }

    // Tiles under the mouse, on the plane of the chosen map. True: the mouse is the brush's.
    bool EditorApp::paintTilesInView(u32 idx, bool hovered)
    {
        SpriteEdit* e = m_spriteEdit.get();
        if (!e || !e->paint || m_bottomTab != kSpriteTab || m_playing) return false;
        const platform::InputState& in = m_window->input();
        if (!m_ui.wantsKeyboard() && in.pressed(VK_ESCAPE)) { e->paint = false; return false; }
        auto* map = m_scene.isValid(m_selected) ? m_scene.registry().tryGet<TileMapComponent>(m_selected) : nullptr;
        const content::SpriteAsset* a = map ? m_assets->sprite(map->sheet.id) : nullptr;
        if (!a || !a->sheet || !a->look || a->look->columns <= 0 || map->sheet.id != e->open) return false;
        const SpriteSheet& s = *a->sheet;
        const TransformComponent& tr = m_scene.transform(m_selected);
        const f32 w = tileSize(s), h = static_cast<f32>(s.frameHeight) / s.pixelsPerMetre;
        if (!in.mouseDown[0] && !e->box) e->stroke = false;
        Vec3 from{}, way{};
        if (!hovered || m_flying || !screenRay(idx, in.mouseX, in.mouseY, from, way)) { if (!in.mouseDown[0]) e->box = e->stroke = false; return hovered || e->stroke; }
        const Mat4 turn = tr.world.withTranslation({}), back = turn.inverse();
        const Vec3 o = back.transformVector((DVec3(from) - tr.worldPosition).toFloat()), r = back.transformVector(way);
        if (std::abs(r.z) < 1e-5f || -o.z / r.z < 0.0f) return true;
        const Vec3 p = o + r * (-o.z / r.z);
        const i32 x = static_cast<i32>(std::floor(p.x / w)), y = static_cast<i32>(std::floor(p.y / h));
        const Vec3 root = tr.worldPosition.toFloat();
        const auto frame = [&](i32 x0, i32 y0, i32 x1, i32 y1, u32 color) {
            const auto at = [&](i32 cx, i32 cy) { return root + turn.transformVector({ static_cast<f32>(cx) * w, static_cast<f32>(cy) * h, -0.01f }); };
            const Vec3 q[4]{ at(x0, y0), at(x1 + 1, y0), at(x1 + 1, y1 + 1), at(x0, y1 + 1) };
            for (u32 i = 0; i < 4; ++i) m_brushOverlay.line(q[i], q[(i + 1) % 4], color);
        };
        const u32 color = in.shift ? rgba(255, 110, 90) : rgba(130, 235, 130);
        // The set of edges the chosen frame belongs to.
        i32 edges = -1;
        const i32 columns = a->look->columns;
        if (e->follow) for (usize i = 0; i < s.edges.size() && edges < 0; ++i)
        {
            const i32 dx = e->frame % columns - s.edges[i].first % columns, dy = e->frame / columns - s.edges[i].first / columns;
            if (dx >= 0 && dy >= 0 && dx < 4 && dy < 4) edges = static_cast<i32>(i);
        }
        const auto put = [&](TileGrid& g, i32 cx, i32 cy) { paintTile(g, s, columns, cx, cy, in.shift ? u16{ 0 } : static_cast<u16>(e->frame + 1), edges); };
        const auto store = [&](TileGrid& g) { g.trim(); std::string text = g.encode(); if (text != map->tiles) { map->tiles = std::move(text); m_dirty = true; m_scene.touch(); } };
        if (in.mousePressed[0] && !in.alt)
        {
            beginEdit(in.shift ? "Erase Tiles" : "Paint Tiles");
            e->stroke = true;
            e->box = in.ctrl;
            e->lastX = x; e->lastY = y;
        }
        if (!e->stroke) { frame(x, y, x, y, color); return true; }
        if (e->box)
        {
            const i32 x0 = (std::min)(x, e->lastX), x1 = (std::max)(x, e->lastX), y0 = (std::min)(y, e->lastY), y1 = (std::max)(y, e->lastY);
            frame(x0, y0, x1, y1, color);
            if (in.mouseDown[0]) return true;
            if ((x1 - x0 + 1) * (y1 - y0 + 1) <= 250000)
            {
                TileGrid g = TileGrid::decode(map->tiles);
                for (i32 cy = y0; cy <= y1; ++cy) for (i32 cx = x0; cx <= x1; ++cx) put(g, cx, cy);
                store(g);
            }
            e->box = e->stroke = false;
            return true;
        }
        frame(x, y, x, y, color);
        if (!in.mousePressed[0] && x == e->lastX && y == e->lastY) return true;
        // Every tile on the way from the last one: a fast hand leaves no holes.
        TileGrid g = TileGrid::decode(map->tiles);
        const i32 n = (std::max)({ std::abs(x - e->lastX), std::abs(y - e->lastY), 1 });
        for (i32 i = 0; i <= n; ++i) put(g, e->lastX + static_cast<i32>(std::lround(static_cast<f32>((x - e->lastX) * i) / static_cast<f32>(n))), e->lastY + static_cast<i32>(std::lround(static_cast<f32>((y - e->lastY) * i) / static_cast<f32>(n))));
        e->lastX = x; e->lastY = y;
        store(g);
        return true;
    }

    // ---- samples ----------------------------------------------------------------------------------------------------------
    // Small pictures made by arithmetic and three small levels, only to try the tools and the kinds of view with.
    namespace
    {
        struct Canvas
        {
            u32 w, h;
            std::vector<u8> px;
            Canvas(u32 width, u32 height) : w(width), h(height), px(static_cast<usize>(width) * height * 4, 0) {}
            void set(i32 x, i32 y, u32 c) { if (x >= 0 && y >= 0 && x < static_cast<i32>(w) && y < static_cast<i32>(h)) std::memcpy(&px[(static_cast<usize>(y) * w + static_cast<usize>(x)) * 4], &c, 4); }
            [[nodiscard]] u32 get(i32 x, i32 y) const { u32 c = 0; if (x >= 0 && y >= 0 && x < static_cast<i32>(w) && y < static_cast<i32>(h)) std::memcpy(&c, &px[(static_cast<usize>(y) * w + static_cast<usize>(x)) * 4], 4); return c; }
        };
        u32 shade(u32 c, f32 k) { const auto q = [&](u32 i) { return static_cast<u32>(std::clamp(static_cast<f32>((c >> i) & 255u) * k, 0.0f, 255.0f)); }; return rgba(q(0), q(8), q(16)); }

        Canvas drawRunner()
        {
            constexpr i32 W = 24, H = 28;
            Canvas c(W * 8, H * 3);
            const u32 skin = rgba(238, 190, 150), hair = rgba(96, 58, 40), coat = rgba(48, 104, 180), scarf = rgba(228, 96, 48), leg = rgba(62, 60, 78), boot = rgba(120, 76, 46), dark = rgba(26, 24, 34);
            const auto pose = [&](i32 cell, Vec2 footA, Vec2 footB, Vec2 handA, Vec2 handB, f32 up, f32 tail) {
                Canvas f(W, H);
                const auto disc = [&](f32 x, f32 y, f32 r, u32 col) { for (i32 j = 0; j < H; ++j) for (i32 i = 0; i < W; ++i) { const f32 dx = static_cast<f32>(i) + 0.5f - x, dy = static_cast<f32>(j) + 0.5f - y; if (dx * dx + dy * dy <= r * r) f.set(i, j, dy < -r * 0.35f ? shade(col, 1.12f) : dy > r * 0.4f ? shade(col, 0.82f) : col); } };
                const auto limb = [&](Vec2 a, Vec2 b, f32 r, u32 col) { for (i32 k = 0; k <= 16; ++k) { const f32 t = static_cast<f32>(k) / 16.0f; disc(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, r, col); } };
                const Vec2 hip{ 12.0f, 18.5f - up }, neck{ 12.5f, 11.0f - up };
                const auto legOf = [&](Vec2 foot, f32 k) { const Vec2 knee{ (hip.x + foot.x) * 0.5f + 1.2f, (hip.y + foot.y) * 0.5f }; limb(hip, knee, 1.7f, shade(leg, k)); limb(knee, foot, 1.5f, shade(leg, k)); limb(foot, { foot.x + 1.8f, foot.y }, 1.3f, shade(boot, k)); };
                limb({ neck.x - 1, neck.y + 2 }, handB, 1.3f, shade(coat, 0.7f));
                legOf(footB, 0.72f);
                legOf(footA, 1.0f);
                limb({ hip.x, hip.y - 0.5f }, { neck.x, neck.y + 2.0f }, 3.4f, coat);
                limb({ neck.x - 2, neck.y + 0.5f }, { neck.x - 7.0f, neck.y + 1.0f + tail }, 1.3f, scarf);
                limb({ neck.x - 2, neck.y + 0.3f }, { neck.x + 2, neck.y + 0.3f }, 1.6f, scarf);
                disc(neck.x + 0.5f, neck.y - 5.0f, 4.6f, skin);
                for (i32 j = 0; j < H; ++j) for (i32 i = 0; i < W; ++i) { const f32 dx = static_cast<f32>(i) + 0.5f - neck.x - 0.2f, dy = static_cast<f32>(j) + 0.5f - neck.y + 5.6f; if (dx * dx + dy * dy <= 26.0f && (dy < -1.2f || dx < -2.0f)) f.set(i, j, dy < -3.0f ? shade(hair, 1.25f) : hair); }
                f.set(static_cast<i32>(neck.x + 3), static_cast<i32>(neck.y - 5), dark);
                f.set(static_cast<i32>(neck.x + 3), static_cast<i32>(neck.y - 4), dark);
                limb({ neck.x + 0.5f, neck.y + 2 }, handA, 1.3f, shade(coat, 1.15f));
                disc(handA.x, handA.y, 1.4f, skin);
                for (i32 j = 0; j < H; ++j)
                    for (i32 i = 0; i < W; ++i)
                    {
                        u32 p = f.get(i, j);
                        if (!(p >> 24) && ((f.get(i - 1, j) >> 24) || (f.get(i + 1, j) >> 24) || (f.get(i, j - 1) >> 24) || (f.get(i, j + 1) >> 24))) p = dark;
                        c.set(cell % 8 * W + i, cell / 8 * H + j, p);
                    }
            };
            pose(0, { 12, 26 }, { 9, 26 }, { 14, 18 }, { 9, 18 }, 0.0f, 2.0f);
            pose(1, { 12, 26 }, { 9, 26 }, { 14, 17.5f }, { 9, 17.5f }, -0.6f, 2.6f);
            pose(2, { 15, 22 }, { 8, 25 }, { 17, 8 }, { 7, 12 }, 1.0f, 3.5f);
            pose(3, { 14, 25 }, { 7, 22 }, { 18, 11 }, { 5, 10 }, 1.0f, -3.0f);
            for (i32 i = 0; i < 8; ++i)
            {
                const f32 a = static_cast<f32>(i) / 8.0f * kTwoPi;
                const auto foot = [&](f32 p) { return Vec2{ 11.5f + 5.0f * std::cos(p), 26.0f - (std::max)(0.0f, -std::sin(p)) * 4.0f }; };
                pose(8 + i, foot(a), foot(a + kPi), { 12.5f - 4.5f * std::cos(a), 17.0f - std::abs(std::cos(a)) }, { 12.0f + 4.5f * std::cos(a), 17.0f - std::abs(std::cos(a)) }, 0.5f + 0.5f * std::sin(2 * a), std::sin(2 * a) * 1.2f);
            }
            for (i32 i = 0; i < 4; ++i) pose(16 + i, { 12, 26 }, { 9, 26 }, { 16.0f + 2.0f * std::sin(static_cast<f32>(i) * kPi * 0.5f), 5.5f }, { 9, 18 }, 0.0f, 2.0f);
            return c;
        }

        Canvas drawTiles()
        {
            constexpr i32 T = 16;
            Canvas c(T * 8, T * 4);
            u32 seed = 11;
            const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return static_cast<f32>(seed >> 16) / 65536.0f; };
            const u32 earth = rgba(118, 78, 52), grass = rgba(96, 164, 62), stone = rgba(128, 132, 142), wood = rgba(170, 118, 66);
            const auto at = [&](i32 cell, i32 x, i32 y, u32 col) { c.set(cell % 8 * T + x, cell / 8 * T + y, col); };
            const auto soil = [&] { const f32 r = rnd(); return shade(earth, r < 0.08f ? 1.3f : r < 0.2f ? 0.78f : 0.95f + 0.1f * r); };
            for (i32 mask = 0; mask < 16; ++mask)
                for (i32 y = 0; y < T; ++y)
                    for (i32 x = 0; x < T; ++x)
                    {
                        u32 p = soil();
                        if (!(mask & 8) && x < 2) p = shade(earth, x ? 0.75f : 0.5f);
                        if (!(mask & 2) && x > T - 3) p = shade(earth, x < T - 1 ? 0.75f : 0.5f);
                        if (!(mask & 4) && y > T - 3) p = shade(earth, y < T - 1 ? 0.7f : 0.45f);
                        if (!(mask & 1)) { const i32 deep = 4 + (x * 7 + 3) % 5 / 2; if (y < deep) p = shade(grass, y == 0 ? 1.35f : y == deep - 1 ? 0.6f : 0.9f + 0.2f * rnd()); }
                        at(mask % 4 + mask / 4 * 8, x, y, p);
                    }
            for (i32 y = 0; y < T; ++y)
                for (i32 x = 0; x < T; ++x)
                {
                    if (y < 5) at(4, x, y, shade(wood, y == 0 ? 1.25f : y == 4 ? 0.55f : x % 8 == 7 ? 0.6f : 0.95f + 0.08f * rnd()));
                    if ((x == 2 || x == 13) && y >= 5 && y < 9) at(4, x, y, shade(wood, 0.6f));
                    for (const bool up : { true, false })
                    {
                        const i32 top = up ? T - 1 - x : x;
                        if (y >= top) at(up ? 5 : 6, x, y, y - top < 4 ? shade(grass, y == top ? 1.35f : y - top == 3 ? 0.6f : 1.0f) : soil());
                    }
                    if (y >= 8) at(7, x, y, shade(stone, y == 8 ? 1.25f : y == 15 || x % 8 == 7 ? 0.65f : 0.95f + 0.08f * rnd()));
                    const i32 row = y / 4, off = (x + (row % 2) * 4) % 8;
                    const u32 brick = shade(stone, y % 4 == 3 || off == 7 ? 0.32f : 0.5f + 0.06f * rnd());
                    at(12, x, y, brick);
                    const bool pane = x > 3 && x < 12 && y > 2 && y < 13;
                    at(13, x, y, pane ? (x == 7 || y == 7 ? shade(wood, 0.5f) : rgba(74, 96, 140)) : brick);
                    const bool rim = x == 0 || y == 0 || x == 15 || y == 15;
                    at(20, x, y, shade(wood, rim ? 0.5f : x == y || x == 15 - y ? 0.7f : x < 2 || y < 2 || x > 13 || y > 13 ? 1.15f : 0.92f + 0.1f * rnd()));
                    if (y >= 15 - (x * 5 + 2) % 7 && x % 3 != 1) at(21, x, y, shade(grass, 0.7f + 0.5f * static_cast<f32>(15 - y) / 7.0f));
                }
            return c;
        }
    }

    bool makeExampleSprites(const std::string& root)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path base(root);
        for (const char* f : { "Content/Sprites/Examples", "Content/Classes/Examples", "Content/Scenes" }) fs::create_directories(base / f, ec);
        const Canvas runner = drawRunner(), tiles = drawTiles();
        bool ok = writeImagePngWic((base / "Content/Sprites/Examples/Runner.png").string(), runner.px.data(), runner.w, runner.h, runner.w * 4);
        ok = writeImagePngWic((base / "Content/Sprites/Examples/Tiles.png").string(), tiles.px.data(), tiles.w, tiles.h, tiles.w * 4) && ok;
        const auto put = [&](const char* file, const std::string& text) { std::ofstream f(base / file, std::ios::binary); f << text; ok = ok && f.good(); };

        SpriteSheet r;
        r.image = "Content/Sprites/Examples/Runner.png";
        r.frameWidth = 24; r.frameHeight = 28; r.pixelsPerMetre = 16.0f; r.pivotY = 1.0f / 28.0f;
        r.animations = { { "Idle", { 0, 1 }, 1.6f, true }, { "Walk", { 8, 9, 10, 11, 12, 13, 14, 15 }, 13.0f, true }, { "Run", { 8, 9, 10, 11, 12, 13, 14, 15 }, 19.0f, true }, { "Jump", { 2 }, 10.0f, false }, { "Fall", { 3 }, 10.0f, true }, { "Wave", { 16, 17, 18, 19, 16, 17, 18, 19 }, 9.0f, false } };
        put("Content/Sprites/Examples/Runner.achsprite", writeSpriteSheet(r));
        SpriteSheet t;
        t.image = "Content/Sprites/Examples/Tiles.png";
        t.frameWidth = t.frameHeight = 16; t.pixelsPerMetre = 16.0f;
        t.edges = { { "Ground", 0 } };
        for (i32 y = 0; y < 4; ++y) for (i32 x = 0; x < 4; ++x) t.tiles.push_back({ x + y * 8, TileShape::Full, "Grass" });
        t.tiles.push_back({ 4, TileShape::Platform, "Wood" });
        t.tiles.push_back({ 5, TileShape::SlopeUp, "Grass" });
        t.tiles.push_back({ 6, TileShape::SlopeDown, "Grass" });
        t.tiles.push_back({ 7, TileShape::LowerHalf, "Stone" });
        t.tiles.push_back({ 20, TileShape::Full, "Wood" });
        std::ranges::sort(t.tiles, {}, &TileKind::frame);
        put("Content/Sprites/Examples/Tiles.achsprite", writeSpriteSheet(t));

        put("Content/Classes/Examples/SideRunner.achscript", R"(// A figure of a game seen from the side: comes back when it falls out of the level, waves when it attacks.
property fallDepth : Float = 8 (min 1, max 1000, label "Fall Depth")
var home = vec3(0)

on start() { home = worldPos() }
on update(dt) {
    if (keyPressed("Attack")) { playSprite("Wave", true) }
    if (worldPos().y < home.y - fallDepth) { teleport(home) }
}
)");
        put("Content/Classes/Examples/SideRunner.achclass", R"({
  "children" : [
    {
      "components" : { "Sprite" : { "byMotion" : true, "sheet" : "Content/Sprites/Examples/Runner.achsprite" }, "Transform" : { "position" : [ 0, 0, -0.05 ] } },
      "id" : "Picture",
      "name" : "Picture"
    }
  ],
  "components" : {
    "CameraRig" : { "collides" : false, "flat" : true, "flatHeight" : 11, "freeHeight" : 2, "freeWidth" : 1.5, "height" : 1.6, "kind" : 3, "lag" : 0.12, "lookAhead" : 2, "pitchDegrees" : 0 },
    "CharacterController" : { "acceleration" : 18, "enablePlayerInput" : true, "gravity" : -26, "height" : 1.6, "jumpSpeed" : 11.5, "moveSpeed" : 5.5, "plane" : 1, "radius" : 0.32, "sprintMultiplier" : 1.5 }
  },
  "format" : "AcheronClass",
  "name" : "SideRunner",
  "parent" : "Content/Classes/Library/Character.achclass",
  "settings" : { "logic" : "Content/Classes/Examples/SideRunner.achscript" },
  "version" : 1
}
)");
        put("Content/Classes/Examples/Walker.achclass", R"({
  "components" : {
    "CameraRig" : { "distance" : 4.5, "height" : 1.5, "kind" : 0 },
    "CharacterController" : { "enablePlayerInput" : true, "turnSpeedDegrees" : 720 },
    "MeshRenderer" : { "material" : "builtin://material/Blue Plastic", "mesh" : "builtin://mesh/mannequin" },
    "SkinnedMesh" : { "skeleton" : "builtin://skeleton/mannequin" }
  },
  "format" : "AcheronClass",
  "name" : "Walker",
  "parent" : "Content/Classes/Library/Character.achclass",
  "version" : 1
}
)");

        // ---- levels ----
        u32 number = 0xe700;
        const auto entity = [&](const std::string& name, const std::string& components, const std::string& head = {}) {
            return std::format("  {{ {}\"children\" : [], \"name\" : \"{}\", \"uuid\" : \"{:016x}\", \"components\" : {{ {} }} }}", head, name, number++, components); };
        const auto of = [](const char* path) { return std::format("\"class\" : \"{}\", ", path); };
        const auto place = [](f32 x, f32 y, f32 z, const std::string& more = {}) { return std::format("\"Transform\" : {{ \"position\" : [ {}, {}, {} ]{} }}", x, y, z, more); };
        const auto light = [&](const char* sun) { return entity("Sun", std::format("\"Light\" : {{ \"intensity\" : 5, \"type\" : 0 }}, \"Transform\" : {{ \"rotation\" : [ {} ] }}", sun)) + ",\n" + entity("Environment", "\"Environment\" : {}, \"Transform\" : {}"); };
        const auto level = [&](const char* file, const std::vector<std::string>& all) {
            std::string s = "{\n \"entities\" : [\n";
            for (usize i = 0; i < all.size(); ++i) s += all[i] + (i + 1 < all.size() ? ",\n" : "\n");
            put(file, s + " ],\n \"format\" : \"AcheronScene\",\n \"version\" : 1\n}\n"); };
        const auto block = [&](const char* name, const char* material, const Vec3& at, const Vec3& size, const std::string& more = {}) {
            return entity(name, std::format("\"Collider\" : {{}}, \"MeshRenderer\" : {{ \"material\" : \"builtin://material/{}\", \"mesh\" : \"builtin://mesh/cube\" }}, {}{}", material, place(at.x, at.y, at.z, std::format(", \"scale\" : [ {}, {}, {} ]", size.x, size.y, size.z)), more)); };

        {
            TileGrid ground, wall;
            const auto fill = [&](i32 x0, i32 x1, i32 y0, i32 y1) { for (i32 y = y0; y <= y1; ++y) for (i32 x = x0; x <= x1; ++x) paintTile(ground, t, 8, x, y, 1, 0); };
            const auto one = [&](i32 x, i32 y, i32 frame) { paintTile(ground, t, 8, x, y, static_cast<u16>(frame + 1), -1); };
            fill(-14, 11, -4, -1);
            fill(-14, -13, 0, 6);
            fill(5, 11, 0, 1);
            one(3, 0, 5); one(4, 0, 27); one(4, 1, 5);
            fill(15, 34, -4, -1);
            fill(33, 34, 0, 6);
            for (const i32 x : { -8, -7, -6 }) one(x, 2, 4);
            for (const i32 x : { -4, -3, -2 }) one(x, 4, 4);
            for (const i32 x : { 12, 13, 14 }) one(x, 1, 4);
            for (const i32 x : { 23, 24, 25, 26 }) one(x, 2, 4);
            for (const i32 x : { 24, 25 }) one(x, 4, 4);
            one(18, 0, 7); one(19, 0, 20); one(20, 0, 20); one(20, 1, 20); one(21, 0, 7);
            for (const i32 x : { -10, -5, 1, 28, 30 }) one(x, 0, 21);
            for (i32 y = 0; y <= 6; ++y) for (i32 x = 15; x <= 32; ++x) if (y < 5 + (x / 3) % 2) wall.set(x, y, static_cast<u16>((x % 5 == 2 && (y == 3)) ? 14 : 13));
            const auto map = [&](const char* name, const TileGrid& g, f32 z, bool solid) { return entity(name, std::format("\"TileMap\" : {{ \"sheet\" : \"Content/Sprites/Examples/Tiles.achsprite\", \"solid\" : {}, \"tiles\" : \"{}\" }}, {}", solid ? "true" : "false", g.encode(), place(0, 0, z))); };
            std::vector<std::string> all{ map("Ground", ground, 0, true), map("Wall", wall, 1.0f, false) };
            all.push_back(entity("Runner", place(-10, 0.02f, 0), of("Content/Classes/Examples/SideRunner.achclass")));
            for (i32 i = 0; i < 3; ++i)
                all.push_back(block(std::format("Crate {}", i + 1).c_str(), "Gold", { 8.0f + static_cast<f32>(i) * 0.1f, 2.5f + 1.05f * static_cast<f32>(i), 0 }, { 0.9f, 0.9f, 0.9f }, ", \"RigidBody\" : { \"mass\" : 12, \"plane\" : 1 }"));
            all.push_back(entity("Lamp", "\"Light\" : { \"castShadows\" : true, \"color\" : [ 1, 0.72, 0.4 ], \"intensity\" : 60, \"range\" : 9, \"type\" : 1 }, " + place(24.5f, 3.4f, -0.9f)));
            all.push_back(light("0.36, -0.28, 0.12, 0.88"));
            level("Content/Scenes/SideView.achscene", all);
        }
        const auto yard = [&] {
            std::vector<std::string> all{ block("Floor", "Rough Stone", { 0, -0.5f, 0 }, { 60, 1, 60 }) };
            const Vec3 at[] = { { 6, 1, 4 }, { -7, 1.5f, 8 }, { 2, 0.5f, 11 }, { -4, 1, -6 }, { 10, 2, -5 }, { -12, 1, 0 }, { 14, 1, 9 } }, size[] = { { 2, 2, 6 }, { 5, 3, 2 }, { 3, 1, 3 }, { 2, 2, 2 }, { 3, 4, 3 }, { 2, 2, 8 }, { 4, 2, 2 } };
            for (usize i = 0; i < std::size(at); ++i) all.push_back(block(std::format("Block {}", i + 1).c_str(), i % 2 ? "Rough Stone" : "Red Plastic", at[i], size[i]));
            return all; };
        {
            std::vector<std::string> all = yard();
            all.push_back(entity("Walker", "\"CameraRig\" : { \"distance\" : 14, \"kind\" : 2, \"lag\" : 0.15, \"pitchDegrees\" : -58 }, " + place(0, 0.02f, 0), of("Content/Classes/Examples/Walker.achclass")));
            all.push_back(light("0.33, -0.35, 0.13, 0.865"));
            level("Content/Scenes/TopDown.achscene", all);
        }
        {
            std::vector<std::string> all = yard();
            all.push_back(entity("Walker 1", place(0, 0.02f, 0), of("Content/Classes/Examples/Walker.achclass")));
            all.push_back(entity("Walker 2", "\"CharacterController\" : { \"player\" : 1 }, \"MeshRenderer\" : { \"material\" : \"builtin://material/Gold\" }, " + place(3, 0.02f, -2), of("Content/Classes/Examples/Walker.achclass")));
            all.push_back(light("0.33, -0.35, 0.13, 0.865"));
            level("Content/Scenes/TwoPlayers.achscene", all);
        }
        ACH_LOG_INFO("Studio", "Example sprites: {}", ok ? "written" : "FAILED");
        return ok;
    }
}
