#pragma once
// When a program ends by a fault (T25.10): a folder with what is needed to find it, on this computer only. Nothing is sent.
//   <folder>/2026-12-24 13.05.12/report.txt   what happened, where, on which machine, the last lines of the log
//                               /memory.dmp   the stacks of all threads, for Visual Studio
#include <Acheron/Core/Types.h>
#include <filesystem>
#include <string>

namespace acheron
{
    struct CrashReports
    {
        std::filesystem::path folder;   // empty: no reports
        std::string program, version;
        u32 keep{ 10 };                 // the oldest go
        bool tell{ false };             // a box that says where the report is; not for runs nobody watches
    };
    // From now on; again with other values when more is known. Faults of every thread, unhandled exceptions, abort().
    void watchForCrashes(CrashReports settings);
    // A line of every report: ("Graphics card", "..."), ("Level", "..."). Any thread.
    void crashDetail(const std::string& what, std::string value);
    // For an exception that main() has caught. The folder of the report, empty if there is none.
    std::filesystem::path reportCrash(const std::string& why);
    // Ends this program in one of the ways it can: 1 a bad address, 2 an exception nobody catches, 3 an endless recursion, 4 abort(), 5 a fault of another thread.
    void crashOnPurpose(int way);
}
