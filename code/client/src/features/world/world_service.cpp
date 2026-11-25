#include <utils/safe_win32.h>

#include "world_service.h"

#include "core/crash.h"
#include "core/trace.h"
#include "game/pvp.h"
#include "game/weapons.h"

#include "shared/features/world/world_npc_entity.h"

#include <core_modules.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <networking/replication/client_entities.h>

namespace AvatarMP::Features::World {
    namespace {
        float HeadingOf(const glm::quat &rotation) {
            return std::atan2(2.0f * (rotation.w * rotation.y + rotation.x * rotation.z), 1.0f - 2.0f * (rotation.x * rotation.x + rotation.y * rotation.y));
        }

        double PreciseSeconds() {
            LARGE_INTEGER f, c;
            QueryPerformanceFrequency(&f);
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart);
        }
    } // namespace

    void WorldService::Sync() {
        std::map<uint64_t, Wanted> wanted;
        std::map<uint64_t, Report> reported;
        {
            std::lock_guard lock(_mutex);
            reported = _reported;
        }
        if (auto *replication = Framework::CoreModules::GetReplication()) {
            const Framework::Networking::Replication::ClientEntities entities(*replication);
            entities.ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
                auto *npc = dynamic_cast<Shared::Entities::WorldNpcEntity *>(entity);
                if (!npc || npc->config.empty()) {
                    return;
                }
                const uint64_t id = npc->GetNetworkID();
                const bool ours   = npc->IsSimulating();
                // Ours: its pose as our game runs it, sent upstream.
                if (const auto report = reported.find(id); ours && report != reported.end() && report->second.revision == npc->revision) {
                    const Game::NpcPose &p = report->second.pose;
                    npc->position          = glm::vec3(p.position[0], p.position[1], p.position[2]);
                    npc->velocity          = glm::vec3(p.velocity[0], 0.0f, p.velocity[1]);
                    npc->rotation          = glm::angleAxis(p.heading, glm::vec3(0.0f, 1.0f, 0.0f));
                    // Health sent on a change of half a point, death at once.
                    if (const float h = report->second.health; h >= 0.0f && (std::abs(h - npc->health) > 0.5f || (h <= 0.0f) != (npc->health <= 0.0f))) {
                        npc->health = h <= 0.0f ? 0.0f : h;
                    }
                }
                Wanted &w     = wanted[id];
                w.config      = npc->config;
                w.revision    = npc->revision;
                w.simulating  = ours;
                w.health      = npc->health;
                w.pose.position[0] = npc->position.x;
                w.pose.position[1] = npc->position.y;
                w.pose.position[2] = npc->position.z;
                w.pose.velocity[0] = npc->velocity.x;
                w.pose.velocity[1] = npc->velocity.z;
                // Never moved by a simulator yet: the server's heading.
                w.pose.heading = npc->rotation == glm::identity<glm::quat>() ? npc->heading : HeadingOf(npc->rotation);
            });
        }
        std::lock_guard lock(_mutex);
        _wanted.swap(wanted);
    }

    std::vector<WorldService::Seen> WorldService::Streamed() {
        std::lock_guard lock(_mutex);
        std::vector<Seen> out;
        for (const auto &[id, w] : _wanted) {
            Seen seen;
            seen.id         = id;
            seen.config     = w.config;
            seen.heading    = w.pose.heading;
            seen.simulating = w.simulating;
            std::copy(std::begin(w.pose.position), std::end(w.pose.position), std::begin(seen.position));
            out.push_back(std::move(seen));
        }
        return out;
    }

    void WorldService::QueueDamage(uint64_t npcId, float amount) {
        std::lock_guard lock(_mutex);
        _damageIn[npcId] += amount;
    }

    std::vector<std::pair<uint64_t, float>> WorldService::TakeDamageDealt() {
        std::lock_guard lock(_mutex);
        std::vector<std::pair<uint64_t, float>> out;
        out.swap(_damageOut);
        return out;
    }

    void WorldService::Update(uintptr_t) {
        std::map<uint64_t, Wanted> wanted;
        std::map<uint64_t, float> damageIn;
        {
            std::lock_guard lock(_mutex);
            wanted = _wanted;
            damageIn.swap(_damageIn);
        }
        std::vector<std::pair<uint64_t, float>> damageOut;
        // Gone (out of range, removed) or placed anew by the server: despawned.
        for (auto it = _spawned.begin(); it != _spawned.end();) {
            const auto w = wanted.find(it->first);
            // A copy that died here while it lives for its simulator: its body does not come back,
            // so it is made again (2 s on, time for the kill to reach the simulator).
            const bool diedAlone = w != wanted.end() && it->second.diedAt && w->second.health > 0.0f && GetTickCount64() - it->second.diedAt > 2000;
            if (w != wanted.end() && w->second.revision == it->second.revision && !diedAlone) {
                ++it;
                continue;
            }
            Core::Crumb("server npc despawn", it->first, it->second.record);
            Game::ForgetNpcDriver(it->first);
            if (!it->second.failed) {
                Game::DespawnNpcGroup(it->second.group);
            }
            Core::Trace("world: server NPC %llu %s", static_cast<unsigned long long>(it->first), w == wanted.end() ? "removed (out of range)" : (diedAlone ? "died only here: made again" : "placed anew: made again"));
            it = _spawned.erase(it);
        }

        // Ours read, the others driven.
        const double now = PreciseSeconds();
        std::map<uint64_t, Report> reported;
        for (auto &[id, s] : _spawned) {
            if (s.failed) {
                continue;
            }
            const Wanted &w = wanted.at(id);
            if (w.simulating != s.simulating) {
                s.simulating = w.simulating;
                s.lastAt     = 0.0;
                Game::ForgetNpcDriver(id); // its AI runs it from here, or our orders do
                Core::Trace("world: server NPC %llu (%s): %s", static_cast<unsigned long long>(id), w.config.c_str(), w.simulating ? "we simulate it" : "simulated by another player");
            }
            const uintptr_t agent = Game::NpcAgent(s.record);
            float local           = 0.0f;
            const bool known      = agent && Game::ReadAgentHealth(agent, local);
            if (!w.simulating) {
                if (known && w.health == 0.0f) {
                    if (local > 0.0f) {
                        Game::SetAgentHealth(agent, 0.0f); // dead for its simulator: dead here
                    }
                    continue;
                }
                if (known && w.health > 0.0f) {
                    // Hurt here by our player (who just fired): sent to its simulator. Hurt by
                    // anything else here (a fall, an animal of our world): not real, undone.
                    const bool byUs = Game::LocalPlayerFiredLately(3000);
                    if (local <= 0.0f) {
                        if (!s.diedAt) {
                            s.diedAt = GetTickCount64();
                            if (byUs) {
                                damageOut.emplace_back(id, w.health);
                            }
                            Core::Trace("world: server NPC %llu died here%s", static_cast<unsigned long long>(id), byUs ? ": the kill sent" : " (not by us): made again");
                        }
                        continue;
                    }
                    if (local < w.health - 0.5f) {
                        if (byUs) {
                            damageOut.emplace_back(id, w.health - local);
                        }
                        Game::SetAgentHealth(agent, w.health); // its simulator decides
                    }
                    else if (local > w.health + 0.5f) {
                        Game::SetAgentHealth(agent, w.health); // hurt elsewhere
                    }
                }
                if (known && local > 0.0f) {
                    Game::DriveNpcTo(id, s.record, w.pose);
                }
                continue;
            }
            // Ours: the damage others did to their copies.
            if (const auto hit = damageIn.find(id); hit != damageIn.end() && known && local > 0.0f) {
                const float left = std::max(0.0f, local - hit->second);
                Game::SetAgentHealth(agent, left);
                Core::Trace("world: server NPC %llu hit for %.0f by another player: %.0f left", static_cast<unsigned long long>(id), hit->second, left);
                local = left;
            }
            Game::NpcPose pose;
            if (!Game::ReadNpcPose(s.record, pose)) {
                continue;
            }
            const double dt = now - s.lastAt;
            if (s.lastAt > 0.0 && dt > 0.001) {
                const float k = static_cast<float>(std::min(1.0, dt / 0.15));
                for (int i = 0; i < 2; ++i) {
                    const float measured = (pose.position[i * 2] - s.last[i * 2]) / static_cast<float>(dt);
                    s.velocity[i] += (measured - s.velocity[i]) * k;
                }
            }
            std::copy(std::begin(pose.position), std::end(pose.position), std::begin(s.last));
            s.lastAt         = now;
            pose.velocity[0] = s.velocity[0];
            pose.velocity[1] = s.velocity[1];
            reported[id]     = Report {pose, known ? local : -1.0f, s.revision};
        }
        {
            std::lock_guard lock(_mutex);
            _reported.swap(reported);
            _damageOut.insert(_damageOut.end(), damageOut.begin(), damageOut.end());
        }

        const uint64_t ms = GetTickCount64();
        for (const auto &[id, w] : wanted) {
            auto found = _spawned.find(id);
            if (found != _spawned.end() && (!found->second.failed || ms - found->second.failedAt < 5000)) {
                continue;
            }
            uintptr_t record      = 0;
            Core::Crumb("server npc spawn", id);
            const uintptr_t agent = Game::SpawnNpcAt(w.config.c_str(), w.pose.position, w.pose.heading, &record);
            Spawned &s            = _spawned[id];
            s                     = Spawned {};
            s.record              = record;
            s.revision            = w.revision;
            s.simulating          = w.simulating;
            s.failed              = !record || !Game::ReadNpcGroup(record, s.group);
            s.failedAt            = ms;
            Core::Trace("world: server NPC %llu (%s) at %.1f %.1f %.1f: %s%s", static_cast<unsigned long long>(id), w.config.c_str(), w.pose.position[0], w.pose.position[1], w.pose.position[2],
                s.failed ? "NOT spawned (tried again in 5 s)" : (agent ? "spawned" : "record made, agent to come"), w.simulating ? ", we simulate it" : "");
            break; // one a tick: spawning is heavy
        }
    }
} // namespace AvatarMP::Features::World
