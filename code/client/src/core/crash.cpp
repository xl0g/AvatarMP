#include <utils/safe_win32.h>

#include "crash.h"

#include "project_path.h"
#include "trace.h"

#include <dbghelp.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace AvatarMP::Core {
    namespace {
        // --- Breadcrumbs ---
        // A ring of the last kCrumbs: a writer takes the next index, marks its entry as being written
        // (sequence 0), fills it and publishes it (sequence = index + 1). A reader takes an entry only
        // if its sequence is the one expected before and after reading it. Racing a writer is only a
        // crumb left out of a report, never a lock held in a crashing process.
        constexpr size_t kCrumbs  = 256;
        constexpr size_t kTagSize = 40;

        struct CrumbEntry {
            std::atomic<uint64_t> sequence {0};
            uint64_t tick;
            uint32_t thread;
            char tag[kTagSize];
            uintptr_t a;
            uintptr_t b;
        };
        CrumbEntry gCrumbs[kCrumbs];
        std::atomic<uint64_t> gCrumbNext {0};

        // One crumb as a line ("<age> ms ago"), if it is still the one at that index.
        bool FormatCrumb(uint64_t index, ULONGLONG now, char *out, size_t size) {
            const CrumbEntry &entry = gCrumbs[index % kCrumbs];
            if (entry.sequence.load(std::memory_order_acquire) != index + 1) {
                return false;
            }
            char tag[kTagSize];
            std::memcpy(tag, entry.tag, kTagSize);
            tag[kTagSize - 1]     = 0;
            const uint64_t tick   = entry.tick;
            const uint32_t thread = entry.thread;
            const uintptr_t a     = entry.a;
            const uintptr_t b     = entry.b;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (entry.sequence.load(std::memory_order_relaxed) != index + 1) {
                return false;
            }
            std::snprintf(out, size, "crumb %llu: %llu ms ago [tid %lu] %s %llx %llx", static_cast<unsigned long long>(index), static_cast<unsigned long long>(now >= tick ? now - tick : 0),
                static_cast<unsigned long>(thread), tag, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
            return true;
        }

        // --- The report ---
        constexpr DWORD kStackOverflow       = 0xC00000FD;
        constexpr DWORD kNoncontinuable      = 0xC0000025;
        constexpr DWORD kHeapCorruption      = 0xC0000374;
        constexpr DWORD kStackBufferOverrun  = 0xC0000409; // __fastfail, /GS
        constexpr DWORD kInvalidCrtParameter = 0xC0000417;
        constexpr int kMaxFrames             = 32;
        constexpr DWORD kDumpWaitMs          = 120000;
        constexpr DWORD kTraceWaitMs         = 5000;

        // A report is final (the unhandled filter: the process goes down) or provisional (a fatal
        // code seen first-chance, a fault in strict mode: some handler may still take it). One
        // final report per process; a few provisional ones, so that one taken by a handler does not
        // leave the real crash without a report.
        constexpr int kMaxProvisional = 3;
        std::atomic_bool gStrict {false};
        std::atomic_bool gReportedFinal {false};
        std::atomic<int> gProvisional {0};
        std::atomic_bool gReportBusy {false}; // one report written at a time
        // The filter that was there before ours (Install), and one set after ours that Poll found
        // in front of us: called in that order, each once (UnhandledFilter).
        std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> gPrevious {nullptr};
        std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> gLater {nullptr};
        thread_local bool tInUnhandled = false;
        // AvatarMP/crashes (or %TEMP%\avatarmp_crashes), made at Install: nothing to build on the
        // faulting thread, which after a stack overflow has almost no stack left.
        char gCrashDir[MAX_PATH] {};

        using MiniDumpWriteDump_t = BOOL(WINAPI *)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
        MiniDumpWriteDump_t gWriteDump = nullptr;

        // The one report of the process. The faulting thread only fills it in: the report thread,
        // made at Install, writes it. One made at the crash could wait forever for the loader lock
        // the faulting thread may hold; after a stack overflow the faulting thread has almost no
        // stack left; and dbghelp documents that the calling thread's own stack comes out wrong.
        // The exception record and context are copied in: after a timed-out wait the faulting
        // thread goes on, and a provisional fault's frame may be reused while the report thread still
        // reads it.
        struct Report {
            EXCEPTION_POINTERS *info;
            EXCEPTION_RECORD record;
            CONTEXT context;
            EXCEPTION_POINTERS pointers;
            DWORD thread;
            ULONGLONG tick;
            SYSTEMTIME time;
            bool final;
            int number;
            char why[128];
            char txt[MAX_PATH];
            char dmp[MAX_PATH];
            BOOL dumped;
            DWORD dumpError;
        };
        Report gReport {};
        HANDLE gReportAsk    = nullptr;
        HANDLE gReportDumped = nullptr; // the .dmp written
        HANDLE gReportTraced = nullptr; // and the .txt and the trace lines
        bool gReportThread   = false;

        const char *BaseName(const char *path) {
            if (!path) {
                return "?";
            }
            const char *name = path;
            for (const char *c = path; *c; ++c) {
                if (*c == '\\' || *c == '/') {
                    name = c + 1;
                }
            }
            return name;
        }

        // A line into the report file (no lock, no allocation: the heap may be what broke).
        void Line(HANDLE file, const char *format, ...) {
            if (file == INVALID_HANDLE_VALUE) {
                return;
            }
            char line[512];
            va_list args;
            va_start(args, format);
            int n = std::vsnprintf(line, sizeof(line) - 2, format, args);
            va_end(args);
            if (n < 0) {
                return;
            }
            if (n > static_cast<int>(sizeof(line)) - 3) {
                n = static_cast<int>(sizeof(line)) - 3;
            }
            line[n++] = '\r';
            line[n++] = '\n';
            DWORD written = 0;
            WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);
        }

        struct Fault {
            unsigned long code;
            void *address;
            unsigned long long info0, info1;
            char where[128];
            uintptr_t frames[kMaxFrames];
            int count;
        };

        void ReadFault(const Report &report, Fault &fault) {
            const EXCEPTION_RECORD *record = report.info ? report.info->ExceptionRecord : nullptr;
            const CONTEXT *context         = report.info ? report.info->ContextRecord : nullptr;
            fault.code                     = record ? record->ExceptionCode : 0;
            fault.address                  = record ? record->ExceptionAddress : nullptr;
            fault.info0                    = record && record->NumberParameters > 0 ? record->ExceptionInformation[0] : 0;
            fault.info1                    = record && record->NumberParameters > 1 ? record->ExceptionInformation[1] : 0;
            DescribeAddress(fault.address, fault.where, sizeof(fault.where));
            fault.count = context ? WalkStackFrom(context, fault.frames, kMaxFrames) : 0;
        }

        // AvatarMP/crashes/<stamp>.txt: the exception, the faulting thread's stack, the crumbs.
        void WriteText(const Report &report, const Fault &fault) {
            const HANDLE file = CreateFileA(report.txt, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return;
            }
            Line(file, "%s", report.why);
            Line(file, "exception %08lx at %p (%s), thread %lu, info %llx %llx", fault.code, fault.address, fault.where, static_cast<unsigned long>(report.thread), fault.info0, fault.info1);
            Line(file, "afop.exe loaded at %p", static_cast<void *>(GetModuleHandleA(nullptr)));
            if (const CONTEXT *c = report.info ? report.info->ContextRecord : nullptr) {
                Line(file, "rip %llx rsp %llx rbp %llx", c->Rip, c->Rsp, c->Rbp);
                Line(file, "rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx", c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi);
                Line(file, "r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx", c->R8, c->R9, c->R10, c->R11, c->R12, c->R13, c->R14, c->R15);
            }
            Line(file, "stack (%d frames, the faulting one first):", fault.count);
            for (int i = 0; i < fault.count; ++i) {
                char one[128];
                DescribeAddress(reinterpret_cast<const void *>(fault.frames[i]), one, sizeof(one));
                Line(file, "  #%02d %s", i, one);
            }
            const uint64_t next  = gCrumbNext.load(std::memory_order_acquire);
            const uint64_t first = next > kCrumbs ? next - kCrumbs : 0;
            Line(file, "breadcrumbs, oldest first (%llu older ones overwritten):", static_cast<unsigned long long>(first));
            for (uint64_t i = first; i < next; ++i) {
                char line[192];
                if (FormatCrumb(i, report.tick, line, sizeof(line))) {
                    Line(file, "  %s", line);
                }
            }
            CloseHandle(file);
        }

        // AvatarMP/crashes/<stamp>.dmp.
        void WriteDump(Report &report) {
            report.dumped    = FALSE;
            report.dumpError = 0;
            if (!gWriteDump) {
                report.dumpError = ERROR_PROC_NOT_FOUND;
                return;
            }
            const HANDLE file = CreateFileA(report.dmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                report.dumpError = GetLastError();
                return;
            }
            MINIDUMP_EXCEPTION_INFORMATION exception {};
            exception.ThreadId          = report.thread;
            exception.ExceptionPointers = report.info;
            exception.ClientPointers    = FALSE;
            // The stacks, the memory they point to, the thread states; not the whole memory (GBs).
            const auto type  = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
            report.dumped    = gWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, report.info ? &exception : nullptr, nullptr, nullptr);
            report.dumpError = report.dumped ? 0 : GetLastError();
            CloseHandle(file);
        }

        // The same in trace.log, last: its lock may be held by a thread stopped in the middle of
        // a line.
        void TraceReport(const Report &report, const Fault &fault) {
            Trace("crash: %s: exception %08lx at %p (%s), info %llx %llx; report %s", report.why, fault.code, fault.address, fault.where, fault.info0, fault.info1, report.txt);
            Trace("crash: minidump %s: %s (error %08lx)", report.dmp, report.dumped ? "written" : "FAILED", static_cast<unsigned long>(report.dumpError));
            char stack[kMaxFrames * 48] {};
            size_t used = 0;
            for (int i = 0; i < fault.count && used + 48 < sizeof(stack); ++i) {
                char one[64];
                DescribeAddress(reinterpret_cast<const void *>(fault.frames[i]), one, sizeof(one));
                const int n = std::snprintf(stack + used, sizeof(stack) - used, "%s%s", i ? " < " : "", one);
                if (n < 0) {
                    break;
                }
                used += static_cast<size_t>(n);
            }
            Trace("crash: stack: %s", stack);
            const uint64_t next  = gCrumbNext.load(std::memory_order_acquire);
            const uint64_t first = next > kCrumbs ? next - kCrumbs : 0;
            Trace("crash: breadcrumbs, oldest first:");
            for (uint64_t i = first; i < next; ++i) {
                char line[192];
                if (FormatCrumb(i, report.tick, line, sizeof(line))) {
                    Trace("  %s", line);
                }
            }
        }

        void WriteTrace(const Report &report, const Fault &fault) {
            __try {
                TraceReport(report, fault);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        // <dir>\<stamp>-<pid>[-<n>].txt/.dmp: two clients in one folder never share a name.
        void NameFiles(Report &report) {
            const SYSTEMTIME &t = report.time;
            char suffix[24] {};
            if (!report.final) {
                std::snprintf(suffix, sizeof(suffix), "-p%d", report.number);
            }
            const unsigned long pid = GetCurrentProcessId();
            std::snprintf(report.txt, sizeof(report.txt), "%s\\%04u%02u%02u-%02u%02u%02u-%lu%s.txt", gCrashDir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, pid, suffix);
            std::snprintf(report.dmp, sizeof(report.dmp), "%s\\%04u%02u%02u-%02u%02u%02u-%lu%s.dmp", gCrashDir, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, pid, suffix);
        }

        void WriteDumpGuarded(Report &report) {
            __try {
                WriteDump(report);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        // The rest after the dump: ReadFault and WriteText name modules (the loader lock), which
        // a faulting thread inside a DllMain holds; the dump does not wait for them.
        void WriteTextGuarded(Report &report, Fault &fault) {
            __try {
                ReadFault(report, fault);
                WriteText(report, fault);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        void WriteAll(Report &report, HANDLE dumped, HANDLE traced) {
            NameFiles(report);
            WriteDumpGuarded(report);
            if (dumped) {
                SetEvent(dumped);
            }
            Fault fault {};
            WriteTextGuarded(report, fault);
            WriteTrace(report, fault);
            if (traced) {
                SetEvent(traced);
            }
        }

        DWORD WINAPI ReportThread(void *) {
            for (;;) {
                if (WaitForSingleObject(gReportAsk, INFINITE) != WAIT_OBJECT_0) {
                    return 0;
                }
                WriteAll(gReport, gReportDumped, gReportTraced);
                gReportBusy.store(false);
            }
        }

        // One final report per process, up to kMaxProvisional provisional ones. The faulting thread
        // only copies (no formatting: little stack after an overflow) and waits for the report
        // thread (inline without one).
        void WriteReport(EXCEPTION_POINTERS *info, const char *why, bool final) {
            if (final ? gReportedFinal.load() : gProvisional.load() >= kMaxProvisional) {
                return;
            }
            // Another report being written (two threads faulting at once): this one is left out.
            if (gReportBusy.exchange(true)) {
                return;
            }
            if (final) {
                gReportedFinal.store(true);
            }
            const int number = final ? 0 : gProvisional.fetch_add(1) + 1;
            gReport.info     = nullptr;
            if (info && info->ExceptionRecord) {
                gReport.record = *info->ExceptionRecord;
                gReport.record.ExceptionRecord = nullptr; // a chained record is not copied
                gReport.pointers.ExceptionRecord = &gReport.record;
                gReport.pointers.ContextRecord   = nullptr;
                if (info->ContextRecord) {
                    gReport.context                = *info->ContextRecord;
                    gReport.pointers.ContextRecord = &gReport.context;
                }
                gReport.info = &gReport.pointers;
            }
            gReport.thread = GetCurrentThreadId();
            gReport.tick   = GetTickCount64();
            gReport.final  = final;
            gReport.number = number;
            GetLocalTime(&gReport.time);
            size_t i = 0;
            for (; why && why[i] && i + 1 < sizeof(gReport.why); ++i) {
                gReport.why[i] = why[i];
            }
            gReport.why[i] = 0;
            if (gReportThread) {
                // Signals left by the last report's thread after its waiter gave up.
                ResetEvent(gReportDumped);
                ResetEvent(gReportTraced);
                SetEvent(gReportAsk);
                if (WaitForSingleObject(gReportDumped, kDumpWaitMs) == WAIT_OBJECT_0) {
                    WaitForSingleObject(gReportTraced, kTraceWaitMs);
                }
                // On a timeout gReportBusy stays set: the report thread still owns gReport.
                return;
            }
            WriteAll(gReport, nullptr, nullptr);
            gReportBusy.store(false);
        }

        // Fatal whether or not a handler takes it: the process is going down (or should, after a
        // heap corruption or a stack overflow). C++ throws are non-continuable too: left out, as is
        // anything not an error status (0xC...).
        bool IsFatal(const EXCEPTION_RECORD *record) {
            switch (record->ExceptionCode) {
            case kStackOverflow:
            case kNoncontinuable:
            case kHeapCorruption:
            case kStackBufferOverrun:
            case kInvalidCrtParameter: return true;
            default: break;
            }
            return (record->ExceptionFlags & EXCEPTION_NONCONTINUABLE) != 0 && (record->ExceptionCode & 0xF0000000u) == 0xC0000000u;
        }

        LONG CALLBACK FatalVectored(EXCEPTION_POINTERS *info) {
            if (info && info->ExceptionRecord && IsFatal(info->ExceptionRecord)) {
                WriteReport(info, "fatal exception (first chance: a handler may still take it)", false);
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }

        // Ours, then the one set after ours (gLater), then the one before ours (gPrevious). A later
        // filter that chains back to us (it saved ours when it was set) re-enters here: then the
        // one before ours runs, so the chain ends where it would have without us.
        LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS *info) {
            const LPTOP_LEVEL_EXCEPTION_FILTER previous = gPrevious.load();
            if (tInUnhandled) {
                return previous ? previous(info) : EXCEPTION_CONTINUE_SEARCH;
            }
            tInUnhandled = true;
            WriteReport(info, "unhandled exception", true);
            const LPTOP_LEVEL_EXCEPTION_FILTER later = gLater.load();
            const LONG result                        = later ? later(info) : (previous ? previous(info) : EXCEPTION_CONTINUE_SEARCH);
            tInUnhandled                             = false;
            return result;
        }
    } // namespace

    void Crumb(const char *tag, uintptr_t a, uintptr_t b) {
        const uint64_t index = gCrumbNext.fetch_add(1, std::memory_order_relaxed);
        CrumbEntry &entry    = gCrumbs[index % kCrumbs];
        entry.sequence.store(0, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        entry.tick   = GetTickCount64();
        entry.thread = GetCurrentThreadId();
        size_t i     = 0;
        for (; tag && tag[i] && i + 1 < kTagSize; ++i) {
            entry.tag[i] = tag[i];
        }
        entry.tag[i] = 0;
        entry.a      = a;
        entry.b      = b;
        entry.sequence.store(index + 1, std::memory_order_release);
    }

    int ExceptFilter(void *exceptionPointers, const char *file, int line) {
        auto *info                     = static_cast<EXCEPTION_POINTERS *>(exceptionPointers);
        const EXCEPTION_RECORD *record = info ? info->ExceptionRecord : nullptr;
        char tag[kTagSize];
        std::snprintf(tag, sizeof(tag), "except %s:%d", BaseName(file), line);
        Crumb(tag, record ? record->ExceptionCode : 0, record ? reinterpret_cast<uintptr_t>(record->ExceptionAddress) : 0);
        if (!gStrict.load(std::memory_order_relaxed)) {
            return EXCEPTION_EXECUTE_HANDLER;
        }
        char why[128];
        std::snprintf(why, sizeof(why), "strict mode: fault in a guarded call (%s:%d)", BaseName(file), line);
        WriteReport(info, why, false);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    void SetStrictMode(bool on) {
        gStrict.store(on, std::memory_order_relaxed);
    }

    namespace Crash {
        void Install() {
            static bool installed = false;
            if (installed) {
                return;
            }
            installed = true;
            if (!gProjectPath.empty()) {
                std::snprintf(gCrashDir, sizeof(gCrashDir), "%s\\crashes", gProjectPath.c_str());
            }
            else {
                char temp[MAX_PATH] {};
                GetTempPathA(MAX_PATH, temp);
                std::snprintf(gCrashDir, sizeof(gCrashDir), "%savatarmp_crashes", temp);
            }
            CreateDirectoryA(gCrashDir, nullptr);
            // By name: the game ships its own beside afop.exe, found first (Wine's builtin otherwise).
            // Loaded now, not at the crash: LoadLibrary takes the loader lock.
            char dbghelpPath[MAX_PATH] {"NOT loaded"};
            if (const HMODULE dbghelp = LoadLibraryA("dbghelp.dll")) {
                gWriteDump = reinterpret_cast<MiniDumpWriteDump_t>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
                GetModuleFileNameA(dbghelp, dbghelpPath, MAX_PATH);
            }
            gReportAsk    = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            gReportDumped = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            gReportTraced = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            if (gReportAsk && gReportDumped && gReportTraced) {
                if (const HANDLE thread = CreateThread(nullptr, 256 * 1024, &ReportThread, nullptr, 0, nullptr)) {
                    gReportThread = true;
                    CloseHandle(thread);
                }
            }
            // Last in the chain: the exception trace (trace.cpp) writes its line first.
            AddVectoredExceptionHandler(0, &FatalVectored);
            gPrevious.store(SetUnhandledExceptionFilter(&UnhandledFilter));
            Trace("crash: reports to %s; dbghelp %s, MiniDumpWriteDump %s, report thread %s", gCrashDir, dbghelpPath, gWriteDump ? "found" : "NOT found", gReportThread ? "up" : "NOT up");
        }

        void Poll() {
            static ULONGLONG polledAt = 0;
            const ULONGLONG now       = GetTickCount64();
            if (now - polledAt < 1000) {
                return;
            }
            polledAt = now;
            const LPTOP_LEVEL_EXCEPTION_FILTER previous = SetUnhandledExceptionFilter(&UnhandledFilter);
            if (previous == &UnhandledFilter) {
                return;
            }
            // Set after ours: it runs after ours; the one before ours (gPrevious) keeps its place.
            gLater.store(previous);
            static int traced = 0;
            if (traced < 4) {
                ++traced;
                char where[128];
                DescribeAddress(reinterpret_cast<const void *>(previous), where, sizeof(where));
                Trace("crash: the unhandled exception filter was replaced by %s: ours is in front again, it runs after ours", where);
            }
        }
    } // namespace Crash
} // namespace AvatarMP::Core
