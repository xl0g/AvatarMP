#pragma once

#include "health_authority.h"
#include "movement_policy.h"
#include "security_module.h"

#include "shared/features/player/player_entity.h"

#include <atomic>
#include <cstdint>

namespace AvatarMP::Features::Recording {
    class RecordingService;
}

namespace AvatarMP::Features::Security {
    // The server's PlayerEntity (registered under the same type name, as the client registers its own
    // leaf): what a player's client reports is checked before the server keeps it and relays it.
    //   - Always: replicated fields sanitized (weapon part count, mount kind, finite floats, the form's
    //     name terminated, the human look's part names: PlayerHumanLook::Sanitize), a
    //     non-finite pose replaced by the last good one, positions clamped to the world bounds.
    //   - server.json "movement_check" (off | log | enforce, default log): speed per movement kind (on
    //     foot, riding a direhorse, flying an ikran) with slack, a teleport let through only after
    //     the server moved the player (SecurityModule::GrantTeleport) or a respawn. enforce puts the
    //     player back on their last good pose (ForceState).
    //   - server.json "health_check" (off | log | enforce, default log): the server's own health of
    //     the player (HealthAuthority, docs/design/health.md). The owner's `health` field is its
    //     game's report, read apart (SerializeFields); what the server keeps in `health`, and so
    //     what everyone else, the damage checks and the scripts see, is the server's value under
    //     enforce and the report otherwise. enforce also puts the player's game back to the
    //     server's value (Damage RPC) and decides deaths; log warns where enforce would act.
    //
    // Threads: OnDeserialized runs on the packet thread with the entity's lock held (the Framework's);
    // the members below are its own.
    class ServerPlayer final : public Shared::Entities::PlayerEntity {
      public:
        // Set by the Server for its lifetime.
        static inline std::atomic<SecurityModule *> security {nullptr};
        // Set by the Server for its lifetime: where each new movement sample is recorded.
        static inline std::atomic<Recording::RecordingService *> recording {nullptr};

        static constexpr float kWorldHalfSize = Movement::kWorldHalfSize; // |x|, |z| (metres)
        static constexpr float kWorldMinY     = Movement::kWorldMinY;
        static constexpr float kWorldMaxY     = Movement::kWorldMaxY;

        void SerializeFields(Framework::Networking::Replication::FieldSerializer &fields) override;
        void OnDeserialized(bool transformUpdated) override;

        // The server's changes to the player's health, with the entity written (World::Write), any
        // thread. Players with a game only (not the bot, not replays).
        // Damage the server decided (a PvP hit it validated, a script): what to tell the player's
        // game (0: nothing). enforce: the server's value drops now, kKill once it reaches zero, 0
        // when they are dead already; log and off: `amount` as is (log keeps the server's value
        // beside it).
        float TakeDamage(float amount, bool *died = nullptr);
        // A server heal, revive or setHealth above the health now; negative: to their maximum.
        void HealByServer(float value);
        // Damage told to their game that the server's value has already (setHealth's second half).
        void ExpectDamage();
        static constexpr float kKill = HealthAuthority::kKill;

        // Alive as the server has it (a health reported and above zero).
        static bool Alive(const PlayerEntity &player) {
            return player.maxHealth > 0.0f && player.health > 0.0f;
        }

      private:
        void SanitizeState();
        void CheckHealth(SecurityModule &guard, double now);
        void PublishHealth(CheckMode mode);
        float Tolerance() const;
        void CheckMovement(SecurityModule &guard, double now);
        void Restore(SecurityModule &guard, double now, bool force);
        void Report(const char *what, double now, float measured, float allowed, bool putBack);

        bool _poseKnown = false;
        glm::vec3 _goodPosition {0.0f};
        glm::quat _goodRotation = glm::identity<glm::quat>();
        // The speed window: where the player was at its start.
        glm::vec3 _anchorPosition {0.0f};
        double _anchorAt = 0.0;
        int _kind            = 0; // 0 on foot, 1 riding, 2 flying
        int _previousKind    = 0;
        double _kindChangeAt = 0.0;
        double _forcedAt     = -1.0;

        HealthAuthority _health;
        bool _reportArrived = false; // a health report came in the last owner update
        float _report       = -1.0f;

        double _reportedAt   = -100.0;
        uint32_t _suppressed = 0;
    };
} // namespace AvatarMP::Features::Security
