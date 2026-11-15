#pragma once

namespace AvatarMP::Game {
    // Drives the walk, run and turn animation of remote players' characters on this client, from
    // their replicated movement, while their position is placed exactly (docs/re/animation.md).
    bool InitPuppetAnimation();

    void SetPuppetAnimation(bool enabled);
} // namespace AvatarMP::Game
