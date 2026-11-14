#pragma once

namespace AvatarMP::Game {
    // Finds the game's client view (g_ClientView, docs/re/camera.md). False on another build.
    bool InitCamera();

    // Projects a world position (y up) to pixels on a `width` x `height` screen with the game's
    // world-to-clip matrix. False when the point is behind the camera or no matrix is known yet.
    // `depth` is the distance along the camera's forward axis.
    bool WorldToScreen(const float position[3], float width, float height, float &x, float &y, float &depth);
} // namespace AvatarMP::Game
