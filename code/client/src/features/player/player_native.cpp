#include <utils/safe_win32.h>

#include "player_native.h"

#include "game/patterns.h"
#include "game/player_clone.h"
#include "game/session_guard.h"

#include "core/crash.h"
#include "core/trace.h"

#include <intrin.h>

#include <cstdio>

// See docs/re/guest_disconnect.md (sections 1.3, 1.4, 2, 3 and 5 for the addresses).
namespace AvatarMP::Features::Player::Native {
    namespace {
        constexpr uintptr_t kOwnerRogueServer = 0x48;
        constexpr uintptr_t kRogueAgentMap    = 0x3F0; // GUID -> agent
        constexpr uintptr_t kRogueNet         = 0x1D0; // NetManager
        constexpr uintptr_t kClientConnection = 0x08;  // pc, the persistence component
        constexpr uintptr_t kClientState      = 0x80;
        constexpr uintptr_t kClientAgent      = 0xA0;
        constexpr uintptr_t kClientHoldsPhase = 0x613;
        constexpr uintptr_t kClientInWorld    = 0x615;
        constexpr uintptr_t kClientPackets    = 0x670;
        constexpr uintptr_t kConnectionLogin  = 0x210;
        constexpr int kStateClosing           = 13;
        constexpr int kPersistenceParked      = 0xC;

        using Drain_t        = bool(__fastcall *)(uintptr_t, void **);
        using ClientFn_t     = void(__fastcall *)(uintptr_t);
        using Health_t       = int *(__fastcall *)(uintptr_t, int *);
        using FindGuid_t     = int(__fastcall *)(uintptr_t, const uint64_t *);
        using RemoveConn_t   = uint8_t(__fastcall *)(uintptr_t, uintptr_t);
        using OperatorDel_t  = void(__fastcall *)(void *);

        struct Functions {
            Drain_t drain             = nullptr;
            ClientFn_t enterClosing   = nullptr; // enter 13, 0x14092AE20
            Health_t health           = nullptr; // 0x141D2FEF0: 0 alive, 1 downed, 2 dead
            FindGuid_t findGuid       = nullptr; // 0x140949530
            RemoveConn_t removeConn   = nullptr; // NetManager RemoveConnection 0x140F314D0
            ClientFn_t dtor           = nullptr; // RServer_Client dtor body 0x1408C2950
            OperatorDel_t opDelete    = nullptr; // 0x14007C2A0
        };
        // Resolved once, on the server thread: addresses, not session state.
        Functions gFn {};
        bool gResolved = false;
        bool gUsable   = false;

        uintptr_t CallTarget(uintptr_t site) {
            __try {
                if (*reinterpret_cast<const uint8_t *>(site) != 0xE8) {
                    return 0;
                }
                return site + 5 + *reinterpret_cast<const int32_t *>(site + 1);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // --- Guarded steps (no C++ objects with destructors in these) ---

        struct LeaveState {
            uintptr_t pc     = 0;
            uintptr_t agent  = 0;
            uintptr_t login  = 0;
            int pcState      = -1;
            int clientState  = -1;
            int refs         = -1;
            int health       = -1;
            int pending      = -1;
            uint8_t inWorld  = 0;
            uint8_t holds    = 0;
        };

        bool ReadLeaveState(uintptr_t client, LeaveState &out) {
            __try {
                out.pc          = *reinterpret_cast<const uintptr_t *>(client + kClientConnection);
                out.agent       = *reinterpret_cast<const uintptr_t *>(client + kClientAgent);
                out.clientState = *reinterpret_cast<const int *>(client + kClientState);
                out.inWorld     = *reinterpret_cast<const uint8_t *>(client + kClientInWorld);
                out.holds       = *reinterpret_cast<const uint8_t *>(client + kClientHoldsPhase);
                if (out.pc) {
                    out.pcState = *reinterpret_cast<const int *>(out.pc);
                    out.login   = *reinterpret_cast<const uintptr_t *>(out.pc + kConnectionLogin);
                }
                if (out.agent) {
                    out.refs = *reinterpret_cast<const int *>(out.agent + 8);
                    int health = -1;
                    gFn.health(out.agent, &health);
                    out.health = health;
                    // The profile's pending operations, as update-12 waits on (0x140967350).
                    const uintptr_t profile = *reinterpret_cast<const uintptr_t *>(out.agent + 0x6E0);
                    const uintptr_t queue   = profile ? *reinterpret_cast<const uintptr_t *>(profile + 0x58) : 0;
                    out.pending             = queue ? *reinterpret_cast<const int *>(queue + 8) : 0;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ParkPersistence(uintptr_t pc) {
            Core::Crumb("park persistence", pc);
            __try {
                *reinterpret_cast<int *>(pc) = kPersistenceParked;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallClose(uintptr_t client, uintptr_t *agentAfter) {
            __try {
                *reinterpret_cast<int *>(client + kClientState) = kStateClosing;
                gFn.enterClosing(client);
                *agentAfter = *reinterpret_cast<const uintptr_t *>(client + kClientAgent);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallFind(uintptr_t worldOwner, const uint64_t *guid, int *index) {
            __try {
                const uintptr_t rogue = *reinterpret_cast<const uintptr_t *>(worldOwner + kOwnerRogueServer);
                if (!rogue) {
                    return false;
                }
                *index = gFn.findGuid(rogue + kRogueAgentMap, guid);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallRemoveConnection(uintptr_t worldOwner, uintptr_t pc, int *result) {
            __try {
                const uintptr_t rogue = *reinterpret_cast<const uintptr_t *>(worldOwner + kOwnerRogueServer);
                const uintptr_t net   = rogue ? *reinterpret_cast<const uintptr_t *>(rogue + kRogueNet) : 0;
                if (!net) {
                    return false;
                }
                *result = gFn.removeConn(net, pc);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallFree(uintptr_t client) {
            __try {
                gFn.dtor(client);
                gFn.opDelete(reinterpret_cast<void *>(client));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallDrain(uintptr_t client) {
            __try {
                if (*reinterpret_cast<const uint8_t *>(client + 0x610)) {
                    return false; // closing by message: the game would not drain it either
                }
                void *head = nullptr;
                gFn.drain(client, &head);
                if (head && _InterlockedDecrement(reinterpret_cast<volatile long *>(static_cast<char *>(head) + 8)) == 0) {
                    (*reinterpret_cast<void(__fastcall **)(void *, int)>(*reinterpret_cast<void **>(head)))(head, 1);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadInt(uintptr_t address, int *out) {
            __try {
                *out = *reinterpret_cast<const int *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadPointer(uintptr_t address, uintptr_t *out) {
            __try {
                *out = *reinterpret_cast<const uintptr_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    bool Resolve() {
        if (gResolved) {
            return gUsable;
        }
        gResolved         = true;
        const auto base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        bool ok           = true;
        const auto expect = [&](const char *name, uintptr_t found, uintptr_t rva) -> uintptr_t {
            if (found != base + rva) {
                Core::Trace("player: native %s found at %p, expected %p: NOT usable", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(base + rva));
                ok = false;
                return 0;
            }
            return found;
        };
        gFn.drain        = reinterpret_cast<Drain_t>(expect("client drain", Game::FindPattern("41 55 41 57 B8 D8 45 00"), 0x9D2250));
        gFn.enterClosing = reinterpret_cast<ClientFn_t>(expect("client close (enter 13)", Game::FindPattern("48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B 81"), 0x92AE20));
        gFn.removeConn   = reinterpret_cast<RemoveConn_t>(expect("RemoveConnection", Game::FindPattern("48 83 EC 28 48 89 54 24 30 48 8D"), 0xF314D0));
        gFn.dtor         = reinterpret_cast<ClientFn_t>(expect("client dtor", Game::FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 4C 8D B9 08"), 0x8C2950));
        gFn.opDelete     = reinterpret_cast<OperatorDel_t>(expect("operator delete", Game::FindPattern("33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 48 89 5C 24 20"), 0x7C2A0));
        // No unique pattern: the call in RogueServer::Update that ends at 0x1409EF162.
        gFn.findGuid = reinterpret_cast<FindGuid_t>(expect("GUID map find", CallTarget(base + 0x9EF15D), 0x949530));
        // Called by address (read only in the research).
        gFn.health = reinterpret_cast<Health_t>(base + 0x1D2FEF0);
        gUsable    = ok;
        Core::Trace("player: native leave path %s", ok ? "resolved" : "NOT usable (characters are forgotten, never closed)");
        return ok;
    }

    bool Drain(uintptr_t client) {
        return gFn.drain && client && CallDrain(client);
    }

    int PacketsWaiting(uintptr_t client) {
        int count = -1;
        return client && ReadInt(client + kClientPackets, &count) ? count : -1;
    }

    Gate CheckLeave(uintptr_t client, std::string &trace) {
        LeaveState state;
        char line[320];
        if (!client || !ReadLeaveState(client, state)) {
            trace = "client unreadable";
            return Gate::Impossible;
        }
        std::snprintf(line, sizeof(line), "T1: client %p, pc %p (state %d), login %p, agent %p (refs %d, health %d, pending %d), client state %d, in world %u, holds phase %u", reinterpret_cast<void *>(client),
            reinterpret_cast<void *>(state.pc), state.pcState, reinterpret_cast<void *>(state.login), reinterpret_cast<void *>(state.agent), state.refs, state.health, state.pending, state.clientState, state.inWorld, state.holds);
        trace = line;
        if (!state.pc) {
            return Gate::Impossible;
        }
        // Enter 13 writes progress back only for a loaded persistence (states 4..9): ours is parked.
        if (state.pcState != kPersistenceParked) {
            trace += ParkPersistence(state.pc) ? "; persistence parked at 0xC first" : "; persistence NOT parked";
        }
        if (!state.agent) {
            return Gate::NoAgent;
        }
        if (!state.inWorld) {
            return Gate::Impossible;
        }
        if (state.health == 0 && state.pending > 0) {
            return Gate::Wait;
        }
        return Gate::Ready;
    }

    bool Close(uintptr_t client, std::string &trace) {
        uintptr_t agentAfter = 0;
        const bool ok        = CallClose(client, &agentAfter);
        char line[128];
        std::snprintf(line, sizeof(line), "T2: enter 13 %s, client+0xA0 now %p", ok ? "returned" : "CRASHED (caught)", reinterpret_cast<void *>(agentAfter));
        trace = line;
        return ok && !agentAfter;
    }

    int FindAgentGuid(uintptr_t worldOwner, uint64_t index) {
        const uint64_t guid[2] = {Game::kCharacterGuidTag, index};
        int found              = -2;
        if (!gFn.findGuid || !CallFind(worldOwner, guid, &found)) {
            return -2;
        }
        return found;
    }

    FreeResult Free(uintptr_t worldOwner, uintptr_t client, uintptr_t ownLogin, std::string &trace) {
        uintptr_t pc = 0, login = 0;
        if (!ReadPointer(client + kClientConnection, &pc) || !pc || !ReadPointer(pc + kConnectionLogin, &login)) {
            trace = "pc unreadable: kept (R2)";
            return FreeResult::Kept;
        }
        // The dtor frees pc and the login data it holds: never the real player's.
        if (!ownLogin || login != ownLogin) {
            char line[160];
            std::snprintf(line, sizeof(line), "pc %p holds login %p, not its own %p: kept (R2)", reinterpret_cast<void *>(pc), reinterpret_cast<void *>(login), reinterpret_cast<void *>(ownLogin));
            trace = line;
            return FreeResult::Kept;
        }
        char line[200];
        int removed = -1;
        // The net map entry keyed by pc goes first: freed while still listed, the next net tick
        // would read the freed pc.
        if (!CallRemoveConnection(worldOwner, pc, &removed)) {
            std::snprintf(line, sizeof(line), "T7: RemoveConnection(pc %p) CRASHED or no net: kept (R2)", reinterpret_cast<void *>(pc));
            trace = line;
            return FreeResult::Kept;
        }
        Game::UnsilencePersistence(pc);
        const bool freed = CallFree(client);
        std::snprintf(line, sizeof(line), "T7: RemoveConnection(pc %p) returned %d; dtor + delete of %p: %s", reinterpret_cast<void *>(pc), removed, reinterpret_cast<void *>(client), freed ? "done" : "CRASHED (caught)");
        trace = line;
        return freed ? FreeResult::Freed : FreeResult::Crashed;
    }
} // namespace AvatarMP::Features::Player::Native
