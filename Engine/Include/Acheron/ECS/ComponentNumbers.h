#pragma once
#include <Acheron/Core/Types.h>
#include <mutex>
#include <string>
#include <unordered_map>

namespace acheron::ecs
{
    // T21.3: the number of each component type, by its name: a game module (DLL) and the program that loads it agree on them.
    class ComponentNumbers
    {
    public:
        static ComponentNumbers& instance();
        static void share(ComponentNumbers* host);  // in a module, before anything else
        [[nodiscard]] u32 of(const char* typeName);

    private:
        std::mutex m_mutex;
        std::unordered_map<std::string, u32> m_numbers;
    };
}
