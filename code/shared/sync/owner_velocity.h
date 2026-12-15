#pragma once

#include <glm/glm.hpp>

#include <deque>

// The owner's velocity as sent with each movement sample (docs/design/sync.md, P3): the displacement
// of the block's own position over the precise times its game took them (performance counter, ms),
// across at least kSpanMs, so one frame's timing noise does not become a speed spike. Exactly zero
// while the position does not change: a body at rest never reads as creeping. Before, it was an EMA
// of differences timed by GetTickCount64, which steps by 15.6 ms. Pure.
namespace AvatarMP::Shared::Sync {
    class OwnerVelocity {
      public:
        static constexpr double kSpanMs  = 50.0;
        static constexpr double kResetMs = 250.0; // a pause this long: a new stretch, no velocity across it

        // A position taken at `ms` (only when it changed, or every frame: both work). Returns the velocity.
        glm::vec3 Add(double ms, const glm::vec3 &position) {
            if (!_points.empty() && (ms <= _points.back().t || ms - _points.back().t > kResetMs)) {
                if (ms - _points.back().t > kResetMs) {
                    _points.clear();
                }
                else {
                    _points.back().p = position; // same time: the newer value
                    return Current();
                }
            }
            _points.push_back({ms, position});
            while (_points.size() > 2 && ms - _points[1].t >= kSpanMs) {
                _points.pop_front();
            }
            return Current();
        }

        // The velocity now, given the time now: zero once the newest position is older than kResetMs
        // (the owner stopped and its block stopped changing).
        glm::vec3 At(double ms) const {
            if (_points.empty() || ms - _points.back().t > kResetMs) {
                return glm::vec3(0.0f);
            }
            return Current();
        }

        void Reset() {
            _points.clear();
        }

      private:
        struct Point {
            double t;
            glm::vec3 p;
        };
        glm::vec3 Current() const {
            if (_points.size() < 2) {
                return glm::vec3(0.0f);
            }
            const Point &a = _points.front();
            const Point &b = _points.back();
            if (a.p == b.p || b.t <= a.t) {
                return glm::vec3(0.0f);
            }
            return (b.p - a.p) * static_cast<float>(1000.0 / (b.t - a.t));
        }
        std::deque<Point> _points;
    };
} // namespace AvatarMP::Shared::Sync
