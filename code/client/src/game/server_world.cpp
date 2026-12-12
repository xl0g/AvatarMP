#include <utils/safe_win32.h>

#include "server_world.h"

#include "entity_states.h"
#include "inventory_watch.h"
#include "relay_probe.h"
#include "retarget.h"
#include "guest_movement.h"

#include "patterns.h"
#include "player_clone.h"
#include "keep_store.h"
#include "human_camera.h"
#include "human_look.h"
#include "forms.h"
#include "mounts.h"
#include "local_player.h"

#include "core/live_console.h"
#include "core/test_switches.h"
#include "core/project_path.h"
#include "core/profile.h"
#include "core/crash.h"
#include "core/trace.h"

#include "shared/rpc/population.h"

#include <MinHook.h>
#include <intrin.h>

#include <atomic>
#include <string>
#include <vector>
#include <map>
#include <fstream>
#include <mutex>
#include <set>
#include <utility>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        using WorldOwnerTick_t                = void(__fastcall *)(uintptr_t);
        WorldOwnerTick_t WorldOwnerTick_original = nullptr;

        // Build-specific (2026-03-19): the server realm's singleton, which holds the NPC config
        // database. Found by its loads in SpawnNPCByConfigId (docs/re/spawn.md, section 2).
        constexpr uintptr_t kServerRealmObjectRva = 0x98ADBC0;
        constexpr uintptr_t kClientRealmObjectRva = 0x98ADBB8; // the client realm (docs/re/world_control.md 2c)

        // Offsets from docs/re/spawn.md.
        constexpr uintptr_t kWorldOwnerRogueServer = 0x48;
        constexpr uintptr_t kRogueServerWorld      = 0x10;
        constexpr uintptr_t kWorldSpawnManager     = 0x328;
        constexpr uintptr_t kSpawnManagerWorld     = 0x48;
        constexpr uintptr_t kRealmConfigDatabase   = 0x98;
        constexpr uintptr_t kMapEntries            = 0x10;
        constexpr uintptr_t kMapCount              = 0x18;
        constexpr uintptr_t kConfigName            = 0x378;
        constexpr uintptr_t kAgentConfigHolder     = 0x690;
        constexpr uintptr_t kConfigHolderConfig    = 0x20;

        uintptr_t gBase = 0;

        // Spawn managers as the game builds them, with the world each belongs to.
        using SpawnManagerCtor_t                    = uintptr_t(__fastcall *)(uintptr_t, uintptr_t);
        SpawnManagerCtor_t SpawnManagerCtor_original = nullptr;
        std::atomic<uintptr_t> gLastSpawnManager {0};
        std::atomic<uintptr_t> gLastSpawnManagerWorld {0};

        uintptr_t __fastcall SpawnManagerCtor(uintptr_t self, uintptr_t world) {
            const uintptr_t result = SpawnManagerCtor_original(self, world);
            gLastSpawnManager      = self;
            gLastSpawnManagerWorld = world;
            // Built once per world: kept for the next game module (game/keep_store.h).
            Keep::Set(Keep::Slot::SpawnManager, self);
            Keep::Set(Keep::Slot::SpawnManagerWorld, world);
            Core::Trace("server: spawn manager %p built for world %p on thread %lu", reinterpret_cast<void *>(self), reinterpret_cast<void *>(world), GetCurrentThreadId());
            return result;
        }

        // Guarded reads: no C++ objects in these functions, __try cannot unwind them.
        bool ReadPointer(uintptr_t address, uintptr_t *out) {
            __try {
                *out = *reinterpret_cast<const uintptr_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadU32(uintptr_t address, uint32_t *out) {
            __try {
                *out = *reinterpret_cast<const uint32_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The engine's 16-byte string: inline characters, or a char* when its last byte is set.
        bool ReadEngineString(uintptr_t address, char *out, size_t size) {
            __try {
                const auto *raw    = reinterpret_cast<const char *>(address);
                const char *source = raw[15] != 0 ? *reinterpret_cast<const char *const *>(address) : raw;
                size_t i           = 0;
                for (; i + 1 < size && source[i]; ++i) {
                    out[i] = (source[i] >= 0x20 && source[i] < 0x7F) ? source[i] : '?';
                }
                out[i] = '\0';
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The mount configs found in the database, per mount type (0 ikran, 1 direhorse): the game's
        // own say on what can be ridden (cfg+0x7A8, docs/re/mounts.md 0).
        std::mutex gMountConfigMutex;
        std::string gMountConfig[2];

        // Every NPC config name in the database (the world editor's list), once it is read.
        std::vector<std::string> gConfigNames;

        // How fit a mount config's name is to give a remote player's mount (lower is better): the plain
        // friendly one, not a quest, expansion, NG+, debug or rider-included variant.
        // Configs made to be ridden end in "_mounted"/"_mount" (wildlife_direhorse_friendly_mounted,
        // wildlife_banshee_mount); the plain "wildlife_direhorse" is a wild one: picked by name length
        // alone, remote riders' direhorses leaned forward more and more (2026-11-21).
        int MountConfigRank(const std::string &name) {
            int rank = static_cast<int>(name.size());
            const auto endsWith = [&name](const char *suffix) {
                const size_t n = std::strlen(suffix);
                return name.size() >= n && name.compare(name.size() - n, n, suffix) == 0;
            };
            if (!endsWith("_mounted") && !endsWith("_mount")) {
                rank += 500;
            }
            for (const char *bad : {"_ng", "dlc", "mq", "debug", "with_rider", "test", "gym", "onrails", "bonding", "donothing", "target", "prototype"}) {
                if (name.find(bad) != std::string::npos) {
                    rank += 1000;
                }
            }
            return rank;
        }

        // The direhorse config the game itself spawns for a player (SpawnMountForAgent 0x140C0B440,
        // type 1, when the agent has none of its own at *(agent+0x6A8)+0xB8: ours has none): the path
        // in the server realm's settings +0x290, made a string by 0x1427B1910 (SSO: inline unless
        // byte +0xF), e.g. "blue/game system data/juice/ai/npc/wildlife_direhorse.mnpc" (read live
        // 2026-11-23). Its file name without the extension, or empty.
        using SettingString_t                  = uintptr_t(__fastcall *)(uintptr_t);
        constexpr uintptr_t kSettingStringRva  = 0x27B1910;
        constexpr uintptr_t kRealmDirehorsePath = 0x290;

        bool ReadGameDirehorsePath(char *out, size_t size) {
            __try {
                const uintptr_t realm = *reinterpret_cast<const uintptr_t *>(gBase + kServerRealmObjectRva);
                if (!realm) {
                    return false;
                }
                const uintptr_t str  = reinterpret_cast<SettingString_t>(gBase + kSettingStringRva)(*reinterpret_cast<const uintptr_t *>(realm + kRealmDirehorsePath));
                const char *text     = *reinterpret_cast<const uint8_t *>(str + 0xF) ? *reinterpret_cast<const char *const *>(str) : reinterpret_cast<const char *>(str);
                size_t n             = 0;
                for (; n + 1 < size && text[n]; ++n) {
                    out[n] = text[n];
                }
                out[n] = 0;
                return n > 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        std::string GameDirehorseConfig() {
            char path[260] {};
            if (!ReadGameDirehorsePath(path, sizeof(path))) {
                return {};
            }
            std::string name = path;
            if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) {
                name.erase(0, slash + 1);
            }
            if (const size_t dot = name.rfind('.'); dot != std::string::npos) {
                name.erase(dot);
            }
            return name;
        }

        // Writes every NPC config (UUID, name, mount type) to npc_configs.txt in the client folder, once.
        void DumpConfigDatabase() {
            uintptr_t realm = 0, db = 0, entries = 0;
            uint32_t count = 0;
            if (!ReadPointer(gBase + kServerRealmObjectRva, &realm) || !realm || !ReadPointer(realm + kRealmConfigDatabase, &db) || !db || !ReadPointer(db + kMapEntries, &entries) ||
                !ReadU32(db + kMapCount, &count) || !entries || count == 0) {
                return;
            }
            static bool dumped = false;
            if (dumped) {
                return;
            }
            dumped = true;
            FILE *file = nullptr;
            if (fopen_s(&file, (Core::gProjectPath + "\\npc_configs.txt").c_str(), "w") != 0 || !file) {
                return;
            }
            uint32_t named = 0;
            for (uint32_t i = 0; i < count; ++i) {
                const uintptr_t entry = entries + i * 0x18;
                uintptr_t uuid0 = 0, uuid1 = 0, config = 0;
                char name[160] {};
                if (ReadPointer(entry, &uuid0) && ReadPointer(entry + 8, &uuid1) && ReadPointer(entry + 0x10, &config) && config && ReadEngineString(config + kConfigName, name, sizeof(name))) {
                    uint32_t mountType = 0xFFFFFFFF;
                    ReadU32(config + 0x7A8, &mountType);
                    fprintf(file, "%016llX%016llX  %p  mount %2d  %s\n", static_cast<unsigned long long>(uuid0), static_cast<unsigned long long>(uuid1), reinterpret_cast<void *>(config),
                        static_cast<int>(mountType), name);
                    ++named;
                    {
                        std::lock_guard lock(gMountConfigMutex);
                        gConfigNames.emplace_back(name);
                    }
                    if (mountType <= 1) {
                        std::lock_guard lock(gMountConfigMutex);
                        std::string &best = gMountConfig[mountType];
                        if (best.empty() || MountConfigRank(name) < MountConfigRank(best)) {
                            best = name;
                        }
                    }
                }
            }
            fclose(file);
            // A remote player's direhorse is the one a player's game spawns for them: the same model,
            // so the same saddle (its rider sat 0.19 m lower on wildlife_direhorse_friendly_mounted).
            const std::string game = GameDirehorseConfig();
            bool gameFound = false;
            for (uint32_t i = 0; i < count && !game.empty() && !gameFound; ++i) {
                uintptr_t config = 0;
                char name[160] {};
                uint32_t mountType = 0xFFFFFFFF;
                gameFound = ReadPointer(entries + i * 0x18 + 0x10, &config) && config && ReadEngineString(config + kConfigName, name, sizeof(name)) && game == name && ReadU32(config + 0x7A8, &mountType) && mountType == 1;
            }
            Core::Trace("server: the game's player direhorse config: %s (%s)", game.empty() ? "unread" : game.c_str(), gameFound ? "in the database, used" : "not a direhorse config, the ranked one used");
            if (gameFound) {
                std::lock_guard lock(gMountConfigMutex);
                gMountConfig[1] = game;
            }
            Core::Trace("server: %u NPC configs (%u named) written to npc_configs.txt; mount configs: ikran %s, direhorse %s", count, named, MountConfigOf(0).c_str(), MountConfigOf(1).c_str());
        }

        // --- Test spawn (F9) and despawn (F10) of an NPC near the player ---

        // SpawnMgr::SpawnNPC (docs/re/spawn.md 3a): returns the spawn record or null.
        using SpawnNPC_t     = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, const float *, float, const int *, void *, const int *, const int *, const uint64_t *, const uint64_t *, const int *, const uint64_t *, const int *);
        using DespawnGroup_t = void(__fastcall *)(uintptr_t, const uint64_t *);
        SpawnNPC_t gSpawnNPC         = nullptr;
        DespawnGroup_t gDespawnGroup = nullptr;
        constexpr uintptr_t kNullGuidRva       = 0x9A832E8; // build-specific: the null 128-bit GUID
        constexpr uintptr_t kConfigFaction     = 0x1554;
        constexpr uintptr_t kRecordAgentHandle = 0x08;
        constexpr uintptr_t kHandleEntity      = 0x28;
        constexpr uintptr_t kRecordGroup       = 0x50;
        constexpr uintptr_t kEntityPosition    = 0x94;

        std::mutex gRequestMutex;
        std::string gNpcConfigName = "navi_rainforest_hunter_male1";
        std::atomic_bool gRequestPending {false};
        bool gSpawnRequested   = false;
        bool gDespawnRequested = false;
        float gSpawnPosition[3] {};
        float gSpawnHeading = 0.0f;
        uintptr_t gSpawnedRecord = 0;
        uint64_t gSpawnedGroup[2] {};
        ULONGLONG gSpawnedAt = 0;

        // The config named `wanted` in the server's NPC config database, or 0.
        uintptr_t FindConfig(const char *wanted) {
            uintptr_t realm = 0, db = 0, entries = 0;
            uint32_t count = 0;
            if (!ReadPointer(gBase + kServerRealmObjectRva, &realm) || !realm || !ReadPointer(realm + kRealmConfigDatabase, &db) || !db || !ReadPointer(db + kMapEntries, &entries) || !ReadU32(db + kMapCount, &count)) {
                return 0;
            }
            for (uint32_t i = 0; i < count; ++i) {
                uintptr_t config = 0;
                char name[160] {};
                if (ReadPointer(entries + i * 0x18 + 0x10, &config) && config && ReadEngineString(config + kConfigName, name, sizeof(name)) && std::strcmp(name, wanted) == 0) {
                    return config;
                }
            }
            return 0;
        }

        bool WorldSpawningOn();                  // any of the game's own population let in (below)
        bool KindLetIn(uint8_t kind);           // that kind of it (Shared::RPC::Population)
        uint8_t KindOfConfig(uintptr_t config); // by the config's name


        // --- The game's own population (docs/design/world_sync.md): every NPC record of the world is
        // made by SpawnMgr::SpawnNPC (0x140E56740; a call trace while a village loaded: 70 records
        // for 68 SpawnNPC + 2 fireteam submits, from a population spawner 0x140AA0000 and the script
        // nodes 0x1414DA2C0), the -noaispawning byte notwithstanding. While world_spawning is off it
        // makes none, but for ours (remote players' characters and mounts: gOurSpawns) and the
        // player's own mount (SpawnPlayerMount 0x140AD5290). A refused call returns no record, as
        // SpawnNPC itself does when it fails.
        thread_local int gOurSpawns = 0;
        std::atomic<uint32_t> gRefusedSpawns {0};
        SpawnNPC_t SpawnNPC_original = nullptr;

        uintptr_t __fastcall SpawnNPCHook(uintptr_t manager, uintptr_t config, const float *position, float heading, const int *reason, void *spawner, const int *mode, const int *faction,
            const uint64_t *recordId, const uint64_t *groupId, const int *a11, const uint64_t *ownerId, const int *a13) {
            if (!gOurSpawns && !KindLetIn(KindOfConfig(config))) {
                const uint32_t n = gRefusedSpawns.fetch_add(1);
                if (n < 20 || n % 100 == 0) {
                    char name[128] {};
                    ReadEngineString(config + kConfigName, name, sizeof(name));
                    Core::Trace("world: the game's spawn of %s refused (its kind is off, %u so far)", name, n + 1);
                }
                return 0;
            }
            return SpawnNPC_original(manager, config, position, heading, reason, spawner, mode, faction, recordId, groupId, a11, ownerId, a13);
        }

        // Every agent made from a spawn record goes through SpawnMgr::SpawnAgentForRecord
        // (0x140F1E980, a call trace: 36 of 36, then 9 of 9 agents): the records SpawnNPC makes, and
        // those placed in levels or kept by the story (a Resistance base's staff, a village's
        // villagers), which SpawnNPC never sees. While world_spawning is off it makes no agent but
        // ours; its caller, the record state machine (0x140F59E51), ignores its result.
        using SpawnAgentForRecord_t                      = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, const int *);
        SpawnAgentForRecord_t SpawnAgentForRecord_original = nullptr;
        std::atomic<uint32_t> gRefusedAgents {0};

        // A refused record's group, despawned on the next tick (DespawnRecordGroups): left alone, the
        // record state machine asked again every tick (~300 calls a second in a Resistance base).
        // By group id, which the manager looks up: safe once the record is gone. Not from inside the
        // hook: the state machine is walking its records then.
        std::mutex gRefusedGroupsMutex;
        std::set<std::pair<uint64_t, uint64_t>> gRefusedGroups;

        void QueueRecordDespawn(uintptr_t record) {
            uint64_t group[2] {};
            if (ReadPointer(record + kRecordGroup, reinterpret_cast<uintptr_t *>(&group[0])) && ReadPointer(record + kRecordGroup + 8, reinterpret_cast<uintptr_t *>(&group[1])) && (group[0] || group[1])) {
                std::lock_guard lock(gRefusedGroupsMutex);
                gRefusedGroups.emplace(group[0], group[1]);
            }
        }

        uintptr_t __fastcall SpawnAgentForRecordHook(uintptr_t manager, uintptr_t record, const int *mode) {
            uintptr_t recordConfig = 0;
            if (!gOurSpawns && !KindLetIn(ReadPointer(record + 0xB8, &recordConfig) ? KindOfConfig(recordConfig) : Shared::RPC::Population::kOther)) {
                QueueRecordDespawn(record);
                const uint32_t n = gRefusedAgents.fetch_add(1);
                if (n < 20 || n % 200 == 0) {
                    uintptr_t config = 0;
                    char name[128] {};
                    if (ReadPointer(record + 0xB8, &config) && config) {
                        ReadEngineString(config + kConfigName, name, sizeof(name));
                    }
                    Core::Trace("world: the game's agent for a %s record refused (its kind is off, %u so far)", name, n + 1);
                }
                return 0;
            }
            return SpawnAgentForRecord_original(manager, record, mode);
        }

        // The level's decor people (a base's coffee drinkers) are ghost CAPs: animation scenes the
        // server activates by itself, drawn by the client without an agent (docs/re/level_entities.md
        // §1). Every activation goes through CAPInst::ActivateGhost (0x141437890; 44 when a
        // Resistance base loads, and DeactivateGhost took them away, checked live): refused while the
        // game's own population is off.
        using ActivateGhost_t                = uintptr_t(__fastcall *)(uintptr_t);
        ActivateGhost_t ActivateGhost_original = nullptr;
        std::atomic<uint32_t> gRefusedGhosts {0};

        uintptr_t __fastcall ActivateGhostHook(uintptr_t instance) {
            if (!KindLetIn(Shared::RPC::Population::kDecor)) {
                const uint32_t n = gRefusedGhosts.fetch_add(1);
                if (n < 5 || n % 100 == 0) {
                    Core::Trace("world: the level's ghost CAP %p refused (world_spawning off, %u so far)", reinterpret_cast<void *>(instance), n + 1);
                }
                return 0;
            }
            return ActivateGhost_original(instance);
        }

        using SpawnPlayerMount_t                   = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, float, const float *, int, int, int *, void *);
        SpawnPlayerMount_t SpawnPlayerMount_original = nullptr;
        uintptr_t __fastcall SpawnPlayerMountHook(uintptr_t mc, uintptr_t config, float heading, const float *position, int a5, int a6, int *a7, void *a8) {
            ++gOurSpawns;
            const uintptr_t result = SpawnPlayerMount_original(mc, config, heading, position, a5, a6, a7, a8);
            --gOurSpawns;
            return result;
        }

        // No C++ objects: guarded calls into the game.
        bool CallSpawnGuarded(uintptr_t manager, uintptr_t config, const float *position, float heading, int faction, uintptr_t *record) {
            __try {
                const int reason = 5; // ScriptedSpawn
                const int mode   = 3; // create the agent now
                const int zero   = 0;
                const uint64_t recordId[2] {0, 0};
                const auto *nullGuid = reinterpret_cast<const uint64_t *>(gBase + kNullGuidRva);
                *record              = gSpawnNPC(manager, config, position, heading, &reason, nullptr, &mode, &faction, recordId, nullGuid, &zero, nullGuid, &zero);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CallSpawn(uintptr_t manager, uintptr_t config, const float *position, float heading, int faction, uintptr_t *record) {
            ++gOurSpawns; // let through by SpawnNPCHook
            const bool ok = CallSpawnGuarded(manager, config, position, heading, faction, record);
            --gOurSpawns;
            return ok;
        }

        bool CallDespawn(uintptr_t manager, const uint64_t *group) {
            __try {
                gDespawnGroup(manager, group);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The spawn manager last built, if it still belongs to its world.
        uintptr_t CurrentSpawnManager() {
            const uintptr_t manager = gLastSpawnManager.load();
            uintptr_t back          = 0;
            return manager && ReadPointer(manager + kSpawnManagerWorld, &back) && back == gLastSpawnManagerWorld.load() ? manager : 0;
        }

        void ProcessTestRequests() {
            // Nothing asked and nothing out: the server tick goes on untouched.
            if (!gRequestPending.load(std::memory_order_relaxed) && !gSpawnedRecord) {
                return;
            }
            gRequestPending = false;
            bool spawn = false, despawn = false;
            float position[3] {};
            float heading = 0.0f;
            {
                std::lock_guard lock(gRequestMutex);
                spawn   = std::exchange(gSpawnRequested, false);
                despawn = std::exchange(gDespawnRequested, false);
                std::memcpy(position, gSpawnPosition, sizeof(position));
                heading = gSpawnHeading;
            }
            const uintptr_t manager = CurrentSpawnManager();
            if ((spawn || despawn) && (!manager || !gSpawnNPC || !gDespawnGroup)) {
                Core::Trace("test spawn: no spawn manager (%p) or functions", reinterpret_cast<void *>(manager));
                return;
            }
            if (despawn && gSpawnedRecord) {
                const bool ok = CallDespawn(manager, gSpawnedGroup);
                Core::Trace("test spawn: despawn group %016llX%016llX: %s", static_cast<unsigned long long>(gSpawnedGroup[0]), static_cast<unsigned long long>(gSpawnedGroup[1]), ok ? "done" : "CRASHED (caught)");
                gSpawnedRecord = 0;
            }
            if (spawn && gSpawnedRecord) {
                Core::Trace("test spawn: one is already out (F10 removes it)");
            }
            else if (spawn) {
                std::string wanted;
                {
                    std::lock_guard lock(gRequestMutex);
                    wanted = gNpcConfigName;
                }
                const uintptr_t config = FindConfig(wanted.c_str());
                uint32_t faction       = 0;
                if (config) {
                    ReadU32(config + kConfigFaction, &faction);
                }
                uintptr_t record = 0;
                const bool ok    = config && CallSpawn(manager, config, position, heading, static_cast<int>(faction), &record);
                Core::Trace("test spawn: config %p (faction %u) at %.1f %.1f %.1f: %s, record %p", reinterpret_cast<void *>(config), faction, position[0], position[1], position[2],
                    !config ? "NO CONFIG" : (ok ? "called" : "CRASHED (caught)"), reinterpret_cast<void *>(record));
                if (ok && record) {
                    gSpawnedRecord = record;
                    ReadPointer(record + kRecordGroup, reinterpret_cast<uintptr_t *>(&gSpawnedGroup[0]));
                    ReadPointer(record + kRecordGroup + 8, reinterpret_cast<uintptr_t *>(&gSpawnedGroup[1]));
                    gSpawnedAt = GetTickCount64();
                }
            }
            // Where the spawned agent is, a few times after the spawn.
            if (gSpawnedRecord && gSpawnedAt && GetTickCount64() - gSpawnedAt < 6000) {
                const ULONGLONG age = GetTickCount64() - gSpawnedAt;
                static ULONGLONG lastAge = 0;
                if (age < 6000 && age / 1000 != lastAge / 1000) {
                    lastAge          = age;
                    uintptr_t handle = 0, agent = 0;
                    float where[3] {};
                    ReadPointer(gSpawnedRecord + kRecordAgentHandle, &handle);
                    if (handle) {
                        ReadPointer(handle + kHandleEntity, &agent);
                    }
                    if (agent) {
                        ReadPointer(agent + kEntityPosition, reinterpret_cast<uintptr_t *>(where));
                        ReadU32(agent + kEntityPosition + 8, reinterpret_cast<uint32_t *>(&where[2]));
                    }
                    Core::Trace("test spawn: after %llu ms, record %p, agent handle %p, agent %p at %.1f %.1f %.1f", age, reinterpret_cast<void *>(gSpawnedRecord), reinterpret_cast<void *>(handle), reinterpret_cast<void *>(agent),
                        where[0], where[1], where[2]);
                }
            }
        }

        // --- Remote players' characters ---

        using Teleport_t                 = void(__fastcall *)(uintptr_t, const float *, float);
        constexpr uintptr_t kAgentMovement = 0x388;
        constexpr size_t kTeleportSlot     = 0xC8 / sizeof(void *);

        struct Puppet {
            uint64_t playerId = 0;
            uintptr_t record  = 0;
            uint64_t group[2] {};
            bool seen         = false;
            bool prepared     = false; // perception switched off
            // The remote pose as last seen changing, to tell its speed.
            float lastPose[3] {};
            ULONGLONG lastPoseAt = 0;
            float speed          = 0.0f;
            // The position the last move order went to.
            float ordered[3] {};
            ULONGLONG orderedAt = 0;
            bool hasOrder       = false;
            // The locked MoveTo action driving it, and its target.
            uintptr_t action = 0;
            uintptr_t target = 0;
            ULONGLONG reportedAt = 0;
            float lastWhere[3] {};
            float previousPose[3] {}; // the pose of the previous order, for its direction
            float placed[3] {};       // where the character was last placed
            ULONGLONG placedAt = 0;
            // Sync measurement: the gap between the character and its pose, and jumps (the
            // character moved further between two ticks than walking could explain).
            float errorSum   = 0.0f;
            float errorMax   = 0.0f;
            uint32_t samples = 0;
            uint32_t jumps   = 0;
            ULONGLONG statsAt = 0;
            ULONGLONG lastWhereAt = 0;
        };

        // --- Locomotion orders (docs/re/locomotion.md) ---

        using OperatorNew_t     = void *(__fastcall *)(size_t);
        using MoveRequestCtor_t = void(__fastcall *)(void *, uint8_t);
        using MoveRequestDtor_t = void(__fastcall *)(void *);
        using MoveTargetCtor_t  = void *(__fastcall *)(void *, const void *, const float *);
        using MoveRequestFn_t   = void(__fastcall *)(uintptr_t, int *, const void *);
        using PerceptionOff_t   = void(__fastcall *)(uintptr_t);
        OperatorNew_t gOperatorNew           = nullptr;
        MoveRequestCtor_t gMoveRequestCtor   = nullptr;
        MoveRequestDtor_t gMoveRequestDtor   = nullptr;
        MoveTargetCtor_t gMoveTargetCtor     = nullptr;
        MoveRequestFn_t gMoveRequest         = nullptr;
        PerceptionOff_t gPerceptionOff       = nullptr;
        constexpr uintptr_t kTargetHolderVtableRva = 0x58DF998; // build-specific: Holder<MoveTarget>
        constexpr uintptr_t kAgentNpc              = 0x690;
        constexpr uintptr_t kNpcPerception         = 0x2848;
        constexpr uintptr_t kNpcMovement           = 0x27F8;
        constexpr size_t kMoveRequestSize          = 0x2550;

        bool HasLocomotion();

        // Switches the NPC's perception off, so it never notices anyone (no combat, no fleeing).
        bool CallPerceptionOff(uintptr_t agent) {
            __try {
                const uintptr_t npc = *reinterpret_cast<const uintptr_t *>(agent + kAgentNpc);
                if (!npc || !gPerceptionOff) {
                    return false;
                }
                const uintptr_t perception = *reinterpret_cast<const uintptr_t *>(npc + kNpcPerception);
                if (!perception) {
                    return false;
                }
                *reinterpret_cast<uint8_t *>(perception + 0x58) = 0;
                gPerceptionOff(perception);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // One move order to a position at a speed (<= 0: the NPC's own), the way the game's follow
        // behaviour retargets: the position is first projected on the nav-mesh, which the position
        // target needs to count as valid (docs/re/locomotion.md section 9). Returns the request id,
        // -2 when the position is off the nav-mesh, 0 when the call faulted.
        alignas(16) uint8_t gMoveRequestBuffer[kMoveRequestSize]; // server thread only
        int CallMoveTo(uintptr_t agent, const float *position, float speed) {
            __try {
                const uintptr_t movement = *reinterpret_cast<const uintptr_t *>(agent + kAgentMovement);
                if (!movement) {
                    return 0;
                }
                const uintptr_t npc = *reinterpret_cast<const uintptr_t *>(agent + kAgentNpc);
                if (!npc) {
                    return 0;
                }
                struct {
                    float x, y, z;
                    uint32_t navA, navB;
                } navPos {0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 0xFFFFFFFFu};
                using NavType_t      = uint64_t(__fastcall *)(uintptr_t);
                using NavProject_t   = bool(__fastcall *)(uintptr_t, void *, const float *, uint64_t, int, int, void *);
                const auto navType   = reinterpret_cast<NavType_t>((*reinterpret_cast<void ***>(agent))[0x2A0 / sizeof(void *)])(agent);
                const uintptr_t navq = npc + 0x370;
                const auto project   = reinterpret_cast<NavProject_t>((*reinterpret_cast<void ***>(navq))[0x30 / sizeof(void *)]);
                if (!project(navq, &navPos, position, navType, 0, 0, nullptr) || navPos.navA == 0xFFFFFFFFu) {
                    return -2;
                }
                uint8_t *request = gMoveRequestBuffer;
                gMoveRequestCtor(request, 0);
                const float noFacing[3] {0.0f, 0.0f, 0.0f};
                auto *target = static_cast<uint8_t *>(gMoveTargetCtor(gOperatorNew(0x60), &navPos, noFacing));
                if (speed > 0.0f) {
                    *reinterpret_cast<float *>(target + 0x4C) = speed;
                    target[0x50]                              = 1;
                }
                auto **holder = static_cast<void **>(gOperatorNew(0x18));
                holder[0]     = reinterpret_cast<void *>(gBase + kTargetHolderVtableRva);
                *reinterpret_cast<int32_t *>(&holder[1]) = 1;
                holder[2]                                = target;
                ++*reinterpret_cast<int32_t *>(target + 8);
                *reinterpret_cast<void **>(request + 0x23A0) = holder;
                int id = 0;
                gMoveRequest(movement, &id, request);
                gMoveRequestDtor(request);
                return id ? id : -1;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        // --- The locked MoveTo action (docs/re/locomotion.md section 3): the behaviour tree can
        // neither interrupt it nor start actions of its own while it runs, and it is retargeted in
        // place. ---

        // Move orders (the character walks to the player with its own locomotion) or exact
        // placement every tick (stuck to the player, sliding without a walk animation).
        std::atomic_bool gExactPlacement {true};

        struct NavPos {
            float x, y, z;
            uint32_t navA, navB;
        };
        using PushMoveTo_t                 = uintptr_t(__fastcall *)(uintptr_t, const void *, bool);
        using Release_t                    = void(__fastcall *)(uintptr_t);
        PushMoveTo_t gPushMoveTo           = nullptr;
        Release_t gRelease                 = nullptr;
        constexpr uintptr_t kNpcActions    = 0x2890;
        constexpr uintptr_t kActionState   = 0x24; // 2 just created, 3 running, 0/1 finished
        constexpr uintptr_t kActionLocked  = 0x37;
        constexpr uintptr_t kActionResubmit = 0x6C;
        constexpr uintptr_t kTargetNavPos  = 0x20; // x, y, z, navA, navB
        constexpr uintptr_t kTargetSpeed   = 0x4C;

        // The position snapped onto the nav-mesh; false when it is off the mesh.
        bool ProjectNav(uintptr_t agent, const float *position, NavPos *out) {
            __try {
                const uintptr_t npc = *reinterpret_cast<const uintptr_t *>(agent + kAgentNpc);
                if (!npc) {
                    return false;
                }
                *out = {0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 0xFFFFFFFFu};
                using NavType_t      = uint64_t(__fastcall *)(uintptr_t);
                using NavProject_t   = bool(__fastcall *)(uintptr_t, void *, const float *, uint64_t, int, int, void *);
                const auto navType   = reinterpret_cast<NavType_t>((*reinterpret_cast<void ***>(agent))[0x2A0 / sizeof(void *)])(agent);
                const uintptr_t navq = npc + 0x370;
                const auto project   = reinterpret_cast<NavProject_t>((*reinterpret_cast<void ***>(navq))[0x30 / sizeof(void *)]);
                return project(navq, out, position, navType, 0, 0, nullptr) && out->navA != 0xFFFFFFFFu;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Placement that leaves the move request running (what the game's path follower does
        // mid-request, docs/re/player_state.md section 0): position, heading, then the animation
        // side's copy of the matrix.
        using SetPosition_t  = void(__fastcall *)(uintptr_t, const float *);
        using SetHeading_t   = void(__fastcall *)(uintptr_t, float);
        using SyncMatrix_t   = void(__fastcall *)(uintptr_t, uintptr_t);
        SetPosition_t gSetPosition = nullptr;
        SetHeading_t gSetHeading   = nullptr;
        SyncMatrix_t gSyncMatrix   = nullptr;

        // Also moves the path follower's own pose (movement component +0x248 position, +0x254
        // heading): while a move request runs, the follower puts the agent back on that pose every
        // tick, which undid the placement as soon as its path parted from the player's.
        bool CallPlace(uintptr_t agent, const float *position, const float *heading) {
            __try {
                gSetPosition(agent, position);
                if (heading) {
                    gSetHeading(agent, *heading);
                }
                const uintptr_t movement = *reinterpret_cast<const uintptr_t *>(agent + kAgentMovement);
                if (movement) {
                    std::memcpy(reinterpret_cast<void *>(movement + 0x248), position, sizeof(float) * 3);
                    if (heading) {
                        *reinterpret_cast<float *>(movement + 0x254) = *heading;
                    }
                }
                const uintptr_t anim = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t pose = anim ? *reinterpret_cast<const uintptr_t *>(anim + 0x28) : 0;
                if (pose) {
                    gSyncMatrix(pose, agent + 0x40);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // An entity's position and heading, and its animation matrix, without the movement component.
        bool CallPlaceEntity(uintptr_t entity, const float *position, float heading) {
            __try {
                gSetPosition(entity, position);
                gSetHeading(entity, heading);
                const uintptr_t anim = *reinterpret_cast<const uintptr_t *>(entity + 0x1A8);
                const uintptr_t pose = anim ? *reinterpret_cast<const uintptr_t *>(anim + 0x28) : 0;
                if (pose) {
                    gSyncMatrix(pose, entity + 0x40);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Diagnostic: the projection's raw result, and its result from a metre above and below.
        struct ProjectionProbe {
            int result     = -9; // 1 true, 0 false, -3 faulted
            uint32_t navA  = 0;
            float snapped  = 0.0f;
        };
        ProjectionProbe ProbeNav(uintptr_t agent, const float *position) {
            ProjectionProbe probe;
            __try {
                const uintptr_t npc = *reinterpret_cast<const uintptr_t *>(agent + kAgentNpc);
                NavPos out {0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 0xFFFFFFFFu};
                using NavType_t      = uint64_t(__fastcall *)(uintptr_t);
                using NavProject_t   = bool(__fastcall *)(uintptr_t, void *, const float *, uint64_t, int, int, void *);
                const auto navType   = reinterpret_cast<NavType_t>((*reinterpret_cast<void ***>(agent))[0x2A0 / sizeof(void *)])(agent);
                const uintptr_t navq = npc + 0x370;
                const auto project   = reinterpret_cast<NavProject_t>((*reinterpret_cast<void ***>(navq))[0x30 / sizeof(void *)]);
                probe.result         = project(navq, &out, position, navType, 0, 0, nullptr) ? 1 : 0;
                probe.navA           = out.navA;
                probe.snapped        = out.y;
            }
            __except (AVATARMP_EXCEPT) {
                probe.result = -3;
            }
            return probe;
        }

        // The desired speed (+0x4C/+0x50) and the speed cap (+0x44/+0x48, docs/re/player_state.md
        // section 0): without the cap the motion pattern's walking speed limits the character.
        void SetTargetSpeed(uint8_t *target, float speed) {
            const float wanted                                 = speed > 0.0f ? speed : 0.0f;
            *reinterpret_cast<float *>(target + kTargetSpeed)  = wanted;
            target[0x50]                                       = speed > 0.0f ? 1 : 0;
            *reinterpret_cast<float *>(target + 0x44)          = wanted;
            target[0x48]                                       = speed > 0.0f ? 1 : 0;
        }

        // Pushes a locked MoveTo action to a projected position. Keeps a reference on the action and
        // on its target; false when the call faulted or the controller refused it.
        bool CallPushMoveTo(uintptr_t agent, const NavPos *navPos, float speed, uintptr_t *action, uintptr_t *target, const float *facing = nullptr) {
            __try {
                const uintptr_t npc = *reinterpret_cast<const uintptr_t *>(agent + kAgentNpc);
                const uintptr_t ctl = npc ? *reinterpret_cast<const uintptr_t *>(npc + kNpcActions) : 0;
                if (!ctl) {
                    return false;
                }
                uint8_t *request = gMoveRequestBuffer;
                gMoveRequestCtor(request, 0);
                const float noFacing[3] {0.0f, 0.0f, 0.0f};
                // The direction to end facing (target +0x34; zero: none).
                auto *made = static_cast<uint8_t *>(gMoveTargetCtor(gOperatorNew(0x60), navPos, facing ? facing : noFacing));
                SetTargetSpeed(made, speed);
                // Lets an explicit speed past the motion pattern's walking cap (what the game's own
                // move orders set for speeds over 0.5).
                request[0x23A9] = speed > 0.5f ? 1 : 0;
                auto **holder = static_cast<void **>(gOperatorNew(0x18));
                holder[0]     = reinterpret_cast<void *>(gBase + kTargetHolderVtableRva);
                *reinterpret_cast<int32_t *>(&holder[1]) = 1;
                holder[2]                                = made;
                ++*reinterpret_cast<int32_t *>(made + 8);
                *reinterpret_cast<void **>(request + 0x23A0) = holder;
                const uintptr_t pushed = gPushMoveTo(ctl, request, true);
                if (pushed) {
                    _InterlockedIncrement(reinterpret_cast<volatile long *>(pushed + 8));
                    _InterlockedIncrement(reinterpret_cast<volatile long *>(made + 8));
                    *reinterpret_cast<uint8_t *>(pushed + kActionLocked) = 1;
                }
                gMoveRequestDtor(request);
                *action = pushed;
                *target = pushed ? reinterpret_cast<uintptr_t>(made) : 0;
                return pushed != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Moves a running action's destination; it resubmits on its next update.
        bool CallRetarget(uintptr_t action, uintptr_t target, const NavPos *navPos, float speed, const float *facing = nullptr) {
            __try {
                std::memcpy(reinterpret_cast<void *>(target + kTargetNavPos), navPos, sizeof(NavPos));
                if (facing) {
                    std::memcpy(reinterpret_cast<void *>(target + 0x34), facing, 12);
                }
                SetTargetSpeed(reinterpret_cast<uint8_t *>(target), speed);
                // The action resubmits its own copies of the request: they get the uncapped flag too.
                const auto *requests = *reinterpret_cast<uint8_t *const *>(action + 0x58);
                const uint32_t count = *reinterpret_cast<const uint32_t *>(action + 0x60);
                for (uint32_t i = 0; requests && i < count && i < 4; ++i) {
                    const_cast<uint8_t *>(requests)[i * kMoveRequestSize + 0x23A9] = speed > 0.5f ? 1 : 0;
                }
                *reinterpret_cast<uint8_t *>(action + kActionResubmit) = 1;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ActionRunning(uintptr_t action) {
            uint32_t state = 0;
            return action && ReadU32(action + kActionState, &state) && state >= 2;
        }

        // Unlocks the action and drops our references.
        void CallReleaseAction(uintptr_t action, uintptr_t target) {
            __try {
                if (action) {
                    *reinterpret_cast<uint8_t *>(action + kActionLocked) = 0;
                    gRelease(action);
                }
                if (target) {
                    gRelease(target);
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        bool HasLocomotion() {
            return gOperatorNew && gMoveRequestCtor && gMoveRequestDtor && gMoveTargetCtor && gPushMoveTo && gRelease;
        }

        bool ReadPosition(uintptr_t agent, float *out) {
            __try {
                std::memcpy(out, reinterpret_cast<const void *>(agent + kEntityPosition), sizeof(float) * 3);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        float Horizontal(const float *a, const float *b) {
            const float dx = a[0] - b[0], dz = a[2] - b[2];
            return std::sqrt(dx * dx + dz * dz);
        }

        std::vector<RemotePlayerPose> gRemotePoses; // written by the client, under gRequestMutex
        std::vector<Puppet> gPuppets;               // server thread only
        std::vector<std::pair<uint64_t, PuppetStats>> gStats; // published each second (gRequestMutex)
        uintptr_t gPuppetManager = 0;               // the spawn manager the puppets belong to

        uintptr_t AgentOf(uintptr_t record) {
            uintptr_t handle = 0, agent = 0;
            if (record && ReadPointer(record + kRecordAgentHandle, &handle) && handle) {
                ReadPointer(handle + kHandleEntity, &agent);
            }
            return agent;
        }

        // The movement component's teleport (vtable +0xC8, docs/re/player.md 3). Guarded.
        bool CallTeleport(uintptr_t agent, const float *position, float heading) {
            __try {
                const uintptr_t movement = *reinterpret_cast<const uintptr_t *>(agent + kAgentMovement);
                if (!movement) {
                    return false;
                }
                const auto teleport = reinterpret_cast<Teleport_t>((*reinterpret_cast<void ***>(movement))[kTeleportSlot]);
                teleport(movement, position, heading);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        std::atomic_size_t gRemoteCount {0};

        // Moves a remote player's character towards the player's pose with its own locomotion:
        // a move order whenever the player moved on, a teleport when it fell far behind.
        void DrivePuppet(Puppet &puppet, uintptr_t agent, const RemotePlayerPose &pose) {
            const ULONGLONG now = GetTickCount64();
            if (!puppet.prepared) {
                puppet.prepared = true;
                uintptr_t npc = 0, npcMovement = 0, movement = 0;
                ReadPointer(agent + kAgentNpc, &npc);
                if (npc) {
                    ReadPointer(npc + kNpcMovement, &npcMovement);
                }
                ReadPointer(agent + kAgentMovement, &movement);
                Core::Trace("puppets: agent %p, npc %p, movement %p (npc's %p: %s), perception off: %s", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(npc), reinterpret_cast<void *>(movement),
                    reinterpret_cast<void *>(npcMovement), movement == npcMovement ? "same" : "DIFFERENT", CallPerceptionOff(agent) ? "yes" : "no");
            }

            // The remote player's speed, from its last two distinct poses.
            if (Horizontal(pose.position, puppet.lastPose) > 0.01f || !puppet.lastPoseAt) {
                if (puppet.lastPoseAt) {
                    const float seconds = static_cast<float>(now - puppet.lastPoseAt) / 1000.0f;
                    if (seconds > 0.0f) {
                        puppet.speed = puppet.speed * 0.5f + 0.5f * (Horizontal(pose.position, puppet.lastPose) / seconds);
                    }
                }
                std::memcpy(puppet.lastPose, pose.position, sizeof(puppet.lastPose));
                puppet.lastPoseAt = now;
            }
            else if (now - puppet.lastPoseAt > 300) {
                puppet.speed = 0.0f;
            }

            float where[3] {};
            const bool located = ReadPosition(agent, where);
            if (located && puppet.placedAt) {
                const float dx = where[0] - pose.position[0], dy = where[1] - pose.position[1], dz = where[2] - pose.position[2];
                const float error = std::sqrt(dx * dx + dy * dy + dz * dz);
                puppet.errorSum += error;
                puppet.errorMax = std::max(puppet.errorMax, error);
                ++puppet.samples;
                // Moved by the game away from where it was placed last tick.
                const float px = where[0] - puppet.placed[0], py = where[1] - puppet.placed[1], pz = where[2] - puppet.placed[2];
                if (std::sqrt(px * px + py * py + pz * pz) > 1.0f) {
                    ++puppet.jumps;
                }
            }
            if (now - puppet.statsAt >= 1000 && puppet.samples) {
                PuppetStats stats;
                stats.errorMean = puppet.errorSum / static_cast<float>(puppet.samples);
                stats.errorMax  = puppet.errorMax;
                stats.jumps     = puppet.jumps;
                puppet.errorSum = puppet.errorMax = 0.0f;
                puppet.samples  = 0;
                puppet.statsAt  = now;
                std::lock_guard lock(gRequestMutex);
                bool found = false;
                for (auto &[id, published] : gStats) {
                    if (id == puppet.playerId) {
                        published = stats;
                        found     = true;
                    }
                }
                if (!found) {
                    gStats.emplace_back(puppet.playerId, stats);
                }
            }
            // Once a second: where the character is against where it should be, and what the
            // nav-mesh projection says about both.
            if (now - puppet.reportedAt >= 1000 && located) {
                puppet.reportedAt          = now;
                const ProjectionProbe self = ProbeNav(agent, where);
                const ProjectionProbe goal = ProbeNav(agent, pose.position);
                const float above[3] {pose.position[0], pose.position[1] + 1.0f, pose.position[2]};
                const ProjectionProbe high = ProbeNav(agent, above);
                const float moved = puppet.lastWhereAt ? Horizontal(where, puppet.lastWhere) / (static_cast<float>(now - puppet.lastWhereAt) / 1000.0f) : 0.0f;
                std::memcpy(puppet.lastWhere, where, sizeof(puppet.lastWhere));
                puppet.lastWhereAt = now;
                Core::Trace("puppet %llu: at %.1f %.1f %.1f, pose %.1f %.1f %.1f (%.1f m apart); player %.1f m/s, character %.1f m/s; project self %d, pose %d; action %p",
                    static_cast<unsigned long long>(puppet.playerId), where[0], where[1], where[2], pose.position[0], pose.position[1], pose.position[2], Horizontal(where, pose.position), puppet.speed, moved, self.result,
                    goal.result, reinterpret_cast<void *>(puppet.action));
                (void)high;
            }
            // The character stands exactly where the server says the player is. Move orders give it
            // its walk but trail the player by metres (the game's NPC locomotion caps its speed and
            // reacts late), so they stay off until the animation can be driven separately.
            if (gExactPlacement.load(std::memory_order_relaxed)) {
                if (puppet.action) {
                    CallReleaseAction(puppet.action, puppet.target);
                    puppet.action = puppet.target = 0;
                }
                // The client places what it shows itself, every frame (puppet_animation.cpp): the
                // game's own copy here only has to follow, a few times a second, for collisions and
                // streaming around it.
                const bool due = now - puppet.placedAt >= 200 || Horizontal(where, pose.position) > 3.0f;
                if (!puppet.hasOrder || (due && (Horizontal(where, pose.position) > 0.01f || std::fabs(where[1] - pose.position[1]) > 0.01f))) {
                    CallTeleport(agent, pose.position, pose.heading);
                    puppet.hasOrder = true;
                    puppet.placedAt = now;
                }
                else {
                    uint32_t headingBits = 0;
                    float heading        = 0.0f;
                    if (ReadU32(agent + 0xA0, &headingBits)) {
                        std::memcpy(&heading, &headingBits, sizeof(heading));
                        if (due && std::fabs(std::remainder(pose.heading - heading, 6.2831853f)) > 0.01f) {
                            CallTeleport(agent, pose.position, pose.heading);
                            puppet.placedAt = now;
                        }
                    }
                }
                return;
            }
            const bool canPlace = gSetPosition && gSetHeading && gSyncMatrix;
            if (!located || !HasLocomotion() || (!canPlace && Horizontal(where, pose.position) > 15.0f)) {
                CallTeleport(agent, pose.position, pose.heading);
                puppet.hasOrder = false;
                return;
            }
            // Exactly where the server says: placed every tick without stopping the walk, which only
            // drives the animation from here on.
            const bool placing = canPlace;
            if (placing) {
                // Eased towards the latest pose (about a tenth of a second behind it), so the
                // character glides between network updates instead of stepping from one to the next.
                const float seconds = puppet.placedAt ? std::min(static_cast<float>(now - puppet.placedAt) / 1000.0f, 0.1f) : 0.1f;
                const float follow  = 1.0f - std::exp(-seconds / 0.08f);
                if (!puppet.placedAt) {
                    std::memcpy(puppet.placed, where, sizeof(puppet.placed));
                }
                const float before[3] {puppet.placed[0], puppet.placed[1], puppet.placed[2]};
                for (int i = 0; i < 3; ++i) {
                    puppet.placed[i] += (pose.position[i] - puppet.placed[i]) * follow;
                }
                // A placement step longer than sprinting could cover is a jump too (the pose leapt).
                if (Horizontal(before, puppet.placed) > std::max(1.0f, 12.0f * seconds)) {
                    ++puppet.jumps;
                }
                puppet.placedAt = now;
                static bool reported = false;
                const float *heading = puppet.speed < 0.2f ? &pose.heading : nullptr;
                if (!CallPlace(agent, puppet.placed, heading) && !reported) {
                    reported = true;
                    Core::Trace("puppets: placing agent %p faulted", reinterpret_cast<void *>(agent));
                }
                std::memcpy(where, puppet.placed, sizeof(where));
            }

            // A finished action (arrived, failed, or the game ended it) is let go of.
            if (puppet.action && !ActionRunning(puppet.action)) {
                CallReleaseAction(puppet.action, puppet.target);
                puppet.action = puppet.target = 0;
                puppet.hasOrder              = false;
            }
            const bool moved   = !puppet.hasOrder || (Horizontal(pose.position, puppet.ordered) > 0.3f && now - puppet.orderedAt >= 200);
            const bool refresh = Horizontal(where, pose.position) > 1.0f && now - puppet.orderedAt > 1000;
            if (moved || refresh) {
                // The player's own speed, plus enough to make up the distance the character is behind.
                const float behind = Horizontal(where, pose.position);
                float speed        = puppet.speed > 0.2f ? puppet.speed : 0.0f;
                if (behind > 1.5f) {
                    speed = std::max(speed, 1.5f) + 0.6f * (behind - 1.5f);
                }
                speed = speed > 0.0f ? std::clamp(speed, 1.2f, 9.0f) : 0.0f;
                NavPos navPos {};
                const char *what = "";
                // A destination 0.4 s ahead along the player's way, so the walk does not wind
                // down between updates: the placement above keeps the character where it belongs.
                float goal[3] {pose.position[0], pose.position[1], pose.position[2]};
                const float step = Horizontal(pose.position, puppet.previousPose);
                if (placing && puppet.speed > 0.2f && step > 0.01f) {
                    const float lead = puppet.speed * 0.4f / step;
                    goal[0] += (pose.position[0] - puppet.previousPose[0]) * lead;
                    goal[2] += (pose.position[2] - puppet.previousPose[2]) * lead;
                }
                if (!ProjectNav(agent, goal, &navPos)) {
                    // Off the nav-mesh (a branch, a ledge): no walk to give, the placement alone
                    // keeps the character there.
                    what = placing ? "off the nav-mesh, placed only" : (CallTeleport(agent, pose.position, pose.heading) ? "off the nav-mesh, teleported" : "off the nav-mesh, teleport FAILED");
                }
                else if (puppet.action) {
                    what = CallRetarget(puppet.action, puppet.target, &navPos, speed) ? "retargeted" : "retarget FAULTED";
                }
                else {
                    what = CallPushMoveTo(agent, &navPos, speed, &puppet.action, &puppet.target) ? "pushed" : "push FAILED";
                }
                static int traced = 0;
                if (traced < 20) {
                    ++traced;
                    uint32_t state = 0;
                    if (puppet.action) {
                        ReadU32(puppet.action + kActionState, &state);
                    }
                    Core::Trace("puppets: to %.1f %.1f %.1f at %.1f m/s (%.1f m away): %s, action %p state %u", pose.position[0], pose.position[1], pose.position[2], speed, Horizontal(where, pose.position), what,
                        reinterpret_cast<void *>(puppet.action), state);
                }
                std::memcpy(puppet.ordered, pose.position, sizeof(puppet.ordered));
                std::memcpy(puppet.previousPose, puppet.ordered, sizeof(puppet.previousPose));
                puppet.orderedAt = now;
                puppet.hasOrder  = puppet.action != 0;
                return;
            }
            // Standing where the player stands: turning on the spot is a snap to its heading.
            uint32_t headingBits = 0;
            if (puppet.speed == 0.0f && Horizontal(where, pose.position) < 0.5f && ReadU32(agent + 0xA0, &headingBits)) {
                float heading = 0.0f;
                std::memcpy(&heading, &headingBits, sizeof(heading));
                const float turn = std::remainder(pose.heading - heading, 6.2831853f);
                if (std::fabs(turn) > 0.35f && !canPlace) {
                    CallTeleport(agent, where, pose.heading);
                }
            }
        }

        void UpdatePuppets() {
            // Nobody to show and nothing shown: the server tick goes on untouched.
            if (gRemoteCount.load(std::memory_order_relaxed) == 0 && gPuppets.empty()) {
                return;
            }
            std::vector<RemotePlayerPose> poses;
            std::string wanted;
            {
                std::lock_guard lock(gRequestMutex);
                poses  = gRemotePoses;
                wanted = gNpcConfigName;
            }
            const uintptr_t manager = CurrentSpawnManager();
            if (manager != gPuppetManager) {
                // A new world (or none): the old records went with the old one.
                if (!gPuppets.empty()) {
                    Core::Trace("puppets: spawn manager changed, %zu dropped", gPuppets.size());
                }
                gPuppets.clear();
                gPuppetManager = manager;
            }
            if (!manager || !gSpawnNPC || !gDespawnGroup) {
                return;
            }
            for (auto &puppet : gPuppets) {
                puppet.seen = false;
            }
            for (const auto &pose : poses) {
                Puppet *puppet = nullptr;
                for (auto &candidate : gPuppets) {
                    if (candidate.playerId == pose.playerId) {
                        puppet = &candidate;
                    }
                }
                if (!puppet) {
                    const uintptr_t config = FindConfig(wanted.c_str());
                    uint32_t faction       = 0;
                    if (config) {
                        ReadU32(config + kConfigFaction, &faction);
                    }
                    uintptr_t record = 0;
                    const bool ok    = config && CallSpawn(manager, config, pose.position, pose.heading, static_cast<int>(faction), &record);
                    Core::Trace("puppets: player %llu as %s (%p): %s, record %p", static_cast<unsigned long long>(pose.playerId), wanted.c_str(), reinterpret_cast<void *>(config), !config ? "NO CONFIG" : (ok ? "spawned" : "CRASHED (caught)"),
                        reinterpret_cast<void *>(record));
                    Puppet added;
                    added.playerId = pose.playerId;
                    added.record   = ok ? record : 0;
                    if (added.record) {
                        ReadPointer(record + kRecordGroup, reinterpret_cast<uintptr_t *>(&added.group[0]));
                        ReadPointer(record + kRecordGroup + 8, reinterpret_cast<uintptr_t *>(&added.group[1]));
                    }
                    gPuppets.push_back(added);
                    puppet = &gPuppets.back();
                }
                puppet->seen = true;
                if (const uintptr_t agent = AgentOf(puppet->record)) {
                    DrivePuppet(*puppet, agent, pose);
                }
            }
            // Players gone: their characters go too.
            for (auto it = gPuppets.begin(); it != gPuppets.end();) {
                if (it->seen) {
                    ++it;
                    continue;
                }
                CallReleaseAction(it->action, it->target);
                if (it->record) {
                    const bool ok = CallDespawn(manager, it->group);
                    Core::Trace("puppets: player %llu left, character removed: %s", static_cast<unsigned long long>(it->playerId), ok ? "yes" : "CRASHED (caught)");
                }
                it = gPuppets.erase(it);
            }
        }

        // --- The server's world rules (Shared::RPC::GameRules; docs/re/world.md 1, world_control.md) ---
        std::atomic<float> gRuleHour {-1.0f};
        std::atomic_bool gRuleFrozen {false};
        std::atomic_bool gRuleAmbient {true};
        std::atomic<int> gRuleVersion {0};
        int gAppliedVersion       = 0;
        ULONGLONG gAmbientCheckAt = 0;

        // The playing world: the one spawn managers are built for (its clock and population).
        uintptr_t PlayingWorld() {
            return gLastSpawnManagerWorld.load();
        }

        // Clock::SetTime(clock, real ms of the day, freeze after, &mode 0 instant), on the clock at
        // world+0x2A0 (vtable checked: 0x145AA8128).
        bool SetWorldTime(uintptr_t world, float hour, bool frozen) {
            __try {
                const uintptr_t clock = *reinterpret_cast<const uintptr_t *>(world + 0x2A0);
                if (!clock || *reinterpret_cast<const uintptr_t *>(clock) != gBase + 0x5AA8128) {
                    return false;
                }
                using SetTime_t      = void(__fastcall *)(uintptr_t, uint32_t, bool, const int *);
                const int instant    = 0;
                const auto realMs    = static_cast<uint32_t>(hour * 3600000.0f);
                reinterpret_cast<SetTime_t>(gBase + 0x1269780)(clock, realMs > 86400000u ? 0u : realMs, frozen, &instant);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The clock's time of day in hours (vfunc +0x28) and whether it is frozen (+0x40), or false.
        bool ReadWorldTime(uintptr_t world, float *hour, bool *frozen) {
            __try {
                const uintptr_t clock = *reinterpret_cast<const uintptr_t *>(world + 0x2A0);
                if (!clock || *reinterpret_cast<const uintptr_t *>(clock) != gBase + 0x5AA8128) {
                    return false;
                }
                void **vt = *reinterpret_cast<void ***>(clock);
                *hour     = reinterpret_cast<float(__fastcall *)(uintptr_t)>(vt[0x28 / 8])(clock);
                *frozen   = reinterpret_cast<bool(__fastcall *)(uintptr_t)>(vt[0x40 / 8])(clock);
                return *hour >= 0.0f && *hour <= 24.0f;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The shared clock (Shared::RPC::WorldTime): the time to follow, and ours as last read.
        std::atomic<float> gSyncHour {-1.0f};
        std::atomic_bool gSyncFrozen {false};
        std::atomic<int> gSyncVersion {0};
        int gSyncApplied = 0;
        std::atomic<float> gLastHour {-1.0f};

        // Server thread: our time read; set to the one followed when it is more than 3 game minutes
        // off (the games run their days alike, so rarely), or frozen differently.
        void FollowWorldTime(uintptr_t world) {
            float hour  = -1.0f;
            bool frozen = false;
            if (!ReadWorldTime(world, &hour, &frozen)) {
                return;
            }
            gLastHour         = hour;
            const int version = gSyncVersion.load();
            if (version == gSyncApplied) {
                return;
            }
            gSyncApplied       = version;
            const float wanted = gSyncHour.load();
            const bool freeze  = gSyncFrozen.load();
            if (wanted < 0.0f) {
                return;
            }
            float off = std::fabs(wanted - hour);
            off       = std::min(off, 24.0f - off);
            if (off > 0.05f || frozen != freeze) {
                const bool done = SetWorldTime(world, wanted, freeze);
                Core::Trace("world: time %.2f h -> %.2f h%s (shared clock, %.2f h off): %s", hour, wanted, freeze ? " frozen" : "", off, done ? "set" : "FAILED");
            }
        }

        // --- Weather (docs/re/world.md 1c): wm = *(world+0x370), per area a state machine at +0x100,
        // its states at *(area+0x140) ({0x50-byte entries, int id at +0}, count), the current one
        // **(area+0x148), the lock mode at +0x154 (2 locked). ---
        constexpr uintptr_t kWorldWeather   = 0x370;
        constexpr uintptr_t kSetWeatherRva  = 0xD737F0; // WeatherState::SetTarget(sm, &id, ms, &changeType, bool, bool)
        std::atomic<int> gWeatherState {-1}; // -1: none said yet; 0: free
        std::atomic_bool gWeatherImmediate {true};
        std::atomic<int> gWeatherVersion {0};
        int gWeatherApplied      = 0;
        bool gWeatherLocked      = false;
        ULONGLONG gWeatherCheckAt = 0;

        // One area: 1 set (or already in it), 0 the state is not one of its own, -1 unreadable.
        int ApplyAreaWeather(uintptr_t area, int state, bool immediate) {
            __try {
                const uintptr_t data = *reinterpret_cast<const uintptr_t *>(area + 0x140);
                if (!data) {
                    return -1;
                }
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(data);
                const uint32_t count    = *reinterpret_cast<const uint32_t *>(data + 8);
                bool has                = false;
                for (uint32_t i = 0; entries && i < count && i < 32; ++i) {
                    has = has || *reinterpret_cast<const int *>(entries + i * 0x50) == state;
                }
                auto *lock = reinterpret_cast<int *>(area + 0x154);
                if (state == 0) {
                    *lock = 0;
                    return 1;
                }
                if (!has) {
                    return 0;
                }
                const auto *current = *reinterpret_cast<const int *const *>(area + 0x148);
                if (!current || *current != state) {
                    // Always immediate (3): a blended change (2) moved the state id but the sky and the
                    // rain never followed (2026-11-29), and the next look found the id already set.
                    (void)immediate;
                    int id = state, type = 3;
                    using SetTarget_t = void(__fastcall *)(uintptr_t, const int *, int, const int *, bool, bool);
                    reinterpret_cast<SetTarget_t>(gBase + kSetWeatherRva)(area + 0x100, &id, 0, &type, false, false);
                }
                *lock = 2;
                return 1;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }

        // Every weather area of the world (the default one, the regions, the override volumes).
        void FollowWorldWeather(uintptr_t world) {
            const int state = gWeatherState.load();
            if (state < 0) {
                return;
            }
            const int version = gWeatherVersion.load();
            const ULONGLONG now = GetTickCount64();
            // Once per change, and every 3 s (areas streamed in later, the game's own scripts).
            if (version == gWeatherApplied && now - gWeatherCheckAt < 3000) {
                return;
            }
            if (state == 0 && !gWeatherLocked && version == gWeatherApplied) {
                return;
            }
            gWeatherCheckAt         = now;
            const bool fresh        = version != gWeatherApplied;
            gWeatherApplied         = version;
            const bool immediate    = gWeatherImmediate.load();
            uintptr_t wm = 0;
            if (!ReadPointer(world + kWorldWeather, &wm) || !wm) {
                return;
            }
            std::vector<uintptr_t> areas {wm + 0x10};
            uintptr_t list = 0, volumes = 0;
            uint32_t count = 0, volumeCount = 0;
            if (ReadPointer(wm, &list) && ReadU32(wm + 8, &count)) {
                for (uint32_t i = 0; list && i < count && i < 256; ++i) {
                    uintptr_t area = 0;
                    if (ReadPointer(list + i * 0x18 + 0x10, &area) && area) {
                        areas.push_back(area);
                    }
                }
            }
            if (ReadPointer(wm + 0x1C8, &volumes) && ReadU32(wm + 0x1D0, &volumeCount)) {
                for (uint32_t i = 0; volumes && i < volumeCount && i < 256; ++i) {
                    uintptr_t area = 0;
                    if (ReadPointer(volumes + i * 8, &area) && area) {
                        areas.push_back(area);
                    }
                }
            }
            int set = 0, foreign = 0, failed = 0;
            for (const uintptr_t area : areas) {
                const int r = ApplyAreaWeather(area, state, immediate || !fresh);
                set += r == 1;
                foreign += r == 0;
                failed += r < 0;
            }
            gWeatherLocked = state != 0;
            if (fresh) {
                Core::Trace("world: weather %d (%s) on %d areas, %d without that state, %d unreadable", state, immediate ? "immediate" : "blended", set, foreign, failed);
            }
        }

        // Ambient NPCs: *(*(world+0x178)+0xA0); Disable(amb, 0, 0) also removes those out (0x140AD4680),
        // Enable(amb) 0x140AD67E0; quests switch them back on (+0x1D6), so it is checked again.
        // The game's own AI spawning (-noaispawning, docs/re/world.md 5): a byte the server world
        // update reads before spawning anything (1 = on). Off while world_spawning is off
        // (core/test_switches.h): the server is to decide what the world holds
        // (docs/design/world_sync.md).
        constexpr uintptr_t kAiSpawningRva = 0x8DCE1D9;

        // The server's "world_population" (GameRules): "server" leaves the world to the server's NPCs.
        // Kept in AvatarMP/world_population.txt and read at Init: the rules come with the connection,
        // in the same second the world starts to load, and the game spawns from its first update.
        // Now a mask of the kinds let in (Shared::RPC::Population); the file holds it as a number, or
        // the old "native" (all) / "server" (none).
        std::atomic<uint8_t> gPopulation {Shared::RPC::Population::kAll};

        // The game's own population let in: neither the server's rule nor the test switch says no.
        bool WorldSpawningOn() {
            return Core::TestSwitches::gWorldSpawning.load(std::memory_order_relaxed) && gPopulation.load(std::memory_order_relaxed) != 0;
        }

        bool KindLetIn(uint8_t kind) {
            return Core::TestSwitches::gWorldSpawning.load(std::memory_order_relaxed) && (gPopulation.load(std::memory_order_relaxed) & kind) != 0;
        }

        uint8_t KindOfConfig(uintptr_t config) {
            using namespace Shared::RPC::Population;
            char name[128] {};
            if (!config || !ReadEngineString(config + kConfigName, name, sizeof(name))) {
                return kOther;
            }
            const auto starts = [&](const char *prefix) {
                return std::strncmp(name, prefix, std::strlen(prefix)) == 0;
            };
            return starts("wildlife_") ? kWildlife : starts("navi_") ? kNavi : starts("human_resistance") ? kResistance : starts("rda_") ? kRda : kOther;
        }

        std::string PopulationFile() {
            return Core::gProjectPath + "\\world_population.txt";
        }

        void ApplyAiSpawning() {
            const bool on   = WorldSpawningOn();
            auto *gate      = reinterpret_cast<volatile uint8_t *>(gBase + kAiSpawningRva);
            const uint8_t v = on ? 1 : 0;
            if (*gate != v) {
                *gate = v;
                Core::Trace("world: the game's AI spawning %s", on ? "on" : "off");
            }
        }

        bool SetAmbient(uintptr_t world, bool on, bool *changed) {
            __try {
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(world + 0x178);
                const uintptr_t amb    = holder ? *reinterpret_cast<const uintptr_t *>(holder + 0xA0) : 0;
                if (!amb) {
                    return false;
                }
                const bool enabled = *reinterpret_cast<const uint8_t *>(amb + 0x1D6) != 0;
                *changed           = enabled != on;
                if (enabled && !on) {
                    reinterpret_cast<void(__fastcall *)(uintptr_t, uint8_t, uint8_t)>(gBase + 0xAD4680)(amb, 0, 0);
                }
                else if (!enabled && on) {
                    reinterpret_cast<void(__fastcall *)(uintptr_t)>(gBase + 0xAD67E0)(amb);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // --- Quests (docs/re/freeroam_start.md 3): listed, and the running ones skipped the game's own
        // way (SkipQuest 0x140F46560), for a player still in the prologue. Session only: saving is
        // blocked. QS = *(world+0x3D8), quest DB = *(world+0x190) (entries +0x10 stride 0x18, the
        // state at +0x10 of each; count +0x18; state +0x60 UID, +0x1D0 data); instance by UID 0x140EB9EB0.
        std::atomic_bool gQuestDump {false}, gQuestSkip {false};

        int QuestsWork(uintptr_t world, bool skip, FILE *out) {
            int skipped = 0;
            // Prologues checked in place (SkipQuest, instance by UID).
            if (std::memcmp(reinterpret_cast<const void *>(gBase + 0xF46560), "\x48\x89\x5C\x24\x18\x57\x48\x83\xEC\x20\x49\x8B\xD8\xE8", 14) != 0
                || std::memcmp(reinterpret_cast<const void *>(gBase + 0xEB9EB0), "\x48\x89\x5C\x24\x08\x48\x89\x7C\x24\x10\x44\x8B\x49\x38", 14) != 0) {
                return -3;
            }
            __try {
                const uintptr_t qs  = *reinterpret_cast<const uintptr_t *>(world + 0x3D8);
                const uintptr_t qdb = *reinterpret_cast<const uintptr_t *>(world + 0x190);
                if (!qs || !qdb) {
                    return -1;
                }
                using Instance_t   = uintptr_t(__fastcall *)(uintptr_t, const uint8_t *);
                using SkipQuest_t  = void(__fastcall *)(uintptr_t, const uint8_t *, const int *);
                const auto instance = reinterpret_cast<Instance_t>(gBase + 0xEB9EB0);
                const auto skipOne  = reinterpret_cast<SkipQuest_t>(gBase + 0xF46560);
                const uintptr_t arr = *reinterpret_cast<const uintptr_t *>(qdb + 0x10);
                const uint32_t n    = *reinterpret_cast<const uint32_t *>(qdb + 0x18);
                for (uint32_t i = 0; arr && i < n && i < 20000; ++i) {
                    const uintptr_t state = *reinterpret_cast<const uintptr_t *>(arr + i * 0x18 + 0x10);
                    if (!state) {
                        continue;
                    }
                    const auto uid      = reinterpret_cast<const uint8_t *>(state + 0x60);
                    const uintptr_t ins = instance(qs, uid);
                    const int running   = ins ? *reinterpret_cast<const int *>(ins + 0x60) : -1;
                    if (out) {
                        std::fprintf(out, "%5u %016llx%016llx data %p blocking %u instance %p state %d\n", i, *reinterpret_cast<const unsigned long long *>(uid), *reinterpret_cast<const unsigned long long *>(uid + 8),
                            reinterpret_cast<void *>(*reinterpret_cast<const uintptr_t *>(state + 0x1D0)), *reinterpret_cast<const uint8_t *>(state + 0x1F9), reinterpret_cast<void *>(ins), running);
                    }
                    // Running (an instance not already being skipped) and not blocking a skip.
                    if (skip && ins && running != 2 && !*reinterpret_cast<const uint8_t *>(state + 0x1F9)) {
                        const int all = -1;
                        skipOne(qs, uid, &all);
                        ++skipped;
                    }
                }
                return skipped;
            }
            __except (AVATARMP_EXCEPT) {
                return -2;
            }
        }

        void ProcessQuestRequests(uintptr_t world) {
            if (gQuestDump.exchange(false)) {
                const std::string path = Core::gProjectPath + "\\quests.txt";
                FILE *out              = nullptr;
                if (fopen_s(&out, path.c_str(), "w") == 0 && out) {
                    const int result = QuestsWork(world, false, out);
                    std::fclose(out);
                    Core::Trace("quests: listed in %s (%d)", path.c_str(), result);
                }
            }
            if (gQuestSkip.exchange(false)) {
                Core::Trace("quests: %d running quest(s) skipped", QuestsWork(world, true, nullptr));
            }
        }

        void ApplyWorldRules() {
            const uintptr_t world = PlayingWorld();
            if (!world) {
                return;
            }
            ProcessQuestRequests(world);
            FollowWorldTime(world);
            FollowWorldWeather(world);
            const int version = gRuleVersion.load();
            if (version != gAppliedVersion) {
                gAppliedVersion = version;
                const float hour = gRuleHour.load();
                if (hour >= 0.0f) {
                    Core::Trace("world: time set to %.2f h%s: %s", hour, gRuleFrozen.load() ? " (frozen)" : "", SetWorldTime(world, hour, gRuleFrozen.load()) ? "done" : "FAILED");
                }
                gAmbientCheckAt = 0;
            }
            ApplyAiSpawning();
            const ULONGLONG now = GetTickCount64();
            if (now - gAmbientCheckAt >= 5000) {
                gAmbientCheckAt = now;
                bool changed    = false;
                const bool wanted = gRuleAmbient.load() && KindLetIn(Shared::RPC::Population::kAmbient);
                const bool ok     = SetAmbient(world, wanted, &changed);
                if (changed || !ok) {
                    static int traces = 0;
                    if (traces++ < 10) {
                        Core::Trace("world: ambient NPCs %s: %s", wanted ? "on" : "off", ok ? "switched" : "FAILED");
                    }
                }
            }
        }

        // --- HUD (docs/re/world_control.md 1): the UI stack's "HideHUD" flag (0x10) answered as set
        // while the server hides the HUD (AnyHasFlags 0x142C1B060, TopHasFlags 0x142C746E0).
        std::atomic_bool gHideHud {false};
        using HasFlags_t = bool(__fastcall *)(uintptr_t, uint32_t);
        HasFlags_t AnyHasFlags_original = nullptr;
        HasFlags_t TopHasFlags_original = nullptr;

        bool __fastcall AnyHasFlags(uintptr_t stack, uint32_t mask) {
            if ((mask & 0x10u) && gHideHud.load(std::memory_order_relaxed)) {
                return true;
            }
            return AnyHasFlags_original(stack, mask);
        }

        bool __fastcall TopHasFlags(uintptr_t stack, uint32_t mask) {
            if ((mask & 0x10u) && gHideHud.load(std::memory_order_relaxed)) {
                return true;
            }
            return TopHasFlags_original(stack, mask);
        }

        // On the server thread, after the game's own tick.
        // The refused records' groups despawned (SpawnAgentForRecordHook), and how many refusals the
        // last 5 s saw (it should fall to the records that stream in).
        void DespawnRecordGroups() {
            std::set<std::pair<uint64_t, uint64_t>> groups;
            {
                std::lock_guard lock(gRefusedGroupsMutex);
                groups.swap(gRefusedGroups);
            }
            for (const auto &[a, b] : groups) {
                const uint64_t group[2] {a, b};
                DespawnNpcGroup(group);
            }
            static ULONGLONG reportedAt = 0;
            static uint32_t refusedThen = 0;
            const ULONGLONG now         = GetTickCount64();
            if (!reportedAt) {
                reportedAt  = now;
                refusedThen = gRefusedAgents.load();
            }
            if (now - reportedAt >= 5000) {
                const uint32_t refused = gRefusedAgents.load();
                if (refused != refusedThen) {
                    Core::Trace("world: %u record agents refused in the last %llu ms (%u in all)", refused - refusedThen, now - reportedAt, refused);
                }
                reportedAt  = now;
                refusedThen = refused;
            }
        }

        void UpdateActivityLoops();
        void UpdateHumanPlayer(uintptr_t worldOwner);

        // The props the game knows, to AvatarMP/props.txt once it has them (for the world editor's
        // users and the tests: a name to give SpawnProp).
        void DumpPropNames() {
            // The game loads its props as the world streams in (35 at first, 1,770 later): written
            // once the count has held for 10 s.
            static bool dumped        = false;
            static size_t lastCount   = 0;
            static ULONGLONG stableAt = 0;
            if (dumped) {
                return;
            }
            const auto names    = PropNames();
            const ULONGLONG now = GetTickCount64();
            if (names.empty() || names.size() != lastCount) {
                lastCount = names.size();
                stableAt  = now;
                return;
            }
            if (now - stableAt < 10000) {
                return;
            }
            dumped = true;
            if (FILE *file = nullptr; fopen_s(&file, (Core::gProjectPath + "\\props.txt").c_str(), "w") == 0 && file) {
                for (const auto &name : names) {
                    fprintf(file, "%s\n", name.c_str());
                }
                fclose(file);
            }
            Core::Trace("props: %zu prop names in props.txt", names.size());
        }

        void OnServerTick(uintptr_t worldOwner) {
            UpdateHumanPlayer(worldOwner);
            FormsServerTick(worldOwner);
            ApplyWorldRules();
            UpdateActivityLoops();
            DespawnRecordGroups();
            ProcessTestRequests();
            UpdatePuppets();
            ApplyEntityStateChanges(PlayingWorld());
            RetargetServerTick();
            DumpPropNames();
            static ULONGLONG lastReport = 0;
            const ULONGLONG now         = GetTickCount64();
            if (now - lastReport < 10000) {
                return;
            }
            lastReport = now;

            uintptr_t rogue = 0, world = 0, spawner = 0, spawnerWorld = 0;
            ReadPointer(worldOwner + kWorldOwnerRogueServer, &rogue);
            if (rogue) {
                ReadPointer(rogue + kRogueServerWorld, &world);
            }
            if (world) {
                ReadPointer(world + kWorldSpawnManager, &spawner);
            }
            if (spawner) {
                ReadPointer(spawner + kSpawnManagerWorld, &spawnerWorld);
            }
            Core::Trace("server tick: thread %lu, world owner %p, server %p, world %p, spawn manager %p (its world %p: %s)", GetCurrentThreadId(), reinterpret_cast<void *>(worldOwner), reinterpret_cast<void *>(rogue),
                reinterpret_cast<void *>(world), reinterpret_cast<void *>(spawner), reinterpret_cast<void *>(spawnerWorld), spawner && spawnerWorld == world ? "consistent" : "MISMATCH");
            DumpConfigDatabase();

            if (const uintptr_t manager = gLastSpawnManager.load()) {
                uintptr_t back = 0;
                ReadPointer(manager + kSpawnManagerWorld, &back);
                Core::Trace("server: last spawn manager built %p, world %p (now points at %p), the server's world is %p", reinterpret_cast<void *>(manager), reinterpret_cast<void *>(gLastSpawnManagerWorld.load()),
                    reinterpret_cast<void *>(back), reinterpret_cast<void *>(world));
            }


        }

        // Who runs after every server tick: the PlayerService (features/player/player_hooks.cpp).
        std::atomic<ServerTickListener> gServerTickListener {nullptr};

        void __fastcall WorldOwnerTick(uintptr_t worldOwner) {
            WorldOwnerTick_original(worldOwner);
            Core::ProfileScope scope(Core::ProfileSlot::ServerTick);
            OnServerTick(worldOwner);
            Core::LiveConsole::ServerTick(worldOwner);
            if (const auto listener = gServerTickListener.load()) {
                listener(worldOwner);
            }
        }
    } // namespace

    void SetServerTickListener(ServerTickListener listener) {
        gServerTickListener = listener;
    }

    bool InitServerWorld() {
        InitEntityStates();
        InitInventoryWatch();
        InitRelayProbe();
        InitOnFootForward();
        InitRetarget();
        Core::Trace("retarget: test entry SetRetargetFollow at %p (console: s call <it> npca me)", reinterpret_cast<void *>(&SetRetargetFollow));
        Core::Trace("retarget: test entry SetRetargetInstances at %p", reinterpret_cast<void *>(&SetRetargetInstances));
        Core::Trace("retarget: test entry SetRetargetTest at %p (console: call <it> <target> <source> f:<scale>)", reinterpret_cast<void *>(&SetRetargetTest));
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8D 4C");
        if (!target) {
            Core::Trace("server: WorldOwner::Tick pattern not found");
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&WorldOwnerTick), reinterpret_cast<void **>(&WorldOwnerTick_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("server: WorldOwner::Tick at %p hooked: %s (render thread %lu)", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no", GetCurrentThreadId());

        gSpawnNPC     = reinterpret_cast<SpawnNPC_t>(FindPattern("48 8B C4 55 53 48 8D A8 68 FF FF FF 48 81 EC 88 01 00 00 48 89 70"));
        gDespawnGroup = reinterpret_cast<DespawnGroup_t>(FindPattern("48 89 74 24 10 57 48 83 EC 20 48 8B F1 48 8B 49 28 E8"));
        Core::Trace("server: SpawnNPC at %p, DespawnGroup at %p", reinterpret_cast<void *>(gSpawnNPC), reinterpret_cast<void *>(gDespawnGroup));
        // The world's population through SpawnNPC (world_spawning, above); the player's own mount let
        // through (SpawnPlayerMount, checked by its first bytes: mov rax,rsp; mov [rax+8],rbx).
        if (gSpawnNPC && MH_CreateHook(reinterpret_cast<void *>(gSpawnNPC), reinterpret_cast<LPVOID>(&SpawnNPCHook), reinterpret_cast<void **>(&SpawnNPC_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(gSpawnNPC));
            const uintptr_t mountSpawn = gBase + 0xAD5290;
            const bool mountOk         = std::memcmp(reinterpret_cast<const void *>(mountSpawn), "\x48\x8B\xC4\x48\x89\x58\x08", 7) == 0
                                 && MH_CreateHook(reinterpret_cast<void *>(mountSpawn), reinterpret_cast<LPVOID>(&SpawnPlayerMountHook), reinterpret_cast<void **>(&SpawnPlayerMount_original)) == MH_OK
                                 && MH_EnableHook(reinterpret_cast<void *>(mountSpawn)) == MH_OK;
            Core::Trace("world: SpawnNPC hooked (the game's population follows world_spawning); the player's mount spawn %s", mountOk ? "let through" : "NOT hooked: refused with the rest");
            const uintptr_t agentForRecord = gBase + 0xF1E980;
            const bool agentsOk            = std::memcmp(reinterpret_cast<const void *>(agentForRecord), "\x48\x8B\xC4\x48\x89\x58\x18", 7) == 0
                                  && MH_CreateHook(reinterpret_cast<void *>(agentForRecord), reinterpret_cast<LPVOID>(&SpawnAgentForRecordHook), reinterpret_cast<void **>(&SpawnAgentForRecord_original)) == MH_OK
                                  && MH_EnableHook(reinterpret_cast<void *>(agentForRecord)) == MH_OK;
            Core::Trace("world: SpawnAgentForRecord %s", agentsOk ? "hooked (records' agents follow world_spawning)" : "NOT hooked");
            const uintptr_t activateGhost = gBase + 0x1437890;
            const bool ghostsOk           = std::memcmp(reinterpret_cast<const void *>(activateGhost), "\x40\x55\x53\x56\x41\x55\x41\x56", 8) == 0
                                  && MH_CreateHook(reinterpret_cast<void *>(activateGhost), reinterpret_cast<LPVOID>(&ActivateGhostHook), reinterpret_cast<void **>(&ActivateGhost_original)) == MH_OK
                                  && MH_EnableHook(reinterpret_cast<void *>(activateGhost)) == MH_OK;
            Core::Trace("world: ActivateGhost %s", ghostsOk ? "hooked (the level's decor people follow world_spawning)" : "NOT hooked");
        }

        // Patterns are checked against where docs/re/locomotion.md found each function in this build:
        // a near-identical neighbour matched one of them once, and calling it crashed the game.
        const auto expect = [](const char *name, const char *pattern, uintptr_t rva) -> uintptr_t {
            const uintptr_t found = FindPattern(pattern);
            if (found != gBase + rva) {
                Core::Trace("server: %s found at %p, expected %p: not used", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
                return 0;
            }
            return found;
        };
        gOperatorNew     = reinterpret_cast<OperatorNew_t>(expect("operator new", "33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33", 0x7C270));
        gMoveRequestCtor = reinterpret_cast<MoveRequestCtor_t>(expect("MoveRequest ctor", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 33 ED 48 8B F1 89", 0x8A84B0));
        gMoveRequestDtor = reinterpret_cast<MoveRequestDtor_t>(expect("MoveRequest dtor", "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B 89 08", 0x8C14B0));
        gMoveTargetCtor  = reinterpret_cast<MoveTargetCtor_t>(gBase + 0x1AC2820); // its pattern also matches 0x141ABDAB0
        gMoveRequest     = reinterpret_cast<MoveRequestFn_t>(expect("MoveComp::Request", "48 89 5C 24 18 56 57 41 56 48 83 EC 20 48 8B F1 49", 0x132E9D0));
        gSetPosition     = reinterpret_cast<SetPosition_t>(expect("Entity::SetPosition", "40 53 48 83 EC 40 8B 02 48 8B", 0x2E02550));
        gSetHeading      = reinterpret_cast<SetHeading_t>(expect("Entity::SetHeading", "48 83 EC 38 F3 0F 10 81", 0x9D7A60));
        gSyncMatrix      = reinterpret_cast<SyncMatrix_t>(expect("anim matrix sync", "48 89 5C 24 08 57 48 83 EC 40 0F 10 02 48 8B F9", 0x295D5F0));
        gPushMoveTo      = reinterpret_cast<PushMoveTo_t>(expect("ActionCtl::PushMoveTo", "40 56 41 56 48 83 EC 28 48 89", 0x9C3730));
        gRelease         = reinterpret_cast<Release_t>(expect("RefCounted::Release", "40 53 48 83 EC 20 8B 41 08 48 8D", 0x32611b0));
        gPerceptionOff   = reinterpret_cast<PerceptionOff_t>(expect("Perception off", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 48 8B F1 E8", 0xC24AB0));
        Core::Trace("server: locomotion new %p, request ctor %p dtor %p, target ctor %p, request %p, perception off %p", reinterpret_cast<void *>(gOperatorNew), reinterpret_cast<void *>(gMoveRequestCtor),
            reinterpret_cast<void *>(gMoveRequestDtor), reinterpret_cast<void *>(gMoveTargetCtor), reinterpret_cast<void *>(gMoveRequest), reinterpret_cast<void *>(gPerceptionOff));

        if (const auto ctor = FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B EA 48 8B D9 E8 ? ? ? ? 33")) {
            if (MH_CreateHook(reinterpret_cast<void *>(ctor), reinterpret_cast<LPVOID>(&SpawnManagerCtor), reinterpret_cast<void **>(&SpawnManagerCtor_original)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(ctor));
                Core::Trace("server: spawn manager constructor at %p hooked", reinterpret_cast<void *>(ctor));
            }
        }
        else {
            Core::Trace("server: spawn manager constructor pattern not found");
        }
        // Before the world is built: its first update already spawns.
        Core::TestSwitches::Poll();
        {
            std::ifstream in(PopulationFile());
            std::string mode;
            in >> mode;
            gPopulation = mode == "server" ? 0 : (mode.empty() || mode == "native") ? Shared::RPC::Population::kAll : static_cast<uint8_t>(std::strtoul(mode.c_str(), nullptr, 10) & Shared::RPC::Population::kAll);
            Core::Trace("world: population 0x%02X (%s)", gPopulation.load(), mode.empty() ? "no word from a server yet" : "as the server last said");
        }
        ApplyAiSpawning();
        // After a reload of the game module the world is long built: its spawn manager as the
        // module before learned it (checked against its world where it is used).
        if (!gLastSpawnManager.load() && Keep::Get(Keep::Slot::SpawnManager)) {
            gLastSpawnManager      = static_cast<uintptr_t>(Keep::Get(Keep::Slot::SpawnManager));
            gLastSpawnManagerWorld = static_cast<uintptr_t>(Keep::Get(Keep::Slot::SpawnManagerWorld));
            Core::Trace("server: spawn manager %p (world %p) kept from before the reload", reinterpret_cast<void *>(gLastSpawnManager.load()), reinterpret_cast<void *>(gLastSpawnManagerWorld.load()));
        }
        return status == MH_OK;
    }

    void RequestTestSpawn(const float position[3], float heading) {
        std::lock_guard lock(gRequestMutex);
        std::memcpy(gSpawnPosition, position, sizeof(gSpawnPosition));
        gSpawnHeading   = heading;
        gSpawnRequested = true;
        gRequestPending = true;
    }

    std::vector<RemotePlayerPose> GetRemotePlayers() {
        std::lock_guard lock(gRequestMutex);
        return gRemotePoses;
    }

    void SetRemotePlayers(std::vector<RemotePlayerPose> poses) {
        std::lock_guard lock(gRequestMutex);
        gRemoteCount = poses.size();
        gRemotePoses = std::move(poses);
    }

    uintptr_t SpawnNpcAt(const char *config, const float position[3], float heading, uintptr_t *record) {
        return SpawnNpcAt(config, position, heading, record, nullptr);
    }

    uintptr_t SpawnNpcAt(const char *config, const float position[3], float heading, uintptr_t *record, const char *factionOf) {
        const uintptr_t manager = CurrentSpawnManager();
        const uintptr_t found   = FindConfig(config);
        *record                 = 0;
        if (!manager || !found || !gSpawnNPC) {
            return 0;
        }
        // SpawnNPC's "faction" argument (request +0x40) is not a faction: the record ctor (old
        // 0x14117C2E0) stores it at record+0xF8, the nav layer the move orders read (0 ground, 1 flying;
        // the take-off action writes 1 there). Always the config's own value: another config's gave a
        // flying form the ground layer. factionOf is ignored; a form's faction is set on its agent
        // (TameFormNpc: SetFaction, docs/design/forms.md 7).
        (void)factionOf;
        uint32_t faction = 0;
        ReadU32(found + kConfigFaction, &faction);
        if (!CallSpawn(manager, found, position, heading, static_cast<int>(faction), record) || !*record) {
            return 0;
        }
        uintptr_t handle = 0, agent = 0;
        if (ReadPointer(*record + kRecordAgentHandle, &handle) && handle) {
            ReadPointer(handle + kHandleEntity, &agent);
        }
        return agent;
    }

    void DespawnNpc(uintptr_t record) {
        const uintptr_t manager = CurrentSpawnManager();
        uint64_t group[2] {};
        if (!manager || !record || !gDespawnGroup || !ReadPointer(record + kRecordGroup, reinterpret_cast<uintptr_t *>(&group[0])) || !ReadPointer(record + kRecordGroup + 8, reinterpret_cast<uintptr_t *>(&group[1]))) {
            return;
        }
        CallDespawn(manager, group);
    }

    // --- Props (docs/re/world_control.md 2): PropSys::SpawnDynamic / Despawn on the server world's
    // prop system, under an owner of ours. ---
    namespace {
        constexpr uintptr_t kRealmProps       = 0x58;     // R+0x58: the prop spawn info database
        constexpr uintptr_t kWorldPropSystem  = 0x4A0;
        constexpr uintptr_t kPropSpawnRva     = 0x1555100;
        constexpr uintptr_t kPropDespawnRva   = 0x14C43E0;
        constexpr uintptr_t kInvalidEntityRva = 0x8DFB388; // u32: a new entity id is made
        constexpr uintptr_t kIdentityRowsRva  = 0x57C4230; // 3 rows of 16 B (+0x00, +0x10, +0x30)

        // The game's per-thread "current world": its TLS block + 0x18 (TEB+0x58 array, slot
        // *AddressOfIndex of afop.exe's TLS directory). Entities without a world of their own, props
        // among them (vtable 0x1458E29F8, GetWorld vf+0x108 = 0x140963120), read it, and the game
        // sets it around its own world code (guest_disconnect.md: TLS[+0x18] = world ... = 0). Our
        // console commands run after the server tick, where it is 0: the prop's vf+0xA0
        // (0x14097E910) then read world+0x178 from null (docs/re/world_control.md 2d). Null when
        // the image has no TLS directory.
        uintptr_t *GameTlsWorldSlot() {
            static const uint32_t *index = [] {
                const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(gBase);
                const auto *nt  = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(gBase + dos->e_lfanew);
                const auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
                if (!dir.VirtualAddress) {
                    return static_cast<const uint32_t *>(nullptr);
                }
                const auto *tls = reinterpret_cast<const IMAGE_TLS_DIRECTORY64 *>(gBase + dir.VirtualAddress);
                return reinterpret_cast<const uint32_t *>(tls->AddressOfIndex);
            }();
            if (!index) {
                return nullptr;
            }
            const auto *blocks = reinterpret_cast<const uintptr_t *>(__readgsqword(0x58));
            const uintptr_t block = blocks ? blocks[*index] : 0;
            return block ? reinterpret_cast<uintptr_t *>(block + 0x18) : nullptr;
        }

        // Sets the thread's current world for the game calls in between (the previous one back
        // after): construct, call, Restore.
        struct CurrentWorld {
            uintptr_t *slot   = nullptr;
            uintptr_t before  = 0;
            explicit CurrentWorld(uintptr_t world) : slot(GameTlsWorldSlot()) {
                if (slot) {
                    before = *slot;
                    *slot  = world;
                }
            }
            void Restore() {
                if (slot) {
                    *slot = before;
                    slot  = nullptr;
                }
            }
            ~CurrentWorld() {
                Restore();
            }
        };

        // The owner a prop must belong to (it keys the owner's prop list by +0x18, reads the world at
        // +0x28), zeroed: on the process heap, kept across module reloads (game/keep_store.h).
        uintptr_t PropOwner(uintptr_t world) {
            uintptr_t owner = static_cast<uintptr_t>(Keep::Get(Keep::Slot::PropOwner));
            if (!owner) {
                owner = reinterpret_cast<uintptr_t>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 0x40));
                if (!owner) {
                    return 0;
                }
                *reinterpret_cast<uint64_t *>(owner + 0x18) = 0x415641544152504DULL; // our tag
                *reinterpret_cast<uint64_t *>(owner + 0x20) = 0x50524F5053ULL;       // "PROPS"
                Keep::Set(Keep::Slot::PropOwner, owner);
            }
            *reinterpret_cast<uintptr_t *>(owner + 0x28) = world;
            return owner;
        }

        // Props of our own (docs/re/custom_props.md): a copy of a game prop's spawn info, its name and graph object
        // path ours, in the game's heap (a spawned prop keeps pointing at it: never freed). Not in the game's
        // database: the spawn request takes the info itself.
        std::mutex gCustomPropsMutex;
        std::map<std::string, uintptr_t> gCustomProps;

        uintptr_t FindPropInfoInGame(const std::string &name);

        uintptr_t FindPropInfo(const std::string &name) {
            {
                std::lock_guard lock(gCustomPropsMutex);
                if (const auto it = gCustomProps.find(name); it != gCustomProps.end()) {
                    return it->second;
                }
            }
            return FindPropInfoInGame(name);
        }

        // A spawn info by its name (the asset path, or its end), or 0.
        uintptr_t FindPropInfoInGame(const std::string &name) {
            uintptr_t realm = 0, db = 0, arr = 0;
            uint32_t count  = 0;
            if (!ReadPointer(gBase + kServerRealmObjectRva, &realm) || !realm || !ReadPointer(realm + kRealmProps, &db) || !db || !ReadPointer(db + 0x08, &arr) || !ReadU32(db + 0x10, &count) || !arr) {
                return 0;
            }
            uintptr_t partial = 0;
            for (uint32_t i = 0; i < count; ++i) {
                uintptr_t info = 0;
                char text[260] {};
                if (!ReadPointer(arr + i * 8ull, &info) || !info || !ReadEngineString(info + 0x28, text, sizeof(text))) {
                    continue;
                }
                const std::string path = text;
                const size_t slash     = path.find_last_of('/');
                std::string stem       = slash == std::string::npos ? path : path.substr(slash + 1);
                if (const size_t dot = stem.rfind('.'); dot != std::string::npos) {
                    stem.erase(dot);
                }
                if (path == name || stem == name) {
                    return info;
                }
                if (!partial && path.find(name) != std::string::npos) {
                    partial = info;
                }
            }
            return partial;
        }

        uintptr_t CallPropSpawn(uintptr_t system, const uint8_t *request) {
            __try {
                return reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t, const uint8_t *)>(gBase + kPropSpawnRva)(system, request);
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        // The world's layer handle a prop is made in (request +0x88): what the spawn script node does,
        // (*(world+0x208))->vfunc+0x18(layers, &out, options, &0) (0x140E90AB6; implementation
        // 0x1414B1480), options being a list {0x20-byte entries, count} the script entity carries
        // (+0x830): here an empty one. Without the handle the prop has no world, and its registration
        // reads world+0x178 from null.
        uintptr_t CallLayerHandle(uintptr_t world) {
            __try {
                const uintptr_t layers = *reinterpret_cast<const uintptr_t *>(world + 0x208);
                if (!layers) {
                    return 0;
                }
                uintptr_t out           = 0;
                int zero                = 0;
                const uint64_t none[2]  = {0, 0};
                using Get_t             = void(__fastcall *)(uintptr_t, uintptr_t *, const uint64_t *, int *);
                reinterpret_cast<Get_t>((*reinterpret_cast<void ***>(layers))[0x18 / 8])(layers, &out, none, &zero);
                return out;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        void CallRelease(uintptr_t refcounted) {
            __try {
                reinterpret_cast<void(__fastcall *)(uintptr_t)>(gBase + 0x32611b0)(refcounted);
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        bool CallPropDespawn(uintptr_t system, const uint8_t *request) {
            __try {
                reinterpret_cast<void(__fastcall *)(uintptr_t, const uint8_t *)>(gBase + kPropDespawnRva)(system, request);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    std::vector<std::string> PropNames() {
        std::vector<std::string> names;
        uintptr_t realm = 0, db = 0, arr = 0;
        uint32_t count  = 0;
        if (!ReadPointer(gBase + kServerRealmObjectRva, &realm) || !realm || !ReadPointer(realm + kRealmProps, &db) || !db || !ReadPointer(db + 0x08, &arr) || !ReadU32(db + 0x10, &count) || !arr) {
            return names;
        }
        for (uint32_t i = 0; i < count; ++i) {
            uintptr_t info = 0;
            char text[260] {};
            if (ReadPointer(arr + i * 8ull, &info) && info && ReadEngineString(info + 0x28, text, sizeof(text))) {
                std::string stem = text;
                if (const size_t slash = stem.find_last_of('/'); slash != std::string::npos) {
                    stem.erase(0, slash + 1);
                }
                if (const size_t dot = stem.rfind('.'); dot != std::string::npos) {
                    stem.erase(dot);
                }
                names.push_back(stem);
            }
        }
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        return names;
    }

    uintptr_t PropInfoOf(const std::string &name) {
        return FindPropInfo(name);
    }

    namespace {
        void *GameAlloc(size_t size) {
            __try {
                return reinterpret_cast<void *(__fastcall *)(size_t)>(gBase + 0x7C270)(size);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return nullptr;
            }
        }

        // The engine's 16-byte string, in its pointer form: char*, u32 capacity, flag byte 15 = 1.
        bool WriteEngineString(uint8_t *field, const std::string &text) {
            const uint32_t capacity = static_cast<uint32_t>((text.size() + 1 + 15) & ~size_t {15});
            auto *chars             = static_cast<char *>(GameAlloc(capacity));
            if (!chars) {
                return false;
            }
            std::memset(chars, 0, capacity);
            std::memcpy(chars, text.data(), text.size());
            std::memset(field, 0, 16);
            std::memcpy(field, &chars, 8);
            std::memcpy(field + 8, &capacity, 4);
            field[15] = 1;
            return true;
        }
    } // namespace

    std::string PropByKey(uint32_t wanted) {
        uintptr_t realm = 0, db = 0, arr = 0;
        uint32_t count = 0;
        if (!ReadPointer(gBase + kServerRealmObjectRva, &realm) || !realm || !ReadPointer(realm + kRealmProps, &db) || !db || !ReadPointer(db + 0x08, &arr) || !ReadU32(db + 0x10, &count) || !arr) {
            return "no database";
        }
        std::string out;
        for (uint32_t i = 0; i < count; ++i) {
            uintptr_t info = 0;
            uint32_t key   = 0;
            char text[260] {};
            if (ReadPointer(arr + i * 8ull, &info) && info && ReadU32(info, &key) && key == wanted && ReadEngineString(info + 0x18, text, sizeof(text))) {
                out += std::string(out.empty() ? "" : ", ") + text + " #" + std::to_string(i);
            }
        }
        return out.empty() ? "none" : out;
    }

    std::string DescribePropDatabase() {
        uintptr_t realm = 0, db = 0, arr = 0;
        uint32_t count = 0, capacity = 0;
        if (!ReadPointer(gBase + kServerRealmObjectRva, &realm) || !realm || !ReadPointer(realm + kRealmProps, &db) || !db || !ReadPointer(db + 0x08, &arr) || !ReadU32(db + 0x10, &count)
            || !ReadU32(db + 0x14, &capacity) || !arr) {
            return "no database";
        }
        uint32_t previous = 0, ascending = 0, descending = 0, duplicates = 0;
        std::map<uint32_t, int> seen;
        std::string first;
        for (uint32_t i = 0; i < count; ++i) {
            uintptr_t info = 0;
            uint32_t key   = 0;
            if (!ReadPointer(arr + i * 8ull, &info) || !info || !ReadU32(info, &key)) {
                continue;
            }
            if (i) {
                ascending += key >= previous;
                descending += key <= previous;
            }
            duplicates += seen[key]++ > 0;
            if (i < 6) {
                char text[64];
                std::snprintf(text, sizeof(text), " %08X", key);
                first += text;
            }
            previous = key;
        }
        char out[256];
        std::snprintf(out, sizeof(out), "db %p, %u of %u, keys ascending %u descending %u duplicates %u, first%s", reinterpret_cast<void *>(db), count, capacity, ascending, descending, duplicates, first.c_str());
        return out;
    }

    namespace {
        // A prop database's array (realm + 0x58: +0x08 pointers, +0x10 count, +0x14 capacity), grown into the game's
        // heap when full, with one more info.
        bool AppendToPropDatabase(uintptr_t realmRva, uintptr_t info) {
            uintptr_t realm = 0, db = 0, arr = 0;
            uint32_t count = 0, capacity = 0;
            if (!ReadPointer(gBase + realmRva, &realm) || !realm || !ReadPointer(realm + kRealmProps, &db) || !db || !ReadPointer(db + 0x08, &arr) || !ReadU32(db + 0x10, &count)
                || !ReadU32(db + 0x14, &capacity) || !arr) {
                return false;
            }
            if (count >= capacity) {
                const uint32_t grown = capacity + 64;
                auto *bigger         = static_cast<uintptr_t *>(GameAlloc(grown * 8ull));
                if (!bigger) {
                    return false;
                }
                std::memcpy(bigger, reinterpret_cast<const void *>(arr), count * 8ull);
                *reinterpret_cast<uintptr_t *>(db + 0x08) = reinterpret_cast<uintptr_t>(bigger);
                *reinterpret_cast<uint32_t *>(db + 0x14)  = grown;
                arr                                       = reinterpret_cast<uintptr_t>(bigger);
            }
            reinterpret_cast<uintptr_t *>(arr)[count] = info;
            *reinterpret_cast<uint32_t *>(db + 0x10)  = count + 1;
            return true;
        }

        // An info by its name (+0x18) in a realm's prop database.
        uintptr_t FindPropInfoIn(uintptr_t realmRva, const std::string &name) {
            uintptr_t realm = 0, db = 0, arr = 0;
            uint32_t count = 0;
            if (!ReadPointer(gBase + realmRva, &realm) || !realm || !ReadPointer(realm + kRealmProps, &db) || !db || !ReadPointer(db + 0x08, &arr) || !ReadU32(db + 0x10, &count) || !arr) {
                return 0;
            }
            for (uint32_t i = 0; i < count; ++i) {
                uintptr_t info = 0;
                char text[260] {};
                if (ReadPointer(arr + i * 8ull, &info) && info && ReadEngineString(info + 0x18, text, sizeof(text)) && name == text) {
                    return info;
                }
            }
            return 0;
        }
    } // namespace

    std::string RegisterCustomProp(const std::string &name, const std::string &graphObject, const std::string &templateName, int fields) {
        const uintptr_t source = FindPropInfoInGame(templateName);
        if (!source) {
            return "no prop named " + templateName;
        }
        auto *info = static_cast<uint8_t *>(GameAlloc(0x60));
        if (!info) {
            return "no memory";
        }
        std::memcpy(info, reinterpret_cast<const void *>(source), 0x60);
        // A uid of our own (+0x08, 16 bytes): the template's with its low half from the name.
        uint64_t hash = 1469598103934665603ull;
        for (const char ch : name) {
            hash = (hash ^ static_cast<uint8_t>(ch)) * 1099511628211ull;
        }
        // fields: 1 +0x00 (the key what is drawn is found by; ours alone draws nothing), 2 and 4 the id's halves,
        // 8 added to the game's database.
        const uint64_t hash2 = hash * 0x9E3779B97F4A7C15ull ^ 0xA5A5A5A5A5A5A5A5ull;
        const uint32_t key   = static_cast<uint32_t>(hash >> 32) ^ static_cast<uint32_t>(hash);
        if (fields & 1) std::memcpy(info + 0x00, &key, 4);
        if (fields & 2) std::memcpy(info + 0x08, &hash2, 8);
        if (fields & 4) std::memcpy(info + 0x10, &hash, 8);
        if (!WriteEngineString(info + 0x18, name) || !WriteEngineString(info + 0x28, graphObject)) {
            return "no memory";
        }
        if ((fields & 8) && !AppendToPropDatabase(kServerRealmObjectRva, reinterpret_cast<uintptr_t>(info))) {
            return "no server database";
        }
        if (fields & 16) {
            // The client's own database (realm 0x1498ADBB8, docs/re/world_control.md 2c): the spawn event carries the
            // +0x00 key, the client builds the prop from its info of that key. A copy of the template's client info.
            const uintptr_t clientSource = FindPropInfoIn(kClientRealmObjectRva, templateName);
            auto *client                 = clientSource ? static_cast<uint8_t *>(GameAlloc(0x60)) : nullptr;
            if (!client) {
                return "no client info for " + templateName;
            }
            std::memcpy(client, reinterpret_cast<const void *>(clientSource), 0x60);
            std::memcpy(client, info, 0x18); // key and id as the server's
            if (!WriteEngineString(client + 0x18, name) || !WriteEngineString(client + 0x28, graphObject) || !AppendToPropDatabase(kClientRealmObjectRva, reinterpret_cast<uintptr_t>(client))) {
                return "no client database";
            }
        }
        std::lock_guard lock(gCustomPropsMutex);
        gCustomProps[name] = reinterpret_cast<uintptr_t>(info);
        char out[96];
        std::snprintf(out, sizeof(out), "info %p (from %p)", info, reinterpret_cast<void *>(source));
        return out;
    }

    std::string SpawnProp(const std::string &name, const float position[3], float heading, uint64_t uid[2], float scale) {
        const float c = std::cos(heading) * scale, s = std::sin(heading) * scale;
        const float rows[9] {c, 0.0f, -s, 0.0f, scale, 0.0f, s, 0.0f, c};
        return SpawnPropRows(name, position, rows, uid);
    }

    std::string SpawnPropRows(const std::string &name, const float position[3], const float rows9[9], uint64_t uid[2]) {
        uid[0] = uid[1]      = 0;
        const uintptr_t world = PlayingWorld();
        uintptr_t system      = 0;
        if (!world || !ReadPointer(world + kWorldPropSystem, &system) || !system) {
            return "no server world or prop system";
        }
        const uintptr_t info = FindPropInfo(name);
        if (!info) {
            return "no prop named " + name;
        }
        const uintptr_t owner = PropOwner(world);
        if (!owner) {
            return "no owner";
        }
        alignas(16) uint8_t request[0x90] {};
        std::memcpy(request + 0x10, reinterpret_cast<const void *>(gBase + kInvalidEntityRva), 4);
        // The rotation rows (the identity's layout: rows at +0x20, +0x30, +0x40), a scale in them
        // (whether the prop system honours it: to see).
        const float rows[3][4] {{rows9[0], rows9[1], rows9[2], 0.0f}, {rows9[3], rows9[4], rows9[5], 0.0f}, {rows9[6], rows9[7], rows9[8], 0.0f}};
        std::memcpy(request + 0x20, rows, sizeof(rows));
        const float at[4] {position[0], position[1], position[2], 1.0f};
        std::memcpy(request + 0x50, at, sizeof(at));
        std::memcpy(request + 0x70, &info, 8);
        std::memcpy(request + 0x78, &owner, 8);
        request[0x80]         = 1;
        CurrentWorld current(world);
        const uintptr_t layer = CallLayerHandle(world);
        std::memcpy(request + 0x88, &layer, 8);
        const uintptr_t prop  = CallPropSpawn(system, request);
        if (layer) {
            CallRelease(layer);
        }
        current.Restore();
        uintptr_t handle      = 0;
        if (!prop || !ReadPointer(prop + 0x28, &handle) || !handle) {
            return std::string(prop ? "spawned, no handle" : "the game refused it (or crashed, caught)") + (layer ? "" : "; no layer handle");
        }
        ReadPointer(handle + 0x18, reinterpret_cast<uintptr_t *>(&uid[0]));
        ReadPointer(handle + 0x20, reinterpret_cast<uintptr_t *>(&uid[1]));
        char out[160];
        std::snprintf(out, sizeof(out), "prop %p, uid %016llX%016llX", reinterpret_cast<void *>(prop), static_cast<unsigned long long>(uid[0]), static_cast<unsigned long long>(uid[1]));
        return out;
    }

    bool DespawnProp(const uint64_t uid[2]) {
        const uintptr_t world = PlayingWorld();
        uintptr_t system      = 0;
        if (!world || !ReadPointer(world + kWorldPropSystem, &system) || !system) {
            return false;
        }
        alignas(16) uint8_t request[0x20] {};
        std::memcpy(request, uid, 16);
        const uintptr_t owner = PropOwner(world);
        std::memcpy(request + 0x10, &owner, 8);
        CurrentWorld current(world);
        return CallPropDespawn(system, request);
    }

    // --- NPC activities (docs/re/npc_activities.md): orders on the NPC's spawn record. A
    // SetAnimationState order plays one animation state of the NPC's graph by name, and ends with
    // it: a looping activity is the order given again whenever the record has none. ---
    namespace {
        constexpr uintptr_t kOperatorNewRva   = 0x7C270;
        constexpr uintptr_t kSetOrderRva      = 0x126A330;
        constexpr uintptr_t kAnimStateOrderVt = 0x5ABABD8;
        constexpr uintptr_t kRecordOrder      = 0x60;
        constexpr uintptr_t kRecordVtableRva  = 0x5A91C38;

        // Record -> the animation state it loops (server thread only).
        std::map<uintptr_t, std::string> gActivityLoops;

        bool CallOrderAnimationState(uintptr_t record, const char *name) {
            __try {
                auto *order = reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t(__fastcall *)(size_t)>(gBase + kOperatorNewRva)(0x50));
                if (!order) {
                    return false;
                }
                std::memset(order, 0, 0x50);
                *reinterpret_cast<uintptr_t *>(order + 0x00) = gBase + kAnimStateOrderVt;
                *reinterpret_cast<uintptr_t *>(order + 0x08) = record;
                *reinterpret_cast<int64_t *>(order + 0x18)   = INT64_MAX; // no deadline
                *reinterpret_cast<int32_t *>(order + 0x24)   = 1;
                // The state's name, an engine string held inline (14 characters at most here).
                std::strncpy(reinterpret_cast<char *>(order + 0x40), name, 14);
                uintptr_t pending = reinterpret_cast<uintptr_t>(order);
                uint32_t status   = 0;
                const int reason  = 5;
                using SetOrder_t  = uint32_t *(__fastcall *)(uintptr_t, uint32_t *, uintptr_t *, const int *, bool, bool);
                reinterpret_cast<SetOrder_t>(gBase + kSetOrderRva)(record, &status, &pending, &reason, true, false);
                return status == 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool RecordAlive(uintptr_t record) {
            uintptr_t vtable = 0, handle = 0;
            return ReadPointer(record, &vtable) && vtable == gBase + kRecordVtableRva && ReadPointer(record + 0x08, &handle) && handle;
        }

        // The DoNothing order (old 0x1459E1D40 = new, 0x38 B), built as its script builder (old
        // 0x1411C5CD0) and the record ctor's reqType 2 build it: +0x30 = 1 is its "controls the agent"
        // answer (vf+0x28 = 0x140F4B410 returns that byte), which makes SetOrder switch the NPC's
        // brain off (0x140C24A90: enabled only when the record's order does not control the agent).
        constexpr uintptr_t kDoNothingOrderVt = 0x59E1D40;

        bool CallOrderDoNothing(uintptr_t record) {
            __try {
                auto *order = reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t(__fastcall *)(size_t)>(gBase + kOperatorNewRva)(0x38));
                if (!order) {
                    return false;
                }
                std::memset(order, 0, 0x38);
                *reinterpret_cast<uintptr_t *>(order + 0x00) = gBase + kDoNothingOrderVt;
                *reinterpret_cast<uintptr_t *>(order + 0x08) = record;
                *reinterpret_cast<int64_t *>(order + 0x18)   = INT64_MAX;
                *reinterpret_cast<int32_t *>(order + 0x24)   = 1;
                order[0x30]                                  = 1; // controls the agent: no brain
                uintptr_t pending = reinterpret_cast<uintptr_t>(order);
                uint32_t status   = 0;
                const int reason  = 5;
                using SetOrder_t  = uint32_t *(__fastcall *)(uintptr_t, uint32_t *, uintptr_t *, const int *, bool, bool);
                reinterpret_cast<SetOrder_t>(gBase + kSetOrderRva)(record, &status, &pending, &reason, false, false);
                if (pending) {
                    // Not taken (the current order is uninterruptible): ours deleted, as the game does.
                    reinterpret_cast<void(__fastcall *)(uintptr_t, int)>(*reinterpret_cast<const uintptr_t *>(pending))(pending, 1);
                    return false;
                }
                return status == 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool HasDoNothingOrder(uintptr_t record) {
            uintptr_t order = 0, vtable = 0;
            return ReadPointer(record + kRecordOrder, &order) && order && ReadPointer(order, &vtable) && vtable == gBase + kDoNothingOrderVt;
        }

        // Every server tick: each looping NPC whose order ended gets it again.
        void UpdateActivityLoops() {
            for (auto it = gActivityLoops.begin(); it != gActivityLoops.end();) {
                uintptr_t order = 0;
                if (!RecordAlive(it->first)) {
                    it = gActivityLoops.erase(it);
                    continue;
                }
                if (ReadPointer(it->first + kRecordOrder, &order) && !order) {
                    CallOrderAnimationState(it->first, it->second.c_str());
                }
                ++it;
            }
        }
    } // namespace

    // --- Playing as a human (docs/re/play_as_human.md, the human leading): a human NPC on the game's
    // server walked by one native move order, retargeted every tick to where our hidden Na'vi will be
    // in half a second, at its speed. The game animates it (walk, run, turns, stops) as its own NPCs:
    // nothing placed, no animation variable written; the mix of placement, written variables and
    // orders made the old puppet's animation wrong. Teleported only when it fell 8 m behind. ---
    namespace {
        constexpr float kHumanLead       = 0.5f; // s ahead of the Na'vi
        constexpr float kHumanMaxSpeed   = 6.5f;
        constexpr float kHumanTeleportAt = 8.0f;

        struct HumanPlayer {
            std::atomic_bool wanted {false};
            std::mutex configMutex;
            std::string config = "human_resistance_mechanic_male1";
            // Game's server thread only.
            uintptr_t record = 0;
            uint64_t group[2] {};
            uintptr_t action = 0, target = 0; // our references on the running move order
            float lastNavi[3] {};
            double lastAt = 0.0;
            float velocity[2] {}; // the Na'vi's, smoothed (m/s)
            float lastHuman[3] {};
            double stuckSince = 0.0;
            bool stoppedFacing = false; // the stop's order (facing as the Na'vi) given
            std::vector<std::string> look; // under configMutex: the parts it is made with (Human.play)
            std::atomic_bool respawn {false}; // made again with the new look on the next tick
            // How it moves (game/forms.h; the human's values by default): a form's top speed, how far
            // behind the Na'vi its goal is kept (its body's size), flying (placed with the Na'vi, raised
            // by hover when the Na'vi is on the ground: no ground move orders) and its phantoms taken out.
            std::atomic<float> maxSpeed {kHumanMaxSpeed};
            std::atomic<float> behind {1.0f};
            std::atomic<float> hover {0.0f};
            std::atomic_bool flying {false};
            std::atomic_bool form {false};
            std::atomic_bool tame {false}; // a form's NPC (any form): TameFormNpc every tick
        };
        HumanPlayer gHuman;
        std::atomic_bool gHumanHidden {false}; // main thread: our Na'vi hidden by us
        std::atomic_bool gHumanFollowOnly {false}; // test: the Na'vi left shown, the camera as it is

        bool WriteByte(uintptr_t address, uint8_t value) {
            __try {
                *reinterpret_cast<uint8_t *>(address) = value;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ReadFloat(uintptr_t address, float *out) {
            return ReadU32(address, reinterpret_cast<uint32_t *>(out));
        }

        double PreciseSeconds() {
            LARGE_INTEGER f, c;
            QueryPerformanceFrequency(&f);
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart);
        }

        // --- Ground forms (docs/design/forms.md 10): the form's server agent placed with its player every
        // tick (CallPlace, which keeps the move request), its gait from a native move order kept running
        // ahead of the player at the player's speed. The order then only makes the motion plan the client
        // replica plays (walk, trot, run, starts, stops, turns, with the graph's own blends); the placement
        // takes the lag away (move orders alone trailed 4-8 m behind a running Na'vi and were teleported every
        // 1-2 s, each teleport cancelling the plan: no transitions, 2026-12-11). ---
        constexpr float kFormLeadSeconds = 0.8f;  // the order's goal this far ahead of the player along its way
        constexpr float kFormLeadMin     = 3.0f;  // m, at least: shorter, the plan ends between retargets
        constexpr float kFormEase        = 0.12f; // s: time constant of the placement blend (no pops)
        constexpr float kFormTeleportAt  = 40.0f; // m: only a real jump (fast travel, respawn) is teleported
        constexpr float kFormStartAt     = 0.6f;  // m/s: moving from here...
        constexpr float kFormStopAt      = 0.3f;  // ...standing under this (no gait flicker in between)

        struct FormDrive {
            uintptr_t agent  = 0;
            uintptr_t action = 0, target = 0; // our references on the running move order
            float dir[2] {0.0f, 1.0f};        // the player's way (x, z), unit, smoothed
            bool moving    = false;
            bool stopGiven = false;
            float stopAt[3] {};
            float orderedGoal[3] {};
            float orderedSpeed = 0.0f;
            double orderedAt = 0.0, lastAt = 0.0;
            // Once a second (the trace).
            double tracedAt    = 0.0;
            float lagMax       = 0.0f, correction = 0.0f;
            int orders         = 0, pushes = 0, plans = 0, teleports = 0;
            uint32_t requestId = 0;
        };
        FormDrive gFormDrive;                      // our own form (server thread)
        // Forms animated directly by the client (docs/re/creature_animation.md): their server agents only placed
        // on their players, no move orders (no plan reaches the replica's graph).
        std::atomic<bool> gFormDirect {false};
        // Forms animated by a native plan kept on their player (docs/re/creature_animation.md 6): the server agent
        // on the player exactly every tick, its move order's goal ahead along the player's way, a graceful
        // stop request (MoveComp::Stop) the moment the player stops.
        std::atomic<bool> gFormPlan {false};
        // Pilot (docs/re/creature_animation.md 7): our form is the body. Its server agent is never placed; its
        // move order goes where the player's input points (the main thread's intent), and the Na'vi is put
        // on its replica every frame by the client.
        std::atomic<bool> gFormPilot {false};
        std::atomic<int> gPilotStopMode {0};
        int gPilotPushes = 0, gPilotAims = 0, gPilotNoGoal = 0;
        char gPilotNavNote[200] = ""; // server thread: the pilot's new orders and re-aims since its last trace
        std::atomic<float> gPilotX {0.0f}, gPilotZ {1.0f}, gPilotSpeed {0.0f};
        constexpr uintptr_t kMoveCompStopRva = 0x133AF70; // (movement component, const int *request id)
        std::map<uint64_t, FormDrive> gFormDrives; // the other players' forms (server thread)

        bool CallMoveStop(uintptr_t agent, uint32_t id) {
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(agent + kAgentMovement);
                if (!mc) {
                    return false;
                }
                const int request = static_cast<int>(id);
                reinterpret_cast<void(__fastcall *)(uintptr_t, const int *)>(gBase + kMoveCompStopRva)(mc, &request);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void ReleaseFormOrder(FormDrive &d, bool unlock) {
            if (d.action && unlock) {
                WriteByte(d.action + kActionLocked, 0);
            }
            if (d.target) {
                gRelease(d.target);
            }
            if (d.action) {
                gRelease(d.action);
            }
            d.action = d.target = 0;
        }

        void ResetFormDrive(FormDrive &d) {
            ReleaseFormOrder(d, true);
            d = FormDrive {};
        }

        // key 0: our own form; else the other player's id (for the trace).
        void DriveForm(FormDrive &d, uintptr_t agent, const float player[3], float heading, const float velocity[2], float behind, float maxSpeed, uint64_t key) {
            if (d.agent != agent) {
                // Another NPC (made again): the old one's order let go (our references only: it is gone).
                ReleaseFormOrder(d, false);
                d       = FormDrive {};
                d.agent = agent;
            }
            float at[3] {};
            if (!agent || !HasLocomotion() || !gSetPosition || !gSetHeading || !gSyncMatrix || !ReadPosition(agent, at)) {
                return;
            }
            const double now  = PreciseSeconds();
            const float dt    = d.lastAt > 0.0 ? static_cast<float>(std::clamp(now - d.lastAt, 0.001, 0.25)) : 0.033f;
            d.lastAt          = now;
            static const float noFacingPilot[3] {0.0f, 0.0f, 0.0f};
            const float speed = std::sqrt(velocity[0] * velocity[0] + velocity[1] * velocity[1]);
            d.moving          = d.moving ? speed >= kFormStopAt : speed > kFormStartAt;
            if (speed > kFormStopAt) {
                const float k = 1.0f - std::exp(-dt / 0.1f);
                d.dir[0] += (velocity[0] / speed - d.dir[0]) * k;
                d.dir[1] += (velocity[1] / speed - d.dir[1]) * k;
                const float n = std::sqrt(d.dir[0] * d.dir[0] + d.dir[1] * d.dir[1]);
                if (n > 0.01f) {
                    d.dir[0] /= n;
                    d.dir[1] /= n;
                }
                else {
                    d.dir[0] = velocity[0] / speed;
                    d.dir[1] = velocity[1] / speed;
                }
            }
            const float lag = Horizontal(at, player);
            d.lagMax        = std::max(d.lagMax, lag);
            if (d.action) {
                uint32_t id = 0;
                if (ReadU32(d.action + 0x68, &id) && id != d.requestId) {
                    d.requestId = id; // the movement component's request id (MoveTo +0x68): a new plan
                    ++d.plans;
                }
            }
            if (now - d.tracedAt >= 1.0) {
                uint32_t state = 0;
                if (d.action) {
                    ReadU32(d.action + kActionState, &state);
                }
                if (d.tracedAt > 0.0) {
                    char who[40];
                    if (key) {
                        std::snprintf(who, sizeof(who), "player %llu's", static_cast<unsigned long long>(key));
                    }
                    else {
                        std::snprintf(who, sizeof(who), "our");
                    }
                    float agentHeading = heading;
                    ReadFloat(agent + 0xA0, &agentHeading);
                    float dh = (agentHeading - heading) * 57.29578f;
                    while (dh > 180.0f) {
                        dh -= 360.0f;
                    }
                    while (dh < -180.0f) {
                        dh += 360.0f;
                    }
                    Core::Trace("form drive: %s form %.1f m from its player (max %.1f), heading %+.0f deg off, player %.1f m/s %s, order %.1f m/s (action %p state %u), %d orders (%d new), %d plans, %d teleports, placed %.2f m/s",
                        who, lag, d.lagMax, dh, speed, d.moving ? "moving" : (d.stopGiven ? "stopped" : "standing"), d.orderedSpeed, reinterpret_cast<void *>(d.action), state, d.orders, d.pushes, d.plans,
                        d.teleports, d.correction / static_cast<float>(now - d.tracedAt));
                }
                d.tracedAt = now;
                d.lagMax = d.correction = 0.0f;
                d.orders = d.pushes = d.plans = d.teleports = 0;
            }
            if (gFormPilot.load(std::memory_order_relaxed) && key == 0) {
                const float want = gPilotSpeed.load(std::memory_order_relaxed);
                float wx = gPilotX.load(std::memory_order_relaxed), wz = gPilotZ.load(std::memory_order_relaxed);
                {
                    // Does the server agent itself walk under the order (twice a second)?
                    static double pilotTracedAt = 0.0;
                    static float pilotFrom[3] {};
                    if (now - pilotTracedAt >= 0.5) {
                        uint32_t state = 0;
                        if (d.action) {
                            ReadU32(d.action + kActionState, &state);
                        }
                        if (pilotTracedAt > 0.0) {
                            Core::Trace("form pilot server: agent moved %.2f m/s (%.1f, %.1f), intent %.2f m/s (%.2f, %.2f), order %.1f m/s action %p state %u, %d new orders, %d re-aims, %d without a goal | last: %s",
                                Horizontal(at, pilotFrom) / static_cast<float>(now - pilotTracedAt), at[0], at[2], want, wx, wz, d.orderedSpeed, reinterpret_cast<void *>(d.action), state,
                                gPilotPushes, gPilotAims, gPilotNoGoal, gPilotNavNote);
                        }
                        pilotTracedAt = now;
                        std::memcpy(pilotFrom, at, sizeof(at));
                        gPilotPushes = gPilotAims = gPilotNoGoal = 0;
                    }
                }
                const float n = std::sqrt(wx * wx + wz * wz);
                if (n > 0.01f) {
                    wx /= n;
                    wz /= n;
                }
                d.moving = d.moving ? want >= kFormStopAt : want > kFormStartAt;
                if (d.moving && n > 0.01f) {
                    d.stopGiven         = false;
                    const float lead    = std::max(4.0f, want * 1.0f);
                    const float wanted  = std::clamp(want, 0.8f, maxSpeed);
                    const bool running  = d.action && ActionRunning(d.action);
                    bool need           = !running;
                    if (now - d.orderedAt < (running ? 0.25 : 0.5)) {
                        need = false;
                    }
                    else if (running) {
                        const float ox = d.orderedGoal[0] - at[0], oz = d.orderedGoal[2] - at[2];
                        const float left  = std::sqrt(ox * ox + oz * oz);
                        const float along = left > 0.01f ? (ox * wx + oz * wz) / left : -1.0f;
                        need = left < lead * 0.6f || along < 0.985f || std::fabs(wanted - d.orderedSpeed) > std::max(0.5f, 0.1f * wanted);
                    }
                    if (!need) {
                        return;
                    }
                    NavPos navPos {};
                    float goal[3] {at[0] + wx * lead, at[1], at[2] + wz * lead};
                    NavPos self {};
                    const bool selfOnNav = ProjectNav(agent, at, &self);
                    if (!ProjectNav(agent, goal, &navPos)) {
                        goal[0] = at[0] + wx * 2.0f;
                        goal[2] = at[2] + wz * 2.0f;
                        if (!ProjectNav(agent, goal, &navPos)) {
                            std::snprintf(gPilotNavNote, sizeof(gPilotNavNote), "no nav-mesh goal (agent %s)", selfOnNav ? "on it" : "OFF it");
                            ++gPilotNoGoal;
                            return;
                        }
                    }
                    {
                        const float gx = navPos.x - at[0], gz = navPos.z - at[2];
                        std::snprintf(gPilotNavNote, sizeof(gPilotNavNote), "goal on the mesh %.1f m ahead (%+.1f m up, %u/%u), agent %s (%.2f m off, %u/%u)", std::sqrt(gx * gx + gz * gz),
                            navPos.y - at[1], navPos.navA, navPos.navB, selfOnNav ? "on it" : "OFF it", selfOnNav ? std::sqrt((self.x - at[0]) * (self.x - at[0]) + (self.z - at[2]) * (self.z - at[2])) : -1.0f,
                            self.navA, self.navB);
                    }
                    ++d.orders;
                    if (!(running && CallRetarget(d.action, d.target, &navPos, wanted, noFacingPilot))) {
                        ReleaseFormOrder(d, true);
                        if (!CallPushMoveTo(agent, &navPos, wanted, &d.action, &d.target, noFacingPilot)) {
                            return;
                        }
                        ++d.pushes;
                        ++gPilotPushes;
                    }
                    else {
                        ++gPilotAims;
                    }
                    std::memcpy(d.orderedGoal, goal, sizeof(goal));
                    d.orderedSpeed = wanted;
                    d.orderedAt    = now;
                    return;
                }
                if (!d.stopGiven) {
                    d.stopGiven = true;
                    d.orderedAt = now;
                    uint32_t id = 0;
                    if (gPilotStopMode.load() == 1) {
                        if (d.action) {
                            ReleaseFormOrder(d, true);
                        }
                    }
                    else if (d.action && ReadU32(d.action + 0x68, &id) && id && CallMoveStop(agent, id)) {
                        ++d.orders;
                    }
                    d.orderedSpeed = 0.0f;
                }
                else if (d.action && (!ActionRunning(d.action) || now - d.orderedAt > 1.5)) {
                    ReleaseFormOrder(d, true);
                }
                return;
            }
            if (gFormDirect.load(std::memory_order_relaxed)) {
                // Animated directly on the client: on its player, facing as it faces, never an order.
                if (d.action) {
                    ReleaseFormOrder(d, true);
                }
                d.stopGiven = false;
                if (lag > kFormTeleportAt || std::fabs(at[1] - player[1]) > 12.0f) {
                    CallTeleport(agent, player, heading);
                    ++d.teleports;
                    return;
                }
                d.correction += lag;
                CallPlace(agent, player, &heading);
                return;
            }
            // Fast travel, a respawn, a fall: the only teleport left (it cancels the plan).
            if (lag > kFormTeleportAt || std::fabs(at[1] - player[1]) > 12.0f) {
                ReleaseFormOrder(d, true);
                d.stopGiven = false;
                const float to[3] {player[0] - behind * d.dir[0], player[1], player[2] - behind * d.dir[1]};
                CallTeleport(agent, to, heading);
                ++d.teleports;
                return;
            }
            const float noFacing[3] {0.0f, 0.0f, 0.0f};
            if (d.moving) {
                d.stopGiven = false;
                // Where it belongs: its body's length behind the player along the way (no overlap: on the
                // player the order never ended). Blended there: its own order already moves it at the
                // player's speed, the blend takes out what it drifts (turns, its acceleration, its cap).
                // No heading: the plan turns it (the replica is drawn with the player's heading anyway).
                const bool plan = gFormPlan.load(std::memory_order_relaxed);
                const float back = behind;
                const float home[3] {player[0] - back * d.dir[0], player[1], player[2] - back * d.dir[1]};
                // Plan: its own order moves it (placed every tick, the follower's plan and our pose fought: 13 m
                // off and yanked back, the gait not the player's way, 12-12); only a gentle pull past 2 m.
                const float off = Horizontal(at, home);
                const float k   = plan ? (off > 2.0f ? 1.0f - std::exp(-dt / 0.6f) : 0.0f) : 1.0f - std::exp(-dt / kFormEase);
                float placed[3];
                for (int i = 0; i < 3; ++i) {
                    placed[i] = at[i] + (home[i] - at[i]) * k;
                }
                if (k > 0.0f) {
                    d.correction += Horizontal(placed, at);
                    CallPlace(agent, placed, nullptr);
                }
                // The order: to a goal ahead of the player, at its speed. Planned again only when the way or
                // the speed changed or the goal comes near, not every tick (each new plan may start its gait
                // over).
                const float lead   = plan ? std::max(speed * 1.0f, 4.0f) : std::max(speed * kFormLeadSeconds, kFormLeadMin);
                // Plan: faster while behind its place, slower while ahead (its own motion keeps it there).
                const float ahead  = (at[0] - home[0]) * d.dir[0] + (at[2] - home[2]) * d.dir[1];
                const float wanted = std::clamp(plan ? speed - 0.8f * ahead : speed, 0.8f, maxSpeed);
                const bool running = d.action && ActionRunning(d.action);
                bool need          = !running;
                if (plan && now - d.orderedAt < (running ? 0.25 : 0.5)) {
                    need = false; // re-aimed at most 4 times a second, a new order at most twice
                }
                else if (running && now - d.orderedAt >= 0.15) {
                    const float ox = d.orderedGoal[0] - placed[0], oz = d.orderedGoal[2] - placed[2];
                    const float left  = std::sqrt(ox * ox + oz * oz);
                    const float along = left > 0.01f ? (ox * d.dir[0] + oz * d.dir[1]) / left : -1.0f;
                    need = left < back + lead * 0.5f || along < (plan ? 0.985f : 0.94f) || std::fabs(wanted - d.orderedSpeed) > std::max(0.5f, (plan ? 0.1f : 0.15f) * wanted);
                }
                if (!need) {
                    return;
                }
                NavPos navPos {};
                float goal[3] {player[0] + d.dir[0] * lead, player[1], player[2] + d.dir[1] * lead};
                if (!ProjectNav(agent, goal, &navPos)) {
                    // A goal off the nav-mesh (a cliff, water): a nearer one; none, the placement alone.
                    goal[0] = player[0] + d.dir[0] * kFormLeadMin * 0.5f;
                    goal[2] = player[2] + d.dir[1] * kFormLeadMin * 0.5f;
                    if (!ProjectNav(agent, goal, &navPos)) {
                        return;
                    }
                }
                ++d.orders;
                if (!(running && CallRetarget(d.action, d.target, &navPos, wanted, noFacing))) {
                    ReleaseFormOrder(d, true);
                    if (!CallPushMoveTo(agent, &navPos, wanted, &d.action, &d.target, noFacing)) {
                        return;
                    }
                    ++d.pushes;
                }
                std::memcpy(d.orderedGoal, goal, sizeof(goal));
                d.orderedSpeed = wanted;
                d.orderedAt    = now;
                return;
            }
            // Standing. The stop: one order to a point a little ahead of it on its way (its native stop, from
            // its speed), ending facing as the player faces; given back once there, so that it idles natively
            // (a locked order on a reached goal left the human in a T-pose). The running order's goal is
            // metres ahead: let go of without a stop, it ran on there.
            const float facing[3] {std::sin(heading), 0.0f, std::cos(heading)};
            if (gFormPlan.load(std::memory_order_relaxed)) {
                // The plan's own stop, now: a graceful stop request on the running one (its Stop segment from
                // its speed), the order given back a little later so that it idles natively. Pulled gently to its
                // place only past 2 m (no snap).
                {
                    const float home[3] {player[0] - behind * d.dir[0], player[1], player[2] - behind * d.dir[1]};
                    if (Horizontal(at, home) > 2.0f) {
                        const float k = 1.0f - std::exp(-dt / 0.6f);
                        float placed[3];
                        for (int i = 0; i < 3; ++i) {
                            placed[i] = at[i] + (home[i] - at[i]) * k;
                        }
                        d.correction += Horizontal(placed, at);
                        CallPlace(agent, placed, nullptr);
                    }
                }
                if (!d.stopGiven) {
                    d.stopGiven = true;
                    d.orderedAt = now;
                    uint32_t id = 0;
                    if (d.action && ReadU32(d.action + 0x68, &id) && id && CallMoveStop(agent, id)) {
                        ++d.orders;
                    }
                    d.orderedSpeed = 0.0f;
                }
                else if (d.action && (!ActionRunning(d.action) || now - d.orderedAt > 1.5)) {
                    ReleaseFormOrder(d, true);
                }
                return;
            }
            if (!d.stopGiven) {
                d.stopGiven = true;
                const float run = std::clamp(d.orderedSpeed * 0.3f, 1.0f, 4.0f);
                const float stop[3] {at[0] + d.dir[0] * run, at[1], at[2] + d.dir[1] * run};
                NavPos navPos {};
                if (d.action && ProjectNav(agent, stop, &navPos)) {
                    ++d.orders;
                    if (!(ActionRunning(d.action) && CallRetarget(d.action, d.target, &navPos, std::clamp(d.orderedSpeed, 0.8f, maxSpeed), facing))) {
                        ReleaseFormOrder(d, true);
                        if (CallPushMoveTo(agent, &navPos, 1.5f, &d.action, &d.target, facing)) {
                            ++d.pushes;
                        }
                    }
                    std::memcpy(d.stopAt, stop, sizeof(stop));
                    d.orderedSpeed = 0.0f;
                    d.orderedAt    = now;
                }
                else {
                    ReleaseFormOrder(d, true);
                }
                return;
            }
            if (d.action && (!ActionRunning(d.action) || Horizontal(at, d.stopAt) < 0.8f || now - d.orderedAt > 3.0)) {
                ReleaseFormOrder(d, true);
            }
            // Left far from its standing player (a slow walk under the start speed, a short hop): blended
            // back, no order.
            if (!d.action && lag > behind + 4.0f) {
                const float home[3] {player[0] - behind * facing[0], player[1], player[2] - behind * facing[2]};
                const float k = 1.0f - std::exp(-dt / kFormEase);
                float placed[3];
                for (int i = 0; i < 3; ++i) {
                    placed[i] = at[i] + (home[i] - at[i]) * k;
                }
                d.correction += Horizontal(placed, at);
                CallPlace(agent, placed, &heading);
            }
        }

        void DropHumanOrder() {
            ResetFormDrive(gFormDrive);
            if (gHuman.target) {
                gRelease(gHuman.target);
            }
            if (gHuman.action) {
                gRelease(gHuman.action);
            }
            gHuman.action = gHuman.target = 0;
        }

        uintptr_t HumanAgent() {
            uintptr_t handle = 0, agent = 0;
            return gHuman.record && ReadPointer(gHuman.record + kRecordAgentHandle, &handle) && handle && ReadPointer(handle + kHandleEntity, &agent) ? agent : 0;
        }

        // A flying form's server agent, every tick: on the Na'vi, raised by `hover` while the Na'vi is
        // on foot (riding an ikran, the Na'vi is in the air already), facing as it faces. Its replica is
        // placed on the Na'vi by the follow (retarget.cpp) every frame anyway; the server agent is kept
        // there so that it streams, and so that the flight state below is driven from where it is.
        void FlyFormAgent(uintptr_t agent, uintptr_t me, const float navi[3], float hover) {
            float heading = 0.0f;
            ReadFloat(me + 0xA0, &heading);
            const bool riding = GetLocalMount().mounted != 0;
            const float at[3] {navi[0], navi[1] + (riding ? 0.0f : hover), navi[2]};
            PlaceAgent(agent, at, heading);
            DriveFormFlight(agent, at, heading);
        }

        void UpdateHumanPlayer(uintptr_t worldOwner) {
            // A human left by a module before a reload: removed.
            if (const uint64_t g0 = Keep::Get(Keep::Slot::HumanGroup0), g1 = Keep::Get(Keep::Slot::HumanGroup1); (g0 || g1) && !gHuman.record) {
                const uint64_t group[2] {g0, g1};
                DespawnNpcGroup(group);
                Keep::Set(Keep::Slot::HumanGroup0, 0);
                Keep::Set(Keep::Slot::HumanGroup1, 0);
            }
            if (!gHuman.wanted.load()) {
                if (gHuman.record) {
                    DropHumanOrder();
                    DespawnNpcGroup(gHuman.group);
                    Keep::Set(Keep::Slot::HumanGroup0, 0);
                    Keep::Set(Keep::Slot::HumanGroup1, 0);
                    Core::Trace("human: despawned");
                    gHuman.record = 0;
                }
                return;
            }
            // New clothes: the human is made again (its look is read when its replica is built).
            if (gHuman.respawn.exchange(false) && gHuman.record) {
                DropHumanOrder();
                DespawnNpcGroup(gHuman.group);
                Keep::Set(Keep::Slot::HumanGroup0, 0);
                Keep::Set(Keep::Slot::HumanGroup1, 0);
                Core::Trace("human: made again with new clothes");
                gHuman.record = 0;
            }
            uintptr_t me = 0, a = 0, b = 0;
            float navi[3] {};
            if (!ReadPointer(worldOwner + 0x60, &a) || !a || !ReadPointer(a + 0x10, &b) || !b || !ReadPointer(b + 0xA0, &me) || !me || !ReadPosition(me, navi)) {
                return;
            }
            const double now = PreciseSeconds();
            if (!gHuman.record) {
                std::string config;
                {
                    std::lock_guard lock(gHuman.configMutex);
                    config = gHuman.config;
                }
                float heading = 0.0f;
                ReadFloat(me + 0xA0, &heading);
                const float at[3] {navi[0] + 1.5f * std::cos(heading), navi[1], navi[2] - 1.5f * std::sin(heading)};
                uintptr_t record      = 0;
                const uintptr_t agent = SpawnNpcAt(config.c_str(), at, heading, &record);
                if (!record || !ReadNpcGroup(record, gHuman.group)) {
                    Core::Trace("human: %s could not be spawned", config.c_str());
                    gHuman.wanted = false;
                    return;
                }
                gHuman.record = record;
                Keep::Set(Keep::Slot::HumanGroup0, gHuman.group[0]);
                Keep::Set(Keep::Slot::HumanGroup1, gHuman.group[1]);
                std::memcpy(gHuman.lastNavi, navi, sizeof(navi));
                gHuman.lastAt      = now;
                gHuman.velocity[0] = gHuman.velocity[1] = 0.0f;
                Core::Trace("human: %s spawned (agent %p)", config.c_str(), reinterpret_cast<void *>(agent));
                // Its look in the same server tick, before the client builds the replica.
                std::vector<std::string> look;
                {
                    std::lock_guard lock(gHuman.configMutex);
                    look = gHuman.look;
                }
                EntityGuid guid;
                if (!look.empty() && agent && ReadEntityGuid(agent, &guid)) {
                    Core::Trace("human: look of %zu parts %s", look.size(), SetEntityLook(guid, ExpandLookParts(look)) ? "set" : "NOT set");
                }
                return;
            }
            const uintptr_t agent = HumanAgent();
            float human[3] {};
            if (!agent || !ReadPosition(agent, human)) {
                Core::Trace("human: its agent is gone: spawned again");
                DropHumanOrder();
                gHuman.record = 0;
                return;
            }
            if (gHuman.tame.load()) {
                TameFormNpc(agent, gHuman.record, worldOwner);
            }
            if (gHuman.form.load()) {
                // A form's body (a thanator, an AMP suit) out of the server's physics: about the Na'vi, it
                // pushed our character (the human keeps a metre behind and was never taken out).
                DisableFollowerPhantoms(agent);
                if (gHuman.flying.load()) {
                    DropHumanOrder();
                    FlyFormAgent(agent, me, navi, gHuman.hover.load());
                    return;
                }
            }
            // The Na'vi's velocity, from its positions, smoothed over about 0.15 s.
            const double dt = now - gHuman.lastAt;
            if (dt > 0.001) {
                const float k = static_cast<float>(std::min(1.0, dt / 0.15));
                for (int i = 0; i < 2; ++i) {
                    const float measured = (navi[i * 2] - gHuman.lastNavi[i * 2]) / static_cast<float>(dt);
                    gHuman.velocity[i] += (measured - gHuman.velocity[i]) * k;
                }
            }
            std::memcpy(gHuman.lastNavi, navi, sizeof(navi));
            gHuman.lastAt = now;
            if (gHuman.form.load()) {
                // A ground form: placed with the Na'vi every tick, its gait from move orders (DriveForm).
                float naviHeading = 0.0f;
                ReadFloat(me + 0xA0, &naviHeading);
                DriveForm(gFormDrive, agent, navi, naviHeading, gHuman.velocity, gHuman.behind.load(), gHuman.maxSpeed.load(), 0);
                return;
            }
            const float distance = Horizontal(human, navi);
            {
                static double tracedAt = 0.0;
                if (now - tracedAt >= 1.0) {
                    tracedAt = now;
                    Core::Trace("human: Na'vi %.1f %.1f %.1f at %.1f m/s, human %.1f %.1f %.1f, %.1f m apart, order %p", navi[0], navi[1], navi[2],
                        std::sqrt(gHuman.velocity[0] * gHuman.velocity[0] + gHuman.velocity[1] * gHuman.velocity[1]), human[0], human[1], human[2], distance, reinterpret_cast<void *>(gHuman.action));
                }
            }
            if (distance > kHumanTeleportAt) {
                DropHumanOrder();
                float heading = 0.0f;
                ReadFloat(me + 0xA0, &heading);
                Core::Trace("human: %.1f m behind: teleported (%s)", distance, CallTeleport(agent, navi, heading) ? "done" : "FAILED");
                return;
            }
            const float speed = std::sqrt(gHuman.velocity[0] * gHuman.velocity[0] + gHuman.velocity[1] * gHuman.velocity[1]);
            // The Na'vi stands: one last order to where it is, ending facing as it does (given once).
            const bool standing = speed < 0.3f;
            if (standing && gHuman.stoppedFacing) {
                // Arrived after the stop's order: the order unlocked and given back, so that it ends
                // and the NPC idles natively (left locked on a reached goal, it stood in a T-pose).
                if (gHuman.action && distance < 1.6f) {
                    WriteByte(gHuman.action + kActionLocked, 0);
                    DropHumanOrder();
                    Core::Trace("human: stopped, its order given back");
                }
                return;
            }
            // Where the Na'vi will be, kept a metre behind it: on it, the two bodies overlapped and the
            // order never ended (a T-pose).
            float naviHeadingNow = 0.0f;
            ReadFloat(me + 0xA0, &naviHeadingNow);
            const float behind = gHuman.behind.load();
            const float goal[3] {navi[0] + gHuman.velocity[0] * kHumanLead - behind * std::sin(naviHeadingNow), navi[1], navi[2] + gHuman.velocity[1] * kHumanLead - behind * std::cos(naviHeadingNow)};
            // Its speed, and a little more when it is behind.
            const float wanted = std::clamp(speed + std::max(0.0f, distance - behind) * 0.8f, 0.8f, gHuman.maxSpeed.load());
            // A goal under a metre from it would make it step aside or back: kept on the last one
            // (but for the stop's order, which only turns it).
            if (!standing && gHuman.action && Horizontal(human, goal) < 1.0f) {
                return;
            }
            NavPos navPos {};
            if (!ProjectNav(agent, goal, &navPos)) {
                return;
            }
            // Moving: no facing given, it faces its way as the game's NPCs do (a facing made it run
            // sideways). Stopping: it ends facing where the Na'vi faces.
            float naviHeading = 0.0f;
            ReadFloat(me + 0xA0, &naviHeading);
            const float facing[3] {standing ? std::sin(naviHeading) : 0.0f, 0.0f, standing ? std::cos(naviHeading) : 0.0f};
            gHuman.stoppedFacing = standing;
            // A finished order no longer moves it: given anew when it stood still 0.5 s while wanted moving.
            const float moved = Horizontal(human, gHuman.lastHuman);
            std::memcpy(gHuman.lastHuman, human, sizeof(human));
            if (moved < 0.01f) {
                if (gHuman.stuckSince == 0.0) {
                    gHuman.stuckSince = now;
                }
                else if (now - gHuman.stuckSince > 0.5) {
                    DropHumanOrder();
                    gHuman.stuckSince = 0.0;
                }
            }
            else {
                gHuman.stuckSince = 0.0;
            }
            if (gHuman.action && CallRetarget(gHuman.action, gHuman.target, &navPos, wanted, facing)) {
                return;
            }
            DropHumanOrder();
            CallPushMoveTo(agent, &navPos, wanted, &gHuman.action, &gHuman.target, facing);
        }
    } // namespace

    void SetHumanPlayer(bool on, const std::string &config, bool followOnly) {
        gHumanFollowOnly = followOnly;
        if (!config.empty()) {
            std::lock_guard lock(gHuman.configMutex);
            gHuman.config = config;
        }
        gHuman.wanted = on;
        Core::Trace("human: %s", on ? "playing as a human" : "back to the Na'vi");
    }

    void SetHumanPlayerMotion(bool form, bool flying, float maxSpeed, float behind, float hover) {
        gHuman.form     = form;
        gHuman.flying   = flying;
        gHuman.maxSpeed = form ? std::clamp(maxSpeed, 1.0f, 30.0f) : kHumanMaxSpeed;
        gHuman.behind   = form ? std::clamp(behind, 0.5f, 6.0f) : 1.0f;
        gHuman.hover    = form && flying ? std::clamp(hover, 0.0f, 20.0f) : 0.0f;
    }

    void SetFormPilot(bool on) {
        gFormPilot = on;
    }

    bool FormPilot() {
        return gFormPilot.load();
    }

    void SetFormPilotStopMode(int mode) {
        gPilotStopMode = mode;
    }

    void SetFormPilotIntent(float x, float z, float speed) {
        gPilotX     = x;
        gPilotZ     = z;
        gPilotSpeed = speed;
    }

    void SetFormPlanAnimation(bool on) {
        gFormPlan = on;
    }

    bool FormPlanAnimation() {
        return gFormPlan.load();
    }

    void SetFormDirectAnimation(bool on) {
        gFormDirect = on;
    }

    bool FormDirectAnimation() {
        return gFormDirect.load();
    }

    void SetHumanPlayerTame(bool tame) {
        gHuman.tame = tame;
    }

    uintptr_t HumanPlayerAgent() {
        return gHuman.respawn.load() ? 0 : HumanAgent();
    }

    void RespawnHumanPlayer() {
        gHuman.respawn = true;
    }

    void SetHumanPlayerLook(const std::vector<std::string> &parts, bool respawn) {
        {
            std::lock_guard lock(gHuman.configMutex);
            gHuman.look = parts;
        }
        if (respawn) {
            gHuman.respawn = true;
        }
    }

    void HumanPlayerFrame() {
        const bool wanted = gHuman.wanted.load();
        LocalPlayerState local;
        if (!ReadLocalPlayer(local)) {
            return;
        }
        // The Na'vi stays shown until the human follows it (its replica built, the retarget on): hidden at
        // once, we were nobody for the 5-8 s the human took to come (2026-12-10).
        if (wanted && !gHumanFollowOnly.load() && (gHumanHidden.load() || RetargetFollowing())) {
            SetAgentVisible(local.entity, false);
            SetHumanCamera(true);
            gHumanHidden = true;
        }
        else if (gHumanHidden.exchange(false)) {
            SetAgentVisible(local.entity, true);
            SetHumanCamera(false);
        }
    }

    std::string WalkNpcTo(uintptr_t agent, const float position[3], float speed) {
        NavPos navPos {};
        if (!ProjectNav(agent, position, &navPos)) {
            return "off the nav-mesh";
        }
        uintptr_t action = 0, target = 0;
        if (!CallPushMoveTo(agent, &navPos, speed, &action, &target)) {
            return "the move order was refused";
        }
        // Our references on the action and its target: released at once, the game keeps its own.
        if (target) {
            gRelease(target);
        }
        if (action) {
            gRelease(action);
        }
        char out[96];
        std::snprintf(out, sizeof(out), "walking to %.1f %.1f %.1f at %.1f m/s", navPos.x, navPos.y, navPos.z, speed);
        return out;
    }

    namespace {
        // One copy of a server NPC driven to its owner's pose (DriveNpcTo), server thread only.
        struct NpcDriver {
            uintptr_t action = 0, target = 0;
            bool stoppedFacing = false; // the stop's order (with the owner's heading) given
            double stuckSince  = 0.0;
            float last[3] {};
        };
        std::map<uint64_t, NpcDriver> gNpcDrivers;
        constexpr float kNpcLead       = 0.4f; // s ahead of the owner's pose, as the pose is late
        constexpr float kNpcMaxSpeed   = 10.0f;
        constexpr float kNpcTeleportAt = 8.0f;

        void DropNpcOrder(NpcDriver &driver, bool unlock) {
            if (driver.action && unlock) {
                WriteByte(driver.action + kActionLocked, 0);
            }
            if (driver.target) {
                gRelease(driver.target);
            }
            if (driver.action) {
                gRelease(driver.action);
            }
            driver.action = driver.target = 0;
        }
    } // namespace

    // The record is checked first (RecordAlive: still a spawn record, with an agent): the callers
    // keep it across ticks, and the game may have freed it since (despawned, a new world).
    bool ReadNpcPose(uintptr_t record, NpcPose &pose) {
        const uintptr_t agent = RecordAlive(record) ? AgentOf(record) : 0;
        return agent && ReadPosition(agent, pose.position) && ReadFloat(agent + 0xA0, &pose.heading);
    }

    bool ReadEntityPosition(uintptr_t entity, float position[3]) {
        return entity && ReadPosition(entity, position);
    }

    uintptr_t NpcAgent(uintptr_t record) {
        return RecordAlive(record) ? AgentOf(record) : 0;
    }

    void DriveFormNpcTo(uint64_t key, uintptr_t record, const NpcPose &pose, float behind, float maxSpeed) {
        const uintptr_t agent = RecordAlive(record) ? AgentOf(record) : 0;
        if (!agent) {
            return;
        }
        DriveForm(gFormDrives[key], agent, pose.position, pose.heading, pose.velocity, std::clamp(behind, 0.5f, 6.0f), std::clamp(maxSpeed, 1.0f, 30.0f), key & 0x000FFFFFFFFFFFFFull);
    }

    void ForgetNpcDriver(uint64_t key) {
        if (const auto form = gFormDrives.find(key); form != gFormDrives.end()) {
            ResetFormDrive(form->second);
            gFormDrives.erase(form);
        }
        const auto found = gNpcDrivers.find(key);
        if (found == gNpcDrivers.end()) {
            return;
        }
        DropNpcOrder(found->second, true);
        gNpcDrivers.erase(found);
    }

    void DriveNpcTo(uint64_t key, uintptr_t record, const NpcPose &pose) {
        const uintptr_t agent = RecordAlive(record) ? AgentOf(record) : 0;
        float at[3] {};
        if (!agent || !HasLocomotion() || !ReadPosition(agent, at)) {
            return;
        }
        NpcDriver &d         = gNpcDrivers[key];
        const float distance = Horizontal(at, pose.position);
        if (distance > kNpcTeleportAt || std::abs(at[1] - pose.position[1]) > 4.0f) {
            DropNpcOrder(d, true);
            d.stoppedFacing = false;
            CallTeleport(agent, pose.position, pose.heading);
            return;
        }
        const float speed   = std::sqrt(pose.velocity[0] * pose.velocity[0] + pose.velocity[1] * pose.velocity[1]);
        const bool standing = speed < 0.3f;
        if (standing && d.stoppedFacing) {
            if (distance < 1.5f) {
                // Arrived: the order unlocked and given back, so that it ends and the NPC idles
                // natively (a locked order on a reached goal leaves it in a T-pose).
                if (d.action && distance < 0.6f) {
                    DropNpcOrder(d, true);
                }
                return;
            }
            d.stoppedFacing = false; // drifted away while standing: walked back
        }
        const float goal[3] {pose.position[0] + (standing ? 0.0f : pose.velocity[0] * kNpcLead), pose.position[1], pose.position[2] + (standing ? 0.0f : pose.velocity[1] * kNpcLead)};
        // A goal under a metre from it would make it step aside: kept on the last one while moving.
        if (!standing && d.action && Horizontal(at, goal) < 1.0f) {
            return;
        }
        if (standing && !d.action && distance < 0.3f) {
            d.stoppedFacing = true;
            return;
        }
        NavPos navPos {};
        if (!ProjectNav(agent, goal, &navPos)) {
            if (distance > 3.0f) {
                DropNpcOrder(d, true);
                CallTeleport(agent, pose.position, pose.heading);
            }
            return;
        }
        // Moving: no facing (it faces its way, as the game's NPCs do). Stopping: the owner's heading.
        const float facing[3] {standing ? std::sin(pose.heading) : 0.0f, 0.0f, standing ? std::cos(pose.heading) : 0.0f};
        d.stoppedFacing    = standing;
        const float wanted = std::clamp(speed + std::max(0.0f, distance - 0.5f) * 0.8f, 0.8f, kNpcMaxSpeed);
        // A finished order no longer moves it: given anew when it stood still 0.5 s.
        const double now = PreciseSeconds();
        if (Horizontal(at, d.last) < 0.01f) {
            if (d.stuckSince == 0.0) {
                d.stuckSince = now;
            }
            else if (now - d.stuckSince > 0.5) {
                DropNpcOrder(d, false);
                d.stuckSince = 0.0;
            }
        }
        else {
            d.stuckSince = 0.0;
        }
        std::memcpy(d.last, at, sizeof(at));
        if (d.action && CallRetarget(d.action, d.target, &navPos, wanted, facing)) {
            return;
        }
        DropNpcOrder(d, false);
        CallPushMoveTo(agent, &navPos, wanted, &d.action, &d.target, facing);
    }

    bool SetNpcActivity(uintptr_t record, const std::string &state) {
        if (state.empty()) {
            gActivityLoops.erase(record);
            return true;
        }
        if (state.size() > 14 || !RecordAlive(record)) {
            return false;
        }
        gActivityLoops[record] = state;
        return CallOrderAnimationState(record, state.c_str());
    }

    // --- Forms under our control (docs/design/forms.md 7, static RE 2026-12-11) ---
    namespace {
        constexpr uintptr_t kAgentFaction      = 0x488;    // faction data: GUID at +0, relation table at +0x30
        constexpr uintptr_t kSetFactionSlot    = 0x250;    // server agent vtable (old 0x145975C38)
        constexpr uintptr_t kSetFactionRva     = 0xD70710; // SetFaction(agent, faction*), old 0x140D706F0
        constexpr uintptr_t kPerceptionEnabled = 0x58;

        uintptr_t PlayerServerAgent(uintptr_t worldOwner) {
            uintptr_t a = 0, b = 0, me = 0;
            return worldOwner && ReadPointer(worldOwner + 0x60, &a) && a && ReadPointer(a + 0x10, &b) && b && ReadPointer(b + 0xA0, &me) ? me : 0;
        }

        bool CallSetFaction(uintptr_t agent, uintptr_t faction) {
            __try {
                const uintptr_t vtable = *reinterpret_cast<const uintptr_t *>(agent);
                const uintptr_t fn     = *reinterpret_cast<const uintptr_t *>(vtable + kSetFactionSlot);
                if (fn != gBase + kSetFactionRva) {
                    return false; // another agent class: not the setter we read
                }
                reinterpret_cast<void(__fastcall *)(uintptr_t, uintptr_t)>(fn)(agent, faction);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    void TameFormNpc(uintptr_t agent, uintptr_t record, uintptr_t worldOwner) {
        if (!agent) {
            return;
        }
        const char *what[3] {nullptr, nullptr, nullptr};
        // Its brain off (what Script:AgentDisablePerception does): no perception, no behaviour tree, so
        // no grazing, wandering or fleeing (the hexapede ran from the Na'vi it followed, 2026-12-10)
        // and no combat (the AMP suit shot the player it was laid over). Our locked move orders then
        // are the only actions it gets.
        uintptr_t npc = 0, perception = 0;
        uint32_t enabled = 0;
        if (ReadPointer(agent + kAgentNpc, &npc) && npc && ReadPointer(npc + kNpcPerception, &perception) && perception && ReadU32(perception + kPerceptionEnabled, &enabled) && (enabled & 0xFF)) {
            what[0] = CallPerceptionOff(agent) ? "brain off" : "brain off FAILED";
        }
        // The DoNothing order on its record: the record's order layer gives it nothing to do either, and
        // the brain stays off whatever re-enables it (it is on only while the order does not control
        // the agent).
        if (record && RecordAlive(record) && !HasDoNothingOrder(record)) {
            what[1] = CallOrderDoNothing(record) ? "DoNothing order" : "DoNothing order REFUSED";
        }
        // The player's faction: the world treats it as it treats the player (the Resistance a friend, the
        // RDA an enemy) and it is the player's friend. SetFaction also writes the faction into the
        // replicated agent state: the client replica gets it.
        const uintptr_t me = PlayerServerAgent(worldOwner);
        uintptr_t faction = 0, current = 0;
        if (me && me != agent && ReadPointer(me + kAgentFaction, &faction) && faction && ReadPointer(agent + kAgentFaction, &current) && current != faction) {
            what[2] = CallSetFaction(agent, faction) ? "player's faction" : "faction NOT set (other setter)";
        }
        if (what[0] || what[1] || what[2]) {
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 48) {
                Core::Trace("forms: agent %p tamed: %s%s%s%s%s", reinterpret_cast<void *>(agent), what[0] ? what[0] : "", what[0] && (what[1] || what[2]) ? ", " : "", what[1] ? what[1] : "",
                    what[1] && what[2] ? ", " : "", what[2] ? what[2] : "");
            }
        }
    }

    std::vector<std::string> NpcConfigNames() {
        std::lock_guard lock(gMountConfigMutex);
        std::vector<std::string> names = gConfigNames;
        std::sort(names.begin(), names.end());
        return names;
    }

    std::string MountConfigOf(int type) {
        if (type < 0 || type > 1) {
            return {};
        }
        std::lock_guard lock(gMountConfigMutex);
        return gMountConfig[type];
    }

    bool ReadNpcGroup(uintptr_t record, uint64_t group[2]) {
        return record && ReadPointer(record + kRecordGroup, reinterpret_cast<uintptr_t *>(&group[0])) && ReadPointer(record + kRecordGroup + 8, reinterpret_cast<uintptr_t *>(&group[1]))
            && (group[0] || group[1]);
    }

    void DespawnNpcGroup(const uint64_t group[2]) {
        const uintptr_t manager = CurrentSpawnManager();
        if (!manager || !gDespawnGroup || !(group[0] || group[1])) {
            return;
        }
        CallDespawn(manager, group);
    }

    bool PlaceAgent(uintptr_t agent, const float position[3], float heading) {
        if (!gSetPosition || !gSetHeading || !gSyncMatrix) {
            return false;
        }
        return CallPlace(agent, position, &heading);
    }

    bool PlaceEntity(uintptr_t entity, const float position[3], float heading) {
        if (!gSetPosition || !gSetHeading || !gSyncMatrix) {
            return false;
        }
        return CallPlaceEntity(entity, position, heading);
    }

    bool GetPuppetStats(uint64_t playerId, PuppetStats &stats) {
        std::lock_guard lock(gRequestMutex);
        for (const auto &[id, published] : gStats) {
            if (id == playerId) {
                stats = published;
                return true;
            }
        }
        return false;
    }

    void SetExactPlacement(bool exact) {
        gExactPlacement = exact;
    }

    void SetNpcConfig(const std::string &name) {
        std::lock_guard lock(gRequestMutex);
        gNpcConfigName = name;
    }

    void RequestTestDespawn() {
        std::lock_guard lock(gRequestMutex);
        gDespawnRequested = true;
        gRequestPending   = true;
    }

    bool ReadAgentConfigName(uintptr_t agent, char *name, size_t size) {
        uintptr_t holder = 0, config = 0;
        return agent && ReadPointer(agent + kAgentConfigHolder, &holder) && holder && ReadPointer(holder + kConfigHolderConfig, &config) && config && ReadEngineString(config + kConfigName, name, size);
    }
    namespace {
        // The game's own setter, hooked: while an agent is hidden by us, every call for it (local
        // player controllers show the player again every frame) hides it instead.
        using SetVisible_t             = void(__fastcall *)(uintptr_t, uint8_t);
        SetVisible_t SetVisible_original = nullptr;
        std::atomic<uintptr_t> gHiddenAgent {0};
        // Replicas of parked characters (their player left), hidden where they stand.
        std::atomic<uintptr_t> gHiddenReplicas[16] {};

        bool IsHiddenByUs(uintptr_t agent) {
            if (agent == gHiddenAgent.load(std::memory_order_relaxed)) {
                return true;
            }
            for (const auto &slot : gHiddenReplicas) {
                if (slot.load(std::memory_order_relaxed) == agent) {
                    return true;
                }
            }
            return false;
        }

        void __fastcall SetVisible(uintptr_t agent, uint8_t visible) {
            if (agent && IsHiddenByUs(agent)) {
                visible = 0;
            }
            SetVisible_original(agent, visible);
        }

        // The per-frame visibility pass (0x1437CC170) hides an agent whenever this check
        // (0x144264050(ctx, agent), cinematic/scripted hiding) says so: answered "hidden" for ours.
        using HiddenCheck_t              = bool(__fastcall *)(uintptr_t, uintptr_t);
        HiddenCheck_t HiddenCheck_original = nullptr;

        bool __fastcall HiddenCheck(uintptr_t ctx, uintptr_t agent) {
            if (agent && IsHiddenByUs(agent)) {
                return true;
            }
            return HiddenCheck_original(ctx, agent);
        }

        bool HookSetVisible() {
            // Called from the game's thread and the network thread: the second caller's MH_CreateHook
            // failed on the hook the first had just made and marked it failed (2026-12-09).
            static std::mutex mutex;
            std::lock_guard lock(mutex);
            static int state = 0; // 0 not tried, 1 hooked, 2 failed
            if (state == 0) {
                const uintptr_t base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                const uintptr_t target = base + 0x3819830;
                // mov dword [rcx+0C4Ch], 0BF800000h
                const bool ok = std::memcmp(reinterpret_cast<const void *>(target), "\xC7\x81\x4C\x0C\x00\x00\x00\x00\x80\xBF", 10) == 0
                                && MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&SetVisible), reinterpret_cast<void **>(&SetVisible_original)) == MH_OK
                                && MH_EnableHook(reinterpret_cast<void *>(target)) == MH_OK;
                const uintptr_t check = base + 0x4264050;
                // mov [rsp+8],rbx; mov [rsp+10h],rsi; push rdi; sub rsp,20h; lea rdi,[rcx+28h]
                const bool checkOk = std::memcmp(reinterpret_cast<const void *>(check), "\x48\x89\x5C\x24\x08\x48\x89\x74\x24\x10\x57\x48\x83\xEC\x20\x48\x8D\x79\x28", 19) == 0
                                     && MH_CreateHook(reinterpret_cast<void *>(check), reinterpret_cast<LPVOID>(&HiddenCheck), reinterpret_cast<void **>(&HiddenCheck_original)) == MH_OK
                                     && MH_EnableHook(reinterpret_cast<void *>(check)) == MH_OK;
                state = ok && checkOk ? 1 : 2;
                Core::Trace("human: agent visibility setter %s, hidden check %s", ok ? "hooked" : "NOT hooked", checkOk ? "hooked" : "NOT hooked");
            }
            return state == 1;
        }

        bool WriteVisible(uintptr_t clientAgent, bool visible) {
            __try {
                *reinterpret_cast<float *>(clientAgent + 0xC4C)   = -1.0f;
                *reinterpret_cast<uint8_t *>(clientAgent + 0xCEC) = visible ? 1 : 0;
                *reinterpret_cast<uint8_t *>(clientAgent + 0xCED) = 1;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    bool SetAgentVisible(uintptr_t clientAgent, bool visible) {
        if (!clientAgent) {
            return false;
        }
        HookSetVisible();
        if (!visible) {
            // Hidden through the game's own hiding check: no fight over the flags.
            gHiddenAgent = clientAgent;
            return true;
        }
        else if (gHiddenAgent.load() == clientAgent) {
            gHiddenAgent = 0;
        }
        else {
            return true;
        }
        return WriteVisible(clientAgent, visible);
    }
    bool SetReplicaHidden(uintptr_t clientAgent, bool hidden) {
        if (!clientAgent || !HookSetVisible()) {
            return false;
        }
        for (auto &slot : gHiddenReplicas) {
            if (slot.load() == clientAgent) {
                if (!hidden) {
                    slot = 0;
                }
                return true;
            }
        }
        if (!hidden) {
            return true;
        }
        for (auto &slot : gHiddenReplicas) {
            uintptr_t empty = 0;
            if (slot.compare_exchange_strong(empty, clientAgent)) {
                return true;
            }
        }
        return false;
    }

    void SetWorldRules(float hour, bool frozen, bool ambient) {
        gRuleHour    = hour;
        gRuleFrozen  = frozen;
        gRuleAmbient = ambient;
        ++gRuleVersion;
    }

    void FollowSharedWeather(int state, bool immediate) {
        if (state < 0 || state > 5) {
            return;
        }
        if (gWeatherState.exchange(state) != state) {
            gWeatherImmediate = immediate;
            ++gWeatherVersion;
        }
    }

    void FollowSharedTime(float hour, bool frozen) {
        gSyncHour   = hour;
        gSyncFrozen = frozen;
        ++gSyncVersion;
    }

    float LastWorldHour() {
        return gLastHour.load();
    }

    void SetWorldPopulation(uint8_t kinds) {
        kinds &= Shared::RPC::Population::kAll;
        if (gPopulation.exchange(kinds) != kinds) {
            std::ofstream(PopulationFile(), std::ios::trunc) << static_cast<unsigned>(kinds) << "\n";
            Core::Trace("world: population now 0x%02X (server rule)", kinds);
        }
    }

    void SetHudHidden(bool hidden) {
        static int state = 0; // 0 not hooked yet, 1 hooked, 2 failed
        if (state == 0) {
            const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto any  = base + 0x2C1B060, top = base + 0x2C746E0;
            // mov eax,[rcx+18h]; sub eax,1 / cmp dword [rcx+18h],0
            const bool ok = std::memcmp(reinterpret_cast<const void *>(any), "\x8B\x41\x18\x83\xE8\x01", 6) == 0 && std::memcmp(reinterpret_cast<const void *>(top), "\x83\x79\x18\x00", 4) == 0
                            && MH_CreateHook(reinterpret_cast<void *>(any), reinterpret_cast<LPVOID>(&AnyHasFlags), reinterpret_cast<void **>(&AnyHasFlags_original)) == MH_OK
                            && MH_CreateHook(reinterpret_cast<void *>(top), reinterpret_cast<LPVOID>(&TopHasFlags), reinterpret_cast<void **>(&TopHasFlags_original)) == MH_OK
                            && MH_EnableHook(reinterpret_cast<void *>(any)) == MH_OK && MH_EnableHook(reinterpret_cast<void *>(top)) == MH_OK;
            state = ok ? 1 : 2;
            Core::Trace("hud: stack flag checks %s", ok ? "hooked" : "NOT hooked");
        }
        gHideHud = hidden;
    }
    void RequestQuestDump() {
        gQuestDump = true;
    }

    void RequestQuestSkip() {
        gQuestSkip = true;
    }
} // namespace AvatarMP::Game
