#include <utils/safe_win32.h>

#include "player_clone.h"

#include "patterns.h"
#include "server_world.h"

#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        // Build-specific (docs/re/remote_player.md sections 1 and 6).
        constexpr uintptr_t kOwnerRogueServer   = 0x48;
        constexpr uintptr_t kOwnerClientManager = 0x60;
        constexpr uintptr_t kManagerVtableRva   = 0x58E2468;
        constexpr uintptr_t kManagerClient      = 0x10;
        constexpr uintptr_t kClientConnection   = 0x08;
        constexpr uintptr_t kClientState        = 0x80;
        constexpr uintptr_t kClientAgent        = 0xA0;
        constexpr uintptr_t kConnectionLogin    = 0x210;
        constexpr size_t kClientSize            = 0x950;
        constexpr size_t kCreateInfoSize        = 0x600;

        using OperatorNew_t      = void *(__fastcall *)(size_t);
        using ClientCtor_t       = void *(__fastcall *)(void *, const void *);
        using SaveCopy_t         = void(__fastcall *)(void *, const void *);
        using SaveDtor_t         = void(__fastcall *)(void *);
        using ClientFn_t         = void(__fastcall *)(uintptr_t);
        using WorldForPhase_t    = uintptr_t(__fastcall *)(uintptr_t, const int *);
        using AddAgentToWorld_t  = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t);
        using PlacePlayerAgent_t = void(__fastcall *)(uintptr_t, const float *, float, int);
        using AgentFactory_t     = uintptr_t(__fastcall *)(uintptr_t);
        using CreatePlayerAgent_t = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, const int *, uintptr_t, uintptr_t, uint8_t);
        using LoadSave_t          = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uint8_t);
        using RegisterConnection_t = void *(__fastcall *)(uintptr_t, uintptr_t);

        struct Functions {
            OperatorNew_t operatorNew;
            ClientCtor_t clientCtor;
            SaveCopy_t saveCopy;
            SaveDtor_t saveDtor;
            ClientFn_t createAgent;
            ClientFn_t initAgent;
            WorldForPhase_t worldForPhase;
            AddAgentToWorld_t addToWorld;
            PlacePlayerAgent_t place;
            AgentFactory_t factory;
            CreatePlayerAgent_t createPlayerAgent;
            LoadSave_t loadSave;
            RegisterConnection_t registerConnection;
        };
        Functions gFn {};
        bool gResolved = false;
        uintptr_t gBase = 0;

        std::mutex gMutex;
        std::atomic_bool gRequested {false};
        bool gDone = false;
        float gPosition[3] {};
        float gHeading = 0.0f;

        bool Resolve() {
            if (gResolved) {
                return gFn.place != nullptr;
            }
            gResolved = true;
            gBase     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            bool ok   = true;
            const auto expect = [&ok](const char *name, const char *pattern, uintptr_t rva) -> uintptr_t {
                const uintptr_t found = FindPattern(pattern);
                if (found != gBase + rva) {
                    Core::Trace("clone: %s found at %p, expected %p", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
                    ok = false;
                    return 0;
                }
                return found;
            };
            gFn.operatorNew   = reinterpret_cast<OperatorNew_t>(expect("operator new", "33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33", 0x7C270));
            gFn.clientCtor    = reinterpret_cast<ClientCtor_t>(expect("RServer_Client ctor", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 81 EC 60", 0x8ACE00));
            gFn.createAgent   = reinterpret_cast<ClientFn_t>(expect("CreateClientAgent", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 88", 0x92B140));
            gFn.initAgent     = reinterpret_cast<ClientFn_t>(expect("InitClientAgent", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC F0 00 00 00 48", 0x92AA10));
            gFn.addToWorld    = reinterpret_cast<AddAgentToWorld_t>(expect("AddClientAgentToWorld", "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B 9A", 0x8FB510));
            gFn.worldForPhase = reinterpret_cast<WorldForPhase_t>(expect("GetWorldForPhase", "48 83 EC 28 48 8B 41 38 48 83", 0x1D76260));
            gFn.place         = reinterpret_cast<PlacePlayerAgent_t>(expect("PlacePlayerAgent", "48 8B 89 C8 0B 00 00 E9", 0xD73620));
            gFn.factory           = reinterpret_cast<AgentFactory_t>(expect("World::GetAgentFactory", "48 8B 81 28 03 00 00 48 83", 0x105F1F0));
            gFn.createPlayerAgent = reinterpret_cast<CreatePlayerAgent_t>(expect("CreatePlayerAgent", "48 8B C4 48 89 58 18 48 89 50 10 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 38", 0xCB70D0));
            gFn.loadSave          = reinterpret_cast<LoadSave_t>(expect("load save into agent", "48 89 5C 24 08 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 70", 0x10DF4A0));
            // Called by address (no pattern checked, docs/re/remote_player.md section 6).
            gFn.saveCopy = reinterpret_cast<SaveCopy_t>(gBase + 0x8AADB0);
            gFn.saveDtor = reinterpret_cast<SaveDtor_t>(gBase + 0x3107CB0);
            // NetManager::AddConnection(net, conn): a 0x28-byte entry {owned agent GUID, conn, phase,
            // count} keyed by the connection. Later steps find the agent's entry by GUID.
            gFn.registerConnection = reinterpret_cast<RegisterConnection_t>(gBase + 0xE163E0);
            if (!ok) {
                gFn.place = nullptr;
            }
            return ok;
        }

        // Guarded steps: no C++ objects in these functions.
        bool ReadPointer(uintptr_t address, uintptr_t *out) {
            __try {
                *out = *reinterpret_cast<const uintptr_t *>(address);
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

        // The ClientCreateInfo, from the real client R (docs/re/remote_player.md section 1.4).
        bool FillCreateInfo(uint8_t *ci, uintptr_t real, const char *name) {
            __try {
                const auto *r = reinterpret_cast<const uint8_t *>(real);
                std::memset(ci, 0, kCreateInfoSize);
                *reinterpret_cast<uintptr_t *>(ci + 0x000) = *reinterpret_cast<const uintptr_t *>(r + 0x88);
                const uint64_t guid[2] {0x415641544152504DULL, 0x0000000000000001ULL};
                std::memcpy(ci + 0x008, guid, sizeof(guid));
                // Engine string, inline: up to 14 characters, byte 15 zero.
                std::strncpy(reinterpret_cast<char *>(ci + 0x018), name, 14);
                std::memcpy(ci + 0x038, r + 0x348, 0x10);
                std::memcpy(ci + 0x048, r + 0x358, 0x41);
                std::memcpy(ci + 0x08C, r + 0x39C, 0x10);
                ci[0x09C] = r[0x612];
                std::memcpy(ci + 0x430, r + 0x61A, 2);
                ci[0x432] = r[0x658];
                std::memcpy(ci + 0x434, r + 0x65C, 4);
                std::memcpy(ci + 0x438, r + 0x660, 4);
                std::memcpy(ci + 0x43C, r + 0x664, 4);
                std::memcpy(ci + 0x440, r + 0x640, 0x10);
                ci[0x450] = r[0x8EA];
                ci[0x451] = 0; // not a bot: the "player" template
                std::memcpy(ci + 0x458, r + 0x190, 0x80);
                std::memcpy(ci + 0x4D8, r + 0x210, 2);
                ci[0x4F0] = r[0x618];
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CopySave(uint8_t *ci, uintptr_t real) {
            __try {
                gFn.saveCopy(ci + 0x1D0, reinterpret_cast<const void *>(real + 0x3C0));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool BuildClient(const uint8_t *ci, uintptr_t *client) {
            __try {
                void *memory = gFn.operatorNew(kClientSize);
                if (!memory) {
                    return false;
                }
                std::memset(memory, 0, kClientSize);
                gFn.clientCtor(memory, ci);
                *client = reinterpret_cast<uintptr_t>(memory);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool DestroySaveCopy(uint8_t *ci) {
            __try {
                gFn.saveDtor(ci + 0x1D0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool LinkToReal(uintptr_t client, uintptr_t real) {
            __try {
                const uintptr_t connection     = *reinterpret_cast<const uintptr_t *>(client + kClientConnection);
                const uintptr_t realConnection = *reinterpret_cast<const uintptr_t *>(real + kClientConnection);
                if (!connection || !realConnection) {
                    return false;
                }
                // The real player's login and character data, shared for reading.
                *reinterpret_cast<uintptr_t *>(connection + kConnectionLogin) = *reinterpret_cast<const uintptr_t *>(realConnection + kConnectionLogin);
                *reinterpret_cast<uint8_t *>(client + 0x49)                 = *reinterpret_cast<const uint8_t *>(real + 0x49);
                *reinterpret_cast<int *>(client + 0x650)                    = *reinterpret_cast<const int *>(real + 0x650);
                *reinterpret_cast<int *>(client + 0x654)                    = *reinterpret_cast<const int *>(real + 0x654);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // CreateClientAgent (0x14092B140) without what needs a registered connection: its
        // connection-ownership call 0x140E3E210 crashed in game on our unregistered connection. Also
        // left out: the agent registration 0x1409BE410, the rs+0x3F0 GUID map, and the loadout.
        bool CreateAgentManually(uintptr_t rogueServer, uintptr_t client, uintptr_t *agentOut) {
            __try {
                const uintptr_t world = gFn.worldForPhase(rogueServer, reinterpret_cast<const int *>(client + 0x650));
                if (!world) {
                    return false;
                }
                const uintptr_t factory    = gFn.factory(world);
                const uintptr_t connection = *reinterpret_cast<const uintptr_t *>(client + kClientConnection);
                const uintptr_t login      = *reinterpret_cast<const uintptr_t *>(connection + kConnectionLogin);
                const uintptr_t agent      = gFn.createPlayerAgent(factory, client, reinterpret_cast<const int *>(world + 0xD8), login + 0x3E0, client + 0x348, 0);
                if (!agent) {
                    return false;
                }
                *reinterpret_cast<uintptr_t *>(client + kClientAgent) = agent;
                InterlockedIncrement(reinterpret_cast<volatile LONG *>(agent + 8));
                *agentOut = agent;
                gFn.loadSave(*reinterpret_cast<const uintptr_t *>(agent + 0x708), client + 0x3C0, *reinterpret_cast<const uintptr_t *>(client + 0x88), *reinterpret_cast<const uint8_t *>(client + 0x49));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool RegisterConnection(uintptr_t rogueServer, uintptr_t client) {
            __try {
                const uintptr_t net        = *reinterpret_cast<const uintptr_t *>(rogueServer + 0x1D0);
                const uintptr_t connection = *reinterpret_cast<const uintptr_t *>(client + kClientConnection);
                if (!net || !connection) {
                    return false;
                }
                gFn.registerConnection(net, connection);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallClientFn(ClientFn_t fn, uintptr_t client) {
            __try {
                fn(client);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool AddToWorld(uintptr_t rogueServer, uintptr_t real, uintptr_t client, uintptr_t agent, uintptr_t *world) {
            __try {
                *world = gFn.worldForPhase(rogueServer, reinterpret_cast<const int *>(client + 0x650));
                if (!*world) {
                    return false;
                }
                gFn.addToWorld(client, agent, *world);
                // As the real client (the manager does not tick ours).
                *reinterpret_cast<int *>(client + kClientState) = *reinterpret_cast<const int *>(real + kClientState);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool Place(uintptr_t agent, const float *position, float heading) {
            __try {
                gFn.place(agent, position, heading, 6);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadAgent(uintptr_t agent, int *kind, uintptr_t *backClient, float *where) {
            __try {
                *kind              = *reinterpret_cast<const int *>(agent + 0x514);
                const uintptr_t link = *reinterpret_cast<const uintptr_t *>(agent + 0xB48);
                *backClient        = link ? *reinterpret_cast<const uintptr_t *>(link + 0x38) : 0;
                std::memcpy(where, reinterpret_cast<const void *>(agent + 0x94), sizeof(float) * 3);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uint8_t gCreateInfo[kCreateInfoSize];
        uintptr_t gAgent = 0;

        // Its movement component's teleport, as for the NPC puppets (server_world.cpp).
        bool Teleport(uintptr_t agent, const float *position, float heading) {
            __try {
                const uintptr_t movement = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                if (!movement) {
                    return false;
                }
                using Teleport_t    = void(__fastcall *)(uintptr_t, const float *, float);
                const auto teleport = reinterpret_cast<Teleport_t>((*reinterpret_cast<void ***>(movement))[0xC8 / sizeof(void *)]);
                teleport(movement, position, heading);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // False when nothing was touched, so it may be asked again.
        bool Run(uintptr_t worldOwner, const float *position, float heading) {
            if (!Resolve()) {
                Core::Trace("clone: functions not found, nothing done");
                return false;
            }
            uintptr_t rogueServer = 0, manager = 0, managerVtable = 0, real = 0;
            int realState = -1;
            ReadPointer(worldOwner + kOwnerRogueServer, &rogueServer);
            ReadPointer(worldOwner + kOwnerClientManager, &manager);
            if (manager) {
                ReadPointer(manager, &managerVtable);
                ReadPointer(manager + kManagerClient, &real);
            }
            if (real) {
                ReadInt(real + kClientState, &realState);
            }
            Core::Trace("clone: owner %p, rogue server %p, client manager %p (vtable +0x%llX, expected +0x%llX), real client %p in state %d", reinterpret_cast<void *>(worldOwner), reinterpret_cast<void *>(rogueServer),
                reinterpret_cast<void *>(manager), static_cast<unsigned long long>(managerVtable - gBase), static_cast<unsigned long long>(kManagerVtableRva), reinterpret_cast<void *>(real), realState);
            // Active from state 8 on (11 seen in game); 13 and later close the client.
            if (!rogueServer || managerVtable != gBase + kManagerVtableRva || !real || realState < 8 || realState >= 13) {
                Core::Trace("clone: not the expected objects, nothing done");
                return false;
            }

            if (!FillCreateInfo(gCreateInfo, real, "Clone") || !CopySave(gCreateInfo, real)) {
                Core::Trace("clone: building the create info CRASHED (caught)");
                return true;
            }
            uintptr_t client = 0;
            const bool built = BuildClient(gCreateInfo, &client);
            DestroySaveCopy(gCreateInfo);
            uintptr_t connection = 0;
            if (client) {
                ReadPointer(client + kClientConnection, &connection);
            }
            Core::Trace("clone: client %s: %p, its connection %p", built ? "built" : "CRASHED (caught)", reinterpret_cast<void *>(client), reinterpret_cast<void *>(connection));
            if (!built || !client || !LinkToReal(client, real)) {
                Core::Trace("clone: linking to the real client failed");
                return true;
            }

            // The game's own sequence needs the connection known to the net manager (its ownership
            // call crashed without it, and so did adding the agent to the world).
            const bool registered = RegisterConnection(rogueServer, client);
            Core::Trace("clone: connection registered: %s", registered ? "yes" : "CRASHED (caught)");
            if (!registered) {
                return true;
            }
            const bool created = CallClientFn(gFn.createAgent, client);
            uintptr_t agent    = 0;
            ReadPointer(client + kClientAgent, &agent);
            Core::Trace("clone: CreateClientAgent %s, agent %p", created ? "returned" : "CRASHED (caught)", reinterpret_cast<void *>(agent));
            if (!created || !agent) {
                return true;
            }
            const bool initialised = CallClientFn(gFn.initAgent, client);
            Core::Trace("clone: InitClientAgent %s", initialised ? "returned" : "CRASHED (caught)");
            if (!initialised) {
                return true;
            }
            uintptr_t world   = 0;
            const bool added  = AddToWorld(rogueServer, real, client, agent, &world);
            Core::Trace("clone: AddClientAgentToWorld (world %p) %s", reinterpret_cast<void *>(world), added ? "returned" : "CRASHED or no world");
            if (!added) {
                return true;
            }
            const bool placed = Place(agent, position, heading);
            int kind          = -1;
            uintptr_t back    = 0;
            float where[3] {};
            ReadAgent(agent, &kind, &back, where);
            Core::Trace("clone: placed %s; agent %p kind %d (2 expected), its client %s, at %.1f %.1f %.1f (asked %.1f %.1f %.1f)", placed ? "yes" : "CRASHED (caught)", reinterpret_cast<void *>(agent), kind,
                back == client ? "is ours" : "IS NOT OURS", where[0], where[1], where[2], position[0], position[1], position[2]);
            gAgent = agent;
            return true;
        }
        // --- Client: the replicas ---

        using AnimUpdate_t           = void(__fastcall *)(uintptr_t);
        AnimUpdate_t AnimUpdate_original = nullptr;
        constexpr uintptr_t kRemoteExtensionVtableRva = 0x619A688;
        constexpr uintptr_t kLocalExtensionVtableRva  = 0x619A6B0;

        // 0 not a player, 1 remote player, 2 local player.
        int PlayerKind(uintptr_t self, uintptr_t *agentOut, float *where) {
            __try {
                const uintptr_t agent = *reinterpret_cast<const uintptr_t *>(self + 0x18);
                if (!agent) {
                    return 0;
                }
                const uintptr_t extension = *reinterpret_cast<const uintptr_t *>(agent + 0x688);
                const uintptr_t vtable    = extension ? *reinterpret_cast<const uintptr_t *>(extension) : 0;
                const int kind            = vtable == gBase + kRemoteExtensionVtableRva ? 1 : (vtable == gBase + kLocalExtensionVtableRva ? 2 : 0);
                if (kind) {
                    *agentOut = agent;
                    std::memcpy(where, reinterpret_cast<const void *>(agent + 0x94), sizeof(float) * 3);
                }
                return kind;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // The player variable object the graph reads (docs/re/remote_player.md section 3), and the
        // values copied from the local player's to the clone's: a mirror, to see whether the
        // clone's graph runs on them.
        constexpr uintptr_t kPlayerVarsVtableRva = 0x633D270;
        constexpr uintptr_t kMirrored[] {0x131C, 0x18D4, 0x13FC, 0x13BC, 0x141C, 0x1854, 0x18B4, 0x19D4, 0x139C, 0x1B54, 0x201C, 0x1FBC, 0x1694, 0x1698, 0x173C, 0x1740, 0x1814, 0x1834, 0x1644, 0x2884, 0x2944,
            0x29D4, 0x279C, 0x2804, 0x137C, 0x16DC};
        constexpr size_t kMirroredCount = sizeof(kMirrored) / sizeof(kMirrored[0]);
        uint32_t gLocalValues[kMirroredCount] {};
        int32_t gLocalStance  = 0;
        // The local player's pose: the clone follows it 3 m to the side, moving as it moves.
        float gLocalPose[4] {};
        std::atomic_bool gLocalPoseKnown {false};

        bool ReadPose(uintptr_t agent, float *pose) {
            __try {
                std::memcpy(pose, reinterpret_cast<const void *>(agent + 0x94), sizeof(float) * 4); // position, heading
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Once: the raw layout of the local player's variables, to work out their records.
        void DumpVars(uintptr_t vars) {
            static bool dumped = false;
            if (dumped) {
                return;
            }
            dumped = true;
            char line[200];
            for (uintptr_t offset = 0x1280; offset < 0x1480; offset += 0x20) {
                uint32_t words[8] {};
                __try {
                    std::memcpy(words, reinterpret_cast<const void *>(vars + offset), sizeof(words));
                }
                __except (EXCEPTION_EXECUTE_HANDLER) {
                    return;
                }
                std::snprintf(line, sizeof(line), "+%04llX: %08X %08X %08X %08X %08X %08X %08X %08X", static_cast<unsigned long long>(offset), words[0], words[1], words[2], words[3], words[4], words[5], words[6], words[7]);
                Core::Trace("clone client: local vars %s", line);
            }
        }
        std::atomic_bool gLocalKnown {false};

        uintptr_t PlayerVars(uintptr_t self) {
            __try {
                const uintptr_t set  = *reinterpret_cast<const uintptr_t *>(self + 0x590);
                const uintptr_t vars = set ? *reinterpret_cast<const uintptr_t *>(set + 0x08) : 0;
                return vars && *reinterpret_cast<const uintptr_t *>(vars) == gBase + kPlayerVarsVtableRva ? vars : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool CopyVars(uintptr_t vars, uint32_t *values, bool read) {
            __try {
                for (size_t i = 0; i < kMirroredCount; ++i) {
                    auto *slot = reinterpret_cast<uint32_t *>(vars + kMirrored[i]);
                    if (read) {
                        values[i] = *slot;
                    }
                    else {
                        *slot = values[i];
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CopyStance(uintptr_t agent, int32_t *stance, bool read) {
            __try {
                const uintptr_t cs = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                if (!cs) {
                    return false;
                }
                if (read) {
                    *stance = *reinterpret_cast<const int32_t *>(cs + 0xF8);
                }
                else {
                    *reinterpret_cast<int32_t *>(cs + 0xF8) = *stance;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Every variable record of the player variable object: +0x00 vtable, +0x08 name (engine
        // string), +0x18 graph handle, +0x1C value up to the next record. Found once on the local
        // player's object; the clone's has the same layout.
        constexpr size_t kPlayerVarsSize = 0x4950;
        struct Record {
            uint32_t value; // offset of the value
            uint32_t size;  // bytes up to the next record
        };
        Record gRecords[1024];
        size_t gRecordCount = 0;
        std::atomic_bool gRecordsKnown {false};
        uint8_t gLocalBlock[kPlayerVarsSize];

        bool ReadName(uintptr_t record, char *name, size_t size) {
            __try {
                const auto *text = reinterpret_cast<const char *>(record + 0x08);
                if (*reinterpret_cast<const uint8_t *>(record + 0x17) != 0) {
                    if (*reinterpret_cast<const uint8_t *>(record + 0x17) != 1) {
                        return false;
                    }
                    text = *reinterpret_cast<const char *const *>(record + 0x08);
                }
                size_t i = 0;
                for (; i + 1 < size && text[i]; ++i) {
                    const char c = text[i];
                    if (c < 0x20 || c > 0x7E) {
                        return false;
                    }
                    name[i] = c;
                }
                name[i] = 0;
                return i >= 2 && !text[i];
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadQword(uintptr_t address, uint64_t *out) {
            __try {
                *out = *reinterpret_cast<const uint64_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void FindRecords(uintptr_t vars) {
            size_t count = 0;
            uint32_t starts[1024];
            char name[96];
            for (uintptr_t offset = 0x08; offset + 0x20 <= kPlayerVarsSize && count < 1024; offset += 8) {
                uint64_t vtable = 0;
                if (!ReadQword(vars + offset, &vtable) || vtable < gBase + 0x5000000 || vtable >= gBase + 0x7000000 || !ReadName(vars + offset, name, sizeof(name))) {
                    continue;
                }
                starts[count++] = static_cast<uint32_t>(offset);
                offset += 0x18; // the loop adds 8: the next one is at least 0x20 on
            }
            for (size_t i = 0; i < count; ++i) {
                const uint32_t end = i + 1 < count ? starts[i + 1] : static_cast<uint32_t>(kPlayerVarsSize);
                gRecords[i]        = {starts[i] + 0x1C, end - (starts[i] + 0x1C)};
                uint64_t vtable    = 0;
                uint64_t raw       = 0;
                ReadQword(vars + starts[i], &vtable);
                ReadName(vars + starts[i], name, sizeof(name));
                ReadQword(vars + starts[i] + 0x1C, &raw);
                const auto value = static_cast<uint32_t>(raw);
                Core::Trace("clone client: var +%04X %-40s type +%llX, %u bytes, now %08X", starts[i], name, static_cast<unsigned long long>(vtable - gBase), gRecords[i].size, value);
            }
            gRecordCount = count;
            Core::Trace("clone client: %zu variable records", count);
        }

        bool CopyBlock(uintptr_t vars, uint8_t *block, bool read) {
            __try {
                for (size_t i = 0; i < gRecordCount; ++i) {
                    const Record &r = gRecords[i];
                    if (read) {
                        std::memcpy(block + r.value, reinterpret_cast<const void *>(vars + r.value), r.size);
                    }
                    else {
                        std::memcpy(reinterpret_cast<void *>(vars + r.value), block + r.value, r.size);
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void __fastcall AnimUpdate(uintptr_t self) {
            uintptr_t agent = 0;
            float where[3] {};
            const int kind = PlayerKind(self, &agent, where);
            if (kind == 1 && gAgent) {
                // A remote player's position comes from its owner's game; the clone has none, so
                // its replica is put where the clone stands.
                float target[3];
                float facing;
                {
                    std::lock_guard lock(gMutex);
                    std::memcpy(target, gPosition, sizeof(target));
                    facing = gHeading;
                }
                if (gLocalPoseKnown.load(std::memory_order_acquire)) {
                    target[0] = gLocalPose[0] + 3.0f;
                    target[1] = gLocalPose[1];
                    target[2] = gLocalPose[2];
                    facing    = gLocalPose[3];
                }
                PlaceEntity(agent, target, facing);
                const uintptr_t vars = PlayerVars(self);
                static ULONGLONG lastVarsReport = 0;
                if (GetTickCount64() - lastVarsReport >= 3000) {
                    lastVarsReport = GetTickCount64();
                    uint32_t before[kMirroredCount] {};
                    if (vars) {
                        CopyVars(vars, before, true);
                    }
                    Core::Trace("clone client: replica vars %p (%s), air %d, locomotion %d, speed %.2f, mirroring %s", reinterpret_cast<void *>(vars), vars ? "player vars" : "NOT player vars", static_cast<int>(before[1]),
                        static_cast<int>(before[9]), *reinterpret_cast<float *>(&before[16]), gLocalKnown ? "yes" : "no local values yet");
                }
                if (vars && gLocalKnown.load(std::memory_order_acquire)) {
                    if (gRecordsKnown.load(std::memory_order_acquire)) {
                        CopyBlock(vars, gLocalBlock, false);
                    }
                    else {
                        CopyVars(vars, gLocalValues, false);
                    }
                    CopyStance(agent, &gLocalStance, false);
                }
            }
            if (kind == 1) {
                static ULONGLONG lastReport = 0;
                static uintptr_t lastAgent  = 0;
                const ULONGLONG now         = GetTickCount64();
                if (agent != lastAgent || now - lastReport >= 3000) {
                    lastReport = now;
                    lastAgent  = agent;
                    Core::Trace("clone client: remote-player replica %p at %.1f %.1f %.1f (thread %lu)", reinterpret_cast<void *>(agent), where[0], where[1], where[2], GetCurrentThreadId());
                }
            }
            AnimUpdate_original(self);
            if (kind == 2 && gAgent) {
                if (const uintptr_t vars = PlayerVars(self); vars && CopyVars(vars, gLocalValues, true)) {
                    CopyStance(agent, &gLocalStance, true);
                    gLocalKnown.store(true, std::memory_order_release);
                    if (!gRecordsKnown.load(std::memory_order_relaxed)) {
                        static bool searched = false;
                        if (!searched) {
                            searched = true;
                            FindRecords(vars);
                            gRecordsKnown.store(gRecordCount > 0, std::memory_order_release);
                        }
                    }
                    if (gRecordsKnown.load(std::memory_order_relaxed)) {
                        CopyBlock(vars, gLocalBlock, true);
                    }
                }
                if (ReadPose(agent, gLocalPose)) {
                    gLocalPoseKnown.store(true, std::memory_order_release);
                }
            }
        }
    } // namespace

    bool InitPlayerCloneClient() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("4C 8B DC 53 48 83 EC 50 48 8B 81");
        if (target != gBase + 0x37D1930) {
            Core::Trace("clone client: anim update found at %p, expected %p: not hooked", reinterpret_cast<void *>(target), reinterpret_cast<void *>(gBase + 0x37D1930));
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&AnimUpdate), reinterpret_cast<void **>(&AnimUpdate_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("clone client: anim update at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        return status == MH_OK;
    }

    void RequestPlayerClone(const float position[3], float heading) {
        std::lock_guard lock(gMutex);
        std::memcpy(gPosition, position, sizeof(gPosition));
        gHeading   = heading;
        gRequested = true;
    }

    void ProcessPlayerClone(uintptr_t worldOwner) {
        // Once made, the clone is kept where it was last asked to stand (the button again moves it).
        static ULONGLONG lastPlaced = 0, lastReport = 0;
        if (gAgent && !gRequested.load(std::memory_order_relaxed)) {
            const ULONGLONG now = GetTickCount64();
            if (now - lastPlaced >= 200) {
                lastPlaced = now;
                float target[3];
                float facing;
                {
                    std::lock_guard lock(gMutex);
                    std::memcpy(target, gPosition, sizeof(target));
                    facing = gHeading;
                }
                const bool teleported = Teleport(gAgent, target, facing);
                if (now - lastReport >= 2000) {
                    lastReport = now;
                    int kind       = -1;
                    uintptr_t back = 0;
                    float where[3] {};
                    ReadAgent(gAgent, &kind, &back, where);
                    Core::Trace("clone: agent %p kind %d at %.1f %.1f %.1f, kept at %.1f %.1f %.1f (teleport %s)", reinterpret_cast<void *>(gAgent), kind, where[0], where[1], where[2], target[0], target[1], target[2],
                        teleported ? "ok" : "FAILED");
                }
            }
            return;
        }
        if (!gRequested.load(std::memory_order_relaxed)) {
            return;
        }
        float position[3];
        float heading;
        {
            std::lock_guard lock(gMutex);
            gRequested = false;
            std::memcpy(position, gPosition, sizeof(position));
            heading = gHeading;
        }
        if (gDone) {
            Core::Trace("clone: moved to %.1f %.1f %.1f", position[0], position[1], position[2]);
            return;
        }
        Core::Trace("clone: making a player agent on server thread %lu", GetCurrentThreadId());
        gDone = Run(worldOwner, position, heading);
    }
} // namespace AvatarMP::Game
