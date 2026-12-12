#include <utils/safe_win32.h>

#include "world_service.h"

#include "core/checks.h"
#include "core/crash.h"
#include "core/trace.h"
#include "game/local_player.h"
#include "game/player_clone.h"
#include "game/pvp.h"
#include "game/retarget.h"
#include "game/weapons.h"

#include "shared/features/player/player_entity.h"
#include "shared/features/world/world_npc_entity.h"
#include "shared/features/world/world_prop_entity.h"

#include <core_modules.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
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

        // A carried prop (World.attachProp) made again where its carrier's bone has it: when it moved this far
        // or turned this much (largest change of a rotation row entry), at most this often. The game knows no
        // move for a spawned prop (docs/design/scripting_api.md 3): each placement is a despawn and a spawn.
        constexpr float kCarriedStep    = 0.15f;
        constexpr float kCarriedTurn    = 0.10f;
        constexpr uint64_t kCarriedMs   = 100;

        // Main thread: where the carrier's game character has the prop this frame (row-vector rotation rows
        // times the scale, and position), from the bone and the offset in its axes. False when the carrier's
        // character is not drawn here.
        bool PlaceCarried(const Shared::Entities::PropAttachment &attach, uint64_t localId, float scale, float position[3], float rows[9]) {
            uintptr_t agent = 0;
            if (attach.target == localId) {
                Game::LocalPlayerState local;
                agent = Game::ReadLocalPlayer(local) ? local.entity : 0;
            }
            else {
                uint64_t age = 0;
                agent        = Game::ReplicaOfPlayer(attach.target, &age);
                agent        = age < 1000 ? agent : 0;
            }
            char bone[Shared::Entities::PropAttachment::kMaxBone + 1] {};
            std::memcpy(bone, attach.bone, Shared::Entities::PropAttachment::kMaxBone);
            float world[16] {};
            if (!agent || !Game::AgentBoneWorld(agent, bone, world)) {
                return false;
            }
            // The offset in the bone's axes: rows O (its rotation) and its translation, times the bone's world.
            glm::quat q(attach.rotation[3], attach.rotation[0], attach.rotation[1], attach.rotation[2]);
            q                 = glm::length(q) > 0.5f ? glm::normalize(q) : glm::identity<glm::quat>();
            const glm::mat3 o = glm::mat3_cast(q);
            // Bone axes, unit and square (a spawn matrix must not be skewed).
            glm::vec3 ax(world[0], world[1], world[2]), ay(world[4], world[5], world[6]);
            if (glm::length(ax) < 1e-4f || glm::length(ay) < 1e-4f) {
                return false;
            }
            ax           = glm::normalize(ax);
            ay           = glm::normalize(ay - ax * glm::dot(ax, ay));
            const glm::vec3 az = glm::cross(ax, ay);
            const glm::vec3 axes[3] {ax, ay, az};
            for (int k = 0; k < 3; ++k) {
                position[k] = world[12 + k] + attach.offset[0] * axes[0][k] + attach.offset[1] * axes[1][k] + attach.offset[2] * axes[2][k];
            }
            for (int i = 0; i < 3; ++i) {
                // Row i of O (glm's column i holds where axis i goes) in the bone's axes.
                const glm::vec3 row = o[i][0] * axes[0] + o[i][1] * axes[1] + o[i][2] * axes[2];
                for (int j = 0; j < 3; ++j) {
                    rows[i * 3 + j] = row[j] * scale;
                }
            }
            return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
        }
    } // namespace

    void WorldService::Sync() {
        std::map<uint64_t, Wanted> wanted;
        std::map<uint64_t, WantedProp> wantedProps;
        std::map<uint64_t, Report> reported;
        {
            std::lock_guard lock(_mutex);
            reported = _reported;
        }
        if (auto *replication = Framework::CoreModules::GetReplication()) {
            const Framework::Networking::Replication::ClientEntities entities(*replication);
            // Our own avatar's id (a prop we carry is placed on our own character).
            uint64_t localId = 0;
            entities.ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
                if (!localId && entity->ownerGUID == replication->GetMyGUID() && dynamic_cast<Shared::Entities::PlayerEntity *>(entity)) {
                    localId = entity->GetNetworkID();
                }
            });
            entities.ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
                if (auto *prop = dynamic_cast<Shared::Entities::WorldPropEntity *>(entity)) {
                    if (!prop->name.empty()) {
                        WantedProp &w = wantedProps[prop->GetNetworkID()];
                        w.name        = prop->name;
                        w.heading     = prop->heading;
                        w.scale       = prop->scale;
                        w.revision    = prop->revision;
                        const glm::quat q = glm::normalize(prop->rotation);
                        w.rotation[0]     = q.x;
                        w.rotation[1]     = q.y;
                        w.rotation[2]     = q.z;
                        w.rotation[3]     = q.w;
                        // Row i: where the rotation takes axis i (glm's column i), times the scale.
                        const glm::mat3 m = glm::mat3_cast(q);
                        for (int i = 0; i < 3; ++i) {
                            for (int j = 0; j < 3; ++j) {
                                w.rows[i * 3 + j] = m[i][j] * prop->scale;
                            }
                        }
                        w.position[0] = prop->position.x;
                        w.position[1] = prop->position.y;
                        w.position[2] = prop->position.z;
                        w.carried     = prop->attach.target != 0;
                        if (w.carried) {
                            PlaceCarried(prop->attach, localId, prop->scale, w.position, w.rows);
                        }
                    }
                    return;
                }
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
        _wantedProps.swap(wantedProps);
    }

    std::vector<WorldService::SeenProp> WorldService::StreamedProps() {
        std::lock_guard lock(_mutex);
        std::vector<SeenProp> out;
        for (const auto &[id, w] : _wantedProps) {
            SeenProp seen;
            seen.id      = id;
            seen.name    = w.name;
            seen.heading = w.heading;
            seen.scale   = w.scale;
            std::copy(std::begin(w.rotation), std::end(w.rotation), std::begin(seen.rotation));
            std::copy(std::begin(w.position), std::end(w.position), std::begin(seen.position));
            const auto in = _propsIn.find(id);
            seen.spawned  = in != _propsIn.end() && in->second;
            out.push_back(std::move(seen));
        }
        return out;
    }

    void WorldService::PreviewProp(uint64_t id, const float position[3], const float rows[9]) {
        std::lock_guard lock(_mutex);
        _preview.id = id;
        std::copy(position, position + 3, std::begin(_preview.position));
        std::copy(rows, rows + 9, std::begin(_preview.rows));
        _preview.released = false;
    }

    void WorldService::ReleasePropPreview(uint64_t id) {
        std::lock_guard lock(_mutex);
        if (_preview.id != id) {
            return;
        }
        const auto w      = _wantedProps.find(id);
        _preview.released = true;
        _preview.revision = w != _wantedProps.end() ? w->second.revision : 0;
    }

    // Server thread: the props streamed to us made in our game (one a tick), those gone or placed
    // anew removed; once a second each one wanted for 3 s or more is checked made (world.prop).
    void WorldService::UpdateProps() {
        std::map<uint64_t, WantedProp> wanted;
        PropPreview preview;
        {
            std::lock_guard lock(_mutex);
            // The server's new placement arrived: the preview has done its job.
            if (_preview.id && _preview.released) {
                const auto w = _wantedProps.find(_preview.id);
                if (w == _wantedProps.end() || w->second.revision != _preview.revision) {
                    _preview = PropPreview {};
                }
            }
            wanted  = _wantedProps;
            preview = _preview;
        }
        const uint64_t ms = GetTickCount64();
        // The previewed prop made again where the gizmo has it, 10 times a second at most.
        if (preview.id) {
            const auto w = wanted.find(preview.id);
            const auto s = _spawnedProps.find(preview.id);
            if (w != wanted.end() && s != _spawnedProps.end() && (s->second.uid[0] || s->second.uid[1]) && ms - s->second.madeAt >= 100) {
                SpawnedProp &made = s->second;
                const float dx = made.position[0] - preview.position[0], dy = made.position[1] - preview.position[1], dz = made.position[2] - preview.position[2];
                float turned   = 0.0f;
                for (int i = 0; i < 9; ++i) {
                    turned = std::max(turned, std::abs(made.rows[i] - preview.rows[i]));
                }
                if (dx * dx + dy * dy + dz * dz > 1e-4f || turned > 1e-3f) {
                    Game::DespawnProp(made.uid);
                    made.uid[0] = made.uid[1] = 0;
                    Game::SpawnPropRows(w->second.name, preview.position, preview.rows, made.uid);
                    std::copy(std::begin(preview.position), std::end(preview.position), std::begin(made.position));
                    std::copy(std::begin(preview.rows), std::end(preview.rows), std::begin(made.rows));
                    made.madeAt = ms;
                }
            }
        }
        // Carried props made again on their carrier's bone when it moved (kCarried*), at most one a tick.
        for (auto &[id, made] : _spawnedProps) {
            const auto w = wanted.find(id);
            if (w == wanted.end() || !w->second.carried || w->second.revision != made.revision || !(made.uid[0] || made.uid[1]) || ms - made.madeAt < kCarriedMs || id == preview.id) {
                continue;
            }
            const float dx = made.position[0] - w->second.position[0], dy = made.position[1] - w->second.position[1], dz = made.position[2] - w->second.position[2];
            float turned   = 0.0f;
            for (int i = 0; i < 9; ++i) {
                turned = std::max(turned, std::abs(made.rows[i] - w->second.rows[i]));
            }
            if (dx * dx + dy * dy + dz * dz < kCarriedStep * kCarriedStep && turned < kCarriedTurn) {
                continue;
            }
            Core::Crumb("server prop carried", id);
            Game::DespawnProp(made.uid);
            made.uid[0] = made.uid[1] = 0;
            Game::SpawnPropRows(w->second.name, w->second.position, w->second.rows, made.uid);
            std::copy(std::begin(w->second.position), std::end(w->second.position), std::begin(made.position));
            std::copy(std::begin(w->second.rows), std::end(w->second.rows), std::begin(made.rows));
            made.madeAt  = ms;
            made.triedAt = ms;
            break;
        }
        for (auto it = _spawnedProps.begin(); it != _spawnedProps.end();) {
            const auto w = wanted.find(it->first);
            if (w != wanted.end() && w->second.revision == it->second.revision) {
                ++it;
                continue;
            }
            if (it->second.uid[0] || it->second.uid[1]) {
                const bool gone = Game::DespawnProp(it->second.uid);
                Core::Checks::Record("world.prop.removed", gone, 1.0f, "server prop %llu: the game's despawn failed", static_cast<unsigned long long>(it->first));
                Core::Trace("world: server prop %llu %s: despawn %s", static_cast<unsigned long long>(it->first), w == wanted.end() ? "removed (out of range)" : "placed anew", gone ? "done" : "FAILED");
            }
            it = _spawnedProps.erase(it);
        }
        for (const auto &[id, w] : wanted) {
            auto found = _spawnedProps.find(id);
            if (found != _spawnedProps.end() && (found->second.uid[0] || found->second.uid[1] || ms - found->second.triedAt < 5000)) {
                continue;
            }
            SpawnedProp &s = _spawnedProps[id];
            s.revision     = w.revision;
            s.triedAt      = ms;
            if (!s.seenAt) {
                s.seenAt = ms;
            }
            // Being previewed: made where the gizmo has it.
            const bool previewed = preview.id == id;
            const float *at      = previewed ? preview.position : w.position;
            const float *rows    = previewed ? preview.rows : w.rows;
            std::copy(at, at + 3, std::begin(s.position));
            std::copy(rows, rows + 9, std::begin(s.rows));
            s.madeAt = ms;
            Core::Crumb("server prop spawn", id);
            const std::string result = Game::SpawnPropRows(w.name, at, rows, s.uid);
            Core::Trace("world: server prop %llu (%s) at %.1f %.1f %.1f: %s", static_cast<unsigned long long>(id), w.name.c_str(), w.position[0], w.position[1], w.position[2], result.c_str());
            break; // one a tick
        }
        std::map<uint64_t, bool> in;
        for (const auto &[id, s] : _spawnedProps) {
            in[id] = s.uid[0] || s.uid[1];
        }
        if (ms - _propsCheckedAt >= 1000) {
            _propsCheckedAt = ms;
            for (const auto &[id, s] : _spawnedProps) {
                if (ms - s.seenAt >= 3000) {
                    const auto w = wanted.find(id);
                    Core::Checks::Record("world.prop", in[id], 1.0f, "server prop %llu (%s) streamed to us for %llu ms, not made in our game", static_cast<unsigned long long>(id),
                        w != wanted.end() ? w->second.name.c_str() : "?", static_cast<unsigned long long>(ms - s.seenAt));
                }
            }
        }
        std::lock_guard lock(_mutex);
        _propsIn.swap(in);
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
        UpdateProps();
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
