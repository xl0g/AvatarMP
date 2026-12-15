#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

// The pure rules of SecurityModule: the message budgets, the token bucket that spends them, the
// abuse window that turns drops into a kick, and the check modes of server.json. No Framework, no
// locks: tested in AvatarMPTests (code/tests/security_ut.h).
namespace AvatarMP::Features::Security {
    // Each client -> server message kind with a budget of its own (docs/design/security_audit_2026-12-10.md H6).
    enum class Budget : uint8_t {
        Animation0,
        Animation1,
        Animation2,
        Animation3,
        AnimationBytes,
        Shots,
        Arrows,
        Damage,
        NpcDamage,
        SetLook,
        WorldEdit,
        EntityStates,
        WorldTime,
        Chat,
        Command,
        Count
    };

    // server.json "movement_check" / "health_check".
    enum class CheckMode : uint8_t {
        Off,
        Log,
        Enforce
    };

    // "off", "enforce"; anything else (missing, a typo) logs.
    inline CheckMode ModeOf(const std::string &text) {
        return text == "off" ? CheckMode::Off : text == "enforce" ? CheckMode::Enforce : CheckMode::Log;
    }

    // Messages a second and burst, per connection. A client sends each animation part 20 times a
    // second (application.cpp), a full set every 500 ms (up to ~23 KB for part 0).
    struct Rate {
        double rate;
        double burst;
        const char *name;
    };
    inline constexpr Rate kRates[] = {
        {40.0, 80.0, "AnimationState part 0"},
        {40.0, 80.0, "AnimationState part 1"},
        {40.0, 80.0, "AnimationState part 2"},
        {40.0, 80.0, "AnimationState part 3"},
        {160.0 * 1024, 320.0 * 1024, "AnimationState bytes"},
        {20.0, 40.0, "Shots"},
        {10.0, 20.0, "Arrows"},
        {30.0, 30.0, "Damage"},
        {30.0, 60.0, "NpcDamage"},
        {5.0, 10.0, "SetLook"}, // coalesced: applied at most once a second (PlayerModule)
        {5.0, 10.0, "WorldEdit"},
        {10.0, 20.0, "EntityStates"},
        {2.0, 5.0, "WorldTime"},
        {3.0, 10.0, "chat"},
        {2.0, 6.0, "command"},
    };
    static_assert(std::size(kRates) == static_cast<size_t>(Budget::Count));

    inline const Rate &RateOf(Budget budget) {
        return kRates[static_cast<size_t>(budget)];
    }

    // Drops counted over this window against server.json "abuse_kick".
    inline constexpr auto kAbuseWindow = std::chrono::seconds(10);
    inline constexpr auto kLogEvery    = std::chrono::seconds(5);

    // One budget of one connection: full at the first message, refilled at `rate` a second up to
    // `burst`, `cost` taken per message (1, or its bytes).
    struct TokenBucket {
        using Clock = std::chrono::steady_clock;

        double tokens = 0.0; // below zero after a message bigger than the burst
        Clock::time_point at {};
        bool started = false; // full until the first message

        bool Take(Clock::time_point now, const Rate &rate, double cost) {
            if (!started) {
                started = true;
                tokens  = rate.burst;
                at      = now;
            }
            else if (now > at) {
                tokens = std::min(rate.burst, tokens + std::chrono::duration<double>(now - at).count() * rate.rate);
                at     = now;
            }
            // A message bigger than the whole burst only ever goes through on a full bucket.
            if (tokens >= std::min(cost, rate.burst)) {
                tokens -= cost;
                return true;
            }
            return false;
        }
    };

    // Drops of one connection within kAbuseWindow: Count says when they reach `limit` (0: never).
    struct AbuseWindow {
        using Clock = std::chrono::steady_clock;

        Clock::time_point windowAt {};
        uint32_t dropped = 0;

        bool Count(Clock::time_point now, uint32_t limit) {
            if (now - windowAt > kAbuseWindow) {
                windowAt = now;
                dropped  = 0;
            }
            ++dropped;
            return limit && dropped >= limit;
        }
    };
} // namespace AvatarMP::Features::Security
