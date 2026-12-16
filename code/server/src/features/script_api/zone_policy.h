#pragma once

#include <algorithm>
#include <cmath>

// The pure rules of script zones (Zones.sphere / Zones.box): who is inside, with a leave margin so a
// player standing on an edge does not flip between zoneLeave and zoneEnter at every check (the
// reported position jitters by tens of centimetres; a script that answers zoneLeave with a message
// repeated it 5 times a second, docs/design/kcdc_study.md P7). Tested in AvatarMPTests (zones_ut.h).
namespace AvatarMP::Features::ScriptApi::ZonePolicy {
    // How far past the edge a player inside must go before they leave (metres).
    constexpr float kLeaveMargin = 1.5f;

    struct Shape {
        bool sphere = true;
        float a[3] {}; // centre, or min corner
        float b[3] {}; // radius in b[0], or max corner
    };

    // Distance from the shape's edge: <= 0 inside, > 0 outside.
    inline float OutsideDistance(const Shape &shape, float x, float y, float z) {
        if (shape.sphere) {
            const float dx = x - shape.a[0], dy = y - shape.a[1], dz = z - shape.a[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz) - shape.b[0];
        }
        const float p[3] {x, y, z};
        float outside = 0.0f, inside = -1e30f;
        for (int k = 0; k < 3; ++k) {
            const float below = shape.a[k] - p[k], above = p[k] - shape.b[k];
            const float d     = std::max(below, above);
            if (d > 0.0f) {
                outside += d * d;
            }
            inside = std::max(inside, d);
        }
        return outside > 0.0f ? std::sqrt(outside) : inside;
    }

    // Whether the player counts as inside after this check: entering at the edge, leaving only past
    // the margin.
    inline bool StaysInside(bool wasInside, float outsideDistance, float margin = kLeaveMargin) {
        return wasInside ? outsideDistance <= margin : outsideDistance <= 0.0f;
    }
} // namespace AvatarMP::Features::ScriptApi::ZonePolicy
