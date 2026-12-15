#pragma once

#include "client/src/features/player/pose_config.h"

#include <utils/snapshot_buffer.h>

// The Framework's SnapshotBuffer as remote players use it (client Player::OnDeserialized with
// PoseConfig): a contract test. A Framework update that changes the delay, the interpolation, the
// extrapolation cap or the warp clear fails here before it shows as sliding characters.
MODULE(snapshot_buffer_contract, {
    using namespace Framework::Utils;
    using AvatarMP::Features::Player::PoseConfig;
    const auto pose = [](float x, float vx = 0.0f) {
        TransformSnapshot s;
        s.position = {x, 0.0f, 0.0f};
        s.velocity = {vx, 0.0f, 0.0f};
        return s;
    };

    IT("renders a fixed 100 ms behind", {
        CHECK_NOT(PoseConfig().adaptiveDelay);
        TransformSnapshotBuffer buffer(&PoseConfig());
        EQUALS(buffer.EffectiveDelayMs(), 100.0f);
        // Jittery packets do not move a fixed delay.
        buffer.Push(pose(0.0f), 1000);
        buffer.Push(pose(1.0f), 1010);
        buffer.Push(pose(2.0f), 1200);
        EQUALS(buffer.EffectiveDelayMs(), 100.0f);
        EQUALS(buffer.RenderTime(5000), MafiaNet::Time(4900));
    });

    IT("holds back before the delay has passed since the clock's start", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        EQUALS(buffer.RenderTime(50), MafiaNet::Time(0));
    });

    IT("is empty before a pose and holds a single one", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        TransformSnapshot out;
        CHECK_NOT(buffer.Sample(1000, out));
        buffer.Push(pose(5.0f), 1000);
        bool held = false;
        CHECK(buffer.Sample(2000, out, &held));
        EQUALS(out.position.x, 5.0f);
        CHECK(held);
    });

    IT("interpolates between the bracketing poses", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        buffer.Push(pose(0.0f, 20.0f), 1000);
        buffer.Push(pose(2.0f, 20.0f), 1100);
        TransformSnapshot out;
        bool held = true;
        CHECK(buffer.Sample(1050, out, &held));
        NEAR(out.position.x, 1.0f, 1e-5);
        CHECK_NOT(held);
        NEAR(out.velocity.x, 20.0f, 1e-3); // displacement over the bracket
    });

    IT("holds the oldest pose when behind the buffer", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        buffer.Push(pose(0.0f), 1000);
        buffer.Push(pose(1.0f), 1100);
        TransformSnapshot out;
        CHECK(buffer.Sample(900, out));
        EQUALS(out.position.x, 0.0f);
    });

    IT("extrapolates on underrun, capped at 150 ms", {
        EQUALS(PoseConfig().maxExtrapolationMs, 150.0f);
        TransformSnapshotBuffer buffer(&PoseConfig());
        buffer.Push(pose(0.0f, 10.0f), 1000);
        buffer.Push(pose(1.0f, 10.0f), 1100);
        TransformSnapshot out;
        bool held = true;
        CHECK(buffer.Sample(1150, out, &held));
        NEAR(out.position.x, 1.5f, 1e-4);
        CHECK_NOT(held);
        CHECK(buffer.Sample(5000, out, &held));
        NEAR(out.position.x, 2.5f, 1e-4); // 150 ms at 10 m/s, no further
        CHECK(held);
    });

    IT("clears its history on a warp and latches the new pose", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        buffer.Push(pose(0.0f), 1000);
        buffer.Push(pose(1.0f), 1100);
        // Standing still: a jump beyond warpBase (4 m) is a teleport.
        buffer.Push(pose(500.0f), 1200);
        TransformSnapshot out;
        CHECK(buffer.Sample(1150, out));
        EQUALS(out.position.x, 500.0f);
    });

    IT("lets a fast move through without a warp", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        buffer.Push(pose(0.0f, 30.0f), 1000);
        // 30 m/s: threshold 4 + 4 * 30 = 124 m; 3 m in 100 ms is no teleport.
        buffer.Push(pose(3.0f, 30.0f), 1100);
        TransformSnapshot out;
        CHECK(buffer.Sample(1050, out));
        NEAR(out.position.x, 1.5f, 1e-4);
    });

    IT("ignores old and unstamped poses", {
        TransformSnapshotBuffer buffer(&PoseConfig());
        buffer.Push(pose(1.0f), 0);
        CHECK(buffer.Empty());
        buffer.Push(pose(1.0f), 1000);
        buffer.Push(pose(2.0f), 900);
        buffer.Push(pose(3.0f), 1000);
        TransformSnapshot out;
        CHECK(buffer.Sample(5000, out));
        EQUALS(out.position.x, 1.0f);
    });
})
