#pragma once
// 2D in the world (T25.7): sprites, flipbooks and tile maps. An image is cut along what is opaque in it and becomes ordinary geometry, so light,
// shadows, culling and rays work on it as on everything else. Docs/Gameplay/Phase25.md, section T25.7.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::world
{
    inline constexpr std::string_view kSpriteExtension = ".achsprite";

    struct SpriteAnimation
    {
        std::string name;
        std::vector<i32> frames;
        f32 speed{ 10.0f };     // frames per second
        bool loops{ true };
    };

    // What of a tile is solid.
    enum class TileShape : i32 { Nothing = 0, Full = 1, SlopeUp = 2, SlopeDown = 3, LowerHalf = 4, Platform = 5 };  // up: rises to the right; platform: only from above

    struct TileKind { i32 frame{ 0 }; TileShape shape{ TileShape::Full }; std::string material; };  // material: "Stone", for the sound of steps

    // Sixteen frames, four by four, chosen by the neighbours: 1 above, 2 right, 4 below, 8 left. `first` is the one without any.
    struct TileEdges { std::string name; i32 first{ 0 }; };

    struct SpriteSheet
    {
        std::string image, normals, glow;       // files of the project
        i32 frameWidth{ 32 }, frameHeight{ 32 }, margin{ 0 }, spacing{ 0 };  // pixels
        f32 pixelsPerMetre{ 32.0f };
        f32 pivotX{ 0.5f }, pivotY{ 0.0f };     // the point that stands on the entity; from the lower left corner
        bool pixels{ true };                    // pixel art: square, sharp pixels; off: a smooth outline
        bool lit{ true };                       // off: the colours of the image, whatever light there is
        bool castShadows{ true };
        f32 cutoff{ 0.5f };                     // what is less opaque is not there
        std::vector<SpriteAnimation> animations;
        std::vector<TileKind> tiles;
        std::vector<TileEdges> edges;

        [[nodiscard]] const SpriteAnimation* animation(std::string_view name) const;
        [[nodiscard]] const TileKind* tile(i32 frame) const;
        [[nodiscard]] i32 columns(u32 imageWidth) const;
        [[nodiscard]] i32 rows(u32 imageHeight) const;
    };
    [[nodiscard]] std::string writeSpriteSheet(const SpriteSheet& sheet);
    [[nodiscard]] std::optional<SpriteSheet> readSpriteSheet(const std::string& text, std::string& error);
    // Replaces what an asset holds; false: it stays as it was. `files`: the images, when they are not on the disk (a package).
    bool updateSpriteAsset(content::AssetDatabase& assets, u64 id, const std::string& json, std::string& error, const std::vector<std::vector<u8>>* files = nullptr);
    u64 loadSpriteFile(content::AssetDatabase& assets, const std::string& path);  // 0: there is none
    u32 scanSprites(content::AssetDatabase& assets);                              // Content/Sprites
    [[nodiscard]] std::vector<u8> spriteFile(const content::AssetDatabase& assets, const std::string& path);

    // ---- outlines ----
    struct FlatMesh { std::vector<Vec2> points; std::vector<u32> indices; };  // y goes down, triangles clockwise as seen
    struct FlatImage { const u8* rgba{ nullptr }; u32 width{ 0 }, height{ 0 }; };
    // Polygons with holes into triangles; corners are numbers of `points`. The outside turns so that its area is above 0 (T25.9: for cuts through solids).
    // Every corner is used, if need be by a triangle without area: neighbours that share the outline stay without gaps.
    void triangulatePolygon(std::span<const Vec2> points, std::vector<u32> outside, std::vector<std::vector<u32>> holes, std::vector<u32>& triangles);
    [[nodiscard]] FlatMesh cutOut(const FlatImage& image, u32 x, u32 y, u32 width, u32 height, f32 cutoff, bool pixels);  // in pixels, from the corner of the part

    // ---- tile maps ----
    // The tiles of a TileMapComponent: 0 = none, else the frame + 1. y goes up.
    struct TileGrid
    {
        i32 x0{ 0 }, y0{ 0 }, width{ 0 }, height{ 0 };
        std::vector<u16> cells;
        [[nodiscard]] u16 get(i32 x, i32 y) const { return x < x0 || y < y0 || x >= x0 + width || y >= y0 + height ? u16{ 0 } : cells[static_cast<usize>(y - y0) * static_cast<usize>(width) + static_cast<usize>(x - x0)]; }
        void set(i32 x, i32 y, u16 tile);        // grows as it must
        void trim();
        [[nodiscard]] std::string encode() const;
        [[nodiscard]] static TileGrid decode(std::string_view text);
    };
    // `edges`: the number of a set of edges, or -1. Neighbours of the same set follow. tile 0 takes away.
    void paintTile(TileGrid& grid, const SpriteSheet& sheet, i32 columns, i32 x, i32 y, u16 tile, i32 edges);
    [[nodiscard]] f32 tileSize(const SpriteSheet& sheet);
    [[nodiscard]] bool tileAt(const Scene& scene, const content::AssetDatabase& assets, EntityId map, const DVec3& place, i32& x, i32& y);
    [[nodiscard]] const TileKind* tileKindAt(const Scene& scene, const content::AssetDatabase& assets, EntityId map, const DVec3& place);  // null: nothing solid there
    // The solid edge of all tiles together, pulled out to `thickness`: nothing between two tiles, so nothing gets caught.
    [[nodiscard]] content::MeshData tileCollision(const TileGrid& grid, const SpriteSheet& sheet, f32 thickness);

    // ---- running ----
    struct SpriteEye { DVec3 position{}; Vec3 forward{ 0, 0, 1 }, right{ 1, 0, 0 }; bool flat{ false }; };  // whose picture sprites turn to
    class SpriteSystem
    {
    public:
        // Before the transforms of the frame: what is seen of every sprite and map. `playing`: animations go on.
        void update(Scene& scene, content::AssetDatabase& assets, const SpriteEye& eye, f32 dt, bool playing);
        [[nodiscard]] u32 sprites() const noexcept { return m_sprites; }
        [[nodiscard]] u32 maps() const noexcept { return m_maps; }
        [[nodiscard]] f64 milliseconds() const noexcept { return m_ms; }

    private:
        struct Map { u64 hash{ 0 }, seen{ 0 }, mesh{ 0 }, solid{ 0 }; u32 number{ 0 }; };
        std::unordered_map<u64, Map> m_of;   // by the uuid of the entity
        std::vector<u32> m_free;
        u64 m_frame{ 0 };
        u32 m_numbers{ 0 }, m_sprites{ 0 }, m_maps{ 0 };
        f64 m_ms{ 0.0 };
    };

    [[nodiscard]] std::string checkSprites();  // self-test without a GPU; empty = fine
}
