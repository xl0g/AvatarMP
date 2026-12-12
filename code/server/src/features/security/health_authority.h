#pragma once

namespace AvatarMP::Features::Security {
    // server.json health_regen, health_burst, health_max.
    struct HealthRules {
        float regen  = 15.0f;   // health a second a player may regain on their own
        float burst  = 50.0f;   // most of that credit kept (a healing item at once)
        float maxCap = 5000.0f; // no health or maximum above it
    };

    // A player's health as the server has it (docs/design/health.md). Pure state, no Framework: the
    // owner (ServerPlayer) feeds it the reports of the player's game and the server's own changes,
    // under the entity's lock.
    //   - The game's reports lower it at once (environment, NPCs, falls: the client may under-report
    //     those, never over-report them: a report above the server's value is not taken).
    //   - A rise is taken up to a credit that refills at `regen` a second, up to `burst`; at once
    //     after a server heal (up to its target) or a respawn.
    //   - Server damage (PvP hits the server validated, scripts) is taken off here first; at zero the
    //     player is dead whatever their game says.
    //   - Dead, a rise counts as a respawn only once the game itself reported the death and
    //     kRespawnAfter has passed; a server heal revives at once.
    //   - Correction: a game reporting more than the server's value (beyond the tolerance, once the
    //     damage sent to it had kGrace to arrive) is told the difference as damage; a game reporting
    //     life while the server has it dead is told to die.
    class HealthAuthority {
      public:
        static constexpr float kKill         = 1.0e6f; // damage that kills whatever the health
        static constexpr double kGrace       = 1.5;    // seconds sent damage has to show in a report
        static constexpr double kHealGrace   = 5.0;    // seconds a server heal has to show
        static constexpr double kRespawnAfter = 2.0;

        struct Verdict {
            bool died      = false; // the report took it to zero
            bool revived   = false; // back to life by a server heal
            bool respawned = false; // back to life on its own after a reported death
            float refused  = 0.0f;  // the part of a rise not taken
        };

        // A report of the player's game (negative: not known yet), with the maximum it reports.
        Verdict Report(float reported, float max, double now, const HealthRules &rules);
        // Server damage: what to tell the player's game (0: nothing, they are dead or unknown here;
        // kKill when it killed them).
        float Damage(float amount, double now, bool *died = nullptr);
        // Server heal, revive or set (<= 0 kills: then use Damage(kKill)).
        void Set(float value, double now);
        // Damage told to the player's game that is already counted here (setHealth's second half).
        void Expect(double now);
        // What to tell the player's game now to bring it to the server's value (0: nothing).
        float Correction(double now, float tolerance);

        bool Known() const {
            return _value >= 0.0f;
        }
        bool Dead() const {
            return _value == 0.0f;
        }
        float Value() const {
            return _value;
        }
        float Reported() const {
            return _reported;
        }
        float Max() const {
            return _max;
        }
        // Dead as the player's own game reported it.
        bool DeathReported() const {
            return Dead() && _deathSeenAt >= 0.0;
        }

      private:
        void Die(double now, bool reported);

        float _value      = -1.0f;
        float _reported   = -1.0f;
        float _max        = 0.0f;
        float _credit     = 0.0f;
        double _creditAt  = 0.0;
        float _healTarget = -1.0f;
        double _healUntil = -1.0;
        double _owedUntil = -1.0;
        double _correctedAt = -100.0;
        double _deathSeenAt = -1.0;
    };
} // namespace AvatarMP::Features::Security
