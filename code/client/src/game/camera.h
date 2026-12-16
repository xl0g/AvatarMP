#pragma once

namespace AvatarMP::Game {
    // Finds the game's client view (g_ClientView, docs/re/camera.md). False on another build.
    bool InitCamera();

    // Projects a world position (y up) to pixels on a `width` x `height` screen with the game's
    // world-to-clip matrix. False when the point is behind the camera or no matrix is known yet.
    // `depth` is the distance along the camera's forward axis.
    // Test switch (retarget switch camlag0..camlag3 on): overlay projections with the camera of that many
    // drawn frames back (0: the camera the game holds now, the old way).
    void SetCameraLag(int frames);
    // Test switch (retarget switch camspin<deg/s> on|off): the portrait camera orbits by itself.
    void SetCameraSpin(float degreesPerSecond);
    bool WorldToScreen(const float position[3], float width, float height, float &x, float &y, float &depth);

    // The game's world-to-view and projection matrices (row-major, row vectors, D3D clip space:
    // docs/re/camera.md), for ImGuizmo, which takes that memory layout as it is. False until the game
    // has computed them (the last pair is kept while it rewrites them).
    bool CameraMatrices(float view[16], float projection[16]);

    // A fixed camera in front of the local player, looking at them (a character creator's view):
    // `distance` metres away, at `height` above their feet, shifted `side` metres to the camera's
    // left so the character stands right of a panel. The side it looks from is taken when it is
    // turned on: the side the game's camera was looking from. Written over the game's view each
    // frame after the game has made it (docs/re/camera.md); off gives the game's camera back.
    bool InitPortraitCamera();
    // `look`: the height above the feet it aims at (head or chest); `orbit`: radians around the
    // character from its front (turning the view, not the character). Calls while on move it.
    // A world point looked at from `distance` away (yaw radians around it, `height` above): props checked at a
    // known place. Off: back to the game's camera.
    void SetLookAtCamera(bool on, const float target[3], float distance, float height, float yaw);
    void SetPortraitCamera(bool on, float distance, float height, float side, float look = -1.0f, float orbit = 0.0f);
} // namespace AvatarMP::Game
