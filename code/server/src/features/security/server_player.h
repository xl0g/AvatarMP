#pragma once

#include "shared/features/player/player_entity.h"

#include <atomic>
#include <cstdint>

namespace AvatarMP::Features::Security {
    class SecurityModule;

    // The server's PlayerEntity (registered under the same type name, as the client registers its own
    // leaf): what a player's client reports is checked before the server keeps it and relays it.
    //   - Always: replicated fields sanitized (weapon part count, mount kind, finite floats, the form's
    //     name terminated, the human look's part names: PlayerHumanLook::Sanitize), a
    //     non-finite pose replaced by the last good one, positions clamped to the world bounds.
    //   - server.json "movement_check" (off | log | enforce, default log): speed per movement kind (on
    //     foot, riding a direhorse, flying an ikran) with slack, a teleport let through only after
    //     the server moved the player (SecurityModule::GrantTeleport) or a respawn. enforce puts the
    //     player back on their last good pose (ForceState).
    //   - server.json "health_check" (off | log | enforce, default log): health may rise by
    //     "health_regen" a second, or at once after a server heal or a respawn. enforce keeps the
    //     server's copy (what the others and the damage checks see) to that.
    //
    // Threads: OnDeserialized runs on the packet thread with the entity's lock held (the Framework's);
    // the members below are its own.
    class ServerPlayer final : public Shared::Entities::PlayerEntity {
      public:
        // Set by the Server for its lifetime.
        static inline std::atomic<SecurityModule *> security {nullptr};

        static constexpr float kWorldHalfSize = 30000.0f; // |x|, |z| (metres)
        static constexpr float kWorldMinY     = -2000.0f;
        static constexpr float kWorldMaxY     = 10000.0f;

        void OnDeserialized(bool transformUpdated) override;

        // Alive as the server has it (a health reported and above zero).
        static bool Alive(const PlayerEntity &player) {
            return player.maxHealth > 0.0f && player.health > 0.0f;
        }

      private:
        void SanitizeState();
        void CheckHealth(SecurityModule &guard, double now);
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

        float _trackedHealth = -1.0f;
        double _healthAt     = 0.0;
        double _diedAt       = -1.0;

        double _reportedAt   = -100.0;
        uint32_t _suppressed = 0;
    };
} // namespace AvatarMP::Features::Security
