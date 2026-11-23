#include "combat_module.h"

#include "core/module_support.h"
#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/recording/recording_service.h"

#include "shared/features/player/player_entity.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/damage.h"
#include "shared/rpc/shots.h"

#include <logging/logger.h>
#include <networking/network_server.h>

namespace AvatarMP::Features::Combat {
    CombatModule::CombatModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording): _server(server), _bot(bot), _recording(recording) {}

    void CombatModule::RegisterRpcs() {
        using Framework::Networking::Sender;
        if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
            // A player's gun shots go to everyone else; the bot keeps the ones it replays.
            net->RegisterRPC<Shared::RPC::Shots>([this, net](const Shared::RPC::Shots &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.entries.empty()) {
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
            // game. The bot keeps a health of its own (test).
            net->RegisterRPC<Shared::RPC::Damage>([this, net](const Shared::RPC::Damage &payload, Sender sender, EntityWorld &world) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.amount <= 0.0f || payload.amount > 10000.0f) {
                    return;
                }
                // A replay has no game to be hurt in.
                if (_recording.IsReplay(payload.targetId)) {
                    return;
                }
                std::string senderName, targetName;
                MafiaNet::PeerGuid targetOwner = MafiaNet::UNASSIGNED_PEER_GUID;
                if (payload.targetId == senderId) {
                    const auto player = world.Read<Shared::Entities::PlayerEntity>(senderId);
                    if (!player) {
                        return;
                    }
                    senderName = targetName = player->nickname;
                    targetOwner             = player->ownerGUID;
                }
                else {
                    const auto [from, target] = world.Read<Shared::Entities::PlayerEntity, Shared::Entities::PlayerEntity>(senderId, payload.targetId);
                    if (!from || !target) {
                        return;
                    }
                    senderName  = from->nickname;
                    targetName  = target->nickname;
                    targetOwner = target->ownerGUID;
                }
                if (payload.targetId == _bot.Id()) {
                    _server.PostToTick([this, targetId = payload.targetId, amount = payload.amount]() {
                        _bot.OnDamage(targetId, amount);
                    });
                    return;
                }
                Shared::RPC::Damage forwarded;
                forwarded.targetId = payload.targetId;
                forwarded.sourceId = senderId;
                forwarded.amount   = payload.amount;
                net->SendRPC(forwarded, MafiaNet::ToGuid(targetOwner));
                Framework::Logging::GetLogger("AvatarMP")->info("{} hit {} for {:.0f}", senderName, targetName, payload.amount);
            });
            // Arrows likewise.
            net->RegisterRPC<Shared::RPC::Arrows>([this, net](const Shared::RPC::Arrows &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.entries.empty()) {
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
