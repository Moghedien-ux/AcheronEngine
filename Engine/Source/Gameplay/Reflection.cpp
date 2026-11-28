#include <Acheron/Gameplay/Reflection.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <iomanip>
#include <sstream>

namespace acheron
{
    ClassRegistry& ClassRegistry::instance()
    {
        static ClassRegistry s_reg;
        return s_reg;
    }

    void ClassRegistry::registerType(TypeInfo info)
    {
        const std::string key = info.name;
        if (!m_types.contains(key))
        {
            m_order.push_back(key);
        }
        m_types[key] = std::move(info);
    }

    const TypeInfo* ClassRegistry::find(const std::string& name) const
    {
        const auto it = m_types.find(name);
        return (it != m_types.end()) ? &it->second : nullptr;
    }

    std::unique_ptr<AcheronObject> ClassRegistry::create(const std::string& name) const
    {
        const auto* ti = find(name);
        return (ti && ti->factory) ? ti->factory() : nullptr;
    }

    std::vector<const TypeInfo*> ClassRegistry::listByCategory(ClassCategory cat) const
    {
        std::vector<const TypeInfo*> out;
        for (const auto& name : m_order)
        {
            const auto& ti = m_types.at(name);
            if (ti.category == cat) out.push_back(&ti);
        }
        return out;
    }

    std::vector<const TypeInfo*> ClassRegistry::listAll() const
    {
        std::vector<const TypeInfo*> out;
        out.reserve(m_order.size());
        for (const auto& name : m_order) out.push_back(&m_types.at(name));
        return out;
    }

    std::vector<const PropertyDesc*> ClassRegistry::collectAllProperties(const std::string& className) const
    {
        std::vector<const TypeInfo*> chain;
        std::string cur = className;
        int guard = 0;
        while (!cur.empty() && guard++ < 16)
        {
            const auto* ti = find(cur);
            if (!ti) break;
            chain.push_back(ti);
            cur = ti->baseName;
        }
        std::reverse(chain.begin(), chain.end());

        std::vector<const PropertyDesc*> props;
        for (const auto* ti : chain)
        {
            for (const auto& p : ti->properties)
            {
                props.push_back(&p);
            }
        }
        return props;
    }

    std::string ClassRegistry::serializeProperties(const AcheronObject& obj) const
    {
        const auto props = collectAllProperties(obj.className());
        std::ostringstream out;
        out << std::fixed << std::setprecision(4);
        bool first = true;
        for (const auto* p : props)
        {
            if (!first) out << ";";
            first = false;
            const void* ptr = p->constPtrGetter(&obj);
            out << p->name << "=";
            switch (p->type)
            {
                case PropertyType::Bool:
                    out << (*static_cast<const bool*>(ptr) ? 1 : 0);
                    break;
                case PropertyType::Int:
                    out << *static_cast<const i32*>(ptr);
                    break;
                case PropertyType::Float:
                    out << *static_cast<const f32*>(ptr);
                    break;
                case PropertyType::Vec3:
                case PropertyType::Color3:
                {
                    const auto& v = *static_cast<const Vec3*>(ptr);
                    out << v.x << "," << v.y << "," << v.z;
                    break;
                }
                case PropertyType::String:
                {
                    std::string s = *static_cast<const std::string*>(ptr);
                    std::replace(s.begin(), s.end(), ';', '_');
                    std::replace(s.begin(), s.end(), '\n', ' ');
                    out << s;
                    break;
                }
            }
        }
        return out.str();
    }

    void ClassRegistry::deserializeProperties(AcheronObject& obj, const std::string& data) const
    {
        if (data.empty()) return;
        const auto props = collectAllProperties(obj.className());
        std::unordered_map<std::string, const PropertyDesc*> byName;
        for (const auto* p : props) byName[p->name] = p;

        std::istringstream ss(data);
        std::string item;
        while (std::getline(ss, item, ';'))
        {
            const usize eq = item.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = item.substr(0, eq);
            const std::string val = item.substr(eq + 1);
            auto it = byName.find(key);
            if (it == byName.end()) continue;

            const auto* p = it->second;
            void* ptr = p->ptrGetter(&obj);
            try
            {
                switch (p->type)
                {
                    case PropertyType::Bool:
                        *static_cast<bool*>(ptr) = (std::stoi(val) != 0);
                        break;
                    case PropertyType::Int:
                        *static_cast<i32*>(ptr) = std::stoi(val);
                        break;
                    case PropertyType::Float:
                        *static_cast<f32*>(ptr) = std::stof(val);
                        break;
                    case PropertyType::Vec3:
                    case PropertyType::Color3:
                    {
                        Vec3 v{};
                        char c1 = 0, c2 = 0;
                        std::istringstream vs(val);
                        if (vs >> v.x >> c1 >> v.y >> c2 >> v.z) *static_cast<Vec3*>(ptr) = v;
                        break;
                    }
                    case PropertyType::String:
                        *static_cast<std::string*>(ptr) = val;
                        break;
                }
            }
            catch (...) {}
        }
    }
}
