#include <utils/safe_win32.h>

#include "live_console.h"

#include "project_path.h"
#include "trace.h"

#include "game/asset_override.h"
#include "game/bridge/core_services.h"
#include "game/camera.h"
#include "game/human_look.h"
#include "game/forms.h"
#include "game/hud.h"
#include "game/keep_store.h"
#include "game/mounts.h"
#include "game/player_clone.h"
#include "game/pvp.h"
#include "game/retarget.h"
#include "game/server_world.h"
#include "game/human_capsule.h"
#include "game/appearance.h"
#include "game/customization.h"
#include "game/inventory_watch.h"
#include "game/wallet.h"
#include "game/native_mount.h"
#include "game/teleport.h"
#include "game/map_teleport.h"
#include "game/warpaint.h"
#include "game/paint_pose.h"
#include "game/appearance.h"
#include "game/local_player.h"
#include "game/clothes_catalog.h"
#include "game/emotes.h"
#include "game/map_blips.h"
#include "game/notifications.h"
#include "sdk/agent.h"
#include "sdk/guard.h"
#include "sdk/patterns.h"
#include "sdk/world.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace AvatarMP::Core {
    void WebUi(int mode); // game/bridge/services_shim.cpp
}

namespace AvatarMP::Core::LiveConsole {
    namespace {
        // Where `pattern` occurs in [base, base+size), 4-byte aligned: up to max addresses in out.
        size_t FindPattern(const uint8_t *base, size_t size, const uint8_t *pattern, size_t length, uintptr_t *out, size_t max) {
            size_t found = 0;
            __try {
                for (size_t i = 0; i + length <= size && found < max; i += 4) {
                    if (std::memcmp(base + i, pattern, length) == 0) {
                        out[found++] = reinterpret_cast<uintptr_t>(base + i);
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return found;
        }
    } // namespace

    namespace {
        // Where a value sits in the process's committed private memory (memfind).
        int FindNear(const float *target, float tol, uintptr_t *hits, int max, size_t stride = 1) {
            int found = 0;
            MEMORY_BASIC_INFORMATION mbi {};
            for (uintptr_t at = 0x10000; found < max && VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)) == sizeof(mbi); at = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
                if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY)) || mbi.Type == MEM_IMAGE) {
                    continue;
                }
                const auto *f = static_cast<const float *>(mbi.BaseAddress);
                const size_t n = mbi.RegionSize / 4;
                __try {
                    for (size_t i = 0; i + 2 * stride + 1 <= n && found < max; ++i) {
                        if (std::fabs(f[i] - target[0]) < tol && std::fabs(f[i + stride] - target[1]) < tol && std::fabs(f[i + 2 * stride] - target[2]) < tol) {
                            hits[found++] = reinterpret_cast<uintptr_t>(f + i);
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER) {
                }
            }
            return found;
        }
        int FindInMemory(uint64_t value, size_t width, uintptr_t *hits, int max) {
            int found = 0;
            MEMORY_BASIC_INFORMATION mbi {};
            for (uintptr_t at = 0x10000; found < max && VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)) == sizeof(mbi); at = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
                if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READWRITE)) || mbi.Type != MEM_PRIVATE) {
                    continue;
                }
                const auto *base = static_cast<const uint8_t *>(mbi.BaseAddress);
                __try {
                    for (size_t o = 0; o + width <= mbi.RegionSize && found < max; o += width) {
                        uint64_t v = 0;
                        std::memcpy(&v, base + o, width);
                        if (v == value) {
                            hits[found++] = reinterpret_cast<uintptr_t>(base + o);
                        }
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER) {
                }
            }
            return found;
        }
    } // namespace


    namespace {
        // watch: who writes a range. A guard page on it; each write into the range is recorded with its
        // caller chain, the guard put back after the instruction (single step). Plain data only (handler).
        struct WatchHit {
            uintptr_t frames[5];
            uint32_t count;
            uint32_t thread;
        };
        struct WatchState {
            volatile LONG active;
            uintptr_t lo, hi, page;
            DWORD protect;
            ULONGLONG until, removeAt;
            PVOID handler;
            volatile LONG lock;
            WatchHit hits[48];
            uint32_t hitCount;
            uint32_t faults, writes, dropped;
        };
        WatchState gWatch {};

        void WatchRecord(const CONTEXT *context) {
            CONTEXT c = *context;
            uintptr_t frames[5] {};
            for (int i = 0; i < 5; ++i) {
                frames[i] = c.Rip;
                DWORD64 imageBase = 0;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
                if (!fn) {
                    c.Rip = *reinterpret_cast<const DWORD64 *>(c.Rsp);
                    c.Rsp += 8;
                }
                else {
                    PVOID handlerData   = nullptr;
                    DWORD64 establisher = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fn, &c, &handlerData, &establisher, nullptr);
                }
                if (!c.Rip) {
                    break;
                }
            }
            while (InterlockedExchange(&gWatch.lock, 1)) {
            }
            ++gWatch.writes;
            uint32_t i = 0;
            for (; i < gWatch.hitCount; ++i) {
                if (std::memcmp(gWatch.hits[i].frames, frames, sizeof(frames)) == 0) {
                    break;
                }
            }
            if (i < gWatch.hitCount) {
                ++gWatch.hits[i].count;
            }
            else if (gWatch.hitCount < 48) {
                std::memcpy(gWatch.hits[i].frames, frames, sizeof(frames));
                gWatch.hits[i].count  = 1;
                gWatch.hits[i].thread = GetCurrentThreadId();
                ++gWatch.hitCount;
            }
            else {
                ++gWatch.dropped;
            }
            InterlockedExchange(&gWatch.lock, 0);
        }

        // One shot per arming (no single step: under Wine it ended in an access violation); the main thread
        // arms the guard again each poll, so writes are sampled about once a frame.
        LONG CALLBACK WatchHandler(PEXCEPTION_POINTERS info) {
            if (info->ExceptionRecord->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            const uintptr_t at = static_cast<uintptr_t>(info->ExceptionRecord->ExceptionInformation[1]);
            if (!gWatch.page || (at & ~uintptr_t(0xFFF)) != gWatch.page) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            ++gWatch.faults;
            __try {
                if (gWatch.active && info->ExceptionRecord->ExceptionInformation[0] == 1 && at >= gWatch.lo && at < gWatch.hi) {
                    WatchRecord(info->ContextRecord);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        void WatchStop() {
            if (!gWatch.active) {
                return;
            }
            InterlockedExchange(&gWatch.active, 0);
            DWORD old = 0;
            VirtualProtect(reinterpret_cast<void *>(gWatch.page), 0x1000, gWatch.protect, &old);
            gWatch.removeAt = GetTickCount64() + 1000;
        }

        // Main thread, every poll: the watch ended after its time, its handler removed a second later.
        void WatchPoll() {
            const ULONGLONG now = GetTickCount64();
            if (gWatch.active && now >= gWatch.until) {
                WatchStop();
                Core::Trace("watch: ended, %u faults, %u writes in range, %u callers", gWatch.faults, gWatch.writes, gWatch.hitCount);
            }
            else if (gWatch.active) {
                MEMORY_BASIC_INFORMATION mbi {};
                if (VirtualQuery(reinterpret_cast<void *>(gWatch.page), &mbi, sizeof(mbi)) == sizeof(mbi) && !(mbi.Protect & PAGE_GUARD)) {
                    DWORD old = 0;
                    VirtualProtect(reinterpret_cast<void *>(gWatch.page), 0x1000, gWatch.protect | PAGE_GUARD, &old);
                }
            }
            // Callers found so far, to the trace as they come (kept if the game goes down).
            static uint32_t traced = 0;
            if (traced > gWatch.hitCount) {
                traced = 0;
            }
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            for (; traced < gWatch.hitCount; ++traced) {
                const auto &h = gWatch.hits[traced];
                auto rel = [&](uintptr_t f) { return static_cast<unsigned long long>(f >= base && f < base + 0x20000000 ? f - base + 0x140000000ull : f); };
                Core::Trace("watch: writer tid %u: %llX < %llX < %llX < %llX < %llX", h.thread, rel(h.frames[0]), rel(h.frames[1]), rel(h.frames[2]), rel(h.frames[3]), rel(h.frames[4]));
            }
            if (!gWatch.active && gWatch.handler && now >= gWatch.removeAt) {
                RemoveVectoredExceptionHandler(gWatch.handler);
                gWatch.handler = nullptr;
                gWatch.page    = 0;
            }
        }

        bool WatchStart(uintptr_t at, size_t length, ULONGLONG ms, std::string &error) {
            if (gWatch.active || gWatch.handler) {
                error = "a watch is running or ending";
                return false;
            }
            const uintptr_t page = at & ~uintptr_t(0xFFF);
            if (((at + length - 1) & ~uintptr_t(0xFFF)) != page) {
                error = "the range crosses a page";
                return false;
            }
            MEMORY_BASIC_INFORMATION mbi {};
            if (VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
                error = "not committed memory";
                return false;
            }
            gWatch.hitCount = gWatch.faults = gWatch.writes = gWatch.dropped = 0;
            gWatch.lo = at;
            gWatch.hi = at + length;
            gWatch.page    = page;
            gWatch.protect = mbi.Protect;
            gWatch.until   = GetTickCount64() + ms;
            gWatch.handler = AddVectoredExceptionHandler(1, WatchHandler);
            InterlockedExchange(&gWatch.active, 1);
            DWORD old = 0;
            if (!VirtualProtect(reinterpret_cast<void *>(page), 0x1000, mbi.Protect | PAGE_GUARD, &old)) {
                WatchStop();
                error = "protect failed";
                return false;
            }
            return true;
        }
    } // namespace

    namespace {
        // Addresses written as the game's preferred image addresses (0x14xxxxxxx, as Ghidra and the
        // docs give them) are moved to where the game is loaded.
        constexpr uintptr_t kPreferredBase = 0x140000000;
        constexpr uintptr_t kPreferredEnd  = 0x150000000;

        constexpr uintptr_t kLocalGlobalRva = 0x9ADB058; // the local player agent's chain (blocks.py)
        constexpr uintptr_t kLocalChain[]   = {0x128, 0x28, 0x3E8, 0x10, 0x28};
        constexpr uintptr_t kTypesTableRva  = 0x99A2520; // state block type descriptors by id
        constexpr uintptr_t kTypesCountRva  = 0x99A25E8;
        constexpr uintptr_t kMarkDirtyRva   = 0x90A9D0;

        constexpr size_t kMaxLinesPerRun     = 64;
        constexpr size_t kMaxRead            = 0x1000;
        constexpr ULONGLONG kPollMs          = 100;
        constexpr ULONGLONG kServerWaitMaxMs = 10000; // a server command dropped when no server ticks

        enum class Where : uint8_t { Client, Server, Any };
        struct Line {
            Where where;
            std::string text;
        };

        struct Console {
            std::mutex queueMutex;
            std::deque<Line> queue;
            ULONGLONG resumeAt  = 0;
            ULONGLONG headSince = 0;
            ULONGLONG polledAt  = 0;

            std::mutex varsMutex;
            std::map<std::string, uint64_t> vars;

            std::mutex logMutex;
            FILE *log = nullptr;

            std::atomic<uintptr_t> worldOwner {0};
            uintptr_t base = 0;
        };
        Console &TheConsole() {
            static Console console;
            return console;
        }

        // --- Guarded memory and calls (no C++ objects in these frames: __try). ---
        bool ReadFloats3(uintptr_t at, float *out) {
            __try {
                for (int k = 0; k < 3; ++k) {
                    out[k] = reinterpret_cast<const float *>(at)[k];
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        // Aligned floats in [from, end) with f[0] within r of a and f[gap] within r of b; up to max, *next where to go on.
        size_t ScanNear(uintptr_t from, uintptr_t end, float a, float b, float r, int gap, uintptr_t *hits, size_t max, uintptr_t *next) {
            size_t n = 0;
            const float *f = reinterpret_cast<const float *>(from);
            const size_t count = (end - from) / 4;
            size_t i = 0;
            __try {
                for (; i + gap < count && n < max; ++i) {
                    if (std::fabs(f[i] - a) < r && std::fabs(f[i + gap] - b) < r) {
                        hits[n++] = reinterpret_cast<uintptr_t>(f + i);
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            *next = reinterpret_cast<uintptr_t>(f + i);
            return n;
        }
        bool ReadRaw(uintptr_t at, void *out, size_t n) {
            __try {
                std::memcpy(out, reinterpret_cast<const void *>(at), n);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        bool WriteRaw(uintptr_t at, const void *in, size_t n) {
            __try {
                std::memcpy(reinterpret_cast<void *>(at), in, n);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        bool ReadQ(uintptr_t at, uint64_t *out) {
            return at && ReadRaw(at, out, 8);
        }

        // Every argument goes as a variadic double: Windows x64 then puts it both in the integer
        // register and in the xmm register of its position (and on the stack past the fourth), so
        // the callee finds an integer, a double, or a float (low 32 bits), whichever it expects.
        using CallQ_t = uint64_t (*)(...);
        using CallD_t = double (*)(...);
        uint64_t gLastFaultAddress = 0;    // where the last caught call fault happened (instruction)
        uint64_t gLastFaultData    = 0;    // the address it touched
        int RecordFault(EXCEPTION_POINTERS *e) {
            gLastFaultAddress = reinterpret_cast<uint64_t>(e->ExceptionRecord->ExceptionAddress);
            gLastFaultData    = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
            return EXCEPTION_EXECUTE_HANDLER;
        }
        bool CallRaw(uintptr_t fn, const double *a, bool wantDouble, uint64_t *rax, double *xmm0, DWORD *code) {
            __try {
                if (wantDouble) {
                    *xmm0 = reinterpret_cast<CallD_t>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
                }
                else {
                    *rax = reinterpret_cast<CallQ_t>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
                }
                return true;
            }
            __except (*code = GetExceptionCode(), RecordFault(GetExceptionInformation())) {
                return false;
            }
        }

        bool LooksLikeAddress(uint64_t value) {
            return value > 0x10000 && value < 0x7FFFFFFFFFFFull;
        }
        // In afop.exe's image: a static default object, never an agent's own block or node.
        bool InGameImage(uint64_t address) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto *dos      = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
            const auto *nt       = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
            return address >= base && address < base + nt->OptionalHeader.SizeOfImage;
        }

        // shadertest: the Framework's web image shader (d3d12_image.cpp) compiled with the d3dcompiler_47
        // the game loaded, as the F6 view does on its first frame (Wine's builtin one asserted there).
        using D3DCompile_t = long(__stdcall *)(const void *, size_t, const char *, const void *, void *, const char *, const char *, unsigned, unsigned, void **, void **);
        long CompileGuarded(D3DCompile_t compile, const char *src, size_t size, const char *entry, const char *target, DWORD *code) {
            __try {
                void *blob = nullptr, *errors = nullptr;
                const long hr = compile(src, size, "Premultiplied image", nullptr, nullptr, entry, target, 2 /*D3DCOMPILE_ENABLE_STRICTNESS*/, 0, &blob, &errors);
                if (blob) {
                    (*reinterpret_cast<void (***)(void *)>(blob))[2](blob); // Release
                }
                if (errors) {
                    (*reinterpret_cast<void (***)(void *)>(errors))[2](errors);
                }
                return hr;
            }
            __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        // --- Output ---
        void Out(const char *format, ...) {
            auto &c = TheConsole();
            char text[2048];
            va_list args;
            va_start(args, format);
            std::vsnprintf(text, sizeof(text), format, args);
            va_end(args);
            SYSTEMTIME t;
            GetLocalTime(&t);
            std::lock_guard lock(c.logMutex);
            if (!c.log) {
                c.log = std::fopen((gProjectPath + "\\console.log").c_str(), "ab");
            }
            if (c.log) {
                std::fprintf(c.log, "[%02u:%02u:%02u.%03u] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text);
                std::fflush(c.log);
            }
        }

        std::string Describe(uint64_t value) {
            auto &c = TheConsole();
            char text[160];
            HMODULE module = nullptr;
            if (LooksLikeAddress(value)
                && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(value), &module)) {
                if (reinterpret_cast<uintptr_t>(module) == c.base) {
                    std::snprintf(text, sizeof(text), " (afop 0x%llx)", static_cast<unsigned long long>(value - c.base + kPreferredBase));
                }
                else {
                    char where[128];
                    DescribeAddress(reinterpret_cast<const void *>(value), where, sizeof(where));
                    std::snprintf(text, sizeof(text), " (%s)", where);
                }
                return text;
            }
            return {};
        }

        // --- Named values ---
        uintptr_t LocalAgent() {
            uint64_t a = 0;
            if (!ReadQ(TheConsole().base + kLocalGlobalRva, &a)) {
                return 0;
            }
            for (const uintptr_t off : kLocalChain) {
                if (!a || !ReadQ(a + off, &a)) {
                    return 0;
                }
            }
            return a;
        }
        // Our own character's agent on the game's server (blocks.py server_agent_of_local).
        uintptr_t ServerAgentOfLocal() {
            uint64_t a = TheConsole().worldOwner.load();
            for (const uintptr_t off : {0x60, 0x10, 0xA0}) {
                if (!a || !ReadQ(a + off, &a)) {
                    return 0;
                }
            }
            return a;
        }

        bool Named(const std::string &name, uint64_t *out, std::string *error) {
            auto &c = TheConsole();
            if (name == "base") {
                *out = c.base;
                return true;
            }
            if (name == "local") {
                *out = LocalAgent();
                return true;
            }
            if (name == "wo") {
                *out = c.worldOwner.load();
                return true;
            }
            if (name == "me") {
                *out = ServerAgentOfLocal();
                return true;
            }
            // cN: remote character N's server agent, rN: its replica here, pN: its player id.
            if (name.size() >= 2 && (name[0] == 'c' || name[0] == 'r' || name[0] == 'p') && std::all_of(name.begin() + 1, name.end(), ::isdigit)) {
                const size_t n        = std::strtoul(name.c_str() + 1, nullptr, 10);
                const auto characters = Game::LastNativeCharacters();
                if (n >= characters.size()) {
                    *error = "no character " + std::to_string(n) + " (" + std::to_string(characters.size()) + " now)";
                    return false;
                }
                uint64_t age = 0;
                *out = name[0] == 'c' ? characters[n].agent : name[0] == 'p' ? characters[n].playerId : Game::ReplicaOfPlayer(characters[n].playerId, &age);
                return true;
            }
            std::lock_guard lock(c.varsMutex);
            if (const auto it = c.vars.find(name); it != c.vars.end()) {
                *out = it->second;
                return true;
            }
            *error = "unknown name '" + name + "'";
            return false;
        }

        // --- Expressions: + - * of hex (0x..) or decimal numbers, names, [x] (the qword at x), (x). ---
        struct Parser {
            const char *p;
            std::string error;

            void Skip() {
                while (*p == ' ') {
                    ++p;
                }
            }
            bool Primary(uint64_t *v) {
                Skip();
                if (*p == '-') {
                    ++p;
                    if (!Primary(v)) {
                        return false;
                    }
                    *v = 0 - *v;
                    return true;
                }
                if (*p == '(' || *p == '[') {
                    const char close = *p == '(' ? ')' : ']';
                    const bool deref = *p == '[';
                    ++p;
                    if (!Sum(v)) {
                        return false;
                    }
                    Skip();
                    if (*p != close) {
                        error = std::string("missing '") + close + "'";
                        return false;
                    }
                    ++p;
                    if (deref && !ReadQ(*v, v)) {
                        char text[64];
                        std::snprintf(text, sizeof(text), "unreadable [%llx]", static_cast<unsigned long long>(*v));
                        error = text;
                        return false;
                    }
                    return true;
                }
                if (std::isdigit(static_cast<unsigned char>(*p))) {
                    char *end = nullptr;
                    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                        *v = std::strtoull(p + 2, &end, 16);
                        if (*v >= kPreferredBase && *v < kPreferredEnd) {
                            *v = *v - kPreferredBase + TheConsole().base;
                        }
                    }
                    else {
                        *v = std::strtoull(p, &end, 10);
                    }
                    p = end;
                    return true;
                }
                if (std::isalpha(static_cast<unsigned char>(*p)) || *p == '_') {
                    const char *start = p;
                    while (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_') {
                        ++p;
                    }
                    return Named(std::string(start, p), v, &error);
                }
                error = std::string("unexpected '") + (*p ? std::string(1, *p) : std::string("end")) + "'";
                return false;
            }
            bool Product(uint64_t *v) {
                if (!Primary(v)) {
                    return false;
                }
                for (Skip(); *p == '*'; Skip()) {
                    ++p;
                    uint64_t r = 0;
                    if (!Primary(&r)) {
                        return false;
                    }
                    *v *= r;
                }
                return true;
            }
            bool Sum(uint64_t *v) {
                if (!Product(v)) {
                    return false;
                }
                for (Skip(); *p == '+' || *p == '-'; Skip()) {
                    const char op = *p++;
                    uint64_t r    = 0;
                    if (!Product(&r)) {
                        return false;
                    }
                    *v = op == '+' ? *v + r : *v - r;
                }
                return true;
            }
        };

        bool Eval(const std::string &text, uint64_t *out, std::string *error) {
            Parser parser {text.c_str(), {}};
            if (!parser.Sum(out)) {
                *error = parser.error + " in '" + text + "'";
                return false;
            }
            parser.Skip();
            if (*parser.p) {
                *error = "trailing '" + std::string(parser.p) + "' in '" + text + "'";
                return false;
            }
            return true;
        }

        // --- Replicated state blocks (docs/re/native/state_blocks.md) ---
        struct Field {
            uint32_t offset;
            uint32_t size;
        };
        uintptr_t BlockOf(uintptr_t agent, uint32_t id, std::string *error) {
            auto &c          = TheConsole();
            uint64_t blocks = 0, block = 0, container = 0;
            int count       = 0;
            ReadRaw(c.base + kTypesCountRva, &count, 4);
            if (id >= static_cast<uint32_t>(count)) {
                *error = "block id past the type count " + std::to_string(count);
                return 0;
            }
            if (!ReadQ(agent + 0x7A8, &container) || !ReadQ(container + 0x80, &blocks) || !ReadQ(blocks + id * 8ull, &block) || !LooksLikeAddress(block) || InGameImage(block)) {
                *error = "no block " + std::to_string(id) + " on that agent";
                return 0;
            }
            uint64_t table = 0, typeDesc = 0, blockDesc = 0;
            if (!ReadQ(c.base + kTypesTableRva, &table) || !ReadQ(table + id * 8ull, &typeDesc) || !ReadQ(block + 0x18, &blockDesc) || typeDesc != blockDesc) {
                *error = "block " + std::to_string(id) + " is not of its type (past the container's array)";
                return 0;
            }
            return block;
        }
        std::vector<Field> FieldsOf(uintptr_t block) {
            std::vector<Field> fields;
            uint64_t desc = 0, metas = 0;
            int count     = 0;
            if (!ReadQ(block + 0x18, &desc) || !ReadRaw(desc + 0xA0, &count, 4) || !ReadQ(desc + 0x98, &metas)) {
                return fields;
            }
            for (int f = 0; f < count && f < 256; ++f) {
                uint32_t word = 0;
                if (!ReadRaw(metas + f * 0xC0ull + 0xB0, &word, 4)) {
                    break;
                }
                fields.push_back({word & 0xFFFF, word >> 16});
            }
            return fields;
        }

        std::string Hex(const uint8_t *bytes, size_t n) {
            std::string text;
            char two[4];
            for (size_t i = 0; i < n; ++i) {
                std::snprintf(two, sizeof(two), "%02x", bytes[i]);
                text += two;
                if (i % 4 == 3 && i + 1 < n) {
                    text += ' ';
                }
            }
            return text;
        }
        bool ParseHex(const std::string &text, std::vector<uint8_t> *bytes) {
            std::string digits;
            for (const char ch : text) {
                if (std::isxdigit(static_cast<unsigned char>(ch))) {
                    digits += ch;
                }
                else if (ch != ' ' && ch != '_') {
                    return false;
                }
            }
            if (digits.empty() || digits.size() % 2) {
                return false;
            }
            for (size_t i = 0; i < digits.size(); i += 2) {
                bytes->push_back(static_cast<uint8_t>(std::strtoul(digits.substr(i, 2).c_str(), nullptr, 16)));
            }
            return true;
        }

        std::vector<std::string> Split(const std::string &line) {
            std::vector<std::string> words;
            std::istringstream in(line);
            for (std::string word; in >> word;) {
                words.push_back(word);
            }
            return words;
        }
        // The text after the first n words.
        std::string Rest(const std::string &line, size_t n) {
            size_t at = 0;
            for (size_t i = 0; i < n; ++i) {
                at = line.find_first_not_of(' ', at);
                at = at == std::string::npos ? at : line.find(' ', at);
                if (at == std::string::npos) {
                    return {};
                }
            }
            at = line.find_first_not_of(' ', at);
            return at == std::string::npos ? std::string() : line.substr(at);
        }

        void PushFront(std::vector<Line> lines) {
            auto &c = TheConsole();
            std::lock_guard lock(c.queueMutex);
            c.queue.insert(c.queue.begin(), lines.begin(), lines.end());
        }

        Line ParseLine(std::string text) {
            while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) {
                text.pop_back();
            }
            text.erase(0, text.find_first_not_of(' '));
            Where where = Where::Client;
            if (text.rfind("s ", 0) == 0) {
                where = Where::Server;
                text.erase(0, 2);
            }
            else if (text.rfind("c ", 0) == 0) {
                text.erase(0, 2);
            }
            const std::string word = text.substr(0, text.find(' '));
            if (word == "wait" || word == "let" || word == "echo" || word == "loop" || word == "run" || word == "#done" || word == "#endawait" || word == "trace" || word == "untrace") {
                where = where == Where::Server && word == "let" ? Where::Server : Where::Any;
            }
            return {where, text};
        }

        constexpr const char *kHelp = R"(commands (prefix "s " to run on the game's server thread; default: client main thread)
  p <expr>...                 value(s): hex, decimal, and the module address it points into
  let <name> <expr>           a name for a value
  r <expr> [len]              hex dump (len default 0x40, max 0x1000)
  rq|ri|rf|rb <expr> [count]  qwords (described) | int32 | floats | bytes
  w <expr> <hex bytes>        write bytes; wq|wi|wf <expr> <v>...: qwords | int32 | floats
  alloc <name> <size>         a zeroed buffer of ours (kept), named;  ws <expr> <text>: a C string there
  call|callf <fn> [args]      call (up to 8 args: <expr>, f:<float>, d:<double>); rax | xmm0
  blocks <agent>              its replicated state blocks: id, address, field count
  block <agent> <id>          a block's fields: offset, size, slot bytes
  blockw <agent> <id> <field#> <byte offset in slot> <hex>   write a field, dirty-mark its node
  cfg <agent>                 its NPC config name
  pickguid <agent>            the client agent built with a look for that entity: let ca;  s unnpc <record>: despawn an NPC
  look <client agent> | look set <agent> <part...> | look clear <agent>   a human's graph list; the one its next visual build uses
  chars                       remote characters: cN server agent, rN replica, pN player id
  census [radius]             the client's animated agents around us (NPCs, wildlife, players), by config
  human on|follow [config] | human off   play as a human walked natively where our hidden Na'vi goes
  form <config|alias> [flying|ground] [scale] | form off | form   play an NPC config instead of the Na'vi
                              (aliases: amp hexapede viperwolf thanator banshee samson...; docs/design/forms.md)
  retarget <target> <source> [scale] | retarget off   the runtime retarget test (client agents)
  s rfollow <server target> <server source> | off      the human follows us, Na'vi hidden (run human: all of it)
  s walk <metres> <m/s>       the test NPC walks ahead by itself (native move order)
  pick <config> | canim <state>  the nearest client agent of a config; its graph asked into a state
  s anim [state]              the test NPC plays an animation state in a loop (none: stop)
  s npc <config>              an NPC 4 m in front of us: npca (agent), npcr (spawn record)
  s prop <name> | s unprop     a prop 3 m in front of us (the game's prop system), the last one away
  summon [0|1] | dismount     our own character on a mount of ours (ikran 0, direhorse 1), or off it
  keep [<n> <expr>]           values kept across game module reloads (game/keep_store.h)
  emotes [state [agent] | play <n> [loop] | stop]   the game's emote list; an agent's emote; the local player plays one
  clothes [start]             every human NPC outfit, from the game's own look graphs: AvatarMP/human_catalog.json
  notify [<name|event:N|log:N> on|off]   the game's notification types (docs/re/hud_popups.md 5); on = the game's own
  blips [player | custom <icon> <color> | off]   the other players on the world map and compass (test)
  markers [agent]             map references per type (3 Player, 10 Player Waypoint, 17 Custom Marker); an agent's blip
  visual <agent>              its visual rebuild: request, job and its state, swap pending, visual (docs/re/visual_swap.md)
  trace <set> | untrace       call trace (AvatarMP/trace_sets/<set>.txt) on or off
  sync stats [seconds]        observer-side sync of every remote player (lag, rms, speed cv, stalls, snaps; docs/design/sync.md)
  wait <ms>   loop <n> <ms> <command>   run <name> (AvatarMP/console/<name>.txt)   echo <text>
expressions: + - * on hex (0x..) and decimal numbers, names, [x] = the qword at x, (x).
  0x14xxxxxxx addresses are the game's (Ghidra's) and are rebased. names: base local wo me cN rN pN, lets.)";

        void Execute(const Line &line) {
            auto &c          = TheConsole();
            const auto words = Split(line.text);
            if (words.empty() || words[0].rfind("//", 0) == 0) {
                return;
            }
            const std::string &cmd = words[0];
            if (cmd == "#done") {
                Out("#done %s", words.size() > 1 ? words[1].c_str() : "");
                return;
            }
            Out("> %s%s", line.where == Where::Server ? "s " : "", line.text.c_str());
            std::string error;
            auto eval = [&](size_t i, uint64_t *v) {
                if (i >= words.size()) {
                    error = "missing argument " + std::to_string(i);
                    return false;
                }
                if (words[i] == "human") { // the human player's server agent (game/server_world.h)
                    *v = Game::HumanPlayerAgent();
                    return true;
                }
                return Eval(words[i], v, &error);
            };
            auto fail = [&]() {
                Out("  error: %s", error.c_str());
            };
#if !AVATARMP_DEV
            // Raw memory writes, calls and allocations, watches and game files saved anywhere: developer
            // builds only (docs/design/security_audit_2026-12-10.md M6).
            if (cmd == "w" || cmd == "wq" || cmd == "wi" || cmd == "wf" || cmd == "ws" || cmd == "blockw" || cmd == "alloc" || cmd == "call" || cmd == "callf" || cmd == "watch"
                || (cmd == "assets" && words.size() > 1 && words[1] == "save")) {
                error = "'" + cmd + "' exists in developer builds only";
                return fail();
            }
#endif

            if (cmd == "help") {
                std::istringstream lines(kHelp);
                for (std::string l; std::getline(lines, l);) {
                    Out("  %s", l.c_str());
                }
            }
            else if (cmd == "echo") {
                Out("  %s", Rest(line.text, 1).c_str());
            }
            else if (cmd == "sync") {
                if (words.size() < 2 || words[1] != "stats") {
                    error = "sync stats [seconds]";
                    return fail();
                }
                const int seconds = words.size() > 2 ? std::atoi(words[2].c_str()) : 10;
                static char text[16384];
                if (!Core::SyncStatsText(seconds > 0 ? seconds : 10, text, sizeof(text))) {
                    error = "the core has no sync metrics (core older than this module)";
                    return fail();
                }
                std::istringstream lines(text);
                for (std::string l; std::getline(lines, l);) {
                    Out("  %s", l.c_str());
                }
            }
            else if (cmd == "p") {
                for (size_t i = 1; i < words.size(); ++i) {
                    uint64_t v = 0;
                    if (!eval(i, &v)) {
                        return fail();
                    }
                    Out("  %s = 0x%llx (%lld)%s", words[i].c_str(), static_cast<unsigned long long>(v), static_cast<long long>(v), Describe(v).c_str());
                }
            }
            else if (cmd == "let") {
                uint64_t v = 0;
                if (words.size() < 3 || !Eval(Rest(line.text, 2), &v, &error)) {
                    error = error.empty() ? "let <name> <expr>" : error;
                    return fail();
                }
                std::lock_guard lock(c.varsMutex);
                c.vars[words[1]] = v;
                Out("  %s = 0x%llx", words[1].c_str(), static_cast<unsigned long long>(v));
            }
            else if (cmd == "alloc") {
                // A zeroed buffer of our own for call arguments (strings, out structs). Never freed, so it
                // outlives game module reloads.
                uint64_t size = 0;
                if (words.size() < 3 || !eval(2, &size) || size == 0 || size > 0x100000) {
                    error = error.empty() ? "alloc <name> <size>" : error;
                    return fail();
                }
                void *mem = VirtualAlloc(nullptr, static_cast<SIZE_T>(size), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (!mem) {
                    error = "VirtualAlloc failed";
                    return fail();
                }
                std::lock_guard lock(c.varsMutex);
                c.vars[words[1]] = reinterpret_cast<uint64_t>(mem);
                Out("  %s = 0x%llx (%llu bytes)", words[1].c_str(), static_cast<unsigned long long>(reinterpret_cast<uint64_t>(mem)), static_cast<unsigned long long>(size));
            }
            else if (cmd == "ws") {
                // A NUL-terminated string: ws <expr> <text...>
                uint64_t at = 0;
                if (words.size() < 3 || !eval(1, &at)) {
                    error = error.empty() ? "ws <expr> <text>" : error;
                    return fail();
                }
                const std::string text = Rest(line.text, 2);
                if (!WriteRaw(at, text.c_str(), text.size() + 1)) {
                    error = "unwritable";
                    return fail();
                }
                Out("  wrote \"%s\" at 0x%llx", text.c_str(), static_cast<unsigned long long>(at));
            }
            else if (cmd == "r" ||cmd == "rq" || cmd == "ri" || cmd == "rf" || cmd == "rb") {
                uint64_t at = 0, n = 0;
                if (!eval(1, &at) || (words.size() > 2 && !eval(2, &n))) {
                    return fail();
                }
                const size_t unit  = cmd == "rq" ? 8 : cmd == "r" || cmd == "rb" ? 1 : 4;
                const size_t bytes = std::min<size_t>(kMaxRead, (n ? n : (cmd == "r" ? 0x40 : cmd == "rb" ? 16 : 8)) * (cmd == "r" ? 1 : unit));
                std::vector<uint8_t> data(bytes);
                if (!ReadRaw(at, data.data(), bytes)) {
                    error = "unreadable";
                    return fail();
                }
                for (size_t row = 0; row < bytes;) {
                    std::string text;
                    char item[96];
                    const size_t rowStart = row;
                    if (cmd == "rq") {
                        uint64_t q;
                        std::memcpy(&q, &data[row], 8);
                        std::snprintf(item, sizeof(item), "%016llx%s", static_cast<unsigned long long>(q), Describe(q).c_str());
                        text = item;
                        row += 8;
                    }
                    else {
                        const size_t end = std::min(bytes, row + 16);
                        for (; row + unit <= end; row += unit) {
                            if (cmd == "ri") {
                                int32_t v;
                                std::memcpy(&v, &data[row], 4);
                                std::snprintf(item, sizeof(item), "%d ", v);
                            }
                            else if (cmd == "rf") {
                                float v;
                                std::memcpy(&v, &data[row], 4);
                                std::snprintf(item, sizeof(item), "%.5g ", v);
                            }
                            else {
                                std::snprintf(item, sizeof(item), "%02x%s", data[row], (row % 4 == 3) ? " " : "");
                            }
                            text += item;
                        }
                        row = end;
                    }
                    Out("  +%03zx  %s", rowStart, text.c_str());
                }
            }
            else if (cmd == "w" || cmd == "wq" || cmd == "wi" || cmd == "wf") {
                uint64_t at = 0;
                if (!eval(1, &at)) {
                    return fail();
                }
                std::vector<uint8_t> bytes;
                if (cmd == "w") {
                    if (!ParseHex(Rest(line.text, 2), &bytes)) {
                        error = "w <expr> <hex bytes>";
                        return fail();
                    }
                }
                else {
                    for (size_t i = 2; i < words.size(); ++i) {
                        uint8_t item[8];
                        size_t size = 4;
                        if (cmd == "wf") {
                            const float v = std::strtof(words[i].c_str(), nullptr);
                            std::memcpy(item, &v, 4);
                        }
                        else {
                            uint64_t v = 0;
                            if (!eval(i, &v)) {
                                return fail();
                            }
                            size = cmd == "wq" ? 8 : 4;
                            std::memcpy(item, &v, size);
                        }
                        bytes.insert(bytes.end(), item, item + size);
                    }
                }
                if (bytes.empty() || !WriteRaw(at, bytes.data(), bytes.size())) {
                    error = bytes.empty() ? "nothing to write" : "unwritable";
                    return fail();
                }
                Out("  wrote %zu bytes at 0x%llx", bytes.size(), static_cast<unsigned long long>(at));
            }
            else if (cmd == "call" || cmd == "callf") {
                uint64_t fn = 0;
                if (!eval(1, &fn)) {
                    return fail();
                }
                double args[8] {};
                for (size_t i = 2; i < words.size() && i < 10; ++i) {
                    uint64_t bits = 0;
                    const std::string &a = words[i];
                    if (a.rfind("f:", 0) == 0) {
                        const float f = std::strtof(a.c_str() + 2, nullptr);
                        uint32_t fb;
                        std::memcpy(&fb, &f, 4);
                        bits = fb;
                    }
                    else if (a.rfind("d:", 0) == 0) {
                        const double d = std::strtod(a.c_str() + 2, nullptr);
                        std::memcpy(&bits, &d, 8);
                    }
                    else if (!eval(i, &bits)) {
                        return fail();
                    }
                    std::memcpy(&args[i - 2], &bits, 8);
                }
                uint64_t rax = 0;
                double xmm0  = 0;
                DWORD code   = 0;
                if (!CallRaw(fn, args, cmd == "callf", &rax, &xmm0, &code)) {
                    Out("  exception 0x%08lx in the call (caught) at 0x%llx%s, touching 0x%llx", code, static_cast<unsigned long long>(gLastFaultAddress), Describe(gLastFaultAddress).c_str(), static_cast<unsigned long long>(gLastFaultData));
                    return;
                }
                if (cmd == "callf") {
                    float low;
                    std::memcpy(&low, &xmm0, 4);
                    Out("  xmm0 = %.6g (as float %.6g)", xmm0, low);
                }
                else {
                    Out("  rax = 0x%llx (%lld, al %u)%s", static_cast<unsigned long long>(rax), static_cast<long long>(rax), static_cast<unsigned>(rax & 0xFF), Describe(rax).c_str());
                }
            }
            else if (cmd == "blocks") {
                uint64_t agent = 0, container = 0, blocks = 0;
                int count      = 0;
                if (!eval(1, &agent)) {
                    return fail();
                }
                ReadRaw(c.base + kTypesCountRva, &count, 4);
                if (!ReadQ(agent + 0x7A8, &container) || !ReadQ(container + 0x80, &blocks)) {
                    error = "no state container at agent+0x7A8";
                    return fail();
                }
                Out("  container 0x%llx", static_cast<unsigned long long>(container));
                for (int id = 0; id < count; ++id) {
                    std::string ignored;
                    if (const uintptr_t block = BlockOf(agent, id, &ignored)) {
                        Out("  %3d  0x%llx  %zu fields", id, static_cast<unsigned long long>(block), FieldsOf(block).size());
                    }
                }
            }
            else if (cmd == "block" || cmd == "blockw") {
                uint64_t agent = 0, id = 0;
                if (!eval(1, &agent) || !eval(2, &id)) {
                    return fail();
                }
                const uintptr_t block = BlockOf(agent, static_cast<uint32_t>(id), &error);
                if (!block) {
                    return fail();
                }
                const auto fields = FieldsOf(block);
                if (cmd == "block") {
                    Out("  block %llu at 0x%llx, %zu fields (slot = block+0x18+offset)", static_cast<unsigned long long>(id), static_cast<unsigned long long>(block), fields.size());
                    for (size_t f = 0; f < fields.size(); ++f) {
                        uint8_t bytes[0x80] {};
                        const size_t n     = std::min<size_t>(fields[f].size, sizeof(bytes));
                        const uintptr_t at = block + 0x18 + fields[f].offset;
                        ReadRaw(at, bytes, n);
                        Out("  #%-3zu +%03x  %3u  %s", f, fields[f].offset, fields[f].size, Hex(bytes, n).c_str());
                    }
                    return;
                }
                uint64_t field = 0, within = 0;
                std::vector<uint8_t> bytes;
                if (!eval(3, &field) || !eval(4, &within) || !ParseHex(Rest(line.text, 5), &bytes)) {
                    error = error.empty() ? "blockw <agent> <id> <field#> <byte offset> <hex>" : error;
                    return fail();
                }
                if (field >= fields.size() || within + bytes.size() > fields[field].size) {
                    error = "past the field";
                    return fail();
                }
                const uintptr_t slot = block + 0x18 + fields[field].offset;
                if (!WriteRaw(slot + within, bytes.data(), bytes.size())) {
                    error = "unwritable";
                    return fail();
                }
                // As the game's writers: the dirty byte after the field's node, and the node marked.
                uint64_t node = 0;
                double args[8] {};
                if (ReadQ(slot, &node) && LooksLikeAddress(node) && !InGameImage(node)) {
                    const uint8_t one = 1;
                    WriteRaw(slot + 8, &one, 1);
                    std::memcpy(&args[0], &node, 8);
                    uint64_t rax = 0;
                    double xmm0  = 0;
                    DWORD code   = 0;
                    if (!CallRaw(c.base + kMarkDirtyRva, args, false, &rax, &xmm0, &code)) {
                        Out("  exception 0x%08lx marking the node dirty", code);
                    }
                }
                Out("  field #%llu written%s", static_cast<unsigned long long>(field), LooksLikeAddress(node) ? ", node marked dirty" : " (no node to mark)");
            }
            else if (cmd == "look") {
                // look <client agent>: the graph list its visual is built from.
                // look set <agent> <part...> | look clear <agent>: the list the entity's next visual build uses
                // (server or client agent: same entity GUID). Parts: full paths or short gear names.
                const bool set = words.size() > 1 && (words[1] == "set" || words[1] == "clear");
                uint64_t agent = 0;
                if (!eval(set ? 2 : 1, &agent)) {
                    return fail();
                }
                if (!set) {
                    const auto parts = Game::ReadAgentLookParts(agent);
                    Out("  %zu parts", parts.size());
                    for (const auto &part : parts) {
                        Out("    %s", part.c_str());
                    }
                }
                else {
                    Game::EntityGuid guid;
                    if (!Game::ReadEntityGuid(agent, &guid)) {
                        error = "no entity GUID";
                        return fail();
                    }
                    std::vector<std::string> parts(words.begin() + std::min<size_t>(words.size(), 3), words.end());
                    if (words[1] == "clear") {
                        parts.clear();
                    }
                    parts = Game::ExpandLookParts(parts);
                    if (!Game::SetEntityLook(guid, parts)) {
                        error = "visual build not hooked";
                        return fail();
                    }
                    Out("  entity %016llx%016llx: %zu parts", static_cast<unsigned long long>(guid.hi), static_cast<unsigned long long>(guid.lo), parts.size());
                    for (const auto &part : parts) {
                        Out("    %s", part.c_str());
                    }
                }
            }
            else if (cmd == "weather") {
                // weather <0..5> [blend]: as the server's WorldWeather (tests without the server).
                const int state = words.size() > 1 ? std::atoi(words[1].c_str()) : 0;
                Game::FollowSharedWeather(state, !(words.size() > 2 && words[2] == "blend"));
                Out("  weather %d requested", state);
            }
            else if (cmd == "portrait") {
                // portrait on|off [distance height side look orbit]: the creator's camera (game/camera.h).
                const bool on = words.size() > 1 && words[1] == "on";
                const float d = words.size() > 2 ? static_cast<float>(std::atof(words[2].c_str())) : 4.2f;
                const float h = words.size() > 3 ? static_cast<float>(std::atof(words[3].c_str())) : 1.7f;
                const float x = words.size() > 4 ? static_cast<float>(std::atof(words[4].c_str())) : 1.4f;
                const float l = words.size() > 5 ? static_cast<float>(std::atof(words[5].c_str())) : -1.0f;
                const float o = words.size() > 6 ? static_cast<float>(std::atof(words[6].c_str())) : 0.0f;
                Game::SetPortraitCamera(on, d, h, x, l, o);
                Out("  portrait camera %s", on ? "on" : "off");
            }
            else if (cmd == "emotes") {
                // emotes | emotes state [agent] | emotes play <n> [loop] | emotes stop (docs/re/emotes.md 9)
                auto guidText = [](const SDK::Guid &g) {
                    char text[40];
                    std::snprintf(text, sizeof(text), "%016llX%016llX", static_cast<unsigned long long>(g.high), static_cast<unsigned long long>(g.low));
                    return std::string(text);
                };
                const std::string sub = words.size() > 1 ? words[1] : "list";
                uint64_t local        = 0;
                if (sub == "list") {
                    const auto list = Game::ListEmotes();
                    Out("  %zu emotes: n guid category animation camera kinds | name | image", list.size());
                    for (size_t i = 0; i < list.size(); ++i) {
                        const auto &e = list[i];
                        Out("  %3zu %s %u %u %d %u,%u,%u | %s | %s", i, guidText(e.guid).c_str(), e.category, e.animationType, e.camera ? 1 : 0, e.kinds[0], e.kinds[1], e.kinds[2], e.name.c_str(), e.image.c_str());
                    }
                }
                else if (sub == "state") {
                    uint64_t agent = 0;
                    if (words.size() > 2 ? !eval(2, &agent) : !Eval("local", &agent, &error)) {
                        return fail();
                    }
                    const auto state = Game::ReadEmoteState(static_cast<uintptr_t>(agent));
                    if (!state.found) {
                        Out("  no emote component (not a player agent, or another class)");
                    }
                    else {
                        Out("  %s class, %s, current %s%s, owned %u", state.local ? "local" : "remote", state.playing ? "playing" : "idle", guidText(state.current).c_str(), state.looping ? " (loop)" : "", state.owned);
                    }
                }
                else if (sub == "play" && words.size() > 2) {
                    // emotes play <number | name...> [loop]: a name as the list shows it (case, spaces and
                    // punctuation ignored), or its image's file name.
                    const bool loop = words.size() > 3 && words.back() == "loop";
                    std::string wanted;
                    for (size_t i = 2; i < words.size() - (loop ? 1 : 0); ++i) {
                        wanted += words[i];
                    }
                    const auto list = Game::ListEmotes();
                    const int n     = Game::FindEmote(list, wanted);
                    if (n < 0 || !Eval("local", &local, &error) || !local) {
                        error = n < 0 ? "no emote '" + wanted + "' (emotes: the list)" : "no local player";
                        return fail();
                    }
                    Out("  %d %s: %s", n, list[n].name.c_str(), Game::PlayLocalEmote(static_cast<uintptr_t>(local), list[n].guid, loop) ? "asked" : "could not");
                }
                else if (sub == "stop") {
                    if (!Eval("local", &local, &error) || !local) {
                        return fail();
                    }
                    Out("  %s", Game::StopLocalEmote(static_cast<uintptr_t>(local)) ? "stopped" : "could not");
                }
                else {
                    error = "emotes [state [agent] | play <n> [loop] | stop]";
                    return fail();
                }
            }
            else if (cmd == "clothes") {
                // clothes start | clothes [status]: the human outfit catalog (game/clothes_catalog.h).
                Out("  %s", words.size() > 1 && words[1] == "start" ? Game::StartClothesCatalog().c_str() : Game::ClothesCatalogStatus().c_str());
            }
            else if (cmd == "notify") {
                // notify | notify <type> on|off (game/notifications.h)
                if (words.size() > 2) {
                    if (!Game::SetNotificationEnabled(words[1], words[2] == "on")) {
                        error = "no notification type '" + words[1] + "' (RecipeUnlocked, SkillPointIncrease, ItemReceived, event:N, log:N...)";
                        return fail();
                    }
                    Out("  %s %s (applied within a quarter second)", words[1].c_str(), words[2] == "on" ? "given back to the game" : "off");
                }
                for (const auto &l : Game::NotificationsInfo()) {
                    Out("  %s", l.c_str());
                }
            }
            else if (cmd == "blips") {
                // blips | blips player | blips custom <icon> <color> | blips off (game/map_blips.h)
                if (words.size() > 1) {
                    const int icon  = words.size() > 2 ? std::atoi(words[2].c_str()) : 0;
                    const int color = words.size() > 3 ? std::atoi(words[3].c_str()) : 0;
                    Out("  %s", Game::SetMapBlips(words[1], icon, color).c_str());
                }
                std::istringstream lines(Game::MapBlipsInfo());
                for (std::string l; std::getline(lines, l);) {
                    Out("  %s", l.c_str());
                }
            }
            else if (cmd == "markers") {
                // markers [agent]: the client world's map references per type, and an agent's "Player"
                // blip (docs/re/map_markers.md 9, checks 1-3). Reads only.
                uint64_t agent = 0;
                if (words.size() > 1 ? !eval(1, &agent) : !Eval("local", &agent, &error)) {
                    return fail();
                }
                SDK::C_MapReferenceManager *manager = nullptr;
                bool ready                          = false;
                uint32_t counts[SDK::C_MapReferenceManager::kTypes] {};
                const bool read = SDK::Try([&] {
                    const uintptr_t world = SDK::C_Agent::From(static_cast<uintptr_t>(agent))->GetWorld();
                    manager               = world ? SDK::At<SDK::C_World>(world)->GetMapReferences() : nullptr;
                    if (manager) {
                        ready = manager->IsReady();
                        for (int t = 0; t < SDK::C_MapReferenceManager::kTypes; ++t) {
                            counts[t] = manager->GetList(t).count;
                        }
                    }
                });
                if (!read || !manager) {
                    error = "no map reference manager (agent's world)";
                    return fail();
                }
                std::string line;
                for (int t = 0; t < SDK::C_MapReferenceManager::kTypes; ++t) {
                    line += " " + std::to_string(t) + ":" + std::to_string(counts[t]);
                }
                Out("  manager %p, ready %d; per type%s", static_cast<void *>(manager), ready ? 1 : 0, line.c_str());
                int32_t kind = 0;
                bool isLocal = false;
                SDK::Guid id {};
                uintptr_t blip = 0, vtable = 0, attached = 0;
                SDK::Vec3 at {}, pos {};
                SDK::Try([&] {
                    const auto *a = SDK::C_Agent::From(static_cast<uintptr_t>(agent));
                    kind          = a->GetKind();
                    isLocal       = a->IsLocal();
                    id            = a->GetPlayerId();
                    pos           = a->GetPosition();
                    if (const SDK::C_ObjectHandle *h = a->GetMapMarker()) {
                        blip = h->GetObject();
                    }
                    if (blip) {
                        vtable                       = SDK::VtableOf(blip);
                        const auto *reference        = SDK::At<SDK::C_MapReference>(blip);
                        at                           = reference->GetPosition();
                        const SDK::C_ObjectHandle *h = reference->GetAttachedAgent();
                        attached                     = h ? h->GetObject() : 0;
                    }
                });
                Out("  agent kind %d, local %d, player id %016llX%016llX, at %.2f %.2f %.2f", kind, isLocal ? 1 : 0, static_cast<unsigned long long>(id.high), static_cast<unsigned long long>(id.low), pos.x, pos.y, pos.z);
                if (!blip) {
                    Out("  no Player blip");
                }
                else {
                    Out("  blip %p (%s), at %.2f %.2f %.2f (%.2f m off), attached agent %p", reinterpret_cast<void *>(blip), vtable == SDK::Addresses().MapRef_PlayerVtable ? "Player" : "another class", at.x, at.y, at.z,
                        std::sqrt((at.x - pos.x) * (at.x - pos.x) + (at.y - pos.y) * (at.y - pos.y) + (at.z - pos.z) * (at.z - pos.z)), reinterpret_cast<void *>(attached));
                }
            }
            else if (cmd == "visual") {
                // visual <agent>: its visual rebuild (docs/re/visual_swap.md 6): request, job, swap pending,
                // the visual. Reads only; `loop 60 50 visual local` while changing the Na'vi's top.
                uint64_t agent = 0;
                if (!eval(1, &agent)) {
                    return fail();
                }
                int32_t request = 0;
                SDK::C_VisualJob *job = nullptr;
                uintptr_t jobVtable = 0, visual = 0;
                uint8_t pending = 0, state = 0, keep = 0;
                if (!SDK::Try([&] {
                        const auto *a = SDK::C_Agent::From(static_cast<uintptr_t>(agent));
                        request       = a->GetVisualRequest();
                        job           = a->GetVisualJob();
                        pending       = a->GetModelSwapPending();
                        visual        = a->GetGenderTrace9D0();
                        if (job) {
                            jobVtable = SDK::VtableOf(SDK::AddressOf(job));
                            state     = job->GetState();
                            keep      = job->KeepsAnimation() ? 1 : 0;
                        }
                    })) {
                    error = "unreadable agent";
                    return fail();
                }
                if (job) {
                    Out("  request %d, job %p (%s, state %u, keep animation %u), swap pending %u, visual %p", request, static_cast<void *>(job), jobVtable == SDK::Addresses().VisualJob_Vtable ? "VisualJob" : "another class", state, keep, pending,
                        reinterpret_cast<void *>(visual));
                }
                else {
                    Out("  request %d, no job, swap pending %u, visual %p", request, pending, reinterpret_cast<void *>(visual));
                }
            }
            else if (cmd == "boneproj") {
                // boneproj <agent> [bone]: an agent's bone in the world and where the overlay projects it
                // (screen 1920x1080 units), as the nametags do (test: does either jump between frames).
                uint64_t agent = 0;
                if (words.size() < 2 || !eval(1, &agent)) {
                    Out("error: boneproj <agent> [bone]");
                }
                else {
                    float w[16] {};
                    const char *bone = words.size() > 2 ? words[2].c_str() : "C_head";
                    if (!Game::AgentBoneWorld(static_cast<uintptr_t>(agent), bone, w)) {
                        Out("  no bone");
                    }
                    else {
                        float x = 0, y = 0, depth = 0;
                        const float at[3] {w[12], w[13] + 0.5f, w[14]};
                        const bool on = Game::WorldToScreen(at, 1920.0f, 1080.0f, x, y, depth);
                        Out("  %.3f %.3f %.3f screen %.1f %.1f %d", w[12], w[13], w[14], x, y, on ? 1 : 0);
                    }
                }
            }
            else if (cmd == "lookat") {
                // lookat <x y z> [distance height yaw] | lookat off: the camera on a world point (game/camera.h).
                if (words.size() >= 4) {
                    const float t[3] {std::strtof(words[1].c_str(), nullptr), std::strtof(words[2].c_str(), nullptr), std::strtof(words[3].c_str(), nullptr)};
                    const float d = words.size() > 4 ? std::strtof(words[4].c_str(), nullptr) : 3.0f;
                    const float hh = words.size() > 5 ? std::strtof(words[5].c_str(), nullptr) : 1.5f;
                    const float yaw = words.size() > 6 ? std::strtof(words[6].c_str(), nullptr) : 0.0f;
                    Game::SetLookAtCamera(true, t, d, hh, yaw);
                    Out("  looking at %.2f %.2f %.2f", t[0], t[1], t[2]);
                }
                else {
                    const float t[3] {};
                    Game::SetLookAtCamera(false, t, 0, 0, 0);
                    Out("  look-at camera off");
                }
            }
            else if (cmd == "hud") {
                // hud on|off: the game's whole HUD (game/hud.h); hud <piece> on|off: one piece of it.
                if (words.size() == 2) {
                    Game::SetHudHidden(words[1] == "off");
                    Out("  game HUD %s", words[1] == "off" ? "hidden" : "shown");
                }
                else if (words.size() == 3) {
                    Out("  piece %s: %s", words[1].c_str(), Game::SetHudPiece(words[1].c_str(), words[2] == "on") ? "set" : "not found");
                }
            }
            else if (cmd == "webui") {
                // webui on|off|toggle: the F6 web panel (core/application.h SetWebUi).
                const std::string mode = words.size() > 1 ? words[1] : "toggle";
                Core::WebUi(mode == "on" ? 1 : mode == "off" ? 0 : -1);
                Out("  web panel %s requested", mode.c_str());
            }
            else if (cmd == "shadertest") {
                static const char kShader[] = R"(
            cbuffer Geometry : register(b0) { float4 rect; };
            Texture2D image : register(t0);
            SamplerState imageSampler : register(s0);
            struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };

            Vertex VS(uint id : SV_VertexID) {
                const uint corners[6] = {0, 1, 2, 1, 3, 2};
                Vertex vertex;
                vertex.uv = float2(corners[id] & 1, corners[id] >> 1);
                vertex.position = float4(rect.xy + vertex.uv * rect.zw, 0, 1);
                return vertex;
            }

            float4 PS(Vertex vertex) : SV_Target {
                return image.Sample(imageSampler, vertex.uv);
            }
        )";
                const HMODULE module = GetModuleHandleW(L"d3dcompiler_47.dll");
                char path[MAX_PATH] {};
                if (module) {
                    GetModuleFileNameA(module, path, MAX_PATH);
                }
                const auto compile = module ? reinterpret_cast<D3DCompile_t>(GetProcAddress(module, "D3DCompile")) : nullptr;
                Out("  d3dcompiler_47: %s", module ? path : "not loaded");
                if (compile) {
                    for (const auto &[entry, target] : {std::pair {"VS", "vs_5_0"}, std::pair {"PS", "ps_5_0"}}) {
                        DWORD code      = 0;
                        const long hr   = CompileGuarded(compile, kShader, sizeof(kShader) - 1, entry, target, &code);
                        Out("  %s %s: hr 0x%08lx%s", entry, target, static_cast<unsigned long>(hr), code ? " (EXCEPTION)" : "");
                    }
                }
            }
            else if (cmd == "dealt") {
                // dealt <player id> <amount>: damage sent to the server as if our player hit them (tests).
                uint64_t playerId = 0;
                if (words.size() < 3 || !eval(1, &playerId)) {
                    error = error.empty() ? "dealt <player id> <amount>" : error;
                    return fail();
                }
                Game::QueueDamageDealt(playerId, std::strtof(words[2].c_str(), nullptr));
                Out("  %s damage for player %llu queued", words[2].c_str(), static_cast<unsigned long long>(playerId));
            }
            else if (cmd == "hostile") {
                // hostile 0|1: other players' characters friends / enemies to our reticle (the server's
                // pvp_hostile, here until its next rules; tests).
                const int mode = words.size() > 1 ? std::atoi(words[1].c_str()) : 1;
                Game::SetPvpHostile(mode);
                Out("  other players' characters: %s (enemies need pvp on)", mode == 1 ? "enemies" : "friends");
            }
            else if (cmd == "pickguid") {
                // pickguid <agent>: the client agent built with a registered look for that agent's entity: let ca.
                uint64_t agent = 0;
                Game::EntityGuid guid;
                if (!eval(1, &agent) || !Game::ReadEntityGuid(agent, &guid)) {
                    error = error.empty() ? "pickguid <agent>" : error;
                    return fail();
                }
                const uintptr_t built = Game::BuiltAgentOfEntity(guid);
                {
                    std::lock_guard lock(c.varsMutex);
                    c.vars["ca"] = built;
                }
                Out("  ca = 0x%llx", static_cast<unsigned long long>(built));
                if (!built) {
                    error = "not built yet";
                    return fail();
                }
            }
            else if (cmd == "humanlook") {
                // humanlook ok | humanlook failed: the attach script's outcome for the look just played
                // (game/human_look.cpp): kept as the last look that builds, or that look's new parts
                // dropped from the lists and the last one that built worn again.
                if (words.size() > 1 && words[1] == "ok") {
                    Game::HumanLookBuilt();
                }
                else if (words.size() > 1 && words[1] == "failed") {
                    Out("  %s", Game::HumanLookFailed().c_str());
                }
            }
            else if (cmd == "awaitbuilt") {
                // awaitbuilt <agent> <ms>: waits (without blocking) until the client has built that agent's
                // entity, then let ca as pickguid does. Not in time: the lines up to "#endawait" are
                // skipped and the lines after "awaitbuilt-else" in it run instead (or nothing).
                uint64_t agent = 0, ms = 0;
                Game::EntityGuid guid;
                if (!eval(1, &agent) || !eval(2, &ms)) {
                    error = error.empty() ? "awaitbuilt <agent> <ms>" : error;
                    return fail();
                }
                const ULONGLONG now = GetTickCount64();
                // Built, and its skeleton readable: a retarget set up on it before maps no bone. An agent
                // not there yet (0: "human" before its spawn) is waited for too.
                uintptr_t built = agent && Game::ReadEntityGuid(agent, &guid) ? Game::BuiltAgentOfEntity(guid) : 0;
                if (built && !Game::RetargetSkeletonReady(built)) {
                    built = 0;
                }
                uint64_t until = 0;
                {
                    std::lock_guard lock(c.varsMutex);
                    auto it = c.vars.find("_await_until");
                    if (it == c.vars.end() || !it->second) {
                        c.vars["_await_until"] = until = now + ms;
                    }
                    else {
                        until = it->second;
                    }
                    if (built) {
                        c.vars["ca"]           = built;
                        c.vars["_await_until"] = 0;
                    }
                }
                if (built) {
                    Out("  ca = 0x%llx (built)", static_cast<unsigned long long>(built));
                }
                else if (now < until) {
                    PushFront({line});
                    std::lock_guard lock(c.queueMutex);
                    c.resumeAt = now + 100;
                }
                else {
                    {
                        std::lock_guard lock(c.varsMutex);
                        c.vars["_await_until"] = 0;
                    }
                    // Skip to the block's end, keeping its "awaitbuilt-else" lines.
                    std::vector<Line> otherwise;
                    {
                        std::lock_guard lock(c.queueMutex);
                        bool inElse = false;
                        while (!c.queue.empty()) {
                            Line next = c.queue.front();
                            c.queue.pop_front();
                            if (next.text == "#endawait") {
                                break;
                            }
                            if (next.text == "awaitbuilt-else") {
                                inElse = true;
                                continue;
                            }
                            if (inElse) {
                                otherwise.push_back(next);
                            }
                        }
                    }
                    PushFront(otherwise);
                    error = "not built in time";
                    return fail();
                }
            }
            else if (cmd == "awaitbuilt-else") {
                // Reached after a built awaitbuilt: its fallback lines are skipped.
                std::lock_guard lock(c.queueMutex);
                while (!c.queue.empty()) {
                    const bool end = c.queue.front().text == "#endawait";
                    c.queue.pop_front();
                    if (end) {
                        break;
                    }
                }
            }
            else if (cmd == "#endawait") {
                // The end of an awaitbuilt block: nothing to run.
            }
            else if (cmd == "unnpc") {
                // s unnpc <record>: an NPC spawned by s npc (its spawn record, npcr) despawned.
                uint64_t record = 0;
                if (!eval(1, &record)) {
                    return fail();
                }
                if (record) {
                    Game::DespawnNpc(record);
                }
                Out("  despawn 0x%llx", static_cast<unsigned long long>(record));
            }
            else if (cmd == "cfg") {
                uint64_t agent = 0;
                if (!eval(1, &agent)) {
                    return fail();
                }
                char name[128] {};
                Out("  %s", Game::ReadAgentConfigName(agent, name, sizeof(name)) ? name : "(no config name)");
            }
            else if (cmd == "chars") {
                const auto characters = Game::LastNativeCharacters();
                Out("  %zu characters; me 0x%llx, local 0x%llx", characters.size(), static_cast<unsigned long long>(ServerAgentOfLocal()), static_cast<unsigned long long>(LocalAgent()));
                for (size_t i = 0; i < characters.size(); ++i) {
                    uint64_t age        = 0;
                    const auto replica = Game::ReplicaOfPlayer(characters[i].playerId, &age);
                    Out("  c%zu 0x%llx  r%zu 0x%llx (%llu ms ago)  p%zu %llu%s", i, static_cast<unsigned long long>(characters[i].agent), i, static_cast<unsigned long long>(replica), static_cast<unsigned long long>(age), i,
                        static_cast<unsigned long long>(characters[i].playerId), characters[i].mountDriven ? "  mounted" : "");
                }
            }
            else if (cmd == "census") {
                // census [radius m]: the client's animated agents around us (NPCs, wildlife, players).
                uint64_t radius = 150;
                if (words.size() > 1 && !eval(1, &radius)) {
                    return fail();
                }
                float at[3] {};
                const uintptr_t local = LocalAgent();
                if (!local || !ReadRaw(local + 0x94, at, sizeof(at))) {
                    error = "no local agent";
                    return fail();
                }
                std::istringstream lines(Game::AnimatedCensus(at, static_cast<float>(radius)));
                for (std::string l; std::getline(lines, l);) {
                    Out("  %s", l.c_str());
                }
            }
            else if (cmd == "npc") {
                // s npc <config>: an NPC 4 m in front of us on the game's server; lets npca (agent) and npcr (its spawn record).
                float at[3] {}, heading = 0.0f;
                const uintptr_t me = ServerAgentOfLocal();
                if (words.size() < 2 || !me || !ReadRaw(me + 0x94, at, sizeof(at)) || !ReadRaw(me + 0xA0, &heading, 4)) {
                    error = "s npc <config> (in the world)";
                    return fail();
                }
                at[0] += 4.0f * std::sin(heading);
                at[2] += 4.0f * std::cos(heading);
                uintptr_t record      = 0;
                const uintptr_t agent = Game::SpawnNpcAt(words[1].c_str(), at, heading + 3.14159265f, &record);
                {
                    std::lock_guard lock(c.varsMutex);
                    c.vars["npca"] = agent;
                    c.vars["npcr"] = record;
                }
                Out("  npca = 0x%llx (agent), npcr = 0x%llx (record)", static_cast<unsigned long long>(agent), static_cast<unsigned long long>(record));
            }
            else if (cmd == "retarget") {
                // retarget <target> <source> [scale] | retarget off: the runtime retarget test on client
                // agents (docs/re/play_as_human.md 11). AvatarMP/console/human.txt sets it all up.
                uint64_t target = 0, source = 0;
if (words.size() > 3 && words[1] == "lift") {
                    // retarget lift <bone> <offset> | retarget lift -1 0: test, one target bone pushed each evaluation
                    Game::SetRetargetLift(std::atoi(words[2].c_str()), std::strtof(words[3].c_str(), nullptr));
                    Out("  lift %s %s", words[2].c_str(), words[3].c_str());
                }
                else                 if (words.size() > 3 && words[1] == "switch") {
                    Game::SetRetargetSwitch(words[2].c_str(), words[3] == "on");
                    Out("  %s %s", words[2].c_str(), words[3].c_str());
                }
                else if (words.size() > 2 && words[1] == "noweapon") {
                    Game::SetRetargetNoNpcWeapon(words[2] == "on");
                    Out("  noweapon %s", words[2].c_str());
                }
                else if (words.size() > 2 && words[1] == "rebuild") {
                    Game::SetRetargetRebuild(words[2] == "on");
                    Out("  rebuild %s", words[2].c_str());
                }
                else if (words.size() > 2 && words[1] == "spread") {
                    Game::SetRetargetSpread(std::strtof(words[2].c_str(), nullptr));
                    Out("  arm spread %s m", words[2].c_str());
                }
                else if (words.size() > 2 && words[1] == "yaw") {
                    Game::SetRetargetYawOffset(std::strtof(words[2].c_str(), nullptr));
                    Out("  human turned %s degrees", words[2].c_str());
                }
                else if (words.size() > 1 && words[1] == "only") {
                    // retarget only [a | a..b | !a | !a..b]...: with an exclusion, all others (0..2047, the
                    // retarget's bone table). A bone no skeleton has (only 2000) leaves none, not all.
                    constexpr int kBones = 2048;
                    std::vector<char> in(kBones, 0);
                    bool any = false;
                    for (size_t i = 2; i < words.size(); ++i) {
                        any |= words[i][0] == '!';
                    }
                    if (any) {
                        std::fill(in.begin(), in.end(), 1);
                    }
                    for (size_t i = 2; i < words.size(); ++i) {
                        const bool out = words[i][0] == '!';
                        const std::string w = out ? words[i].substr(1) : words[i];
                        const size_t dots = w.find("..");
                        const int a = std::atoi(w.c_str()), b = dots == std::string::npos ? a : std::atoi(w.c_str() + dots + 2);
                        for (int k = std::max(0, a); k <= b && k < kBones; ++k) {
                            in[k] = out ? 0 : 1;
                        }
                    }
                    std::vector<int> bones;
                    for (int k = 0; k < kBones; ++k) {
                        if (in[k]) {
                            bones.push_back(k);
                        }
                    }
                    if (bones.empty() && words.size() > 2) {
                        bones.push_back(kBones); // nothing in range: an empty filter would mean all bones
                    }
                    Game::SetRetargetOnly(bones);
                    Out("  retarget only %zu bones", bones.size());
                }
                else if (words.size() > 2 && words[1] == "side") {
                    Game::SetRetargetSideBySide(words[2] == "on");
                    Out("  side by side %s", words[2].c_str());
                }
                else if (words.size() > 2 && words[1] == "mode") {
                    Game::SetRetargetMode(static_cast<uint32_t>(std::strtoul(words[2].c_str(), nullptr, 10)));
                    Out("  retarget mode %s", words[2].c_str());
                }
                else if (words.size() > 1 && words[1] == "off") {
                    Game::SetRetargetTest(0, 0, 0.72f);
                    Out("  retarget off");
                }
                else if (words.size() < 3 || !eval(1, &target) || !eval(2, &source)) {
                    error = "retarget <target> <source> [scale] | retarget off";
                    return fail();
                }
                else {
                    Game::SetRetargetTest(target, source, words.size() > 3 ? std::strtof(words[3].c_str(), nullptr) : 0.72f);
                    Out("  retarget 0x%llx <- 0x%llx", static_cast<unsigned long long>(target), static_cast<unsigned long long>(source));
                }
            }
            else if (cmd == "rfollow") {
                // s rfollow <server target> <server source> | s rfollow off: the human's server agent
                // follows ours, its replica ours every frame, the Na'vi hidden, the camera a human's.
                uint64_t target = 0, source = 0;
                if (words.size() > 1 && words[1] == "off") {
                    Game::SetRetargetFollow(0, 0);
                    Out("  follow off");
                }
                else if (words.size() < 3 || !(words[1] == "human" ? (target = Game::HumanPlayerAgent()) != 0 : eval(1, &target)) || !eval(2, &source)) {
                    error = "s rfollow <server target | human> <server source> | s rfollow off";
                    return fail();
                }
                else {
                    Game::SetRetargetFollow(target, source);
                    Out("  follow on");
                }
            }
            else if (cmd == "assets") {
                // assets log on|off | assets map <game path> <file> | assets unmap <game path> | assets list
                // (game/asset_override.h): the game's files served from ours; the paths it opens logged.
                const std::string sub = words.size() > 1 ? words[1] : "list";
                if (sub == "log" && words.size() > 2) {
                    Game::SetAssetLogging(words[2] == "on");
                    Out("  asset paths %s (AvatarMP/asset_paths.log)", words[2] == "on" ? "logged" : "no longer logged");
                }
                else if (sub == "tint" && words.size() > 5) {
                    // assets tint <texture path or name> <r> <g> <b> (0..255)
                    std::string why;
                    if (!Game::TintTexture(words[2], std::stof(words[3]) / 255.0f, std::stof(words[4]) / 255.0f, std::stof(words[5]) / 255.0f, &why)) {
                        error = why;
                        return fail();
                    }
                    Out("  %s tinted", words[2].c_str());
                }
                else if (sub == "fill" && words.size() > 5) {
                    // assets fill <texture path or name> <r> <g> <b> [a] (0..255): one colour (masks, normals too)
                    uint8_t rgba[4] {0, 0, 0, 255};
                    for (size_t k = 0; k < 4 && 3 + k < words.size(); ++k) {
                        rgba[k] = static_cast<uint8_t>(std::clamp(std::atoi(words[3 + k].c_str()), 0, 255));
                    }
                    std::string why;
                    if (!Game::FillTexture(words[2], rgba, &why)) {
                        error = why;
                        return fail();
                    }
                    Out("  %s filled %d %d %d %d", words[2].c_str(), rgba[0], rgba[1], rgba[2], rgba[3]);
                }
                else if (sub == "restore" && words.size() > 2) {
                    // assets restore <texture path or name>: the game's own back
                    std::string why;
                    if (!Game::RestoreTexture(words[2], &why)) {
                        error = why;
                        return fail();
                    }
                    Out("  %s restored", words[2].c_str());
                }
                else if (sub == "upload" && words.size() > 3) {
                    // assets upload <texture game path> <our STF file>: served, and shown now if loaded
                    std::string why;
                    const std::string file = words[3].find(':') == std::string::npos ? Core::gProjectPath + "\\..\\" + words[3] : words[3];
                    if (!Game::ShowTexture(words[2], file, &why)) {
                        error = why;
                        return fail();
                    }
                    Out("  %s shown from %s", words[2].c_str(), file.c_str());
                }
                else if (sub == "reload" && words.size() > 2) {
                    Game::ReloadAssetOverride(words[2]);
                    Out("  %s loaded anew on its next request", words[2].c_str());
                }
                else if (sub == "ds" && words.size() > 2) {
                    Game::SetDirectStorageLog(std::atoi(words[2].c_str()));
                    Out("  the next %s DirectStorage reads traced", words[2].c_str());
                }
                else if (sub == "map" && words.size() > 3) {
                    Game::SetAssetOverride(words[2], words[3]);
                    Out("  %s -> %s", words[2].c_str(), words[3].c_str());
                }
                else if (sub == "save" && words.size() > 3) {
                    // assets save <game path, spaces allowed> <file>
                    std::string path = words[2];
                    for (size_t i = 3; i + 1 < words.size(); ++i) {
                        path += " " + words[i];
                    }
                    const std::string &to = words.back();
                    size_t size = 0;
                    if (Game::SaveGameFile(path, to, &size)) {
                        Out("  %s: %zu bytes to %s", path.c_str(), size, to.c_str());
                    }
                    else {
                        error = "not read (path? the game's own file)";
                        return fail();
                    }
                }
                else if (sub == "dump") {
                    Game::SetAssetDump(words.size() > 2 ? words[2] : std::string());
                    Out("  dump %s", words.size() > 2 ? words[2].c_str() : "off");
                }
                else if (sub == "unmap" && words.size() > 2) {
                    Game::SetAssetOverride(words[2], {});
                    Out("  %s: the game's own again", words[2].c_str());
                }
                else {
                    for (const auto &[from, to] : Game::AssetOverrides()) {
                        Out("  %s -> %s", from.c_str(), to.c_str());
                    }
                }
            }
            else if (cmd == "visible") {
                // visible <client agent> on|off: shown or hidden (photo mode's toggle, game/server_world.h).
                uint64_t agent = 0;
                if (!eval(1, &agent) || words.size() < 3) {
                    error = error.empty() ? "visible <client agent> on|off" : error;
                    return fail();
                }
                Out("  %s", Game::SetAgentVisible(static_cast<uintptr_t>(agent), words[2] == "on") ? "done" : "failed");
            }
            else if (cmd == "form") {
                // form <config> [flying|ground] [scale] | form off | form: play a creature, an AMP suit, an
                // aircraft... instead of the Na'vi (game/forms.h); no argument: what is played, ours and others'.
                if (words.size() > 1 && (words[1] == "off" || words[1] == "navi")) {
                    Game::StopForm();
                    Out("  back to the Na'vi");
                }
                else if (words.size() > 1) {
                    int flying  = -1;
                    float scale = 0.0f;
                    for (size_t i = 2; i < words.size(); ++i) {
                        if (words[i] == "flying" || words[i] == "fly") {
                            flying = 1;
                        }
                        else if (words[i] == "ground") {
                            flying = 0;
                        }
                        else {
                            scale = std::strtof(words[i].c_str(), nullptr);
                        }
                    }
                    Out("  %s", Game::PlayForm(words[1], flying, scale).c_str());
                }
                for (const auto &info : Game::FormsInfo()) {
                    Out("  %s", info.c_str());
                }
            }
            else if (cmd == "humanlook") {
                // humanlook off: back to the Na'vi from Human.play / F8 (game/human_look.h).
                Game::StopHumanPlayer();
                Out("  back to the Na'vi");
            }
            else if (cmd == "human") {
                // human on [config] | human off | human respawn: play as a human NPC walked natively where our
                // Na'vi goes; respawn: made again (new clothes, Human.play).
                if (words.size() > 1 && words[1] == "respawn") {
                    Game::RespawnHumanPlayer();
                    Out("  made again");
                }
                else {
                    const bool on     = words.size() > 1 && (words[1] == "on" || words[1] == "follow");
                    const bool follow = words.size() > 1 && words[1] == "follow"; // test: Na'vi shown, camera untouched
                    Game::SetHumanPlayer(on, on && words.size() > 2 ? words[2] : std::string(), follow);
                    Out("  %s", on ? "playing as a human" : "back to the Na'vi");
                }
            }
            else if (cmd == "walk") {
                // s walk <metres> <m/s>: the test NPC (npca) walks that far ahead of where it faces.
                uint64_t agent = 0;
                {
                    std::lock_guard lock(c.varsMutex);
                    agent = c.vars.count("npca") ? c.vars["npca"] : 0;
                }
                float at[3] {}, heading = 0.0f;
                if (words.size() < 3 || !agent || !ReadRaw(agent + 0x94, at, sizeof(at)) || !ReadRaw(agent + 0xA0, &heading, 4)) {
                    error = "s walk <metres> <m/s> (after s npc)";
                    return fail();
                }
                const float metres = std::strtof(words[1].c_str(), nullptr), speed = std::strtof(words[2].c_str(), nullptr);
                at[0] += metres * std::sin(heading);
                at[2] += metres * std::cos(heading);
                Out("  %s", Game::WalkNpcTo(agent, at, speed).c_str());
            }
            else if (cmd == "find" || cmd == "findptr") {
                // find <text> | findptr <expr>: up to 32 addresses in committed read/write memory holding
                // that text (bytes, no terminator) or that pointer value.
                if (words.size() < 2) {
                    error = "find <text> | findptr <expr>";
                    return fail();
                }
                std::string needle;
                if (cmd == "find") {
                    for (size_t i = 1; i < words.size(); ++i) {
                        needle += (i > 1 ? " " : "") + words[i];
                    }
                }
                else {
                    uint64_t value = 0;
                    if (!eval(1, &value)) {
                        return fail();
                    }
                    needle.assign(reinterpret_cast<const char *>(&value), 8);
                }
                size_t found = 0;
                MEMORY_BASIC_INFORMATION mbi {};
                for (uintptr_t at = 0x10000; at < 0x7FF000000000ull && found < 32 && VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)); at = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
                    const DWORD prot = mbi.Protect & 0xFF;
                    if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) || !(prot == PAGE_READWRITE || prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE_READWRITE)) {
                        continue;
                    }
                    // Read in chunks through ReadProcessMemory (a page freed meanwhile fails the read
                    // instead of faulting), chunks overlapping by the needle's length.
                    static std::vector<char> chunk(1 << 16);
                    const uintptr_t regionBegin = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
                    const uintptr_t regionEnd   = regionBegin + mbi.RegionSize;
                    for (uintptr_t at2 = regionBegin; at2 < regionEnd && found < 32;) {
                        const size_t want = static_cast<size_t>(std::min<uintptr_t>(chunk.size(), regionEnd - at2));
                        SIZE_T got = 0;
                        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(at2), chunk.data(), want, &got) || got < needle.size()) {
                            break;
                        }
                        const char *b = chunk.data(), *e = chunk.data() + got;
                        for (const char *p = b; found < 32;) {
                            p = std::search(p, e, needle.begin(), needle.end());
                            if (p == e) {
                                break;
                            }
                            const uintptr_t address = at2 + static_cast<uintptr_t>(p - b);
                            if (cmd == "find" || (address % 8) == 0) {
                                Out("  0x%llx", static_cast<unsigned long long>(address));
                                ++found;
                            }
                            ++p;
                        }
                        if (got <= needle.size()) {
                            break;
                        }
                        at2 += got - needle.size() + 1;
                    }
                }
                Out("  %zu found", found);
            }
            else if (cmd == "pickat") {
                // pickat <config> <x> <y> <z>: the client agent of that config nearest that point: let ca.
                if (words.size() < 5) {
                    error = "pickat <config> <x> <y> <z>";
                    return fail();
                }
                const float at[3] = {std::strtof(words[2].c_str(), nullptr), std::strtof(words[3].c_str(), nullptr), std::strtof(words[4].c_str(), nullptr)};
                const uintptr_t agent = Game::NearestAnimated(words[1], at);
                {
                    std::lock_guard lock(c.varsMutex);
                    c.vars["ca"] = agent;
                }
                Out("  ca = 0x%llx", static_cast<unsigned long long>(agent));
            }
            else if (cmd == "pick") {
                // pick <config>: the nearest client agent of that config animated lately: let ca.
                float at[3] {};
                const uintptr_t local = LocalAgent();
                if (words.size() < 2 || !local || !ReadRaw(local + 0x94, at, sizeof(at))) {
                    error = "pick <config>";
                    return fail();
                }
                // pick <config> <n>: the n-th nearest (0 the nearest).
                const size_t rank = words.size() > 2 ? static_cast<size_t>(std::strtoul(words[2].c_str(), nullptr, 0)) : 0;
                const uintptr_t agent = Game::NearestAnimated(words[1], at, rank);
                {
                    std::lock_guard lock(c.varsMutex);
                    c.vars["ca"] = agent;
                }
                Out("  ca = 0x%llx", static_cast<unsigned long long>(agent));
            }
            else if (cmd == "canim") {
                // canim <state>: the picked client agent's graph asked into a named state.
                uint64_t agent = 0;
                {
                    std::lock_guard lock(c.varsMutex);
                    agent = c.vars.count("ca") ? c.vars["ca"] : 0;
                }
                Out("  %s: %s", words.size() > 1 ? words[1].c_str() : "?", words.size() > 1 && Game::RequestClientAnimState(agent, words[1]) ? "requested" : "FAILED");
            }
            else if (cmd == "anim") {
                // s anim [state]: the test NPC (npcr) plays an animation state in a loop; no state: stops.
                uint64_t record = 0;
                {
                    std::lock_guard lock(c.varsMutex);
                    record = c.vars.count("npcr") ? c.vars["npcr"] : 0;
                }
                const std::string state = words.size() > 1 ? words[1] : std::string();
                Out("  %s: %s", state.empty() ? "stop" : state.c_str(), Game::SetNpcActivity(record, state) ? "ok" : "FAILED");
            }
            else if (cmd == "propnew" && words.size() > 3) {
                // propnew <name> <template prop> <graph object game path, spaces allowed> [#fields: 1 +0x00, 2 +0x08, 4 +0x10 made ours]
                std::string path = words[3];
                size_t last      = words.size();
                int fields       = 31;
                if (last > 4 && words[last - 1].size() >= 2 && words[last - 1][0] == '#') {
                    fields = std::atoi(words[last - 1].c_str() + 1);
                    --last;
                }
                for (size_t i = 4; i < last; ++i) {
                    path += " " + words[i];
                }
                Out("  %s (fields %d): %s", words[1].c_str(), fields, Game::RegisterCustomProp(words[1], path, words[2], fields).c_str());
            }
            else if (cmd == "skel2d" && words.size() > 2) {
                // skel2d <width> <height>: the retargeted human's bones on screen (x y parent), one line a bone
                const float w = std::strtof(words[1].c_str(), nullptr), h = std::strtof(words[2].c_str(), nullptr);
                static float positions[2048 * 3];
                static int parents[2048];
                Game::SetRetargetSwitch("skel", true);
                const int n = Game::RetargetSkeleton(positions, parents, 2048);
                for (int b = 0; b < n; ++b) {
                    float x = 0, y = 0, d = 0;
                    if (Game::WorldToScreen(positions + b * 3, w, h, x, y, d)) {
                        Out("  b %d %.1f %.1f %d", b, x, y, parents[b]);
                    }
                }
                Out("  %d bones", n);
            }
            else if (cmd == "attached" && words.size() > 1) {
                // attached <agent> [index on|off]: the objects attached to its render component (test)
                uint64_t agent = 0;
                if (!eval(1, &agent)) {
                    return fail();
                }
                const int index = words.size() > 3 ? std::atoi(words[2].c_str()) : -1;
                const int show  = words.size() > 3 ? (words[3] == "on" ? 1 : 0) : -1;
                uintptr_t objects[64] {};
                const int n = Game::AttachedObjects(static_cast<uintptr_t>(agent), index, show, objects, 64);
                for (int i = 0; i < n && i < 64; ++i) {
                    Out("  %d: %p", i, reinterpret_cast<void *>(objects[i]));
                }
                Out("  %d attached", n);
            }
            else if (cmd == "nearfind" && words.size() > 4) {
                // nearfind x y z tol [stride]: three floats stride apart (4: transposed 3x4 rows) (4-byte aligned) within tol of x y z, in committed
                // readable memory, private or mapped (max 40)
                const float target[3] = {std::strtof(words[1].c_str(), nullptr), std::strtof(words[2].c_str(), nullptr), std::strtof(words[3].c_str(), nullptr)};
                uintptr_t hits[40] {};
                const size_t stride = words.size() > 5 ? std::strtoul(words[5].c_str(), nullptr, 10) : 1;
                const int found = FindNear(target, std::strtof(words[4].c_str(), nullptr), hits, 40, stride ? stride : 1);
                for (int i = 0; i < found; ++i) {
                    Out("  %p", reinterpret_cast<void *>(hits[i]));
                }
                Out("  %d found", found);
            }
            else if (cmd == "memfind" && words.size() > 1) {
                // memfind <expr> [width 8|4]: where that value sits in the process's committed private memory (max 40)
                uint64_t value = 0;
                if (!eval(1, &value)) {
                    return fail();
                }
                const size_t width = words.size() > 2 && words[2] == "4" ? 4 : 8;
                uintptr_t hits[40] {};
                const int found = FindInMemory(value, width, hits, 40);
                for (int i = 0; i < found; ++i) {
                    Out("  %p", reinterpret_cast<void *>(hits[i]));
                }
                Out("  %d found", found);
            }
            else if (cmd == "slotcolor" && words.size() > 1) {
                // slotcolor <slot> [index r g b]: the worn colour feature's four colours (game/customization.h), one set
                const uint32_t slot = static_cast<uint32_t>(std::strtoul(words[1].c_str(), nullptr, 0));
                Game::SlotColors colors;
                std::string item;
                if (!Game::ReadSlotColors(slot, colors, &item)) {
                    error = "nothing with colours worn in that slot";
                    return fail();
                }
                if (words.size() > 5) {
                    const int index = std::atoi(words[2].c_str()) & 3;
                    for (int k = 0; k < 3; ++k) {
                        colors.color[index][k] = std::strtof(words[3 + k].c_str(), nullptr);
                    }
                    Out("  write: %s", Game::WriteSlotColors(slot, colors) ? "ok" : "FAILED");
                }
                Out("  %s", item.c_str());
                for (int c = 0; c < 4; ++c) {
                    Out("  %d: %.3f %.3f %.3f  rough %.3f", c, colors.color[c][0], colors.color[c][1], colors.color[c][2], colors.hasRoughness ? colors.roughness[c] : -1.0f);
                }
            }
            else if (cmd == "worn") {
                // s worn: what our character wears, slot by slot, and its outfit overrides
                const uintptr_t me = ServerAgentOfLocal();
                Out("  %s", Game::DescribeWorn(me).c_str());
                Out("  overrides: %s", Game::ReadOverrides(me).c_str());
            }
            else if (cmd == "reequipitem" || cmd == "reequip") {
                // reequip[item] ...: what characters wear already shows item colours (game/customization.h
                // RefreshWorn: their copies patched; wearing again restarted their idle animation)
                Out("  %d patched now (a scan follows)", Game::RefreshWorn());
            }
            else if (cmd == "findf" && words.size() > 1) {
                // findf <float>...: where these floats lie in a row in readable memory (up to 48 places)
                std::vector<float> values;
                for (size_t i = 1; i < words.size(); ++i) {
                    values.push_back(std::strtof(words[i].c_str(), nullptr));
                }
                std::vector<uintptr_t> places;
                uintptr_t at = 0x10000, found[48];
                MEMORY_BASIC_INFORMATION mbi {};
                while (places.size() < 48 && VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)) == sizeof(mbi)) {
                    const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                    if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
                        const size_t n = FindPattern(reinterpret_cast<const uint8_t *>(at), end - at, reinterpret_cast<const uint8_t *>(values.data()), values.size() * sizeof(float), found, 48 - places.size());
                        places.insert(places.end(), found, found + n);
                    }
                    at = end;
                }
                for (const uintptr_t place : places) {
                    Out("  %016llX", static_cast<unsigned long long>(place));
                }
                Out("  %zu found", places.size());
            }
            else if (cmd == "capsule") {
                // capsule | capsule human on [height ratio 0.667] [radius ratio 0.75] | capsule human off
                // (game/human_capsule.h): the local player's collision capsule at human size.
                if (words.size() > 2 && words[1] == "human") {
                    const bool on = words[2] == "on";
                    const float h = words.size() > 3 ? std::strtof(words[3].c_str(), nullptr) : 0.667f;
                    const float r = words.size() > 4 ? std::strtof(words[4].c_str(), nullptr) : 0.75f;
                    std::string why;
                    if (!Game::SetHumanCapsule(on, h, r, why)) {
                        error = why;
                        return fail();
                    }
                }
                for (const auto &line : Game::HumanCapsuleInfo()) {
                    Out("  %s", line.c_str());
                }
            }
            else if (cmd == "pos") {
                // s pos: our character's position
                float p[3] {};
                if (!Game::NativeMount::ReadPosition(ServerAgentOfLocal(), p)) {
                    error = "no position";
                    return fail();
                }
                Out("  %.2f %.2f %.2f", p[0], p[1], p[2]);
            }
            else if (cmd == "tp" && words.size() > 3) {
                // s tp <x> <y> <z> [heading rad]: our character teleported there by the game (game/teleport.h, not instant)
                const float p[3] = {std::strtof(words[1].c_str(), nullptr), std::strtof(words[2].c_str(), nullptr), std::strtof(words[3].c_str(), nullptr)};
                const float heading = words.size() > 4 ? std::strtof(words[4].c_str(), nullptr) : 0.0f;
                Out("  teleport %s", Game::RequestTeleport(ServerAgentOfLocal(), p, heading, false) ? "requested" : "REFUSED");
            }
            else if (cmd == "marker") {
                // marker: the map's waypoint or last marker and the ground there (game/map_teleport.h)
                float p[3] {}, ground = 0.0f;
                bool waypoint = false;
                if (!Game::ReadMapTarget(p, &waypoint)) {
                    error = "no waypoint or marker";
                    return fail();
                }
                const bool hit = Game::GroundHeight(p[0], p[2], &ground, p[1]);
                Out("  %s %.2f %.2f %.2f; ground %s %.2f", waypoint ? "waypoint" : "marker", p[0], p[1], p[2], hit ? "at" : "not found", ground);
            }
            else if (cmd == "ground") {
                // ground [x z]: the ground under there (default: where our character is), and with "go" our character put on it
                Game::LocalPlayerState me;
                float x = 0.0f, z = 0.0f, y = 0.0f;
                if (words.size() > 2 && words[1] != "go") {
                    x = std::strtof(words[1].c_str(), nullptr);
                    z = std::strtof(words[2].c_str(), nullptr);
                }
                else if (Game::ReadLocalPlayer(me)) {
                    x = me.position[0];
                    z = me.position[2];
                }
                if (!Game::GroundHeight(x, z, &y, NAN)) {
                    error = "no ground found";
                    return fail();
                }
                Out("  ground at %.2f %.2f %.2f", x, y, z);
            }
            else if (cmd == "mapfind") {
                Out("  %s", Game::FindMapComponent().c_str());
            }
            else if (cmd == "paint" && words.size() > 2 && words[1] == "pose") {
                // paint pose <bone>: that bone's drawn matrix and our entity (game/paint_pose.h)
                Game::DescribePaintPose(words[2]);
                Sleep(100);
                Out("  %s", Game::DescribePaintPose(words[2]).c_str());
            }
            else if (cmd == "paint" && words.size() > 3) {
                // paint <item name> <body|head|arms> <r|g|rg|none|stripes|checker|clear>: a test mask of ours on
                // that paint item (game/warpaint.h)
                uint8_t guid[16];
                bool known = false;
                for (const auto &item : Game::GetCatalog()) {
                    if (item.name == words[1]) {
                        std::memcpy(guid, item.guid, 16);
                        known = true;
                        break;
                    }
                }
                const Game::PaintPart part = words[2] == "head" ? Game::PaintPart::Head : words[2] == "arms" ? Game::PaintPart::Arms : Game::PaintPart::Body;
                const std::string &what    = words[3];
                constexpr int side         = 256;
                std::vector<uint8_t> rg;
                if (what != "clear") {
                    rg.assign(side * side * 2, 0);
                    for (int y = 0; y < side; ++y) {
                        for (int x = 0; x < side; ++x) {
                            uint8_t *t = &rg[(y * side + x) * 2];
                            if (what == "r" || what == "rg") {
                                t[0] = 255;
                            }
                            if (what == "g" || what == "rg") {
                                t[1] = 255;
                            }
                            if (what == "stripes") {
                                t[(y / 16) % 2] = 255;
                            }
                            if (what == "checker") {
                                t[((x / 32) + (y / 32)) % 2] = 255;
                            }
                        }
                    }
                }
                std::string why;
                if (!known) {
                    error = "unknown item (item_catalog.txt names)";
                    return fail();
                }
                if (!Game::SetItemPaint(guid, part, rg, side, &why)) {
                    error = why;
                    return fail();
                }
                Out("  %s %s: %s", words[1].c_str(), words[2].c_str(), what.c_str());
            }
            else if (cmd == "place" && words.size() > 4) {
                // s place <agent> <x> <y> <z> [heading]: an agent put there (PlaceEntity), e.g. a leftover test NPC sent away
                uint64_t agent = 0;
                if (!eval(1, &agent)) {
                    return fail();
                }
                const float p[3] = {std::strtof(words[2].c_str(), nullptr), std::strtof(words[3].c_str(), nullptr), std::strtof(words[4].c_str(), nullptr)};
                const float heading = words.size() > 5 ? std::strtof(words[5].c_str(), nullptr) : 0.0f;
                Out("  place %s", Game::PlaceEntity(static_cast<uintptr_t>(agent), p, heading) ? "done" : "FAILED");
            }
            else if (cmd == "ghost" && words.size() > 2) {
                // ghost <agent> on|off: a client agent hidden where it stands (a stale replica left by a test NPC)
                uint64_t agent = 0;
                if (!eval(1, &agent)) {
                    return fail();
                }
                Out("  %s", Game::SetReplicaHidden(static_cast<uintptr_t>(agent), words[2] == "on") ? "done" : "FAILED");
            }
            else if (cmd == "tpm") {
                Out("  %s", Game::RequestMapTeleport().c_str());
            }
            else if (cmd == "watch") {
                // watch <expr> [length 0x40] [ms 3000]: who writes there (guard page, callers); watch: the result
                if (words.size() > 1) {
                    uint64_t at = 0, length = 0x40, ms = 3000;
                    if (!eval(1, &at) || (words.size() > 2 && !eval(2, &length)) || (words.size() > 3 && !eval(3, &ms))) {
                        return fail();
                    }
                    std::string error;
                    if (!WatchStart(at, static_cast<size_t>(length), std::min<uint64_t>(ms, 10000), error)) {
                        Out("  error: %s", error.c_str());
                    }
                    else {
                        Out("  watching %016llX +0x%llX for %llu ms", static_cast<unsigned long long>(at), static_cast<unsigned long long>(length), static_cast<unsigned long long>(ms));
                    }
                }
                else {
                    const uintptr_t base = TheConsole().base;
                    Out("  %s: %u faults, %u writes in range, %u callers, %u dropped", gWatch.active ? "running" : "ended", gWatch.faults, gWatch.writes, gWatch.hitCount, gWatch.dropped);
                    for (uint32_t i = 0; i < gWatch.hitCount; ++i) {
                        std::string chain;
                        for (const uintptr_t f : gWatch.hits[i].frames) {
                            char text[32];
                            if (f >= base && f < base + 0x20000000) {
                                std::snprintf(text, sizeof(text), " %llX", static_cast<unsigned long long>(f - base + kPreferredBase));
                            }
                            else {
                                std::snprintf(text, sizeof(text), " (%llX)", static_cast<unsigned long long>(f));
                            }
                            chain += text;
                        }
                        Out("  x%u tid %u:%s", gWatch.hits[i].count, gWatch.hits[i].thread, chain.c_str());
                    }
                }
            }
            else if (cmd == "findnear" && words.size() > 1) {
                // findnear <a> <b> <radius>: aligned floats f[0] within radius of a and f[1] or f[2] within radius of
                // b, kept with their values (up to 3000000); findnear again: those whose values moved since
                // Doubles: kept floats would be found again by the next scan (its own vectors).
                struct Candidate {
                    uintptr_t at;
                    double v[3];
                };
                static std::vector<Candidate> candidates;
                static std::vector<Candidate> before;
                if (words[1] == "keep") {
                    // findnear keep: the candidates kept aside; findnear new: candidates of the last scan not among them
                    before = candidates;
                    Out("  %zu kept", before.size());
                }
                else if (words[1] == "new") {
                    std::vector<uintptr_t> old;
                    old.reserve(before.size());
                    for (const auto &c : before) {
                        old.push_back(c.at);
                    }
                    std::sort(old.begin(), old.end());
                    int shown = 0;
                    for (const auto &c : candidates) {
                        if (!std::binary_search(old.begin(), old.end(), c.at) && ++shown <= 300) {
                            Out("  %016llX %.2f %.2f %.2f", static_cast<unsigned long long>(c.at), c.v[0], c.v[1], c.v[2]);
                        }
                    }
                    Out("  %d new of %zu", shown, candidates.size());
                }
                else if (words[1] == "and") {
                    // findnear and: the candidates of the last scan also in the kept ones (moved with what you follow)
                    std::vector<uintptr_t> old;
                    for (const auto &c : before) {
                        old.push_back(c.at);
                    }
                    std::sort(old.begin(), old.end());
                    std::vector<Candidate> both;
                    for (const auto &c : candidates) {
                        if (std::binary_search(old.begin(), old.end(), c.at)) {
                            both.push_back(c);
                        }
                    }
                    candidates = both;
                    // findnear and m: only matrix translations (row 3 of a 4x4: 1 after it, 0 before it)
                    const bool matrices = words.size() > 2 && words[2] == "m";
                    // findnear and m <from> <to>: that address range left out of the list
                    uint64_t skipFrom = 0, skipTo = 0;
                    if (words.size() > 4) {
                        eval(3, &skipFrom);
                        eval(4, &skipTo);
                    }
                    int shown = 0;
                    for (const auto &c : candidates) {
                        if (c.at >= skipFrom && c.at < skipTo) {
                            continue;
                        }
                        float around[5] {};
                        if (matrices && (!ReadFloats3(c.at - 4, around) || !ReadFloats3(c.at + 4, around + 2) || around[0] != 0.0f || around[4] != 1.0f)) {
                            continue;
                        }
                        if (++shown <= 120) {
                            Out("  %016llX %.3f %.3f %.3f", static_cast<unsigned long long>(c.at), c.v[0], c.v[1], c.v[2]);
                        }
                    }
                    Out("  %zu in both", candidates.size());
                }
                else if (words[1] == "again") {
                    int shown = 0;
                    for (const auto &c : candidates) {
                        float v[3] {};
                        if (!ReadFloats3(c.at, v)) {
                            continue;
                        }
                        if ((std::fabs(v[0] - c.v[0]) > 1.0 || std::fabs(v[1] - c.v[1]) > 1.0 || std::fabs(v[2] - c.v[2]) > 1.0) && ++shown <= 300) {
                            Out("  %016llX %.2f %.2f %.2f (was %.2f %.2f %.2f)", static_cast<unsigned long long>(c.at), v[0], v[1], v[2], c.v[0], c.v[1], c.v[2]);
                        }
                    }
                    Out("  %d moved of %zu", shown, candidates.size());
                }
                else if (words.size() > 3) {
                    const float a = std::strtof(words[1].c_str(), nullptr), b = std::strtof(words[2].c_str(), nullptr);
                    const float r = std::strtof(words[3].c_str(), nullptr);
                    candidates.clear();
                    for (int gap = 1; gap <= 2; ++gap) {
                        uintptr_t at = 0x10000;
                        MEMORY_BASIC_INFORMATION mbi {};
                        while (candidates.size() < 3000000 && VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)) == sizeof(mbi)) {
                            const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                            if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mbi.Protect & PAGE_GUARD)) {
                                uintptr_t hits[256];
                                uintptr_t from = at;
                                size_t n = 0;
                                do {
                                    n = ScanNear(from, end, a, b, r, gap, hits, 256, &from);
                                    for (size_t k = 0; k < n; ++k) {
                                        Candidate c {hits[k], {}};
                                        float read[3] {};
                                        if (ReadFloats3(hits[k], read)) {
                                            c.v[0] = read[0], c.v[1] = read[1], c.v[2] = read[2];
                                            candidates.push_back(c);
                                        }
                                    }
                                } while (n == 256);
                            }
                            at = end;
                        }
                    }
                    Out("  %zu candidates", candidates.size());
                }
            }
            else if (cmd == "harvest") {
                // harvest [0|1|2]: harvest capture (game/inventory_watch.h); harvests: what it kept
                if (words.size() > 1) {
                    Game::SetHarvestCapture(std::atoi(words[1].c_str()));
                }
                Out("  harvest capture %d", Game::HarvestCapture());
            }
            else if (cmd == "harvests") {
                for (const auto &h : Game::TakeHarvests()) {
                    Out("  %s x%u", h.item.c_str(), h.count);
                }
            }
            else if (cmd == "wallet") {
                // s wallet [filter]: our character's wallet amounts (game/wallet.h)
                const std::string filter = words.size() > 1 ? words[1] : "";
                int shown = 0;
                for (const auto &w : Game::ReadWallet(ServerAgentOfLocal())) {
                    if (filter.empty() || w.item.find(filter) != std::string::npos) {
                        if (++shown <= 80) {
                            Out("  %s %lld", w.item.c_str(), static_cast<long long>(w.amount));
                        }
                    }
                }
                Out("  %d shown", shown);
            }
            else if (cmd == "walletset" && words.size() > 2) {
                // s walletset <item> <amount>: our character's wallet amount of that item (game/wallet.h)
                Out("  %s now %lld", words[1].c_str(), static_cast<long long>(Game::SetWalletAmount(ServerAgentOfLocal(), words[1], std::atoll(words[2].c_str()))));
            }
            else if (cmd == "invcall" && words.size() > 1) {
                // invcall <op>: what Inventory.call(op) answers the scripts (game/inventory_watch.h)
                Out("  %s", Game::InventoryCall(words[1], "").c_str());
            }
            else if (cmd == "invwatch") {
                Out("  %s", Game::DescribeInventoryWatch().c_str());
            }
            else if (cmd == "colorarrays") {
                // colorarrays: the colour arrays the last scan found (game/customization.h)
                const std::string text = Game::DescribeColorArrays();
                size_t from = 0;
                while (from < text.size()) {
                    const size_t end = text.find('\n', from);
                    Out("  %s", text.substr(from, end - from).c_str());
                    from = end == std::string::npos ? text.size() : end + 1;
                }
            }
            else if (cmd == "reequipforce" && words.size() > 1) {
                // s reequipforce <slot>: our character's item in that slot taken off and worn again
                const uint32_t slot = static_cast<uint32_t>(std::strtoul(words[1].c_str(), nullptr, 0));
                Out("  reequip %u: %s", slot, Game::ReequipSlot(ServerAgentOfLocal(), slot) ? "ok" : "FAILED");
            }
            else if (cmd == "slotcolors" && words.size() > 1 && words[1] == "restore") {
                Game::RestoreSlotColors();
                Out("  restored");
            }
            else if (cmd == "itemtype" && words.size() > 1 && words[1].size() == 32) {
                // s itemtype <guid as item_catalog.txt prints it>: the item type object
                uint64_t g[2] {std::stoull(words[1].substr(0, 16), nullptr, 16), std::stoull(words[1].substr(16), nullptr, 16)};
                uint8_t guid[16];
                std::memcpy(guid, g, 16);
                Out("  %s: %p", words[1].c_str(), reinterpret_cast<void *>(Game::FindItemType(guid)));
            }
            else if (cmd == "propkey" && words.size() > 1) {
                uint64_t key = 0;
                if (!eval(1, &key)) {
                    return fail();
                }
                Out("  %08llX: %s", static_cast<unsigned long long>(key), Game::PropByKey(static_cast<uint32_t>(key)).c_str());
            }
            else if (cmd == "propdb") {
                Out("  %s", Game::DescribePropDatabase().c_str());
            }
            else if (cmd == "propinfo" && words.size() > 1) {
                // propinfo <name>: the prop database's entry (docs/re/custom_props.md)
                Out("  %s: %p", words[1].c_str(), reinterpret_cast<void *>(Game::PropInfoOf(words[1])));
            }
            else if (cmd == "prop" || cmd == "unprop") {
                // s prop <name>: a prop 3 m in front of us (game/server_world.h SpawnProp); s unprop: the last one away.
                static uint64_t last[2] {};
                static std::vector<std::array<uint64_t, 2>> spawned; // every prop spawned here
                if (cmd == "unprop" && words.size() > 1 && words[1] == "all") {
                    // s unprop all: every prop spawned by s prop (a mesh stays loaded while one shows it)
                    for (auto &uid : spawned) {
                        Game::DespawnProp(uid.data());
                    }
                    Out("  %zu despawned", spawned.size());
                    spawned.clear();
                    return;
                }
                if (cmd == "unprop" && words.size() > 1 && words[1].size() == 32) {
                    // s unprop <uid, 32 hex digits as s prop printed it>
                    uint64_t uid[2] {std::stoull(words[1].substr(0, 16), nullptr, 16), std::stoull(words[1].substr(16), nullptr, 16)};
                    Out("  despawn %s: %s", words[1].c_str(), Game::DespawnProp(uid) ? "called" : "FAILED");
                    return;
                }
                if (cmd == "unprop") {
                    Out("  despawn %016llX%016llX: %s", static_cast<unsigned long long>(last[0]), static_cast<unsigned long long>(last[1]), Game::DespawnProp(last) ? "called" : "FAILED");
                    return;
                }
                float at[3] {}, heading = 0.0f;
                const uintptr_t me = ServerAgentOfLocal();
                if (words.size() < 2 || !me || !ReadRaw(me + 0x94, at, sizeof(at)) || !ReadRaw(me + 0xA0, &heading, 4)) {
                    error = "s prop <name> (in the world)";
                    return fail();
                }
                // s prop <name> [metres ahead, 3 by default; 0: where we stand] [scale, 1 by default]
                const float ahead = words.size() > 2 ? std::strtof(words[2].c_str(), nullptr) : 3.0f;
                const float scale = words.size() > 3 ? std::strtof(words[3].c_str(), nullptr) : 1.0f;
                at[0] += ahead * std::sin(heading);
                at[2] += ahead * std::cos(heading);
                Out("  %s at %.2f %.2f %.2f", Game::SpawnProp(words[1], at, heading, last, scale > 0.0f ? scale : 1.0f).c_str(), at[0], at[1], at[2]);
                if (last[0] || last[1]) {
                    spawned.push_back({last[0], last[1]});
                }
            }
            else if (cmd == "summon" || cmd == "dismount") {
                // summon <0 ikran|1 direhorse>: our own character mounted on a mount of ours (the F-key
                // path, game/mounts.h); dismount: off it.
                uint64_t type = 1;
                if (cmd == "summon" && words.size() > 1 && !eval(1, &type)) {
                    return fail();
                }
                if (cmd == "summon") {
                    Game::RequestSummon(static_cast<int>(type));
                }
                else {
                    Game::RequestDismount();
                }
                Out("  %s requested (done on the next server tick)", cmd.c_str());
            }
            else if (cmd == "keep") {
                // keep: the values kept across game module reloads (game/keep_store.h); keep <n> <expr>: one set.
                if (words.size() >= 3) {
                    uint64_t slot = 0, value = 0;
                    if (!eval(1, &slot) || !eval(2, &value) || slot >= static_cast<uint64_t>(Game::Keep::Slot::Count)) {
                        error = error.empty() ? "keep <slot> <expr>" : error;
                        return fail();
                    }
                    Game::Keep::Set(static_cast<Game::Keep::Slot>(slot), value);
                }
                for (uint32_t n = 0; n < static_cast<uint32_t>(Game::Keep::Slot::Count); ++n) {
                    Out("  keep %u = 0x%llx", n, static_cast<unsigned long long>(Game::Keep::Get(static_cast<Game::Keep::Slot>(n))));
                }
            }
            else if (cmd == "trace" || cmd == "untrace") {
                std::ofstream out(gProjectPath + "\\calltrace.cmd", std::ios::trunc);
                out << (cmd == "trace" ? "start " + (words.size() > 1 ? words[1] : std::string()) : std::string("stop")) << "\n";
                if (cmd == "trace" && words.size() > 2) {
                    out << "filter " << Rest(line.text, 2) << "\n";
                }
                Out("  calltrace.cmd written (taken within a second; output in calltrace.log)");
            }
            else if (cmd == "wait") {
                uint64_t ms = 0;
                if (!eval(1, &ms)) {
                    return fail();
                }
                std::lock_guard lock(c.queueMutex);
                c.resumeAt = GetTickCount64() + ms;
            }
            else if (cmd == "loop") {
                uint64_t n = 0, ms = 0;
                if (!eval(1, &n) || !eval(2, &ms) || words.size() < 4) {
                    error = error.empty() ? "loop <n> <ms> <command>" : error;
                    return fail();
                }
                Line body = ParseLine(Rest(line.text, 3));
                if (line.where == Where::Server && body.where == Where::Client) {
                    body.where = Where::Server;
                }
                std::vector<Line> lines;
                for (uint64_t i = 0; i < std::min<uint64_t>(n, 2000); ++i) {
                    lines.push_back(body);
                    lines.push_back({Where::Any, "wait " + std::to_string(ms)});
                }
                PushFront(std::move(lines));
            }
            else if (cmd == "run") {
                std::ifstream in(gProjectPath + "\\console\\" + (words.size() > 1 ? words[1] : std::string()) + ".txt");
                if (!in) {
                    error = "no AvatarMP/console/" + (words.size() > 1 ? words[1] : std::string()) + ".txt";
                    return fail();
                }
                std::vector<Line> lines;
                for (std::string l; std::getline(in, l);) {
                    lines.push_back(ParseLine(l));
                }
                PushFront(std::move(lines));
            }
            else {
                error = "unknown command '" + cmd + "' (help)";
                fail();
            }
        }

        // Runs the queue's head while it is due and meant for this thread.
        void Drain(Where here) {
            auto &c = TheConsole();
            for (size_t n = 0; n < kMaxLinesPerRun; ++n) {
                Line line;
                {
                    std::lock_guard lock(c.queueMutex);
                    const ULONGLONG now = GetTickCount64();
                    if (c.queue.empty() || now < c.resumeAt) {
                        return;
                    }
                    const Line &front = c.queue.front();
                    if (front.where != Where::Any && front.where != here) {
                        // A server command while the game runs no server (menus): dropped after a while.
                        if (front.where == Where::Server && here == Where::Client && now - c.headSince > kServerWaitMaxMs) {
                            line = front;
                            c.queue.pop_front();
                            c.headSince = now;
                            Out("  dropped (no server tick for %llu s): %s", kServerWaitMaxMs / 1000, line.text.c_str());
                            continue;
                        }
                        return;
                    }
                    line = front;
                    c.queue.pop_front();
                    c.headSince = now;
                }
                Execute(line);
            }
        }

#if AVATARMP_DEV
        // New command files, in name order: their lines queued, the files removed.
        void PickUp() {
            auto &c               = TheConsole();
            const std::string dir = gProjectPath + "\\console\\in";
            CreateDirectoryA((gProjectPath + "\\console").c_str(), nullptr);
            CreateDirectoryA(dir.c_str(), nullptr);
            WIN32_FIND_DATAA found;
            const HANDLE find = FindFirstFileA((dir + "\\*.cmd").c_str(), &found);
            if (find == INVALID_HANDLE_VALUE) {
                return;
            }
            std::vector<std::string> names;
            do {
                names.emplace_back(found.cFileName);
            } while (FindNextFileA(find, &found));
            FindClose(find);
            std::sort(names.begin(), names.end());
            for (const auto &name : names) {
                const std::string path = dir + "\\" + name;
                std::vector<Line> lines;
                {
                    std::ifstream in(path);
                    for (std::string l; std::getline(in, l);) {
                        Line parsed = ParseLine(l);
                        if (parsed.text == "clear") {
                            std::lock_guard lock(c.queueMutex);
                            c.queue.clear();
                            c.resumeAt = 0;
                            continue;
                        }
                        if (!parsed.text.empty()) {
                            lines.push_back(std::move(parsed));
                        }
                    }
                }
                DeleteFileA(path.c_str());
                std::lock_guard lock(c.queueMutex);
                if (c.queue.empty()) {
                    c.headSince = GetTickCount64();
                }
                c.queue.insert(c.queue.end(), lines.begin(), lines.end());
            }
        }
#endif
    } // namespace

    void Poll() {
        auto &c = TheConsole();
        WatchPoll();
        if (!c.base) {
            c.base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        }
        const ULONGLONG now = GetTickCount64();
#if AVATARMP_DEV
        // Command files from tools/live: developer builds only (security_audit_2026-12-10.md M6).
        if (now - c.polledAt >= kPollMs) {
            c.polledAt = now;
            PickUp();
        }
#else
        (void)now;
#endif
        Drain(Where::Client);
    }

    void ClearQueue() {
        auto &c = TheConsole();
        {
            std::lock_guard lock(c.queueMutex);
            c.queue.clear();
            c.resumeAt = 0;
        }
        std::lock_guard lock(c.varsMutex);
        c.vars["_await_until"] = 0;
    }

    void Submit(const std::string &script) {
        auto &c = TheConsole();
        std::vector<Line> lines;
        std::istringstream in(script);
        for (std::string l; std::getline(in, l);) {
            Line parsed = ParseLine(l);
            if (!parsed.text.empty()) {
                lines.push_back(std::move(parsed));
            }
        }
        std::lock_guard lock(c.queueMutex);
        if (c.queue.empty()) {
            c.headSince = GetTickCount64();
        }
        c.queue.insert(c.queue.end(), lines.begin(), lines.end());
    }

    void ServerTick(uintptr_t worldOwner) {
        auto &c = TheConsole();
        c.worldOwner.store(worldOwner);
        if (c.base) {
            Drain(Where::Server);
        }
    }
} // namespace AvatarMP::Core::LiveConsole
