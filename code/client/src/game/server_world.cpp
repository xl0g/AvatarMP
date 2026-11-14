#include <utils/safe_win32.h>

#include "server_world.h"

#include "patterns.h"

#include "core/application.h"
#include "core/trace.h"

#include <MinHook.h>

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

        // On the server thread, after the game's own tick.
        void OnServerTick(uintptr_t worldOwner) {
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

            static bool searched = false;
            if (!spawner && world && !searched) {
                searched = true;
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
        return status == MH_OK;
    }

    bool ReadAgentConfigName(uintptr_t agent, char *name, size_t size) {
        uintptr_t holder = 0, config = 0;
        return agent && ReadPointer(agent + kAgentConfigHolder, &holder) && holder && ReadPointer(holder + kConfigHolderConfig, &config) && config && ReadEngineString(config + kConfigName, name, size);
    }
} // namespace AvatarMP::Game
