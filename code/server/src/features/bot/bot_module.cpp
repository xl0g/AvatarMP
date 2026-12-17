#include "bot_module.h"

#include "core/server.h"
#include "features/player/player_snapshot.h"
#include "features/player/presentation_relay.h"

#include "shared/rpc/animation_state.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/shots.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <optional>

namespace AvatarMP::Features::Bot {
    using Player::PlayerSnapshot;
    using Player::Snapshot;

    BotModule::BotModule(Server &server, Say say): _server(server), _say(std::move(say)) {}

    void BotModule::Update() {
        _animationWanted.store(_botMode != BotMode::Off || _recordingNow, std::memory_order_relaxed);
        auto *replication = Replication(_server);
        if (!replication) {
            return;
        }
        auto &world = replication->GetWorld();
        // The first real player that has sent a position.
        std::optional<PlayerSnapshot> anchor;
        world.ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player.Id() != _botId.load() && player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID && player->position != glm::vec3(0.0f)) {
                anchor = Snapshot(*player);
                return Framework::Networking::Replication::Walk::Stop;
            }
            return Framework::Networking::Replication::Walk::Continue;
        });
        const auto remove = [&]() {
            if (const uint64_t botId = _botId.exchange(0); botId && world.Destroy(botId)) {
                Framework::Logging::GetLogger("AvatarMP")->info("Bot removed");
            }
            _botTrail.clear();
            if (_twinId) {
                world.Destroy(_twinId);
            }
            _twinId = 0;
        };
        if (!anchor) {
            remove();
            return;
        }

        const double now = Seconds();
        if (_anchorId != anchor->id) {
            _anchorId = anchor->id;
            _anchorShared.store(_anchorId, std::memory_order_relaxed);
            for (int part = 0; part < 2; ++part) {
                _anchorAnimation[part].clear();
                _anchorAnimationAll[part].reset();
            }
        }
        const TrailPose current {now, anchor->position, anchor->velocity, anchor->rotation, anchor->crouched, anchor->airType, anchor->traversal, anchor->charged, anchor->jumps, _anchorAnimationAll[0], anchor->mount,
            _anchorAnimationAll[1], anchor->movement, anchor->movementTakenAt};
        const auto changed = [&](const TrailPose &last) {
            return last.movement.seq != current.movement.seq || last.movement.kind != current.movement.kind || last.position != current.position || last.rotation != current.rotation || last.crouched != current.crouched || last.airType != current.airType || last.traversal != current.traversal
                || last.jumps != current.jumps || last.animation != current.animation || !(last.mount == current.mount) || last.mountAnimation != current.mountAnimation;
        };
        if (_standRequested) {
            _standRequested = false;
            _standPose      = current;
            _standPose.mount    = {};
            _standPose.velocity = glm::vec3(0.0f);
            _standPose.mountAnimation.reset();
            _standPose.movement = {}; // placed on its pose: no movement block
        }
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
                _say(fmt::format("Recording stopped at {:.0f} s ({} poses). /bot play to replay it.", kMaxRecordingSeconds, _recording.size()));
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
            pose          = _recording[i];
            pose.movement = {}; // played there and back: the pose alone, a block would walk it the wrong way
            if (back) {
                // Walking the path backwards: facing and velocity turn round.
                pose.rotation = glm::angleAxis(3.14159265f, glm::vec3(0.0f, 1.0f, 0.0f)) * pose.rotation;
                pose.velocity = -pose.velocity;
            }
        }
        else if (_botMode == BotMode::Stand) {
            pose = _standPose;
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
            // The player's movement sample as it was taken, kBotDelaySeconds later: the bot's samples
            // keep the player's own timing (docs/design/sync.md), so the observer measures its own
            // pipeline on it (sync stats).
            if (pose.movement.kind && pose.movementTakenAt) {
                pose.movementTakenAt += static_cast<uint64_t>(kBotDelaySeconds * 1000.0);
            }
            else {
                pose.movement = {};
            }
        }

        // The bot as it is to be this tick.
        PlayerSnapshot shown;
        shown.position  = pose.position;
        shown.velocity  = pose.velocity;
        shown.rotation  = pose.rotation;
        shown.crouched  = pose.crouched;
        shown.airType   = pose.airType;
        shown.traversal = pose.traversal;
        shown.charged   = pose.charged;
        shown.jumps     = pose.jumps;
        shown.look      = anchor->look;
        shown.weapon    = anchor->weapon;
        shown.mount     = pose.mount;
        shown.maxHealth = anchor->maxHealth;
        if (_botItemsOn) {
            shown.look.known     = 1;
            shown.look.itemCount = 0;
            for (const auto &item : _botItems) {
                if (shown.look.itemCount < Shared::Entities::PlayerLook::kMaxItems) {
                    std::memcpy(shown.look.items[shown.look.itemCount++], item.data(), 16);
                }
            }
        }
        if (_botLook >= 0 && _botLook <= 1) {
            shown.look.known  = 1;
            shown.look.isMale = static_cast<uint8_t>(_botLook);
            std::copy(std::begin(_botFace), std::end(_botFace), std::begin(shown.look.facial));
        }
        {
            Framework::Networking::Replication::Ref<Shared::Entities::PlayerEntity> bot;
            if (const uint64_t botId = _botId.load()) {
                bot = world.Write<Shared::Entities::PlayerEntity>(botId);
            }
            if (!bot) {
                bot = world.Create<Shared::Entities::PlayerEntity>();
                if (!bot) {
                    return;
                }
                bot->nickname        = "Bot";
                bot->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
                _botId        = bot.Id();
                // A new bot starts with full health.
                _botHealth = -1.0f;
                _botDiedAt = 0.0;
                Framework::Logging::GetLogger("AvatarMP")->info("Bot created near {}", anchor->nickname);
            }
            // Its own health (PvP test): the player's maximum at first, down when shot, back 5 s after.
            if (_botHealth < 0.0f && anchor->health > 0.0f) {
                _botHealth = anchor->health;
            }
            if (_botHealth <= 0.0f && _botDiedAt > 0.0 && now - _botDiedAt > 5.0) {
                _botHealth = anchor->health > 0.0f ? anchor->health : 100.0f;
                _botDiedAt = 0.0;
            }
            shown.health   = _botHealth;
            bot->position  = shown.position;
            bot->velocity  = shown.velocity;
            bot->rotation  = shown.rotation;
            bot->crouched  = shown.crouched;
            bot->airType   = shown.airType;
            bot->traversal = shown.traversal;
            bot->charged   = shown.charged;
            bot->jumps     = shown.jumps;
            bot->look      = shown.look;
            bot->health    = shown.health;
            bot->maxHealth = shown.maxHealth;
            bot->weapon    = shown.weapon;
            bot->mount     = shown.mount;
            bot->movement        = pose.movement;
            bot->movementTakenAt = pose.movementTakenAt;
            // /bot form: the player's form and Human.play clothes too (one game sees its own human's look on another player).
            const Shared::Entities::PlayerForm form          = _botForm ? anchor->form : Shared::Entities::PlayerForm {};
            const Shared::Entities::PlayerHumanLook humanLook = _botForm ? anchor->humanLook : Shared::Entities::PlayerHumanLook {};
            if (!(bot->form == form)) {
                bot->form = form;
            }
            if (!(bot->humanLook == humanLook)) {
                bot->humanLook = humanLook;
            }
            // Its emotes too (one game sees an emote on another player's character).
            if (!(bot->emote == anchor->emote)) {
                bot->emote = anchor->emote;
            }
        }
        // Its twin (test): the same character 1.5 m to its side, changing with it.
        if (!_botTwin) {
            if (_twinId) {
                world.Destroy(_twinId);
            }
            _twinId = 0;
        }
        else {
            Framework::Networking::Replication::Ref<Shared::Entities::PlayerEntity> twin;
            if (_twinId) {
                twin = world.Write<Shared::Entities::PlayerEntity>(_twinId);
            }
            if (!twin) {
                twin = world.Create<Shared::Entities::PlayerEntity>();
                if (twin) {
                    twin->nickname        = "Bot 2";
                    twin->streaming.range = Shared::Entities::PlayerEntity::kStreamRange;
                    _twinId        = twin.Id();
                }
            }
            if (twin) {
                twin->position  = shown.position + shown.rotation * glm::vec3(1.5f, 0.0f, 0.0f);
                twin->velocity  = shown.velocity;
                twin->rotation  = shown.rotation;
                twin->crouched  = shown.crouched;
                twin->airType   = shown.airType;
                twin->traversal = shown.traversal;
                twin->charged   = shown.charged;
                twin->jumps     = shown.jumps;
                twin->look      = shown.look;
                twin->health    = shown.health;
                twin->maxHealth = shown.maxHealth;
            }
        }
        // The shots the player fired then.
        if (_botMode == BotMode::Follow) {
            const double shotsAt = now - kBotDelaySeconds;
            auto *net            = _server.GetNetworkingEngine()->GetNetworkServer();
            while (!_botShots.empty() && _botShots.front().first <= shotsAt) {
                if (net) {
                    Shared::RPC::Shots message;
                    message.playerId = _botId;
                    message.entries  = _botShots.front().second;
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
                }
                _botShots.pop_front();
            }
            while (!_botArrows.empty() && _botArrows.front().first <= shotsAt) {
                if (net) {
                    Shared::RPC::Arrows message;
                    message.playerId = _botId;
                    message.entries  = _botArrows.front().second;
                    net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
                }
                _botArrows.pop_front();
            }
        }
        // Its animation as the player's was then, to everyone (the player sees their own copy).
        const std::shared_ptr<const std::string> *animations[2] {&pose.animation, &pose.mountAnimation};
        for (uint8_t part = 0; part < 2; ++part) {
            const auto &animation = *animations[part];
            if (animation && animation.get() != _botAnimationSent[part]) {
                _botAnimationSent[part] = animation.get();
                Shared::RPC::AnimationState message;
                message.playerId = _botId;
                message.part     = part;
                message.data     = *animation;
                _server.GetPresentationRelay().Relay(message);
            }
        }
    }

    void BotModule::OnAnimationState(uint64_t senderId, uint8_t part, const std::string &data) {
        if (senderId != _anchorId || data.size() < 6 || part > 1) {
            return;
        }
        // stance, count, then {index, size, bytes} records (shared/rpc/animation_state.h).
        const auto *p   = reinterpret_cast<const uint8_t *>(data.data());
        const auto *end = p + data.size();
        int32_t stance = 0;
        std::memcpy(&stance, p, 4);
        if (part == 0) {
            _anchorStance = stance;
        }
        auto &records_ = _anchorAnimation[part];
        uint16_t count = 0;
        std::memcpy(&count, p + 4, 2);
        p += 6;
        for (uint16_t i = 0; i < count && p + 4 <= end; ++i) {
            uint16_t index = 0, size = 0;
            std::memcpy(&index, p, 2);
            std::memcpy(&size, p + 2, 2);
            p += 4;
            if (p + size > end) {
                break;
            }
            records_[index].assign(reinterpret_cast<const char *>(p), size);
            p += size;
        }
        auto all = std::make_shared<std::string>();
        all->append(reinterpret_cast<const char *>(&stance), 4);
        const auto records = static_cast<uint16_t>(records_.size());
        all->append(reinterpret_cast<const char *>(&records), 2);
        for (const auto &[index, bytes] : records_) {
            const auto size = static_cast<uint16_t>(bytes.size());
            all->append(reinterpret_cast<const char *>(&index), 2);
            all->append(reinterpret_cast<const char *>(&size), 2);
            all->append(bytes);
        }
        _anchorAnimationAll[part] = std::move(all);
    }

    void BotModule::HandleCommand(const std::vector<std::string> &args) {
        const std::string what = args.empty() ? "" : args[0];
        if (what == "record") {
            _recording.clear();
            _recordingNow       = true;
            _recordingStartedAt = Seconds();
            _say("Recording your path: walk, run, stop, turn... then /bot stop.");
        }
        else if (what == "stop") {
            _recordingNow = false;
            _say(fmt::format("Recorded {:.1f} s ({} poses). /bot play to replay it.", _recording.empty() ? 0.0 : _recording.back().time, _recording.size()));
        }
        else if (what == "play") {
            if (_recording.size() < 2) {
                _say("Nothing recorded yet: /bot record first.");
                return;
            }
            _recordingNow  = false;
            _botMode       = BotMode::Play;
            _playStartedAt = Seconds();
            _say("The bot replays the recorded path, there and back again.");
        }
        else if (what == "follow") {
            _botMode = BotMode::Follow;
            _botTrail.clear();
            _botHealth = -1.0f;
            _botDiedAt = 0.0;
            _say("The bot follows your path 3 s late.");
        }
        else if (what == "stand") {
            _botMode        = BotMode::Stand;
            _standRequested = true;
            _botHealth      = -1.0f;
            _botDiedAt      = 0.0;
            _say("The bot stands still where you are now (step away to see it).");
        }
        else if (what == "twin") {
            _botTwin = !(args.size() > 1 && args[1] == "off");
            _say(_botTwin ? "A second bot stands beside the first and changes with it." : "Second bot removed.");
        }
        else if (what == "form") {
            _botForm = !(args.size() > 1 && args[1] == "off");
            _say(_botForm ? "The bot plays your form and your human's clothes as you do." : "The bot is a Na'vi again.");
        }
        else if (what == "off") {
            _botMode = BotMode::Off;
            _botTwin = false;
            _botForm = false;
            _say("Bot removed.");
        }
        else if (what == "look") {
            // Test: the bot looks like you, or the other gender with a random face.
            const std::string how = args.size() > 1 ? args[1] : "";
            _botLook              = how == "male" ? 1 : (how == "female" ? 0 : -1);
            for (auto &value : _botFace) {
                value = static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX);
            }
            _say(_botLook < 0 ? "The bot looks like you." : fmt::format("The bot is {} with a random face.", how));
        }
        else {
            _say("/bot follow | stand | record | stop | play | off | look [male|female] | form [off]   -   /rec list | play | stop | split   -   also /tp <name>, /heal [name], /revive <name>, /time <hour>|off");
        }
    }

    void BotModule::SetItems(const std::vector<std::string> &args) {
        _botItems.clear();
        for (const auto &hex : args) {
            if (hex.size() != 32) {
                continue;
            }
            std::array<uint8_t, 16> guid {};
            // As item_catalog.txt prints them: the GUID's first qword, then its second.
            const uint64_t high = std::stoull(hex.substr(0, 16), nullptr, 16), low = std::stoull(hex.substr(16), nullptr, 16);
            std::memcpy(guid.data(), &high, 8);
            std::memcpy(guid.data() + 8, &low, 8);
            _botItems.push_back(guid);
        }
        _botItemsOn = !_botItems.empty();
    }

    void BotModule::OnShots(uint64_t senderId, double at, const std::string &entries) {
        if (senderId == _anchorId && _botMode == BotMode::Follow) {
            _botShots.emplace_back(at, entries);
        }
    }

    void BotModule::OnArrows(uint64_t senderId, double at, const std::string &entries) {
        if (senderId == _anchorId && _botMode == BotMode::Follow) {
            _botArrows.emplace_back(at, entries);
        }
    }

    void BotModule::OnDamage(uint64_t targetId, float amount) {
        if (targetId != _botId.load() || _botHealth <= 0.0f) {
            return;
        }
        _botHealth = std::max(0.0f, _botHealth - amount);
        if (_botHealth <= 0.0f) {
            _botDiedAt = Seconds();
            _say("The bot is down (back in 5 s).");
        }
    }

    void BotModule::RestoreHealth(float maxHealth) {
        _botHealth = maxHealth > 0.0f ? maxHealth : 100.0f;
        _botDiedAt = 0.0;
    }
} // namespace AvatarMP::Features::Bot
