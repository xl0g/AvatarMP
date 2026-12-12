#include "combat_module.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/recording/recording_service.h"
#include "features/script_api/script_api.h"
#include "features/security/security_module.h"
#include "features/security/server_player.h"

#include "shared/features/player/player_entity.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/damage.h"
#include "shared/rpc/shots.h"

#include <logging/logger.h>
#include <networking/network_server.h>

#include <cmath>

namespace AvatarMP::Features::Combat {
    CombatModule::CombatModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording): _server(server), _bot(bot), _recording(recording) {}

    namespace {
        bool ShooterDead(EntityWorld &world, uint64_t id) {
            const auto player = world.Read<Shared::Entities::PlayerEntity>(id);
            return player && player->maxHealth > 0.0f && player->health <= 0.0f;
        }
    } // namespace

    void CombatModule::RegisterRpcs() {
        using Framework::Networking::Sender;
        if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
            // A player's gun shots go to everyone else; the bot keeps the ones it replays. At most 16
            // entries a message (Shots::Serialize), a budget per connection, none from the dead.
            net->RegisterRPC<Shared::RPC::Shots>([this, net](const Shared::RPC::Shots &payload, Sender sender, EntityWorld &world) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.entries.empty() || !_server.GetSecurity().Allow(sender.Guid(), Security::Budget::Shots) || ShooterDead(world, senderId)) {
                    return;
                }
                Shared::RPC::Shots relayed;
                relayed.playerId = senderId;
                relayed.entries  = payload.entries;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recording.NotifyShots(senderId, relayed.entries);
                _server.PostToTick([this, senderId, at = Seconds(), entries = payload.entries]() {
                    _bot.OnShots(senderId, at, entries);
                });
            });
            // PvP: damage the shooter's game saw on its character of the victim goes to the victim's
            // game, once the server finds the claim possible (security audit H1): the pvp rule, a
            // finite amount up to "pvp_max_hit", both players alive and within "pvp_max_distance",
            // a budget per shooter. The bot keeps a health of its own (test).
            net->RegisterRPC<Shared::RPC::Damage>([this, net](const Shared::RPC::Damage &payload, Sender sender, EntityWorld &world) {
                const uint64_t senderId = sender.Avatar();
                auto &security          = _server.GetSecurity();
                if (!senderId || !security.Allow(sender.Guid(), Security::Budget::Damage)) {
                    return;
                }
                const auto config     = _server.GetModConfig();
                const float maxHit    = static_cast<float>(config.Get<double>("pvp_max_hit"));
                const float maxRange  = static_cast<float>(config.Get<double>("pvp_max_distance"));
                if (!std::isfinite(payload.amount) || payload.amount <= 0.0f || payload.amount > maxHit) {
                    security.Reject(sender.Guid(), Security::Budget::Damage, "amount out of range");
                    return;
                }
                // A replay has no game to be hurt in.
                if (_recording.IsReplay(payload.targetId)) {
                    return;
                }
                const bool self = payload.targetId == senderId;
                if (!self && !config.Get<bool>("pvp")) {
                    return;
                }
                std::string senderName, targetName;
                MafiaNet::PeerGuid targetOwner = MafiaNet::UNASSIGNED_PEER_GUID;
                const char *refused            = nullptr;
                if (self) {
                    const auto player = world.Read<Shared::Entities::PlayerEntity>(senderId);
                    if (!player) {
                        return;
                    }
                    senderName = targetName = player->nickname;
                    targetOwner             = player->ownerGUID;
                    refused                 = Security::ServerPlayer::Alive(*player) ? nullptr : "dead";
                }
                else {
                    const auto [from, target] = world.Read<Shared::Entities::PlayerEntity, Shared::Entities::PlayerEntity>(senderId, payload.targetId);
                    if (!from || !target) {
                        return;
                    }
                    senderName      = from->nickname;
                    targetName      = target->nickname;
                    targetOwner     = target->ownerGUID;
                    const bool bot  = payload.targetId == _bot.Id();
                    const float far = glm::length(from->position - target->position);
                    refused         = !Security::ServerPlayer::Alive(*from)                ? "shooter dead"
                                    : !bot && !Security::ServerPlayer::Alive(*target)      ? "target dead"
                                    : !std::isfinite(far) || far > maxRange                ? "too far"
                                                                                           : nullptr;
                }
                if (refused) {
                    Framework::Logging::GetLogger("Security")->debug("{} hit {} for {:.0f}: refused ({})", senderName, targetName, payload.amount, refused);
                    return;
                }
                if (payload.targetId == _bot.Id()) {
                    _server.PostToTick([this, targetId = payload.targetId, amount = payload.amount]() {
                        _bot.OnDamage(targetId, amount);
                    });
                    return;
                }
                // The server's health of the victim takes it first (health_check enforce: what the
                // victim's game is told, and a death decided here; docs/design/health.md).
                float told  = payload.amount;
                bool killed = false;
                {
                    auto target = world.Write<Shared::Entities::PlayerEntity>(payload.targetId);
                    if (auto *victim = target ? dynamic_cast<Security::ServerPlayer *>(&*target) : nullptr) {
                        told = victim->TakeDamage(payload.amount, &killed);
                    }
                }
                if (told <= 0.0f) {
                    Framework::Logging::GetLogger("Security")->debug("{} hit {} for {:.0f}: refused (dead on the server)", senderName, targetName, payload.amount);
                    return;
                }
                Shared::RPC::Damage forwarded;
                forwarded.targetId = payload.targetId;
                forwarded.sourceId = senderId;
                forwarded.amount   = told;
                net->SendRPC(forwarded, MafiaNet::ToGuid(targetOwner));
                ScriptApi::NotifyDamage(senderId, payload.targetId, payload.amount); // playerDamage, the killer of a death
                Framework::Logging::GetLogger("AvatarMP")->info("{} hit {} for {:.0f}{}", senderName, targetName, payload.amount, killed ? ": killed (server)" : "");
            });
            // Arrows likewise.
            net->RegisterRPC<Shared::RPC::Arrows>([this, net](const Shared::RPC::Arrows &payload, Sender sender, EntityWorld &world) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.entries.empty() || !_server.GetSecurity().Allow(sender.Guid(), Security::Budget::Arrows) || ShooterDead(world, senderId)) {
                    return;
                }
                Shared::RPC::Arrows relayed;
                relayed.playerId = senderId;
                relayed.entries  = payload.entries;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recording.NotifyArrows(senderId, relayed.entries);
                _server.PostToTick([this, senderId, at = Seconds(), entries = payload.entries]() {
                    _bot.OnArrows(senderId, at, entries);
                });
            });
        }
    }
} // namespace AvatarMP::Features::Combat
