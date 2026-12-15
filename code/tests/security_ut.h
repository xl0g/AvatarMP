#pragma once

#include "features/security/security_policy.h"

#include <chrono>

// SecurityModule's budgets (security audit H6): the token bucket per message kind and the abuse
// window that kicks.
MODULE(security_rate_limits, {
    using namespace AvatarMP::Features::Security;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t0 = Clock::time_point {} + std::chrono::hours(1);
    const auto at              = [&](double seconds) {
        return t0 + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    };

    IT("reads the check modes of server.json, a typo logging", {
        CHECK(ModeOf("off") == CheckMode::Off);
        CHECK(ModeOf("enforce") == CheckMode::Enforce);
        CHECK(ModeOf("log") == CheckMode::Log);
        CHECK(ModeOf("") == CheckMode::Log);
        CHECK(ModeOf("Enforce") == CheckMode::Log);
    });

    IT("has a sane rate for every budget", {
        for (const Rate &rate : kRates) {
            GREATER(rate.rate, 0.0);
            GREATEREQ(rate.burst, rate.rate);
            CHECK(rate.name != nullptr);
        }
        // Part 0 of an AnimationState is at most 32 KB: one always fits the byte burst.
        GREATEREQ(RateOf(Budget::AnimationBytes).burst, 32.0 * 1024);
    });

    IT("starts full and lets the burst through at once", {
        const Rate rate {10.0, 20.0, "test"};
        TokenBucket bucket;
        int passed = 0;
        for (int i = 0; i < 100; ++i) {
            passed += bucket.Take(t0, rate, 1.0) ? 1 : 0;
        }
        EQUALS(passed, 20);
    });

    IT("refills at its rate, never above the burst", {
        const Rate rate {10.0, 20.0, "test"};
        TokenBucket bucket;
        while (bucket.Take(t0, rate, 1.0)) {
        }
        CHECK_NOT(bucket.Take(at(0.05), rate, 1.0)); // half a token
        CHECK(bucket.Take(at(0.1), rate, 1.0));       // one token after 100 ms
        CHECK_NOT(bucket.Take(at(0.1), rate, 1.0));
        int passed = 0;
        for (int i = 0; i < 100; ++i) {
            passed += bucket.Take(at(1000.0), rate, 1.0) ? 1 : 0;
        }
        EQUALS(passed, 20);
    });

    IT("spends bytes as cost", {
        const Rate &rate = RateOf(Budget::AnimationBytes);
        TokenBucket bucket;
        CHECK(bucket.Take(t0, rate, 300.0 * 1024));
        CHECK(bucket.Take(t0, rate, 20.0 * 1024));
        CHECK_NOT(bucket.Take(t0, rate, 1.0 * 1024));
    });

    IT("lets a message bigger than the burst through on a full bucket only", {
        const Rate rate {10.0, 20.0, "test"};
        TokenBucket bucket;
        CHECK(bucket.Take(t0, rate, 50.0));
        CHECK_NOT(bucket.Take(at(0.5), rate, 50.0)); // 5 tokens back: not full
    });

    IT("does not refill at once after a message bigger than the burst", {
        // Such a message leaves the bucket below zero; the next one must still wait for the refill.
        const Rate rate {10.0, 20.0, "test"};
        TokenBucket bucket;
        CHECK(bucket.Take(t0, rate, 50.0));
        int passed = 0;
        for (int i = 0; i < 100; ++i) {
            passed += bucket.Take(t0, rate, 1.0) ? 1 : 0;
        }
        EQUALS(passed, 0);
    });

    IT("kicks once the drops within the window reach the limit", {
        AbuseWindow window;
        for (int i = 0; i < 9; ++i) {
            CHECK_NOT(window.Count(at(i * 0.1), 10));
        }
        CHECK(window.Count(at(1.0), 10));
    });

    IT("forgets drops older than the window", {
        AbuseWindow window;
        for (int i = 0; i < 9; ++i) {
            window.Count(t0, 10);
        }
        CHECK_NOT(window.Count(t0 + kAbuseWindow + std::chrono::seconds(1), 10));
        EQUALS(window.dropped, 1u);
    });

    IT("never kicks with abuse_kick 0", {
        AbuseWindow window;
        for (int i = 0; i < 10000; ++i) {
            CHECK_NOT(window.Count(t0, 0));
        }
    });
})
