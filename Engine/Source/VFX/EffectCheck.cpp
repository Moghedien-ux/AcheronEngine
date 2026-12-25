// Self-test of effects (T25.5).
#include <Acheron/VFX/Effect.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <cmath>
#include <format>

namespace acheron::vfx
{
    using namespace world;
    using ecs::EntityId;

    Layer everyBlock()
    {
        Layer l;
        l.name = "Every";
        u32 turn = 0;
        for (const BlockInfo& b : blockInfos())
        {
            if (b.name == "strip") continue;  // has no shader
            Block x = makeBlock(b.name);
            for (usize i = 0; i < b.fields.size(); ++i)
            {
                if (b.fields[i].type != FieldType::Number && b.fields[i].type != FieldType::Vector && b.fields[i].type != FieldType::Color) continue;
                Value& v = x.values[i];
                switch (turn++ % 4)
                {
                    case 0: v.kind = ValueKind::Fixed; break;
                    case 1: v.b = v.a; v.kind = ValueKind::Random; break;
                    case 2: v.keys = { { 0, v.a }, { 1, v.a } }; v.kind = ValueKind::Curve; break;
                    default: v.text = "size"; v.kind = ValueKind::Parameter; break;
                }
            }
            l.blocks.push_back(std::move(x));
        }
        return l;
    }

    std::string checkEffects(content::AssetDatabase& assets)
    {
        std::string error;
        // files: what is written is what was read, also with every block
        for (const char* name : { "Fire", "Smoke", "Sparks", "MagicHit", "" })
        {
            Effect e = sampleEffect(name);
            if (!*name) { e.layers.push_back(everyBlock()); e.parameters.push_back({ "size", FieldType::Number, { 2, 2, 2, 2 } }); }
            const std::string text = writeEffect(e);
            const auto back = readEffect(text, error);
            if (!back) return std::format("'{}' is not read: {}", name, error);
            if (writeEffect(*back) != text) return std::format("'{}' changes when it is read and written", name);
            for (usize i = 0; i < e.layers.size(); ++i)
            {
                const Program p = compileLayer(e.layers[i]), q = compileLayer(back->layers[i]);
                if (p.code != q.code || p.code.find('$') != std::string::npos) return std::format("the code of '{}' is wrong", e.layers[i].name);
            }
        }
        for (const char* bad : { "", "{", "[]", "{\"format\":\"AcheronEffect\",\"layers\":[{\"blocks\":[{\"block\":\"nothing\"}]}]}" })
            if (readEffect(bad, error) || error.empty()) return std::format("'{}' was taken for an effect", bad);

        // numbers do not change the code, other blocks do
        {
            Layer a = sampleEffect("Fire").layers[0], b = a;
            for (Block& x : b.blocks) if (x.info->name == "drag") x.values[0].a = { 3, 3, 3, 3 };
            if (compileLayer(a).hash != compileLayer(b).hash) return "another number makes another shader";
            b.blocks.push_back(makeBlock("wind"));
            if (compileLayer(a).hash == compileLayer(b).hash) return "another block does not make another shader";
        }

        // a curve
        Value v;
        v.kind = ValueKind::Curve;
        v.keys = { { 0.2f, { 1, 1, 1, 1 } }, { 0.6f, { 3, 3, 3, 3 } } };
        if (std::abs(v.at(0).x - 1) > 1e-5f || std::abs(v.at(0.4f).x - 2) > 1e-5f || std::abs(v.at(1).x - 3) > 1e-5f) return "a curve gives wrong values";

        // running: a rate and a burst in every round, one that ends, its events and own values
        const auto add = [&](const char* path, const Effect& e) { const u64 id = assets.addEffect(path, {}); (void)updateEffectAsset(assets, id, writeEffect(e), error); return id; };
        Effect steady;
        steady.duration = 2.0f;
        steady.parameters = { { "size", FieldType::Number, { 1, 1, 1, 1 } } };
        Layer l;
        l.most = 65536;
        l.blocks = { makeBlock("rate"), makeBlock("life"), makeBlock("size"), makeBlock("sprite") };
        l.blocks[0].values[0].a = { 30, 30, 30, 30 };
        l.blocks[2].values[0].kind = ValueKind::Parameter;
        l.blocks[2].values[0].text = "size";
        l.blocks[2].values[0].a = { 0.5f, 0.5f, 0.5f, 0.5f };
        steady.layers.push_back(l);
        l.blocks[0] = makeBlock("burst");
        l.blocks[0].values[0].a = { 7, 7, 7, 7 };
        l.blocks[0].values[1].a = { 0.5f, 0.5f, 0.5f, 0.5f };
        steady.layers.push_back(l);
        Scene scene;
        const EntityId one = scene.createEntity("Steady");
        scene.registry().emplace<EffectComponent>(one).effect.id = add("selftest://Steady", steady);
        scene.updateTransforms();
        u32 made[2]{};
        const auto run = [&](f32 seconds, f32 dt) {
            for (i32 i = 0, n = static_cast<i32>(std::lround(seconds / dt)); i < n; ++i)
            {
                updateEffects(scene, assets, dt, true);
                if (!scene.isValid(one)) return;
                EffectComponent& c = scene.registry().get<EffectComponent>(one);
                for (usize k = 0; k < 2 && k < c.state->layers.size(); ++k) made[k] += std::exchange(c.state->layers[k].emitter.pendingBurst, 0u);
            }
        };
        run(9.0f, 1.0f / 60.0f);
        if (made[0] < 268 || made[0] > 272) return std::format("a rate of 30 made {} particles in 9 s", made[0]);
        if (made[1] != 35) return std::format("7 in each round of 2 s made {} in 9 s, not 35", made[1]);
        made[0] = made[1] = 0;
        run(9.0f, 0.1f);
        if (made[0] < 268 || made[0] > 272 || made[1] < 28 || made[1] > 35) return std::format("in long frames: {} and {} particles", made[0], made[1]);
        EffectComponent& c = scene.registry().get<EffectComponent>(one);
        const auto sizeNow = [&] { updateEffects(scene, assets, 0.01f, true); const LayerState& s = scene.registry().get<EffectComponent>(one).state->layers[0]; for (const auto& slot : s.program->slots) if (slot.block == 2) return s.values[slot.first - kFirstValue].x; return -1.0f; };
        if (std::abs(sizeNow() - 0.5f) > 1e-5f) return "a parameter does not arrive";
        setEffectValue(c, "size", { 3, 3, 3, 3 });
        setEffectValue(c, "colour", { 1, 0.5f, 0, 1 });
        if (std::abs(sizeNow() - 1.5f) > 1e-5f || readEffectValues(c.values).size() != 2) return "an entity has no values of its own";
        c.playing = false;
        made[0] = 0;
        run(1.0f, 0.02f);
        if (made[0] != 0) return "one that does not play makes particles";

        // one that plays once goes with its last particle, the ones of events included
        const u64 hit = add("selftest://Hit", sampleEffect("MagicHit"));
        const EntityId played = playEffect(scene, hit, { 1, 2, 3 });
        f32 lasted = 0.0f;
        for (; lasted < 20.0f && scene.isValid(played); lasted += 0.02f)
        {
            updateEffects(scene, assets, 0.02f, true);
            if (!scene.isValid(played)) break;
            const EffectState& st = *scene.registry().get<EffectComponent>(played).state;
            if (st.layers.size() != 4 || st.layers[1].next != 2 || !st.layers[2].receives) return "an event does not find its layer";
            for (LayerState& s : scene.registry().get<EffectComponent>(played).state->layers) s.emitter.pendingBurst = 0;
        }
        if (lasted < 1.7f || lasted > 4.0f) return std::format("a magic hit lasted {:.2f} s", lasted);
        return {};
    }
}
