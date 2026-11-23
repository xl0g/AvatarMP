#include <utils/safe_win32.h>

#include "call_trace.h"

#include "application.h"
#include "trace.h"

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

namespace AvatarMP::Core::CallTrace {
    namespace {
        constexpr uint32_t kLoggedPerFunction = 400;
        constexpr size_t kStubSize            = 128;

        struct Function {
            uintptr_t target = 0;
            std::string name;
            void *trampoline = nullptr; // read by the stub (mov rax, [slot])
            uint8_t *stub    = nullptr;
            bool enabled     = false;
            std::atomic<uint32_t> calls {0};
        };

        // Functions are never removed once hooked (their stubs may still be on a stack); a new start
        // reuses them by address. A fixed array: stubs read it from any thread while one is added.
        constexpr size_t kMaxFunctions = 1024;
        Function *gFunctions[kMaxFunctions] {};
        std::atomic<size_t> gFunctionCount {0};
        std::mutex gFileMutex;
        FILE *gFile = nullptr;
        std::string gLastCommand;
        // "filter <hex>...": only calls with one of these values in rcx/rdx/r8/r9 are logged (an
        // entity whose writers are wanted, among the calls for every other one).
        constexpr size_t kMaxFilter = 8;
        std::atomic<uint64_t> gFilter[kMaxFilter] {};
        std::atomic<size_t> gFilterCount {0};
        ULONGLONG gPolledAt = 0;
        uintptr_t gBase     = 0;

        void Describe(uintptr_t address, char *out, size_t size) {
            HMODULE module = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(address), &module)) {
                std::snprintf(out, size, "%s+%llx", module == reinterpret_cast<HMODULE>(gBase) ? "afop" : "mod", static_cast<unsigned long long>(address - reinterpret_cast<uintptr_t>(module)));
                return;
            }
            std::snprintf(out, size, "%p", reinterpret_cast<void *>(address));
        }

        // Called by every stub. regs: [0] r9, [1] r8, [2] rdx, [3] rcx, [4] return address.
        void __fastcall LogCall(uint64_t index, const uint64_t *regs) {
            Function *function = gFunctions[index];
            if (const size_t filters = gFilterCount.load(std::memory_order_relaxed)) {
                bool match = false;
                for (size_t f = 0; f < filters && !match; ++f) {
                    const uint64_t want = gFilter[f].load(std::memory_order_relaxed);
                    match = regs[0] == want || regs[1] == want || regs[2] == want || regs[3] == want;
                }
                if (!match) {
                    return;
                }
            }
            const uint32_t n   = function->calls.fetch_add(1, std::memory_order_relaxed);
            if (n >= kLoggedPerFunction) {
                return;
            }
            char caller[64];
            Describe(regs[4], caller, sizeof(caller));
            // Three frames above the caller, for callers that are shared helpers.
            void *frames[6] {};
            const USHORT got = RtlCaptureStackBackTrace(2, 6, frames, nullptr);
            char above[200] {};
            size_t used = 0;
            for (USHORT f = 1; f < got && f < 4 && used + 40 < sizeof(above); ++f) {
                char one[48];
                Describe(reinterpret_cast<uintptr_t>(frames[f]), one, sizeof(one));
                used += std::snprintf(above + used, sizeof(above) - used, " < %s", one);
            }
            SYSTEMTIME now;
            GetLocalTime(&now);
            std::lock_guard lock(gFileMutex);
            if (!gFile) {
                return;
            }
            std::fprintf(gFile, "[%02u:%02u:%02u.%03u] [tid %lu] %s #%u rcx %llx rdx %llx r8 %llx r9 %llx from %s%s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentThreadId(),
                function->name.c_str(), n + 1, static_cast<unsigned long long>(regs[3]), static_cast<unsigned long long>(regs[2]), static_cast<unsigned long long>(regs[1]),
                static_cast<unsigned long long>(regs[0]), caller, above);
        }

        // The entry stub: saves the argument registers (and xmm0-3), calls LogCall(index, regs),
        // restores them and jumps to the trampoline, so the function runs as if called directly.
        uint8_t *MakeStub(uint64_t index, void **trampolineSlot) {
            auto *code = static_cast<uint8_t *>(VirtualAlloc(nullptr, kStubSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!code) {
                return nullptr;
            }
            uint8_t *p     = code;
            const auto put = [&p](std::initializer_list<uint8_t> bytes) {
                for (const uint8_t b : bytes) {
                    *p++ = b;
                }
            };
            const auto put64 = [&p](uint64_t value) {
                std::memcpy(p, &value, 8);
                p += 8;
            };
            put({0x51, 0x52, 0x41, 0x50, 0x41, 0x51});                // push rcx, rdx, r8, r9
            put({0x48, 0x83, 0xEC, 0x68});                            // sub rsp, 0x68 (shadow 0x20, xmm 0x40, align 8)
            put({0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20});                // movdqu [rsp+0x20], xmm0
            put({0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x30});                // movdqu [rsp+0x30], xmm1
            put({0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x40});                // movdqu [rsp+0x40], xmm2
            put({0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x50});                // movdqu [rsp+0x50], xmm3
            put({0x48, 0xB9});                                        // mov rcx, index
            put64(index);
            put({0x48, 0x8D, 0x54, 0x24, 0x68});                      // lea rdx, [rsp+0x68] (the pushed registers)
            put({0x48, 0xB8});                                        // mov rax, LogCall
            put64(reinterpret_cast<uint64_t>(&LogCall));
            put({0xFF, 0xD0});                                        // call rax
            put({0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20});                // movdqu xmm0, [rsp+0x20]
            put({0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x30});                // movdqu xmm1, [rsp+0x30]
            put({0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x40});                // movdqu xmm2, [rsp+0x40]
            put({0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x50});                // movdqu xmm3, [rsp+0x50]
            put({0x48, 0x83, 0xC4, 0x68});                            // add rsp, 0x68
            put({0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});                // pop r9, r8, rdx, rcx
            put({0x48, 0xA1});                                        // mov rax, [trampoline slot]
            put64(reinterpret_cast<uint64_t>(trampolineSlot));
            put({0xFF, 0xE0});                                        // jmp rax
            FlushInstructionCache(GetCurrentProcess(), code, kStubSize);
            return code;
        }

        Function *FindOrHook(uintptr_t target, const std::string &name) {
            const size_t count = gFunctionCount.load();
            for (size_t i = 0; i < count; ++i) {
                Function *function = gFunctions[i];
                if (function->target == target) {
                    function->name = name;
                    return function;
                }
            }
            if (count >= kMaxFunctions) {
                return nullptr;
            }
            auto *function   = new Function();
            function->target = target;
            function->name   = name;
            const uint64_t index = count;
            gFunctions[index]    = function;
            gFunctionCount       = count + 1;
            function->stub = MakeStub(index, &function->trampoline);
            if (!function->stub) {
                return nullptr;
            }
            const MH_STATUS status = MH_CreateHook(reinterpret_cast<void *>(target), function->stub, &function->trampoline);
            if (status != MH_OK) {
                Trace("calltrace: %s at %p not hooked (MinHook %d)", name.c_str(), reinterpret_cast<void *>(target), static_cast<int>(status));
                return nullptr;
            }
            return function;
        }

        void Stop() {
            uint32_t hooked = 0;
            const size_t count = gFunctionCount.load();
            for (size_t i = 0; i < count; ++i) {
                Function *function = gFunctions[i];
                if (function->enabled) {
                    MH_DisableHook(reinterpret_cast<void *>(function->target));
                    function->enabled = false;
                    ++hooked;
                }
            }
            std::lock_guard lock(gFileMutex);
            if (!gFile) {
                return;
            }
            std::fprintf(gFile, "== stop: calls per function\n");
            for (size_t i = 0; i < count; ++i) {
                const Function *function = gFunctions[i];
                std::fprintf(gFile, "   %-48s %u\n", function->name.c_str(), function->calls.load());
            }
            std::fclose(gFile);
            gFile = nullptr;
            Trace("calltrace: stopped (%u functions unhooked)", hooked);
        }

        void Start(const std::string &set) {
            Stop();
            const std::string path = gProjectPath + "\\trace_sets\\" + set + ".txt";
            std::ifstream in(path);
            if (!in) {
                Trace("calltrace: no set %s", path.c_str());
                return;
            }
            {
                std::lock_guard lock(gFileMutex);
                gFile = std::fopen((gProjectPath + "\\calltrace.log").c_str(), "a");
                if (gFile) {
                    std::fprintf(gFile, "== start %s\n", set.c_str());
                }
            }
            std::string line;
            uint32_t enabled = 0, failed = 0;
            while (std::getline(in, line)) {
                if (const auto hash = line.find('#'); hash != std::string::npos) {
                    line.resize(hash);
                }
                std::istringstream fields(line);
                std::string rvaText, name;
                if (!(fields >> rvaText)) {
                    continue;
                }
                fields >> name;
                uintptr_t rva = 0;
                try {
                    rva = static_cast<uintptr_t>(std::stoull(rvaText, nullptr, 16));
                }
                catch (...) {
                    ++failed;
                    continue;
                }
                // Absolute addresses (0x14...) are taken as RVAs from the image base.
                if (rva >= 0x140000000ull) {
                    rva -= 0x140000000ull;
                }
                Function *function = FindOrHook(gBase + rva, name.empty() ? rvaText : name);
                if (!function) {
                    ++failed;
                    continue;
                }
                function->calls = 0;
                if (MH_EnableHook(reinterpret_cast<void *>(function->target)) == MH_OK) {
                    function->enabled = true;
                    ++enabled;
                }
                else {
                    ++failed;
                }
            }
            Trace("calltrace: set %s started, %u functions hooked, %u failed", set.c_str(), enabled, failed);
        }
    } // namespace

    bool Release(uintptr_t target) {
        const size_t count = gFunctionCount.load();
        for (size_t i = 0; i < count; ++i) {
            Function *function = gFunctions[i];
            if (function->target != target) {
                continue;
            }
            // Its stub stays allocated (a thread may still be in it); the target is free again.
            MH_DisableHook(reinterpret_cast<void *>(target));
            const MH_STATUS status = MH_RemoveHook(reinterpret_cast<void *>(target));
            function->enabled      = false;
            function->target       = 0;
            Trace("calltrace: %s at %p given up for the game module (MinHook %d)", function->name.c_str(), reinterpret_cast<void *>(target), static_cast<int>(status));
            return status == MH_OK;
        }
        return false;
    }

    void Poll() {
        const ULONGLONG now = GetTickCount64();
        if (now - gPolledAt < 1000) {
            return;
        }
        gPolledAt = now;
        if (!gBase) {
            gBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        }
        std::ifstream in(gProjectPath + "\\calltrace.cmd");
        if (!in) {
            return;
        }
        std::string command, line, filter;
        std::getline(in, command);
        while (std::getline(in, line)) {
            if (line.rfind("filter", 0) == 0) {
                filter = line.substr(6);
            }
        }
        while (!command.empty() && (command.back() == '\r' || command.back() == ' ')) {
            command.pop_back();
        }
        if (command + "|" + filter == gLastCommand) {
            return;
        }
        gLastCommand = command + "|" + filter;
        {
            std::istringstream values(filter);
            std::string text;
            size_t n = 0;
            gFilterCount = 0;
            while (values >> text && n < kMaxFilter) {
                try {
                    gFilter[n++] = std::stoull(text, nullptr, 16);
                }
                catch (...) {
                }
            }
            gFilterCount = n;
            if (n) {
                Trace("calltrace: only calls naming %zu given values are logged", n);
            }
        }
        if (command.rfind("start ", 0) == 0) {
            Start(command.substr(6));
        }
        else if (command == "stop") {
            Stop();
        }
    }
} // namespace AvatarMP::Core::CallTrace
