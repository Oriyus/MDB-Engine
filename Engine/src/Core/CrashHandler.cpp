#include "Core/CrashHandler.h"
#include "Core/Env.h"
#include "Core/Log.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <shellapi.h>
#include <csignal>
#include <exception>
#include <crtdbg.h>
#elif !defined(__EMSCRIPTEN__)
#include <chrono>
#include <csignal>
#include <cxxabi.h>
#include <exception>
#include <dlfcn.h>
#include <cstring>
#include <memory>
#ifdef __linux__
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#endif
#include <execinfo.h>
#include <map>
#include <thread>
#include <pthread.h>
#include <semaphore.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <typeinfo>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace Engine::CrashHandler {

    namespace fs = std::filesystem;

    namespace {
        std::string Env(const char* name) {
            const char* v = std::getenv(name);
            return v ? std::string(v) : std::string();
        }

        // Report names sort by time: 20261207-130542-117_crash.txt
        bool ParseReportName(const std::string& stem, std::string& kind) {
            const size_t u = stem.rfind('_');
            if (u == std::string::npos || u < 15 || stem[8] != '-') return false;
            kind = stem.substr(u + 1);
            return kind == "crash" || kind == "hang" || kind == "report";
        }

        std::mutex g_DirMutex;
        std::string g_Dir;
        std::string g_Previous;

        // The newest crash / hang report newer than the last run's start (the "last_run" file's time), then that file
        // is touched for this run
        void FindPrevious(const std::string& dir) {
            std::string found;
            std::error_code ec;
            if (!dir.empty()) {
                fs::create_directories(dir, ec);
                const fs::path marker = fs::path(dir) / "last_run";
                if (fs::exists(marker, ec)) {
                    const auto since = fs::last_write_time(marker, ec);
                    std::string best;
                    for (const auto& e : fs::directory_iterator(dir, ec)) {
                        std::string kind;
                        if (e.path().extension() != ".txt" || !ParseReportName(e.path().stem().string(), kind) || kind == "report") continue;
                        if (fs::last_write_time(e.path(), ec) > since && e.path().filename().string() > best) {
                            best = e.path().filename().string();
                            found = e.path().generic_string();
                        }
                    }
                }
                std::ofstream(marker) << "The time of this file is when the last run started (crash reports newer than it are its)\n";
            }
            std::lock_guard<std::mutex> lock(g_DirMutex);
            g_Previous = found;
        }

        void Prune(const std::string& dir) {
            std::vector<fs::path> texts;
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(dir, ec)) {
                std::string kind;
                if (e.path().extension() == ".txt" && ParseReportName(e.path().stem().string(), kind)) texts.push_back(e.path());
            }
            if ((int)texts.size() <= MaxReports) return;
            std::sort(texts.begin(), texts.end());          // oldest first (the names start with the time)
            for (size_t i = 0; i + MaxReports < texts.size(); i++) {
                fs::remove(texts[i], ec);
                fs::path dmp = texts[i];
                fs::remove(dmp.replace_extension(".dmp"), ec);
            }
        }
    }

    std::string ReportDir() { std::lock_guard<std::mutex> lock(g_DirMutex); return g_Dir; }
    std::string PreviousCrash() { std::lock_guard<std::mutex> lock(g_DirMutex); return g_Previous; }

    std::vector<ReportInfo> Reports() {
        std::vector<ReportInfo> out;
        const std::string dir = ReportDir();
        if (dir.empty()) return out;
        std::vector<fs::path> texts;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            std::string kind;
            if (e.path().extension() == ".txt" && ParseReportName(e.path().stem().string(), kind)) texts.push_back(e.path());
        }
        std::sort(texts.rbegin(), texts.rend());           // newest first
        for (const fs::path& p : texts) {
            ReportInfo r;
            r.Text = p.generic_string();
            fs::path dmp = p;
            dmp.replace_extension(".dmp");
            if (fs::exists(dmp, ec)) r.Dump = dmp.generic_string();
            ParseReportName(p.stem().string(), r.Kind);
            std::ifstream f(p);
            std::string line;
            for (int i = 0; i < 12 && std::getline(f, line); i++) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.rfind("Reason: ", 0) == 0) r.Reason = line.substr(8);
                else if (line.rfind("Time: ", 0) == 0) r.Time = line.substr(6);
            }
            out.push_back(std::move(r));
        }
        return out;
    }

#ifdef _WIN32
    namespace {
        enum class Kind { Crash, Hang, Report };

        // What a thread hands to the reporter. Filled by the thread that wants a report, which then waits.
        struct Request {
            Kind K = Kind::Crash;
            EXCEPTION_POINTERS* Ex = nullptr;
            DWORD ThreadId = 0;
            char Reason[1024] = {};          // empty: worked out from the exception by the reporter
        };

        struct ContextLine { char Key[32]; char Value[256]; };
        ContextLine g_Context[16] = {};
        std::mutex g_ContextMutex;           // between SetContext callers only (the reporter reads without it)

        std::string g_App = "MDB";
        HANDLE g_Wake = nullptr, g_Done = nullptr, g_Thread = nullptr, g_MainThread = nullptr;
        DWORD g_ThreadId = 0, g_MainId = 0;
        Request g_Req;
        std::string g_LastReport;            // written by the reporter, read by the requester after g_Done
        std::mutex g_RequestMutex;           // one non-fatal request at a time
        std::atomic<bool> g_Crashing{ false };
        std::atomic<uint64_t> g_Beat{ 0 };
        std::atomic<int> g_Paused{ 0 };
        std::atomic<float> g_Hang{ 20.0f };
        std::atomic<uint32_t> g_Count{ 0 };
        bool g_Quiet = false;
        std::string g_TestCrash;
        uint64_t g_Frames = 0;
        bool g_SymbolsReady = false;

        const char* CodeName(DWORD code) {
            switch (code) {
            case EXCEPTION_ACCESS_VIOLATION: return "Access violation";
            case EXCEPTION_STACK_OVERFLOW: return "Stack overflow";
            case EXCEPTION_INT_DIVIDE_BY_ZERO: return "Integer divide by zero";
            case EXCEPTION_ILLEGAL_INSTRUCTION: return "Illegal instruction";
            case EXCEPTION_PRIV_INSTRUCTION: return "Privileged instruction";
            case EXCEPTION_IN_PAGE_ERROR: return "In-page error (a file mapped into memory went away)";
            case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "Array bounds exceeded";
            case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "Floating-point divide by zero";
            case EXCEPTION_FLT_INVALID_OPERATION: return "Floating-point invalid operation";
            case EXCEPTION_DATATYPE_MISALIGNMENT: return "Misaligned data";
            case EXCEPTION_BREAKPOINT: return "Breakpoint";
            case 0xC0000409: return "Stack buffer overrun / fail-fast";
            case 0xC0000374: return "Heap corruption";
            case 0xE06D7363: return "Uncaught C++ exception";
            default: return "Exception";
            }
        }

        // "module.exe+0x1234"
        std::string ModuleOffset(DWORD64 addr) {
            HMODULE mod = nullptr;
            if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    (LPCSTR)addr, &mod) || !mod) {
                char b[32];
                snprintf(b, sizeof b, "0x%llx", (unsigned long long)addr);
                return b;
            }
            char path[MAX_PATH] = {};
            GetModuleFileNameA(mod, path, MAX_PATH);
            const char* name = std::strrchr(path, '\\');
            char b[MAX_PATH + 32];
            snprintf(b, sizeof b, "%s+0x%llx", name ? name + 1 : path, (unsigned long long)(addr - (DWORD64)mod));
            return b;
        }

#if defined(_M_X64)
        // An uncaught C++ exception's type (and what() when it is a std::exception), from the throw information the
        // compiler emits: image-relative offsets on x64 (ExceptionInformation[3] = the image base)
        std::string CppExceptionText(const EXCEPTION_RECORD* rec) {
            if (rec->NumberParameters < 4 || rec->ExceptionInformation[0] != 0x19930520) return {};
            const char* obj = (const char*)rec->ExceptionInformation[1];
            const auto* info = (const int*)rec->ExceptionInformation[2];      // ThrowInfo: attributes, unwind, forward, catchable array
            const char* base = (const char*)rec->ExceptionInformation[3];
            if (!info || !base) return {};
            const int* array = (const int*)(base + info[3]);                  // CatchableTypeArray: count, offsets
            std::string type;
            const std::exception* ex = nullptr;
            for (int i = 0; i < array[0] && i < 16; i++) {
                const int* ct = (const int*)(base + array[1 + i]);            // CatchableType: props, type, mdisp, pdisp, vdisp, size, copy
                const char* name = base + ct[1] + 16;                         // TypeDescriptor: vftable, spare, name
                if (i == 0) {
                    type = name;
                    if (type.rfind(".?AV", 0) == 0 || type.rfind(".?AU", 0) == 0) type = type.substr(4);
                    const size_t at = type.find("@@");
                    if (at != std::string::npos) type = type.substr(0, at);
                    // "runtime_error@std" -> "std::runtime_error"
                    const size_t sep = type.find('@');
                    if (sep != std::string::npos) type = type.substr(sep + 1) + "::" + type.substr(0, sep);
                }
                if (std::strcmp(name, ".?AVexception@std@@") == 0 && obj && ct[3] < 0) ex = (const std::exception*)(obj + ct[2]);
            }
            std::string out = type.empty() ? std::string("unknown type") : type;
            if (ex) {
                const char* what = ex->what();
                if (what) out += std::string(": ") + what;
            }
            return out;
        }
#endif

        std::string TimeText(bool forFile) {
            SYSTEMTIME st;
            GetLocalTime(&st);
            char b[64];
            if (forFile) snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d-%03d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
            else snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            return b;
        }

        std::string OsText() {
            using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
            OSVERSIONINFOW v{};
            v.dwOSVersionInfoSize = sizeof v;
            if (auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion")) fn(&v);
            MEMORYSTATUSEX mem{};
            mem.dwLength = sizeof mem;
            GlobalMemoryStatusEx(&mem);
            SYSTEM_INFO si{};
            GetNativeSystemInfo(&si);
            char b[160];
            snprintf(b, sizeof b, "Windows %lu.%lu.%lu, %lu logical processors, %.1f GB memory (%.1f GB free)",
                     v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber, si.dwNumberOfProcessors,
                     mem.ullTotalPhys / 1073741824.0, mem.ullAvailPhys / 1073741824.0);
            return b;
        }

        void InitSymbols() {
            if (g_SymbolsReady) return;
            char exe[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            if (char* slash = std::strrchr(exe, '\\')) *slash = 0;
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
            g_SymbolsReady = SymInitialize(GetCurrentProcess(), exe, TRUE) != FALSE;
        }

        void WriteStack(FILE* f, DWORD threadId, CONTEXT ctx) {
#if defined(_M_X64)
            InitSymbols();
            HANDLE process = GetCurrentProcess();
            HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, FALSE, threadId);
            STACKFRAME64 sf{};
            sf.AddrPC.Offset = ctx.Rip;
            sf.AddrFrame.Offset = ctx.Rbp;
            sf.AddrStack.Offset = ctx.Rsp;
            sf.AddrPC.Mode = sf.AddrFrame.Mode = sf.AddrStack.Mode = AddrModeFlat;
            alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 512];
            // Walk the whole stack (a deep recursion has thousands of frames), then write it with runs of the same
            // frame folded into one line, and at most the first 48 and the last 24 lines
            std::vector<DWORD64> pcs;
            while (pcs.size() < 20000) {
                if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread ? thread : GetCurrentThread(), &sf, &ctx, nullptr,
                                 SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || sf.AddrPC.Offset == 0) break;
                pcs.push_back(sf.AddrPC.Offset);
            }
            auto describe = [&](DWORD64 pc) {
                std::string line = ModuleOffset(pc);
                if (g_SymbolsReady) {
                    auto* sym = (SYMBOL_INFO*)symBuf;
                    std::memset(symBuf, 0, sizeof symBuf);
                    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
                    sym->MaxNameLen = 511;
                    DWORD64 disp = 0;
                    if (SymFromAddr(process, pc, &disp, sym)) {
                        line += "  ";
                        line += sym->Name;
                        IMAGEHLP_LINE64 ln{};
                        ln.SizeOfStruct = sizeof ln;
                        DWORD lineDisp = 0;
                        if (SymGetLineFromAddr64(process, pc, &lineDisp, &ln) && ln.FileName)
                            line += "  (" + std::string(ln.FileName) + ":" + std::to_string(ln.LineNumber) + ")";
                    }
                }
                return line;
            };
            std::vector<std::string> lines;
            for (size_t i = 0; i < pcs.size();) {
                size_t j = i + 1;
                while (j < pcs.size() && pcs[j] == pcs[i]) j++;
                std::string line = "  #" + std::to_string(i) + "  " + describe(pcs[i]);
                if (j - i > 1) line += "  (x" + std::to_string(j - i) + ", the same frame)";
                lines.push_back(std::move(line));
                i = j;
            }
            for (size_t i = 0; i < lines.size(); i++) {
                if (lines.size() > 72 && i == 48) {
                    fprintf(f, "  ... %zu more lines ...\n", lines.size() - 72);
                    i = lines.size() - 24;
                }
                fprintf(f, "%s\n", lines[i].c_str());
            }
            if (thread) CloseHandle(thread);
#else
            (void)threadId; (void)ctx;
            fprintf(f, "  (stack traces are written on x64 only)\n");
#endif
        }

        std::string ReasonFor(const Request& r) {
            if (r.Reason[0]) return r.Reason;
            if (!r.Ex || !r.Ex->ExceptionRecord) return "Unknown";
            const EXCEPTION_RECORD* rec = r.Ex->ExceptionRecord;
            std::string s = CodeName(rec->ExceptionCode);
            char b[128];
            if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
                const char* op = rec->ExceptionInformation[0] == 0 ? "reading" : rec->ExceptionInformation[0] == 1 ? "writing" : "executing";
                snprintf(b, sizeof b, " %s address 0x%llx", op, (unsigned long long)rec->ExceptionInformation[1]);
                s += b;
            }
#if defined(_M_X64)
            else if (rec->ExceptionCode == 0xE06D7363) {
                const std::string t = CppExceptionText(rec);
                if (!t.empty()) s += ": " + t;
            }
#endif
            snprintf(b, sizeof b, " (code 0x%08lx)", rec->ExceptionCode);
            return s + b;
        }

        // On the reporter thread: the dump and the text, then the folder pruned. Returns the .txt path.
        std::string Write(const Request& r) {
            std::string dir = ReportDir();
            if (dir.empty()) return {};
            std::error_code ec;
            fs::create_directories(dir, ec);
            const char* kindName = r.K == Kind::Crash ? "crash" : r.K == Kind::Hang ? "hang" : "report";
            const std::string stem = (fs::path(dir) / (TimeText(true) + "_" + kindName)).generic_string();
            const std::string reason = ReasonFor(r);

            // The minidump: every thread's stack and what it points at, plus module data (globals)
            bool dumped = false;
            HANDLE file = CreateFileA((stem + ".dmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                MINIDUMP_EXCEPTION_INFORMATION mei{};
                mei.ThreadId = r.ThreadId;
                mei.ExceptionPointers = r.Ex;
                mei.ClientPointers = FALSE;
                const auto type = (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithDataSegs |
                                                  MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
                dumped = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, r.Ex ? &mei : nullptr, nullptr, nullptr) != FALSE;
                CloseHandle(file);
                if (!dumped) DeleteFileA((stem + ".dmp").c_str());
            }

            FILE* f = nullptr;
            if (fopen_s(&f, (stem + ".txt").c_str(), "w") != 0 || !f) return {};
            char exe[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            fprintf(f, "MDB Engine %s report\n", kindName);
            fprintf(f, "Reason: %s\n", reason.c_str());
            fprintf(f, "Kind: %s\n", kindName);
            fprintf(f, "Time: %s\n", TimeText(false).c_str());
            fprintf(f, "App: %s\n", g_App.c_str());
            fprintf(f, "Exe: %s\n", exe);
#ifdef _DEBUG
            fprintf(f, "Build: Debug, %s %s\n", __DATE__, __TIME__);
#else
            fprintf(f, "Build: Release, %s %s\n", __DATE__, __TIME__);
#endif
            fprintf(f, "System: %s\n", OsText().c_str());
            fprintf(f, "Thread: %s (id %lu)\n", r.ThreadId == g_MainId ? "main" : "other", r.ThreadId);
            if (r.Ex && r.Ex->ExceptionRecord && r.Ex->ExceptionRecord->ExceptionAddress)
                fprintf(f, "Where: %s\n", ModuleOffset((DWORD64)r.Ex->ExceptionRecord->ExceptionAddress).c_str());
            fprintf(f, "Dump: %s\n", dumped ? (stem + ".dmp").c_str() : "(could not be written)");
            for (const ContextLine& c : g_Context)
                if (c.Key[0] && c.Value[0]) fprintf(f, "%s: %s\n", c.Key, c.Value);

            fprintf(f, "\nStack:\n");
            if (r.Ex && r.Ex->ContextRecord) WriteStack(f, r.ThreadId, *r.Ex->ContextRecord);
            else fprintf(f, "  (none)\n");

            fprintf(f, "\nLast log lines:\n");
            std::vector<LogEntry> lines;
            if (Log::TryHistory(lines, 300)) {
                static const char* levels[] = { "trace", "debug", "info", "warn", "error", "critical", "off" };
                for (const LogEntry& e : lines)
                    fprintf(f, "[%s] %s %s: %s\n", e.Time.c_str(), e.Logger.c_str(), levels[std::clamp(e.Level, 0, 6)], e.Text.c_str());
            }
            else fprintf(f, "  (the log was busy: see the console output)\n");
            fclose(f);
            g_Count++;
            Prune(dir);
            return stem + ".txt";
        }

        void AskToOpen(const std::string& text) {
            if (g_Quiet || text.empty()) return;
            const std::string msg = g_App + " has stopped working.\n\nA crash report was saved to:\n" + text +
                                    "\n\nShow it in Explorer?";
            if (MessageBoxA(nullptr, msg.c_str(), (g_App + " crashed").c_str(), MB_YESNO | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND) == IDYES) {
                std::string p = text;
                std::replace(p.begin(), p.end(), '/', '\\');
                ShellExecuteA(nullptr, "open", "explorer.exe", ("/select,\"" + p + "\"").c_str(), nullptr, SW_SHOWNORMAL);
            }
        }

        // The main thread's stack now (the watchdog)
        void WriteHang(float seconds) {
            if (!g_MainThread || SuspendThread(g_MainThread) == (DWORD)-1) return;
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            const bool got = GetThreadContext(g_MainThread, &ctx) != FALSE;
            // Resumed before writing: suspended inside the heap's lock it would stop the reporter's allocations. A hung
            // thread stays where it is, so its stack is still the one this context points into.
            ResumeThread(g_MainThread);
            if (!got) return;
            EXCEPTION_RECORD rec{};
            rec.ExceptionCode = 0xE0000001;
#if defined(_M_X64)
            rec.ExceptionAddress = (void*)ctx.Rip;
#endif
            EXCEPTION_POINTERS ep{ &rec, &ctx };
            Request r;
            r.K = Kind::Hang;
            r.Ex = &ep;
            r.ThreadId = g_MainId;
            snprintf(r.Reason, sizeof r.Reason, "The main thread hasn't finished a frame for %.0f seconds", seconds);
            const std::string path = Write(r);
            ENGINE_WARN("Hang report written: {}", path);
        }

        DWORD WINAPI ReporterMain(void*) {
            uint64_t lastBeat = 0;
            ULONGLONG lastChange = GetTickCount64();
            bool reported = false;
            for (;;) {
                if (WaitForSingleObject(g_Wake, 250) == WAIT_OBJECT_0) {
                    g_LastReport = Write(g_Req);
                    if (g_Req.K == Kind::Crash) AskToOpen(g_LastReport);
                    SetEvent(g_Done);
                    continue;
                }
                // The watchdog
                const uint64_t beat = g_Beat.load();
                const ULONGLONG now = GetTickCount64();
                if (beat != lastBeat || g_Paused.load() > 0 || IsDebuggerPresent()) { lastBeat = beat; lastChange = now; reported = false; continue; }
                const float limit = g_Hang.load();
                if (beat == 0 || limit <= 0.0f || reported || g_Crashing.load()) continue;
                if ((float)(now - lastChange) / 1000.0f >= limit) { reported = true; WriteHang(limit); }
            }
        }

        // From the thread that crashed: hand over and wait (the reporter may show a message box)
        void ReportFatal(EXCEPTION_POINTERS* ex, const char* reason) {
            if (g_Crashing.exchange(true)) { Sleep(INFINITE); }   // another thread is already reporting
            if (!g_Thread || GetCurrentThreadId() == g_ThreadId) return;   // the reporter itself crashed: just end
            g_Req.K = Kind::Crash;
            g_Req.Ex = ex;
            g_Req.ThreadId = GetCurrentThreadId();
            g_Req.Reason[0] = 0;
            if (reason) strncpy_s(g_Req.Reason, reason, _TRUNCATE);
            SetEvent(g_Wake);
            WaitForSingleObject(g_Done, g_Quiet ? 60000 : INFINITE);
        }

        LONG WINAPI Filter(EXCEPTION_POINTERS* ex) {
            ReportFatal(ex, nullptr);                // the reason is worked out on the reporter (small stack here)
            return EXCEPTION_EXECUTE_HANDLER;        // the process ends with the exception's code
        }

        // Fatal ends that aren't exceptions: a report of the calling thread, then the end
        [[noreturn]] void FatalHere(const char* reason) {
            CONTEXT ctx{};
            RtlCaptureContext(&ctx);
            EXCEPTION_RECORD rec{};
            rec.ExceptionCode = 0xE0000002;
#if defined(_M_X64)
            rec.ExceptionAddress = (void*)ctx.Rip;
#endif
            EXCEPTION_POINTERS ep{ &rec, &ctx };
            ReportFatal(&ep, reason);
            TerminateProcess(GetCurrentProcess(), 3);
            for (;;) {}
        }

        void OnAbort(int) { FatalHere("abort() was called"); }
        void OnTerminate() {
            static char reason[1024];
            snprintf(reason, sizeof reason, "std::terminate was called");
            if (std::exception_ptr e = std::current_exception()) {
                try { std::rethrow_exception(e); }
                catch (const std::exception& x) { snprintf(reason, sizeof reason, "Uncaught C++ exception: %s", x.what()); }
                catch (...) { snprintf(reason, sizeof reason, "Uncaught C++ exception of an unknown type"); }
            }
            FatalHere(reason);
        }
        void OnPureCall() { FatalHere("A pure virtual function was called"); }
        void OnInvalidParameter(const wchar_t* expr, const wchar_t* func, const wchar_t* file, unsigned line, uintptr_t) {
            static char reason[1024];
            if (func && file) snprintf(reason, sizeof reason, "An invalid parameter was passed to %ls (%ls:%u): %ls", func, file, line, expr ? expr : L"");
            else snprintf(reason, sizeof reason, "An invalid parameter was passed to a C runtime function");
            FatalHere(reason);
        }

        struct PureBase {
            PureBase() { Call(); }
            void Call() { Pure(); }
            virtual void Pure() = 0;
            virtual ~PureBase() = default;
        };
        struct PureDerived : PureBase { void Pure() override {} };

#pragma warning(suppress: 4717)              // recursive on all control paths: that is the point
        int Recurse(int n) {
            volatile char pad[4096];
            pad[0] = (char)n;
            pad[4095] = (char)Recurse(n + 1);
            return pad[0] + pad[4095];
        }
    }

    void Install(const char* appName) {
        if (g_Thread) return;
        if (appName && *appName) g_App = appName;
        else {
            char exe[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            g_App = fs::path(exe).stem().string();     // a built game's exe is named after its title
        }
        g_Quiet = !Env("MDB_CRASH_QUIET").empty() || !Env("MDB_TEST_SCRIPT").empty();
        g_TestCrash = Env("MDB_TEST_CRASH");
        if (const std::string h = Env("MDB_HANG_SECONDS"); !h.empty()) g_Hang = (float)std::atof(h.c_str());
        {
            std::string dir = Env("MDB_CRASH_DIR");
            if (dir.empty()) {
                const std::string app = UserDataDir();
                if (!app.empty()) dir = (fs::path(app) / "MDB Engine" / "Crashes").generic_string();
            }
            std::lock_guard<std::mutex> lock(g_DirMutex);
            g_Dir = dir;
        }
        g_MainId = GetCurrentThreadId();
        g_MainThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_MainId);
        g_Wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        g_Done = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        g_Thread = CreateThread(nullptr, 1 << 20, ReporterMain, nullptr, 0, &g_ThreadId);

        SetUnhandledExceptionFilter(Filter);
        signal(SIGABRT, OnAbort);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        std::set_terminate(OnTerminate);
        _set_purecall_handler(OnPureCall);
        _set_invalid_parameter_handler(OnInvalidParameter);
#ifdef _DEBUG
        if (g_Quiet) {      // the Debug CRT's assertion dialogs would wait for a click first: to the debugger output instead
            _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
            _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG);
        }
#endif
        ULONG guarantee = 32 * 1024;                 // room to report a stack overflow from the thread that overflowed
        SetThreadStackGuarantee(&guarantee);
    }

    void SetReportDir(const std::string& dir) {
        if (Env("MDB_CRASH_DIR").empty()) {         // the test hook wins
            std::lock_guard<std::mutex> lock(g_DirMutex);
            g_Dir = dir;
        }
        FindPrevious(ReportDir());
    }

    void SetContext(const char* key, const std::string& value) {
        if (!key) return;
        std::lock_guard<std::mutex> lock(g_ContextMutex);
        ContextLine* slot = nullptr;
        for (ContextLine& c : g_Context) if (std::strcmp(c.Key, key) == 0) { slot = &c; break; }
        if (!slot) for (ContextLine& c : g_Context) if (!c.Key[0]) { slot = &c; break; }
        if (!slot) return;
        if (std::strcmp(slot->Value, value.c_str()) == 0 && slot->Key[0]) return;
        strncpy_s(slot->Value, value.c_str(), _TRUNCATE);
        strncpy_s(slot->Key, key, _TRUNCATE);
    }

    void Heartbeat() {
        g_Beat++;
        if (!g_TestCrash.empty() && ++g_Frames == 60) {
            const std::string kind = g_TestCrash;
            g_TestCrash.clear();
            ENGINE_WARN("MDB_TEST_CRASH: crashing now ({})", kind);
            TestCrash(kind);
        }
    }
    void SetHangSeconds(float seconds) { g_Hang = std::max(seconds, 0.0f); }
    float HangSeconds() { return g_Hang.load(); }
    WatchdogPause::WatchdogPause() { g_Paused++; }
    WatchdogPause::~WatchdogPause() { g_Paused--; }
    uint32_t ReportsThisRun() { return g_Count.load(); }

    std::string WriteReport(const std::string& reason) {
        if (!g_Thread || g_Crashing.load() || GetCurrentThreadId() == g_ThreadId) return {};
        std::lock_guard<std::mutex> lock(g_RequestMutex);
        CONTEXT ctx{};
        RtlCaptureContext(&ctx);
        EXCEPTION_RECORD rec{};
        rec.ExceptionCode = 0xE0000003;
#if defined(_M_X64)
        rec.ExceptionAddress = (void*)ctx.Rip;
#endif
        EXCEPTION_POINTERS ep{ &rec, &ctx };
        g_Req.K = Kind::Report;
        g_Req.Ex = &ep;
        g_Req.ThreadId = GetCurrentThreadId();
        strncpy_s(g_Req.Reason, reason.empty() ? "Report" : reason.c_str(), _TRUNCATE);
        SetEvent(g_Wake);
        if (WaitForSingleObject(g_Done, 60000) != WAIT_OBJECT_0) return {};
        return g_LastReport;
    }

    void TestCrash(const std::string& kind) {
        if (kind == "access") { volatile int* p = nullptr; *p = 1; }
        else if (kind == "abort") std::abort();
        else if (kind == "terminate") std::terminate();
        else if (kind == "exception") throw std::runtime_error("MDB_TEST_CRASH: an exception nobody catches");
        else if (kind == "stack") Recurse(0);
        else if (kind == "divide") { volatile int z = 0; volatile int x = 1 / z; (void)x; }
        else if (kind == "purecall") { PureDerived d; (void)d; }
        else if (kind == "invalid") { char b[2]; strcpy_s(b, sizeof b, "too long for it"); }
        else if (kind == "hang") Sleep((DWORD)((g_Hang.load() + 3.0f) * 1000.0f));
        else ENGINE_WARN("MDB_TEST_CRASH: unknown kind '{}' (access, abort, terminate, exception, stack, divide, purecall, invalid, hang)", kind);
    }

#elif !defined(__EMSCRIPTEN__)   // Linux / macOS: signal handlers, backtrace() and a reporter thread (no minidump)
    namespace {
        enum class Kind { Crash, Hang, Report };
        constexpr int kMaxFrames = 128;

        // What a thread hands to the reporter: its own stack (captured where it happened) and the reason
        struct Request {
            Kind K = Kind::Crash;
            void* Frames[kMaxFrames] = {};
            int Count = 0;
            int Skip = 0;                     // frames of the handler itself at the top
            pid_t Thread = 0;
            char Reason[1024] = {};
        };

        struct ContextLine { char Key[32]; char Value[256]; };
        ContextLine g_Context[16] = {};
        std::mutex g_ContextMutex;

        std::string g_App = "MDB";
        sem_t g_Wake, g_Done, g_HangDone;
        pthread_t g_Thread{}, g_Main{};
        bool g_Started = false;
        pid_t g_MainTid = 0, g_ReporterTid = 0;
        Request g_Req;
        Request g_HangReq;                    // filled by the main thread's SIGUSR2 handler
        std::string g_LastReport;
        std::mutex g_RequestMutex;
        std::atomic<bool> g_Crashing{ false };
        std::atomic<uint64_t> g_Beat{ 0 };
        std::atomic<int> g_Paused{ 0 };
        std::atomic<float> g_Hang{ 20.0f };
        std::atomic<uint32_t> g_Count{ 0 };
        bool g_Quiet = false;
        std::string g_TestCrash;
        uint64_t g_Frames = 0;
        std::vector<char> g_AltStack;

        pid_t ThisThread() {
#ifdef __linux__
            return (pid_t)syscall(SYS_gettid);
#else
            uint64_t id = 0;
            pthread_threadid_np(nullptr, &id);
            return (pid_t)id;
#endif
        }

        std::string TimeText(bool forFile) {
            timeval tv{};
            gettimeofday(&tv, nullptr);
            std::tm tm{};
            const time_t t = tv.tv_sec;
            localtime_r(&t, &tm);
            char b[64];
            if (forFile) snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d-%03d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                                  tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(tv.tv_usec / 1000));
            else snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
            return b;
        }

        std::string OsText() {
            utsname u{};
            uname(&u);
            const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
            double total = 0, avail = 0;
#ifdef __linux__
            std::ifstream mi("/proc/meminfo");
            std::string key;
            double kb = 0;
            std::string unit;
            while (mi >> key >> kb >> unit) {
                if (key == "MemTotal:") total = kb / 1048576.0;
                else if (key == "MemAvailable:") avail = kb / 1048576.0;
            }
#endif
            char b[256];
            snprintf(b, sizeof b, "%s %s (%s), %ld logical processors, %.1f GB memory (%.1f GB free)",
                     u.sysname, u.release, u.machine, cpus, total, avail);
            return b;
        }

        std::string ExePath() {
            std::error_code ec;
#ifdef __linux__
            return fs::read_symlink("/proc/self/exe", ec).string();
#else
            char buf[4096];
            uint32_t size = sizeof buf;
            return _NSGetExecutablePath(buf, &size) == 0 ? std::string(buf) : std::string();
#endif
        }

        // "module(function+0x12) [0x...]" -> demangled "function+0x12 (module)"
        std::string FrameText(const char* raw) {
            std::string s = raw ? raw : "?";
            const size_t open = s.find('('), plus = s.find('+', open == std::string::npos ? 0 : open), close = s.find(')', open == std::string::npos ? 0 : open);
            if (open == std::string::npos || plus == std::string::npos || close == std::string::npos || plus <= open + 1) return s;
            const std::string mangled = s.substr(open + 1, plus - open - 1);
            int status = 0;
            char* name = abi::__cxa_demangle(mangled.c_str(), nullptr, nullptr, &status);
            std::string out = (status == 0 && name ? std::string(name) : mangled) + s.substr(plus, close - plus) + "  (" +
                              fs::path(s.substr(0, open)).filename().string() + ")";
            std::free(name);
            return out;
        }

#ifdef __linux__
        // The executable's load address (dladdr of a function in it)
        void* dladdr_exe_base() {
            static void* base = [] { Dl_info i{}; return dladdr((void*)&dladdr_exe_base, &i) ? i.dli_fbase : nullptr; }();
            return base;
        }

        // A module's function symbols from its ELF symbol table (.symtab: every function, not only the exported ones
        // dladdr / backtrace_symbols see), read once through mmap (only those pages are read: fast even for a 600 MB
        // Debug binary, where addr2line took 17 s a report). Sorted by address; cached per module.
        struct ElfSymbols {
            struct Sym { uintptr_t Addr, Size; const char* Name; };
            std::vector<Sym> Syms;
            void* Map = nullptr;
            size_t MapSize = 0;
            bool Load(const char* path) {
                const int fd = open(path, O_RDONLY | O_CLOEXEC);
                if (fd < 0) return false;
                struct stat st{};
                if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) { close(fd); return false; }
                Map = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
                close(fd);
                if (Map == MAP_FAILED) { Map = nullptr; return false; }
                MapSize = (size_t)st.st_size;
                const uint8_t* base = (const uint8_t*)Map;
                const auto* eh = (const Elf64_Ehdr*)base;
                if (std::memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS64) return false;
                if (eh->e_shoff == 0 || eh->e_shoff + (size_t)eh->e_shnum * sizeof(Elf64_Shdr) > MapSize) return false;
                const auto* sh = (const Elf64_Shdr*)(base + eh->e_shoff);
                for (int pass = 0; pass < 2 && Syms.empty(); pass++)       // .symtab, else .dynsym
                    for (int i = 0; i < eh->e_shnum; i++) {
                        if (sh[i].sh_type != (pass == 0 ? SHT_SYMTAB : SHT_DYNSYM) || sh[i].sh_link >= eh->e_shnum) continue;
                        const Elf64_Shdr& strs = sh[sh[i].sh_link];
                        if (sh[i].sh_offset + sh[i].sh_size > MapSize || strs.sh_offset + strs.sh_size > MapSize) continue;
                        const auto* sym = (const Elf64_Sym*)(base + sh[i].sh_offset);
                        const size_t count = sh[i].sh_size / sizeof(Elf64_Sym);
                        const char* names = (const char*)(base + strs.sh_offset);
                        for (size_t k = 0; k < count; k++)
                            if (ELF64_ST_TYPE(sym[k].st_info) == STT_FUNC && sym[k].st_value && sym[k].st_name < strs.sh_size)
                                Syms.push_back({ (uintptr_t)sym[k].st_value, (uintptr_t)sym[k].st_size, names + sym[k].st_name });
                    }
                std::sort(Syms.begin(), Syms.end(), [](const Sym& x, const Sym& y) { return x.Addr < y.Addr; });
                return !Syms.empty();
            }
            // The function holding a module-relative address (its symbol's offset), null if none
            const Sym* Find(uintptr_t at) const {
                auto it = std::upper_bound(Syms.begin(), Syms.end(), at, [](uintptr_t v, const Sym& s) { return v < s.Addr; });
                if (it == Syms.begin()) return nullptr;
                --it;
                return (it->Size == 0 || at < it->Addr + it->Size) ? &*it : nullptr;
            }
        };
        ElfSymbols* SymbolsOf(const std::string& module) {
            static std::map<std::string, std::unique_ptr<ElfSymbols>> cache;       // (the reporter thread only)
            auto& slot = cache[module];
            if (!slot) { slot = std::make_unique<ElfSymbols>(); slot->Load(module.c_str()); }
            return slot->Syms.empty() ? nullptr : slot.get();
        }
#endif

        // Each frame's text: "function+0x12  (module)", demangled. Linux reads the module's symbol table (every function);
        // elsewhere backtrace_symbols (exported ones only)
        std::vector<std::string> FrameTexts(const Request& r) {
            const int n = r.Count - r.Skip;
            std::vector<std::string> out(std::max(n, 0));
            if (n <= 0) return out;
            char** names = backtrace_symbols(r.Frames + r.Skip, n);
            for (int i = 0; i < n; i++) out[i] = FrameText(names ? names[i] : nullptr);
            std::free(names);
#ifdef __linux__
            for (int i = 0; i < n; i++) {
                Dl_info info{};
                void* pc = r.Frames[r.Skip + i];
                if (!dladdr(pc, &info) || !info.dli_fname || !info.dli_fname[0]) continue;
                // the executable itself: dladdr names it by argv[0], which may be relative
                const std::string module = info.dli_fbase == dladdr_exe_base() ? ExePath() : std::string(info.dli_fname);
                const ElfSymbols* syms = SymbolsOf(module);
                if (!syms) continue;
                // a return address points after the call: look up the byte before (not for the faulting frame)
                const uintptr_t at = (uintptr_t)pc - (uintptr_t)info.dli_fbase - (i > 0 || r.K != Kind::Crash ? 1 : 0);
                const ElfSymbols::Sym* s = syms->Find(at);
                if (!s) continue;
                int status = 0;
                char* dem = abi::__cxa_demangle(s->Name, nullptr, nullptr, &status);
                char off[32];
                std::snprintf(off, sizeof off, "+0x%llx", (unsigned long long)(at + (i > 0 || r.K != Kind::Crash ? 1 : 0) - s->Addr));
                out[i] = std::string(status == 0 && dem ? dem : s->Name) + off + "  (" + fs::path(module).filename().string() + ")";
                std::free(dem);
            }
#endif
            return out;
        }

        void WriteStack(FILE* f, const Request& r, const std::vector<std::string>& texts) {
            if (r.Count <= r.Skip) { fprintf(f, "  (none)\n"); return; }
            int same = 0;
            for (int i = r.Skip; i < r.Count; i++) {
                if (i > r.Skip && r.Frames[i] == r.Frames[i - 1]) { same++; continue; }
                if (same) { fprintf(f, "    (x%d, the same frame)\n", same + 1); same = 0; }
                fprintf(f, "  %2d  %s\n", i - r.Skip, texts[i - r.Skip].c_str());
            }
            if (same) fprintf(f, "    (x%d, the same frame)\n", same + 1);
        }

        std::string Write(const Request& r) {
            std::string dir = ReportDir();
            if (dir.empty()) return {};
            std::error_code ec;
            fs::create_directories(dir, ec);
            const char* kindName = r.K == Kind::Crash ? "crash" : r.K == Kind::Hang ? "hang" : "report";
            std::string stem = (fs::path(dir) / (TimeText(true) + "_" + kindName)).generic_string();
            for (int k = 0; fs::exists(stem + ".txt", ec) && k < 50; k++) {    // one already this millisecond: the next
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                stem = (fs::path(dir) / (TimeText(true) + "_" + kindName)).generic_string();
            }
            const std::vector<std::string> texts = FrameTexts(r);
            FILE* f = std::fopen((stem + ".txt").c_str(), "w");
            if (!f) return {};
            fprintf(f, "MDB Engine %s report\n", kindName);
            fprintf(f, "Reason: %s\n", r.Reason[0] ? r.Reason : "unknown");
            fprintf(f, "Kind: %s\n", kindName);
            fprintf(f, "Time: %s\n", TimeText(false).c_str());
            fprintf(f, "App: %s\n", g_App.c_str());
            fprintf(f, "Exe: %s\n", ExePath().c_str());
#ifdef NDEBUG
            fprintf(f, "Build: Release, %s %s\n", __DATE__, __TIME__);
#else
            fprintf(f, "Build: Debug, %s %s\n", __DATE__, __TIME__);
#endif
            fprintf(f, "System: %s\n", OsText().c_str());
            fprintf(f, "Thread: %s (id %d)\n", r.Thread == g_MainTid ? "main" : "other", (int)r.Thread);
            if (!texts.empty()) fprintf(f, "Where: %s\n", texts[0].c_str());
            fprintf(f, "Dump: (none on this system: the stack below)\n");
            for (const ContextLine& c : g_Context)
                if (c.Key[0] && c.Value[0]) fprintf(f, "%s: %s\n", c.Key, c.Value);
            fprintf(f, "\nStack:\n");
            WriteStack(f, r, texts);
            fprintf(f, "\nLast log lines:\n");
            std::vector<LogEntry> lines;
            if (Log::TryHistory(lines, 300)) {
                static const char* levels[] = { "trace", "debug", "info", "warn", "error", "critical", "off" };
                for (const LogEntry& e : lines)
                    fprintf(f, "[%s] %s %s: %s\n", e.Time.c_str(), e.Logger.c_str(), levels[std::clamp(e.Level, 0, 6)], e.Text.c_str());
            }
            else fprintf(f, "  (the log was busy: see the console output)\n");
            fclose(f);
            g_Count++;
            Prune(dir);
            return stem + ".txt";
        }

        void AskToOpen(const std::string& text) {
            if (g_Quiet || text.empty()) return;
            const std::string folder = fs::path(text).parent_path().string();
            const std::string cmd = "command -v zenity >/dev/null 2>&1 && zenity --question --title='" + g_App +
                " crashed' --text='" + g_App + " has stopped working. A crash report was saved to:\n" + text +
                "\n\nOpen its folder?' 2>/dev/null && xdg-open '" + folder + "' >/dev/null 2>&1";
            if (std::system(cmd.c_str()) != 0) fprintf(stderr, "%s crashed: the report is %s\n", g_App.c_str(), text.c_str());
        }

        bool WaitFor(sem_t& s, int ms) {
            timespec ts{};
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += ms / 1000;
            ts.tv_nsec += (long)(ms % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            while (sem_timedwait(&s, &ts) != 0) if (errno != EINTR) return false;
            return true;
        }

        // The watchdog asks the main thread for its stack with SIGUSR2
        void OnHangSignal(int) {
            g_HangReq.Count = backtrace(g_HangReq.Frames, kMaxFrames);
            g_HangReq.Skip = 2;               // this handler and the signal trampoline
            g_HangReq.Thread = ThisThread();
            sem_post(&g_HangDone);
        }

        void* ReporterMain(void*) {
            g_ReporterTid = ThisThread();
            uint64_t lastBeat = 0;
            auto lastChange = std::chrono::steady_clock::now();
            bool reported = false;
            for (;;) {
                if (WaitFor(g_Wake, 250)) {
                    g_LastReport = Write(g_Req);
                    if (g_Req.K == Kind::Crash) AskToOpen(g_LastReport);
                    sem_post(&g_Done);
                    continue;
                }
                const uint64_t beat = g_Beat.load();
                const auto now = std::chrono::steady_clock::now();
                if (beat != lastBeat || g_Paused.load() > 0) { lastBeat = beat; lastChange = now; reported = false; continue; }
                const float limit = g_Hang.load();
                if (beat == 0 || limit <= 0.0f || reported || g_Crashing.load()) continue;
                if (std::chrono::duration<float>(now - lastChange).count() >= limit) {
                    reported = true;
                    g_HangReq = Request{};
                    g_HangReq.K = Kind::Hang;
                    snprintf(g_HangReq.Reason, sizeof g_HangReq.Reason, "The main thread hasn't finished a frame for %.0f seconds", limit);
                    if (pthread_kill(g_Main, SIGUSR2) == 0 && WaitFor(g_HangDone, 2000)) {
                        const std::string path = Write(g_HangReq);
                        ENGINE_WARN("Hang report written: {}", path);
                    }
                }
            }
            return nullptr;
        }

        // From the thread that crashed: its stack, then hand over and wait
        void ReportFatal(const char* reason, int skip) {
            if (g_Crashing.exchange(true)) { for (;;) pause(); }   // another thread is already reporting
            if (!g_Started || ThisThread() == g_ReporterTid) return;
            g_Req.K = Kind::Crash;
            g_Req.Count = backtrace(g_Req.Frames, kMaxFrames);
            g_Req.Skip = skip;
            g_Req.Thread = ThisThread();
            snprintf(g_Req.Reason, sizeof g_Req.Reason, "%s", reason ? reason : "unknown");
            sem_post(&g_Wake);
            WaitFor(g_Done, g_Quiet ? 60000 : 600000);
        }

        void OnSignal(int sig, siginfo_t* info, void*) {
            char reason[256];
            const char* name = sig == SIGSEGV ? "Access violation (SIGSEGV)" : sig == SIGBUS ? "Bus error (SIGBUS)" :
                               sig == SIGFPE ? (info && (info->si_code == FPE_INTDIV) ? "Integer divide by zero (SIGFPE)" : "Arithmetic error (SIGFPE)") :
                               sig == SIGILL ? "Illegal instruction (SIGILL)" : sig == SIGABRT ? "abort() was called (SIGABRT)" : "Fatal signal";
            if ((sig == SIGSEGV || sig == SIGBUS) && info) snprintf(reason, sizeof reason, "%s at address %p", name, info->si_addr);
            else snprintf(reason, sizeof reason, "%s", name);
            ReportFatal(reason, 2);
            signal(sig, SIG_DFL);             // then the default: the process ends with that signal
            raise(sig);
        }

        void OnTerminate() {
            static char reason[1024];
            snprintf(reason, sizeof reason, "std::terminate was called");
            if (std::exception_ptr e = std::current_exception()) {
                try { std::rethrow_exception(e); }
                catch (const std::exception& x) { snprintf(reason, sizeof reason, "Uncaught C++ exception (%s): %s", typeid(x).name(), x.what()); }
                catch (...) { snprintf(reason, sizeof reason, "Uncaught C++ exception of an unknown type"); }
            }
            ReportFatal(reason, 1);
            signal(SIGABRT, SIG_DFL);
            _exit(3);
        }

        struct PureBase {
            PureBase() { Call(); }
            void Call() { Pure(); }
            virtual void Pure() = 0;
            virtual ~PureBase() = default;
        };
        struct PureDerived : PureBase { void Pure() override {} };

        __attribute__((noinline)) int Recurse(int n) {
            volatile char pad[4096];
            pad[0] = (char)n;
            pad[4095] = (char)Recurse(n + 1);
            return pad[0] + pad[4095];
        }
    }

    void Install(const char* appName) {
        if (g_Started) return;
        if (appName && *appName) g_App = appName;
        else g_App = fs::path(ExePath()).stem().string();
        g_Quiet = !Env("MDB_CRASH_QUIET").empty() || !Env("MDB_TEST_SCRIPT").empty();
        g_TestCrash = Env("MDB_TEST_CRASH");
        if (const std::string h = Env("MDB_HANG_SECONDS"); !h.empty()) g_Hang = (float)std::atof(h.c_str());
        {
            std::string dir = Env("MDB_CRASH_DIR");
            if (dir.empty()) {
                const std::string app = UserDataDir();
                if (!app.empty()) dir = (fs::path(app) / "MDB Engine" / "Crashes").generic_string();
            }
            std::lock_guard<std::mutex> lock(g_DirMutex);
            g_Dir = dir;
        }
        g_Main = pthread_self();
        g_MainTid = ThisThread();
        sem_init(&g_Wake, 0, 0);
        sem_init(&g_Done, 0, 0);
        sem_init(&g_HangDone, 0, 0);
        {   // the reporter: its own 1 MB stack
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 1 << 20);
            g_Started = pthread_create(&g_Thread, &attr, ReporterMain, nullptr) == 0;
            pthread_attr_destroy(&attr);
        }
        // An alternate stack for the handlers, so a stack overflow can still be reported
        g_AltStack.resize(256 * 1024);
        stack_t ss{};
        ss.ss_sp = g_AltStack.data();
        ss.ss_size = g_AltStack.size();
        sigaltstack(&ss, nullptr);
        struct sigaction sa{};
        sa.sa_sigaction = OnSignal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        for (int sig : { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT }) sigaction(sig, &sa, nullptr);
        struct sigaction hang{};
        hang.sa_handler = OnHangSignal;
        sigemptyset(&hang.sa_mask);
        sigaction(SIGUSR2, &hang, nullptr);
        std::set_terminate(OnTerminate);
    }

    void SetReportDir(const std::string& dir) {
        if (Env("MDB_CRASH_DIR").empty()) {
            std::lock_guard<std::mutex> lock(g_DirMutex);
            g_Dir = dir;
        }
        FindPrevious(ReportDir());
    }

    void SetContext(const char* key, const std::string& value) {
        if (!key) return;
        std::lock_guard<std::mutex> lock(g_ContextMutex);
        ContextLine* slot = nullptr;
        for (ContextLine& c : g_Context) if (std::strcmp(c.Key, key) == 0) { slot = &c; break; }
        if (!slot) for (ContextLine& c : g_Context) if (!c.Key[0]) { slot = &c; break; }
        if (!slot) return;
        if (std::strcmp(slot->Value, value.c_str()) == 0 && slot->Key[0]) return;
        snprintf(slot->Value, sizeof slot->Value, "%s", value.c_str());
        snprintf(slot->Key, sizeof slot->Key, "%s", key);
    }

    void Heartbeat() {
        g_Beat++;
        if (!g_TestCrash.empty() && ++g_Frames == 60) {
            const std::string kind = g_TestCrash;
            g_TestCrash.clear();
            ENGINE_WARN("MDB_TEST_CRASH: crashing now ({})", kind);
            TestCrash(kind);
        }
    }
    void SetHangSeconds(float seconds) { g_Hang = std::max(seconds, 0.0f); }
    float HangSeconds() { return g_Hang.load(); }
    WatchdogPause::WatchdogPause() { g_Paused++; }
    WatchdogPause::~WatchdogPause() { g_Paused--; }
    uint32_t ReportsThisRun() { return g_Count.load(); }

    std::string WriteReport(const std::string& reason) {
        if (!g_Started || g_Crashing.load() || ThisThread() == g_ReporterTid) return {};
        std::lock_guard<std::mutex> lock(g_RequestMutex);
        g_Req = Request{};
        g_Req.K = Kind::Report;
        g_Req.Count = backtrace(g_Req.Frames, kMaxFrames);
        g_Req.Skip = 0;                       // (WriteReport itself on top, as on Windows: who asked is the next frame)
        g_Req.Thread = ThisThread();
        snprintf(g_Req.Reason, sizeof g_Req.Reason, "%s", reason.empty() ? "Report" : reason.c_str());
        sem_post(&g_Wake);
        if (!WaitFor(g_Done, 60000)) return {};
        return g_LastReport;
    }

    void TestCrash(const std::string& kind) {
        if (kind == "access") { volatile int* p = nullptr; *p = 1; }
        else if (kind == "abort") std::abort();
        else if (kind == "terminate") std::terminate();
        else if (kind == "exception") throw std::runtime_error("MDB_TEST_CRASH: an exception nobody catches");
        else if (kind == "stack") Recurse(0);
        else if (kind == "divide") { volatile int z = 0; volatile int x = 1 / z; (void)x; }
        else if (kind == "purecall") { PureDerived d; (void)d; }
        else if (kind == "hang") usleep((useconds_t)((g_Hang.load() + 3.0f) * 1000000.0f));
        else ENGINE_WARN("MDB_TEST_CRASH: unknown kind '{}' (access, abort, terminate, exception, stack, divide, purecall, hang)", kind);
    }

#else   // the web: nothing (errors go to the browser console)
    void Install(const char*) {}
    void SetReportDir(const std::string& dir) { { std::lock_guard<std::mutex> lock(g_DirMutex); g_Dir = dir; } FindPrevious(dir); }
    void SetContext(const char*, const std::string&) {}
    void Heartbeat() {}
    void SetHangSeconds(float) {}
    float HangSeconds() { return 0.0f; }
    WatchdogPause::WatchdogPause() {}
    WatchdogPause::~WatchdogPause() {}
    std::string WriteReport(const std::string&) { return {}; }
    uint32_t ReportsThisRun() { return 0; }
    void TestCrash(const std::string&) {}
#endif

} // namespace Engine::CrashHandler
