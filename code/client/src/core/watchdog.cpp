#include <utils/safe_win32.h>

#include "watchdog.h"

#include "application.h"
#include "trace.h"

#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <thread>

namespace AvatarMP::Core::Watchdog {
    namespace {
        std::atomic<ULONGLONG> gLastBeat {0};
        std::atomic<ULONGLONG> gLastServerBeat {0};
        constexpr ULONGLONG kServerStallMs = 8000;
        std::atomic_bool gStarted {false};
        constexpr ULONGLONG kFrozenMs   = 5000;
        constexpr int kMaxThreads       = 256;
        constexpr int kFramesPerThread  = 24;

        struct ThreadStack {
            DWORD id;
            int count;
            uintptr_t frames[kFramesPerThread];
        };
        ThreadStack gStacks[kMaxThreads];

        int TakeStacks(DWORD self) {
            const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snapshot == INVALID_HANDLE_VALUE) {
                return 0;
            }
            THREADENTRY32 entry {};
            entry.dwSize = sizeof(entry);
            int taken    = 0;
            const DWORD process = GetCurrentProcessId();
            for (BOOL ok = Thread32First(snapshot, &entry); ok && taken < kMaxThreads; ok = Thread32Next(snapshot, &entry)) {
                if (entry.th32OwnerProcessID != process || entry.th32ThreadID == self) {
                    continue;
                }
                const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
                if (!thread) {
                    continue;
                }
                ThreadStack &stack = gStacks[taken];
                stack.id           = entry.th32ThreadID;
                stack.count        = 0;
                if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
                    alignas(16) CONTEXT context {};
                    context.ContextFlags = CONTEXT_FULL;
                    if (GetThreadContext(thread, &context)) {
                        stack.count = WalkStackFrom(&context, stack.frames, kFramesPerThread);
                    }
                    ResumeThread(thread);
                    ++taken;
                }
                CloseHandle(thread);
            }
            CloseHandle(snapshot);
            return taken;
        }

        void Write(int taken, ULONGLONG frozenFor, const char *kind = "freeze", const char *what = "main loop") {
            SYSTEMTIME now;
            GetLocalTime(&now);
            char path[MAX_PATH];
            std::snprintf(path, sizeof(path), "%s\\%s_%02u%02u%02u.log", gProjectPath.c_str(), kind, now.wHour, now.wMinute, now.wSecond);
            const HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return;
            }
            char line[256];
            DWORD written = 0;
            int n = std::snprintf(line, sizeof(line), "%s silent for %llu ms; %d threads\r\n", what, static_cast<unsigned long long>(frozenFor), taken);
            WriteFile(file, line, n, &written, nullptr);
            for (int t = 0; t < taken; ++t) {
                n = std::snprintf(line, sizeof(line), "thread %lu:\r\n", gStacks[t].id);
                WriteFile(file, line, n, &written, nullptr);
                for (int f = 0; f < gStacks[t].count; ++f) {
                    char where[96];
                    DescribeAddress(reinterpret_cast<const void *>(gStacks[t].frames[f]), where, sizeof(where));
                    n = std::snprintf(line, sizeof(line), "   %s\r\n", where);
                    WriteFile(file, line, n, &written, nullptr);
                }
            }
            CloseHandle(file);
        }

        void Watch() {
            bool dumped = false, serverDumped = false;
            for (;;) {
                Sleep(1000);
                const ULONGLONG last = gLastBeat.load();
                const ULONGLONG now  = GetTickCount64();
                const ULONGLONG server = gLastServerBeat.load();
                if (server && last && now - last < kFrozenMs && now - server >= kServerStallMs) {
                    if (!serverDumped) {
                        serverDumped    = true;
                        const int taken = TakeStacks(GetCurrentThreadId());
                        Write(taken, now - server, "server_stall", "game server tick");
                        Trace("watchdog: the game server's tick stopped %llu ms ago: stacks in server_stall_*.log", static_cast<unsigned long long>(now - server));
                    }
                }
                else if (server && now - server < kServerStallMs) {
                    serverDumped = false;
                }
                if (!last || now - last < kFrozenMs) {
                    dumped = false;
                    continue;
                }
                if (dumped) {
                    continue;
                }
                dumped          = true;
                const int taken = TakeStacks(GetCurrentThreadId());
                Write(taken, now - last);
            }
        }
    } // namespace

    void Start() {
        if (gStarted.exchange(true)) {
            return;
        }
        std::thread(Watch).detach();
    }

    void Beat() {
        gLastBeat = GetTickCount64();
    }

    void ServerBeat() {
        gLastServerBeat = GetTickCount64();
    }
} // namespace AvatarMP::Core::Watchdog
