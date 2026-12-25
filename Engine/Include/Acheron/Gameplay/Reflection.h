#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    class AcheronObject;

    enum class PropertyType : u8
    {
        Bool = 0,
        Int,
        Float,
        Vec3,
        Color3,
        String
    };

    enum class ClassCategory : u8
    {
        Object = 0,
        Vessel,
        Avatar,
        RealmDirective
    };

    struct PropertyDesc
    {
        std::string name;
        std::string displayName;
        PropertyType type{ PropertyType::Float };
        f32 minVal{ -1000.0f };
        f32 maxVal{  1000.0f };
        f32 step{ 0.1f };

        std::function<void*(AcheronObject*)> ptrGetter;
        std::function<const void*(const AcheronObject*)> constPtrGetter;
    };

    struct TypeInfo
    {
        std::string name;
        std::string baseName;
        ClassCategory category{ ClassCategory::Object };
        std::string description;
        std::vector<PropertyDesc> properties;
        std::function<std::unique_ptr<AcheronObject>()> factory;
    };

    template <typename T>
    class TypeBuilder final
    {
    public:
        explicit TypeBuilder(TypeInfo& info) : m_info(info) {}

        TypeBuilder& desc(std::string d)
        {
            m_info.description = std::move(d);
            return *this;
        }

        TypeBuilder& prop(std::string name, std::string display, bool T::* member)
        {
            return addProp(std::move(name), std::move(display), PropertyType::Bool, member, 0.0f, 1.0f, 1.0f);
        }

        TypeBuilder& prop(std::string name, std::string display, i32 T::* member, i32 minV = -1000, i32 maxV = 1000)
        {
            return addProp(std::move(name), std::move(display), PropertyType::Int, member,
                static_cast<f32>(minV), static_cast<f32>(maxV), 1.0f);
        }

        TypeBuilder& prop(std::string name, std::string display, f32 T::* member, f32 minV = -100.0f, f32 maxV = 100.0f, f32 step = 0.05f)
        {
            return addProp(std::move(name), std::move(display), PropertyType::Float, member, minV, maxV, step);
        }

        TypeBuilder& prop(std::string name, std::string display, Vec3 T::* member, f32 minV = -100.0f, f32 maxV = 100.0f, f32 step = 0.05f)
        {
            return addProp(std::move(name), std::move(display), PropertyType::Vec3, member, minV, maxV, step);
        }

        TypeBuilder& propColor(std::string name, std::string display, Vec3 T::* member)
        {
            return addProp(std::move(name), std::move(display), PropertyType::Color3, member, 0.0f, 1.0f, 0.01f);
        }

        TypeBuilder& prop(std::string name, std::string display, std::string T::* member)
        {
            return addProp(std::move(name), std::move(display), PropertyType::String, member, 0.0f, 0.0f, 0.0f);
        }

    private:
        template <typename MemberT>
        TypeBuilder& addProp(std::string name, std::string display, PropertyType type,
                             MemberT T::* member, f32 minV, f32 maxV, f32 step)
        {
            PropertyDesc p;
            p.name           = std::move(name);
            p.displayName    = std::move(display);
            p.type           = type;
            p.minVal         = minV;
            p.maxVal         = maxV;
            p.step           = step;
            p.ptrGetter      = [member](AcheronObject* obj) -> void* { return &(static_cast<T*>(obj)->*member); };
            p.constPtrGetter = [member](const AcheronObject* obj) -> const void* { return &(static_cast<const T*>(obj)->*member); };
            m_info.properties.push_back(std::move(p));
            return *this;
        }

        TypeInfo& m_info;
    };

    class ClassRegistry final
    {
    public:
        static ClassRegistry& instance();

        void registerType(TypeInfo info);

        [[nodiscard]] const TypeInfo* find(const std::string& name) const;
        [[nodiscard]] std::unique_ptr<AcheronObject> create(const std::string& name) const;
        [[nodiscard]] std::vector<const TypeInfo*> listByCategory(ClassCategory cat) const;
        [[nodiscard]] std::vector<const TypeInfo*> listAll() const;

        // Collect all properties walking the inheritance chain (base first, derived last)
        [[nodiscard]] std::vector<const PropertyDesc*> collectAllProperties(const std::string& className) const;

        // Serialize/deserialize reflected properties into compact key=val tokens
        [[nodiscard]] std::string serializeProperties(const AcheronObject& obj) const;
        void deserializeProperties(AcheronObject& obj, const std::string& data) const;

    private:
        ClassRegistry() = default;
        std::unordered_map<std::string, TypeInfo> m_types;
        std::vector<std::string> m_order;
    };

    class AcheronObject
    {
    public:
        virtual ~AcheronObject() = default;
        [[nodiscard]] virtual const char* className() const noexcept { return "AcheronObject"; }
        [[nodiscard]] virtual const char* baseClassName() const noexcept { return ""; }
        [[nodiscard]] virtual ClassCategory classCategory() const noexcept { return ClassCategory::Object; }
    };

    template <typename T>
    struct ClassAutoRegistrar
    {
        ClassAutoRegistrar(const char* name, const char* baseName, ClassCategory cat)
        {
            TypeInfo info;
            info.name     = name;
            info.baseName = baseName;
            info.category = cat;
            info.factory  = []() -> std::unique_ptr<AcheronObject> { return std::make_unique<T>(); };
            TypeBuilder<T> builder(info);
            T::reflectProperties(builder);
            ClassRegistry::instance().registerType(std::move(info));
        }
    };
}

// Declare a reflected Acheron gameplay class inheriting from Vessel, Avatar, or RealmDirective
#define ACH_CLASS(ClassName, BaseClassName, CategoryEnum)                                         \
public:                                                                                           \
    static constexpr const char* kStaticClassName = #ClassName;                                   \
    [[nodiscard]] const char* className() const noexcept override { return #ClassName; }          \
    [[nodiscard]] const char* baseClassName() const noexcept override { return #BaseClassName; }  \
    [[nodiscard]] ::acheron::ClassCategory classCategory() const noexcept override {              \
        return ::acheron::ClassCategory::CategoryEnum;                                            \
    }                                                                                             \
private:

#define ACH_REGISTER_CLASS(ClassName, BaseClassName, CategoryEnum)                                \
    namespace {                                                                                   \
        inline const ::acheron::ClassAutoRegistrar<ClassName>                                     \
            _achReg_##ClassName(#ClassName, #BaseClassName, ::acheron::ClassCategory::CategoryEnum); \
    }
