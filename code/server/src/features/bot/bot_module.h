#pragma once

#include "core/module_support.h"

#include "shared/features/player/player_entity.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Bot {
    // Test stand-in for a second player, so remote players can be tried with one game running:
    // a server-owned avatar that replays the first player's own movement. None until asked
    // for: /bot follow replays it 3 s late; /bot record ... /bot stop records a path, which
    // /bot play then replays there and back again, the same every time; /bot off removes it.
    //
    // Threads: everything runs on the tick thread except Id(), which the packet thread reads (the
    // damage handler, to keep shots at the bot off any game).
    class BotModule final {
      public:
        BotModule(Server &server, Say say);

        BotModule(const BotModule &)            = delete;
        BotModule &operator=(const BotModule &) = delete;

        void Update();

        // Any thread: the bot's entity, 0 while there is none.
        uint64_t Id() const {
            return _botId.load();
        }
        // The player the bot copies (the first real player in the world).
        uint64_t AnchorId() const {
            return _anchorId;
        }
        // Packet thread: whether an animation message is of use to the bot (its anchor's, parts 0 and 1, while a
        // bot runs or records); the others are not copied to the tick thread.
        bool WantsAnimation(uint64_t senderId, uint8_t part) const {
            return part <= 1 && _animationWanted.load(std::memory_order_relaxed) && senderId == _anchorShared.load(std::memory_order_relaxed);
        }

        // "bot ..." (chat /bot and the test endpoint).
        void HandleCommand(const std::vector<std::string> &args);
        // Test "items <32 hex> ...": the bot wears these items (its look, else the player's);
        // "items" alone back to the player's.
        void SetItems(const std::vector<std::string> &args);

        // What the packet thread relayed of a player, handed over to the tick thread: the bot keeps
        // what its anchor did. `at` is when it arrived.
        void OnAnimationState(uint64_t senderId, uint8_t part, const std::string &data);
        void OnShots(uint64_t senderId, double at, const std::string &entries);
        void OnArrows(uint64_t senderId, double at, const std::string &entries);
        // A player hit the bot (PvP test): it keeps a health of its own.
        void OnDamage(uint64_t targetId, float amount);
        // /heal or /revive on the bot: it has no game, its health is kept here.
        void RestoreHealth(float maxHealth);

      private:
        enum class BotMode {
            Follow,
            Play,
            Stand, // /bot stand: stays where the player stood, still
            Off,
        };
        static constexpr double kBotDelaySeconds     = 3.0;
        static constexpr double kMaxRecordingSeconds = 120.0;
        struct TrailPose {
            double time;
            glm::vec3 position;
            glm::vec3 velocity;
            glm::quat rotation;
            uint8_t crouched;
            uint8_t airType;
            uint8_t traversal;
            uint8_t charged;
            uint16_t jumps;
            // The player's animation variables at that time (an AnimationState, all of them).
            std::shared_ptr<const std::string> animation;
            // Their mount then: state, and its animation variables.
            Shared::Entities::PlayerMount mount;
            std::shared_ptr<const std::string> mountAnimation;
            // The player's movement sample then, and when it was taken (server clock, ms).
            Shared::Entities::MovementSample movement {};
            uint64_t movementTakenAt = 0;
        };

        Server &_server;
        Say _say;

        // Written on the tick thread; read by the damage handler on the packet thread.
        std::atomic<uint64_t> _botId {0};
        std::atomic<uint64_t> _anchorShared {0};
        std::atomic<bool> _animationWanted {false};
        BotMode _botMode = BotMode::Off;
        // The animation variables of the player the bot copies (part 0: their character, 1: their
        // mount), as rebuilt from their messages.
        std::map<uint16_t, std::string> _anchorAnimation[2];
        int32_t _anchorStance = 0;
        uint64_t _anchorId    = 0;
        std::shared_ptr<const std::string> _anchorAnimationAll[2];
        const std::string *_botAnimationSent[2] {};
        // /bot look: -1 the anchor's look, else this gender (1 male) and face.
        int _botLook = -1;
        // /bot twin: a second bot beside the first, mirroring it (two characters changing at once).
        bool _botTwin    = false;
        uint64_t _twinId = 0;
        // /bot form: the bot shows the player's form and Human.play clothes (PlayerForm, PlayerHumanLook).
        bool _botForm = false;
        std::vector<std::array<uint8_t, 16>> _botItems;
        bool _botItemsOn = false;
        // The followed player's shots, replayed by the bot 3 s later.
        std::deque<std::pair<double, std::string>> _botShots;
        std::deque<std::pair<double, std::string>> _botArrows;
        float _botHealth  = -1.0f;
        double _botDiedAt = 0.0;
        float _botFace[18] {};
        std::deque<TrailPose> _botTrail;
        bool _standRequested = false;
        TrailPose _standPose {};
        std::vector<TrailPose> _recording; // times from 0
        bool _recordingNow         = false;
        double _recordingStartedAt = 0.0;
        double _playStartedAt      = 0.0;
    };
} // namespace AvatarMP::Features::Bot
