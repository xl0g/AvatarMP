#include <utils/safe_win32.h>

#include "teleport.h"

#include "core/crash.h"
#include "core/trace.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        // docs/re/teleport_controller.md (static analysis of the 2026-03-19 build).
        constexpr uintptr_t kAgentTeleport   = 0x6A8;     // tp
        constexpr uintptr_t kAgentLink       = 0xB48;     // replication link, marked dirty each state step
        constexpr uintptr_t kTpVtableRva     = 0x597B820; // the player agent's controller (derived)
        constexpr uintptr_t kMarkLinkRva     = 0x9D7FB0;  // (link, 1): link+0x40 |= 1
        constexpr uintptr_t kServerTimerRva  = 0x99A1590; // **: the server thread's timer (ms), as RespawnAt reads it
        constexpr uintptr_t kTpRequest       = 0x28;      // vf: Request(tp, const TeleportRequest*) -> bool
        constexpr uintptr_t kTpApply         = 0x38;      // vf: places the agent at the target
        constexpr uintptr_t kTpFinish        = 0x40;      // vf: finish (events, listeners)

        uintptr_t Base() {
            static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            return base;
        }

        std::atomic<uint32_t> gWrongVtable {0};

        // The agent's controller when it is the player agent's (vtable checked), else 0.
        uintptr_t ControllerOf(uintptr_t agent) {
            if (!agent) {
                return 0;
            }
            __try {
                const uintptr_t tp = *reinterpret_cast<const uintptr_t *>(agent + kAgentTeleport);
                if (!tp) {
                    return 0;
                }
                if (*reinterpret_cast<const uintptr_t *>(tp) != Base() + kTpVtableRva) {
                    if (gWrongVtable.fetch_add(1) < 3) {
                        Core::Trace("teleport: agent %p's controller %p has vtable %p, not the player agent's: left alone", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(tp),
                            *reinterpret_cast<void *const *>(tp));
                    }
                    return 0;
                }
                return tp;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool ReadInto(uintptr_t agent, uintptr_t tp, TeleportInfo *info) {
            __try {
                info->state   = *reinterpret_cast<const int *>(tp + 0xC8);
                info->wait    = *reinterpret_cast<const int *>(tp + 0xD0);
                info->done    = *reinterpret_cast<const uint8_t *>(tp + 0xD4) != 0;
                info->instant = *reinterpret_cast<const uint8_t *>(tp + 0xD5) != 0;
                std::memcpy(info->target, reinterpret_cast<const void *>(tp + 0x78), sizeof(info->target));
                // State 2's wait: the world (agent vf+0x108), its area manager +0x1F8, two lists.
                using World_t         = uintptr_t(__fastcall *)(uintptr_t);
                const auto getWorld   = reinterpret_cast<World_t>((*reinterpret_cast<void ***>(agent))[0x108 / sizeof(void *)]);
                const uintptr_t world = getWorld ? getWorld(agent) : 0;
                const uintptr_t area  = world ? *reinterpret_cast<const uintptr_t *>(world + 0x1F8) : 0;
                if (area) {
                    info->areaListA = *reinterpret_cast<const int *>(area + 0xD8);
                    info->areaListB = *reinterpret_cast<const int *>(area + 0xE8);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void MarkLink(uintptr_t agent) {
            __try {
                if (const uintptr_t link = *reinterpret_cast<const uintptr_t *>(agent + kAgentLink)) {
                    reinterpret_cast<void(__fastcall *)(uintptr_t, int)>(Base() + kMarkLinkRva)(link, 1);
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        int64_t ServerTimer() {
            __try {
                const auto *timer = *reinterpret_cast<const int64_t *const *>(Base() + kServerTimerRva);
                return timer ? *timer : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool CallRequest(uintptr_t tp, const uint8_t *request) {
            __try {
                using Request_t = bool(__fastcall *)(uintptr_t, const uint8_t *);
                return reinterpret_cast<Request_t>((*reinterpret_cast<void ***>(tp))[kTpRequest / sizeof(void *)])(tp, request);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CallApplyFinish(uintptr_t tp) {
            __try {
                using Step_t     = void(__fastcall *)(uintptr_t);
                void **vtable    = *reinterpret_cast<void ***>(tp);
                reinterpret_cast<Step_t>(vtable[kTpApply / sizeof(void *)])(tp);
                reinterpret_cast<Step_t>(vtable[kTpFinish / sizeof(void *)])(tp);
                *reinterpret_cast<int *>(tp + 0xC8) = 6;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    TeleportInfo ReadTeleport(uintptr_t agent) {
        TeleportInfo info;
        const uintptr_t tp = ControllerOf(agent);
        info.present       = tp && ReadInto(agent, tp, &info);
        return info;
    }

    std::string TeleportDebug(uintptr_t agent) {
        const TeleportInfo t = ReadTeleport(agent);
        if (!t.present) {
            return "no teleport controller";
        }
        char line[200];
        std::snprintf(line, sizeof(line), "teleport state %d wait %d done %d instant %d to %.1f %.1f %.1f, area lists %d/%d", t.state, t.wait, t.done ? 1 : 0, t.instant ? 1 : 0, t.target[0],
            t.target[1], t.target[2], t.areaListA, t.areaListB);
        return line;
    }

    bool RequestTeleport(uintptr_t agent, const float position[3], float heading, bool instant) {
        const uintptr_t tp = ControllerOf(agent);
        if (!tp) {
            return false;
        }
        // Instant first (read by state 2 only; the game never clears it): no client round trip.
        if (instant) {
            __try {
                *reinterpret_cast<uint8_t *>(tp + 0xD5) = 1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        // TeleportRequest (0x50 B, world.md 2b): destination, delay 0 (straight to state 2), kind 1
        // (what Script:AgentTeleport passes), heading, override a running one, start time.
        alignas(16) uint8_t request[0x50] {};
        std::memcpy(request + 0x00, position, 12);
        const int kind = 1;
        std::memcpy(request + 0x28, &kind, 4);
        std::memcpy(request + 0x30, &heading, 4);
        request[0x3C]       = 1;
        const int64_t start = ServerTimer();
        std::memcpy(request + 0x48, &start, 8);
        const bool ok = CallRequest(tp, request);
        if (ok) {
            MarkLink(agent);
        }
        return ok;
    }

    bool ForceFinishTeleport(uintptr_t agent) {
        const uintptr_t tp = ControllerOf(agent);
        TeleportInfo info;
        if (!tp || !ReadInto(agent, tp, &info) || info.state != 2) {
            return false;
        }
        const bool ok = CallApplyFinish(tp);
        if (ok) {
            MarkLink(agent);
        }
        return ok;
    }
} // namespace AvatarMP::Game
