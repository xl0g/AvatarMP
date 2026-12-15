#include <utils/safe_win32.h>

#include "teleport.h"

#include "core/crash.h"
#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/patterns.h"
#include "sdk/world.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        std::atomic<uint32_t> gWrongVtable {0};

        // The agent's controller when it is the player agent's (vtable checked), else null.
        SDK::C_TeleportController *ControllerOf(uintptr_t agent) {
            const uintptr_t playerVtable = SDK::Addresses().TeleportController_PlayerVtable;
            if (!agent || !playerVtable) {
                return nullptr;
            }
            __try {
                SDK::C_TeleportController *tp = SDK::C_Agent::From(agent)->GetTeleport();
                if (!tp) {
                    return nullptr;
                }
                if (SDK::VtableOf(SDK::AddressOf(tp)) != playerVtable) {
                    if (gWrongVtable.fetch_add(1) < 3) {
                        Core::Trace("teleport: agent %p's controller %p has vtable %p, not the player agent's: left alone", reinterpret_cast<void *>(agent), static_cast<void *>(tp),
                            reinterpret_cast<void *>(SDK::VtableOf(SDK::AddressOf(tp))));
                    }
                    return nullptr;
                }
                return tp;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return nullptr;
            }
        }

        bool ReadInto(uintptr_t agent, SDK::C_TeleportController *tp, TeleportInfo *info) {
            __try {
                info->state   = tp->GetState();
                info->wait    = tp->GetWait();
                info->done    = tp->IsDone();
                info->instant = tp->IsInstant();
                std::memcpy(info->target, &tp->GetTarget(), sizeof(info->target));
                // State 2's wait: the world, its area manager +0x1F8, two lists.
                const auto *world = SDK::At<SDK::C_World>(SDK::C_Agent::From(agent)->GetWorld());
                if (const SDK::C_AreaManager *area = world ? world->GetAreaManager() : nullptr) {
                    info->areaListA = area->GetListACount();
                    info->areaListB = area->GetListBCount();
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void MarkLink(uintptr_t agent) {
            const uintptr_t mark = SDK::Addresses().ReplicationLink_Mark;
            if (!mark) {
                return;
            }
            __try {
                if (SDK::C_ReplicationLink *link = SDK::C_Agent::From(agent)->GetReplicationLink()) {
                    SDK::Call<void(uintptr_t, int)>(mark, SDK::AddressOf(link), 1);
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        int64_t ServerTimer() {
            const uintptr_t timerSlot = SDK::Addresses().ServerTimer;
            if (!timerSlot) {
                return 0;
            }
            __try {
                const auto *timer = *reinterpret_cast<const int64_t *const *>(timerSlot);
                return timer ? *timer : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool CallRequest(SDK::C_TeleportController *tp, const SDK::S_TeleportRequest *request) {
            __try {
                return tp->Request(request);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CallApplyFinish(SDK::C_TeleportController *tp) {
            __try {
                tp->Apply();
                tp->Finish();
                tp->SetState(6);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    TeleportInfo ReadTeleport(uintptr_t agent) {
        TeleportInfo info;
        SDK::C_TeleportController *tp = ControllerOf(agent);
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
        SDK::C_TeleportController *tp = ControllerOf(agent);
        if (!tp) {
            return false;
        }
        // Instant first (read by state 2 only; the game never clears it): no client round trip.
        if (instant) {
            __try {
                tp->SetInstant(1);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        // TeleportRequest (0x50 B, world.md 2b): destination, delay 0 (straight to state 2), kind 1
        // (what Script:AgentTeleport passes), heading, override a running one, start time.
        alignas(16) SDK::S_TeleportRequest request {};
        std::memcpy(&request.position, position, sizeof(request.position));
        request.kind            = 1;
        request.heading         = heading;
        request.overrideRunning = 1;
        request.startTime       = ServerTimer();
        const bool ok = CallRequest(tp, &request);
        if (ok) {
            MarkLink(agent);
        }
        return ok;
    }

    bool ForceFinishTeleport(uintptr_t agent) {
        SDK::C_TeleportController *tp = ControllerOf(agent);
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
