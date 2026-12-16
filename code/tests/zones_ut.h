#pragma once

#include "features/script_api/zone_policy.h"

// Script zones: membership with a leave margin, so an edge does not flip zoneLeave/zoneEnter.
MODULE(zones_policy, {
    using namespace AvatarMP::Features::ScriptApi::ZonePolicy;

    IT("measures the distance from a sphere's edge", {
        Shape sphere;
        sphere.a[0] = 10.0f;
        sphere.b[0] = 5.0f;
        NEAR(OutsideDistance(sphere, 10.0f, 0.0f, 0.0f), -5.0f, 1e-5);
        NEAR(OutsideDistance(sphere, 17.0f, 0.0f, 0.0f), 2.0f, 1e-5);
    });

    IT("measures the distance from a box's edge, inside and out", {
        Shape box;
        box.sphere = false;
        box.a[0] = box.a[1] = box.a[2] = 0.0f;
        box.b[0] = box.b[1] = box.b[2] = 10.0f;
        NEAR(OutsideDistance(box, 5.0f, 5.0f, 9.0f), -1.0f, 1e-5);
        NEAR(OutsideDistance(box, 13.0f, 5.0f, 5.0f), 3.0f, 1e-5);
        NEAR(OutsideDistance(box, 13.0f, 14.0f, 5.0f), 5.0f, 1e-5);
    });

    IT("enters at the edge and leaves only past the margin", {
        CHECK(StaysInside(false, 0.0f));
        CHECK_NOT(StaysInside(false, 0.1f));
        CHECK(StaysInside(true, kLeaveMargin - 0.1f));
        CHECK_NOT(StaysInside(true, kLeaveMargin + 0.1f));
    });

    IT("does not flip on a position jittering across the edge", {
        bool inside      = false;
        int changes      = 0;
        const float path[] {-0.5f, 0.3f, -0.2f, 0.4f, -0.1f, 0.6f, -0.3f, 0.2f};
        for (const float d : path) {
            const bool now = StaysInside(inside, d);
            changes += now != inside ? 1 : 0;
            inside = now;
        }
        EQUALS(changes, 1); // entered once, never left
    });
})
