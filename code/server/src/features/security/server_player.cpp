#include "server_player.h"

#include "core/module_support.h"
#include "features/security/security_module.h"

#include <logging/logger.h>
#include <networking/replication/replication_manager.h>
#include <networking/replication/world.h>

#include <algorithm>
#include <cmath>

namespace AvatarMP::Features::Security {
    namespace {
        // Metres a second, per movement kind: horizontal, up, down. Generous: a false positive
        // costs more than a miss (players dive off ikrans, fall off floating mountains). Measured
        // in the logs of 2026-11/12: on foot and riding stay under ~45 m/s over 5 s, ikrans ~90.
        struct Caps {
            float horizontal;
            float up;
            float down;
        };
        constexpr Caps kCaps[] = {
            {50.0f, 40.0f, 150.0f},   // on foot (falling included)
            {80.0f, 40.0f, 150.0f},   // riding a direhorse
            {200.0f, 200.0f, 250.0f}, // flying an ikran
        };
        // After a change of kind (dismounting mid-flight), the faster kind's caps hold this long.
        constexpr double kKindGrace = 5.0;
        // The window a speed is measured over, and its slack: half a second of the cap (a pose that
        // arrived late is the window's start) plus a fixed margin.
        constexpr double kWindow     = 1.0;
        constexpr float kSlackMetres = 20.0f;
        constexpr float kMaxVelocity = 400.0f;
        // Dead at least this long before a health rise counts as a respawn.
        constexpr double kRespawnAfter = 2.0;
        constexpr double kReportEvery  = 5.0;

        bool Finite(const glm::vec3 &v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool Finite(const glm::quat &q) {
            return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
        }

        template <size_t N>
        bool AllFinite(const float (&values)[N]) {
            return std::all_of(std::begin(values), std::end(values), [](float v) {
                return std::isfinite(v);
            });
        }
    } // namespace

    void ServerPlayer::OnDeserialized(bool transformUpdated) {
        SanitizeState();
        SecurityModule *guard = security.load(std::memory_order_acquire);
        if (!guard) {
            return;
        }
        const double now = Seconds();
        CheckHealth(*guard, now);
        if (transformUpdated) {
            CheckMovement(*guard, now);
        }
    }

    // What other clients pass to their game as is (security audit C2, M5).
    void ServerPlayer::SanitizeState() {
        weapon.partCount = static_cast<uint8_t>(std::min<size_t>(weapon.partCount, Shared::Entities::PlayerWeapon::kMaxParts));
        weapon.present   = weapon.present ? 1 : 0;
        weapon.inHand    = weapon.inHand ? 1 : 0;
        mount.mounted    = mount.mounted ? 1 : 0;
        if (mount.type > 1) { // 0 ikran, 1 direhorse
            mount.type    = 0;
            mount.mounted = 0;
        }
        if (!AllFinite(mount.position) || !AllFinite(mount.euler)) {
            std::fill(std::begin(mount.position), std::end(mount.position), 0.0f);
            std::fill(std::begin(mount.euler), std::end(mount.euler), 0.0f);
            mount.mounted = 0;
        }
        if (!AllFinite(mount.riding) || std::any_of(std::begin(mount.riding), std::end(mount.riding), [](float v) { return std::abs(v) > 1.0e6f; })) {
            std::fill(std::begin(mount.riding), std::end(mount.riding), 0.0f);
            mount.ridingKnown = 0;
        }
        crouched = crouched ? 1 : 0;
        charged  = charged ? 1 : 0;
        form.config[Shared::Entities::PlayerForm::kMaxConfig] = '\0';
        // Known kinds of gear names only, terminated, at most 8 (receivers check their catalog too).
        humanLook.Sanitize();
        if (!std::isfinite(maxHealth) || maxHealth < 0.0f) {
            maxHealth = 0.0f;
        }
        maxHealth = std::min(maxHealth, 1.0e6f);
        if (!std::isfinite(health)) {
            health = _trackedHealth;
        }
        health = std::clamp(health, -1.0f, 1.0e6f);
    }

    void ServerPlayer::CheckHealth(SecurityModule &guard, double now) {
        if (health == _trackedHealth) {
            return;
        }
        const CheckMode mode = guard.HealthMode();
        if (mode != CheckMode::Off && _trackedHealth >= 0.0f && health > _trackedHealth) {
            const uint64_t id = GetNetworkID();
            if (guard.HealGranted(id)) {
                // /heal, /revive
            }
            else if (_trackedHealth <= 0.0f && _diedAt >= 0.0 && now - _diedAt >= kRespawnAfter) {
                guard.GrantTeleport(id, 10.0); // the game puts them at a respawn point
            }
            else {
                const float allowed = _trackedHealth + guard.HealthRegen() * static_cast<float>(now - _healthAt);
                if (health > allowed + 0.5f) {
                    Report("health rise", now, health - _trackedHealth, allowed - _trackedHealth, mode == CheckMode::Enforce);
                    if (mode == CheckMode::Enforce) {
                        health = std::max(_trackedHealth, allowed);
                    }
                }
            }
        }
        if (health <= 0.0f && _trackedHealth != 0.0f && health >= 0.0f) {
            _diedAt = now;
        }
        if (health > 0.0f) {
            _diedAt = -1.0;
        }
        _trackedHealth = health;
        _healthAt      = now;
    }

    void ServerPlayer::CheckMovement(SecurityModule &guard, double now) {
        const CheckMode mode = guard.MovementMode();
        if (!Finite(position) || !Finite(rotation) || !Finite(velocity)) {
            Report("non-finite pose", now, 0.0f, 0.0f, true);
            Restore(guard, now, mode == CheckMode::Enforce);
            return;
        }
        const float length = glm::length(rotation);
        rotation           = length > 0.5f && length < 1.5f ? rotation / length : _goodRotation;
        if (glm::length(velocity) > kMaxVelocity) {
            velocity = glm::normalize(velocity) * kMaxVelocity;
        }
        // Before entering the world the avatar stays at the origin.
        if (position == glm::vec3(0.0f)) {
            return;
        }
        const glm::vec3 bounded(std::clamp(position.x, -kWorldHalfSize, kWorldHalfSize), std::clamp(position.y, kWorldMinY, kWorldMaxY), std::clamp(position.z, -kWorldHalfSize, kWorldHalfSize));
        if (bounded != position) {
            Report("position outside the world (metres)", now, glm::length(position - bounded), 0.0f, true);
            position = bounded;
        }
        const int kind = mount.mounted ? (mount.type == 0 ? 2 : 1) : 0;
        if (kind != _kind) {
            _previousKind = _kind;
            _kind         = kind;
            _kindChangeAt = now;
        }
        const auto accept = [&](bool anchor) {
            _goodPosition = position;
            _goodRotation = rotation;
            _poseKnown    = true;
            if (anchor) {
                _anchorPosition = position;
                _anchorAt       = now;
            }
        };
        // Dead: the game moves them to a respawn point, maybe before their health comes back.
        const bool dead = maxHealth > 0.0f && _trackedHealth > -0.5f && _trackedHealth <= 0.0f;
        if (!_poseKnown || mode == CheckMode::Off || dead || guard.TeleportGranted(GetNetworkID())) {
            accept(true);
            return;
        }
        Caps caps = kCaps[_kind];
        if (now - _kindChangeAt < kKindGrace) {
            const Caps &before = kCaps[_previousKind];
            caps               = {std::max(caps.horizontal, before.horizontal), std::max(caps.up, before.up), std::max(caps.down, before.down)};
        }
        const float dt      = static_cast<float>(now - _anchorAt);
        const glm::vec3 d   = position - _anchorPosition;
        const float across  = std::sqrt(d.x * d.x + d.z * d.z);
        const auto allowed  = [&](float cap) {
            return cap * (dt + 0.5f) + kSlackMetres;
        };
        const char *what = across > allowed(caps.horizontal) ? "horizontal speed" : d.y > allowed(caps.up) ? "climb speed" : -d.y > allowed(caps.down) ? "fall speed" : nullptr;
        if (what) {
            const float measured = what[0] == 'h' ? across : std::abs(d.y);
            const float cap      = what[0] == 'h' ? caps.horizontal : what[0] == 'c' ? caps.up : caps.down;
            Report(what, now, measured / std::max(dt + 0.5f, 0.05f), cap, mode == CheckMode::Enforce);
            if (mode == CheckMode::Enforce) {
                Restore(guard, now, true);
                return;
            }
            accept(true); // logged once per jump
            return;
        }
        accept(now - _anchorAt >= kWindow);
    }

    void ServerPlayer::Restore(SecurityModule &guard, double now, bool force) {
        position = _poseKnown ? _goodPosition : glm::vec3(0.0f);
        rotation = _goodRotation;
        velocity = glm::vec3(0.0f);
        if (!force || !_poseKnown || now - _forcedAt < 0.5) {
            return;
        }
        _forcedAt         = now;
        auto *replication = guard.Replication();
        if (!replication) {
            return;
        }
        // The entity's lock is the Framework's here: the push goes once nothing is held.
        Framework::Networking::Replication::World::WhenNoneHeld([replication, id = GetNetworkID()]() {
            replication->ForceState(id);
        });
    }

    void ServerPlayer::Report(const char *what, double now, float measured, float allowed, bool putBack) {
        if (now - _reportedAt < kReportEvery) {
            ++_suppressed;
            return;
        }
        _reportedAt = now;
        Framework::Logging::GetLogger("Security")->warn("{} ({}): {} {:.1f} over {:.1f}{} at {:.0f} {:.0f} {:.0f}{}", nickname, GetNetworkID(), what, measured, allowed,
            putBack ? ", put back" : "", position.x, position.y, position.z, _suppressed ? fmt::format(" ({} more since)", _suppressed) : std::string());
        _suppressed = 0;
    }
} // namespace AvatarMP::Features::Security
