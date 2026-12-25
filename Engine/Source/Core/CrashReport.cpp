#include <Acheron/Core/CrashReport.h>
#include <Acheron/Core/Logger.h>
#include <Windows.h>
#include <DbgHelp.h>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "user32.lib")

namespace acheron
{
    namespace
    {
        namespace fs = std::filesystem;

        // The report is written by a thread that waits for it from the start: the one with the fault may have no stack left.
        struct State
        {
            std::mutex mutex;
            CrashReports settings;
            std::map<std::string, std::string> details;
            HANDLE wanted{ nullptr }, written{ nullptr };
            std::atomic<bool> busy{ false };
            EXCEPTION_POINTERS* fault{ nullptr };
            DWORD thread{ 0 };
            std::string why;
            fs::path result;
            SYSTEMTIME started{};
        };
        State& state() { static State* s = new State; return *s; }  // never destroyed: faults happen while a program ends, too

        const char* nameOf(DWORD code) noexcept
        {
            switch (code)
            {
                case EXCEPTION_ACCESS_VIOLATION: return "an address that cannot be used";
                case EXCEPTION_STACK_OVERFLOW: return "a stack that is full (endless recursion)";
                case EXCEPTION_INT_DIVIDE_BY_ZERO: return "a division by zero";
                case EXCEPTION_ILLEGAL_INSTRUCTION: return "an instruction this processor does not have";
                case EXCEPTION_IN_PAGE_ERROR: return "memory or a file that cannot be read";
                case 0xE06D7363: return "a C++ exception nobody caught";
                default: return "a fault";
            }
        }

        // what() of a C++ exception on its way out: the types it can be caught as are listed next to the object.
        std::string saidBy(const EXCEPTION_RECORD& r)
        {
            struct Info { u32 attributes; i32 unwind, forward, types; };
            struct Type { u32 properties; i32 name, member, pointer, inside, size, copy; };
            if (r.ExceptionCode != 0xE06D7363 || r.NumberParameters < 4 || !r.ExceptionInformation[2]) return {};
            const u8* base = reinterpret_cast<const u8*>(r.ExceptionInformation[3]);
            const i32* types = reinterpret_cast<const i32*>(base + reinterpret_cast<const Info*>(r.ExceptionInformation[2])->types);
            for (i32 i = 0; i < types[0] && i < 16; ++i)
            {
                const Type& t = *reinterpret_cast<const Type*>(base + types[1 + i]);
                if (std::string_view(reinterpret_cast<const char*>(base + t.name + 2 * sizeof(void*))) != ".?AVexception@std@@" || t.pointer >= 0) continue;
                return reinterpret_cast<const std::exception*>(r.ExceptionInformation[1] + static_cast<ULONG_PTR>(t.member))->what();
            }
            return {};
        }

        std::string place(DWORD64 address, HANDLE process, bool symbols)
        {
            HMODULE module = nullptr;
            char path[MAX_PATH]{};
            std::string text = std::format("0x{:016X}", address);
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(address), &module) && GetModuleFileNameA(module, path, MAX_PATH))
            {
                const std::string file(path);
                text = std::format("{}+0x{:X}", file.substr(file.find_last_of('\\') + 1), address - reinterpret_cast<DWORD64>(module));
            }
            if (symbols)
            {
                alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512]{};
                auto* s = reinterpret_cast<SYMBOL_INFO*>(buffer);
                s->SizeOfStruct = sizeof(SYMBOL_INFO);
                s->MaxNameLen   = 511;
                DWORD64 off = 0;
                if (SymFromAddr(process, address, &off, s)) text += std::format("  {}", s->Name);
                IMAGEHLP_LINE64 line{ sizeof(line) };
                DWORD column = 0;
                if (SymGetLineFromAddr64(process, address, &column, &line))
                {
                    const std::string file(line.FileName);
                    text += std::format("  ({}:{})", file.substr(file.find_last_of('\\') + 1), line.LineNumber);
                }
            }
            return text;
        }

        std::string stackOf(const CONTEXT& from, DWORD threadId)
        {
            const HANDLE process = GetCurrentProcess(), thread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, threadId);
            SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS);
            const bool symbols = SymInitialize(process, nullptr, TRUE);
            CONTEXT c = from;
            STACKFRAME64 f{};
            f.AddrPC.Offset = c.Rip; f.AddrFrame.Offset = c.Rbp; f.AddrStack.Offset = c.Rsp;
            f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
            std::string out;
            for (u32 i = 0; i < 48 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &f, &c, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) && f.AddrPC.Offset; ++i)
                out += std::format("  {:2}  {}\n", i, place(f.AddrPC.Offset - (i ? 1 : 0), process, symbols));
            if (thread) CloseHandle(thread);
            return out;
        }

        fs::path write(State& s)
        {
            CrashReports settings;
            std::map<std::string, std::string> details;
            if (std::unique_lock lock(s.mutex, std::try_to_lock); lock) { settings = s.settings; details = s.details; }
            if (settings.folder.empty()) return {};
            SYSTEMTIME t{};
            GetLocalTime(&t);
            std::error_code ec;
            fs::path folder = settings.folder / std::format("{:04}-{:02}-{:02} {:02}.{:02}.{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            for (u32 i = 2; fs::exists(folder, ec); ++i) folder = fs::path(folder.wstring() + L" " + std::to_wstring(i));
            if (!fs::create_directories(folder, ec)) return {};

            // The memory first: it needs the least of what may be broken.
            if (const HANDLE file = CreateFileW((folder / "memory.dmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr); file != INVALID_HANDLE_VALUE)
            {
                MINIDUMP_EXCEPTION_INFORMATION info{ s.thread, s.fault, FALSE };
                (void)MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules | MiniDumpWithIndirectlyReferencedMemory), s.fault ? &info : nullptr, nullptr, nullptr);
                CloseHandle(file);
            }
            std::ofstream f(folder / "report.txt", std::ios::binary);
            f << settings.program << (settings.version.empty() ? "" : " " + settings.version) << " ended by a fault.\n"
              << "This report is only on this computer. Nothing was sent. Whoever made the program can find the fault with this folder.\n\n"
              << "What    " << s.why << "\n";
            if (s.fault)
            {
                const EXCEPTION_RECORD& r = *s.fault->ExceptionRecord;
                if (const std::string said = saidBy(r); !said.empty()) f << "Said    " << said << "\n";
                f << "Where   " << place(reinterpret_cast<DWORD64>(r.ExceptionAddress), GetCurrentProcess(), false) << "\n";
            }
            f << std::format("When    {:04}-{:02}-{:02} {:02}:{:02}:{:02}, started {:02}:{:02}:{:02}\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, s.started.wHour, s.started.wMinute, s.started.wSecond);
            MEMORYSTATUSEX m{ sizeof(m) };
            if (GlobalMemoryStatusEx(&m)) f << std::format("Memory  {} of {} MiB free, {} threads at once\n", m.ullAvailPhys >> 20, m.ullTotalPhys >> 20, std::thread::hardware_concurrency());
            for (const auto& [what, value] : details) f << what << ": " << value << "\n";
            f.flush();
            if (s.fault) f << "\nThe thread with the fault (" << s.thread << "):\n" << stackOf(*s.fault->ContextRecord, s.thread);
            f.flush();
            f << "\nThe last lines of the log:\n";
            for (const std::string& line : Logger::instance().lastLines(200)) f << line;
            f.close();

            // The oldest go, but only folders that are named like one of these.
            std::vector<fs::path> all;
            for (auto it = fs::directory_iterator(settings.folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
                if (const std::string n = it->path().filename().string(); it->is_directory(ec) && n.size() >= 19 && n[4] == '-' && n[10] == ' ' && n[13] == '.' && fs::exists(it->path() / "report.txt", ec)) all.push_back(it->path());
            std::sort(all.begin(), all.end());
            for (usize i = 0; i + (std::max)(settings.keep, 1u) < all.size(); ++i)
            {
                fs::remove(all[i] / "report.txt", ec);
                fs::remove(all[i] / "memory.dmp", ec);
                fs::remove(all[i], ec);  // stays if somebody put something in it
            }
            return folder;
        }

        void waitForFaults()
        {
            State& s = state();
            while (WaitForSingleObject(s.wanted, INFINITE) == WAIT_OBJECT_0)
            {
                s.result = write(s);
                SetEvent(s.written);
            }
        }

        // False: another thread is at it already.
        bool report(std::string why, EXCEPTION_POINTERS* fault)
        {
            State& s = state();
            if (!s.wanted || s.busy.exchange(true)) return false;
            s.why    = std::move(why);
            s.fault  = fault;
            s.thread = GetCurrentThreadId();
            ResetEvent(s.written);
            SetEvent(s.wanted);
            return WaitForSingleObject(s.written, 20000) == WAIT_OBJECT_0;  // a lock the fault left closed must not hold the program for good
        }

        [[noreturn]] void end(UINT code)
        {
            State& s = state();
            if (s.settings.tell && !s.result.empty())
                MessageBoxW(nullptr, std::format(L"The program had to end because of a fault.\n\nA report is in\n{}\n\nIt is only on this computer. Nothing was sent.", s.result.wstring()).c_str(),
                            fs::path(s.settings.program).wstring().c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TASKMODAL);
            TerminateProcess(GetCurrentProcess(), code);
            for (;;) Sleep(1000);
        }

        LONG WINAPI onFault(EXCEPTION_POINTERS* p)
        {
            // No memory is asked for before the other thread has written: this stack may be full, and the string is short enough for its own buffer or none.
            State& s = state();
            const DWORD code = p->ExceptionRecord->ExceptionCode;
            if (!s.wanted) return EXCEPTION_EXECUTE_HANDLER;
            if (s.busy.exchange(true)) { Sleep(30000); return EXCEPTION_EXECUTE_HANDLER; }  // the first one is the one that counts
            s.fault  = p;
            s.thread = GetCurrentThreadId();
            s.why    = nameOf(code);
            ResetEvent(s.written);
            SetEvent(s.wanted);
            (void)WaitForSingleObject(s.written, 20000);
            end(code);
        }

        [[noreturn]] void onTerminate()
        {
            std::string why = "std::terminate";
            if (const std::exception_ptr now = std::current_exception())
            {
                try { std::rethrow_exception(now); }
                catch (const std::exception& e) { why = std::string("an exception nobody caught: ") + e.what(); }
                catch (...) { why = "an exception nobody caught"; }
            }
            CONTEXT c{};
            RtlCaptureContext(&c);
            EXCEPTION_RECORD r{};
            r.ExceptionCode    = 0xE0000001;
            r.ExceptionAddress = reinterpret_cast<void*>(c.Rip);
            EXCEPTION_POINTERS p{ &r, &c };
            (void)report(std::move(why), &p);
            end(3);
        }
        void onAbort(int) { onTerminate(); }
    }

    void watchForCrashes(CrashReports settings)
    {
        State& s = state();
        const std::scoped_lock lock(s.mutex);
        s.settings = std::move(settings);
        if (s.wanted) return;
        GetLocalTime(&s.started);
        s.wanted  = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        s.written = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread(waitForFaults).detach();
        ULONG guard = 64 * 1024;  // of the main thread, for the handler after an endless recursion
        (void)SetThreadStackGuarantee(&guard);
        SetUnhandledExceptionFilter(onFault);
        std::set_terminate(onTerminate);
        std::signal(SIGABRT, onAbort);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    }

    void crashDetail(const std::string& what, std::string value)
    {
        State& s = state();
        const std::scoped_lock lock(s.mutex);
        s.details[what] = std::move(value);
    }

    std::filesystem::path reportCrash(const std::string& why)
    {
        State& s = state();
        if (!report(why, nullptr)) return {};
        s.busy = false;
        return s.result;
    }

    namespace
    {
#pragma warning(push)
#pragma warning(disable : 4717)  // that is the point of it
        __declspec(noinline) int deeper(volatile int* n) { volatile char room[1024]; room[0] = static_cast<char>(*n); ++*n; return deeper(n) + room[0]; }
#pragma warning(pop)
        void badAddress() { volatile int* p = reinterpret_cast<volatile int*>(static_cast<uintptr_t>(16)); *p = 1; }
    }

    void crashOnPurpose(int way)
    {
        ACH_LOG_WARN("Crash", "A fault on purpose, kind {}", way);
        volatile int n = 0;
        if (way == 1) badAddress();
        if (way == 2) std::thread([] { throw EngineException("on purpose"); }).join();
        if (way == 3) n = deeper(&n);
        if (way == 4) std::abort();
        if (way == 5) std::thread(badAddress).join();
    }
}
