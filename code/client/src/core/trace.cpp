#include <utils/safe_win32.h>

#include "trace.h"

#include "application.h"

#include <psapi.h>
#include <share.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace AvatarMP::Core {
    namespace {
        std::mutex gTraceMutex;
        // Set while this thread is writing a line: an exception raised then (a bad argument read
        // inside vfprintf) must not try to write through the same lock it holds: the thread waited for
        // itself and every other thread waited for it at its next line, freezing the game
        // (2026-11-21). Such an exception is written straight to trace_emergency.log, without the lock.
        thread_local bool tInTrace = false;

        void EmergencyLine(const char *text) {
            char path[MAX_PATH] {};
            GetTempPathA(MAX_PATH, path);
            std::strncat(path, "avatarmp_trace_emergency.log", MAX_PATH - std::strlen(path) - 1);
            const HANDLE file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return;
            }
            DWORD written = 0;
            WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
            CloseHandle(file);
        }
        std::atomic_int gExceptionsTraced {0};
        std::atomic_uint64_t gExceptionsRaised {0};
        constexpr int kMaxExceptionsTraced = 64;

        void Describe(uintptr_t address, char *out, size_t size) {
            HMODULE module = nullptr;
            char name[MAX_PATH] {"?"};
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(address), &module)) {
                GetModuleBaseNameA(GetCurrentProcess(), module, name, sizeof(name));
            }
            snprintf(out, size, "%s+%llx", name, static_cast<unsigned long long>(address - reinterpret_cast<uintptr_t>(module)));
        }

        // The calls that led there, unwound from the faulting context (up to 24 frames).
        int WalkStack(const CONTEXT *start, uintptr_t *frames, int max) {
            CONTEXT context = *start;
            int count       = 0;
            __try {
                while (count < max && context.Rip) {
                    frames[count++] = context.Rip;
                    DWORD64 imageBase = 0;
                    if (const auto function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr)) {
                        void *handlerData   = nullptr;
                        DWORD64 establisher = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData, &establisher, nullptr);
                    }
                    else {
                        context.Rip = *reinterpret_cast<const DWORD64 *>(context.Rsp);
                        context.Rsp += 8;
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return count;
        }

        void TraceStack(const EXCEPTION_POINTERS *info) {
            uintptr_t frames[24];
            const int count = WalkStack(info->ContextRecord, frames, 24);
            char line[24 * 48] {};
            size_t used = 0;
            for (int i = 1; i < count && used + 48 < sizeof(line); ++i) {
                char one[64];
                Describe(frames[i], one, sizeof(one));
                used += snprintf(line + used, sizeof(line) - used, "%s%s", i > 1 ? " < " : "", one);
            }
            const CONTEXT *c = info->ContextRecord;
            Trace("  stack: %s", line);
            Trace("  registers: rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx r8 %llx r9 %llx", c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->R8, c->R9);
        }

        LONG CALLBACK TraceException(EXCEPTION_POINTERS *info) {
            const auto code = info->ExceptionRecord->ExceptionCode;
            gExceptionsRaised.fetch_add(1, std::memory_order_relaxed);
            // Thread naming and debug output are raised as exceptions all the time.
            if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == 0x4001000A) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            if (gExceptionsTraced.fetch_add(1) >= kMaxExceptionsTraced) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            if (tInTrace) {
                char line[160];
                std::snprintf(line, sizeof(line), "exception %08lx at %p while thread %lu was writing a trace line\r\n", code, info->ExceptionRecord->ExceptionAddress, GetCurrentThreadId());
                EmergencyLine(line);
                uintptr_t frames[24];
                const int count = WalkStack(info->ContextRecord, frames, 24);
                char stack[24 * 48] {};
                size_t used = 0;
                for (int i = 0; i < count && used + 48 < sizeof(stack); ++i) {
                    char one[64];
                    Describe(frames[i], one, sizeof(one));
                    used += snprintf(stack + used, sizeof(stack) - used, "%s%s", i ? " < " : "  stack: ", one);
                }
                std::strncat(stack, "\r\n", sizeof(stack) - std::strlen(stack) - 1);
                EmergencyLine(stack);
                return EXCEPTION_CONTINUE_SEARCH;
            }
            auto *address  = info->ExceptionRecord->ExceptionAddress;
            HMODULE module = nullptr;
            char name[MAX_PATH] {"?"};
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(address), &module)) {
                GetModuleBaseNameA(GetCurrentProcess(), module, name, sizeof(name));
            }
            const auto offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
            Trace("exception %08lx at %p (%s+%llx), info %llx %llx", code, address, name, static_cast<unsigned long long>(offset),
                info->ExceptionRecord->NumberParameters > 0 ? static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[0]) : 0ull,
                info->ExceptionRecord->NumberParameters > 1 ? static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]) : 0ull);
            if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_STACK_OVERFLOW || code == STATUS_HEAP_CORRUPTION) {
                TraceStack(info);
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    } // namespace

    void Trace(const char *format, ...) {
        if (tInTrace) {
            return; // (an exception handler while this thread writes)
        }
        std::lock_guard lock(gTraceMutex);
        tInTrace = true;
        struct Done {
            ~Done() {
                tInTrace = false;
            }
        } done;
        // In the mod's folder, else (a folder Windows keeps read-only) in %TEMP%. Opened once and kept open (an
        // open and a close per line cost up to a millisecond under Proton, under this lock: perf audit 2026-12-09),
        // shared for reading, each line flushed so a crash loses nothing.
        static FILE *file = nullptr;
        static bool failed = false;
        if (!file) {
            if (failed) {
                return;
            }
            file = _fsopen((gProjectPath + "\\trace.log").c_str(), "a", _SH_DENYNO);
            if (!file) {
                char temp[MAX_PATH] {};
                GetTempPathA(MAX_PATH, temp);
                file = _fsopen((std::string(temp) + "avatarmp_trace.log").c_str(), "a", _SH_DENYNO);
            }
            if (!file) {
                failed = true;
                return;
            }
        }
        char line[8192];
        SYSTEMTIME now;
        GetLocalTime(&now);
        int used = std::snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] [tid %lu] ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentThreadId());
        va_list args;
        va_start(args, format);
        const int body = std::vsnprintf(line + used, sizeof(line) - used - 1, format, args);
        va_end(args);
        used = body < 0 ? used : std::min<int>(used + body, static_cast<int>(sizeof(line)) - 2);
        line[used++] = '\n';
        std::fwrite(line, 1, used, file);
        std::fflush(file);
    }

    uint64_t ExceptionsRaised() {
        return gExceptionsRaised.load(std::memory_order_relaxed);
    }

    int WalkStackFrom(const void *context, uintptr_t *frames, int max) {
        return WalkStack(static_cast<const CONTEXT *>(context), frames, max);
    }

    void DescribeAddress(const void *address, char *out, size_t size) {
        HMODULE module = nullptr;
        char name[MAX_PATH] {"?"};
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(address), &module)) {
            GetModuleBaseNameA(GetCurrentProcess(), module, name, sizeof(name));
        }
        snprintf(out, size, "%s+%llx", name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module)));
    }

    void InstallExceptionTrace() {
        AddVectoredExceptionHandler(1, TraceException);
    }
} // namespace AvatarMP::Core
