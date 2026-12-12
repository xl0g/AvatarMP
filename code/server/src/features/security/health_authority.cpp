#include "health_authority.h"

#include <algorithm>
#include <cmath>

namespace AvatarMP::Features::Security {
    HealthAuthority::Verdict HealthAuthority::Report(float reported, float max, double now, const HealthRules &rules) {
        Verdict verdict;
        if (std::isfinite(max)) {
            _max = std::clamp(max, 0.0f, rules.maxCap);
        }
        if (!std::isfinite(reported)) {
            return verdict;
        }
        if (reported < 0.0f) {
            _reported = -1.0f; // not known on their side (loading)
            return verdict;
        }
        reported  = std::min(reported, rules.maxCap);
        _reported = reported;
        if (_creditAt > 0.0 && now > _creditAt) {
            _credit = std::min(rules.burst, _credit + rules.regen * static_cast<float>(now - _creditAt));
        }
        _creditAt = now;
        if (!Known()) {
            _value  = reported;
            _credit = rules.burst;
            if (reported <= 0.0f) {
                Die(now, true);
            }
            return verdict;
        }
        const bool healing = now < _healUntil;
        if (Dead()) {
            if (reported <= 0.0f) {
                if (_deathSeenAt < 0.0) {
                    _deathSeenAt = now;
                }
                return verdict;
            }
            if (healing) {
                _value           = std::min(reported, _healTarget);
                _deathSeenAt     = -1.0;
                verdict.revived  = true;
                if (reported >= _healTarget - 0.5f) {
                    _healUntil = -1.0;
                }
                return verdict;
            }
            if (_deathSeenAt >= 0.0 && now - _deathSeenAt >= kRespawnAfter) {
                _value            = reported;
                _deathSeenAt      = -1.0;
                _credit           = rules.burst;
                verdict.respawned = true;
                return verdict;
            }
            verdict.refused = reported;
            return verdict;
        }
        if (healing) {
            // The server's heal on its way: lower reports are from before it.
            if (reported >= _healTarget - 0.5f) {
                _value     = std::min(reported, _healTarget);
                _healUntil = -1.0;
            }
            return verdict;
        }
        if (reported <= _value) {
            _value = reported;
            if (_value <= 0.0f) {
                Die(now, true);
                verdict.died = true;
            }
            return verdict;
        }
        const float rise = std::min(reported - _value, _credit);
        _value += rise;
        _credit -= rise;
        verdict.refused = reported - _value;
        return verdict;
    }

    float HealthAuthority::Damage(float amount, double now, bool *died) {
        if (died) {
            *died = false;
        }
        if (!Known() || Dead() || !std::isfinite(amount) || amount <= 0.0f) {
            return 0.0f;
        }
        _value -= amount;
        _owedUntil = now + kGrace;
        if (now < _healUntil) {
            _healTarget -= amount;
        }
        if (_value <= 0.0f) {
            Die(now, false);
            if (died) {
                *died = true;
            }
            return kKill;
        }
        return amount;
    }

    void HealthAuthority::Set(float value, double now) {
        if (!std::isfinite(value)) {
            return;
        }
        if (_max > 0.0f) {
            value = std::min(value, _max);
        }
        if (value <= 0.0f) {
            Die(now, false);
            return;
        }
        _value       = value;
        _healTarget  = value;
        _healUntil   = now + kHealGrace;
        _deathSeenAt = -1.0;
    }

    void HealthAuthority::Expect(double now) {
        _owedUntil = now + kGrace;
    }

    float HealthAuthority::Correction(double now, float tolerance) {
        if (!Known() || _reported < 0.0f || now < _healUntil || now < _owedUntil || now - _correctedAt < kGrace) {
            return 0.0f;
        }
        float amount = 0.0f;
        if (Dead()) {
            amount = _reported > 0.0f ? kKill : 0.0f;
        }
        else if (_reported > _value + tolerance) {
            amount = _reported - _value;
        }
        if (amount > 0.0f) {
            _correctedAt = now;
            _owedUntil   = now + kGrace;
        }
        return amount;
    }

    void HealthAuthority::Die(double now, bool reported) {
        _value       = 0.0f;
        _deathSeenAt = reported ? now : -1.0;
        _healUntil   = -1.0;
    }
} // namespace AvatarMP::Features::Security
