#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Our character's pose for the paint page (painting on the character as the game draws it): its
    // drawn bone matrices (*(*(agent+0x1A8)+0x4F8): {float4x4 *, u32 count}, row-major, rows = axes,
    // docs/re/play_as_human.md 11.6), copied right after its animation update while the page asks for it.
    //
    //   anim hook (our client agent) ──copy──▶ snapshot ──paint.pose──▶ page: skins the game's mesh
    //   with it and projects the brush with the game's camera

    // From the animation update hook, after our own client agent's update (any thread).
    void PaintPoseAfterUpdate(uintptr_t agent);
    // The skeleton indices of these bone names in our character (-1: none). Main thread.
    std::vector<int> PaintBoneIndices(const std::vector<std::string> &names);
    // The last snapshot: view (16), projection (16), then 16 floats per asked bone (identity when absent).
    // Asking keeps the copies going for 2 s. False before the first copy.
    bool PaintPose(const std::vector<int> &bones, std::vector<float> &out);
    // Console check: one bone's drawn matrix and our entity's position.
    std::string DescribePaintPose(const std::string &bone);
} // namespace AvatarMP::Game
