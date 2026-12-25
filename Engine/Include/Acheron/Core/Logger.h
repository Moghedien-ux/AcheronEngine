#pragma once

#include <Acheron/Core/Types.h>
#include <deque>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace acheron
{
    enum class LogLevel : u8
    {
        Trace = 0,
        Debug,
        Info,
        Warning,
        Error,
        Critical
    };

    struct LogEntry
    {
        LogLevel level{ LogLevel::Info };
        std::string timestamp;
        std::string category;
        std::string message;
    };

    class Logger final
    {
    public:
        static Logger& instance();
        static void share(Logger* host);  // T21.3: a game module writes into the log of the program

        void setMinLevel(LogLevel level) noexcept { m_minLevel = level; }
        [[nodiscard]] LogLevel getMinLevel() const noexcept { return m_minLevel; }

        void log(LogLevel level, std::string_view category, std::string_view message);

        template <typename... Args>
        void logFmt(LogLevel level, std::string_view category, std::format_string<Args...> fmt, Args&&... args)
        {
            if (level < m_minLevel) return;
            log(level, category, std::format(fmt, std::forward<Args>(args)...));
        }

        [[nodiscard]] std::vector<LogEntry> getEntriesCopy() const;
        [[nodiscard]] std::vector<std::string> lastLines(usize most) const;  // for reports of faults: empty if the log is held just now
        void clear();
        [[nodiscard]] u64 getErrorCount() const noexcept { return m_errorCount; }
        [[nodiscard]] u64 getWarningCount() const noexcept { return m_warningCount; }

    private:
        Logger() = default;

        mutable std::mutex m_mutex;
        std::deque<LogEntry> m_entries;
        LogLevel m_minLevel{ LogLevel::Info };
        static constexpr usize kMaxEntries = 2048;
        u64 m_errorCount{ 0 };
        u64 m_warningCount{ 0 };
    };
}

#define ACH_LOG_TRACE(cat, ...)   ::acheron::Logger::instance().logFmt(::acheron::LogLevel::Trace,    cat, __VA_ARGS__)
#define ACH_LOG_DEBUG(cat, ...)   ::acheron::Logger::instance().logFmt(::acheron::LogLevel::Debug,    cat, __VA_ARGS__)
#define ACH_LOG_INFO(cat, ...)    ::acheron::Logger::instance().logFmt(::acheron::LogLevel::Info,     cat, __VA_ARGS__)
#define ACH_LOG_WARN(cat, ...)    ::acheron::Logger::instance().logFmt(::acheron::LogLevel::Warning,  cat, __VA_ARGS__)
#define ACH_LOG_ERROR(cat, ...)   ::acheron::Logger::instance().logFmt(::acheron::LogLevel::Error,    cat, __VA_ARGS__)
#define ACH_LOG_CRIT(cat, ...)    ::acheron::Logger::instance().logFmt(::acheron::LogLevel::Critical, cat, __VA_ARGS__)
