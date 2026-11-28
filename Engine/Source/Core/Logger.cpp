#include <Acheron/Core/Logger.h>
#include <Windows.h>
#include <chrono>
#include <iostream>

namespace acheron
{
    namespace
    {
        const char* levelToTag(LogLevel level) noexcept
        {
            switch (level)
            {
                case LogLevel::Trace:    return "TRACE";
                case LogLevel::Debug:    return "DEBUG";
                case LogLevel::Info:     return "INFO ";
                case LogLevel::Warning:  return "WARN ";
                case LogLevel::Error:    return "ERROR";
                case LogLevel::Critical: return "CRIT ";
            }
            return "INFO ";
        }

        std::string currentTimestamp()
        {
            using namespace std::chrono;
            const auto now = system_clock::now();
            const auto t = system_clock::to_time_t(now);
            const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
            std::tm tmBuf{};
            localtime_s(&tmBuf, &t);
            return std::format("{:02}:{:02}:{:02}.{:03}", tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec, ms.count());
        }
    }

    Logger& Logger::instance()
    {
        static Logger s_instance;
        return s_instance;
    }

    void Logger::log(LogLevel level, std::string_view category, std::string_view message)
    {
        if (level < m_minLevel) return;

        LogEntry entry{
            .level = level,
            .timestamp = currentTimestamp(),
            .category = std::string(category),
            .message = std::string(message)
        };

        const std::string line = std::format("[{}] [{}] [{}] {}\n",
            entry.timestamp, levelToTag(level), entry.category, entry.message);

        {
            std::scoped_lock lock(m_mutex);
            if (level == LogLevel::Warning) ++m_warningCount;
            if (level >= LogLevel::Error) ++m_errorCount;

            m_entries.push_back(std::move(entry));
            if (m_entries.size() > kMaxEntries)
            {
                m_entries.pop_front();
            }

            if (level >= LogLevel::Error)
            {
                std::cerr << line << std::flush;
            }
            else
            {
                std::cout << line << std::flush;
            }
            OutputDebugStringA(line.c_str());
        }
    }

    std::vector<LogEntry> Logger::getEntriesCopy() const
    {
        std::scoped_lock lock(m_mutex);
        return { m_entries.begin(), m_entries.end() };
    }

    void Logger::clear()
    {
        std::scoped_lock lock(m_mutex);
        m_entries.clear();
        m_errorCount = 0;
        m_warningCount = 0;
    }
}
