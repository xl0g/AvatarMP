#include <utils/safe_win32.h>

#include "player_clone.h"

#include "patterns.h"
#include "appearance.h"
#include "weapons.h"
#include "mounts.h"
#include "toggles.h"
#include "pvp.h"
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
        using AddCharacterCopy_t       = int(__fastcall *)(uintptr_t, uintptr_t);
        AddCharacterCopy_t gAddCharacterCopy = nullptr;
        using AccountCopy_t            = void(__fastcall *)(uintptr_t, uintptr_t, char, char);
        AccountCopy_t gAccountCopy     = nullptr;
        using NewCharacter_t                 = int(__fastcall *)(uintptr_t);
        using SelectCurrent_t                = void(__fastcall *)(uintptr_t);
        using Field_t                        = uintptr_t(__fastcall *)(uintptr_t, uint16_t);
        NewCharacter_t gNewCharacter         = nullptr;
        SelectCurrent_t gSelectCurrent       = nullptr;
        Field_t gField                       = nullptr;
        // Remote characters get a copy of our character of their own (clone_character.md).
        constexpr bool gOwnCharacters        = true;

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
        constexpr size_t kMaxClones  = 64; // including those retired after dying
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
                const uintptr_t create = FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8D 99 D8");
                const uintptr_t select = FindPattern("48 89 5C 24 18 57 48 83 EC 20 48 8B D9 48 81 C1");
                const uintptr_t field  = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA");
                gNewCharacter  = create == gBase + 0x103B4A0 ? reinterpret_cast<NewCharacter_t>(create) : nullptr;
                gSelectCurrent = select == gBase + 0x108C5A0 ? reinterpret_cast<SelectCurrent_t>(select) : nullptr;
                gField         = field == gBase + 0x1075CC0 ? reinterpret_cast<Field_t>(field) : nullptr;
                const uintptr_t account = FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 20 44 88 44 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 0F");
                gAccountCopy            = account == gBase + 0x10CD370 ? reinterpret_cast<AccountCopy_t>(account) : nullptr;
                Core::Trace("native: account copy %p", reinterpret_cast<void *>(gAccountCopy));
                Core::Trace("native: new character %p, select %p, field %p", reinterpret_cast<void *>(gNewCharacter), reinterpret_cast<void *>(gSelectCurrent), reinterpret_cast<void *>(gField));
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

        // Field handle -> storage (docs/re/clone_character.md section 1).
        uintptr_t FieldOf(uintptr_t handle) {
            return gField(handle - *reinterpret_cast<const uint16_t *>(handle), *reinterpret_cast<const uint16_t *>(handle + 2));
        }

        uintptr_t ListOf(uintptr_t handle, uint32_t *count) {
            const auto storage = reinterpret_cast<const uintptr_t *>(FieldOf(handle));
            *count             = storage ? *reinterpret_cast<const uint32_t *>(storage + 1) : 0;
            return storage ? storage[0] : 0;
        }

        bool CopyCharacter(uintptr_t connection, uintptr_t realLogin, uintptr_t ownLogin, uintptr_t realChar, uintptr_t client) {
            __try {
                *reinterpret_cast<int *>(connection) = 0xC;
                std::memcpy(reinterpret_cast<void *>(ownLogin + 0x3F8), reinterpret_cast<const void *>(realLogin + 0x3F8), 16);
                *reinterpret_cast<uintptr_t *>(ownLogin + 0x408) = *reinterpret_cast<const uintptr_t *>(realLogin + 0x408);
                *reinterpret_cast<uintptr_t *>(ownLogin + 0x410) = *reinterpret_cast<const uintptr_t *>(realLogin + 0x410);
                const int index    = gAddCharacterCopy(ownLogin, realChar);
                const uintptr_t copy = *reinterpret_cast<const uintptr_t *>(ownLogin + 0x3E0);
                if (index != 0 || !copy || copy == realChar) {
                    Core::Trace("native: character copy FAILED (index %d, copy %p, real %p)", index, reinterpret_cast<void *>(copy), reinterpret_cast<void *>(realChar));
                    return false;
                }
                gAccountCopy(FieldOf(ownLogin + 0x3D0), FieldOf(realLogin + 0x3D0), 0, 1);
                const uintptr_t inventory = FieldOf(copy + 0x3D8), realInventory = FieldOf(realChar + 0x3D8);
                uint32_t records = 0, realRecords = 0, entries = 0;
                const uintptr_t record = ListOf(inventory + 0x70, &records), realRecord = ListOf(realInventory + 0x70, &realRecords);
                if (records && record == realRecord) {
                    Core::Trace("native: character copy shares the real item records: NOT used");
                    return false;
                }
                // Its inventory left empty: re-keying the ids of the saved items was not enough (some
                // other fields still named the real player's items, whose look then stopped showing
                // while the copy existed, 2026-11-17). Its items are the ones of its look, made
                // later (ApplyLook); body, face and the customization block stay copied.
                const auto storage = reinterpret_cast<uintptr_t *>(FieldOf(inventory + 0x70));
                const auto pouches = reinterpret_cast<uintptr_t *>(FieldOf(inventory + 0x3C));
                ListOf(inventory + 0x3C, &entries);
                if (storage) {
                    *reinterpret_cast<uint32_t *>(storage + 1) = 0;
                }
                if (pouches) {
                    *reinterpret_cast<uint32_t *>(pouches + 1) = 0;
                }
                uint32_t realLeft = 0;
                ListOf(realInventory + 0x70, &realLeft);
                Core::Trace("native: character copied (copy %p of %p): inventory emptied (%u records, %u pouch entries), real's still has %u records",
                    reinterpret_cast<void *>(copy), reinterpret_cast<void *>(realChar), records, entries, realLeft);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Core::Trace("native: character copy CRASHED (caught)");
                return false;
            }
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
                // Its own character data (docs/re/clone_character.md section 6): the game's own
                // "one character to a fresh account" copy of the real player's character into the
                // fresh data its constructor made, with every item instance id re-keyed so none is
                // shared with the real player's items (shared ids froze or crashed the game). Its
                // persistence is parked (state 0xC): it never loads or stores anything.
                // (Earlier tries, off: sharing the real data; a NEW character, grey and crashing.)
                if (gOwnCharacters && gAddCharacterCopy && gAccountCopy && gField && ownLogin && realChar && ownLogin != realLogin) {
                    *shared = !CopyCharacter(connection, realLogin, ownLogin, realChar, client);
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
        // Its hitboxes (controller agent+0x380, vf+0x20 places its bodies on the agent's matrix,
        // docs/re/pvp_projectiles.md section 7): the game moves them for players it moves itself;
        // ours are teleported, and arrows on the server went through them.
        void UpdateHitboxes(uintptr_t agent) {
            static int traces = 0;
            __try {
                const uintptr_t ctrl = *reinterpret_cast<const uintptr_t *>(agent + 0x380);
                if (!ctrl) {
                    return;
                }
                using Update_t    = void(__fastcall *)(uintptr_t);
                const auto update = reinterpret_cast<Update_t>((*reinterpret_cast<void ***>(ctrl))[0x20 / sizeof(void *)]);
                if (traces < 3) {
                    ++traces;
                    Core::Trace("native: hitboxes of %p: controller %p, update %p", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(ctrl), reinterpret_cast<void *>(update));
                }
                update(ctrl);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                if (traces < 6) {
                    ++traces;
                    Core::Trace("native: hitbox update of %p CRASHED (caught)", reinterpret_cast<void *>(agent));
                }
            }
        }

        bool Teleport(uintptr_t agent, const float *position, float heading) {
            __try {
                const uintptr_t movement = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                if (!movement) {
                    return false;
                }
                using Teleport_t    = void(__fastcall *)(uintptr_t, const float *, float);
                const auto teleport = reinterpret_cast<Teleport_t>((*reinterpret_cast<void ***>(movement))[0xC8 / sizeof(void *)]);
                teleport(movement, position, heading);
                UpdateHitboxes(agent);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uint8_t gCreateInfo[kCreateInfoSize];
        // Characters with character data of their own (server thread): items can be made for them.
        std::vector<uintptr_t> gOwnData;

        // A character made from the real player's data would load their saved inventory with the
        // same item instance ids: both inventories would then share item objects, and changing one
        // froze the game (docs/re/clone_items.md). The load is skipped while we make a character;
        // it keeps its template items and default features, all with ids of its own.
        using LoadSavedInventory_t = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        LoadSavedInventory_t LoadSavedInventory_original = nullptr;
        using SetNotifications_t                         = void(__fastcall *)(uintptr_t, uint8_t);
        SetNotifications_t gSetNotifications             = nullptr;
        thread_local bool tMakingCharacter               = false;
        std::atomic<int> gLoadsSkipped {0};

        uintptr_t __fastcall LoadSavedInventory(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            if (tMakingCharacter) {
                ++gLoadsSkipped;
                return 0;
            }
            return LoadSavedInventory_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
        }

        void InstallInventoryGuard() {
            static bool done = false;
            if (done) {
                return;
            }
            done             = true;
            const auto load  = FindPattern("40 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 88 00 00 00 4C 8B F1");
            const auto notif = FindPattern("4C 8D 49 28 88 91 21 02 00 00 4C 8D");
            gSetNotifications = notif == gBase + 0xC06100 ? reinterpret_cast<SetNotifications_t>(notif) : nullptr;
            if (load == gBase + 0xB74D10 && MH_CreateHook(reinterpret_cast<void *>(load), reinterpret_cast<LPVOID>(&LoadSavedInventory), reinterpret_cast<void **>(&LoadSavedInventory_original)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(load));
            }
            Core::Trace("native: saved-inventory load at %p (expected %p) %s, notifications switch %p", reinterpret_cast<void *>(load), reinterpret_cast<void *>(gBase + 0xB74D10),
                LoadSavedInventory_original ? "guarded" : "NOT guarded", reinterpret_cast<void *>(gSetNotifications));
        }

        bool QuietInventory(uintptr_t agent) {
            __try {
                const uintptr_t inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!inv || !gSetNotifications) {
                    return false;
                }
                gSetNotifications(inv, 0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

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
            // Skipping the saved-inventory load crashed the game 0.3 s after the character was made
            // (2026-11-16): off until docs/re/clone_items.md has a sound way.
            constexpr bool kOwnInventory = false;
            if (kOwnInventory) {
                InstallInventoryGuard();
            }
            if (!gSetNotifications) {
                const auto notif  = FindPattern("4C 8D 49 28 88 91 21 02 00 00 4C 8D");
                gSetNotifications = notif == gBase + 0xC06100 ? reinterpret_cast<SetNotifications_t>(notif) : nullptr;
            }
            const int skippedBefore = gLoadsSkipped.load();
            tMakingCharacter        = kOwnInventory;
            const bool created      = CallClientFn(gFn.createAgent, client);
            uintptr_t agent         = 0;
            ReadPointer(client + kClientAgent, &agent);
            const bool initialised = created && agent && CallClientFn(gFn.initAgent, client);
            tMakingCharacter       = false;
            // Its inventory never mirrors into the shared character data.
            const bool quiet = agent && QuietInventory(agent);
            Core::Trace("native: character %llu: saved inventory load skipped %d time(s), notifications off: %s", static_cast<unsigned long long>(index), gLoadsSkipped.load() - skippedBefore, quiet ? "yes" : "NO");
            if (!initialised) {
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
            if (!shared) {
                gOwnData.push_back(agent);
            }
            Core::Trace("native: character %llu made: client %p, agent %p, world %p, character data %s", static_cast<unsigned long long>(index), reinterpret_cast<void *>(client), reinterpret_cast<void *>(agent),
                reinterpret_cast<void *>(world), shared ? "SHARED with the real player" : "its own copy");
            return agent;
        }

        // --- Looks (appearance.cpp) ---
        using Look_t = Shared::Entities::PlayerLook;
        std::mutex gLookMutex;
        Look_t gMyLook;      // chosen in the editor, worn by our own character
        bool gMyLookNew = false;
        Look_t gMyLookWorn;  // the last one given to it
        Look_t gLocalBody;   // what our character has now, for the editor
        std::unordered_map<uint64_t, Look_t> gRemoteLooks;
        Shared::Entities::PlayerWeapon gLocalWeapon;
        std::vector<std::pair<std::string, int>> gToGive; // item GUIDs (16 bytes) and counts
        std::unordered_map<uint64_t, Shared::Entities::PlayerMount> gRemoteMounts;
        std::unordered_map<uint64_t, uintptr_t> gReplicaOfPlayer; // under gLookMutex
        std::unordered_map<uint64_t, float> gRemoteHealth;        // under gLookMutex
        std::unordered_map<uint64_t, Shared::Entities::PlayerWeapon> gRemoteWeapons;
        ULONGLONG gLocalBodyReadAt = 0;

        // The characters, on the server thread only.
        struct Clone {
            uint64_t index    = 0; // in the GUID, from 1
            uintptr_t agent   = 0;
            uint64_t playerId = 0; // 0: parked
            ULONGLONG placedAt = 0;
            ULONGLONG shownAt  = 0; // when it was given to its player
            Look_t look;          // as last given
            ULONGLONG lookAt = 0;
            bool spent       = false; // died: parked for good (its body is gone on the client)
            bool playerDied  = false; // its player was reported dead since it died
            ULONGLONG diedAt = 0;
        };
        std::vector<Clone> gClones;
        // Our own game client is in the world (state 11), seen on the server thread.
        std::atomic_bool gLocalInWorld {false};
        // The server's starting loadout (GameRules), under gLookMutex.
        std::vector<std::string> gServerLoadout;
        std::atomic_bool gServerLoadoutKnown {false};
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
            SetRiderReplica(playerId, agent);
            {
                std::lock_guard lock(gLookMutex);
                gReplicaOfPlayer[playerId] = agent;
            }
            SetClientCharacter(playerId, agent);
            RemotePlayerPose pose;
            // While riding, the game attaches the character to its mount's saddle: not placed here.
            if (!IsRiding(playerId) && !IsDeadHere(playerId) && PoseOf(playerId, pose)) {
                // A remote player's pose comes from its owner's game; ours have none, so their
                // replicas are put on the player's pose here, every frame.
                PlaceEntity(agent, pose.position, pose.heading);
            }
            {
                Shared::Entities::PlayerWeapon weapon;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto it = gRemoteWeapons.find(playerId); it != gRemoteWeapons.end()) {
                        weapon = it->second;
                    }
                }
                if (gToggleWeapons.load()) {
                    ShowWeapon(agent, playerId, weapon);
                }
                PlayShots(agent, playerId);
                SetReplicaOf(playerId, agent);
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
            // Just hit by us: the game plays its hit reaction on the character for a moment.
            if (RecentlyHit(playerId)) {
                return;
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
            // (PushLocalOut: off. The game keeps players apart by itself, and the proxy lookup read
            // invalid memory every frame.)
            if (kind == 0 && AnyRemoteMount()) {
                ShowRemoteMount(self, agent);
            }
            }
            const uintptr_t result = AnimUpdate_original(self, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (kind == 2) {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                ReadLocal(self, agent);
                ReadLocalRider(agent);
                SetLocalCharacter(agent);
                SetClientPlayer(agent);
            }
            else if (kind == 0 && IsLocalMount(agent)) {
                ReadLocalMount(self, agent);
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
        // Our own character: the catalog once the world is up, its body for the editor every 2
        // seconds, and the look chosen in the editor.
        {
            uintptr_t manager = 0, real = 0, agent = 0;
            int state         = -1;
            ReadPointer(worldOwner + kOwnerClientManager, &manager);
            if (manager) {
                ReadPointer(manager + kManagerClient, &real);
            }
            if (real) {
                ReadPointer(real + kClientAgent, &agent);
                ReadInt(real + kClientState, &state);
            }
            const ULONGLONG at = GetTickCount64();
            gLocalInWorld = agent && state == 11;
            if (agent && state == 11) {
                SetShooter(agent);
                {
                    std::vector<PvpCharacter> characters;
                    {
                        std::lock_guard lock(gLookMutex);
                        for (const auto &clone : gClones) {
                            if (clone.playerId) {
                                const auto health = gRemoteHealth.find(clone.playerId);
                                characters.push_back({clone.playerId, clone.agent, health != gRemoteHealth.end() ? health->second : -1.0f});
                            }
                        }
                    }
                    ProcessPvp(agent, characters);
                }
                SummonPending(agent);
                Shared::Entities::PlayerWeapon weapon;
                if (ReadWeapon(agent, weapon)) {
                    std::lock_guard lock(gLookMutex);
                    gLocalWeapon = weapon;
                }
                if (at - gLocalBodyReadAt >= 2000) {
                    gLocalBodyReadAt = at;
                    LoadCatalog();
                    Look_t body;
                    if (ReadBody(agent, body)) {
                        body.known = 1;
                        std::lock_guard lock(gLookMutex);
                        gLocalBody = body;
                    }
                }
                Look_t mine;
                bool wear = false;
                // At most one look every half second: the latest one wins.
                static ULONGLONG lastWorn = 0;
                if (at - lastWorn >= 500) {
                    std::lock_guard lock(gLookMutex);
                    if (gMyLookNew) {
                        lastWorn = at;
                        gMyLookNew = false;
                        mine       = gMyLook;
                        wear       = true;
                    }
                }
                // Starting loadout, once per world: weapons and every ammo (the server will decide it
                // later, like the look).
                {
                    static uintptr_t givenTo = 0, seen = 0;
                    static ULONGLONG seenAt  = 0;
                    if (agent != seen) {
                        seen   = agent;
                        seenAt = GetTickCount64();
                    }
                    if (agent != givenTo && GetTickCount64() - seenAt > 5000) {
                        const auto armory = GetArmory();
                        if (!armory.empty()) {
                            // The server's (GameRules), or this default if none came within 15 s.
                            std::vector<std::string> loadout;
                            {
                                std::lock_guard lock(gLookMutex);
                                loadout = gServerLoadout;
                            }
                            if (!gServerLoadoutKnown.load() && GetTickCount64() - seenAt < 15000) {
                                goto noLoadoutYet;
                            }
                            if (!gServerLoadoutKnown.load()) {
                                loadout = {"weapon_item_longbow_v1", "weapon_item_assaultrifle_v1", "weapon_item_shotgun_v1"};
                            }
                            std::vector<std::pair<std::string, int>> starter;
                            for (const auto &name : loadout) {
                                for (const auto &item : armory) {
                                    if (item.name == name) {
                                        starter.emplace_back(std::string(reinterpret_cast<const char *>(item.guid), 16), 1);
                                        break;
                                    }
                                }
                            }
                            for (const auto &item : armory) {
                                if (item.kind == 3) {
                                    starter.emplace_back(std::string(reinterpret_cast<const char *>(item.guid), 16), -1);
                                }
                            }
                            givenTo = agent;
                            Core::Trace("native: starting loadout: %zu entries (%zu weapons)", starter.size(),
                                static_cast<size_t>(std::count_if(starter.begin(), starter.end(), [](const auto &entry) { return entry.second > 0; })));
                            std::lock_guard lock(gLookMutex);
                            gToGive.insert(gToGive.end(), starter.begin(), starter.end());
                        }
                    }
                noLoadoutYet:;
                }
                std::vector<std::pair<std::string, int>> give;
                {
                    std::lock_guard lock(gLookMutex);
                    give.swap(gToGive);
                }
                if (!give.empty()) {
                    // Ammo (count -1 marks the request): reserves raised, weapons refilled.
                    std::vector<std::string> ammo;
                    std::vector<std::pair<std::string, int>> items;
                    for (auto &[guid, count] : give) {
                        if (count < 0) {
                            ammo.push_back(guid);
                        }
                        else {
                            items.emplace_back(guid, count);
                        }
                    }
                    if (!items.empty()) {
                        Core::Trace("native: items given to us: %s", GiveItems(agent, items).c_str());
                    }
                    if (!ammo.empty()) {
                        Core::Trace("native: ammo: %s", RefillAmmo(agent, ammo, 300).c_str());
                    }
                }
                if (wear && !(mine == gMyLookWorn)) {
                    gMyLookWorn = mine;
                    Core::Trace("native: our look: %s", ApplyLook(agent, mine, false, false).c_str());
                }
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

        // Characters that died, once their player lives again: parked for good, and the player
        // gets a new one (a dead character's body does not come back on the client).
        for (auto &clone : gClones) {
            if (!clone.playerId || clone.spent || !HasDied(clone.agent)) {
                continue;
            }
            float health = -1.0f;
            {
                std::lock_guard lock(gLookMutex);
                if (const auto found = gRemoteHealth.find(clone.playerId); found != gRemoteHealth.end()) {
                    health = found->second;
                }
            }
            if (!clone.diedAt) {
                clone.diedAt = now;
            }
            if (health <= 0.0f && health > -0.5f) {
                clone.playerDied = true;
            }
            // Its player died and lives again, or it died here alone and its player is still alive
            // 8 s on: its body has had time to fall.
            if (health > 0.0f && (clone.playerDied || now - clone.diedAt > 8000)) {
                Core::Trace("native: player %llu lives again: character %llu retired, a new one follows", static_cast<unsigned long long>(clone.playerId), static_cast<unsigned long long>(clone.index));
                clone.spent    = true;
                clone.playerId = 0;
                Teleport(clone.agent, kParking, 0.0f);
                std::lock_guard lock(gMutex);
                gPlayerOfIndex.erase(clone.index);
            }
        }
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
                    return clone.playerId == 0 && !clone.spent;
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
            // (A character made mid-game gets its look 3 s on: the second character froze the game
            // half a second after it was made, 2026-11-18.)
            const ULONGLONG lookDelay = it->index > 1 ? 3000 : 500;
            if (now - it->shownAt >= lookDelay && now - it->lookAt >= 500) {
                Look_t wanted;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gRemoteLooks.find(pose.playerId); found != gRemoteLooks.end()) {
                        wanted = found->second;
                    }
                }
                if (wanted.known && !(wanted == it->look)) {
                    it->look   = wanted;
                    it->lookAt = now;
                    Core::Trace("native: character %llu: giving player %llu's look...", static_cast<unsigned long long>(it->index), static_cast<unsigned long long>(pose.playerId));
                    Core::Trace("native: character %llu given player %llu's look (%s): %s", static_cast<unsigned long long>(it->index), static_cast<unsigned long long>(pose.playerId), wanted.isMale ? "male" : "female",
                        ApplyLook(it->agent, wanted, std::find(gOwnData.begin(), gOwnData.end(), it->agent) == gOwnData.end(), true).c_str());
                    // (RefreshWeapon: off. Putting its weapon away and giving it again around a change
                    // of clothes was followed by a crash, 2026-11-17.)
                }
            }
            // The server's copy follows too (5 times a second), so the game knows where it is (not
            // while it rides: its mount is moved instead).
            // Nor while dead here: moving its body restarted its ragdoll again and again.
            if (now - it->placedAt >= 200 && !IsDeadHere(pose.playerId)) {
                it->placedAt = now;
                Teleport(it->agent, pose.position, pose.heading);
            }
        }
        // Mounts of the remote players who ride.
        std::vector<RiderInfo> riders;
        {
            std::lock_guard lock(gLookMutex);
            for (const auto &clone : gClones) {
                if (const auto it = gRemoteMounts.find(clone.playerId); clone.playerId && it != gRemoteMounts.end()) {
                    riders.push_back({clone.playerId, clone.agent, it->second});
                }
            }
        }
        ProcessMounts(riders);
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

    bool GetLocalLook(Shared::Entities::PlayerLook &look) {
        std::lock_guard lock(gLookMutex);
        look = gLocalBody;
        return look.known != 0;
    }

    void SetNativeHealths(std::vector<std::pair<uint64_t, float>> healths) {
        std::lock_guard lock(gLookMutex);
        gRemoteHealth.clear();
        for (auto &[id, health] : healths) {
            gRemoteHealth[id] = health;
        }
    }

    void DressRemoteReplicas() {
        // Characters with data of their own wear their items on the game's server (ApplyLook), which
        // replicates them; dressing replicas from outside crashed.
        if (gOwnCharacters) {
            return;
        }
        static ULONGLONG last = 0;
        const ULONGLONG now   = GetTickCount64();
        if (now - last < 250) {
            return;
        }
        last = now;
        std::vector<std::pair<uint64_t, uintptr_t>> replicas;
        std::vector<Shared::Entities::PlayerLook> looks;
        {
            std::lock_guard lock(gLookMutex);
            for (const auto &[playerId, replica] : gReplicaOfPlayer) {
                if (const auto it = gRemoteLooks.find(playerId); it != gRemoteLooks.end()) {
                    replicas.emplace_back(playerId, replica);
                    looks.push_back(it->second);
                }
            }
        }
        for (size_t i = 0; i < replicas.size(); ++i) {
            DressReplica(replicas[i].second, replicas[i].first, looks[i]);
        }
    }

    void SetNativeMounts(std::vector<std::pair<uint64_t, Shared::Entities::PlayerMount>> mounts) {
        std::lock_guard lock(gLookMutex);
        gRemoteMounts.clear();
        for (auto &[id, mount] : mounts) {
            gRemoteMounts[id] = mount;
        }
    }

    void SetServerLoadout(std::vector<std::string> items) {
        {
            std::lock_guard lock(gLookMutex);
            gServerLoadout = std::move(items);
        }
        gServerLoadoutKnown = true;
    }

    bool IsLocalInWorld() {
        return gLocalInWorld.load();
    }

    void GiveToMe(const std::vector<std::pair<std::string, int>> &items) {
        std::lock_guard lock(gLookMutex);
        gToGive.insert(gToGive.end(), items.begin(), items.end());
    }

    bool GetLocalWeapon(Shared::Entities::PlayerWeapon &weapon) {
        std::lock_guard lock(gLookMutex);
        weapon = gLocalWeapon;
        return true;
    }

    void SetNativeWeapons(std::vector<std::pair<uint64_t, Shared::Entities::PlayerWeapon>> weapons) {
        std::lock_guard lock(gLookMutex);
        gRemoteWeapons.clear();
        for (auto &[id, weapon] : weapons) {
            gRemoteWeapons[id] = weapon;
        }
    }

    void SetMyLook(const Shared::Entities::PlayerLook &look) {
        std::lock_guard lock(gLookMutex);
        gMyLook    = look;
        gMyLookNew = true;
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
