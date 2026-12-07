#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Crash reports (Windows; elsewhere every call does nothing and Reports() is empty).
//
// Install() (EntryPoint.h, first thing in main) starts a reporter thread and catches what would end the process
// without a word: unhandled SEH exceptions (access violations, stack overflow, an uncaught C++ exception), abort(),
// std::terminate, invalid CRT parameters and pure virtual calls. The crashing thread only hands its context to the
// reporter (a thread whose stack overflowed can't do much more) and waits; the reporter writes into ReportDir():
//   <stamp>_<kind>.dmp   a minidump (threads, stacks, referenced memory): open it in Visual Studio beside the build's
//                        PDB files to see the crash in the debugger
//   <stamp>_<kind>.txt   the reason, the faulting module + offset, a stack trace with function names (when the
//                        PDBs are beside the exe: Release builds make them too), the system, GPU and the app's
//                        context (SetContext: project, scene, play state...), and the last 300 log lines
// then (a crash) asks "open the folder?" unless quiet (MDB_CRASH_QUIET=1, or a test script runs) and ends the
// process. kind = crash, hang (the watchdog) or report (WriteReport, the process goes on). The folder keeps the newest
// MaxReports reports.
//
// Watchdog: Heartbeat() each frame (Application). When the main thread hasn't beaten for HangSeconds (20; 0 = off;
// MDB_HANG_SECONDS), the reporter writes a hang report with the main thread's stack, once per hang, and the process
// goes on. Not while a debugger is attached, before the first frame, or inside a WatchdogPause (a modal shell dialog).
//
// Test hooks: MDB_CRASH_DIR=<folder> (the report folder, wins over SetReportDir), MDB_TEST_CRASH=access|abort|
// terminate|exception|stack|divide|purecall|invalid (crash that way at the 60th frame) or hang (stop for
// HangSeconds + 3 s, then go on).
namespace Engine::CrashHandler {

    void Install(const char* appName = nullptr);   // nullptr: the exe's name
    // Where reports go (the apps: %APPDATA%/<title>/Crashes). Also finds a report the last run left (PreviousCrash).
    void SetReportDir(const std::string& dir);
    std::string ReportDir();
    // A line in every report ("Scene: village.json"); empty value = removed. Up to 16 keys, values clipped to 255 chars.
    void SetContext(const char* key, const std::string& value);

    void Heartbeat();
    void SetHangSeconds(float seconds);
    float HangSeconds();
    struct WatchdogPause {
        WatchdogPause();
        ~WatchdogPause();
        WatchdogPause(const WatchdogPause&) = delete;
        WatchdogPause& operator=(const WatchdogPause&) = delete;
    };

    // A report of the calling thread now, without crashing (scripts' crash.report, asserts worth a dump).
    // Returns the .txt path, "" when there is no handler.
    std::string WriteReport(const std::string& reason);

    struct ReportInfo {
        std::string Text;          // the .txt path
        std::string Dump;          // the .dmp path ("" if it couldn't be written)
        std::string Kind;          // crash, hang, report
        std::string Reason;
        std::string Time;          // "2026-12-07 13:05:42"
    };
    std::vector<ReportInfo> Reports();     // newest first
    // The newest crash / hang report written after the last run started (found by SetReportDir), else ""
    std::string PreviousCrash();
    uint32_t ReportsThisRun();
    constexpr int MaxReports = 10;

    void TestCrash(const std::string& kind);
}
