#include <utils/safe_win32.h>

#include "player_clone.h"

#include "patterns.h"

#include "core/trace.h"

#include <atomic>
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
            return true;
        }
    } // namespace

    void RequestPlayerClone(const float position[3], float heading) {
        std::lock_guard lock(gMutex);
        std::memcpy(gPosition, position, sizeof(gPosition));
        gHeading   = heading;
        gRequested = true;
    }

    void ProcessPlayerClone(uintptr_t worldOwner) {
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
            Core::Trace("clone: already made once this session");
            return;
        }
        Core::Trace("clone: making a player agent on server thread %lu", GetCurrentThreadId());
        gDone = Run(worldOwner, position, heading);
    }
} // namespace AvatarMP::Game
