#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace acheron
{
    class Scene;
    class AssetManager;

    // General-purpose Scene / Game Template Descriptor registered by external Game Modules & Samples
    // (keeps AcheronCore 100% genre-agnostic while allowing any project/sample to register playable worlds!)
    struct RealmTemplateDesc
    {
        u32 presetId{ 100 };
        std::string id;
        std::string displayName;
        std::string category{ "Sample" };
        Vec3 defaultCameraEye{ -2.5f, 3.2f, -10.5f };
        Vec3 defaultCameraTarget{ 0.0f, 1.8f, 3.5f };
        std::function<void(Scene&, AssetManager&)> buildFn;
    };

    class RealmTemplateRegistry final
    {
    public:
        static RealmTemplateRegistry& instance()
        {
            static RealmTemplateRegistry reg;
            return reg;
        }

        void registerTemplate(RealmTemplateDesc desc)
        {
            for (auto& existing : m_templates)
            {
                if (existing.id == desc.id || existing.presetId == desc.presetId)
                {
                    existing = std::move(desc);
                    return;
                }
            }
            m_templates.push_back(std::move(desc));
        }

        [[nodiscard]] const RealmTemplateDesc* findByPresetId(u32 presetId) const noexcept
        {
            for (const auto& t : m_templates)
            {
                if (t.presetId == presetId) return &t;
            }
            return nullptr;
        }

        [[nodiscard]] const RealmTemplateDesc* findById(std::string_view id) const noexcept
        {
            for (const auto& t : m_templates)
            {
                if (t.id == id) return &t;
            }
            return nullptr;
        }

        [[nodiscard]] const std::vector<RealmTemplateDesc>& listAll() const noexcept
        {
            return m_templates;
        }

    private:
        std::vector<RealmTemplateDesc> m_templates;
    };
}
