#pragma once

namespace AvatarMP::Game {
    // Play as human: the third-person camera brought down and in for a human-sized character
    // (docs/re/human_camera.md). Hooks the camera's per-frame update; the game's values are kept
    // and put back when turned off.
    bool InitHumanCamera();
    void SetHumanCamera(bool on);
    // On whatever SetHumanCamera says (the old play-as-human mode turns it off every frame when off).
    void ForceHumanCamera(bool on);
    // The ratios applied to the game's distance, anchor height and shoulder offset while on: a form's
    // (game/forms.h), from its size. distance <= 0: the human's (1.0, 0.65, 0.85).
    void SetHumanCameraScale(float distance, float height, float shoulder);
    // A form's camera from its measured height and the Na'vi's (metres), over the ratios above: anchor
    // at the form's height ratio, distance +1.6 m per metre taller than the Na'vi, safe point above the
    // form. 0: off (the ratios).
    void SetHumanCameraFormSize(float formHeight, float naviHeight);
} // namespace AvatarMP::Game
