#include <utils/safe_win32.h>

#include "player_clone.h"
#include "human_look.h"
#include "forms.h"
#include "retarget.h"

#include "patterns.h"
#include "anim_records.h"
#include "appearance.h"
#include "weapons.h"
#include "mounts.h"
#include "toggles.h"
#include "pvp.h"
#include "customization.h"
#include "wallet.h"
#include "map_teleport.h"
#include "warpaint.h"
#include "paint_pose.h"
#include "remote_checks.h"
#include "inventory_watch.h"
#include "server_world.h"
#include "guest_movement.h"
#include "guest_requests.h"
#include "session_guard.h"

#include "core/checks.h"
#include "core/test_switches.h"
#include "core/profile.h"
#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <intrin.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <map>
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
        constexpr uint64_t kGuidTag = kCharacterGuidTag;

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
            gFn.clientCtor    = reinterpret_cast<ClientCtor_t>(expect("RServer_Client ctor", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 81 EC 60", 0x8ACE20));
            gFn.createAgent   = reinterpret_cast<ClientFn_t>(expect("CreateClientAgent", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 88", 0x92B160));
            gFn.initAgent     = reinterpret_cast<ClientFn_t>(expect("InitClientAgent", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC F0 00 00 00 48", 0x92AA30));
            gFn.addToWorld    = reinterpret_cast<AddAgentToWorld_t>(expect("AddClientAgentToWorld", "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B 9A", 0x8FB530));
            gFn.worldForPhase = reinterpret_cast<WorldForPhase_t>(expect("GetWorldForPhase", "48 83 EC 28 48 8B 41 38 48 83", 0x1D76280));
            gFn.place         = reinterpret_cast<PlacePlayerAgent_t>(expect("PlacePlayerAgent", "48 8B 89 C8 0B 00 00 E9", 0xD73640));
            // Called by address (docs/re/remote_player.md section 6).
            gFn.saveCopy           = reinterpret_cast<SaveCopy_t>(gBase + 0x8AADD0);
            gFn.saveDtor           = reinterpret_cast<SaveDtor_t>(gBase + 0x3107CD0);
            gFn.registerConnection = reinterpret_cast<RegisterConnection_t>(gBase + 0xE16400);
            {
                const uintptr_t found = FindPattern("40 55 56 48 83 EC 28 48 8B EA 48 8B F1 E8 ? ?");
                gAddCharacterCopy     = found == gBase + 0x103B6F0 ? reinterpret_cast<AddCharacterCopy_t>(found) : nullptr;
                const uintptr_t field  = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA");
                gField         = field == gBase + 0x1075CE0 ? reinterpret_cast<Field_t>(field) : nullptr;
                const uintptr_t account = FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 20 44 88 44 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 0F");
                gAccountCopy            = account == gBase + 0x10CD390 ? reinterpret_cast<AccountCopy_t>(account) : nullptr;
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
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool DestroySaveCopy(uint8_t *ci) {
            __try {
                gFn.saveDtor(ci + 0x1D0);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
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
                const auto addNew = reinterpret_cast<AddNewCharacter_t>(gBase + 0x103B4C0);
                const auto select = reinterpret_cast<SelectCurrent_t>(gBase + 0x108C5C0);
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
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
                Core::Trace("native: character copy CRASHED (caught)");
                return false;
            }
        }

        // Its own character data: the fresh one its constructor made, given a deep copy of the real
        // player's current character (same gpid), so nothing the game does to the character reaches
        // the real player's data. *shared tells whether it fell back to sharing the real one.
        bool LinkToReal(uintptr_t client, uintptr_t real, bool *shared, uint64_t index, bool isMale, uintptr_t *ownLoginOut) {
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
                // Its own login data, kept: a shared clone's pc+0x210 is overwritten below, and the
                // native leave must never free the real player's (docs/re/guest_disconnect.md 2).
                *ownLoginOut = ownLogin;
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
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // NetManager::AddConnection(net, conn) 0x140E16400: the entry the game's own sequence finds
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
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CallClientFn(ClientFn_t fn, uintptr_t client) {
            __try {
                fn(client);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        uint8_t gCreateInfo[kCreateInfoSize];

        // Its inventory's notifications (0x140C06120): off, so it never mirrors into character data.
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
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Makes one player agent; 0 if it failed. Sets broken when the game may be left with a
        // half-made one (no more tries then).
        uintptr_t MakeAgent(uintptr_t worldOwner, uint64_t index, const float *position, float heading, const Shared::Entities::PlayerLook *look, bool *broken, MadeCharacter &out) {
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
            Core::Crumb("clone build client", index, real);
            const bool built = BuildClient(gCreateInfo, &client);
            DestroySaveCopy(gCreateInfo);
            // Its persistence runs as the game's own does: stopping it kept the loading screen up
            // forever (2026-11-16). Its stores are skipped like every other during a session
            // (session_guard.cpp); its load only touches the session's memory.
            bool shared        = true;
            uintptr_t ownLogin = 0;
            if (!built || !client || !LinkToReal(client, real, &shared, index, look && look->known ? look->isMale != 0 : true, &ownLogin) || !RegisterConnection(rogueServer, client)) {
                Core::Trace("native: client %p: building or linking it FAILED", reinterpret_cast<void *>(client));
                *broken = true;
                return 0;
            }
            if (!gSetNotifications) {
                const auto notif  = FindPattern("4C 8D 49 28 88 91 21 02 00 00 4C 8D");
                gSetNotifications = notif == gBase + 0xC06120 ? reinterpret_cast<SetNotifications_t>(notif) : nullptr;
            }
            Core::Crumb("clone create agent", index, client);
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
            Core::Crumb("clone add to world", index, agent);
            if (!AddToWorld(rogueServer, real, client, agent, &world)) {
                Core::Trace("native: adding agent %p to the world CRASHED (caught)", reinterpret_cast<void *>(agent));
                *broken = true;
                return 0;
            }
            Teleport(agent, position, heading);
            out.agent      = agent;
            out.client     = client;
            out.world      = world;
            out.realClient = real;
            out.ownLogin   = ownLogin;
            out.shared     = shared;
            Core::Trace("native: character %llu made: client %p, agent %p, world %p, character data %s", static_cast<unsigned long long>(index), reinterpret_cast<void *>(client), reinterpret_cast<void *>(agent),
                reinterpret_cast<void *>(world), shared ? "SHARED with the real player" : "its own copy");
            return agent;
        }

        // --- Respawn (docs/re/respawn.md): the game's own, on the same character ---
        // RespawnAt(agent, pos, heading, &style) 0x140D68380 starts the player's teleport controller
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
                gRespawnAt       = found == gBase + 0xD68380 ? reinterpret_cast<RespawnAt_t>(found) : nullptr;
                Core::Trace("native: RespawnAt %p (expected %p)", reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + 0xD68380));
            }
            // (The game's respawn crashed for a character of ours, 0x140E059A3: it notifies a client we
            // do not have. A character that died here is replaced by a new one instead.)
            constexpr bool kGameRespawn = false;
            if (!gRespawnAt || (!kGameRespawn && agent != gLocalForRespawn)) {
                return false;
            }
            Core::Crumb("respawn", agent);
            __try {
                const int style = 0;
                return gRespawnAt(agent, position, heading, &style);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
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
        Shared::Entities::PlayerWeapon gLocalWeapon;
        std::vector<std::pair<std::string, int>> gToGive; // item GUIDs (16 bytes) and counts
        std::unordered_map<uint64_t, Shared::Entities::PlayerMount> gRemoteMounts;
        std::unordered_map<uint64_t, uintptr_t> gReplicaOfPlayer; // under gLookMutex
        std::unordered_map<uint64_t, ULONGLONG> gReplicaSeenAt;   // under gLookMutex: last frame drawn
        std::unordered_map<uint64_t, float> gRemoteHealth;        // under gLookMutex
        std::unordered_map<uint64_t, Shared::Entities::PlayerWeapon> gRemoteWeapons;
        ULONGLONG gLocalBodyReadAt = 0;

        // Per remote player, on the server thread: when its character was last put on its pose.
        std::unordered_map<uint64_t, ULONGLONG> gPlacedAt;
        // Our own game client is in the world (state 11), seen on the server thread.
        std::atomic_bool gLocalInWorld {false};
        // The server's starting loadout (GameRules), under gLookMutex.
        std::vector<std::string> gServerLoadout;
        std::atomic_bool gServerLoadoutKnown {false};

        // Shared between threads: the poses to show and which character shows whom (set by the
        // PlayerService: SetCharacterPlayer, ForgetCharacter).
        std::mutex gMutex;
        std::vector<RemotePlayerPose> gPoses;
        std::unordered_map<uint64_t, uint64_t> gPlayerOfIndex; // character index -> player id
        std::unordered_map<uint64_t, ULONGLONG> gOrphanSeen;   // under gMutex: T5 traces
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
        // When each player's character was last sent a gender request (server thread), for the
        // animation copy (client threads).
        std::mutex gGenderMutex;
        std::unordered_map<uint64_t, ULONGLONG> gGenderChangedAt;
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

        uint8_t ReadByte(uintptr_t address) {
            __try {
                return *reinterpret_cast<const uint8_t *>(address);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        uint64_t ReadQwordOr0(uintptr_t address) {
            uint64_t value = 0;
            return ReadQword(address, &value) ? value : 0;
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
            // A span ends at the next record, found or not: every record starts with its vtable. Records
            // of another layout (transform/IK, vtable 0x14633C948, their name at +0x10) are not found
            // by the name check, and were copied whole inside the span before them, their name
            // strings' heap pointers from the sender's game included: the next graph rebind (an
            // equip) wrote through them and crashed, or the replica's destruction freed them
            // (docs/re/crash_animvars_after_equip.md, 2026-11-21).
            for (size_t i = 0; i < count; ++i) {
                const uint32_t value = starts[i] + 0x1C;
                uint32_t end         = i + 1 < count ? starts[i + 1] : static_cast<uint32_t>(kPlayerVarsSize);
                for (uint32_t at = (value + 7) & ~7u; at + 8 <= end; at += 8) {
                    uint64_t qword = 0;
                    if (ReadQword(vars + at, &qword) && qword >= gBase + 0x5000000 && qword < gBase + 0x7000000) {
                        end = at;
                        break;
                    }
                }
                gRecords[i] = {value, end > value ? end - value : 0};
            }
            // Record types holding a pointer into this game's heap never cross (anim_records.h): every
            // record of a type found with one is left out, whatever its value is now.
            uint64_t pointerTypes[16];
            size_t pointerTypeCount = 0;
            for (size_t i = 0; i < count; ++i) {
                uint64_t vtable = 0;
                if (gRecords[i].size && ReadQword(vars + starts[i], &vtable) && pointerTypeCount < 16
                    && AnimRecords::SpanHoldsPointer(reinterpret_cast<const uint8_t *>(vars), gRecords[i].value, gRecords[i].size)
                    && std::find(pointerTypes, pointerTypes + pointerTypeCount, vtable) == pointerTypes + pointerTypeCount) {
                    pointerTypes[pointerTypeCount++] = vtable;
                }
            }
            size_t left = 0;
            for (size_t i = 0; i < count; ++i) {
                uint64_t vtable = 0;
                if (gRecords[i].size && ReadQword(vars + starts[i], &vtable) && std::find(pointerTypes, pointerTypes + pointerTypeCount, vtable) != pointerTypes + pointerTypeCount) {
                    Core::Trace("%s: record %zu (+0x%x, %u bytes, type +0x%llx) holds a pointer: left out", "native", i, starts[i], gRecords[i].size, static_cast<unsigned long long>(vtable - gBase));
                    gRecords[i].size = 0;
                    ++left;
                }
            }
            if (left) {
                Core::Trace("%s: %zu records of %zu pointer-holding types left out", "native", left, pointerTypeCount);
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
                        AnimRecords::WriteValue(reinterpret_cast<uint8_t *>(vars), block, r.value, r.size);
                    }
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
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
            __except (AVATARMP_EXCEPT) {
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
            static std::atomic<uintptr_t> traced[64] {};
            if (Core::FirstSeen(traced, agent)) {
                Core::Trace("native: replica %p, GUID %016llX %016llX", reinterpret_cast<void *>(agent), static_cast<unsigned long long>(guid[0]), static_cast<unsigned long long>(guid[1]));
            }
            if (guid[0] != kGuidTag) {
                return 0;
            }
            std::lock_guard lock(gMutex);
            const auto it = gPlayerOfIndex.find(guid[1]);
            if (it == gPlayerOfIndex.end()) {
                // T5 (docs/re/guest_disconnect.md 4): a replica of a character that left (or not yet
                // given to its player), still drawn. Traced at most once a second per character.
                const ULONGLONG now = GetTickCount64();
                if (gOrphanSeen.size() > 256) {
                    gOrphanSeen.clear();
                }
                auto &last = gOrphanSeen[guid[1]];
                if (now - last >= 1000) {
                    last = now;
                    Core::Trace("native: replica %p of character %llu drawn with no player (left, or not given yet)", reinterpret_cast<void *>(agent), static_cast<unsigned long long>(guid[1]));
                }
                return 0;
            }
            return it->second;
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
        std::mutex gFirstStepMutex;
        std::unordered_map<uintptr_t, uint32_t> gFirstSteps; // replica -> steps traced
        // Replica -> when it was first drawn, under gLookMutex.
        std::unordered_map<uintptr_t, ULONGLONG> gReplicaFirstSeen;
        // Per replica: whether its death state was asked for (its player dead).
        std::unordered_map<uintptr_t, bool> gDeathShown;
        void ReadReplicaHealth(uintptr_t replica, int *h, float *hf, int *dh, float *dhf, int *state) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(replica + 0x6F0);
                if (!hc) {
                    return;
                }
                *h   = *reinterpret_cast<const int *>(hc + 0x78);
                *hf  = *reinterpret_cast<const float *>(hc + 0x130);
                *dh  = *reinterpret_cast<const int *>(hc + 0x118);
                *dhf = *reinterpret_cast<const float *>(hc + 0x13C);
                int out = -1;
                reinterpret_cast<void(__fastcall *)(uintptr_t, int *)>(gBase + 0x1D2FF10)(replica, &out); // GetHealthState
                *state = out;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        bool KillReplica(uintptr_t replica) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(replica + 0x6F0);
                if (!hc) {
                    return false;
                }
                reinterpret_cast<void(__fastcall *)(uintptr_t, float)>(gBase + 0x9D76E0)(hc, 0.0f);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        // The replica's health written in place (no event): zero, or its maximum.
        bool SetReplicaHealth(uintptr_t replica, bool full) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(replica + 0x6F0);
                if (!hc) {
                    return false;
                }
                *reinterpret_cast<int *>(hc + 0x78)   = full ? *reinterpret_cast<const int *>(hc + 0x7C) : 0;
                *reinterpret_cast<float *>(hc + 0x130) = 0.0f;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        bool ReviveReplica(uintptr_t replica) {
            __try {
                alignas(16) uint8_t info[0x40] {};
                const auto revive = reinterpret_cast<void(__fastcall *)(uintptr_t, void *)>((*reinterpret_cast<const uintptr_t *const *>(replica))[0x238 / 8]);
                revive(replica, info);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void FirstStep(uintptr_t agent, int step, const char *name) {
            std::lock_guard lock(gFirstStepMutex);
            auto &bits = gFirstSteps[agent];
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
            // While riding (natively seated, or the fallback's client hack), the game attaches the
            // character to its mount's saddle: not placed here.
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
                auto &at = gReplicaFirstSeen[agent];
                if (!at) {
                    at = GetTickCount64();
                }
                if (GetTickCount64() - at < 2000) {
                    return;
                }
            }
            {
                // Its player dead: its character goes down on our server (pvp.cpp) and the replica
                // falls. Back to life: the replica revived on its side too (client agent vf+0x238,
                // 0x14380B7C0, base Agent::OnRevived): the revive does not reach it, and it stayed down
                // (its fall played in a loop).
                std::lock_guard lock(gLookMutex);
                const bool dead = IsDeadHere(playerId);
                auto &shown     = gDeathShown[agent];
                // Down on our server, the replica would only stagger (the player's down state): once it
                // is down here, it dies on its own side and falls (its down health to zero, the game's
                // SetDownedHealth 0x1409D76E0 on the replica). Revived on its side when its player lives.
                if (dead) {
                    int h = -1, dh = -1, st = -1;
                    float hf = 0.0f, dhf = 0.0f;
                    ReadReplicaHealth(agent, &h, &hf, &dh, &dhf, &st);
                    if (st == 1) {
                        const bool ok = KillReplica(agent);
                        Core::Trace("native: player %llu dead: replica %p falls (%s)", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(agent), ok ? "ok" : "FAILED");
                    }
                }
                if (dead != shown) {
                    shown = dead;
                    const bool ok = dead || (SetReplicaHealth(agent, true) && ReviveReplica(agent));
                    Core::Trace("native: player %llu %s: replica %p%s", static_cast<unsigned long long>(playerId), dead ? "died" : "lives", reinterpret_cast<void *>(agent), dead ? "" : ok ? " revived" : " revive FAILED");
                }
                // Dead: nothing of its player reaches it (weapon, shots, animation). The bot replays our
                // shots, and each one played on the fallen replica restarted its fall.
                if (dead) {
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
            // Its body being rebuilt for a new gender: its rig is swapped while it animates, and the
            // values we copy are the other gender's; the copy is held for 3 s after the gender request
            // and while a model swap is pending (agent+0xCEA), then given whole again
            // (docs/re/crash_anim_after_gender.md, 2026-11-21).
            {
                ULONGLONG genderAt = 0;
                {
                    std::lock_guard genderLock(gGenderMutex);
                    if (const auto found = gGenderChangedAt.find(playerId); found != gGenderChangedAt.end()) {
                        genderAt = found->second;
                    }
                }
                const uint8_t swapPending = ReadByte(agent + 0xCEA);
                const bool hold           = (genderAt && now - genderAt < 3000) || swapPending;
                if (genderAt && now - genderAt < 5000) {
                    static ULONGLONG lastGenderTrace = 0;
                    if (now - lastGenderTrace >= 50) {
                        lastGenderTrace = now;
                        Core::Trace("native: replica %p %llu ms after its gender request: swap pending %u, +0x9D0 %llx, +0x9D8 %llx, +0x204 %u, copy %s", reinterpret_cast<void *>(agent),
                            static_cast<unsigned long long>(now - genderAt), swapPending, static_cast<unsigned long long>(ReadQwordOr0(agent + 0x9D0)), static_cast<unsigned long long>(ReadQwordOr0(agent + 0x9D8)),
                            ReadByte(agent + 0x204), hold ? "held" : "ran");
                    }
                }
                if (hold) {
                    return;
                }
            }
            FirstStep(agent, 2, "animation values");
            if (!IsRiding(playerId) || Core::TestSwitches::gRiderAnimCopy.load()) {
                CopyBlock(vars, remote.block, remote.known, false);
            }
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

        // Which agents the animation hook sees, traced every 5 s: our characters' replicas (by their
        // GUID tag) by extension kind, against all remote ones.
        std::atomic<uint32_t> gSeenRemote {0}, gSeenOursRemote {0}, gSeenOursOther {0};
        std::atomic<ULONGLONG> gSeenSince {0};
        void CountReplicas(uintptr_t agent, int kind) {
            uint64_t guid[2] {};
            const bool ours = agent && ReadGuid(agent, guid) && guid[0] == kGuidTag;
            if (kind == 1) {
                ++gSeenRemote;
            }
            if (ours) {
                ++(kind == 1 ? gSeenOursRemote : gSeenOursOther);
                if (kind != 1) {
                    static std::atomic<uintptr_t> traced[64] {};
                    if (Core::FirstSeen(traced, agent)) {
                        Core::Trace("native: our character's agent %p (index %llu) animated as kind %d (not a remote replica)", reinterpret_cast<void *>(agent), static_cast<unsigned long long>(guid[1]), kind);
                    }
                }
            }
            const ULONGLONG now = GetTickCount64();
            ULONGLONG since     = gSeenSince.load();
            if (!since) {
                gSeenSince.compare_exchange_strong(since, now);
                return;
            }
            if (now - since >= 5000 && gSeenSince.compare_exchange_strong(since, now)) {
                Core::Trace("native: in 5 s the animation hook saw %u remote-player updates, %u of them our characters' replicas, %u of our characters as another kind; poses %s",
                    gSeenRemote.exchange(0), gSeenOursRemote.exchange(0), gSeenOursOther.exchange(0), gAnyPose.load() ? "yes" : "none");
            }
        }

        // Every agent the animation update ran for lately (the client's animated world: NPCs,
        // wildlife, players), for the census (AnimatedCensus).
        // A fixed table written without a lock (every animated agent notes itself each update: a mutex and a map
        // insert each time cost, twice per NPC; perf audit 2026-12-09). An agent takes its hashed slot or one of
        // the next three, or a slot not updated for 5 s.
        struct AnimatedSlot {
            std::atomic<uintptr_t> agent {0};
            std::atomic<ULONGLONG> at {0};
        };
        constexpr size_t kAnimatedSlots = 4096;
        AnimatedSlot gAnimated[kAnimatedSlots];

        // The agents animated in the last `within` ms (except two).
        std::vector<uintptr_t> AnimatedSince(ULONGLONG within, uintptr_t except0 = 0, uintptr_t except1 = 0) {
            std::vector<uintptr_t> agents;
            const ULONGLONG now = GetTickCount64();
            for (const auto &slot : gAnimated) {
                const uintptr_t agent = slot.agent.load(std::memory_order_relaxed);
                if (agent && agent != except0 && agent != except1 && now - slot.at.load(std::memory_order_relaxed) < within
                    && std::find(agents.begin(), agents.end(), agent) == agents.end()) {
                    agents.push_back(agent);
                }
            }
            return agents;
        }

        bool ReadFloats(uintptr_t address, float *out, int n) {
            __try {
                std::memcpy(out, reinterpret_cast<const void *>(address), n * sizeof(float));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void NoteAnimated(uintptr_t agent) {
            if (!agent) {
                return;
            }
            const ULONGLONG now = GetTickCount64();
            const size_t home   = static_cast<size_t>((agent >> 4) * 0x9E3779B97F4A7C15ull >> 52);
            for (size_t i = 0; i < 4; ++i) {
                auto &slot      = gAnimated[(home + i) & (kAnimatedSlots - 1)];
                uintptr_t value = slot.agent.load(std::memory_order_relaxed);
                if (value == agent) {
                    if (slot.at.load(std::memory_order_relaxed) != now) {
                        slot.at.store(now, std::memory_order_relaxed);
                    }
                    return;
                }
                if ((!value || now - slot.at.load(std::memory_order_relaxed) > 5000) && slot.agent.compare_exchange_strong(value, agent)) {
                    slot.at.store(now, std::memory_order_relaxed);
                    return;
                }
            }
        }

        uintptr_t __fastcall AnimUpdate(uintptr_t self, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            uintptr_t agent = 0;
            int kind        = 0;
            {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                kind = PlayerKind(self, &agent);
                CountReplicas(agent, kind);
                NoteAnimated(agent);
            if (kind == 1 && gAnyPose.load(std::memory_order_relaxed)) {
                ShowReplica(self, agent);
            }
            // (Collision between players: the game keeps them apart by itself.)
            if (kind == 0 && AnyRemoteMount()) {
                ShowRemoteMount(self, agent);
            }
            }
            RetargetBeforeUpdate(agent);
            FormsBeforeUpdate(agent); // the other players' forms on their characters (game/forms.h)
            const uintptr_t result = AnimUpdate_original(self, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            // A rider's replica measured after its update, as our own rider is (ReadLocalRider below):
            // measured before, it was a frame behind its mount (calibration, 2026-11-21).
            if (kind == 1 && gAnyPose.load(std::memory_order_relaxed)) {
                if (const uint64_t playerId = PlayerOfReplica(agent)) {
                    ObserveRiderReplica(playerId, agent);
                }
            }
            if (kind == 2) {
                Core::ProfileScope scope(Core::ProfileSlot::AnimHook);
                ReadLocal(self, agent);
                CaptureLocalMovement(agent);
                CaptureLocalExtraBlocks(agent);
                ReadLocalRider(agent);
                SetLocalCharacter(agent);
                SetClientPlayer(agent);
                PaintPoseAfterUpdate(agent);
            }
            else if (kind == 0 && IsLocalMount(agent)) {
                ReadLocalMount(self, agent);
            }
            RetargetAfterUpdate(agent); // the runtime retarget test (game/retarget.h)
            FormsAfterUpdate(agent);
            return result;
        }
    } // namespace

    bool InitNativePlayers() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("4C 8B DC 53 48 83 EC 50 48 8B 81");
        if (target != gBase + 0x37D1910) {
            Core::Trace("native: anim update found at %p, expected %p: not hooked", reinterpret_cast<void *>(target), reinterpret_cast<void *>(gBase + 0x37D1910));
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&AnimUpdate), reinterpret_cast<void **>(&AnimUpdate_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("native: anim update at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        return status == MH_OK;
    }

    void SetNativePoses(const RemotePlayerPose *poses, size_t count) {
        std::lock_guard lock(gMutex);
        gPoses.assign(poses, poses + count);
        gAnyPose = count > 0;
    }

    MakeResult MakeCharacter(uintptr_t worldOwner, uint64_t index, const float *position, float heading, const Shared::Entities::PlayerLook *look, MadeCharacter &out) {
        if (!Resolve()) {
            return MakeResult::Broken;
        }
        bool broken            = false;
        Shared::Entities::PlayerLook backed;
        if (look) {
            backed = BackOverrides(*look);
            look   = &backed;
        }
        const uintptr_t agent  = MakeAgent(worldOwner, index, position, heading, look, &broken, out);
        if (agent) {
            return MakeResult::Made;
        }
        return broken ? MakeResult::Broken : MakeResult::NotReady;
    }

    void SetCharacterPlayer(uint64_t index, uint64_t playerId) {
        std::lock_guard lock(gMutex);
        gPlayerOfIndex[index] = playerId;
    }

    uintptr_t ReplicaOfPlayer(uint64_t playerId, uint64_t *ageMs) {
        std::lock_guard lock(gLookMutex);
        const auto it   = gReplicaOfPlayer.find(playerId);
        const auto seen = gReplicaSeenAt.find(playerId);
        if (it == gReplicaOfPlayer.end() || seen == gReplicaSeenAt.end()) {
            return 0;
        }
        *ageMs = GetTickCount64() - seen->second;
        return it->second;
    }

    bool PoseOfPlayer(uint64_t playerId, RemotePlayerPose &pose) {
        return PoseOf(playerId, pose);
    }

    uintptr_t RealGameClient(uintptr_t worldOwner) {
        uintptr_t manager = 0, real = 0;
        ReadPointer(worldOwner + kOwnerClientManager, &manager);
        if (manager) {
            ReadPointer(manager + kManagerClient, &real);
        }
        return real;
    }

    std::string ForgetCharacter(uint64_t playerId, uint64_t index, uintptr_t agent, bool native) {
        Core::Crumb("clone forget", index, agent);
        // Client side first: from here on no frame recognises its replica (PlayerOfReplica), so
        // nothing is placed, armed or animated on it until the game destroys it.
        {
            std::lock_guard lock(gMutex);
            gPlayerOfIndex.erase(index);
        }
        uintptr_t replica = 0;
        {
            std::lock_guard lock(gLookMutex);
            if (const auto found = gReplicaOfPlayer.find(playerId); found != gReplicaOfPlayer.end()) {
                replica = found->second;
                gReplicaOfPlayer.erase(found);
            }
            gReplicaSeenAt.erase(playerId);
            if (replica) {
                gReplicaFirstSeen.erase(replica);
            }
        }
        if (replica) {
            std::lock_guard lock(gFirstStepMutex);
            gFirstSteps.erase(replica);
        }
        {
            std::lock_guard lock(gRemoteMutex);
            gRemote.erase(playerId);
        }
        gPlacedAt.erase(playerId);
        // The other remote-player modules (docs/re/guest_disconnect.md 2.1).
        ForgetReplicaOf(playerId);
        ForgetWeaponsOf(playerId);
        ForgetRemoteMovement(playerId);
        ForgetRemoteExtraBlocks(playerId);
        ForgetPvpCharacter(playerId, agent, replica);
        const std::string mount = ReleaseMountOf(playerId, agent, native);
        ForgetDressed(agent);
        ForgetRequests(agent);
        char report[160];
        std::snprintf(report, sizeof(report), "replica %p forgotten, %s", reinterpret_cast<void *>(replica), mount.c_str());
        return report;
    }

    std::string ChangeLook(uint64_t index, uint64_t playerId, uintptr_t agent, bool ownData, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &asked, Shared::Entities::PlayerLook &given) {
        Core::Crumb("look change", index, agent);
        const Shared::Entities::PlayerLook wanted = BackOverrides(asked);
        given = wanted;
        // A new gender first, with the face, alone: given in the same tick as every item, the game
        // crashed in its allocator (2026-11-20, both PCs). The rest on a later job.
        const bool genderFirst = ownData && previous.known && previous.isMale != wanted.isMale;
        std::string report;
        if (genderFirst) {
            Look_t partial = previous;
            partial.isMale = wanted.isMale;
            std::memcpy(partial.facial, wanted.facial, sizeof(partial.facial));
            report = RequestGender(agent, wanted.isMale != 0);
            {
                std::lock_guard genderLock(gGenderMutex);
                gGenderChangedAt[playerId] = GetTickCount64();
            }
            if (report == "gender requested") {
                report += ", " + RequestFeatures(agent, previous, partial) + " (items next)";
                given = partial;
            }
            else {
                report.clear();
            }
        }
        else {
            // The game's own requests when usable (and the character has its own data).
            report = ownData ? RequestOutfit(agent, wanted) : std::string();
            if (!report.empty()) {
                report += ", " + ClearRemovedOutfit(agent, previous, wanted);
            }
        }
        if (!report.empty() && !genderFirst) {
            report += ", " + RequestGear(agent, previous, wanted);
            report += ", " + RequestFeatures(agent, previous, wanted);
        }
        if (report.empty()) {
            report = "written: " + ApplyLook(agent, wanted, !ownData, true, false);
        }
        Core::Trace("native: character %llu: player %llu's outfit changed, given live: %s", static_cast<unsigned long long>(index), static_cast<unsigned long long>(playerId), report.c_str());
        return report;
    }

    void CheckWorn(uint64_t index, uint64_t playerId, uintptr_t agent, const Shared::Entities::PlayerLook &wanted) {
        // What it wears on our server and what our client's replica of it wears, slot by slot, in the
        // trace (where a change got lost, without guessing). Only a replica drawn within the last
        // second: one not drawn since may be gone (streamed out, replaced after a teleport), and
        // StateBlockOf calls the game on it.
        uint64_t replicaAge = 0;
        uintptr_t replica   = ReplicaOfPlayer(playerId, &replicaAge);
        if (replica && replicaAge >= 1000) {
            replica = 0;
        }
        uint64_t server[32][2] {}, shown[32][2] {};
        const bool serverOk = ReadWorn(agent, server), shownOk = replica && ReadWorn(replica, shown);
        std::string diff;
        int same = 0, differ = 0;
        for (int slot = 0; slot < 32; ++slot) {
            if (server[slot][0] == shown[slot][0] && server[slot][1] == shown[slot][1]) {
                same += server[slot][0] || server[slot][1] ? 1 : 0;
                continue;
            }
            // Slot 0x1B (hair cap): the replica draws the observer's own (a known engine behaviour).
            differ += slot != 0x1B ? 1 : 0;
            char one[96];
            std::snprintf(one, sizeof(one), " [%02X server %016llX%016llX, shown %016llX%016llX]", slot, static_cast<unsigned long long>(server[slot][0]), static_cast<unsigned long long>(server[slot][1]),
                static_cast<unsigned long long>(shown[slot][0]), static_cast<unsigned long long>(shown[slot][1]));
            diff += one;
        }
        Core::Trace("native: character %llu worn check: server %s, replica %s, %d slots alike%s", static_cast<unsigned long long>(index), serverOk ? "read" : "UNREADABLE", shownOk ? "read" : "UNREADABLE", same,
            diff.empty() ? ", none different" : diff.c_str());
        // Outfit pieces (overrides drawn over the gear): wanted, on our server, on the replica.
        std::string asked;
        for (uint8_t i = 0; i < wanted.itemCount && i < Look_t::kMaxItems; ++i) {
            const std::string keys = OverrideKeysOf(wanted.items[i]);
            if (!keys.empty()) {
                asked += (asked.empty() ? "" : ", ") + keys;
            }
        }
        // Both sides read from the replicated state block (the client's customization component is
        // another class: its +0x60 is not the override state).
        const std::string serverOverrides = ReadReplicatedOverrides(agent), replicaOverrides = replica ? ReadReplicatedOverrides(replica) : "no replica";
        Core::Trace("native: character %llu outfit check: asked [%s]; server [%s]; replica [%s]; server blocks: %s", static_cast<unsigned long long>(index), asked.c_str(), serverOverrides.c_str(),
            replicaOverrides.c_str(), DescribeOverrideBlocks(agent).c_str());
        Core::Checks::Record("look.worn", serverOk && shownOk && differ == 0, static_cast<float>(differ), "player %llu: %d slots differ between our server and the replica%s", static_cast<unsigned long long>(playerId),
            differ, serverOk && shownOk ? "" : " (unreadable)");
        // Every outfit key asked has gear of its visual slot worn under it, on the replica (else the
        // observer's game skips it and shows what was there).
        {
            uint32_t askedKeys = 0;
            for (uint8_t i = 0; i < wanted.itemCount && i < Look_t::kMaxItems; ++i) {
                for (const auto &item : GetCatalog()) {
                    if (std::memcmp(item.guid, wanted.items[i], 16) == 0 && item.overrideKey >= 1 && item.overrideKey <= 5) {
                        askedKeys |= 1u << item.overrideKey;
                    }
                }
            }
            // Exactly the outfit keys asked are set on our server (a piece taken out of the look is
            // cleared, not left drawn).
            const uint32_t serverKeys = ReplicatedOverrideKeys(agent);
            Core::Checks::Record("look.asked", serverKeys == askedKeys, static_cast<float>(__popcnt(serverKeys ^ askedKeys)), "player %llu: outfit keys asked 0x%x, set on our server 0x%x",
                static_cast<unsigned long long>(playerId), askedKeys, serverKeys);
            const uint32_t wornKeys = replica ? WornVisualKeys(replica) : 0;
            const uint32_t missing  = askedKeys & ~wornKeys;
            Core::Checks::Record("look.backed", replica && missing == 0, static_cast<float>(__popcnt(missing)), "player %llu: outfit keys asked 0x%x, gear visual keys worn on the replica 0x%x, unbacked 0x%x",
                static_cast<unsigned long long>(playerId), askedKeys, wornKeys, missing);
        }
        Core::Trace("native: character %llu wears on our server: %s", static_cast<unsigned long long>(index), DescribeWorn(agent).c_str());
        Core::Trace("native: character %llu wears on its replica: %s", static_cast<unsigned long long>(index), replica ? DescribeWorn(replica).c_str() : "no replica");
        Core::Trace("native: we wear on our server: %s", DescribeWorn(gLocalInWorld.load() ? gLocalForRespawn : 0).c_str());
        Core::Checks::Record("look.outfit", replica && serverOverrides == replicaOverrides, 1.0f, "player %llu: outfit server [%s], replica [%s]", static_cast<unsigned long long>(playerId), serverOverrides.c_str(),
            replicaOverrides.c_str());
    }

    namespace {
        std::mutex gLastCharactersMutex;
        std::vector<NativeCharacter> gLastCharacters;
    } // namespace

    uintptr_t NearestAnimated(const std::string &config, const float *around, size_t rank) {
        const std::vector<uintptr_t> agents = AnimatedSince(2000);
        std::vector<std::pair<float, uintptr_t>> found;
        for (const uintptr_t agent : agents) {
            char name[128] {};
            float at[3] {};
            if (!ReadAgentConfigName(agent, name, sizeof(name)) || config != name || !ReadFloats(agent + 0x94, at, 3)) {
                continue;
            }
            const float dx = at[0] - around[0], dz = at[2] - around[2];
            found.emplace_back(dx * dx + dz * dz, agent);
        }
        std::sort(found.begin(), found.end());
        return rank < found.size() ? found[rank].second : 0;
    }

    // The client graph put in a named state, as RClient_AgentPlayAnimStateNode (0x143758B20) does:
    // RequestAnimState(*(*(agent+0x1A8)+0x508), name) (0x143D85E00) under its lock 0x149AFAD28
    // (docs/re/actions.md 2.2).
    namespace {
        bool CallRequestAnimState(uintptr_t agent, const char *name) {
            __try {
                const uintptr_t character = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t vars      = character ? *reinterpret_cast<const uintptr_t *>(character + 0x508) : 0;
                if (!vars) {
                    return false;
                }
                auto *lock = reinterpret_cast<CRITICAL_SECTION *>(gBase + 0x9AFAD28);
                EnterCriticalSection(lock);
                reinterpret_cast<void(__fastcall *)(uintptr_t, const char *)>(gBase + 0x3D85E00)(vars, name);
                LeaveCriticalSection(lock);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    bool RequestClientAnimState(uintptr_t agent, const std::string &name) {
        return agent && CallRequestAnimState(agent, name.c_str());
    }

    void NoteAnimatedAgent(uintptr_t agent) {
        NoteAnimated(agent);
    }

    uintptr_t AnimatedAgentOfEntity(uintptr_t serverAgent, uintptr_t except) {
        EntityGuid wanted;
        if (!serverAgent || !ReadEntityGuid(serverAgent, &wanted)) {
            return 0;
        }
        const std::vector<uintptr_t> agents = AnimatedSince(2000, serverAgent, except);
        for (const uintptr_t agent : agents) {
            EntityGuid guid;
            if (ReadEntityGuid(agent, &guid) && guid == wanted) {
                return agent;
            }
        }
        return 0;
    }

    std::string AnimatedCensus(const float *around, float radius) {
        const std::vector<uintptr_t> agents = AnimatedSince(2000);
        std::map<std::string, std::pair<int, float>> byConfig; // count within radius, nearest
        int within = 0;
        for (const uintptr_t agent : agents) {
            float at[3] {};
            if (!ReadFloats(agent + 0x94, at, 3)) {
                continue;
            }
            const float dx = at[0] - around[0], dy = at[1] - around[1], dz = at[2] - around[2];
            const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!(d <= radius)) {
                continue;
            }
            ++within;
            char name[128] {};
            if (!ReadAgentConfigName(agent, name, sizeof(name))) {
                std::snprintf(name, sizeof(name), "(no config: a player?)");
            }
            auto &entry  = byConfig[name];
            entry.second = entry.first ? std::min(entry.second, d) : d;
            ++entry.first;
        }
        std::string out = std::to_string(agents.size()) + " agents animated in the last 2 s, " + std::to_string(within) + " within " + std::to_string(static_cast<int>(radius)) + " m:";
        for (const auto &[name, entry] : byConfig) {
            char line[200];
            std::snprintf(line, sizeof(line), "\n%4d  %-60s nearest %4.0f m", entry.first, name.c_str(), entry.second);
            out += line;
        }
        return out;
    }

    std::vector<NativeCharacter> LastNativeCharacters() {
        std::lock_guard lock(gLastCharactersMutex);
        return gLastCharacters;
    }

    void ProcessNativePlayers(uintptr_t worldOwner, const std::vector<NativeCharacter> &characters) {
        {
            std::lock_guard lock(gLastCharactersMutex);
            gLastCharacters = characters;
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
            // The server's time (ms), our own agent's container clock: the time our characters'
            // blocks are handed over at when theirs has none (game/guest_movement.h SetServerClock).
            if (int64_t clock = 0; agent && ReadContainerClock(agent, &clock)) {
                SetServerClock(clock);
            }
            const ULONGLONG at = GetTickCount64();
            gLocalInWorld = agent && state == 11;
            if (agent && state == 11) {
                SetShooter(agent);
                {
                    std::vector<PvpCharacter> pvp;
                    {
                        std::lock_guard lock(gLookMutex);
                        for (const auto &character : characters) {
                            const auto health = gRemoteHealth.find(character.playerId);
                            pvp.push_back({character.playerId, character.agent, health != gRemoteHealth.end() ? health->second : -1.0f});
                        }
                    }
                    ProcessPvp(agent, pvp);
                }
                CustomizationServerTick(agent);
                WalletServerTick(agent);
                InventoryWatchServerTick(agent);
                MapTeleportServerTick(agent);
                WarpaintServerTick(agent);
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
                    Core::Trace("native: our look: %s", ApplyLook(agent, BackOverrides(mine), false, false).c_str());
                }
            }
        }
        const ULONGLONG now = GetTickCount64();
        // The characters the PlayerService has: moved to their player's pose, every tick.
        for (const auto &character : characters) {
            RemotePlayerPose pose;
            if (!PoseOf(character.playerId, pose)) {
                continue;
            }
            auto &placedAt = gPlacedAt[character.playerId];
            // The owner's look/aim point and movement input, into the character's own blocks (on foot
            // and riding alike; core/test_switches.h extra_blocks for A/B).
            if (Core::TestSwitches::gExtraBlocks.load()) {
                DriveExtraBlocks(character.agent, character.playerId);
            }
            // Mounted natively: the mount adapter feeds its riding block every tick; never placed nor
            // teleported here (a teleport leaves the riding context).
            if (character.mountDriven) {
                continue;
            }
            // The co-op way: the player's own movement block to the game's receiver, every tick.
            // The character state is the game's; its entity is put there as the server's default
            // context does (it does not run for our characters: they stood still, 2026-11-20).
            // Nor while dead here: moving its body restarted its ragdoll again and again.
            // The heading from the same sample as the block (the movement feed's), not the transform
            // buffer's, which ran on another clock (docs/design/sync.md).
            if (float placed[3], heading = 0.0f; !IsDeadHere(character.playerId) && !RemoteMounted(character.playerId) && DriveOnFoot(character.agent, character.playerId, pose.position, placed, &heading)) {
                placedAt = now;
                PlaceEntity(character.agent, placed, std::isfinite(heading) ? heading : pose.heading);
            }
            // Without movement blocks (a bot, or between a replay's blocks): placed on the player's pose
            // every tick as the block path places it. Teleporting it 5 times a second kept its teleport
            // controller busy, which pins the entity to the teleport's start (clone_context_tick.md 3):
            // it stayed where it was made, 24 to 1384 m from its replica (test sessions 2026-11-21).
            // Any teleport still pending is answered as its game client would.
            else if (!IsDeadHere(character.playerId)) {
                placedAt = now;
                SettleTeleport(character.agent);
                PlaceEntity(character.agent, pose.position, pose.heading);
            }
        }
        // Mounts of the remote players who ride, the fallback's puppets (with none listed, any left
        // are put away).
        std::vector<RiderInfo> riders;
        if (gFallbackPuppetMounts.load()) {
            std::lock_guard lock(gLookMutex);
            for (const auto &character : characters) {
                if (const auto it = gRemoteMounts.find(character.playerId); it != gRemoteMounts.end()) {
                    riders.push_back({character.playerId, character.agent, it->second});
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
            RemoteChecks::SanitizeMount(mount);
            gRemoteMounts[id] = mount;
        }
    }

    bool OwnerMountOf(uint64_t playerId, Shared::Entities::PlayerMount &out) {
        std::lock_guard lock(gLookMutex);
        const auto it = gRemoteMounts.find(playerId);
        if (it == gRemoteMounts.end()) {
            return false;
        }
        out = it->second;
        return true;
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
            RemoteChecks::SanitizeWeapon(weapon);
            gRemoteWeapons[id] = weapon;
        }
    }

    void SetMyLook(const Shared::Entities::PlayerLook &look) {
        std::lock_guard lock(gLookMutex);
        gMyLook    = look;
        gMyLookNew = true;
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
