#include <utils/safe_win32.h>

#include "state_probe.h"

#include "core/trace.h"

#include <cmath>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        enum class Kind { U8, I32, F32 };
        struct Field {
            const char *name;
            int base; // 0 gameplay variables, 1 character state (cs), 2 character state object (cso)
            uintptr_t offset;
            Kind kind;
        };
        // gv = *(*(cs+0xD8)+0x10), cs = *(agent+0x1A8), cso = *(cs+0x28)
        constexpr Field kFields[] = {
            {"TargetLocomotionType", 0, 0x13C, Kind::I32},
            {"TraversalType", 0, 0x15C, Kind::I32},
            {"AirType", 0, 0x98, Kind::I32},
            {"IsInJump", 0, 0xE2, Kind::U8},
            {"IsInAirBoost", 0, 0xE1, Kind::U8},
            {"IsForceLanding", 0, 0xE0, Kind::U8},
            {"ChargedJumpCount", 0, 0xA0, Kind::I32},
            {"JumpCharge", 0, 0xEC, Kind::F32},
            {"JumpHeight", 0, 0xF0, Kind::F32},
            {"InLiftTraversal", 0, 0xD4, Kind::U8},
            {"GoingUp", 0, 0xD5, Kind::U8},
            {"IsInPassiveSlide", 0, 0xE3, Kind::U8},
            {"IsInStaticTurn", 0, 0xE5, Kind::U8},
            {"IsInSprintFadeOut", 0, 0xE4, Kind::U8},
            {"MantleHeaviness", 0, 0x160, Kind::F32},
            {"IsCannedInteraction", 0, 0x1D4, Kind::U8},
            {"Crouch(cs+F8)", 1, 0xF8, Kind::I32},
            {"SprintBits(cso+189)", 2, 0x189, Kind::U8},
            {"Swim(cso+124)", 2, 0x124, Kind::I32},
        };
        constexpr size_t kCount = sizeof(kFields) / sizeof(kFields[0]);
        uint32_t gLast[kCount] {};
        bool gKnown = false;
        int gTraced = 0;

        bool ReadBases(uintptr_t entity, uintptr_t *bases) {
            __try {
                const uintptr_t cs = *reinterpret_cast<const uintptr_t *>(entity + 0x1A8);
                if (!cs) {
                    return false;
                }
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(cs + 0xD8);
                bases[0]               = holder ? *reinterpret_cast<const uintptr_t *>(holder + 0x10) : 0;
                bases[1]               = cs;
                bases[2]               = *reinterpret_cast<const uintptr_t *>(cs + 0x28);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadRaw(uintptr_t address, Kind kind, uint32_t *out) {
            __try {
                *out = 0;
                if (kind == Kind::U8) {
                    *out = *reinterpret_cast<const uint8_t *>(address);
                }
                else {
                    *out = *reinterpret_cast<const uint32_t *>(address);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    void ProbeLocalPlayerState(uintptr_t entity) {
        if (!entity || gTraced > 400) {
            return;
        }
        uintptr_t bases[3] {};
        if (!ReadBases(entity, bases)) {
            return;
        }
        for (size_t i = 0; i < kCount; ++i) {
            const Field &field   = kFields[i];
            const uintptr_t base = bases[field.base];
            uint32_t value       = 0;
            if (!base || !ReadRaw(base + field.offset, field.kind, &value)) {
                continue;
            }
            if (gKnown && value == gLast[i]) {
                continue;
            }
            // Float fields that drift (charges, heights) are traced on bigger changes only.
            if (gKnown && field.kind == Kind::F32) {
                float now = 0.0f, before = 0.0f;
                std::memcpy(&now, &value, sizeof(now));
                std::memcpy(&before, &gLast[i], sizeof(before));
                if (std::fabs(now - before) < 0.25f) {
                    continue;
                }
            }
            if (gKnown) {
                ++gTraced;
                if (field.kind == Kind::F32) {
                    float now = 0.0f;
                    std::memcpy(&now, &value, sizeof(now));
                    Core::Trace("state %s = %.2f", field.name, now);
                }
                else {
                    Core::Trace("state %s = %u", field.name, value);
                }
            }
            gLast[i] = value;
        }
        if (!gKnown) {
            gKnown = true;
            Core::Trace("state: probing the local player's movement state (gv %p, cs %p, cso %p)", reinterpret_cast<void *>(bases[0]), reinterpret_cast<void *>(bases[1]), reinterpret_cast<void *>(bases[2]));
        }
    }
} // namespace AvatarMP::Game
