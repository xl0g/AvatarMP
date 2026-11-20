#include <utils/safe_win32.h>

#include "player_clone.h"

#include "patterns.h"
#include "appearance.h"
#include "weapons.h"
#include "mounts.h"
#include "toggles.h"
#include "pvp.h"
#include "server_world.h"
#include "guest_movement.h"
#include "guest_requests.h"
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
        using Field_t                        = uintptr_t(__fastcall *)(uintptr_t, uint16_t);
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
        constexpr float kAwayHeight  = 200.0f; // above, so it never lands, while re-dressed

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
                const uintptr_t field  = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA");
                gField         = field == gBase + 0x1075CC0 ? reinterpret_cast<Field_t>(field) : nullptr;
                const uintptr_t account = FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 20 44 88 44 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 0F");
                gAccountCopy            = account == gBase + 0x10CD370 ? reinterpret_cast<AccountCopy_t>(account) : nullptr;
                Core::Trace("native: character copy %p, account copy %p, field %p", reinterpret_cast<void *>(gAddCharacterCopy), reinterpret_cast<void *>(gAccountCopy), reinterpret_cast<void *>(gField));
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

        // Where a character waits while re-dressed: past this client's relevance radius
        // (*(int*)(own agent+0x8A8), docs/re/remote_gear_v2.md 1.1), sideways and up. 600 m
        // straight up was still in view (2026-11-19).
        std::atomic<float> gAwayDistance {1500.0f};

        void AwayFrom(const float *position, float *out) {
            out[0] = position[0] + gAwayDistance.load();
            out[1] = position[1] + kAwayHeight;
            out[2] = position[2];
        }

        void ReadViewRadius(uintptr_t worldOwner) {
            static bool traced = false;
            uintptr_t manager = 0, real = 0, own = 0;
            int radius = 0;
            if (ReadPointer(worldOwner + kOwnerClientManager, &manager) && manager && ReadPointer(manager + kManagerClient, &real) && real && ReadPointer(real + 0xA0, &own) && own && ReadInt(own + 0x8A8, &radius)) {
                if (radius > 0 && radius < 20000) {
                    gAwayDistance = static_cast<float>(radius) * 1.5f + 100.0f;
                }
                if (!traced) {
                    traced = true;
                    Core::Trace("native: relevance radius %d: re-dressed characters wait %.0f m away", radius, gAwayDistance.load());
                }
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

        // A brand-new character, the same on every client (docs/re/neutral_character.md R1): the game's
        // own AddNewCharacter on the clone's own login data, given a gpid of its own and the gender of
        // its player, nothing copied from our save (a copy took the observer's progression: one
        // client's character crashed where another's did not, 2026-11-20).
        using AddNewCharacter_t = int(__fastcall *)(uintptr_t);
        using SelectCurrent_t   = void(__fastcall *)(uintptr_t);
        constexpr bool kNeutralCharacters = true;

        bool NewCharacter(uintptr_t connection, uintptr_t realLogin, uintptr_t ownLogin, uint64_t index, bool isMale) {
            __try {
                const auto addNew = reinterpret_cast<AddNewCharacter_t>(gBase + 0x103B4A0);
                const auto select = reinterpret_cast<SelectCurrent_t>(gBase + 0x108C5A0);
                *reinterpret_cast<int *>(connection) = 0xC; // persistence parked
                const int idx = addNew(ownLogin);
                const uintptr_t list = FieldOf(ownLogin + 0x3D8);
                const uintptr_t data = list ? *reinterpret_cast<const uintptr_t *>(list) : 0;
                if (idx < 0 || !data) {
                    Core::Trace("native: new character FAILED (index %d)", idx);
                    return false;
                }
                const uintptr_t created = data + static_cast<uintptr_t>(idx) * 0x438;
                const uintptr_t profile = FieldOf(created + 0x430);
                const uint64_t gpid[2]  = {kGuidTag ^ 0x1ULL, index};
                std::memcpy(reinterpret_cast<void *>(FieldOf(profile + 0x38)), gpid, 16);
                *reinterpret_cast<uint8_t *>(FieldOf(profile + 0x5C)) = isMale ? 1 : 0; // myIsMale
                *reinterpret_cast<uint8_t *>(FieldOf(profile + 0x58)) = 1;              // myIsCustomized
                *reinterpret_cast<uint8_t *>(FieldOf(profile + 0x54)) = 0;              // myIsNewCharacter: the existing branch
                auto *resources = reinterpret_cast<float *>(FieldOf(FieldOf(created + 0x3B0) + 0x50));
                for (int i = 0; i < 9; ++i) {
                    resources[i] = 1.0f; // full health and the rest
                }
                std::memcpy(reinterpret_cast<void *>(ownLogin + 0x3F8), gpid, 16);
                *reinterpret_cast<uintptr_t *>(ownLogin + 0x408) = *reinterpret_cast<const uintptr_t *>(realLogin + 0x408);
                *reinterpret_cast<uintptr_t *>(ownLogin + 0x410) = *reinterpret_cast<const uintptr_t *>(realLogin + 0x410);
                select(ownLogin);
                const uintptr_t current = *reinterpret_cast<const uintptr_t *>(ownLogin + 0x3E0);
                if (current != created) {
                    Core::Trace("native: new character not selected (%p, made %p): NOT used", reinterpret_cast<void *>(current), reinterpret_cast<void *>(created));
                    return false;
                }
                Core::Trace("native: new character %p made (%s), nothing copied from our save", reinterpret_cast<void *>(created), isMale ? "male" : "female");
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Core::Trace("native: new character CRASHED (caught)");
                return false;
            }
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
        bool LinkToReal(uintptr_t client, uintptr_t real, bool *shared, uint64_t index, bool isMale) {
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
                if (kNeutralCharacters && gField && ownLogin && ownLogin != realLogin) {
                    *shared = !NewCharacter(connection, realLogin, ownLogin, index, isMale);
                }
                if (*shared && gOwnCharacters && gAddCharacterCopy && gAccountCopy && gField && ownLogin && realChar && ownLogin != realLogin) {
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

        // Its inventory's notifications (0x140C06100): off, so it never mirrors into character data.
        using SetNotifications_t             = void(__fastcall *)(uintptr_t, uint8_t);
        SetNotifications_t gSetNotifications = nullptr;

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

        bool LiftGearSlotLimit(uintptr_t agent, int *capacity) {
            __try {
                const uintptr_t inv   = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                const uintptr_t pouch = inv ? *reinterpret_cast<const uintptr_t *>(inv + 0x28 + 13 * 8) : 0;
                if (!pouch) {
                    return false;
                }
                *reinterpret_cast<uint8_t *>(pouch + 0x48) = 1;
                // (Neither through the pouch's refresh, vt+0x08, nor by raising its capacity +0x40 to
                // 100: every gear piece was then refused, 2026-11-20.)
                *capacity = *reinterpret_cast<const int *>(pouch + 0x40);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Makes one player agent; 0 if it failed. Sets broken when the game may be left with a
        // half-made one (no more tries then).
        uintptr_t MakeAgent(uintptr_t worldOwner, uint64_t index, const float *position, float heading, const Shared::Entities::PlayerLook *look, bool *broken, uintptr_t *clientOut, uintptr_t *worldOut) {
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
            if (!built || !client || !LinkToReal(client, real, &shared, index, look && look->known ? look->isMale != 0 : true) || !RegisterConnection(rogueServer, client)) {
                Core::Trace("native: client %p: building or linking it FAILED", reinterpret_cast<void *>(client));
                *broken = true;
                return 0;
            }
            if (!gSetNotifications) {
                const auto notif  = FindPattern("4C 8D 49 28 88 91 21 02 00 00 4C 8D");
                gSetNotifications = notif == gBase + 0xC06100 ? reinterpret_cast<SetNotifications_t>(notif) : nullptr;
            }
            const bool created      = CallClientFn(gFn.createAgent, client);
            uintptr_t agent         = 0;
            ReadPointer(client + kClientAgent, &agent);
            const bool initialised = created && agent && CallClientFn(gFn.initAgent, client);
            const bool quiet = agent && QuietInventory(agent);
            Core::Trace("native: character %llu: inventory notifications off: %s", static_cast<unsigned long long>(index), quiet ? "yes" : "NO");
            // Its gear pouch without the one-piece-per-slot limit (the game's own flag for it,
            // docs/re/neutral_character.md 2): a new piece goes in before the worn one comes off.
            int gearCapacity = -1;
            const bool lifted = agent && LiftGearSlotLimit(agent, &gearCapacity);
            Core::Trace("native: character %llu: gear slot limit lifted: %s (gear pouch capacity %d)", static_cast<unsigned long long>(index), lifted ? "yes" : "NO", gearCapacity);
            if (!initialised) {
                Core::Trace("native: creating agent %p CRASHED (caught)", reinterpret_cast<void *>(agent));
                *broken = true;
                return 0;
            }
            // Dressed before it enters the world, as the game's own loadout is: what observers'
            // replicas wear comes from the snapshot taken when it enters their view, once; items
            // made later never reach them, and made on a character already shown, crashed them
            // (docs/re/remote_gear_v2.md, 2026-11-19).
            if (look && look->known) {
                Core::Trace("native: character %llu dressed before entering the world: %s", static_cast<unsigned long long>(index), ApplyLook(agent, *look, shared, true, !shared).c_str());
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
            *clientOut = client;
            *worldOut  = world;
            Core::Trace("native: character %llu made: client %p, agent %p, world %p, character data %s", static_cast<unsigned long long>(index), reinterpret_cast<void *>(client), reinterpret_cast<void *>(agent),
                reinterpret_cast<void *>(world), shared ? "SHARED with the real player" : "its own copy");
            return agent;
        }

        // --- Respawn (docs/re/respawn.md): the game's own, on the same character ---
        // RespawnAt(agent, pos, heading, &style) 0x140D68360 starts the player's teleport controller
        // (tp = *(agent+0x6A8)); its state +0xC8 waits at 5 for a client acknowledgement (+0xD4) our
        // characters never send, and at 6 for +0xD0 to clear: both given here, each tick.
        using RespawnAt_t        = bool(__fastcall *)(uintptr_t, const float *, float, const int *);
        uintptr_t gLocalForRespawn = 0; // our own agent: its respawn (teleports, revives) is fine
        RespawnAt_t gRespawnAt   = nullptr;
        bool gRespawnResolved    = false;

        bool StartRespawn(uintptr_t agent, const float *position, float heading) {
            if (!gRespawnResolved) {
                gRespawnResolved = true;
                const auto found = FindPattern("4C 8B DC 49 89 5B 08 49 89 73 10 57 48 81 EC 80 00 00 00 F3");
                gRespawnAt       = found == gBase + 0xD68360 ? reinterpret_cast<RespawnAt_t>(found) : nullptr;
                Core::Trace("native: RespawnAt %p (expected %p)", reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + 0xD68360));
            }
            // (The game's respawn crashed for a character of ours, 0x140E05983: it notifies a client we
            // do not have. A character that died here is replaced by a new one instead.)
            constexpr bool kGameRespawn = false;
            if (!gRespawnAt || (!kGameRespawn && agent != gLocalForRespawn)) {
                return false;
            }
            __try {
                const int style = 0;
                return gRespawnAt(agent, position, heading, &style);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Returns the controller's state (-1 unreadable).
        int PokeRespawn(uintptr_t agent) {
            __try {
                const uintptr_t tp = *reinterpret_cast<const uintptr_t *>(agent + 0x6A8);
                if (!tp) {
                    return -1;
                }
                const int state = *reinterpret_cast<const int *>(tp + 0xC8);
                if (state == 5) {
                    *reinterpret_cast<uint8_t *>(tp + 0xD4) = 1;
                }
                if (state == 6 && *reinterpret_cast<const int *>(tp + 0xD0) == 6) {
                    *reinterpret_cast<int *>(tp + 0xD0) = 0;
                }
                return state;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        // --- Actions on our own character from the server (/tp, /heal, /revive) ---
        struct LocalAction {
            int kind;
            float position[3];
            float heading;
        };
        std::mutex gActionMutex;
        std::vector<LocalAction> gActions;
        bool gHasSpawn = false; // the server's spawn point (GameRules), under gActionMutex
        float gSpawn[4] {};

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
        std::unordered_map<uint64_t, ULONGLONG> gReplicaSeenAt;   // under gLookMutex: last frame drawn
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
            Look_t pending;           // the player's look as last seen, applied once it holds
            ULONGLONG pendingSince = 0;
            uintptr_t hiddenReplica = 0; // parked: its replica, hidden where it stands
            // Re-dressed out of sight: sent away until observers' replicas are gone, dressed, brought
            // back (a new snapshot of what it wears; docs/re/remote_gear_v2.md 3.2).
            ULONGLONG awaySince = 0;
            Look_t awayLook;
            uintptr_t client = 0; // its fake game client
            uintptr_t world  = 0; // the world it was added to
            ULONGLONG checkAt = 0; // compare what it wears here and on our client's replica then
            bool spent       = false; // died: parked for good (its body is gone on the client)
            bool playerDied  = false; // its player was reported dead since it died
            ULONGLONG diedAt = 0;
            ULONGLONG respawnAt = 0; // the game's respawn running since (docs/re/respawn.md)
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

        // Each step done to a replica, traced the first time: the last line before a crash names it.
        void FirstStep(uintptr_t agent, int step, const char *name) {
            static std::mutex mutex;
            static std::unordered_map<uintptr_t, uint32_t> done;
            std::lock_guard lock(mutex);
            auto &bits = done[agent];
            if (!(bits & (1u << step))) {
                bits |= 1u << step;
                Core::Trace("native: replica %p: first %s", reinterpret_cast<void *>(agent), name);
            }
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
                gReplicaSeenAt[playerId]   = GetTickCount64();
            }
            SetClientCharacter(playerId, agent);
            RemotePlayerPose pose;
            // While riding, the game attaches the character to its mount's saddle: not placed here.
            // (Moved the co-op way, the replica still is not moved by the game: our characters' block
            // writer does not run, docs/design/remote_players.md. Placed here until it does.)
            if (!IsRiding(playerId) && !IsDeadHere(playerId) && PoseOf(playerId, pose)) {
                // A remote player's pose comes from its owner's game; ours have none, so their
                // replicas are put on the player's pose here, every frame.
                PlaceEntity(agent, pose.position, pose.heading);
            }
            // A new replica settles for 2 s before its weapon, shots and animation are applied: a
            // character made for a respawn crashed 70 ms after it was given them (2026-11-18).
            {
                std::lock_guard lock(gLookMutex);
                static std::unordered_map<uintptr_t, ULONGLONG> firstSeen;
                auto &at = firstSeen[agent];
                if (!at) {
                    at = GetTickCount64();
                }
                if (GetTickCount64() - at < 2000) {
                    return;
                }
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
                    FirstStep(agent, 0, "weapon");
                    ShowWeapon(agent, playerId, weapon);
                }
                FirstStep(agent, 1, "shots");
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
            FirstStep(agent, 2, "animation values");
            CopyBlock(vars, remote.block, remote.known, false);
            FirstStep(agent, 3, "stance");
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

        uintptr_t __fastcall AnimUpdate(uintptr_t self, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            uintptr_t agent = 0;
            int kind        = 0;
            {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                kind = PlayerKind(self, &agent);
            if (kind == 1 && gAnyPose.load(std::memory_order_relaxed)) {
                ShowReplica(self, agent);
            }
            // (Collision between players: the game keeps them apart by itself.)
            if (kind == 0 && AnyRemoteMount()) {
                ShowRemoteMount(self, agent);
            }
            }
            const uintptr_t result = AnimUpdate_original(self, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (kind == 2) {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                ReadLocal(self, agent);
                CaptureLocalMovement(agent, GetLocalMount().mounted != 0);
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
        return status == MH_OK;
    }

    void SetNativePlayers(const RemotePlayerPose *poses, size_t count) {
        std::lock_guard lock(gMutex);
        gPoses.assign(poses, poses + count);
        gAnyPose = count > 0;
    }

    namespace {
        using Drain_t = bool(__fastcall *)(uintptr_t, void **);
        Drain_t gDrain        = nullptr;
        bool gDrainResolved   = false;

        bool DrainOne(uintptr_t client) {
            __try {
                if (*reinterpret_cast<const uint8_t *>(client + 0x610)) {
                    return false; // closing: the game would not drain it either
                }
                void *head = nullptr;
                gDrain(client, &head);
                if (head && _InterlockedDecrement(reinterpret_cast<volatile long *>(static_cast<char *>(head) + 8)) == 0) {
                    (*reinterpret_cast<void(__fastcall **)(void *, int)>(*reinterpret_cast<void **>(head)))(head, 1);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void DrainFakeClients() {
            if (!gDrainResolved) {
                gDrainResolved   = true;
                const auto found = FindPattern("41 55 41 57 B8 D8 45 00");
                gDrain           = found == gBase + 0x9D2250 ? reinterpret_cast<Drain_t>(found) : nullptr;
                Core::Trace("native: fake client drain %p (expected %p)", reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + 0x9D2250));
            }
            if (!gDrain) {
                return;
            }
            for (const auto &clone : gClones) {
                if (clone.client && !DrainOne(clone.client)) {
                    static int traces = 0;
                    if (traces++ < 4) {
                        Core::Trace("native: character %llu: its client not drained (closing or CRASHED, caught)", static_cast<unsigned long long>(clone.index));
                    }
                }
            }
        }

        // Our client's sets of agents it has a replica of (docs/re/fake_client_v2.md R2).
        using QueueLeft_t  = void(__fastcall *)(uintptr_t, void *);
        using KnownSet_t   = uintptr_t(__fastcall *)(uintptr_t, const uint32_t *);
        using SetRemove_t  = bool(__fastcall *)(uintptr_t, const void *);
        QueueLeft_t gQueueLeft = nullptr;
        KnownSet_t gKnownSet   = nullptr;
        SetRemove_t gSetRemove = nullptr;
        bool gSetsResolved     = false;

        uintptr_t CallTarget(uintptr_t site) {
            if (*reinterpret_cast<const uint8_t *>(site) != 0xE8) {
                return 0;
            }
            return site + 5 + *reinterpret_cast<const int32_t *>(site + 1);
        }

        bool ResolveSets() {
            if (!gSetsResolved) {
                gSetsResolved     = true;
                const auto queue  = FindPattern("40 53 48 83 EC 40 48 89 6C 24 58 48 8D 99 00");
                gQueueLeft        = queue == gBase + 0x968630 ? reinterpret_cast<QueueLeft_t>(queue) : nullptr;
                const auto known  = CallTarget(gBase + 0x9295A0);
                gKnownSet         = known == gBase + 0x8CC8D0 ? reinterpret_cast<KnownSet_t>(known) : nullptr;
                const auto remove = CallTarget(gBase + 0x9A7046);
                gSetRemove        = remove == gBase + 0x4AD8E0 ? reinterpret_cast<SetRemove_t>(remove) : nullptr;
                Core::Trace("native: client sets: left %s, known %s, remove %s", gQueueLeft ? "ok" : "NO", gKnownSet ? "ok" : "NO", gSetRemove ? "ok" : "NO");
            }
            return gQueueLeft && gKnownSet && gSetRemove;
        }

        bool AgentGuid(uintptr_t agent, uint64_t *guid) {
            __try {
                const uintptr_t id = *reinterpret_cast<const uintptr_t *>(agent + 0x28);
                guid[0]            = *reinterpret_cast<const uint64_t *>(id + 0x18);
                guid[1]            = *reinterpret_cast<const uint64_t *>(id + 0x20);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t RealClient(uintptr_t worldOwner) {
            uintptr_t manager = 0, real = 0;
            ReadPointer(worldOwner + kOwnerClientManager, &manager);
            if (manager) {
                ReadPointer(manager + kManagerClient, &real);
            }
            return real;
        }

        bool QueueLeft(uintptr_t worldOwner, uintptr_t agent) {
            const uintptr_t real = RealClient(worldOwner);
            uint64_t guid[2] {};
            if (!ResolveSets() || !real || !AgentGuid(agent, guid)) {
                return false;
            }
            __try {
                struct {
                    void *data;
                    uint32_t count, capacity;
                } list {guid, 1, 1};
                gQueueLeft(real, &list);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ForgetKnown(uintptr_t worldOwner, uintptr_t world, uintptr_t agent) {
            const uintptr_t real = RealClient(worldOwner);
            uint64_t guid[2] {};
            if (!ResolveSets() || !real || !world || !AgentGuid(agent, guid)) {
                return false;
            }
            __try {
                const uintptr_t own = *reinterpret_cast<const uintptr_t *>(real + 0xA0);
                if (!own) {
                    return false;
                }
                // The known set of the client's current phase (it would add one for an unknown phase).
                const int phase = *reinterpret_cast<const int *>(own + 0xF0);
                const uint32_t *phasePtr = reinterpret_cast<const uint32_t *>(world + 0xD8);
                if (*reinterpret_cast<const int *>(phasePtr) != phase) {
                    const uintptr_t inner = *reinterpret_cast<const uintptr_t *>(world);
                    phasePtr              = inner ? reinterpret_cast<const uint32_t *>(inner + 0xD8) : nullptr;
                    if (!phasePtr || *reinterpret_cast<const int *>(phasePtr) != phase) {
                        return false;
                    }
                }
                const uintptr_t set = gKnownSet(own + 0x868, phasePtr);
                return set && gSetRemove(set, guid);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Player agents are in the "everywhere" cell of every client's view (agent+0xAB8, set for kind
        // 2 at construction; docs/re/fake_client_v2.md 2): cleared, the agent is seen by distance as
        // NPCs are.
        void SetSeenEverywhere(uintptr_t agent, bool everywhere) {
            __try {
                *reinterpret_cast<uint8_t *>(agent + 0xAB8) = everywhere ? 1 : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        // True when two looks differ in outfit pieces only (same body, same other items).
        bool OnlyOutfitChanged(const Look_t &before, const Look_t &after) {
            if (!before.known || before.isMale != after.isMale || std::memcmp(before.facial, after.facial, sizeof(before.facial)) != 0) {
                return false;
            }
            const auto catalog = GetCatalog();
            // (Gear pieces count as clothes: changed with the equip request.)
            auto others = [&](const Look_t &look) {
                std::vector<std::string> list;
                for (uint8_t i = 0; i < look.itemCount && i < Look_t::kMaxItems; ++i) {
                    bool outfit = false;
                    for (const auto &item : catalog) {
                        if (std::memcmp(item.guid, look.items[i], 16) == 0) {
                            outfit = item.overrideKey >= 0 || item.gearBase;
                            break;
                        }
                    }
                    if (!outfit) {
                        list.emplace_back(reinterpret_cast<const char *>(look.items[i]), 16);
                    }
                }
                std::sort(list.begin(), list.end());
                return list;
            };
            return others(before) == others(after);
        }
    } // namespace

    void ProcessNativePlayers(uintptr_t worldOwner) {
        // Packets for our characters' own (fake) clients: the world tick queues each client's view
        // there every tick, and only the real client is flushed (docs/re/fake_client_v2.md 1): ours
        // are drained here, the game's own way, and released. Traced every 10 s.
        DrainFakeClients();
        {
            static ULONGLONG lastPackets = 0;
            const ULONGLONG tick         = GetTickCount64();
            if (tick - lastPackets >= 10000 && !gClones.empty()) {
                lastPackets = tick;
                for (const auto &clone : gClones) {
                    int count = -1;
                    if (clone.client && ReadInt(clone.client + 0x670, &count)) {
                        Core::Trace("native: character %llu: %d packets waiting on its client", static_cast<unsigned long long>(clone.index), count);
                    }
                }
            }
        }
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
                {
                    std::vector<LocalAction> actions;
                    {
                        std::lock_guard lock(gActionMutex);
                        actions.swap(gActions);
                    }
                    gLocalForRespawn = agent;
                    for (const auto &action : actions) {
                        // A teleport (and a revive) goes through the game's own player teleport: our
                        // real client acknowledges it as for any respawn.
                        if (action.kind == 1 || (action.kind == 3 && IsDeadAgent(agent))) {
                            Core::Trace("native: %s to %.1f %.1f %.1f: %s", action.kind == 1 ? "teleported" : "revived", action.position[0], action.position[1], action.position[2],
                                StartRespawn(agent, action.position, action.heading) ? "started" : "FAILED");
                        }
                        else {
                            Core::Trace("native: healed: %s", HealFully(agent) ? "yes" : "FAILED");
                        }
                    }
                }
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
                            // None from the server (or an empty list): this default.
                            if (loadout.empty()) {
                                loadout = {"weapon_item_longbow_v1", "weapon_item_assaultrifle_v1", "weapon_item_shotgun_v1", "weapon_item_precisionrifle_v1", "weapon_item_heavybow_base", "weapon_item_shortbow_base"};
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
                // The server's spawn point, once per world entry: put there through the game's own
                // player teleport (a story position such as the prologue does not hold the player).
                {
                    static uintptr_t spawnedFor = 0;
                    static ULONGLONG spawnSeen  = 0;
                    static uintptr_t spawnAgent = 0;
                    if (agent != spawnAgent) {
                        spawnAgent = agent;
                        spawnSeen  = GetTickCount64();
                    }
                    float spawn[4] {};
                    bool hasSpawn = false;
                    {
                        std::lock_guard lock(gActionMutex);
                        hasSpawn = gHasSpawn;
                        std::memcpy(spawn, gSpawn, sizeof(spawn));
                    }
                    if (hasSpawn && agent != spawnedFor && GetTickCount64() - spawnSeen > 4000) {
                        spawnedFor = agent;
                        Core::Trace("native: put at the server's spawn point %.1f %.1f %.1f", spawn[0], spawn[1], spawn[2]);
                        std::lock_guard lock(gActionMutex);
                        gActions.push_back({1, {spawn[0], spawn[1], spawn[2]}, spawn[3]});
                    }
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
            // 8 s on: its body has had time to fall. Brought back by the game's own respawn, where
            // its player is (a new character per respawn corrupted the game's memory by the second).
            if (health > 0.0f && (clone.playerDied || now - clone.diedAt > 8000) && !clone.respawnAt) {
                RemotePlayerPose pose {};
                for (const auto &candidate : poses) {
                    if (candidate.playerId == clone.playerId) {
                        pose = candidate;
                    }
                }
                const bool started = StartRespawn(clone.agent, pose.position, pose.heading);
                Core::Trace("native: player %llu lives again: character %llu respawned by the game: %s", static_cast<unsigned long long>(clone.playerId), static_cast<unsigned long long>(clone.index), started ? "started" : "FAILED");
                if (started) {
                    clone.respawnAt = now;
                }
                else {
                    // Without it: retired, and a new one made (the old way).
                    clone.spent    = true;
                    clone.playerId = 0;
                    std::lock_guard lock(gMutex);
                    gPlayerOfIndex.erase(clone.index);
                }
            }
        }
        // Respawns running: the acknowledgements our characters cannot send, until it is done.
        for (auto &clone : gClones) {
            if (!clone.respawnAt) {
                continue;
            }
            const int state = PokeRespawn(clone.agent);
            float health    = 0.0f;
            const bool done = (state == 0 || state == -1) && now - clone.respawnAt > 300;
            if (done || now - clone.respawnAt > 8000) {
                Core::Trace("native: character %llu respawn %s (state %d)", static_cast<unsigned long long>(clone.index), done ? "done" : "TIMED OUT", state);
                (void)health;
                clone.respawnAt  = 0;
                clone.diedAt     = 0;
                clone.playerDied = false;
                ForgetDeath(clone.agent);
            }
        }
        // Characters whose player left are parked, for the next one.
        for (auto &clone : gClones) {
            if (clone.playerId && std::none_of(poses.begin(), poses.end(), [&](const RemotePlayerPose &pose) {
                    return pose.playerId == clone.playerId;
                })) {
                // Left where it stands, its replica hidden: sent 2 km down (out of the world, and of
                // this client's streaming), the game crashed half a second later in its allocator
                // (afop.exe+3311F68, 2026-11-19, both PCs).
                uintptr_t replica = 0;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gReplicaOfPlayer.find(clone.playerId); found != gReplicaOfPlayer.end()) {
                        replica = found->second;
                        gReplicaOfPlayer.erase(found);
                    }
                }
                const bool hidden = SetReplicaHidden(replica, true);
                if (hidden) {
                    clone.hiddenReplica = replica;
                }
                else {
                    Teleport(clone.agent, kParking, 0.0f); // the old way, when it cannot be hidden
                }
                ForgetRemoteMovement(clone.playerId);
                Core::Trace("native: player %llu gone, character %llu parked (%s)", static_cast<unsigned long long>(clone.playerId), static_cast<unsigned long long>(clone.index), hidden ? "hidden in place" : "sent away");
                clone.playerId = 0;
                std::lock_guard lock(gMutex);
                gPlayerOfIndex.erase(clone.index);
            }
        }

        bool lookStageThisTick = false; // one character's look per tick
        for (const auto &pose : poses) {
            auto it = std::find_if(gClones.begin(), gClones.end(), [&](const Clone &clone) {
                return clone.playerId == pose.playerId;
            });
            if (it == gClones.end()) {
                // A parked character keeps the items its replicas were given (they cannot change
                // once shown): never reused for another player, a new one is dressed for them.
                it = gClones.end();
                Look_t dressing;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gRemoteLooks.find(pose.playerId); found != gRemoteLooks.end()) {
                        dressing = found->second;
                    }
                }
                {
                    // Its player's look is waited for, up to 3 s.
                    static std::unordered_map<uint64_t, ULONGLONG> waitingSince;
                    auto &since = waitingSince[pose.playerId];
                    if (!since) {
                        since = now;
                    }
                    if (!dressing.known && now - since < 3000) {
                        continue;
                    }
                }
                if (it == gClones.end()) {
                    // A new character: at most one try a second, none once one has gone wrong.
                    if (gBroken || gClones.size() >= kMaxClones || now - gLastAttempt < 1000 || !Resolve()) {
                        continue;
                    }
                    gLastAttempt     = now;
                    const auto index = static_cast<uint64_t>(gClones.size() + 1);
                    uintptr_t client = 0, world = 0;
                    const uintptr_t agent = MakeAgent(worldOwner, index, pose.position, pose.heading, &dressing, &gBroken, &client, &world);
                    if (!agent) {
                        continue;
                    }
                    gClones.push_back({index, agent, 0, 0});
                    gClones.back().client = client;
                    gClones.back().world  = world;
                    it = gClones.end() - 1;
                }
                const Look_t dressedWith = dressing;
                if (it->hiddenReplica) {
                    SetReplicaHidden(it->hiddenReplica, false);
                    it->hiddenReplica = 0;
                }
                it->playerId = pose.playerId;
                it->pending  = {};
                it->pendingSince = 0;
                it->placedAt = 0;
                it->shownAt  = now;
                it->look     = dressedWith; // given before it entered the world (or nothing yet)
                Core::Trace("native: player %llu shown by character %llu", static_cast<unsigned long long>(pose.playerId), static_cast<unsigned long long>(it->index));
                std::lock_guard lock(gMutex);
                gPlayerOfIndex[it->index] = pose.playerId;
            }
            // Its player's look: given before it entered the world (MakeAgent); a later change makes
            // it leave this client's view, get dressed while no replica of it exists, and come back.
            // (Items made, or a body rebuilt, on a character shown crashed or froze observers, and
            // replicas never take items given after they were made; 2026-11-19.)
            if (it->awaySince) {
                ULONGLONG seenAt = 0;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gReplicaSeenAt.find(pose.playerId); found != gReplicaSeenAt.end()) {
                        seenAt = found->second;
                    }
                }
                // Our client's replica gone (no frame drawn for it lately): dressed with no replica
                // around, then "unknown" to our client again, so the next pass sends a new one.
                const bool gone    = now - it->awaySince >= 300 && now - seenAt >= 500;
                const bool timeout = now - it->awaySince >= 10000;
                if (gone || timeout) {
                    if (gone) {
                        Core::Trace("native: character %llu re-dressed with no replica: %s", static_cast<unsigned long long>(it->index),
                            ApplyLook(it->agent, it->awayLook, std::find(gOwnData.begin(), gOwnData.end(), it->agent) == gOwnData.end(), true, true).c_str());
                    }
                    else {
                        Core::Trace("native: character %llu: its replica never went, not re-dressed", static_cast<unsigned long long>(it->index));
                        it->awayLook.isMale = it->look.isMale; // not tried again
                    }
                    Core::Trace("native: character %llu: known again to our client: %s", static_cast<unsigned long long>(it->index), ForgetKnown(worldOwner, it->world, it->agent) ? "yes" : "NO");
                    it->look      = it->awayLook;
                    it->lookAt    = now;
                    it->awaySince = 0;
                }
            }
            else if (now - it->shownAt >= 3000 && now - it->lookAt >= 2000) {
                Look_t wanted;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gRemoteLooks.find(pose.playerId); found != gRemoteLooks.end()) {
                        wanted = found->second;
                    }
                }
                // Once it has held for 1.5 s (a player in the editor sends many), at most every 5 s.
                if (wanted.known && !(wanted == it->pending)) {
                    it->pending      = wanted;
                    it->pendingSince = now;
                }
                // Only outfit pieces changed: given live, as co-op does (state writes over the gear it
                // wears since it entered the world; docs/re/coop_live_gear.md).
                // (A character made before its player's look was known gets the outfit of the first
                // one this way too: its body and items stay as made.)
                // Every change now (outfit, gear, features, face; the gender stays as it was made).
                // (A new gender: below, the character leaves and comes back.)
                // (Re-creating the replica for it crashed, one change in two, 2026-11-20: off. The
                // gender now goes with the other changes, by the game's own gender request.)
                constexpr bool kRecreateForGender = false;
                const bool newGender = kRecreateForGender && it->look.known && wanted.known && wanted.isMale != it->look.isMale;
                // One character's look per server tick (about 30 a second): two characters rebuilt in the
                // same tick (a player and the bot copying them) crashed the game on the second gender
                // change (2026-11-20, other PC).
                if (wanted.known && !(wanted == it->look) && now - it->pendingSince >= 1500 && !newGender && !lookStageThisTick) {
                    lookStageThisTick = true;
                    const Look_t previous = it->look;
                    it->look   = wanted;
                    it->lookAt = now;
                    // The game's own requests when usable (and the character has its own data).
                    const bool own = std::find(gOwnData.begin(), gOwnData.end(), it->agent) != gOwnData.end();
                    // A new gender first, with the face, alone: given in the same tick as every item, the
                    // game crashed in its allocator (2026-11-20, both PCs). The rest 2 s later.
                    const bool genderFirst = own && previous.known && previous.isMale != wanted.isMale;
                    std::string report;
                    if (genderFirst) {
                        Look_t partial = previous;
                        partial.isMale = wanted.isMale;
                        std::memcpy(partial.facial, wanted.facial, sizeof(partial.facial));
                        report = RequestGender(it->agent, wanted.isMale != 0);
                        if (report == "gender requested") {
                            report += ", " + RequestFeatures(it->agent, previous, partial) + " (items next)";
                            it->look = partial;
                        }
                        else {
                            report.clear();
                        }
                    }
                    else {
                        report = own ? RequestOutfit(it->agent, wanted) : std::string();
                    }
                    if (!report.empty() && !genderFirst) {
                        report += ", " + RequestGear(it->agent, previous, wanted);
                        report += ", " + RequestFeatures(it->agent, previous, wanted);
                    }
                    if (report.empty()) {
                        report = "written: " + ApplyLook(it->agent, wanted, !own, true, false);
                    }
                    it->checkAt = now + 3000;
                    Core::Trace("native: character %llu: player %llu's outfit changed, given live: %s", static_cast<unsigned long long>(it->index), static_cast<unsigned long long>(pose.playerId), report.c_str());
                }
                // Other changes: re-streaming does not work for players (they are relevant to every
                // client at any distance, agent+0xAB8; docs/re/fake_client_v2.md 2): off until the
                // native guest requests are in (docs/re/guest_requests_looks.md).
                // A new gender rebuilds the whole body: done while no replica of it exists. The game's own
                // sets do it, as for any agent leaving and coming back into a client's view: its GUID
                // on our client's "left" list (the replica is destroyed), dressed, then taken out of the
                // "known" set (a new replica with the new snapshot); docs/re/fake_client_v2.md R2.
                // (Sent away with its seen-everywhere flag cleared, the replica stayed, 2026-11-19.)
                else if (newGender && now - it->pendingSince >= 1500 && !IsRiding(pose.playerId) && !IsDeadHere(pose.playerId)) {
                    {
                        std::lock_guard lock(gLookMutex);
                        gReplicaOfPlayer.erase(pose.playerId);
                    }
                    ForgetReplicaOf(pose.playerId);
                    const bool queued = QueueLeft(worldOwner, it->agent);
                    Core::Trace("native: character %llu: player %llu's gender changed, its replica on our client let go: %s", static_cast<unsigned long long>(it->index), static_cast<unsigned long long>(pose.playerId), queued ? "yes" : "NO");
                    if (queued) {
                        it->awayLook  = wanted;
                        it->awaySince = now;
                    }
                    else {
                        it->look.isMale = wanted.isMale; // not tried again
                    }
                }
            }
            // 3 s after a look change: what it wears on our server and what our client's replica of
            // it wears, slot by slot, in the trace (where a change got lost, without guessing).
            if (it->checkAt && now >= it->checkAt) {
                it->checkAt = 0;
                uintptr_t replica = 0;
                {
                    std::lock_guard lock(gLookMutex);
                    if (const auto found = gReplicaOfPlayer.find(pose.playerId); found != gReplicaOfPlayer.end()) {
                        replica = found->second;
                    }
                }
                uint64_t server[32][2] {}, shown[32][2] {};
                const bool serverOk = ReadWorn(it->agent, server), shownOk = replica && ReadWorn(replica, shown);
                std::string diff;
                int same = 0;
                for (int slot = 0; slot < 32; ++slot) {
                    if (server[slot][0] == shown[slot][0] && server[slot][1] == shown[slot][1]) {
                        same += server[slot][0] || server[slot][1] ? 1 : 0;
                        continue;
                    }
                    char one[96];
                    std::snprintf(one, sizeof(one), " [%02X server %016llX%016llX, shown %016llX%016llX]", slot, static_cast<unsigned long long>(server[slot][0]), static_cast<unsigned long long>(server[slot][1]),
                        static_cast<unsigned long long>(shown[slot][0]), static_cast<unsigned long long>(shown[slot][1]));
                    diff += one;
                }
                Core::Trace("native: character %llu worn check: server %s, replica %s, %d slots alike%s", static_cast<unsigned long long>(it->index), serverOk ? "read" : "UNREADABLE", shownOk ? "read" : "UNREADABLE", same,
                    diff.empty() ? ", none different" : diff.c_str());
            }
            // The server's copy follows too (5 times a second), so the game knows where it is (not
            // while it rides: its mount is moved instead).
            // Nor while dead here: moving its body restarted its ragdoll again and again.
            // Seated on its mount (native riding): placed, not teleported (a teleport leaves the riding
            // context), every tick: its riding context does not move it (it stayed where it was made).
            if (IsSeatedCharacter(it->agent)) {
                PlaceEntity(it->agent, pose.position, pose.heading);
            }
            // The co-op way: the player's own movement block to the game's receiver, every tick.
            // The character state is the game's; its entity is put there as the server's default
            // context does (it does not run for our characters: they stood still, 2026-11-20).
            else if (float placed[3]; !IsDeadHere(pose.playerId) && !RemoteMounted(pose.playerId) && DriveOnFoot(it->agent, pose.playerId, placed)) {
                it->placedAt = now;
                PlaceEntity(it->agent, placed, pose.heading);
            }
            else if (now - it->placedAt >= 200 && !IsDeadHere(pose.playerId)) {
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

    void SetServerSpawn(bool has, const float *spawn) {
        std::lock_guard lock(gActionMutex);
        gHasSpawn = has;
        std::memcpy(gSpawn, spawn, sizeof(gSpawn));
    }

    void QueueLocalAction(int kind, const float *position, float heading) {
        std::lock_guard lock(gActionMutex);
        gActions.push_back({kind, {position[0], position[1], position[2]}, heading});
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
