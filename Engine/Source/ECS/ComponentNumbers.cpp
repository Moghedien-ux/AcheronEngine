#include <Acheron/ECS/ComponentNumbers.h>

namespace acheron::ecs
{
    namespace { ComponentNumbers* s_host = nullptr; }

    ComponentNumbers& ComponentNumbers::instance()
    {
        static ComponentNumbers s;
        return s_host ? *s_host : s;
    }

    void ComponentNumbers::share(ComponentNumbers* host) { s_host = host; }

    u32 ComponentNumbers::of(const char* typeName)
    {
        const std::scoped_lock lock(m_mutex);
        return m_numbers.try_emplace(typeName, static_cast<u32>(m_numbers.size())).first->second;
    }
}
