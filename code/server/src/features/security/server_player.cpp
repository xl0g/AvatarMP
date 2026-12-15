#include "server_player.h"

#include "features/recording/recording_service.h"

#include "core/module_support.h"
#include "features/security/security_module.h"

#include <logging/logger.h>
#include <networking/replication/replication_manager.h>
#include <networking/replication/world.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace AvatarMP::Features::Security {
    namespace {
        constexpr double kReportEvery = 5.0;
    } // namespace

    using namespace Movement;

    // The owner's `health` is its game's report: read into a sentinel so a report is seen even when
    // it equals what the server holds, and kept apart; `health` keeps what the server publishes.
    void ServerPlayer::SerializeFields(Framework::Networking::Replication::FieldSerializer &fields) {
        if (fields.Writing() || fields.ServerAuthored()) {
            PlayerEntity::SerializeFields(fields);
            return;
        }
        const float published = health;
        health                = std::numeric_limits<float>::quiet_NaN();
        PlayerEntity::SerializeFields(fields);
        if (!std::isnan(health)) { // NaN sent: no report
            _reportArrived = true;
            _report        = health;
        }
        health = published;
    }

    void ServerPlayer::OnDeserialized(bool transformUpdated) {
        SanitizeState();
        // A new movement sample (its kind and size checked on read): its time on our clock, from the
        // transform's, so the relay re-stamps it with the owner's time; and recorded.
        if (transformUpdated && TakeReceivedMovement()) {
            if (auto *recorder = recording.load(std::memory_order_acquire)) {
                recorder->NotifyMovement(GetNetworkID(), movement, movementTakenAt);
            }
        }
        SecurityModule *guard = security.load(std::memory_order_acquire);
        if (!guard) {
            if (_reportArrived && std::isfinite(_report)) {
                health = std::clamp(_report, -1.0f, 1.0e6f);
            }
            _reportArrived = false;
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
        Movement::SanitizeState(*this);
    }

    void ServerPlayer::CheckHealth(SecurityModule &guard, double now) {
        const CheckMode mode    = guard.HealthMode();
        const HealthRules rules = guard.Health();
        maxHealth               = std::min(maxHealth, rules.maxCap);
        const uint64_t id       = GetNetworkID();
        if (_reportArrived) {
            _reportArrived     = false;
            const bool wasDead = _health.Dead();
            const auto verdict = _health.Report(_report, maxHealth, now, rules);
            if (verdict.respawned) {
                guard.GrantTeleport(id, 10.0); // the game puts them at a respawn point
            }
            if (mode != CheckMode::Off && verdict.refused > 0.5f) {
                if (wasDead) {
                    Report("health reported while dead on the server", now, _report, 0.0f, mode == CheckMode::Enforce);
                }
                else {
                    Report("health rise", now, verdict.refused, 0.0f, mode == CheckMode::Enforce);
                }
            }
        }
        if (mode != CheckMode::Off) {
            const bool dead  = _health.Dead();
            const float fix  = _health.Correction(now, Tolerance());
            if (fix > 0.0f) {
                if (mode == CheckMode::Enforce) {
                    guard.SendHealthFix(ownerGUID, id, fix);
                }
                Report(dead ? "alive in their game, dead on the server" : "health above the server's", now, dead ? _health.Reported() : fix, _health.Value(), mode == CheckMode::Enforce);
            }
        }
        PublishHealth(mode);
    }

    void ServerPlayer::PublishHealth(CheckMode mode) {
        health = mode == CheckMode::Enforce && _health.Known() ? _health.Value() : _health.Reported();
    }

    float ServerPlayer::Tolerance() const {
        return std::max(2.0f, 0.03f * _health.Max());
    }

    float ServerPlayer::TakeDamage(float amount, bool *died) {
        if (died) {
            *died = false;
        }
        SecurityModule *guard = security.load(std::memory_order_acquire);
        if (!guard || ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
            return amount;
        }
        const CheckMode mode = guard->HealthMode();
        if (mode == CheckMode::Off) {
            return amount;
        }
        bool killed      = false;
        const float sent = _health.Damage(amount, Seconds(), &killed);
        if (mode != CheckMode::Enforce) {
            return amount;
        }
        if (died) {
            *died = killed;
        }
        PublishHealth(mode);
        return sent;
    }

    void ServerPlayer::HealByServer(float value) {
        SecurityModule *guard = security.load(std::memory_order_acquire);
        if (!guard || ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID) {
            return;
        }
        guard->GrantHeal(GetNetworkID(), HealthAuthority::kHealGrace);
        const float max = _health.Max() > 0.0f ? _health.Max() : maxHealth;
        _health.Set(value < 0.0f ? max : value, Seconds());
        PublishHealth(guard->HealthMode());
    }

    void ServerPlayer::ExpectDamage() {
        _health.Expect(Seconds());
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
        const glm::vec3 bounded = ClampToWorld(position);
        if (bounded != position) {
            Report("position outside the world (metres)", now, glm::length(position - bounded), 0.0f, true);
            position = bounded;
        }
        const int kind = KindOf(mount);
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
        const bool dead = maxHealth > 0.0f && _health.Reported() > -0.5f && _health.Reported() <= 0.0f;
        if (!_poseKnown || mode == CheckMode::Off || dead || guard.TeleportGranted(GetNetworkID())) {
            accept(true);
            return;
        }
        const Caps caps    = CapsFor(_kind, _previousKind, now - _kindChangeAt);
        const float dt     = static_cast<float>(now - _anchorAt);
        const glm::vec3 d  = position - _anchorPosition;
        const float across = std::sqrt(d.x * d.x + d.z * d.z);
        const char *what   = SpeedViolation(d, dt, caps);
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
