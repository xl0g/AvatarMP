#pragma once

#include <string>

#include "server_world.h"

#include <cstddef>

namespace AvatarMP::Game {
    // Drives the walk, run and turn animation of remote players' characters on this client, from
    // their replicated movement, while their position is placed exactly (docs/re/animation.md).
    bool InitPuppetAnimation();

    void SetPuppetAnimation(bool enabled);

    // The remote players' latest poses for the animation hook, published once a frame. The game
    // updates NPCs on many threads at once: they read these without taking a lock.
    // Play as human: NPCs of this config have no character phantom bodies on the client (the local
    // player's capsule bumped into them; docs/re/play_as_human.md section 8). Empty: off.
    void SetPhantomlessConfig(const std::string &config);
    // Puppets animated by movement only (speed, direction, turn), without crouch/jump states.
    void SetPuppetMotionOnly(bool motionOnly);

    void PublishAnimationPoses(const RemotePlayerPose *poses, size_t count);
} // namespace AvatarMP::Game
