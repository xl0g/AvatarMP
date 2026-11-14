#include <utils/safe_win32.h>

#include "server_world.h"

#include "patterns.h"

#include "core/application.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <string>
#include <vector>
#include <mutex>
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

        bool HasLocomotion() {
            return gOperatorNew && gMoveRequestCtor && gMoveRequestDtor && gMoveTargetCtor && gMoveRequest;
        }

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
            __except (EXCEPTION_EXECUTE_HANDLER) {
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
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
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
            __except (EXCEPTION_EXECUTE_HANDLER) {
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
            if (!ReadPosition(agent, where) || !HasLocomotion() || Horizontal(where, pose.position) > 15.0f) {
                CallTeleport(agent, pose.position, pose.heading);
                puppet.hasOrder = false;
                return;
            }
            const bool moved   = !puppet.hasOrder || Horizontal(pose.position, puppet.ordered) > 0.3f;
            const bool refresh = Horizontal(where, pose.position) > 1.0f && now - puppet.orderedAt > 1000;
            if (moved || refresh) {
                const float speed = puppet.speed > 0.2f ? std::clamp(puppet.speed, 1.2f, 7.0f) : 0.0f;
                const int id      = CallMoveTo(agent, pose.position, speed);
                if (id == -2) {
                    // Off the nav-mesh (a branch, a ledge): where the player is, the character is put.
                    CallTeleport(agent, pose.position, pose.heading);
                }
                static int traced = 0;
                if (traced < 10) {
                    ++traced;
                    Core::Trace("puppets: move order to %.1f %.1f %.1f at %.1f m/s (%.1f m away): id %d", pose.position[0], pose.position[1], pose.position[2], speed, Horizontal(where, pose.position), id);
                }
                std::memcpy(puppet.ordered, pose.position, sizeof(puppet.ordered));
                puppet.orderedAt = now;
                puppet.hasOrder  = id > 0;
                return;
            }
            // Standing where the player stands: turning on the spot is a snap to its heading.
            uint32_t headingBits = 0;
            if (puppet.speed == 0.0f && Horizontal(where, pose.position) < 0.5f && ReadU32(agent + 0xA0, &headingBits)) {
                float heading = 0.0f;
                std::memcpy(&heading, &headingBits, sizeof(heading));
                const float turn = std::remainder(pose.heading - heading, 6.2831853f);
                if (std::fabs(turn) > 0.35f) {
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
                if (it->record) {
                    const bool ok = CallDespawn(manager, it->group);
                    Core::Trace("puppets: player %llu left, character removed: %s", static_cast<unsigned long long>(it->playerId), ok ? "yes" : "CRASHED (caught)");
                }
                it = gPuppets.erase(it);
            }
        }

        // On the server thread, after the game's own tick.
        void OnServerTick(uintptr_t worldOwner) {
            ProcessTestRequests();
            UpdatePuppets();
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
        gMoveRequestCtor = reinterpret_cast<MoveRequestCtor_t>(expect("MoveRequest ctor", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 33 ED 48 8B F1 89", 0x8A8490));
        gMoveRequestDtor = reinterpret_cast<MoveRequestDtor_t>(expect("MoveRequest dtor", "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B 89 08", 0x8C1490));
        gMoveTargetCtor  = reinterpret_cast<MoveTargetCtor_t>(gBase + 0x1AC2800); // its pattern also matches 0x141ABDA90
        gMoveRequest     = reinterpret_cast<MoveRequestFn_t>(expect("MoveComp::Request", "48 89 5C 24 18 56 57 41 56 48 83 EC 20 48 8B F1 49", 0x132E9B0));
        gPerceptionOff   = reinterpret_cast<PerceptionOff_t>(expect("Perception off", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 48 8B F1 E8", 0xC24A90));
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
        return status == MH_OK;
    }

    void RequestTestSpawn(const float position[3], float heading) {
        std::lock_guard lock(gRequestMutex);
        std::memcpy(gSpawnPosition, position, sizeof(gSpawnPosition));
        gSpawnHeading   = heading;
        gSpawnRequested = true;
        gRequestPending = true;
    }

    void SetRemotePlayers(std::vector<RemotePlayerPose> poses) {
        std::lock_guard lock(gRequestMutex);
        gRemoteCount = poses.size();
        gRemotePoses = std::move(poses);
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
} // namespace AvatarMP::Game
