#include "world_module.h"

#include "core/module_support.h"
#include "core/server.h"

#include "shared/features/player/player_entity.h"
#include "shared/features/world/world_npc_entity.h"
#include "shared/rpc/world_edit.h"

#include <logging/logger.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <fstream>
#include <string>

namespace AvatarMP::Features::World {
    namespace {
        constexpr const char *kWorldFile = "world.json";

        bool ReadNpc(const nlohmann::json &entry, std::string &config, float position[3], float &heading) {
            if (!entry.is_object() || !entry.contains("config") || !entry["config"].is_string() || !entry.contains("position") || !entry["position"].is_array() || entry["position"].size() < 3) {
                return false;
            }
            config = entry["config"].get<std::string>();
            for (int i = 0; i < 3; ++i) {
                if (!entry["position"][i].is_number()) {
                    return false;
                }
                position[i] = entry["position"][i].get<float>();
            }
            heading = entry.contains("heading") && entry["heading"].is_number() ? entry["heading"].get<float>() : 0.0f;
            return !config.empty();
        }
    } // namespace

    WorldModule::WorldModule(Server &server): _server(server) {
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
        if (!net) {
            return;
        }
        using Framework::Networking::Sender;
        net->RegisterRPC<Shared::RPC::WorldEdit>([this](const Shared::RPC::WorldEdit &edit, Sender sender, EntityWorld &world) {
            std::string nickname;
            if (const auto player = world.Read<Shared::Entities::PlayerEntity>(sender.Avatar())) {
                nickname = player->nickname;
            }
            const auto editors = _server.GetModConfig().Get<nlohmann::json>("editors");
            const bool allowed = !editors.is_array() || editors.empty()
                                 || std::any_of(editors.begin(), editors.end(), [&](const nlohmann::json &name) {
                                        return name.is_string() && name.get<std::string>() == nickname;
                                    });
            if (!allowed) {
                Framework::Logging::GetLogger("AvatarMP")->warn("World edit from {} refused: not in server.json \"editors\"", nickname);
                return;
            }
            // The world is written on the tick thread, as the NPCs are made there.
            _server.PostToTick([this, edit, nickname]() {
                auto *replication = Replication(_server);
                if (!replication) {
                    return;
                }
                auto &world = replication->GetWorld();
                std::lock_guard lock(_mutex);
                if (edit.action == Shared::RPC::WorldEdit::AddNpc && !edit.config.empty()) {
                    Npc npc;
                    npc.config = edit.config;
                    std::copy(std::begin(edit.position), std::end(edit.position), std::begin(npc.position));
                    npc.heading = edit.heading;
                    npc.saved   = true;
                    if (const uint64_t id = Make(npc)) {
                        Framework::Logging::GetLogger("AvatarMP")->info("{} put NPC {} ({}) in the world", nickname, id, npc.config);
                    }
                }
                else if (const auto found = _npcs.find(edit.id); found != _npcs.end()) {
                    if (edit.action == Shared::RPC::WorldEdit::RemoveNpc) {
                        world.Destroy(edit.id);
                        Framework::Logging::GetLogger("AvatarMP")->info("{} removed NPC {} ({})", nickname, edit.id, found->second.config);
                        _npcs.erase(found);
                    }
                    else if (edit.action == Shared::RPC::WorldEdit::MoveNpc) {
                        if (auto npc = world.Write<Shared::Entities::WorldNpcEntity>(edit.id)) {
                            npc->position = glm::vec3(edit.position[0], edit.position[1], edit.position[2]);
                            npc->heading  = edit.heading;
                            npc->rotation = glm::angleAxis(edit.heading, glm::vec3(0.0f, 1.0f, 0.0f));
                            std::copy(std::begin(edit.position), std::end(edit.position), std::begin(found->second.position));
                            found->second.heading = edit.heading;
                            found->second.saved   = true; // a moved config NPC is kept where it was moved to
                            Framework::Logging::GetLogger("AvatarMP")->info("{} moved NPC {} ({})", nickname, edit.id, found->second.config);
                        }
                    }
                }
                Save();
            });
        });
    }

    uint64_t WorldModule::Make(const Npc &npc) {
        auto *replication = Replication(_server);
        if (!replication) {
            return 0;
        }
        auto entity = replication->GetWorld().Create<Shared::Entities::WorldNpcEntity>();
        if (!entity) {
            return 0;
        }
        entity->config          = npc.config;
        entity->heading         = npc.heading;
        entity->position        = glm::vec3(npc.position[0], npc.position[1], npc.position[2]);
        entity->rotation        = glm::angleAxis(npc.heading, glm::vec3(0.0f, 1.0f, 0.0f));
        entity->streaming.range = Shared::Entities::WorldNpcEntity::kStreamRange;
        _npcs[entity.Id()]      = npc;
        return entity.Id();
    }

    void WorldModule::Save() {
        nlohmann::json npcs = nlohmann::json::array();
        for (const auto &[id, npc] : _npcs) {
            if (npc.saved) {
                npcs.push_back({{"config", npc.config}, {"position", {npc.position[0], npc.position[1], npc.position[2]}}, {"heading", npc.heading}});
            }
        }
        std::ofstream(kWorldFile, std::ios::trunc) << nlohmann::json({{"npcs", npcs}}).dump(4) << "\n";
    }

    void WorldModule::Update() {
        if (_made || !Replication(_server)) {
            return;
        }
        _made = true;
        std::lock_guard lock(_mutex);
        // [{"config": "navi_rainforest_hunter_male1", "position": [x, y, z], "heading": radians}, ...]
        int fromConfig = 0, fromFile = 0;
        for (const auto &entry : _server.GetModConfig().Get<nlohmann::json>("world_npcs")) {
            Npc npc;
            if (!ReadNpc(entry, npc.config, npc.position, npc.heading)) {
                Framework::Logging::GetLogger("AvatarMP")->warn("world_npcs: skipped an entry (wants config and position [x, y, z]): {}", entry.dump());
                continue;
            }
            fromConfig += Make(npc) ? 1 : 0;
        }
        if (std::ifstream in(kWorldFile); in) {
            const auto file = nlohmann::json::parse(in, nullptr, false);
            if (file.is_object() && file.contains("npcs") && file["npcs"].is_array()) {
                for (const auto &entry : file["npcs"]) {
                    Npc npc;
                    npc.saved = true;
                    if (ReadNpc(entry, npc.config, npc.position, npc.heading)) {
                        fromFile += Make(npc) ? 1 : 0;
                    }
                }
            }
            else {
                Framework::Logging::GetLogger("AvatarMP")->error("{} is not valid JSON: left as it is, the editor's NPCs not loaded", kWorldFile);
            }
        }
        Framework::Logging::GetLogger("AvatarMP")->info("World: {} NPCs from server.json, {} from {}", fromConfig, fromFile, kWorldFile);
    }
} // namespace AvatarMP::Features::World
