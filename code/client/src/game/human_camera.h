#pragma once

namespace AvatarMP::Game {
    // Play as human: the third-person camera brought down and in for a human-sized character
    // (docs/re/human_camera.md). Hooks the camera's per-frame update; the game's values are kept
    // and put back when turned off.
    bool InitHumanCamera();
    void SetHumanCamera(bool on);
    // On whatever SetHumanCamera says (the old play-as-human mode turns it off every frame when off).
    void ForceHumanCamera(bool on);
} // namespace AvatarMP::Game
