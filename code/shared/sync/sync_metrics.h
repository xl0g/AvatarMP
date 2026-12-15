#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>

// Observer-side sync metrics (docs/design/sync.md, P0 of docs/design/kcdc_study.md section 12): how
// the body this client draws for a remote player follows the pose stream it receives. Pure (glm
// only, no game, no Windows, no Framework), so it is unit-testable on Linux.
//
// Two timelines, both in milliseconds of the receiver's network clock (MafiaNet time, fractional):
//   - owner poses: the player's position at the time its owner took it (as stamped on the wire),
//   - drawn frames: where the replica the player sees stands, once per rendered frame.
// From them, over a window:
//   - lag: the delay L that best fits drawn(t) to owner(t - L) (least squares over 0..kMaxLagMs),
//   - rmsAtLag: the error left at that lag (shape error: what a constant delay does not explain),
//   - rmsAtDelay / maxAtDelay: the error against owner(t - presentationDelay), the target the
//     receiver samples (how far the body is from where the pipeline means it to be),
//   - the drawn speed per frame on frames where the owner moves (mean, standard deviation, CV),
//   - stalls: frames where the drawn body did not move (< kStallM) while the owner moved,
//   - snaps: frames where the drawn body jumped more than kSnapMinM and more than kSnapSpeedFactor
//     times what the owner's own speed explains (teleports, bursts after a stall).
namespace AvatarMP::Shared::Sync {
    struct SyncStats {
        double windowMs        = 0.0;
        size_t frames          = 0; // drawn frames in the window
        size_t ownerSamples    = 0;
        size_t movingFrames    = 0; // frames while the owner moved (> kMovingSpeed)
        float lagMs            = -1.0f; // -1: not enough data to fit
        float rmsAtLag         = 0.0f;
        float rmsAtDelay       = 0.0f;
        float maxAtDelay       = 0.0f;
        float drawnSpeed       = 0.0f; // m/s, moving frames
        float drawnSpeedStdDev = 0.0f;
        float drawnSpeedCv     = 0.0f; // stddev / mean
        float ownerSpeed       = 0.0f; // m/s, at the fitted lag, moving frames
        uint32_t stalls        = 0;
        uint32_t snaps         = 0;
        float snapMax          = 0.0f; // the largest snap (m)
    };

    class SyncMetrics {
      public:
        static constexpr double kKeepMs          = 65000.0;
        static constexpr double kMaxLagMs        = 1500.0;
        static constexpr double kLagStepMs       = 10.0;
        static constexpr float kMovingSpeed      = 0.5f;   // m/s: below, the owner stands
        static constexpr float kStallM           = 0.001f; // a frame that moved less stood still
        static constexpr float kSnapMinM         = 1.0f;
        static constexpr float kSnapSpeedFactor  = 3.0f;
        static constexpr float kSnapSlackM       = 0.5f;
        static constexpr double kSpeedHalfSpanMs = 50.0; // owner speed: displacement over +-50 ms

        struct Point {
            double t;
            glm::vec3 p;
        };

        // Owner pose taken at t. Times not after the last one are ignored (the stream is ordered).
        void AddOwner(double t, const glm::vec3 &p) {
            if (!_owner.empty() && t <= _owner.back().t) {
                return;
            }
            _owner.push_back({t, p});
            Trim(_owner, t);
        }

        void AddDrawn(double t, const glm::vec3 &p) {
            if (!_drawn.empty() && t <= _drawn.back().t) {
                return;
            }
            _drawn.push_back({t, p});
            Trim(_drawn, t);
        }

        void Clear() {
            _owner.clear();
            _drawn.clear();
        }

        bool Empty() const {
            return _drawn.empty() && _owner.empty();
        }

        // The owner's position at t, blended between the two poses around it. False outside the
        // owner timeline (no extrapolation: an unknown position is not a measurement).
        bool OwnerAt(double t, glm::vec3 &out) const {
            if (_owner.empty() || t < _owner.front().t || t > _owner.back().t) {
                return false;
            }
            const auto it = std::lower_bound(_owner.begin(), _owner.end(), t, [](const Point &a, double v) {
                return a.t < v;
            });
            if (it == _owner.begin()) {
                out = it->p;
                return true;
            }
            const Point &b = *it;
            const Point &a = *(it - 1);
            const double span = b.t - a.t;
            const float alpha = span > 0.0 ? static_cast<float>((t - a.t) / span) : 1.0f;
            out               = glm::mix(a.p, b.p, alpha);
            return true;
        }

        // The owner's speed at t (m/s), -1 when unknown.
        float OwnerSpeedAt(double t) const {
            glm::vec3 a, b;
            if (!OwnerAt(t - kSpeedHalfSpanMs, a) || !OwnerAt(t + kSpeedHalfSpanMs, b)) {
                return -1.0f;
            }
            return glm::length(b - a) / static_cast<float>(2.0 * kSpeedHalfSpanMs / 1000.0);
        }

        SyncStats Compute(double now, double windowMs, double presentationDelayMs) const {
            SyncStats stats;
            stats.windowMs   = windowMs;
            const double from = now - windowMs;
            for (const Point &o : _owner) {
                stats.ownerSamples += o.t >= from - presentationDelayMs ? 1 : 0;
            }
            size_t first = 0;
            while (first < _drawn.size() && _drawn[first].t < from) {
                ++first;
            }
            stats.frames = _drawn.size() - first;
            if (stats.frames < 2) {
                return stats;
            }

            // Against the presentation target.
            double sumDelay = 0.0;
            size_t nDelay   = 0;
            for (size_t i = first; i < _drawn.size(); ++i) {
                glm::vec3 target;
                if (OwnerAt(_drawn[i].t - presentationDelayMs, target)) {
                    const float e = glm::length(_drawn[i].p - target);
                    sumDelay += static_cast<double>(e) * e;
                    stats.maxAtDelay = std::max(stats.maxAtDelay, e);
                    ++nDelay;
                }
            }
            stats.rmsAtDelay = nDelay ? static_cast<float>(std::sqrt(sumDelay / static_cast<double>(nDelay))) : 0.0f;

            // Lag fit: the delay with the least mean squared error, over at least half the frames.
            double bestMse = -1.0;
            for (double lag = 0.0; lag <= kMaxLagMs; lag += kLagStepMs) {
                double sum = 0.0;
                size_t n   = 0;
                for (size_t i = first; i < _drawn.size(); ++i) {
                    glm::vec3 owner;
                    if (OwnerAt(_drawn[i].t - lag, owner)) {
                        const float e = glm::length(_drawn[i].p - owner);
                        sum += static_cast<double>(e) * e;
                        ++n;
                    }
                }
                if (n * 2 < stats.frames || n == 0) {
                    continue;
                }
                const double mse = sum / static_cast<double>(n);
                if (bestMse < 0.0 || mse < bestMse) {
                    bestMse      = mse;
                    stats.lagMs  = static_cast<float>(lag);
                }
            }
            if (bestMse >= 0.0) {
                stats.rmsAtLag = static_cast<float>(std::sqrt(bestMse));
            }
            const double lag = stats.lagMs >= 0.0f ? stats.lagMs : presentationDelayMs;

            // Per frame: speed, stalls, snaps.
            double sumSpeed = 0.0, sumSpeed2 = 0.0, sumOwner = 0.0;
            for (size_t i = std::max<size_t>(first, 1); i < _drawn.size(); ++i) {
                const double dtMs = _drawn[i].t - _drawn[i - 1].t;
                if (dtMs <= 0.0) {
                    continue;
                }
                const float d          = glm::length(_drawn[i].p - _drawn[i - 1].p);
                const float ownerSpeed = OwnerSpeedAt(_drawn[i].t - lag);
                const float explained  = std::max(ownerSpeed, 0.0f) * static_cast<float>(dtMs / 1000.0);
                if (d > kSnapMinM && d > kSnapSpeedFactor * explained + kSnapSlackM) {
                    ++stats.snaps;
                    stats.snapMax = std::max(stats.snapMax, d);
                    continue;
                }
                if (ownerSpeed <= kMovingSpeed) {
                    continue;
                }
                ++stats.movingFrames;
                if (d < kStallM) {
                    ++stats.stalls;
                }
                const double speed = d / (dtMs / 1000.0);
                sumSpeed += speed;
                sumSpeed2 += speed * speed;
                sumOwner += ownerSpeed;
            }
            if (stats.movingFrames) {
                const double n    = static_cast<double>(stats.movingFrames);
                const double mean = sumSpeed / n;
                const double var  = std::max(0.0, sumSpeed2 / n - mean * mean);
                stats.drawnSpeed       = static_cast<float>(mean);
                stats.drawnSpeedStdDev = static_cast<float>(std::sqrt(var));
                stats.drawnSpeedCv     = mean > 1e-6 ? static_cast<float>(std::sqrt(var) / mean) : 0.0f;
                stats.ownerSpeed       = static_cast<float>(sumOwner / n);
            }
            return stats;
        }

      private:
        static void Trim(std::deque<Point> &points, double now) {
            while (!points.empty() && now - points.front().t > kKeepMs) {
                points.pop_front();
            }
        }

        std::deque<Point> _owner;
        std::deque<Point> _drawn;
    };
} // namespace AvatarMP::Shared::Sync
