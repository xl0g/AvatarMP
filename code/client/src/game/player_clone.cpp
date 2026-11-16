#include <utils/safe_win32.h>

#include "player_clone.h"

#include "patterns.h"
#include "server_world.h"
#include "session_guard.h"

#include "core/profile.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;
        using AddCharacterCopy_t       = void(__fastcall *)(uintptr_t, uintptr_t);
        AddCharacterCopy_t gAddCharacterCopy = nullptr;

        // ---------------------------------------------------------------------------------------
        // Server side: making player agents (docs/re/remote_player.md sections 1 and 5)
        // ---------------------------------------------------------------------------------------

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
        // Our agents' GUIDs: this tag, then the character's index. The client tells its replicas
        // apart by them.
        constexpr uint64_t kGuidTag  = 0x415641544152504DULL;
        constexpr size_t kMaxClones  = 15;
        constexpr float kParking[3]  = {0.0f, -2000.0f, 0.0f};

        using OperatorNew_t        = void *(__fastcall *)(size_t);
        using ClientCtor_t         = void *(__fastcall *)(void *, const void *);
        using SaveCopy_t           = void(__fastcall *)(void *, const void *);
        using SaveDtor_t           = void(__fastcall *)(void *);
        using ClientFn_t           = void(__fastcall *)(uintptr_t);
        using WorldForPhase_t      = uintptr_t(__fastcall *)(uintptr_t, const int *);
        using AddAgentToWorld_t    = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t);
        using PlacePlayerAgent_t   = void(__fastcall *)(uintptr_t, const float *, float, int);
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
            RegisterConnection_t registerConnection;
        };
        Functions gFn {};
        bool gResolved = false;
        bool gUsable   = false;

        bool Resolve() {
            if (gResolved) {
                return gUsable;
            }
            gResolved = true;
            bool ok   = true;
            const auto expect = [&ok](const char *name, const char *pattern, uintptr_t rva) -> uintptr_t {
                const uintptr_t found = FindPattern(pattern);
                if (found != gBase + rva) {
                    Core::Trace("native: %s found at %p, expected %p", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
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
            // Called by address (docs/re/remote_player.md section 6).
            gFn.saveCopy           = reinterpret_cast<SaveCopy_t>(gBase + 0x8AADB0);
            gFn.saveDtor           = reinterpret_cast<SaveDtor_t>(gBase + 0x3107CB0);
            gFn.registerConnection = reinterpret_cast<RegisterConnection_t>(gBase + 0xE163E0);
            {
                const uintptr_t found = FindPattern("40 55 56 48 83 EC 28 48 8B EA 48 8B F1 E8 ? ?");
                gAddCharacterCopy     = found == gBase + 0x103B6D0 ? reinterpret_cast<AddCharacterCopy_t>(found) : nullptr;
                Core::Trace("native: AddCharacterCopy at %p (expected %p)", reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + 0x103B6D0));
            }
            gUsable                = ok;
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

        // The ClientCreateInfo, from the real client (docs/re/remote_player.md section 1.4).
        bool FillCreateInfo(uint8_t *ci, uintptr_t real, uint64_t index, const char *name) {
            __try {
                const auto *r = reinterpret_cast<const uint8_t *>(real);
                std::memset(ci, 0, kCreateInfoSize);
                *reinterpret_cast<uintptr_t *>(ci + 0x000) = *reinterpret_cast<const uintptr_t *>(r + 0x88);
                const uint64_t guid[2] {kGuidTag, index};
                std::memcpy(ci + 0x008, guid, sizeof(guid));
                std::strncpy(reinterpret_cast<char *>(ci + 0x018), name, 14); // inline engine string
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

        // The object at client+0x08 is the client's persistence component (docs/re/session_isolation.md):
        // its own state machine loads the save into its character data (+0x210) and stores it every
        // minute. Ours must never run it: state 0xC does nothing.

        bool StopPersistence(uintptr_t client) {
            uintptr_t persistence = 0;
            if (!ReadPointer(client + kClientConnection, &persistence) || !persistence) {
                return false;
            }
            SilencePersistence(persistence);
            return true;
        }

        // Its own character data: the fresh one its constructor made, given a deep copy of the real
        // player's current character (same gpid), so nothing the game does to the character reaches
        // the real player's data. *shared tells whether it fell back to sharing the real one.
        bool LinkToReal(uintptr_t client, uintptr_t real, bool *shared) {
            __try {
                const uintptr_t connection     = *reinterpret_cast<const uintptr_t *>(client + kClientConnection);
                const uintptr_t realConnection = *reinterpret_cast<const uintptr_t *>(real + kClientConnection);
                if (!connection || !realConnection) {
                    return false;
                }
                const uintptr_t realLogin = *reinterpret_cast<const uintptr_t *>(realConnection + kConnectionLogin);
                const uintptr_t ownLogin  = *reinterpret_cast<const uintptr_t *>(connection + kConnectionLogin);
                const uintptr_t realChar  = realLogin ? *reinterpret_cast<const uintptr_t *>(realLogin + 0x3E0) : 0;
                *shared                   = true;
                // A private copy kept the loading screen up forever in game (2026-11-16): off.
                constexpr bool kPrivateCharacter = false;
                if (kPrivateCharacter && gAddCharacterCopy && ownLogin && realChar) {
                    std::memcpy(reinterpret_cast<void *>(ownLogin + 0x3F8), reinterpret_cast<const void *>(realLogin + 0x3F8), 16); // gpid first
                    *reinterpret_cast<uintptr_t *>(ownLogin + 0x408) = *reinterpret_cast<const uintptr_t *>(realLogin + 0x408);
                    *reinterpret_cast<uintptr_t *>(ownLogin + 0x410) = *reinterpret_cast<const uintptr_t *>(realLogin + 0x410);
                    gAddCharacterCopy(ownLogin, realChar);
                    const uintptr_t ownChar = *reinterpret_cast<const uintptr_t *>(ownLogin + 0x3E0);
                    *shared                 = !ownChar || ownChar == realChar;
                }
                if (*shared) {
                    *reinterpret_cast<uintptr_t *>(connection + kConnectionLogin) = realLogin;
                }
                *reinterpret_cast<uint8_t *>(client + 0x49)                 = *reinterpret_cast<const uint8_t *>(real + 0x49);
                *reinterpret_cast<int *>(client + 0x650)                    = *reinterpret_cast<const int *>(real + 0x650);
                *reinterpret_cast<int *>(client + 0x654)                    = *reinterpret_cast<const int *>(real + 0x654);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // NetManager::AddConnection(net, conn) 0x140E163E0: the entry the game's own sequence finds
        // the agent's GUID in (ownership, phase).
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

        uint8_t gCreateInfo[kCreateInfoSize];

        // Makes one player agent; 0 if it failed. Sets broken when the game may be left with a
        // half-made one (no more tries then).
        uintptr_t MakeAgent(uintptr_t worldOwner, uint64_t index, const float *position, float heading, bool *broken) {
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
            // In game at state 11. A player agent made before (while the world loads, in states 8 to
            // 10) keeps the loading screen up forever; 13 and later close the client. And 3 seconds
            // more, for the loading screen to go.
            static ULONGLONG inGameSince = 0;
            const ULONGLONG now          = GetTickCount64();
            if (!rogueServer || managerVtable != gBase + kManagerVtableRva || !real || realState != 11) {
                inGameSince = 0;
                static ULONGLONG lastTrace = 0;
                if (now - lastTrace >= 5000) {
                    lastTrace = now;
                    Core::Trace("native: the game client is not in game yet (manager %p, real client %p in state %d)", reinterpret_cast<void *>(manager), reinterpret_cast<void *>(real), realState);
                }
                return 0;
            }
            if (!inGameSince) {
                inGameSince = now;
            }
            if (now - inGameSince < 3000) {
                return 0;
            }
            char name[16];
            std::snprintf(name, sizeof(name), "Remote%llu", static_cast<unsigned long long>(index));
            if (!FillCreateInfo(gCreateInfo, real, index, name) || !CopySave(gCreateInfo, real)) {
                Core::Trace("native: building the create info CRASHED (caught)");
                *broken = true;
                return 0;
            }
            uintptr_t client = 0;
            const bool built = BuildClient(gCreateInfo, &client);
            DestroySaveCopy(gCreateInfo);
            // Its persistence runs as the game's own does: stopping it kept the loading screen up
            // forever (2026-11-16). Its stores are skipped like every other during a session
            // (session_guard.cpp); its load only touches the session's memory.
            bool shared = true;
            if (!built || !client || !LinkToReal(client, real, &shared) || !RegisterConnection(rogueServer, client)) {
                Core::Trace("native: client %p: building or linking it FAILED", reinterpret_cast<void *>(client));
                *broken = true;
                return 0;
            }
            const bool created = CallClientFn(gFn.createAgent, client);
            uintptr_t agent    = 0;
            ReadPointer(client + kClientAgent, &agent);
            if (!created || !agent || !CallClientFn(gFn.initAgent, client)) {
                Core::Trace("native: creating agent %p CRASHED (caught)", reinterpret_cast<void *>(agent));
                *broken = true;
                return 0;
            }
            uintptr_t world = 0;
            if (!AddToWorld(rogueServer, real, client, agent, &world)) {
                Core::Trace("native: adding agent %p to the world CRASHED (caught)", reinterpret_cast<void *>(agent));
                *broken = true;
                return 0;
            }
            Teleport(agent, position, heading);
            Core::Trace("native: character %llu made: client %p, agent %p, world %p, character data %s", static_cast<unsigned long long>(index), reinterpret_cast<void *>(client), reinterpret_cast<void *>(agent),
                reinterpret_cast<void *>(world), shared ? "SHARED with the real player" : "its own copy");
            return agent;
        }

        // --- Looks (docs/re/remote_appearance.md section 5) ---
        // The server customization component S = *(agent+0x1F8) of each player agent; the game
        // replicates it to the client, whose replica rebuilds the body from it.
        using Look_t              = Shared::Entities::PlayerLook;
        using SetIsMale_t         = void(__fastcall *)(uintptr_t, uint8_t);
        using SetFacialValue_t    = void(__fastcall *)(uintptr_t, const int *, float);
        using GetFacialValue_t    = float(__fastcall *)(uintptr_t, const int *);
        using ProfileFacialWrite_t = void(__fastcall *)(uintptr_t, const int *, float);
        SetIsMale_t gSetIsMale           = nullptr;
        SetFacialValue_t gSetFacialValue = nullptr;
        GetFacialValue_t gGetFacialValue = nullptr;
        ProfileFacialWrite_t ProfileFacialWrite_original = nullptr;
        bool gLooksResolved = false;
        // Gear and features (docs/re/remote_appearance.md sections 9-12).
        using MarkDirty_t     = void(__fastcall *)(uintptr_t);
        using FindOrCreate_t  = uintptr_t(__fastcall *)(uintptr_t, const int *);
        using IsEquipped_t    = uint8_t(__fastcall *)(uintptr_t, uintptr_t);
        using Equip_t         = void(__fastcall *)(uintptr_t, uintptr_t, uint8_t);
        MarkDirty_t gMarkDirty       = nullptr;
        FindOrCreate_t gFindOrCreate = nullptr;
        IsEquipped_t gIsEquipped     = nullptr;
        std::atomic_bool gFeaturesEnabled {false};
        // SetFacialValue ends by writing the value into the real player's profile (shared with our
        // characters): that write is skipped while we set a character's face.
        thread_local bool tSuppressProfileWrites = false;

        void __fastcall ProfileFacialWrite(uintptr_t profile, const int *type, float value) {
            if (tSuppressProfileWrites) {
                return;
            }
            ProfileFacialWrite_original(profile, type, value);
        }

        bool ResolveLooks() {
            if (gLooksResolved) {
                return gSetIsMale && gSetFacialValue && gGetFacialValue && ProfileFacialWrite_original;
            }
            gLooksResolved   = true;
            const auto check = [](const char *name, const char *pattern, uintptr_t rva) -> uintptr_t {
                const uintptr_t found = FindPattern(pattern);
                if (found != gBase + rva) {
                    Core::Trace("native: %s found at %p, expected %p", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
                    return 0;
                }
                return found;
            };
            gSetIsMale              = reinterpret_cast<SetIsMale_t>(check("SetIsMale", "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 58 0F B6", 0xD71D30));
            gSetFacialValue         = reinterpret_cast<SetFacialValue_t>(check("SetFacialValue", "40 55 57 48 83 EC 38 83 3A 12 48 8B", 0xD710C0));
            gGetFacialValue         = reinterpret_cast<GetFacialValue_t>(check("GetFacialValue", "48 83 EC 28 48 8B 49 50 48 85 C9 74", 0xCF5AA0));
            const uintptr_t profile = check("profile facial write", "48 89 5C 24 08 57 48 83 EC 30 48 63 02 0F 29 74", 0x10E1410);
            if (profile && MH_CreateHook(reinterpret_cast<void *>(profile), reinterpret_cast<LPVOID>(&ProfileFacialWrite), reinterpret_cast<void **>(&ProfileFacialWrite_original)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(profile));
            }
            gMarkDirty    = reinterpret_cast<MarkDirty_t>(check("MarkDirty", "48 8B 01 C6 41 08 01 48 85 C0 74 13", 0x90A9B0));
            gFindOrCreate = reinterpret_cast<FindOrCreate_t>(check("map find-or-create",
                "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F1 48 8B FA 48 83 C1 10 E8 ? ? ? ? 48 85 C0 74 13 48 8B 00 48 8B 5C 24 38 48 8B 74 24 40 48 83 C4 20 5F C3 48 8B 05 ? ? ? ? B2 01 48 89 6C 24 30 0F B7 88 D4 00 00 00 E8 ? ? ? ? 48 8B E8 ? ? ? ? AC",
                0xC66CA0));
            gIsEquipped = reinterpret_cast<IsEquipped_t>(check("is-equipped", "48 8B 42 08 44 8B 80 30 01 00 00 4E", 0x28F68F0));
            const bool ok = gSetIsMale && gSetFacialValue && gGetFacialValue && ProfileFacialWrite_original;
            Core::Trace("native: looks %s, gear %s, features %s", ok ? "usable" : "NOT usable", gMarkDirty && gFindOrCreate ? "usable" : "NOT usable", gIsEquipped ? "usable" : "NOT usable");
            return ok;
        }

        uintptr_t Customization(uintptr_t agent) {
            uintptr_t s = 0;
            return ReadPointer(agent + 0x1F8, &s) ? s : 0;
        }

        // The item type of what is equipped in an equipment slot of an inventory, or 0.
        uintptr_t EquippedType(uintptr_t inv, int slot) {
            const uintptr_t element = *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8);
            const uintptr_t entry   = element ? *reinterpret_cast<const uintptr_t *>(element + 0x28) : 0;
            return entry ? *reinterpret_cast<const uintptr_t *>(entry + 0x08) : 0;
        }

        // The override entry of a visual slot in the overrides block, or 0.
        uintptr_t FindOverride(uintptr_t overrides, uint32_t key) {
            const uintptr_t slots = *reinterpret_cast<const uintptr_t *>(overrides + 0x30);
            const uint32_t count  = *reinterpret_cast<const uint32_t *>(overrides + 0x38);
            for (uint32_t i = 0; slots && i < count && i < 256; ++i) {
                if (*reinterpret_cast<const uint32_t *>(slots + i * 0x10) == key) {
                    return *reinterpret_cast<const uintptr_t *>(slots + i * 0x10 + 8);
                }
            }
            return 0;
        }

        bool ReadLook(uintptr_t agent, Look_t *look) {
            __try {
                const uintptr_t s = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                const uintptr_t g = s ? *reinterpret_cast<const uintptr_t *>(s + 0x58) : 0;
                if (!g) {
                    return false;
                }
                look->isMale = *reinterpret_cast<const uint8_t *>(g + 0x60);
                for (int t = 0; t < 18; ++t) {
                    look->facial[t] = gGetFacialValue(s, &t);
                }
                // Gear as worn: per equipped gear slot, its override if one is set, else the item.
                const uintptr_t inv       = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                const uintptr_t overrides = *reinterpret_cast<const uintptr_t *>(s + 0x60);
                look->gearCount           = 0;
                for (int slot = 0; inv && slot < 0x10 && look->gearCount < Look_t::kMaxGear; ++slot) {
                    const uintptr_t type = EquippedType(inv, slot);
                    if (!type) {
                        continue;
                    }
                    auto &piece = look->gear[look->gearCount++];
                    piece.key   = *reinterpret_cast<const uint32_t *>(type + 0x134);
                    std::memcpy(piece.guid, reinterpret_cast<const void *>(type + 0xC8), 16);
                    const uintptr_t entry = overrides ? FindOverride(overrides, piece.key) : 0;
                    static const uint8_t zero[16] {};
                    if (entry && std::memcmp(reinterpret_cast<const void *>(entry + 0x30), zero, 16) != 0) {
                        std::memcpy(piece.guid, reinterpret_cast<const void *>(entry + 0x30), 16);
                    }
                }
                // Features: hair, tattoos... in slots 0x10..0x1F.
                for (int i = 0; inv && i < 16; ++i) {
                    const uintptr_t type = EquippedType(inv, 0x10 + i);
                    if (type) {
                        std::memcpy(look->features[i], reinterpret_cast<const void *>(type + 0xC8), 16);
                    }
                }
                look->known = 1;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool WriteLook(uintptr_t agent, const Look_t *look) {
            __try {
                const uintptr_t s = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                if (!s) {
                    return false;
                }
                gSetIsMale(s, look->isMale);
                for (int t = 0; t < 18; ++t) {
                    gSetFacialValue(s, &t, look->facial[t]);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Gear: an override per visual slot on the character's own customization component
        // (no inventory, no profile); the client re-dresses what it wears there.
        int WriteGear(uintptr_t agent, const Look_t *look) {
            __try {
                const uintptr_t s         = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                const uintptr_t overrides = s ? *reinterpret_cast<const uintptr_t *>(s + 0x60) : 0;
                if (!overrides || !gFindOrCreate || !gMarkDirty) {
                    return -1;
                }
                int written = 0;
                for (uint8_t i = 0; i < look->gearCount && i < Look_t::kMaxGear; ++i) {
                    const auto &piece   = look->gear[i];
                    const int key       = static_cast<int>(piece.key);
                    const uintptr_t entry = gFindOrCreate(overrides + 0x20, &key);
                    if (!entry || std::memcmp(reinterpret_cast<const void *>(entry + 0x30), piece.guid, 16) == 0) {
                        continue;
                    }
                    std::memcpy(reinterpret_cast<void *>(entry + 0x30), piece.guid, 16);
                    *reinterpret_cast<uint8_t *>(entry + 0x28) = 1;
                    if (const uintptr_t parent = *reinterpret_cast<const uintptr_t *>(entry + 0x20)) {
                        gMarkDirty(parent);
                    }
                    ++written;
                }
                return written;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        // Features: equip, in the character's own inventory, the feature item of each slot
        // (only those the local player owns: the inventory is a copy of theirs). With test set, the
        // next other item of the slot instead, to see a change with one game.
        int WriteFeatures(uintptr_t agent, const Look_t *look) {
            __try {
                const uintptr_t inv   = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                const uintptr_t pouch = inv ? *reinterpret_cast<const uintptr_t *>(inv + 0x28 + 9 * 8) : 0;
                if (!pouch || !gIsEquipped) {
                    return -1;
                }
                const uintptr_t elements = *reinterpret_cast<const uintptr_t *>(pouch + 0x08);
                const uint32_t count     = *reinterpret_cast<const uint32_t *>(pouch + 0x10);
                static const uint8_t zero[16] {};
                int equipped = 0;
                for (int i = 0; i < 16; ++i) {
                    if (std::memcmp(look->features[i], zero, 16) == 0) {
                        continue;
                    }
                    const uint32_t slot = 0x10 + i;
                    uintptr_t chosen    = 0;
                    for (uint32_t e = 0; elements && e < count && e < 4096; ++e) {
                        const uintptr_t element = *reinterpret_cast<const uintptr_t *>(elements + e * 8);
                        const uintptr_t entry   = element ? *reinterpret_cast<const uintptr_t *>(element + 0x28) : 0;
                        const uintptr_t type    = entry ? *reinterpret_cast<const uintptr_t *>(entry + 0x08) : 0;
                        if (!type || *reinterpret_cast<const uint32_t *>(type + 0x130) != slot) {
                            continue;
                        }
                        const bool same = std::memcmp(reinterpret_cast<const void *>(type + 0xC8), look->features[i], 16) == 0;
                        if (look->test ? !same : same) {
                            chosen = entry;
                            break;
                        }
                    }
                    if (!chosen || gIsEquipped(inv, chosen)) {
                        continue;
                    }
                    const auto equip = reinterpret_cast<Equip_t>((*reinterpret_cast<void ***>(inv))[0x58 / sizeof(void *)]);
                    equip(inv, chosen, 1);
                    ++equipped;
                }
                return equipped;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        std::mutex gLookMutex;
        Look_t gLocalLook;
        std::unordered_map<uint64_t, Look_t> gRemoteLooks;
        ULONGLONG gLocalLookReadAt = 0;

        // The characters, on the server thread only.
        struct Clone {
            uint64_t index    = 0; // in the GUID, from 1
            uintptr_t agent   = 0;
            uint64_t playerId = 0; // 0: parked
            ULONGLONG placedAt = 0;
            ULONGLONG shownAt  = 0; // when it was given to its player
            Look_t look;          // as last given
        };
        std::vector<Clone> gClones;
        bool gBroken = false;
        ULONGLONG gLastAttempt = 0;

        // Shared between threads: the poses to show and which character shows whom.
        std::mutex gMutex;
        std::vector<RemotePlayerPose> gPoses;
        std::unordered_map<uint64_t, uint64_t> gPlayerOfIndex; // character index -> player id
        std::atomic_bool gAnyPose {false};

        // ---------------------------------------------------------------------------------------
        // Client side: replicas and animation variables (docs/re/remote_player.md section 3)
        // ---------------------------------------------------------------------------------------

        // It takes more than the agent: a stack argument is an output pointer it writes to (crashed
        // when called on with one argument). Every argument is passed on, register and stack ones.
        using AnimUpdate_t = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        AnimUpdate_t AnimUpdate_original = nullptr;
        constexpr uintptr_t kRemoteExtensionVtableRva = 0x619A688;
        constexpr uintptr_t kLocalExtensionVtableRva  = 0x619A6B0;
        constexpr uintptr_t kPlayerVarsVtableRva      = 0x633D270;

        // Every record of the player variable object: +0x00 vtable, +0x08 name (engine string),
        // +0x18 graph handle, +0x1C the value, up to the next record. The same on every client.
        constexpr size_t kPlayerVarsSize = 0x4950;
        constexpr size_t kMaxRecords     = 1024;
        struct Record {
            uint32_t value;
            uint32_t size;
        };
        Record gRecords[kMaxRecords];
        size_t gRecordCount = 0;
        std::atomic_bool gRecordsKnown {false};

        // The local player's values, as last read, and as last sent.
        std::mutex gLocalMutex;
        uint8_t gLocalBlock[kPlayerVarsSize];
        int32_t gLocalStance = 0;
        bool gLocalKnown     = false;
        uint8_t gSentBlock[kPlayerVarsSize];
        int32_t gSentStance = 0;
        bool gSentAny       = false;

        // Remote players' values, applied 100 ms after they arrive (the pose's own delay).
        constexpr ULONGLONG kAnimationDelayMs = 100;
        struct RemoteAnimation {
            std::deque<std::pair<ULONGLONG, std::string>> pending;
            uint8_t block[kPlayerVarsSize] {};
            bool known[kMaxRecords] {};
            int32_t stance = 0;
        };
        std::mutex gRemoteMutex;
        std::unordered_map<uint64_t, std::unique_ptr<RemoteAnimation>> gRemote;

        bool ReadQword(uintptr_t address, uint64_t *out) {
            __try {
                *out = *reinterpret_cast<const uint64_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadName(uintptr_t record, char *name, size_t size) {
            __try {
                const auto *text   = reinterpret_cast<const char *>(record + 0x08);
                const uint8_t flag = *reinterpret_cast<const uint8_t *>(record + 0x17);
                if (flag != 0) {
                    if (flag != 1) {
                        return false;
                    }
                    text = *reinterpret_cast<const char *const *>(record + 0x08);
                }
                size_t i = 0;
                for (; i + 1 < size && text[i]; ++i) {
                    if (text[i] < 0x20 || text[i] > 0x7E) {
                        return false;
                    }
                    name[i] = text[i];
                }
                name[i] = 0;
                return i >= 2 && !text[i];
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void FindRecords(uintptr_t vars) {
            uint32_t starts[kMaxRecords];
            size_t count = 0;
            char name[96];
            for (uintptr_t offset = 0x08; offset + 0x20 <= kPlayerVarsSize && count < kMaxRecords; offset += 8) {
                uint64_t vtable = 0;
                if (!ReadQword(vars + offset, &vtable) || vtable < gBase + 0x5000000 || vtable >= gBase + 0x7000000 || !ReadName(vars + offset, name, sizeof(name))) {
                    continue;
                }
                starts[count++] = static_cast<uint32_t>(offset);
                offset += 0x18; // with the loop's 8: the next record is at least 0x20 on
            }
            for (size_t i = 0; i < count; ++i) {
                const uint32_t end = i + 1 < count ? starts[i + 1] : static_cast<uint32_t>(kPlayerVarsSize);
                gRecords[i]        = {starts[i] + 0x1C, end - (starts[i] + 0x1C)};
            }
            gRecordCount = count;
            Core::Trace("native: %zu animation variable records", count);
        }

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

        bool CopyBlock(uintptr_t vars, uint8_t *block, const bool *only, bool read) {
            __try {
                for (size_t i = 0; i < gRecordCount; ++i) {
                    if (only && !only[i]) {
                        continue;
                    }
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

        // Crouch: the character state's stance (docs/re/player_state.md section 1), not a variable.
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

        // 0 not a player, 1 a remote player's replica, 2 the local player.
        int PlayerKind(uintptr_t self, uintptr_t *agentOut) {
            __try {
                const uintptr_t agent = *reinterpret_cast<const uintptr_t *>(self + 0x18);
                if (!agent) {
                    return 0;
                }
                const uintptr_t extension = *reinterpret_cast<const uintptr_t *>(agent + 0x688);
                const uintptr_t vtable    = extension ? *reinterpret_cast<const uintptr_t *>(extension) : 0;
                *agentOut                 = agent;
                return vtable == gBase + kRemoteExtensionVtableRva ? 1 : (vtable == gBase + kLocalExtensionVtableRva ? 2 : 0);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // The entity GUID: *(agent+0x28)+0x18, as CreateClientAgent reads it.
        bool ReadGuid(uintptr_t agent, uint64_t *guid) {
            __try {
                const uintptr_t id = *reinterpret_cast<const uintptr_t *>(agent + 0x28);
                if (!id) {
                    return false;
                }
                guid[0] = *reinterpret_cast<const uint64_t *>(id + 0x18);
                guid[1] = *reinterpret_cast<const uint64_t *>(id + 0x20);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void PutRecord(std::string &out, uint16_t index, const uint8_t *bytes, uint16_t size) {
            out.append(reinterpret_cast<const char *>(&index), 2);
            out.append(reinterpret_cast<const char *>(&size), 2);
            out.append(reinterpret_cast<const char *>(bytes), size);
        }

        // Applies one message to a remote player's values.
        void Decode(RemoteAnimation &remote, const std::string &data) {
            if (data.size() < 6) {
                return;
            }
            const auto *p   = reinterpret_cast<const uint8_t *>(data.data());
            const auto *end = p + data.size();
            std::memcpy(&remote.stance, p, 4);
            uint16_t count = 0;
            std::memcpy(&count, p + 4, 2);
            p += 6;
            for (uint16_t i = 0; i < count && p + 4 <= end; ++i) {
                uint16_t index = 0, size = 0;
                std::memcpy(&index, p, 2);
                std::memcpy(&size, p + 2, 2);
                p += 4;
                if (p + size > end) {
                    return;
                }
                if (index < gRecordCount && gRecords[index].size == size) {
                    std::memcpy(remote.block + gRecords[index].value, p, size);
                    remote.known[index] = true;
                }
                p += size;
            }
        }

        // Which remote player a replica shows, by its GUID.
        uint64_t PlayerOfReplica(uintptr_t agent) {
            uint64_t guid[2] {};
            if (!ReadGuid(agent, guid)) {
                return 0;
            }
            static std::atomic<uintptr_t> lastTraced {0};
            if (lastTraced.exchange(agent) != agent) {
                Core::Trace("native: replica %p, GUID %016llX %016llX", reinterpret_cast<void *>(agent), static_cast<unsigned long long>(guid[0]), static_cast<unsigned long long>(guid[1]));
            }
            if (guid[0] != kGuidTag) {
                return 0;
            }
            std::lock_guard lock(gMutex);
            const auto it = gPlayerOfIndex.find(guid[1]);
            return it == gPlayerOfIndex.end() ? 0 : it->second;
        }

        bool PoseOf(uint64_t playerId, RemotePlayerPose &pose) {
            std::lock_guard lock(gMutex);
            for (const auto &candidate : gPoses) {
                if (candidate.playerId == playerId) {
                    pose = candidate;
                    return true;
                }
            }
            return false;
        }

        void ShowReplica(uintptr_t self, uintptr_t agent) {
            const uint64_t playerId = PlayerOfReplica(agent);
            if (!playerId) {
                return;
            }
            RemotePlayerPose pose;
            if (PoseOf(playerId, pose)) {
                // A remote player's pose comes from its owner's game; ours have none, so their
                // replicas are put on the player's pose here, every frame.
                PlaceEntity(agent, pose.position, pose.heading);
            }
            const uintptr_t vars = PlayerVars(self);
            if (!vars || !gRecordsKnown.load(std::memory_order_acquire)) {
                return;
            }
            std::lock_guard lock(gRemoteMutex);
            const auto it = gRemote.find(playerId);
            if (it == gRemote.end()) {
                return;
            }
            RemoteAnimation &remote = *it->second;
            const ULONGLONG now     = GetTickCount64();
            while (!remote.pending.empty() && now - remote.pending.front().first >= kAnimationDelayMs) {
                Decode(remote, remote.pending.front().second);
                remote.pending.pop_front();
            }
            CopyBlock(vars, remote.block, remote.known, false);
            CopyStance(agent, &remote.stance, false);
        }

        void ReadLocal(uintptr_t self, uintptr_t agent) {
            const uintptr_t vars = PlayerVars(self);
            if (!vars) {
                return;
            }
            if (!gRecordsKnown.load(std::memory_order_relaxed)) {
                static bool searched = false;
                if (searched) {
                    return;
                }
                searched = true;
                FindRecords(vars);
                gRecordsKnown.store(gRecordCount > 0, std::memory_order_release);
                if (!gRecordCount) {
                    return;
                }
            }
            std::lock_guard lock(gLocalMutex);
            if (CopyBlock(vars, gLocalBlock, nullptr, true) && CopyStance(agent, &gLocalStance, true)) {
                gLocalKnown = true;
            }
        }

        // --- Collision (docs/re/remote_collision.md) ---
        // Replicas have no physics body: only the local player has a character proxy. So the
        // local player's proxy is pushed out of every remote character, through the game's own
        // setter PhysChar::SetPosition(pc, pos, keepVertical, syncBody).
        using PhysSetPosition_t                = void(__fastcall *)(uintptr_t, const float *, bool, bool);
        PhysSetPosition_t gPhysSetPosition     = nullptr;
        constexpr uintptr_t kPhysCharVtableRva = 0x60DBB48;
        constexpr float kBodyRadius            = 0.8f; // both characters together
        constexpr float kBodyHeight            = 1.8f;

        uintptr_t PhysChar(uintptr_t agent) {
            __try {
                const uintptr_t component = *reinterpret_cast<const uintptr_t *>(agent + 0x230);
                const uintptr_t pc        = component ? *reinterpret_cast<const uintptr_t *>(component + 0xA8) : 0;
                return pc && *reinterpret_cast<const uintptr_t *>(pc) == gBase + kPhysCharVtableRva ? pc : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool ReadPosition(uintptr_t agent, float *out) {
            __try {
                std::memcpy(out, reinterpret_cast<const void *>(agent + 0x94), sizeof(float) * 3);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallPhysSetPosition(uintptr_t pc, const float *position) {
            __try {
                gPhysSetPosition(pc, position, false, true);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void PushLocalOut(uintptr_t agent) {
            if (!gPhysSetPosition) {
                return;
            }
            const uintptr_t pc = PhysChar(agent);
            static bool traced = false;
            if (!traced) {
                traced = true;
                Core::Trace("native: local player's character proxy %p", reinterpret_cast<void *>(pc));
            }
            float me[3];
            if (!pc || !ReadPosition(agent, me)) {
                return;
            }
            std::vector<RemotePlayerPose> poses;
            {
                std::lock_guard lock(gMutex);
                poses = gPoses;
            }
            for (const auto &pose : poses) {
                const float *it = pose.position;
                float dx = me[0] - it[0], dz = me[2] - it[2];
                const float d2 = dx * dx + dz * dz;
                if (d2 >= kBodyRadius * kBodyRadius || std::fabs(me[1] - it[1]) >= kBodyHeight) {
                    continue;
                }
                float d = std::sqrt(d2);
                if (d < 1e-3f) {
                    dx = 1.0f;
                    dz = 0.0f;
                    d  = 1.0f;
                }
                alignas(16) float out[4] {it[0] + dx / d * kBodyRadius, me[1], it[2] + dz / d * kBodyRadius, 0.0f};
                static std::atomic_bool pushTraced {false};
                const bool ok = CallPhysSetPosition(pc, out);
                if (!pushTraced.exchange(true) || !ok) {
                    Core::Trace("native: pushed out of player %llu: %s", static_cast<unsigned long long>(pose.playerId), ok ? "ok" : "CRASHED (caught)");
                }
                if (!ok) {
                    gPhysSetPosition = nullptr;
                    return;
                }
                me[0] = out[0];
                me[2] = out[2];
            }
        }

        uintptr_t __fastcall AnimUpdate(uintptr_t self, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            uintptr_t agent = 0;
            int kind        = 0;
            {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                kind = PlayerKind(self, &agent);
            if (kind == 1 && gAnyPose.load(std::memory_order_relaxed)) {
                ShowReplica(self, agent);
                static std::atomic<uintptr_t> tracedReplica {0};
                if (tracedReplica.exchange(agent) != agent) {
                    Core::Trace("native: replica %p character proxy %p (none expected)", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(PhysChar(agent)));
                }
            }
            if (kind == 2 && gAnyPose.load(std::memory_order_relaxed)) {
                PushLocalOut(agent);
            }
            }
            const uintptr_t result = AnimUpdate_original(self, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (kind == 2) {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                ReadLocal(self, agent);
            }
            return result;
        }
    } // namespace

    bool InitNativePlayers() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("4C 8B DC 53 48 83 EC 50 48 8B 81");
        if (target != gBase + 0x37D1930) {
            Core::Trace("native: anim update found at %p, expected %p: not hooked", reinterpret_cast<void *>(target), reinterpret_cast<void *>(gBase + 0x37D1930));
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&AnimUpdate), reinterpret_cast<void **>(&AnimUpdate_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("native: anim update at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        const auto setPosition = FindPattern("48 89 6C 24 18 56 48 83 EC 50 8B 81 98 01 00 00 41 0F B6 E8");
        gPhysSetPosition       = setPosition == gBase + 0x34362A0 ? reinterpret_cast<PhysSetPosition_t>(setPosition) : nullptr;
        Core::Trace("native: PhysChar::SetPosition at %p (expected %p)", reinterpret_cast<void *>(setPosition), reinterpret_cast<void *>(gBase + 0x34362A0));
        return status == MH_OK;
    }

    void SetNativePlayers(const RemotePlayerPose *poses, size_t count) {
        std::lock_guard lock(gMutex);
        gPoses.assign(poses, poses + count);
        gAnyPose = count > 0;
    }

    void ProcessNativePlayers(uintptr_t worldOwner) {
        // Our own look, for the others, every 2 seconds.
        if (const ULONGLONG at = GetTickCount64(); at - gLocalLookReadAt >= 2000) {
            gLocalLookReadAt = at;
            uintptr_t manager = 0, real = 0, agent = 0;
            ReadPointer(worldOwner + kOwnerClientManager, &manager);
            if (manager) {
                ReadPointer(manager + kManagerClient, &real);
            }
            if (real) {
                ReadPointer(real + kClientAgent, &agent);
            }
            Look_t look;
            if (agent && ResolveLooks() && ReadLook(agent, &look)) {
                std::lock_guard lock(gLookMutex);
                if (!(gLocalLook == look)) {
                    Core::Trace("native: our look: %s, face %.2f %.2f %.2f ..., %u gear pieces", look.isMale ? "male" : "female", look.facial[0], look.facial[1], look.facial[2], look.gearCount);
                    for (uint8_t i = 0; i < look.gearCount; ++i) {
                        uint64_t g[2];
                        std::memcpy(g, look.gear[i].guid, 16);
                        Core::Trace("native:   gear key %u: %016llX%016llX", look.gear[i].key, static_cast<unsigned long long>(g[0]), static_cast<unsigned long long>(g[1]));
                    }
                    for (int i = 0; i < 16; ++i) {
                        uint64_t g[2];
                        std::memcpy(g, look.features[i], 16);
                        if (g[0] || g[1]) {
                            Core::Trace("native:   feature slot 0x%X: %016llX%016llX", 0x10 + i, static_cast<unsigned long long>(g[0]), static_cast<unsigned long long>(g[1]));
                        }
                    }
                }
                gLocalLook = look;
            }
        }
        if (gClones.empty() && !gAnyPose.load(std::memory_order_relaxed)) {
            return;
        }
        std::vector<RemotePlayerPose> poses;
        {
            std::lock_guard lock(gMutex);
            poses = gPoses;
        }
        const ULONGLONG now = GetTickCount64();

        // Characters whose player left are parked, for the next one.
        for (auto &clone : gClones) {
            if (clone.playerId && std::none_of(poses.begin(), poses.end(), [&](const RemotePlayerPose &pose) {
                    return pose.playerId == clone.playerId;
                })) {
                Core::Trace("native: player %llu gone, character %llu parked", static_cast<unsigned long long>(clone.playerId), static_cast<unsigned long long>(clone.index));
                clone.playerId = 0;
                Teleport(clone.agent, kParking, 0.0f);
                std::lock_guard lock(gMutex);
                gPlayerOfIndex.erase(clone.index);
            }
        }

        for (const auto &pose : poses) {
            auto it = std::find_if(gClones.begin(), gClones.end(), [&](const Clone &clone) {
                return clone.playerId == pose.playerId;
            });
            if (it == gClones.end()) {
                it = std::find_if(gClones.begin(), gClones.end(), [](const Clone &clone) {
                    return clone.playerId == 0;
                });
                if (it == gClones.end()) {
                    // A new character: at most one try a second, none once one has gone wrong.
                    if (gBroken || gClones.size() >= kMaxClones || now - gLastAttempt < 1000 || !Resolve()) {
                        continue;
                    }
                    gLastAttempt     = now;
                    const auto index = static_cast<uint64_t>(gClones.size() + 1);
                    const uintptr_t agent = MakeAgent(worldOwner, index, pose.position, pose.heading, &gBroken);
                    if (!agent) {
                        continue;
                    }
                    gClones.push_back({index, agent, 0, 0});
                    it = gClones.end() - 1;
                }
                it->playerId = pose.playerId;
                it->placedAt = 0;
                it->shownAt  = now;
                it->look     = {};
                Core::Trace("native: player %llu shown by character %llu", static_cast<unsigned long long>(pose.playerId), static_cast<unsigned long long>(it->index));
                std::lock_guard lock(gMutex);
                gPlayerOfIndex[it->index] = pose.playerId;
            }
            // Its player's look, once it is there (half a second on) and whenever it changes.
            if (now - it->shownAt >= 500) {
                Look_t wanted;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gRemoteLooks.find(pose.playerId); found != gRemoteLooks.end()) {
                        wanted = found->second;
                    }
                }
                if (wanted.known && !(wanted == it->look) && ResolveLooks()) {
                    tSuppressProfileWrites = true;
                    const bool ok          = WriteLook(it->agent, &wanted);
                    tSuppressProfileWrites = false;
                    const int gear         = WriteGear(it->agent, &wanted);
                    const int features     = gFeaturesEnabled.load() ? WriteFeatures(it->agent, &wanted) : -2;
                    it->look               = wanted;
                    Core::Trace("native: character %llu given player %llu's look (%s): body %s, %d gear overrides written of %u, features %d", static_cast<unsigned long long>(it->index), static_cast<unsigned long long>(pose.playerId),
                        wanted.isMale ? "male" : "female", ok ? "done" : "CRASHED (caught)", gear, wanted.gearCount, features);
                }
            }
            // The server's copy follows too (5 times a second), so the game knows where it is.
            if (now - it->placedAt >= 200) {
                it->placedAt = now;
                Teleport(it->agent, pose.position, pose.heading);
            }
        }
    }

    std::string CaptureLocalAnimation(bool all) {
        std::string out;
        if (!gRecordsKnown.load(std::memory_order_acquire)) {
            return out;
        }
        std::lock_guard lock(gLocalMutex);
        if (!gLocalKnown) {
            return out;
        }
        all = all || !gSentAny;
        out.append(reinterpret_cast<const char *>(&gLocalStance), 4);
        out.append(2, '\0'); // count, set below
        uint16_t count = 0;
        for (size_t i = 0; i < gRecordCount; ++i) {
            const Record &r = gRecords[i];
            if (r.size > 0xFFFF || (!all && std::memcmp(gLocalBlock + r.value, gSentBlock + r.value, r.size) == 0)) {
                continue;
            }
            PutRecord(out, static_cast<uint16_t>(i), gLocalBlock + r.value, static_cast<uint16_t>(r.size));
            ++count;
        }
        if (count == 0 && gLocalStance == gSentStance && !all) {
            return {};
        }
        std::memcpy(out.data() + 4, &count, 2);
        std::memcpy(gSentBlock, gLocalBlock, sizeof(gSentBlock));
        gSentStance = gLocalStance;
        gSentAny    = true;
        return out;
    }

    void SetNativeFeatures(bool enabled) {
        gFeaturesEnabled = enabled;
    }

    bool GetLocalLook(Shared::Entities::PlayerLook &look) {
        std::lock_guard lock(gLookMutex);
        look = gLocalLook;
        return look.known != 0;
    }

    void SetNativeLooks(std::vector<std::pair<uint64_t, Shared::Entities::PlayerLook>> looks) {
        std::lock_guard lock(gLookMutex);
        gRemoteLooks.clear();
        for (auto &[id, look] : looks) {
            gRemoteLooks[id] = look;
        }
    }

    void ApplyRemoteAnimation(uint64_t playerId, const std::string &data) {
        std::lock_guard lock(gRemoteMutex);
        auto &remote = gRemote[playerId];
        if (!remote) {
            remote = std::make_unique<RemoteAnimation>();
        }
        remote->pending.emplace_back(GetTickCount64(), data);
        while (remote->pending.size() > 64) {
            remote->pending.pop_front();
        }
    }
} // namespace AvatarMP::Game
