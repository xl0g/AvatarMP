#include "server.h"

#include "shared/entities/player_entity.h"

#include <core_modules.h>
#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/rpc/chat_message.h>
#include <networking/replication/replication_manager.h>

#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>

namespace AvatarMP {
    void Server::PostInit() {

        Framework::Logging::GetLogger("AvatarMP")->info("Server ready");
    }

    void Server::PreShutdown() {
        Framework::Logging::GetLogger("AvatarMP")->info("Server shutting down");
    }

    namespace {
        Framework::Networking::Replication::ReplicationManager *Replication(Framework::Integrations::Server::Instance &server) {
            auto *net = server.GetNetworkingEngine()->GetNetworkServer();
            return net ? net->GetReplicationManager() : nullptr;
        }

        double Seconds() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    } // namespace

    void Server::PostUpdate() {
        UpdateBot();
        LogPlayerPositions();
    }

    void Server::UpdateBot() {
        auto *replication = Replication(*this);
        if (!replication) {
            return;
        }
        // The first real player that has sent a position.
        Shared::Entities::PlayerEntity *anchor = nullptr;
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (!anchor && player && player->GetNetworkID() != _botId && player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID && player->position != glm::vec3(0.0f)) {
                anchor = player;
            }
        });
        auto *bot         = _botId ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(_botId)) : nullptr;
        const auto remove = [&]() {
            if (bot) {
                replication->DestroyEntity(bot);
                bot = nullptr;
                Framework::Logging::GetLogger("AvatarMP")->info("Bot removed");
            }
            _botId = 0;
            _botTrail.clear();
        };
        if (!anchor) {
            remove();
            return;
        }

        const double now = Seconds();
        const TrailPose current {now, anchor->position, anchor->velocity, anchor->rotation, anchor->crouched, anchor->airType, anchor->traversal, anchor->charged, anchor->jumps};
        const auto changed = [&](const TrailPose &last) {
            return last.position != current.position || last.rotation != current.rotation || last.crouched != current.crouched || last.airType != current.airType || last.traversal != current.traversal
                || last.jumps != current.jumps;
        };
        const bool moved = _botTrail.empty() || changed(_botTrail.back());
        if (moved) {
            _botTrail.push_back(current);
        }
        if (_recordingNow) {
            if (_recording.empty() || moved) {
                TrailPose recorded = current;
                recorded.time      = now - _recordingStartedAt;
                _recording.push_back(recorded);
            }
            if (now - _recordingStartedAt > kMaxRecordingSeconds) {
                _recordingNow = false;
                Say(fmt::format("Recording stopped at {:.0f} s ({} poses). /bot play to replay it.", kMaxRecordingSeconds, _recording.size()));
            }
        }

        // A path is recorded with no bot out too.
        if (_botMode == BotMode::Off) {
            remove();
            return;
        }

        // The pose to show: the live trail 3 s late, or the recording there and back again.
        TrailPose pose {};
        if (_botMode == BotMode::Play && _recording.size() > 1) {
            const double length = _recording.back().time;
            double t            = std::fmod(now - _playStartedAt, 2.0 * length);
            const bool back     = t > length;
            if (back) {
                t = 2.0 * length - t;
            }
            size_t i = 0;
            while (i + 1 < _recording.size() && _recording[i + 1].time <= t) {
                ++i;
            }
            pose = _recording[i];
            if (back) {
                // Walking the path backwards: facing and velocity turn round.
                pose.rotation = glm::angleAxis(3.14159265f, glm::vec3(0.0f, 1.0f, 0.0f)) * pose.rotation;
                pose.velocity = -pose.velocity;
            }
        }
        else {
            const double replayAt = now - kBotDelaySeconds;
            while (_botTrail.size() > 1 && _botTrail[1].time <= replayAt) {
                _botTrail.pop_front();
            }
            if (_botTrail.front().time > replayAt) {
                return; // not enough of the player's path yet
            }
            pose = _botTrail.front();
        }

        if (!bot) {
            bot = replication->CreateEntity<Shared::Entities::PlayerEntity>();
            if (!bot) {
                return;
            }
            bot->nickname = "Bot";
            _botId        = bot->GetNetworkID();
            Framework::Logging::GetLogger("AvatarMP")->info("Bot created near {}", anchor->nickname);
        }
        bot->position = pose.position;
        bot->velocity = pose.velocity;
        bot->rotation  = pose.rotation;
        bot->crouched  = pose.crouched;
        bot->airType   = pose.airType;
        bot->traversal = pose.traversal;
        bot->charged   = pose.charged;
        bot->jumps     = pose.jumps;
    }

    void Server::Say(const std::string &text) {
        if (auto *net = GetNetworkingEngine()->GetNetworkServer()) {
            Framework::Networking::RPC::ChatMessage message;
            message.author = "Server";
            message.text   = text;
            net->BroadcastRPC(message);
        }
        Framework::Logging::GetLogger("Chat")->info("Server: {}", text);
    }

    void Server::OnChatCommand(uint64_t, const std::string &, const std::string &command, const std::vector<std::string> &args) {
        if (command != "bot") {
            Say(fmt::format("Unknown command /{}", command));
            return;
        }
        const std::string what = args.empty() ? "" : args[0];
        if (what == "record") {
            _recording.clear();
            _recordingNow       = true;
            _recordingStartedAt = Seconds();
            Say("Recording your path: walk, run, stop, turn... then /bot stop.");
        }
        else if (what == "stop") {
            _recordingNow = false;
            Say(fmt::format("Recorded {:.1f} s ({} poses). /bot play to replay it.", _recording.empty() ? 0.0 : _recording.back().time, _recording.size()));
        }
        else if (what == "play") {
            if (_recording.size() < 2) {
                Say("Nothing recorded yet: /bot record first.");
                return;
            }
            _recordingNow  = false;
            _botMode       = BotMode::Play;
            _playStartedAt = Seconds();
            Say("The bot replays the recorded path, there and back again.");
        }
        else if (what == "follow") {
            _botMode = BotMode::Follow;
            _botTrail.clear();
            Say("The bot follows your path 3 s late.");
        }
        else if (what == "off") {
            _botMode = BotMode::Off;
            Say("Bot removed.");
        }
        else {
            Say("/bot follow | record | stop | play | off");
        }
    }

    void Server::LogPlayerPositions() {
        static double last = 0.0;
        const double now   = Seconds();
        auto *replication  = Replication(*this);
        if (!replication || now - last < 5.0) {
            return;
        }
        last = now;
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (player && player->GetNetworkID() != _botId) {
                Framework::Logging::GetLogger("AvatarMP")->debug("{} at {:.2f} {:.2f} {:.2f}", player->nickname, player->position.x, player->position.y, player->position.z);
            }
        });
    }

    void Server::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info) {
        // The connection's avatar: the Framework finishes the connection once it has a viewer.
        auto *net         = GetNetworkingEngine()->GetNetworkServer();
        auto *replication = net ? net->GetReplicationManager() : nullptr;
        if (!replication) {
            return;
        }
        auto *player = replication->CreateEntity<Shared::Entities::PlayerEntity>();
        if (!player) {
            Framework::Logging::GetLogger("AvatarMP")->error("Could not create the avatar of {}", info.nickname);
            return;
        }
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        replication->SetViewer(info.guid, player);
        Framework::Logging::GetLogger("AvatarMP")->info("{} joined", info.nickname);
    }

    void Server::OnChatMessage(uint64_t senderNetworkId, const std::string &text) {
        // Every line goes to everyone, under its author's nickname.
        auto *net         = GetNetworkingEngine()->GetNetworkServer();
        auto *replication = net ? net->GetReplicationManager() : nullptr;
        auto *player      = replication ? dynamic_cast<Shared::Entities::PlayerEntity *>(replication->GetEntityByNetworkID(senderNetworkId)) : nullptr;
        Framework::Networking::RPC::ChatMessage message;
        message.author = player ? player->nickname : "?";
        message.text   = text;
        net->BroadcastRPC(message);
        Framework::Logging::GetLogger("Chat")->info("{}: {}", message.author, text);
    }

    void Server::OnPlayerDisconnect(MafiaNet::PeerGuid guid) {
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }
} // namespace AvatarMP
