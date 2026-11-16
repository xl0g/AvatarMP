#include <utils/safe_win32.h>

#include "session_guard.h"

#include "patterns.h"

#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <cstdint>

namespace AvatarMP::Game {
    namespace {
        // PersistenceTick(pc): *pc is its state; 4 is running (stores), 0xC idle; the byte at
        // pc+0x10 asks for the final store on quit.
        using PersistenceTick_t                    = uintptr_t(__fastcall *)(uintptr_t);
        PersistenceTick_t PersistenceTick_original = nullptr;
        constexpr int kRunning                     = 4;
        constexpr int kIdle                        = 0xC;
        std::atomic_bool gBlocking {false};

        int ReadState(uintptr_t pc) {
            __try {
                return *reinterpret_cast<const int *>(pc);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        bool Idle(uintptr_t pc) {
            __try {
                if (*reinterpret_cast<const uint8_t *>(pc + 0x10)) {
                    *reinterpret_cast<int *>(pc) = kIdle; // the quit store: skipped, as done
                    return true;
                }
                return false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t __fastcall PersistenceTick(uintptr_t pc) {
            const int before = ReadState(pc);
            if (gBlocking.load(std::memory_order_relaxed) && before == kRunning) {
                static std::atomic_bool traced {false};
                if (!traced.exchange(true)) {
                    Core::Trace("session: saving blocked (persistence %p)", reinterpret_cast<void *>(pc));
                }
                if (Idle(pc)) {
                    Core::Trace("session: the save on quit was skipped (persistence %p)", reinterpret_cast<void *>(pc));
                }
                return 0;
            }
            const uintptr_t result = PersistenceTick_original(pc);
            const int after        = ReadState(pc);
            if (after != before) {
                static std::atomic<int> traces {0};
                if (traces.fetch_add(1) < 200) {
                    Core::Trace("session: persistence %p state %d -> %d%s", reinterpret_cast<void *>(pc), before, after, gBlocking ? " (saving blocked)" : "");
                }
            }
            return result;
        }
    } // namespace

    bool InitSessionGuard() {
        const auto base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("40 56 48 83 EC 30 48 63 01 48 8B F1");
        if (target != base + 0x9E7A50) {
            Core::Trace("session: PersistenceTick found at %p, expected %p: saving NOT guarded", reinterpret_cast<void *>(target), reinterpret_cast<void *>(base + 0x9E7A50));
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&PersistenceTick), reinterpret_cast<void **>(&PersistenceTick_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("session: PersistenceTick at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        return status == MH_OK;
    }

    void BlockSaving() {
        if (!gBlocking.exchange(true)) {
            Core::Trace("session: saving blocked until the game exits");
        }
    }
} // namespace AvatarMP::Game
