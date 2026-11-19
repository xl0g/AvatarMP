#include <utils/safe_win32.h>

#include "trace.h"

#include "application.h"

#include <psapi.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace AvatarMP::Core {
    namespace {
        std::mutex gTraceMutex;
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
        std::lock_guard lock(gTraceMutex);
        // In the mod's folder, else (a folder Windows keeps read-only) in %TEMP%.
        static std::string path;
        if (path.empty()) {
            path = gProjectPath + "\\trace.log";
            FILE *probe = nullptr;
            if (fopen_s(&probe, path.c_str(), "a") != 0 || !probe) {
                char temp[MAX_PATH] {};
                GetTempPathA(MAX_PATH, temp);
                path = std::string(temp) + "avatarmp_trace.log";
            }
            else {
                fclose(probe);
            }
        }
        FILE *file = nullptr;
        if (fopen_s(&file, path.c_str(), "a") != 0 || !file) {
            return;
        }
        SYSTEMTIME now;
        GetLocalTime(&now);
        fprintf(file, "[%02d:%02d:%02d.%03d] [tid %lu] ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentThreadId());
        va_list args;
        va_start(args, format);
        vfprintf(file, format, args);
        va_end(args);
        fputc('\n', file);
        fclose(file);
    }

    uint64_t ExceptionsRaised() {
        return gExceptionsRaised.load(std::memory_order_relaxed);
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
