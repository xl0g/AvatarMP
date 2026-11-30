#include <utils/safe_win32.h>

#include "hud.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <cstdint>

namespace AvatarMP::Game {
    namespace {
        constexpr uintptr_t kPieceSettingsRva = 0x96A28B8; // *(void**): the client UI-piece settings
        constexpr uintptr_t kPieceEnumRva     = 0x0646CC0; // Gfx_MovablePieceID, created on first use
        constexpr uintptr_t kSetByNameRva     = 0x31C5280; // EnumValue::SetByName(value, name)
        constexpr uintptr_t kEnumValueVtRva   = 0x582CD20;
        constexpr uintptr_t kSetOverrideRva   = 0x069FB10; // UIPieces::SetOverride(ups, idx, {value, active})

        struct EnumValue {
            uintptr_t vtable;
            int32_t index;
            int32_t pad;
        };
    } // namespace

    bool SetHudPiece(const char *name, bool enabled) {
        if (!name || !*name) {
            return false;
        }
        const uintptr_t gBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        __try {
            const uintptr_t ups = *reinterpret_cast<const uintptr_t *>(gBase + kPieceSettingsRva);
            if (!ups) {
                return false;
            }
            reinterpret_cast<void *(__fastcall *)()>(gBase + kPieceEnumRva)();
            EnumValue value {gBase + kEnumValueVtRva, 0x7FFFFFFF, 0};
            if (!reinterpret_cast<bool(__fastcall *)(EnumValue *, const char *)>(gBase + kSetByNameRva)(&value, name) || value.index < 0 || value.index >= 0x1000) {
                Core::Trace("hud: no UI piece named %s", name);
                return false;
            }
            // {value, override active}: hidden = {0, 1}; back to the player's own setting = {1, 0}.
            const uint8_t over[2] {static_cast<uint8_t>(enabled ? 1 : 0), static_cast<uint8_t>(enabled ? 0 : 1)};
            reinterpret_cast<void(__fastcall *)(uintptr_t, uint32_t, const uint8_t *)>(gBase + kSetOverrideRva)(ups, static_cast<uint32_t>(value.index), over);
            Core::Trace("hud: piece %s (%d) %s", name, value.index, enabled ? "back to the player's setting" : "hidden");
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            Core::Trace("hud: piece %s: exception", name);
            return false;
        }
    }
} // namespace AvatarMP::Game
