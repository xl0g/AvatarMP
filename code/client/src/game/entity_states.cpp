#include <utils/safe_win32.h>

#include "entity_states.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <mutex>

namespace AvatarMP::Game {
    namespace {
        // EntityStates::SetBit(esm, u32 *outMask, u32 uid, const int *bit, bool on) 0x14295B8A0.
        using SetBit_t           = uintptr_t(__fastcall *)(uintptr_t, uint32_t *, uint32_t, const int *, bool);
        SetBit_t gSetBit         = nullptr;
        SetBit_t SetBit_original = nullptr;
        // The entity-state manager: *(*(world+0x178)+0xE0).
        constexpr uintptr_t kWorldRegistry      = 0x178;
        constexpr uintptr_t kRegistryStates     = 0xE0;
        constexpr size_t kMaxPending            = 4096;

        // Off until the harvest's own changes are told apart: the game changes states of its own all
        // the time (21:42 test: hundreds a minute, standing still), and a joining player replaying
        // them during its load never got into the world.
        constexpr bool kShare = false;

        thread_local bool tReplaying = false;
        std::mutex gMutex;
        std::vector<EntityStateChange> gOut; // under gMutex
        std::vector<EntityStateChange> gIn;  // under gMutex
        uint32_t gTraced = 0;

        bool ReadInt(const int *address, int *out) {
            __try {
                *out = *address;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t StatesOf(uintptr_t world) {
            __try {
                const uintptr_t registry = *reinterpret_cast<const uintptr_t *>(world + kWorldRegistry);
                return registry ? *reinterpret_cast<const uintptr_t *>(registry + kRegistryStates) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        uintptr_t __fastcall SetBitHook(uintptr_t esm, uint32_t *out, uint32_t uid, const int *bit, bool on) {
            const uintptr_t result = SetBit_original(esm, out, uid, bit, on);
            int value              = 0;
            if (tReplaying || !bit || !ReadInt(bit, &value)) {
                return result;
            }
            std::lock_guard lock(gMutex);
            if (kShare && gOut.size() < kMaxPending) {
                gOut.push_back({uid, value, static_cast<uint8_t>(on ? 1 : 0)});
            }
            // The first ones in the trace, to see what the game sets (harvest, crates).
            if (gTraced < 2000) {
                ++gTraced;
                Core::Trace("entity state: uid %08x bit %d %s (esm %p)", uid, value, on ? "on" : "off", reinterpret_cast<void *>(esm));
            }
            return result;
        }

        bool CallSetBit(uintptr_t esm, uint32_t uid, int bit, bool on) {
            uint32_t mask = 0;
            __try {
                gSetBit(esm, &mask, uid, &bit, on);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool Replay(uintptr_t esm, const EntityStateChange &change) {
            tReplaying    = true;
            const bool ok = CallSetBit(esm, change.uid, change.bit, change.on != 0);
            tReplaying    = false;
            return ok;
        }
    } // namespace

    bool InitEntityStates() {
        gSetBit = reinterpret_cast<SetBit_t>(FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8D 69"));
        if (!gSetBit) {
            Core::Trace("entity states: SetBit not found: not shared");
            return false;
        }
        const MH_STATUS status = MH_CreateHook(reinterpret_cast<void *>(gSetBit), reinterpret_cast<void *>(&SetBitHook), reinterpret_cast<void **>(&SetBit_original));
        Core::Trace("entity states: SetBit at %p, hook %s", reinterpret_cast<void *>(gSetBit), status == MH_OK ? "made" : "FAILED");
        return status == MH_OK;
    }

    std::vector<EntityStateChange> TakeEntityStateChanges() {
        std::lock_guard lock(gMutex);
        std::vector<EntityStateChange> out;
        out.swap(gOut);
        return out;
    }

    void QueueEntityStateChanges(const std::vector<EntityStateChange> &changes) {
        std::lock_guard lock(gMutex);
        if (kShare && gIn.size() + changes.size() <= kMaxPending * 4) {
            gIn.insert(gIn.end(), changes.begin(), changes.end());
        }
    }

    void ApplyEntityStateChanges(uintptr_t world) {
        if (!gSetBit || !world) {
            return;
        }
        const uintptr_t esm = StatesOf(world);
        if (!esm) {
            return; // kept until the world is up
        }
        std::vector<EntityStateChange> in;
        {
            std::lock_guard lock(gMutex);
            in.swap(gIn);
        }
        size_t failed = 0;
        for (const auto &change : in) {
            failed += Replay(esm, change) ? 0 : 1;
        }
        if (!in.empty()) {
            Core::Trace("entity states: %zu from other players applied%s", in.size(), failed ? " (some FAULTED)" : "");
        }
    }
} // namespace AvatarMP::Game
