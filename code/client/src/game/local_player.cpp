#include <utils/safe_win32.h>

#include "local_player.h"

#include "patterns.h"

#include "core/trace.h"

#include <cstring>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gClientModuleGlobal = 0;

        // Offsets from docs/re/player.md.
        constexpr uintptr_t kModuleClient     = 0x128;
        constexpr uintptr_t kClientWorld      = 0x28;
        constexpr uintptr_t kWorldLocalPlayer = 0x3E8;
        constexpr uintptr_t kLocalPlayerHandle = 0x10;
        constexpr uintptr_t kHandleEntity     = 0x28;
        constexpr uintptr_t kEntityPosition   = 0x94;
        constexpr uintptr_t kEntityHeading    = 0xA0;

        // No C++ objects here: __try cannot unwind them.
        bool ReadGuarded(LocalPlayerState *state) {
            __try {
                uintptr_t at = *reinterpret_cast<const uintptr_t *>(gClientModuleGlobal);
                for (const uintptr_t offset : {kModuleClient, kClientWorld, kWorldLocalPlayer, kLocalPlayerHandle, kHandleEntity}) {
                    if (!at) {
                        return false;
                    }
                    at = *reinterpret_cast<const uintptr_t *>(at + offset);
                }
                if (!at) {
                    return false;
                }
                state->entity = at;
                std::memcpy(state->position, reinterpret_cast<const void *>(at + kEntityPosition), sizeof(state->position));
                state->heading = *reinterpret_cast<const float *>(at + kEntityHeading);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    bool InitLocalPlayer() {
        // GetLocalPlayerEntity(): sub rsp,28h; mov rax,[rip+module]; test rax,rax; jz
        const uintptr_t getter = FindPattern("48 83 EC 28 48 8B 05 ? ? ? ? 48 85 C0 74 27");
        if (!getter) {
            Core::Trace("local player: GetLocalPlayerEntity pattern not found");
            return false;
        }
        gClientModuleGlobal = ResolveRelative(getter + 7, 4);
        Core::Trace("local player: GetLocalPlayerEntity at %p, client module global at %p", reinterpret_cast<void *>(getter), reinterpret_cast<void *>(gClientModuleGlobal));
        return true;
    }

    bool ReadLocalPlayer(LocalPlayerState &state) {
        return gClientModuleGlobal && ReadGuarded(&state);
    }
} // namespace AvatarMP::Game
