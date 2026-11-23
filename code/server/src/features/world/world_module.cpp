#include "world_module.h"

#include "core/module_support.h"
#include "core/server.h"

#include "shared/features/world/world_npc_entity.h"

#include <logging/logger.h>

#include <glm/gtc/quaternion.hpp>

#include <string>

namespace AvatarMP::Features::World {
    WorldModule::WorldModule(Server &server): _server(server) {}

    void WorldModule::Update() {
        if (_made) {
            return;
        }
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        _made             = true;
        auto &world       = replication->GetWorld();
        const auto config = _server.GetModConfig();
        // [{"config": "navi_rainforest_hunter_male1", "position": [x, y, z], "heading": radians}, ...]
        for (const auto &entry : config.Get<nlohmann::json>("world_npcs")) {
            if (!entry.is_object() || !entry.contains("config") || !entry["config"].is_string() || !entry.contains("position") || !entry["position"].is_array() || entry["position"].size() < 3) {
                Framework::Logging::GetLogger("AvatarMP")->warn("world_npcs: skipped an entry (wants config and position [x, y, z]): {}", entry.dump());
                continue;
            }
            auto npc = world.Create<Shared::Entities::WorldNpcEntity>();
            if (!npc) {
                continue;
            }
            const auto &position = entry["position"];
            npc->config          = entry["config"].get<std::string>();
            npc->heading         = entry.contains("heading") && entry["heading"].is_number() ? entry["heading"].get<float>() : 0.0f;
            npc->position        = glm::vec3(position[0].get<float>(), position[1].get<float>(), position[2].get<float>());
            npc->rotation        = glm::angleAxis(npc->heading, glm::vec3(0.0f, 1.0f, 0.0f));
            npc->streaming.range = Shared::Entities::WorldNpcEntity::kStreamRange;
            _npcs.push_back(npc.Id());
            Framework::Logging::GetLogger("AvatarMP")->info("World NPC {} ({}) at {:.1f} {:.1f} {:.1f}", npc.Id(), npc->config, npc->position.x, npc->position.y, npc->position.z);
        }
    }
} // namespace AvatarMP::Features::World
