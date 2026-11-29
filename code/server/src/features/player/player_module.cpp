#include "player_module.h"

#include "core/server.h"
#include "features/bot/bot_module.h"
#include "features/recording/recording_service.h"

#include "shared/rpc/animation_state.h"
#include "shared/rpc/open_creator.h"
#include "shared/rpc/set_identity.h"
#include "shared/rpc/set_look.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>

#include <cctype>
#include <cmath>

namespace AvatarMP::Features::Player {
    namespace {
        // A first or last name: 2..20 characters, letters (any UTF-8 letter byte), spaces, ' and -,
        // trimmed. Empty when not valid.
        std::string CleanName(std::string name) {
            while (!name.empty() && name.back() == ' ') {
                name.pop_back();
            }
            while (!name.empty() && name.front() == ' ') {
                name.erase(name.begin());
            }
            size_t letters = 0;
            for (const unsigned char c : name) {
                const bool letter = std::isalpha(c) || c >= 0x80;
                if (!letter && c != ' ' && c != '\'' && c != '-') {
                    return {};
                }
                letters += letter && (c < 0x80 || c >= 0xC0); // a UTF-8 sequence counts once
            }
            return letters >= 2 && letters <= 20 && name.size() <= 60 ? name : std::string();
        }
    } // namespace

    PlayerModule::PlayerModule(Server &server, Bot::BotModule &bot, Recording::RecordingService &recording): _server(server), _bot(bot), _recording(recording) {}

    std::string PlayerModule::AccountOf(MafiaNet::PeerGuid guid) {
        std::lock_guard lock(_accountsMutex);
        const auto it = _accounts.find(guid);
        return it != _accounts.end() ? it->second : std::string();
    }

    void PlayerModule::ConfigureStreaming() {
        _store.Open("players.db");
        // Players stream within PlayerEntity::kStreamRange of each other (set on every avatar and on
        // the bot), with a margin before they stream out again.
        if (auto *replication = Replication(_server)) {
            replication->SetInterestStreamOutMargin(Shared::Entities::PlayerEntity::kStreamOutMargin);
            Framework::Logging::GetLogger("AvatarMP")->info("Players stream within {:.0f} m (out past {:.0f} m)", Shared::Entities::PlayerEntity::kStreamRange,
                Shared::Entities::PlayerEntity::kStreamRange + Shared::Entities::PlayerEntity::kStreamOutMargin);
        }
        else {
            Framework::Logging::GetLogger("AvatarMP")->warn("No replication manager at PostInit: the stream-out margin is not set");
        }
    }

    void PlayerModule::RegisterRpcs() {
        // Each player's animation variables go to everyone else, as they are (lossy and in order:
        // a newer one replaces a lost one, and all of them come twice a second).
        // The handlers run on the packet thread: they relay at once, and hand what the bot needs to
        // the tick thread (PostToTick).
        using Framework::Networking::Sender;
        if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
            net->RegisterRPC<Shared::RPC::AnimationState>([this, net](const Shared::RPC::AnimationState &payload, Sender sender, EntityWorld &) {
                const uint64_t senderId = sender.Avatar();
                if (!senderId || payload.data.empty()) {
                    return;
                }
                Shared::RPC::AnimationState relayed;
                relayed.playerId = senderId;
                relayed.part     = payload.part > 3 ? 0 : payload.part; // 2: movement block, 3: extra state blocks
                relayed.data     = payload.data;
                net->BroadcastRPC(relayed, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, sender.Connection(), Framework::Networking::Channel::Presentation);
                _recording.NotifyAnimationState(senderId, relayed.part, relayed.data);
                _server.PostToTick([this, senderId, part = relayed.part, data = payload.data]() {
                    _bot.OnAnimationState(senderId, part, data);
                });
            });
            // Who a player's character is (the creator): checked, kept for their account.
            net->RegisterRPC<Shared::RPC::SetIdentity>([this](const Shared::RPC::SetIdentity &payload, Sender sender, EntityWorld &world) {
                const auto player = world.Read<Shared::Entities::PlayerEntity>(sender.Avatar());
                if (!player) {
                    return;
                }
                const std::string first = CleanName(payload.firstName), last = CleanName(payload.lastName);
                const bool clanOk       = payload.clan.empty() || payload.clan == "sarentu" || payload.clan == "aranahe" || payload.clan == "zeswa" || payload.clan == "other";
                if (first.empty() || last.empty() || payload.age < 18 || payload.age > 99 || !clanOk) {
                    Framework::Logging::GetLogger("AvatarMP")->warn("{}: identity refused ({} {}, {}, {})", player->nickname, payload.firstName, payload.lastName, payload.age, payload.clan);
                    return;
                }
                _store.SaveIdentity(AccountOf(player->ownerGUID), first, last, payload.age, payload.clan);
                Framework::Logging::GetLogger("AvatarMP")->info("{} is {} {}, {}{}", player->nickname, first, last, payload.age, payload.clan.empty() ? "" : ", clan " + payload.clan);
            });
            // A player's look from the appearance editor: kept, and sent to everyone.
            net->RegisterRPC<Shared::RPC::SetLook>([this](const Shared::RPC::SetLook &payload, Sender sender, EntityWorld &world) {
                auto player = world.Write<Shared::Entities::PlayerEntity>(sender.Avatar());
                if (!player) {
                    return;
                }
                player->look       = payload.look;
                player->look.known = 1;
                {
                    std::lock_guard lock(_looksMutex);
                    _looks[player->nickname] = player->look;
                }
                _store.SaveLook(AccountOf(player->ownerGUID), player->look);
                player->ForceState();
                Framework::Logging::GetLogger("AvatarMP")->info("{} changed their look ({}, {} items)", player->nickname, player->look.isMale ? "male" : "female", player->look.itemCount);
            });
        }
    }

    void PlayerModule::OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &info, Framework::Networking::Replication::World &world) {
        // The connection's avatar: the Framework finishes the connection once it has a viewer.
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        auto player = world.Create<Shared::Entities::PlayerEntity>();
        if (!player) {
            Framework::Logging::GetLogger("AvatarMP")->error("Could not create the avatar of {}", info.nickname);
            return;
        }
        player->ownerGUID   = info.guid;
        player->nickname    = info.nickname;
        player->playerIndex = info.playerIndex;
        // Its reach as the connection's viewer and its own range as an entity others see.
        player->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
        // Their look from last time: kept for their account (players.db), else by nickname this run.
        {
            std::lock_guard lock(_looksMutex);
            if (const auto it = _looks.find(info.nickname); it != _looks.end()) {
                player->look = it->second;
            }
        }
        if (!info.accountId.empty()) {
            {
                std::lock_guard lock(_accountsMutex);
                _accounts[info.guid] = info.accountId;
            }
            auto stored = _store.Load(info.accountId);
            const bool known = stored.has_value();
            if (!stored) {
                stored.emplace();
                stored->accountId = info.accountId;
            }
            if (known && stored->look.known) {
                player->look = stored->look;
            }
            stored->nickname = info.nickname;
            if (stored->discordId.empty() && !info.discordId.empty()) {
                // Reported by the client, not verified: kept apart from a linked one (OAuth) later.
            }
            _store.Save(*stored);
            // Their identity as kept, for the creator to start from.
            if (stored->age > 0) {
                if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
                    Shared::RPC::SetIdentity identity;
                    identity.firstName = stored->firstName;
                    identity.lastName  = stored->lastName;
                    identity.age       = static_cast<uint8_t>(stored->age);
                    identity.clan      = stored->clan;
                    net->SendRPC(identity, MafiaNet::ToGuid(info.guid));
                }
            }
            // No look kept for this account: its first time here, the client opens the creator.
            if ((!(known && stored->look.known) && stored->humanLook.empty()) || stored->age == 0) {
                if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
                    Shared::RPC::OpenCreator open;
                    net->SendRPC(open, MafiaNet::ToGuid(info.guid));
                }
            }
            Framework::Logging::GetLogger("AvatarMP")->info("{}: account {} ({}{})", info.nickname, info.accountId, known ? "returning" : "new",
                known && stored->look.known ? ", look restored" : "");
        }
        replication->SetViewer(info.guid, player);
        Framework::Logging::GetLogger("AvatarMP")->info("{} joined", info.nickname);
    }

    void PlayerModule::OnPlayerDisconnect(MafiaNet::PeerGuid guid, Framework::Networking::Replication::World &) {
        {
            std::lock_guard lock(_accountsMutex);
            _accounts.erase(guid);
        }
        Framework::Logging::GetLogger("AvatarMP")->info("Player disconnected");
    }

    void PlayerModule::LogPositions() {
        const double now  = Seconds();
        auto *replication = Replication(_server);
        if (!replication || now - _lastPositionsLog < 5.0) {
            return;
        }
        _lastPositionsLog = now;
        // Real players' positions kept for their account every 30 s (players.db).
        const bool save = now - _lastPositionsSave >= 30.0;
        if (save) {
            _lastPositionsSave = now;
            replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
                if (player->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
                    return;
                }
                const glm::quat &q  = player->rotation;
                const float heading = std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.x * q.x + q.y * q.y));
                const float at[3] {player->position.x, player->position.y, player->position.z};
                _store.SavePosition(AccountOf(player->ownerGUID), at, heading);
            });
        }
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player.Id() != _bot.Id()) {
                Framework::Logging::GetLogger("AvatarMP")->debug("{} at {:.2f} {:.2f} {:.2f}", player->nickname, player->position.x, player->position.y, player->position.z);
            }
        });
    }

    void PlayerModule::UpdateInfo() {
        const double now  = Seconds();
        auto *replication = Replication(_server);
        if (!replication || now - _lastInfo < 2.0) {
            return;
        }
        _lastInfo = now;
        std::vector<std::string> names;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID) { // not the bots, not replays
                names.push_back(player->nickname);
            }
        });
        std::lock_guard lock(_infoMutex);
        _infoPlayers = std::move(names);
    }

    std::vector<std::string> PlayerModule::PlayersOnline() const {
        std::lock_guard lock(_infoMutex);
        return _infoPlayers;
    }
} // namespace AvatarMP::Features::Player
