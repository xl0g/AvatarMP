#include <utils/safe_win32.h>

#include "server_world.h"

#include "patterns.h"

#include "core/application.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <mutex>
#include <utility>
#include <cstdio>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        using WorldOwnerTick_t                = void(__fastcall *)(uintptr_t);
        WorldOwnerTick_t WorldOwnerTick_original = nullptr;

        // Build-specific (2026-03-19): the server realm's singleton, which holds the NPC config
        // database. Found by its loads in SpawnNPCByConfigId (docs/re/spawn.md, section 2).
        constexpr uintptr_t kServerRealmObjectRva = 0x98ADBC0;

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

        // Writes every NPC config (UUID and name) to npc_configs.txt in the client folder, once.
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
                    fprintf(file, "%016llX%016llX  %p  %s\n", static_cast<unsigned long long>(uuid0), static_cast<unsigned long long>(uuid1), reinterpret_cast<void *>(config), name);
                    ++named;
                }
            }
            fclose(file);
            Core::Trace("server: %u NPC configs (%u named) written to npc_configs.txt", count, named);
        }

        // The spawn manager keeps its world at +0x48. Looks, one pointer deep, through the objects
        // `owner` points to within `span` bytes for one whose +0x328 holds such a manager, or that is
        // such a manager itself, and traces what it finds.
        void SearchSpawnManager(const char *label, uintptr_t owner, uintptr_t span) {
            int found = 0;
            for (uintptr_t offset = 0; offset < span && found < 8; offset += 8) {
                uintptr_t candidate = 0, back = 0, manager = 0, managerBack = 0;
                if (!ReadPointer(owner + offset, &candidate) || candidate < 0x10000 || (candidate & 7)) {
                    continue;
                }
                // A world: its +0x328 is a manager pointing back to it.
                if (ReadPointer(candidate + kWorldSpawnManager, &manager) && manager >= 0x10000 && ReadPointer(manager + kSpawnManagerWorld, &managerBack) && managerBack == candidate) {
                    Core::Trace("server: %s+%llx = world %p with spawn manager %p", label, static_cast<unsigned long long>(offset), reinterpret_cast<void *>(candidate), reinterpret_cast<void *>(manager));
                    ++found;
                }
                // A manager: its +0x48 points back to the owner (the owner is the world).
                else if (ReadPointer(candidate + kSpawnManagerWorld, &back) && back == owner) {
                    Core::Trace("server: %s+%llx = %p points back at %s at +0x48", label, static_cast<unsigned long long>(offset), reinterpret_cast<void *>(candidate), label);
                    ++found;
                }
            }
            if (!found) {
                Core::Trace("server: nothing found under %s %p", label, reinterpret_cast<void *>(owner));
            }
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

        // No C++ objects: guarded calls into the game.
        bool CallSpawn(uintptr_t manager, uintptr_t config, const float *position, float heading, int faction, uintptr_t *record) {
            __try {
                const int reason = 5; // ScriptedSpawn
                const int mode   = 3; // create the agent now
                const int zero   = 0;
                const uint64_t recordId[2] {0, 0};
                const auto *nullGuid = reinterpret_cast<const uint64_t *>(gBase + kNullGuidRva);
                *record              = gSpawnNPC(manager, config, position, heading, &reason, nullptr, &mode, &faction, recordId, nullGuid, &zero, nullGuid, &zero);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallDespawn(uintptr_t manager, const uint64_t *group) {
            __try {
                gDespawnGroup(manager, group);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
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
                const uintptr_t config = FindConfig("navi_fake_player");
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
            if (gSpawnedRecord && gSpawnedAt) {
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

        // On the server thread, after the game's own tick.
        void OnServerTick(uintptr_t worldOwner) {
            ProcessTestRequests();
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

            static int searches = 0;
            if (!spawner && world && searches < 6) {
                ++searches;
                SearchSpawnManager("world owner", worldOwner, 0x400);
                SearchSpawnManager("server", rogue, 0x800);
                SearchSpawnManager("world", world, 0x800);
            }
        }

        void __fastcall WorldOwnerTick(uintptr_t worldOwner) {
            WorldOwnerTick_original(worldOwner);
            OnServerTick(worldOwner);
        }
    } // namespace

    bool InitServerWorld() {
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

        if (const auto ctor = FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B EA 48 8B D9 E8 ? ? ? ? 33")) {
            if (MH_CreateHook(reinterpret_cast<void *>(ctor), reinterpret_cast<LPVOID>(&SpawnManagerCtor), reinterpret_cast<void **>(&SpawnManagerCtor_original)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(ctor));
                Core::Trace("server: spawn manager constructor at %p hooked", reinterpret_cast<void *>(ctor));
            }
        }
        else {
            Core::Trace("server: spawn manager constructor pattern not found");
        }
        return status == MH_OK;
    }

    void RequestTestSpawn(const float position[3], float heading) {
        std::lock_guard lock(gRequestMutex);
        std::memcpy(gSpawnPosition, position, sizeof(gSpawnPosition));
        gSpawnHeading   = heading;
        gSpawnRequested = true;
    }

    void RequestTestDespawn() {
        std::lock_guard lock(gRequestMutex);
        gDespawnRequested = true;
    }

    bool ReadAgentConfigName(uintptr_t agent, char *name, size_t size) {
        uintptr_t holder = 0, config = 0;
        return agent && ReadPointer(agent + kAgentConfigHolder, &holder) && holder && ReadPointer(holder + kConfigHolderConfig, &config) && config && ReadEngineString(config + kConfigName, name, size);
    }
} // namespace AvatarMP::Game
