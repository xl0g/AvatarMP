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
