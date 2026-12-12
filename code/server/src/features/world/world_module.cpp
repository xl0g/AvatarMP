#include "world_module.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/security/security_module.h"
#include "features/security/server_player.h"

#include "shared/features/player/player_entity.h"
#include "shared/features/world/world_npc_entity.h"
#include "shared/features/world/world_prop_entity.h"
#include "shared/rpc/entity_states.h"
#include "shared/rpc/npc_damage.h"
#include "shared/rpc/world_edit.h"

#include <logging/logger.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <string>

namespace AvatarMP::Features::World {
    namespace {
        constexpr const char *kWorldFile = "world.json";
        // Entity states kept for joining players at most: one RPC's worth. Beyond it a new (uid, bit)
        // is still relayed but not kept.
        constexpr size_t kMaxKeptStates = Shared::RPC::EntityStates::kMax;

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

        // {"name": prop, "position": [x, y, z], "heading": radians, "scale": 1}
        bool ReadProp(const nlohmann::json &entry, std::string &name, float position[3], float &heading, float &scale, float rotation[4]) {
            if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) {
                return false;
            }
            // "rotation": [x, y, z, w]; without it, the heading about the vertical axis.
            const float h = entry.contains("heading") && entry["heading"].is_number() ? entry["heading"].get<float>() : 0.0f;
            glm::quat q   = glm::angleAxis(h, glm::vec3(0.0f, 1.0f, 0.0f));
            if (entry.contains("rotation") && entry["rotation"].is_array() && entry["rotation"].size() == 4 && std::all_of(entry["rotation"].begin(), entry["rotation"].end(), [](const auto &v) { return v.is_number(); })) {
                const glm::quat r(entry["rotation"][3].get<float>(), entry["rotation"][0].get<float>(), entry["rotation"][1].get<float>(), entry["rotation"][2].get<float>());
                if (glm::length(r) > 0.5f) {
                    q = glm::normalize(r);
                }
            }
            rotation[0] = q.x;
            rotation[1] = q.y;
            rotation[2] = q.z;
            rotation[3] = q.w;
            scale = entry.contains("scale") && entry["scale"].is_number() ? std::clamp(entry["scale"].get<float>(), 0.05f, 20.0f) : 1.0f;
            nlohmann::json asNpc = entry;
            asNpc["config"]      = entry["name"];
            return ReadNpc(asNpc, name, position, heading);
        }
        // NPCs and props world.json keeps at most (the editor's adds).
        constexpr size_t kMaxSaved = 2000;

        // A config or prop name: letters, digits and _ . - / only.
        bool ValidName(const std::string &name) {
            return !name.empty() && name.size() <= 128 && std::all_of(name.begin(), name.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '_' || c == '.' || c == '-' || c == '/';
            });
        }

        // Finite values, a place in the world, a known action (security audit H5).
        bool ValidEdit(const Shared::RPC::WorldEdit &edit) {
            if (edit.action < Shared::RPC::WorldEdit::AddNpc || edit.action > Shared::RPC::WorldEdit::MoveProp) {
                return false;
            }
            const auto finite = [](const auto &values) {
                return std::all_of(std::begin(values), std::end(values), [](float v) {
                    return std::isfinite(v);
                });
            };
            if (!finite(edit.position) || !finite(edit.rotation) || !std::isfinite(edit.heading) || !std::isfinite(edit.scale)) {
                return false;
            }
            constexpr float kHalf = Security::ServerPlayer::kWorldHalfSize;
            if (std::abs(edit.position[0]) > kHalf || std::abs(edit.position[2]) > kHalf || edit.position[1] < Security::ServerPlayer::kWorldMinY || edit.position[1] > Security::ServerPlayer::kWorldMaxY) {
                return false;
            }
            const bool adds = edit.action == Shared::RPC::WorldEdit::AddNpc || edit.action == Shared::RPC::WorldEdit::AddProp;
            return !adds || ValidName(edit.config);
        }
    } // namespace

    size_t WorldModule::SavedCount() const {
        size_t count = 0;
        for (const auto &[id, npc] : _npcs) {
            count += npc.saved ? 1 : 0;
        }
        for (const auto &[id, prop] : _props) {
            count += prop.saved ? 1 : 0;
        }
        return count;
    }

    // server.json "share_entity_states" (false): the client keeps them local (game/entity_states.cpp
    // kShare) since its game sets hundreds a minute on its own and a joining player replaying them
    // never got into the world. Off, the server neither keeps, relays nor sends them.
    bool WorldModule::ShareEntityStates() {
        const auto configured = _server.GetModConfig().Get<nlohmann::json>("share_entity_states");
        return configured.is_boolean() && configured.get<bool>();
    }

    WorldModule::WorldModule(Server &server): _server(server) {
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
        if (!net) {
            return;
        }
        using Framework::Networking::Sender;
        // World entity states a player's game changed: kept, and to everyone else.
        net->RegisterRPC<Shared::RPC::EntityStates>([this, net](const Shared::RPC::EntityStates &payload, Sender sender, EntityWorld &) {
            if (!sender.Avatar() || payload.changes.empty() || !_server.GetSecurity().Allow(sender.Guid(), Security::Budget::EntityStates)) {
                return;
            }
            // A state is a 32-bit mask per uid (docs/re/world.md): a bit outside it is a write out of
            // bounds on every game it reaches (security audit L2).
            if (std::any_of(payload.changes.begin(), payload.changes.end(), [](const auto &change) { return change.bit < 0 || change.bit > 31 || change.on > 1; })) {
                _server.GetSecurity().Reject(sender.Guid(), Security::Budget::EntityStates, "bit out of range");
                return;
            }
            if (!ShareEntityStates()) {
                std::lock_guard lock(_mutex);
                _entityStates.clear();
                return;
            }
            {
                std::lock_guard lock(_mutex);
                for (const auto &change : payload.changes) {
                    const std::pair<uint32_t, int32_t> key {change.uid, change.bit};
                    if (const auto kept = _entityStates.find(key); kept != _entityStates.end()) {
                        kept->second = change.on;
                    }
                    else if (_entityStates.size() < kMaxKeptStates) {
                        _entityStates.emplace(key, change.on);
                    }
                }
            }
            auto relayed = payload;
            net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, sender.Connection());
            Framework::Logging::GetLogger("AvatarMP")->debug("{} entity state changes from {}", payload.changes.size(), sender.Avatar());
        });
        // Damage a player's game saw on its copy of an NPC: to the NPC's simulator, or off the
        // entity's health when nobody simulates it.
        net->RegisterRPC<Shared::RPC::NpcDamage>([this, net](const Shared::RPC::NpcDamage &payload, Sender sender, EntityWorld &world) {
            auto &security = _server.GetSecurity();
            if (!sender.Avatar() || !security.Allow(sender.Guid(), Security::Budget::NpcDamage)) {
                return;
            }
            // Finite, capped, and from a player near the NPC (security audit M3).
            const float maxHit = static_cast<float>(_server.GetModConfig().Get<double>("npc_max_hit"));
            if (!std::isfinite(payload.amount) || payload.amount <= 0.0f || payload.amount > maxHit) {
                security.Reject(sender.Guid(), Security::Budget::NpcDamage, "amount out of range");
                return;
            }
            glm::vec3 from;
            if (const auto player = world.Read<Shared::Entities::PlayerEntity>(sender.Avatar())) {
                from = player->position;
            }
            else {
                return;
            }
            const float maxRange = static_cast<float>(_server.GetModConfig().Get<double>("pvp_max_distance"));
            _server.PostToTick([this, net, payload, from, maxRange]() {
                auto *replication = Replication(_server);
                if (!replication) {
                    return;
                }
                auto npc = replication->GetWorld().Write<Shared::Entities::WorldNpcEntity>(payload.npcId);
                if (!npc || npc->health == 0.0f || glm::length(npc->position - from) > maxRange) {
                    return;
                }
                if (npc->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID) {
                    auto forwarded = payload;
                    net->SendRPC(forwarded, MafiaNet::ToGuid(npc->ownerGUID));
                }
                else if (npc->health > 0.0f) {
                    npc->health = std::max(0.0f, npc->health - payload.amount);
                }
            });
        });
        net->RegisterRPC<Shared::RPC::WorldEdit>([this](const Shared::RPC::WorldEdit &edit, Sender sender, EntityWorld &world) {
            auto &security = _server.GetSecurity();
            std::string nickname;
            if (const auto player = world.Read<Shared::Entities::PlayerEntity>(sender.Avatar())) {
                nickname = player->nickname;
            }
            if (!sender.Avatar() || !security.IsEditor(sender.Avatar())) {
                Framework::Logging::GetLogger("AvatarMP")->warn("World edit from {} refused: their account is not in server.json \"admins\" or \"editors\"", nickname);
                return;
            }
            if (!security.Allow(sender.Guid(), Security::Budget::WorldEdit)) {
                return;
            }
            if (!ValidEdit(edit)) {
                security.Reject(sender.Guid(), Security::Budget::WorldEdit, "malformed");
                Framework::Logging::GetLogger("AvatarMP")->warn("World edit from {} refused: malformed (action {}, config \"{}\")", nickname, edit.action, edit.config.substr(0, 64));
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
                if ((edit.action == Shared::RPC::WorldEdit::AddNpc || edit.action == Shared::RPC::WorldEdit::AddProp) && SavedCount() >= kMaxSaved) {
                    Framework::Logging::GetLogger("AvatarMP")->warn("World edit from {} refused: the world keeps {} NPCs and props at most", nickname, kMaxSaved);
                    return;
                }
                if (edit.action >= Shared::RPC::WorldEdit::AddProp && edit.action <= Shared::RPC::WorldEdit::MoveProp) {
                    ApplyPropEdit(edit, std::clamp(edit.scale, 0.05f, 20.0f), nickname);
                }
                else if (edit.action == Shared::RPC::WorldEdit::AddNpc && !edit.config.empty()) {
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
                            npc->velocity = glm::vec3(0.0f);
                            ++npc->revision;
                            npc->ForceState(); // its simulator takes the new place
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

    uint64_t WorldModule::Make(const Prop &prop) {
        auto *replication = Replication(_server);
        if (!replication) {
            return 0;
        }
        auto entity = replication->GetWorld().Create<Shared::Entities::WorldPropEntity>();
        if (!entity) {
            return 0;
        }
        entity->name            = prop.name;
        entity->heading         = prop.heading;
        entity->scale           = prop.scale;
        entity->position        = glm::vec3(prop.position[0], prop.position[1], prop.position[2]);
        entity->rotation        = glm::quat(prop.rotation[3], prop.rotation[0], prop.rotation[1], prop.rotation[2]);
        entity->streaming.range = Shared::Entities::WorldPropEntity::kStreamRange;
        _props[entity.Id()]     = prop;
        return entity.Id();
    }

    namespace {
        // The edit's rotation (a unit quaternion), else the heading about the vertical axis.
        glm::quat RotationOf(const Shared::RPC::WorldEdit &edit) {
            const glm::quat q(edit.rotation[3], edit.rotation[0], edit.rotation[1], edit.rotation[2]);
            const float length = glm::length(q);
            if (length > 0.5f && length < 1.5f && std::isfinite(length)) {
                return glm::normalize(q);
            }
            return glm::angleAxis(edit.heading, glm::vec3(0.0f, 1.0f, 0.0f));
        }
    } // namespace

    // Under _mutex, on the tick thread.
    void WorldModule::ApplyPropEdit(const Shared::RPC::WorldEdit &edit, float scale, const std::string &nickname) {
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        auto &world          = replication->GetWorld();
        auto log             = Framework::Logging::GetLogger("AvatarMP");
        const glm::quat turn = RotationOf(edit);
        const auto fill      = [&](Prop &prop) {
            std::copy(std::begin(edit.position), std::end(edit.position), std::begin(prop.position));
            prop.heading     = edit.heading;
            prop.scale       = scale;
            prop.rotation[0] = turn.x;
            prop.rotation[1] = turn.y;
            prop.rotation[2] = turn.z;
            prop.rotation[3] = turn.w;
        };
        if (edit.action == Shared::RPC::WorldEdit::AddProp) {
            if (edit.config.empty()) {
                return;
            }
            Prop prop;
            prop.name = edit.config;
            fill(prop);
            prop.saved = true;
            if (const uint64_t made = Make(prop)) {
                log->info("{} put prop {} ({}) in the world", nickname, made, prop.name);
            }
            return;
        }
        const auto found = _props.find(edit.id);
        if (found == _props.end()) {
            return;
        }
        if (edit.action == Shared::RPC::WorldEdit::RemoveProp) {
            world.Destroy(edit.id);
            log->info("{} removed prop {} ({})", nickname, edit.id, found->second.name);
            _props.erase(found);
        }
        else if (auto prop = world.Write<Shared::Entities::WorldPropEntity>(edit.id)) {
            fill(found->second);
            found->second.saved = true;
            prop->position      = glm::vec3(edit.position[0], edit.position[1], edit.position[2]);
            prop->heading       = edit.heading;
            prop->rotation      = turn;
            prop->scale         = scale;
            ++prop->revision;
            log->info("{} moved prop {} ({})", nickname, edit.id, found->second.name);
        }
    }

    uint64_t WorldModule::AddTestProp(const std::string &name, const float position[3], float heading) {
        std::lock_guard lock(_mutex);
        Prop prop;
        prop.name = name;
        std::copy(position, position + 3, std::begin(prop.position));
        prop.heading = heading;
        const glm::quat q = glm::angleAxis(heading, glm::vec3(0.0f, 1.0f, 0.0f));
        prop.rotation[0]  = q.x;
        prop.rotation[1]  = q.y;
        prop.rotation[2]  = q.z;
        prop.rotation[3]  = q.w;
        const uint64_t id = Make(prop);
        Framework::Logging::GetLogger("AvatarMP")->info("test: prop {} ({}) at {:.1f} {:.1f} {:.1f}", id, name, position[0], position[1], position[2]);
        return id;
    }

    void WorldModule::RemoveTestProps() {
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        std::lock_guard lock(_mutex);
        for (auto it = _props.begin(); it != _props.end();) {
            if (it->second.saved || it->second.scripted) {
                ++it;
                continue;
            }
            replication->GetWorld().Destroy(it->first);
            Framework::Logging::GetLogger("AvatarMP")->info("test: prop {} ({}) removed", it->first, it->second.name);
            it = _props.erase(it);
        }
    }

    // Dead NPCs back where the server placed them, server.json "npc_respawn_seconds" (60) after
    // their death: a new revision, which every client spawns afresh.
    void WorldModule::RespawnDead() {
        const auto now = std::chrono::steady_clock::now();
        if (now - _checkedAt < std::chrono::seconds(1)) {
            return;
        }
        _checkedAt        = now;
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        const auto configured = _server.GetModConfig().Get<nlohmann::json>("npc_respawn_seconds");
        const double delay    = configured.is_number() ? configured.get<double>() : 60.0;
        std::lock_guard lock(_mutex);
        for (auto &[id, placed] : _npcs) {
            auto npc = replication->GetWorld().Write<Shared::Entities::WorldNpcEntity>(id);
            if (!npc) {
                continue;
            }
            if (npc->health != 0.0f) {
                _diedAt.erase(id);
                continue;
            }
            const auto died = _diedAt.try_emplace(id, now).first->second;
            if (died == now) {
                if (placed.respawn) {
                    Framework::Logging::GetLogger("AvatarMP")->info("World NPC {} ({}) died: back in {:.0f} s", id, placed.config, delay);
                }
                else {
                    Framework::Logging::GetLogger("AvatarMP")->info("World NPC {} ({}) died", id, placed.config);
                }
                if (onNpcDied) {
                    onNpcDied(id);
                }
            }
            if (!placed.respawn || std::chrono::duration<double>(now - died).count() < delay) {
                continue;
            }
            npc->position = glm::vec3(placed.position[0], placed.position[1], placed.position[2]);
            npc->heading  = placed.heading;
            npc->rotation = glm::angleAxis(placed.heading, glm::vec3(0.0f, 1.0f, 0.0f));
            npc->velocity = glm::vec3(0.0f);
            npc->health   = -1.0f;
            ++npc->revision;
            npc->ForceState();
            _diedAt.erase(id);
            Framework::Logging::GetLogger("AvatarMP")->info("World NPC {} ({}) respawned", id, placed.config);
        }
    }

    uint64_t WorldModule::SpawnScripted(const std::string &config, const float position[3], float heading, bool respawn) {
        Npc npc;
        npc.config = config;
        std::copy(position, position + 3, npc.position);
        npc.heading  = heading;
        npc.scripted = true;
        npc.respawn  = respawn;
        std::lock_guard lock(_mutex);
        const uint64_t id = Make(npc);
        if (id) {
            Framework::Logging::GetLogger("AvatarMP")->info("World NPC {} ({}) made by a script at {:.1f} {:.1f} {:.1f}", id, config, position[0], position[1], position[2]);
        }
        return id;
    }

    bool WorldModule::RemoveScripted(uint64_t id) {
        auto *replication = Replication(_server);
        std::lock_guard lock(_mutex);
        const auto it = _npcs.find(id);
        if (!replication || it == _npcs.end() || !it->second.scripted) {
            return false;
        }
        replication->GetWorld().Destroy(id);
        _npcs.erase(it);
        _diedAt.erase(id);
        return true;
    }

    uint64_t WorldModule::SpawnScriptedProp(const std::string &name, const float position[3], float heading, float scale) {
        Prop prop;
        prop.name = name;
        std::copy(position, position + 3, std::begin(prop.position));
        prop.heading      = heading;
        prop.scale        = scale;
        prop.scripted     = true;
        const glm::quat q = glm::angleAxis(heading, glm::vec3(0.0f, 1.0f, 0.0f));
        prop.rotation[0]  = q.x;
        prop.rotation[1]  = q.y;
        prop.rotation[2]  = q.z;
        prop.rotation[3]  = q.w;
        std::lock_guard lock(_mutex);
        const uint64_t id = Make(prop);
        if (id) {
            Framework::Logging::GetLogger("AvatarMP")->info("World prop {} ({}) made by a script at {:.1f} {:.1f} {:.1f}", id, name, position[0], position[1], position[2]);
        }
        return id;
    }

    bool WorldModule::RemoveScriptedProp(uint64_t id) {
        auto *replication = Replication(_server);
        std::lock_guard lock(_mutex);
        const auto it = _props.find(id);
        if (!replication || it == _props.end() || !it->second.scripted) {
            return false;
        }
        replication->GetWorld().Destroy(id);
        _props.erase(it);
        return true;
    }

    bool WorldModule::MoveScriptedProp(uint64_t id, const float position[3], float heading) {
        auto *replication = Replication(_server);
        std::lock_guard lock(_mutex);
        const auto it = _props.find(id);
        if (!replication || it == _props.end() || !it->second.scripted) {
            return false;
        }
        auto prop = replication->GetWorld().Write<Shared::Entities::WorldPropEntity>(id);
        if (!prop) {
            return false;
        }
        std::copy(position, position + 3, std::begin(it->second.position));
        it->second.heading  = heading;
        const glm::quat q   = glm::angleAxis(heading, glm::vec3(0.0f, 1.0f, 0.0f));
        it->second.rotation[0] = q.x;
        it->second.rotation[1] = q.y;
        it->second.rotation[2] = q.z;
        it->second.rotation[3] = q.w;
        prop->position      = glm::vec3(position[0], position[1], position[2]);
        prop->heading       = heading;
        prop->rotation      = q;
        ++prop->revision;
        return true;
    }

    bool WorldModule::AttachScriptedProp(uint64_t id, const Shared::Entities::PropAttachment &attach) {
        auto *replication = Replication(_server);
        std::lock_guard lock(_mutex);
        const auto it = _props.find(id);
        if (!replication || it == _props.end() || !it->second.scripted) {
            return false;
        }
        auto prop = replication->GetWorld().Write<Shared::Entities::WorldPropEntity>(id);
        if (!prop) {
            return false;
        }
        prop->attach = attach;
        ++prop->revision;
        return true;
    }

    bool WorldModule::DetachScriptedProp(uint64_t id, const float position[3], float heading) {
        auto *replication = Replication(_server);
        {
            std::lock_guard lock(_mutex);
            const auto it = _props.find(id);
            if (!replication || it == _props.end() || !it->second.scripted) {
                return false;
            }
            auto prop = replication->GetWorld().Write<Shared::Entities::WorldPropEntity>(id);
            if (!prop) {
                return false;
            }
            prop->attach = Shared::Entities::PropAttachment {};
        }
        return MoveScriptedProp(id, position, heading); // the new revision: put down there
    }

    bool WorldModule::FollowScriptedProp(uint64_t id, const float position[3]) {
        auto *replication = Replication(_server);
        std::lock_guard lock(_mutex);
        const auto it = _props.find(id);
        if (!replication || it == _props.end() || !it->second.scripted) {
            return false;
        }
        auto prop = replication->GetWorld().Write<Shared::Entities::WorldPropEntity>(id);
        if (!prop || !prop->attach.target) {
            return false;
        }
        std::copy(position, position + 3, std::begin(it->second.position));
        prop->position = glm::vec3(position[0], position[1], position[2]);
        return true;
    }

    void WorldModule::OnPlayerConnect(MafiaNet::PeerGuid guid) {
        auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
        if (!net) {
            return;
        }
        Shared::RPC::EntityStates all;
        {
            std::lock_guard lock(_mutex);
            if (!ShareEntityStates()) {
                _entityStates.clear(); // sharing turned off since they were kept
                return;
            }
            for (const auto &[key, on] : _entityStates) {
                if (all.changes.size() >= kMaxKeptStates) {
                    break;
                }
                all.changes.push_back({key.first, key.second, on});
            }
        }
        if (!all.changes.empty()) {
            net->SendRPC(all, MafiaNet::ToGuid(guid));
            Framework::Logging::GetLogger("AvatarMP")->info("World: {} entity states sent to a joining player", all.changes.size());
        }
    }

    void WorldModule::Save() {
        nlohmann::json npcs = nlohmann::json::array();
        for (const auto &[id, npc] : _npcs) {
            if (npc.saved) {
                npcs.push_back({{"config", npc.config}, {"position", {npc.position[0], npc.position[1], npc.position[2]}}, {"heading", npc.heading}});
            }
        }
        nlohmann::json props = nlohmann::json::array();
        for (const auto &[id, prop] : _props) {
            if (prop.saved) {
                props.push_back({{"name", prop.name}, {"position", {prop.position[0], prop.position[1], prop.position[2]}}, {"heading", prop.heading}, {"scale", prop.scale},
                    {"rotation", {prop.rotation[0], prop.rotation[1], prop.rotation[2], prop.rotation[3]}}});
            }
        }
        std::ofstream(kWorldFile, std::ios::trunc) << nlohmann::json({{"npcs", npcs}, {"props", props}}).dump(4) << "\n";
    }

    void WorldModule::Update() {
        if (_made) {
            RespawnDead();
        }
        if (_made || !Replication(_server)) {
            return;
        }
        _made = true;
        std::lock_guard lock(_mutex);
        // [{"config": "navi_rainforest_hunter_male1", "position": [x, y, z], "heading": radians}, ...]
        int fromConfig = 0, fromFile = 0, propsFromConfig = 0, propsFromFile = 0;
        // [{"name": "Encounter_LM_RDA_Prop_Storage_Box_net", "position": [x, y, z], "heading": radians}, ...]
        for (const auto &entry : _server.GetModConfig().Get<nlohmann::json>("world_props")) {
            Prop prop;
            if (!ReadProp(entry, prop.name, prop.position, prop.heading, prop.scale, prop.rotation)) {
                Framework::Logging::GetLogger("AvatarMP")->warn("world_props: skipped an entry (wants name and position [x, y, z]): {}", entry.dump());
                continue;
            }
            propsFromConfig += Make(prop) ? 1 : 0;
        }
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
                for (const auto &entry : file.contains("props") && file["props"].is_array() ? file["props"] : nlohmann::json::array()) {
                    Prop prop;
                    prop.saved = true;
                    if (ReadProp(entry, prop.name, prop.position, prop.heading, prop.scale, prop.rotation)) {
                        propsFromFile += Make(prop) ? 1 : 0;
                    }
                }
            }
            else {
                Framework::Logging::GetLogger("AvatarMP")->error("{} is not valid JSON: left as it is, the editor's NPCs not loaded", kWorldFile);
            }
        }
        Framework::Logging::GetLogger("AvatarMP")->info("World: {} NPCs and {} props from server.json, {} NPCs and {} props from {}", fromConfig, propsFromConfig, fromFile, propsFromFile, kWorldFile);
    }
} // namespace AvatarMP::Features::World
