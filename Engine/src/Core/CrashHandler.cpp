#include "Core/CrashHandler.h"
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
                const std::string app = Env("APPDATA");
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

#else   // not Windows: nothing (the web build reports errors to the browser console)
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
