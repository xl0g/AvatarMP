#include <utils/safe_win32.h>

#include "human_capsule.h"
#include "local_player.h"

#include "core/crash.h"
#include "core/trace.h"

#include <cmath>

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        constexpr uintptr_t kPhysCharVtableRva = 0x60DBB48;
        constexpr uintptr_t kAddCapsuleRva     = 0x33E98D0; // (set, 0, height, radius, x) -> index
        constexpr uintptr_t kApplyRva          = 0x341E050; // (set): the current entry's shape onto the proxy, feet kept
        constexpr size_t kEntrySize            = 0x38;

        struct Saved {
            uintptr_t pc     = 0;
            uint32_t human[2] {}; // the human entries' indices (stand, crouch)
            float ratio[2] {};    // the height and radius ratios they were made with
            bool on          = false;
        } gState;

        uintptr_t Base() {
            return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        }

        size_t gHolderOffset = 0; // agent+offset -> holder, holder+0xA8 -> physics character (found once)
        size_t gPcOffset = 0xA8;
        uintptr_t PcAt(uintptr_t agent, size_t offset, size_t inner = 0xA8) {
            __try {
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + offset);
                if (holder < 0x10000 || (holder & 7) || holder > 0x7FFFFFFFFFFF) {
                    return 0;
                }
                const uintptr_t pc = *reinterpret_cast<const uintptr_t *>(holder + inner);
                if (pc > 0x7FFFFFFFFFFF) {
                    return 0;
                }
                if (pc < 0x10000 || (pc & 7)) {
                    return 0;
                }
                if (*reinterpret_cast<const uintptr_t *>(pc) == Base() + kPhysCharVtableRva) {
                    return pc;
                }
                // Not the expected vtable: accept the layout itself (2..8 shape entries, the first a
                // Na'vi-sized capsule), the vtable logged.
                const uint32_t count = *reinterpret_cast<const uint32_t *>(pc + 0xA0);
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(pc + 0x98);
                if (count < 2 || count > 8 || entries < 0x10000 || (entries & 7)) {
                    return 0;
                }
                const float h = *reinterpret_cast<const float *>(entries + 0x20), r = *reinterpret_cast<const float *>(entries + 0x24);
                const uint32_t current = *reinterpret_cast<const uint32_t *>(pc + 0x198);
                if (h > 1.5f && h < 4.0f && r > 0.2f && r < 1.0f && current < count) {
                    Core::Trace("human capsule: physics character %p by layout, vtable %p (expected %p)", reinterpret_cast<void *>(pc), *reinterpret_cast<void *const *>(pc),
                        reinterpret_cast<void *>(Base() + kPhysCharVtableRva));
                    return pc;
                }
                return 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
        // pc = *(*(*(agent+0x1A8)+0x40)+0xA8): the agent's physics component holds the character (docs/re/human_capsule.md 1.2).
        uintptr_t PhysCharByChain(uintptr_t agent) {
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t comp  = state ? *reinterpret_cast<const uintptr_t *>(state + 0x40) : 0;
                const uintptr_t pc    = comp ? *reinterpret_cast<const uintptr_t *>(comp + 0xA8) : 0;
                return pc && *reinterpret_cast<const uintptr_t *>(pc) == Base() + kPhysCharVtableRva ? pc : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
        uintptr_t PhysChar(uintptr_t agent) {
            if (const uintptr_t pc = PhysCharByChain(agent)) {
                return pc;
            }
            if (gHolderOffset) {
                if (const uintptr_t pc = PcAt(agent, gHolderOffset, gPcOffset)) {
                    return pc;
                }
            }
            for (size_t inner = 0x8; inner < 0x200; inner += 8) {
                for (size_t offset = 0x8; offset < 0x1000; offset += 8) {
                    if (const uintptr_t pc = PcAt(agent, offset, inner)) {
                        gHolderOffset = offset;
                        gPcOffset     = inner;
                        Core::Trace("human capsule: physics character at *(agent+0x%zx)+0x%zx", offset, inner);
                        return pc;
                    }
                }
            }
            return 0;
        }

        uintptr_t Entry(uintptr_t pc, uint32_t index) {
            return *reinterpret_cast<const uintptr_t *>(pc + 0x98) + index * kEntrySize;
        }

        bool ReadEntries(uintptr_t pc, uint32_t *count, uint32_t *current, float *dims, int max) {
            __try {
                *count   = *reinterpret_cast<const uint32_t *>(pc + 0xA0);
                *current = *reinterpret_cast<const uint32_t *>(pc + 0x198);
                for (int i = 0; i < max && static_cast<uint32_t>(i) < *count; ++i) {
                    const uintptr_t e = Entry(pc, i);
                    dims[i * 4]     = *reinterpret_cast<const float *>(e + 0x20);
                    dims[i * 4 + 1] = *reinterpret_cast<const float *>(e + 0x24);
                    dims[i * 4 + 2] = *reinterpret_cast<const float *>(e + 0x2C);
                    dims[i * 4 + 3] = static_cast<float>(*reinterpret_cast<const int *>(e + 0x30)) + (*reinterpret_cast<const uintptr_t *>(e + 0x10) ? 100.0f : 0.0f);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The entry past the game's own three (stand, crouch, pencil) with these sizes, if any.
        bool FindCapsule(uintptr_t pc, float height, float radius, uint32_t *index) {
            __try {
                const uint32_t count = *reinterpret_cast<const uint32_t *>(pc + 0xA0);
                for (uint32_t i = 3; i < count; ++i) {
                    const uintptr_t e = Entry(pc, i);
                    if (std::fabs(*reinterpret_cast<const float *>(e + 0x20) - height) < 1e-3f && std::fabs(*reinterpret_cast<const float *>(e + 0x24) - radius) < 1e-3f
                        && *reinterpret_cast<const int *>(e + 0x30) == 0) {
                        *index = i;
                        return true;
                    }
                }
                return false;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // ShapeSet::AddCapsule returns nothing usable (rax is left over): the new entry is found by its sizes,
        // and one already added (an earlier try) is used again.
        bool AddCapsule(uintptr_t pc, float height, float radius, float x, uint32_t *index) {
            if (FindCapsule(pc, height, radius, index)) {
                return true;
            }
            __try {
                using Add_t = void(__fastcall *)(uintptr_t, uintptr_t, float, float, float);
                reinterpret_cast<Add_t>(Base() + kAddCapsuleRva)(pc + 0x90, 0, height, radius, x);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
            return FindCapsule(pc, height, radius, index);
        }

        bool SwapAndApply(uintptr_t pc, uint32_t a0, uint32_t b0, uint32_t a1, uint32_t b1) {
            __try {
                uint8_t tmp[kEntrySize];
                for (const auto &[a, b] : {std::pair {a0, b0}, std::pair {a1, b1}}) {
                    auto *ea = reinterpret_cast<uint8_t *>(Entry(pc, a));
                    auto *eb = reinterpret_cast<uint8_t *>(Entry(pc, b));
                    std::memcpy(tmp, ea, kEntrySize);
                    std::memcpy(ea, eb, kEntrySize);
                    std::memcpy(eb, tmp, kEntrySize);
                }
                reinterpret_cast<void(__fastcall *)(uintptr_t)>(Base() + kApplyRva)(pc + 0x90);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    std::vector<std::string> HumanCapsuleInfo() {
        std::vector<std::string> lines;
        LocalPlayerState lp;
        if (!ReadLocalPlayer(lp)) {
            lines.emplace_back("no local player");
            return lines;
        }
        const uintptr_t pc = PhysChar(lp.entity);
        char line[256];
        if (!pc) {
            std::snprintf(line, sizeof(line), "no physics character found from entity %p", reinterpret_cast<void *>(lp.entity));
            lines.emplace_back(line);
            return lines;
        }
        uint32_t count = 0, current = 0;
        float dims[8 * 4] {};
        if (!ReadEntries(pc, &count, &current, dims, 8)) {
            lines.emplace_back("read failed");
            return lines;
        }
        std::snprintf(line, sizeof(line), "pc %p: %u entries, current %u, human %s", reinterpret_cast<void *>(pc), count, current, gState.on ? "on" : "off");
        lines.emplace_back(line);
        for (uint32_t i = 0; i < count && i < 8; ++i) {
            std::snprintf(line, sizeof(line), "  %u: height %.3f radius %.3f x %.3f type %.0f", i, dims[i * 4], dims[i * 4 + 1], dims[i * 4 + 2], dims[i * 4 + 3]);
            lines.emplace_back(line);
        }
        return lines;
    }

    bool HumanCapsuleOn() {
        return gState.on;
    }

    bool SetHumanCapsule(bool on, float heightRatio, float radiusRatio, std::string &error) {
        LocalPlayerState lp;
        if (!ReadLocalPlayer(lp)) {
            error = "no local player";
            return false;
        }
        const uintptr_t pc = PhysChar(lp.entity);
        if (!pc) {
            error = "no physics character";
            return false;
        }
        if (gState.on && gState.pc != pc) {
            gState = {}; // the controller made a new character: ours went with the old one
        }
        // On already, at other ratios (a form after the human, or another form): back to the game's
        // entries first, then on with the new ones.
        if (on && gState.on && (gState.ratio[0] != heightRatio || gState.ratio[1] != radiusRatio)) {
            if (!SwapAndApply(pc, 0, gState.human[0], 1, gState.human[1])) {
                error = "swap back failed";
                return false;
            }
            gState.on       = false;
            gState.human[0] = gState.human[1] = 0;
        }
        if (on == gState.on) {
            return true;
        }
        if (!on) {
            if (!SwapAndApply(pc, 0, gState.human[0], 1, gState.human[1])) {
                error = "swap back failed";
                return false;
            }
            gState.on = false;
            Core::Trace("human capsule: off");
            return true;
        }
        uint32_t count = 0, current = 0;
        float dims[8 * 4] {};
        if (!ReadEntries(pc, &count, &current, dims, 8) || count < 2) {
            error = "entries not read";
            return false;
        }
        if (dims[3] != 0.0f || dims[7] != 0.0f) {
            error = "stand/crouch entries are not plain capsules";
            return false;
        }
        const float radius = dims[1] * radiusRatio;
        uint32_t stand = 0, crouch = 0;
        if (gState.pc != pc || !gState.human[0] || gState.ratio[0] != heightRatio || gState.ratio[1] != radiusRatio) {
            if (!AddCapsule(pc, dims[0] * heightRatio, radius, dims[2], &stand) || !AddCapsule(pc, dims[4] * heightRatio, dims[5] * radiusRatio, dims[6], &crouch) || stand < 2
                || crouch < 2 || stand == crouch) {
                Core::Trace("human capsule: added stand %u, crouch %u (count now %u)", stand, crouch, *reinterpret_cast<const uint32_t *>(pc + 0xA0));
                error = "adding the human capsules failed";
                return false;
            }
            gState.pc       = pc;
            gState.human[0] = stand;
            gState.human[1] = crouch;
            gState.ratio[0] = heightRatio;
            gState.ratio[1] = radiusRatio;
        }
        if (!SwapAndApply(pc, 0, gState.human[0], 1, gState.human[1])) {
            error = "swap failed";
            return false;
        }
        gState.on = true;
        Core::Trace("human capsule: on (stand %.2f -> %.2f, radius %.2f -> %.2f; entries %u/%u)", dims[0], dims[0] * heightRatio, dims[1], radius, gState.human[0], gState.human[1]);
        return true;
    }
} // namespace AvatarMP::Game
