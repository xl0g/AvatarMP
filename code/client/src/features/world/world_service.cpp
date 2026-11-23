#include <utils/safe_win32.h>

#include "world_service.h"

#include "core/trace.h"
#include "game/server_world.h"

#include "shared/features/world/world_npc_entity.h"

#include <core_modules.h>
#include <networking/replication/client_entities.h>

namespace AvatarMP::Features::World {
    void WorldService::Sync() {
        std::map<uint64_t, Wanted> wanted;
        if (auto *replication = Framework::CoreModules::GetReplication()) {
            const Framework::Networking::Replication::ClientEntities entities(*replication);
            entities.ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
                auto *npc = dynamic_cast<Shared::Entities::WorldNpcEntity *>(entity);
                if (!npc || npc->config.empty()) {
                    return;
                }
                Wanted &w     = wanted[npc->GetNetworkID()];
                w.config      = npc->config;
                w.position[0] = npc->position.x;
                w.position[1] = npc->position.y;
                w.position[2] = npc->position.z;
                w.heading     = npc->heading;
            });
        }
        std::lock_guard lock(_mutex);
        _wanted.swap(wanted);
    }

    void WorldService::Update(uintptr_t) {
        std::map<uint64_t, Wanted> wanted;
        {
            std::lock_guard lock(_mutex);
            wanted = _wanted;
        }
        for (auto it = _spawned.begin(); it != _spawned.end();) {
            if (wanted.count(it->first)) {
                ++it;
                continue;
            }
            if (!it->second.failed) {
                Game::DespawnNpcGroup(it->second.group);
                Core::Trace("world: server NPC %llu removed (out of range)", static_cast<unsigned long long>(it->first));
            }
            it = _spawned.erase(it);
        }
        const uint64_t now = GetTickCount64();
        for (const auto &[id, w] : wanted) {
            auto found = _spawned.find(id);
            if (found != _spawned.end() && (!found->second.failed || now - found->second.failedAt < 5000)) {
                continue;
            }
            uintptr_t record      = 0;
            const uintptr_t agent = Game::SpawnNpcAt(w.config.c_str(), w.position, w.heading, &record);
            Spawned &s            = _spawned[id];
            s.failed              = !record || !Game::ReadNpcGroup(record, s.group);
            s.failedAt            = now;
            Core::Trace("world: server NPC %llu (%s) at %.1f %.1f %.1f: %s", static_cast<unsigned long long>(id), w.config.c_str(), w.position[0], w.position[1], w.position[2],
                s.failed ? "NOT spawned (tried again in 5 s)" : (agent ? "spawned" : "record made, agent to come"));
            break; // one a tick: spawning is heavy
        }
    }
} // namespace AvatarMP::Features::World
